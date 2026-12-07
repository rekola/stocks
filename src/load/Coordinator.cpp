#include "load/Coordinator.h"

#include <algorithm>
#include <atomic>
#include <limits>

namespace load {

namespace {

// The Http as an adapter sees it: every request goes through, and is counted, so that the coordinator knows whether a fetch made one (and pauses after
// it) without an adapter having to say so. Cancelling is the owner's, on the Http behind.
class CountedHttp : public Http {
 public:
  explicit CountedHttp(Http & inner) : inner_(inner) {}
  HttpResult get(const std::string & url, const HttpHeaders & headers) override {
    requests_++;
    return inner_.get(url, headers);
  }
  HttpResult post(const std::string & url, const std::string & body, const HttpHeaders & headers) override {
    requests_++;
    return inner_.post(url, body, headers);
  }
  int requests() const { return requests_; }

 private:
  Http & inner_;
  std::atomic<int> requests_{0};
};

constexpr int64_t kForever = std::numeric_limits<int64_t>::max();

}  // namespace

Clock systemClock() {
  // Rounded up, so that a deadline made of "now" and a pause is never short of the pause.
  return {[] { return std::chrono::ceil<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); },
          [] { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }};
}

Coordinator::Coordinator(std::shared_ptr<Store> store, CoordinatorOptions options, Clock clock)
    : store_(std::move(store)), options_(std::move(options)), clock_(std::move(clock)) {
  if (!clock_.steady_ms || !clock_.wall_ms) clock_ = systemClock();
  if (options_.record) {
    RecordData data = options_.record->read();
    record_.restore(std::move(data.entries), std::move(data.spans), std::move(data.tallies));
  }
}

void Coordinator::addAdapter(std::shared_ptr<Adapter> adapter) {
  if (!adapter) return;
  // What the summary keeps of each queue of its dataset's edges is the adapter's to say.
  for (const std::string & code : adapter->datasets())
    if (const auto dataset = datasetKey(code))
      for (int r = 0; r <= static_cast<int>(Resolution::Quarter); r++)
        store_->setRetention(DatasetId{dataset->value}, static_cast<Resolution>(r), adapter->keep(static_cast<Resolution>(r)));
  adapters_.push_back(std::move(adapter));
}

int Coordinator::adapterOf(const std::string & dataset) const {
  // By key, not by text: the case of a code is not kept (NodeKey.h), so an adapter that says "other" serves the dataset the store calls OTHER.
  const auto key = datasetKey(dataset);
  if (!key) return -1;
  for (size_t i = 0; i < adapters_.size(); i++)
    for (const std::string & code : adapters_[i]->datasets())
      if (datasetKey(code) == key) return static_cast<int>(i);
  return -1;
}

bool Coordinator::stopped(int adapter, int64_t now) const {
  const auto it = stopped_until_.find(adapter);
  return it != stopped_until_.end() && now < it->second;
}

bool Coordinator::refused() const {
  const int64_t now = clock_.steady_ms();
  return std::any_of(stopped_until_.begin(), stopped_until_.end(), [&](const auto & entry) { return now < entry.second; });
}

bool Coordinator::ready(const Ask & ask, int64_t now) const {
  const auto it = not_before_.find(ask);
  return it == not_before_.end() || it->second <= now;
}

Memory Coordinator::memory(int64_t now) const {
  Memory m;
  const Timestamp seconds = clock_.wall_ms() / 1000;
  for (const Ask & a : in_flight_) m.in_flight.insert(a);
  for (const Ask & a : missing_) m.missing.insert(a);
  for (const auto & [a, until] : not_before_)
    if (until > now) m.not_before[a.edge] = seconds + (until - now) / 1000 + 1;
  for (const auto & [adapter, until] : stopped_until_)
    if (now < until) m.stopped.insert(adapter);
  return m;
}

void Coordinator::want(const std::vector<EdgeKey> & edges, Period period, size_t visible) {
  // The queues the rows need are read from the disk, if they are not in memory (a thread of the store's own; nothing here waits for it).
  {
    std::vector<SeriesKey> series;
    const std::vector<Resolution> reads = readsOf(period);
    series.reserve(edges.size() * reads.size());
    for (const EdgeKey & k : edges)
      for (Resolution r : reads) series.push_back(SeriesKey{k, r});
    store_->want(series);
  }
  window_edges_ = edges;
  window_periods_.clear();
  window_period_ = period;
  window_visible_ = visible;
  replan(true);
}

void Coordinator::wantEach(const std::vector<std::pair<EdgeKey, Period>> & edges, size_t visible) {
  {
    std::vector<SeriesKey> series;
    for (const auto & [k, period] : edges)
      for (Resolution r : readsOf(period)) series.push_back(SeriesKey{k, r});
    store_->want(series);
  }
  window_edges_.clear();
  window_periods_.clear();
  for (const auto & [k, period] : edges) {
    window_edges_.push_back(k);
    window_periods_.push_back(period);
  }
  window_visible_ = visible;
  replan(true);
}

void Coordinator::expire(const std::vector<EdgeKey> & edges) {
  for (const EdgeKey & e : edges) record_.expire(e);
  for (const EdgeKey & e : edges)
    for (auto it = missing_.begin(); it != missing_.end();) it = it->edge == e ? missing_.erase(it) : std::next(it);  // asked for again, whatever it said
  record_dirty_ = true;
  replan(true);
}

void Coordinator::wantWatched(const std::vector<EdgeKey> & edges, Period period) {
  watched_ = edges;
  watched_period_ = period;
  replan(true);
}

void Coordinator::wantEverything(const std::vector<EdgeKey> & edges) {
  everything_ = edges;
  everything_cursor_ = 0;
  replan(true);
}

void Coordinator::replan(bool replace) {
  const auto snapshot = store_->snapshot();
  // What the adapters offer now (an adapter's datasets can change), each offer told which adapter it is.
  std::vector<Offer> offers;
  for (size_t i = 0; i < adapters_.size(); i++)
    for (Offer o : adapters_[i]->offers()) {
      o.adapter = static_cast<int>(i);
      offers.push_back(std::move(o));
    }
  if (replace) {
    queue_.clear();
    std::erase_if(planned_, [&](const auto & entry) { return in_flight_.count(entry.first) == 0; });  // what is being asked is told of its answer
  }
  const int64_t now = clock_.steady_ms();
  std::vector<Need> needs;
  std::unordered_set<EdgeKey> seen;
  std::array<std::unordered_set<EdgeKey>, kPeriodCount> seen_in_period;  // an edge is planned once for each period it is shown in
  // The rows' needs first (what is shown), then what is wanted to the full; an edge on screen is planned for its period and not twice.
  if (replace)
    for (size_t i = 0; i < window_edges_.size(); i++) {
      const EdgeKey & k = window_edges_[i];
      const std::string dataset = datasetCode(k.dataset);  // a dataset is looked up by its code: its name is a fact that can change
      if (dataset.empty()) continue;
      const int adapter = adapterOf(dataset);
      const Period period = window_periods_.empty() ? window_period_ : window_periods_[i];
      if (adapter < 0 || stopped(adapter, now) || !seen_in_period[static_cast<size_t>(period)].insert(k).second) continue;
      seen.insert(k);
      needs.push_back({k, adapters_[static_cast<size_t>(adapter)]->needFor(*snapshot, k, period), i < window_visible_ ? Tier::Visible : Tier::Margin});
    }
  for (const EdgeKey & k : watched_) {
    const std::string dataset = datasetCode(k.dataset);
    if (dataset.empty()) continue;
    const int adapter = adapterOf(dataset);
    if (adapter < 0 || stopped(adapter, now) || !seen.insert(k).second) continue;
    needs.push_back({k, adapters_[static_cast<size_t>(adapter)]->needFor(*snapshot, k, watched_period_), Tier::Watched});
  }
  const Timestamp wall = clock_.wall_ms() / 1000;
  // What is wanted to the full is planned a slice of edges at a time, from the cursor: a server has a hundred thousand edges and plans after every answer.
  // The cursor stays at a slice that has something to do (asked for, or being asked), and goes on to the next when it has none; `wantEverything()` starts
  // it again at the first, which is the sweep that finds what has gone stale or been found since.
  const size_t slice = std::max<size_t>(1, options_.everything_slice);
  size_t from = everything_cursor_;
  const std::vector<Need> base = needs;
  do {
    needs = base;
    const size_t to = std::min(everything_.size(), from + slice);
    for (size_t i = from; i < to; i++) {
      const EdgeKey & k = everything_[i];
      const std::string dataset = datasetCode(k.dataset);
      if (dataset.empty()) continue;
      const int adapter = adapterOf(dataset);
      if (adapter < 0 || stopped(adapter, now)) continue;
      std::vector<Resolution> feeds;
      for (const Offer & o : offers)
        if (o.adapter == adapter && usableFor(o, *snapshot, k))
          for (Resolution r : o.gives)
            if (std::find(feeds.begin(), feeds.end(), r) == feeds.end()) feeds.push_back(r);
      for (Resolution r : feeds) needs.push_back({k, kDefaultPeriod, Tier::Background, Goal::Everything, r});
    }
    const std::vector<Task> tasks = plan(needs, *snapshot, coverageOf(*snapshot), record_, offers, memory(now), newestFromQuotes(*snapshot, wall), wall);
    // The most wanted first, whatever offer they are asked with: a tier is never behind a lower one.
    struct Queued {
      Ask ask;
      Planned planned;
    };
    std::vector<Queued> queued;
    bool slice_has_work = false;
    for (const Task & task : tasks) {
      const auto offer = std::make_shared<const Offer>(offers[task.offer]);
      for (size_t i = 0; i < task.edges.size(); i++) {
        const Ask ask{task.edges[i], offer->adapter, offer->id};
        if (task.tiers[i] == Tier::Background) slice_has_work = true;
        if (!replace && (in_flight_.count(ask) || std::find(queue_.begin(), queue_.end(), ask) != queue_.end())) continue;
        queued.push_back({ask, Planned{task.gaps[i], task.tiers[i], offer, offer->adapter}});
      }
    }
    // The base needs are queued with the first pass only: what they made is queued already when the cursor moves on.
    if (!queued.empty() || slice_has_work || to >= everything_.size() || everything_.empty()) {
      std::stable_sort(queued.begin(), queued.end(), [](const Queued & a, const Queued & b) { return a.planned.tier < b.planned.tier; });
      for (Queued & q : queued) {
        if (std::find(queue_.begin(), queue_.end(), q.ask) != queue_.end()) continue;
        queue_.push_back(q.ask);
        planned_[q.ask] = std::move(q.planned);
      }
      everything_cursor_ = slice_has_work ? from : std::min(to, everything_.size());
      break;
    }
    from = to;  // nothing in this slice to do: the next
    everything_cursor_ = from;
  } while (true);
}

Tier Coordinator::tierOf(const Ask & ask) const {
  const auto it = planned_.find(ask);
  return it == planned_.end() ? Tier::Visible : it->second.tier;
}

bool Coordinator::allowed(const Ask & ask, Tier tier, int64_t now, int64_t & release) const {
  // Something of a higher tier is queued for the adapter, or the tier is a first one: the ceiling applies only then.
  const bool above = std::any_of(queue_.begin(), queue_.end(), [&](const Ask & a) { return a.adapter == ask.adapter && tierOf(a) < tier; });
  if (!above) return true;
  const auto planned = planned_.find(ask);
  const Offer * offer = planned == planned_.end() ? nullptr : planned->second.offer.get();
  int64_t interval = options_.pause.count();
  if (offer) {
    interval = std::max(interval, offer->pause.count());
    if (offer->perMinute > 0) interval = std::max<int64_t>(interval, 60000 / offer->perMinute);
  }
  const int64_t perMinute = std::max<int64_t>(1, interval > 0 ? 60000 / interval : 60);
  const int64_t ceiling = std::max<int64_t>(1, static_cast<int64_t>(options_.share[static_cast<size_t>(tier)] * static_cast<double>(perMinute)));
  const auto it = sent_.find(ask.adapter);
  if (it == sent_.end()) return true;
  int64_t used = 0, oldest = kForever;
  for (const auto & [at, t] : it->second)
    if (t == tier && now - at < 60000) {
      used++;
      oldest = std::min(oldest, at);
    }
  if (used < ceiling) return true;
  release = oldest + 60000;
  return false;
}

void Coordinator::wantLive(const std::vector<EdgeKey> & edges, size_t visible) {
  live_edges_ = edges;
  live_visible_ = visible;
}

void Coordinator::setPollFilter(std::function<bool(const EdgeKey &)> filter) { poll_filter_ = std::move(filter); }

void Coordinator::pollNow(const std::vector<EdgeKey> & edges) {
  const std::unordered_set<EdgeKey> set(edges.begin(), edges.end());
  std::erase_if(live_last_, [&](const auto & entry) { return set.count(entry.first.edge) != 0; });
}

int64_t Coordinator::planLive(int64_t now) {
  int64_t until = kForever;
  if (live_edges_.empty()) return until;
  const auto snapshot = store_->snapshot();
  const TimestampMs wall = clock_.wall_ms();
  std::vector<Offer> offers;  // the live ones
  for (size_t i = 0; i < adapters_.size(); i++)
    for (Offer o : adapters_[i]->offers())
      if (o.freshness.kind == Freshness::Kind::Live) {
        o.adapter = static_cast<int>(i);
        offers.push_back(std::move(o));
      }
  if (offers.empty()) return until;
  for (size_t i = 0; i < live_edges_.size(); i++) {
    const EdgeKey & edge = live_edges_[i];
    const std::string dataset = datasetCode(edge.dataset);
    if (dataset.empty()) continue;
    const int adapter = adapterOf(dataset);
    if (adapter < 0 || stopped(adapter, now)) continue;
    if (poll_filter_ && !poll_filter_(edge)) continue;  // a healthy stream carries it
    const auto offer = std::find_if(offers.begin(), offers.end(), [&](const Offer & o) { return o.adapter == adapter && usableFor(o, *snapshot, edge); });
    if (offer == offers.end()) continue;
    const Ask ask{edge, adapter, offer->id};
    if (missing_.count(ask) || in_flight_.count(ask) || std::find(queue_.begin(), queue_.end(), ask) != queue_.end()) continue;
    if (const auto waiting = not_before_.find(ask); waiting != not_before_.end() && waiting->second > now) {
      until = std::min(until, waiting->second);
      continue;
    }
    if (const auto last = live_last_.find(ask); last != live_last_.end()) {
      const int64_t every = std::max<int64_t>(1, offer->interval.count());
      const TimestampMs due = offer->onGrid ? (last->second / every + 1) * every : last->second + every;
      if (due > wall) {
        until = std::min(until, now + (due - wall));
        continue;
      }
    }
    // Queued by tier, behind the live reads of its own tier and ahead of the history: a price comes before it.
    const Tier tier = i < live_visible_ ? Tier::Visible : Tier::Margin;
    const auto place = std::find_if(queue_.begin(), queue_.end(), [&](const Ask & a) { return tierOf(a) > tier; });
    queue_.insert(place, ask);
    planned_[ask] = Planned{Gap{}, tier, std::make_shared<const Offer>(*offer), adapter};
  }
  return until;
}

Next Coordinator::next() {
  const int64_t now = clock_.steady_ms();
  for (;;) {
    const int64_t live = planLive(now);
    if (queue_.empty()) return live == kForever ? Next{} : Next{std::nullopt, live};
    if (now < offline_until_) return {std::nullopt, offline_until_};  // no answer lately: wait it out
    // The first ask that is not waiting for its time (an edge answered "not ready" waits; the others do not) and that its tier may ask for now.
    int64_t earliest = kForever;
    const auto first = std::find_if(queue_.begin(), queue_.end(), [&](const Ask & a) {
      if (!ready(a, now)) {
        earliest = std::min(earliest, not_before_.at(a));
        return false;
      }
      int64_t release = kForever;
      if (allowed(a, tierOf(a), now, release)) return true;
      earliest = std::min(earliest, release);
      return false;
    });
    if (first == queue_.end()) return {std::nullopt, std::min(earliest, live)};
    if (now < next_at_) return {std::nullopt, next_at_};  // the pause after the last request
    const Ask head = *first;
    queue_.erase(first);
    // Queued before its answer came, or since given up: not asked.
    if (missing_.count(head) || stopped(head.adapter, now)) continue;
    const auto planned = planned_.find(head);
    if (planned == planned_.end() || !planned->second.offer) continue;
    // The batch: the head, and the next wanted asks of the same offer, in the order they are wanted.
    Batch batch;
    batch.adapter = head.adapter;
    batch.offer = planned->second.offer;
    batch.asks.push_back(head);
    const size_t limit = std::max<size_t>(1, batch.offer->edgesPerRequest);
    for (auto it = queue_.begin(); it != queue_.end() && batch.asks.size() < limit;) {
      if (it->adapter == head.adapter && it->offer == head.offer && ready(*it, now) && !missing_.count(*it)) {
        batch.asks.push_back(*it);
        it = queue_.erase(it);
      } else {
        ++it;
      }
    }
    {
      Tier tier = tierOf(head);
      for (const Ask & a : batch.asks) tier = std::min(tier, tierOf(a));
      auto & sent = sent_[head.adapter];
      sent.push_back({now, tier});
      while (!sent.empty() && now - sent.front().first >= 60000) sent.pop_front();
    }
    for (const Ask & a : batch.asks) {
      const auto p = planned_.find(a);
      batch.ranges.push_back(p != planned_.end() && batch.offer->byRange ? Range{p->second.gap.from_day, p->second.gap.to_day} : Range{});
    }
    in_flight_.insert(batch.asks.begin(), batch.asks.end());  // want() leaves them out until they are done or failed
    return {std::move(batch), std::nullopt};
  }
}

Fetched Coordinator::fetch(const Batch & batch, Http & http, const Wait & wait) const {
  Fetched out;
  out.before = store_->snapshot();
  const std::shared_ptr<Adapter> adapter = adapters_[static_cast<size_t>(batch.adapter)];
  CountedHttp counted(http);
  const std::vector<EdgeKey> edges = batch.edges();
  try {
    out.outcomes = adapter->fetch(*store_, counted, *batch.offer, edges, batch.ranges, wait);
  } catch (const std::exception & e) {  // as missing: the edges are not asked for again
    out.failure = out.before->name(edges.front().dataset) + ": " + e.what();
    out.outcomes.clear();
  } catch (...) {
    out.failure = out.before->name(edges.front().dataset) + ": failed";
    out.outcomes.clear();
  }
  out.outcomes.resize(batch.asks.size(), Outcome::Missing);  // an adapter that said too few, or threw: the rest are missing
  out.network = counted.requests() > 0;
  out.notices = adapter->takeNotices();
  out.after = store_->snapshot();
  return out;
}

void Coordinator::answered(const Ask & ask, const Planned & p, const Snapshot & before, const Snapshot & after) {
  const Offer & offer = *p.offer;
  const Timestamp now = clock_.wall_ms() / 1000;
  const NewestBar newest = newestFromQuotes(after, now);
  // The mark moves for the resolutions the answer wrote to, and for the queue the request was for.
  for (Resolution r : offer.gives) {
    const auto b = before.coverage(ask.edge, r), a = after.coverage(ask.edge, r);
    const bool changed = b.has_value() != a.has_value() || (b && a && (b->count != a->count || b->first_key != a->first_key || b->last_key != a->last_key || b->last_hash != a->last_hash));
    const bool asked = r == p.gap.feed;
    if (!changed && !asked) continue;
    Answer answer;
    answer.edge = ask.edge;
    answer.resolution = r;
    answer.before = b;
    answer.after = a;
    answer.gap = asked ? p.gap.kind : GapKind::None;
    answer.gap_from_day = p.gap.from_day;
    answer.gap_to_day = p.gap.to_day;
    answer.walk = asked && p.gap.ranged;
    answer.empty = offer.empty;
    answer.now = now;
    answer.newest_day = newest(ask.edge);
    answer.reached = std::max<int64_t>(1, offer.span.count() / 86400) >= p.gap.to_day - p.gap.from_day + 1;
    record_.answered(answer);
    record_dirty_ = true;
  }
  // A gap the answer did not close is not asked for again this session (the next offer that gives the queue is tried instead). A walk back that found
  // nothing in its range but went on (the range recorded empty, the next one is below it) is not a gap that stayed.
  const Gap left = gapBetween(ask.edge, p.gap.feed, p.gap.depth, coverageOf(after), record_, newest, offer.freshness, now);
  const bool went_on = p.gap.ranged && left.ranged && (left.from_day != p.gap.from_day || left.to_day != p.gap.to_day);
  if (left.kind != GapKind::None && !went_on) missing_.insert(ask);
}

Report Coordinator::finished(const Batch & batch, Fetched fetched) {
  Report report;
  const int64_t now = clock_.steady_ms();
  for (const Ask & ask : batch.asks) in_flight_.erase(ask);
  if (!fetched.failure.empty()) report.messages.push_back("history: " + fetched.failure);
  // Pause after a fetch that made a request, and only then: one that returned at once (nothing to ask) is followed by the next.
  if (fetched.network) {
    int64_t interval = std::max(options_.pause, batch.offer->pause).count();
    if (batch.offer->perMinute > 0) interval = std::max<int64_t>(interval, 60000 / batch.offer->perMinute);
    next_at_ = now + interval;
  }
  // No answer at all (every edge Offline) is the adapter not answering: everything waits. An edge Offline among others that were answered is only asked
  // for again, after the same time, and nothing else waits for it.
  const bool silent = std::all_of(fetched.outcomes.begin(), fetched.outcomes.end(), [](Outcome o) { return o == Outcome::Offline; });
  std::vector<Ask> retries, later;
  bool refused = false;
  for (size_t i = 0; i < batch.asks.size(); i++) {
    const Ask & ask = batch.asks[i];
    switch (fetched.outcomes[i]) {
      case Outcome::Refused:
        refused = true;
        break;
      case Outcome::Offline:
        if (silent) {
          offline_until_ = now + options_.offline_pause.count();
          retries.push_back(ask);  // again afterwards
        } else {
          not_before_[ask] = now + options_.offline_pause.count();
          later.push_back(ask);
        }
        break;
      case Outcome::Later:
        not_before_[ask] = now + options_.later_pause.count();
        later.push_back(ask);
        break;
      case Outcome::Missing:
        missing_.insert(ask);
        not_before_.erase(ask);
        break;
      case Outcome::Ok:
        not_before_.erase(ask);
        if (const auto planned = planned_.find(ask); planned != planned_.end() && planned->second.offer && planned->second.offer->freshness.kind == Freshness::Kind::Live)
          live_last_[ask] = clock_.wall_ms();  // a read of a price: not a history answer, the record is not touched
        else if (planned != planned_.end() && fetched.before && fetched.after) answered(ask, planned->second, *fetched.before, *fetched.after);
        report.wrote = true;
        break;
    }
  }
  // No answer: first in the queue, in their order, for after the pause. Here and not in fetch(), so that a want() meanwhile, which left them out as the
  // ones being asked, does not drop them; and only once.
  for (auto it = retries.rbegin(); it != retries.rend(); ++it) {
    std::erase(queue_, *it);
    queue_.push_front(*it);
  }
  // Not ready: the back of the queue, after the edges wanted before them, and not before their time.
  for (const Ask & ask : later) {
    std::erase(queue_, ask);
    queue_.push_back(ask);
  }
  if (refused) {
    // The adapter stops; what is still queued for it is not asked.
    stopped_until_[batch.adapter] = options_.refusal_pause.count() <= 0 ? kForever : now + options_.refusal_pause.count();
    std::erase_if(queue_, [&](const Ask & a) { return a.adapter == batch.adapter; });
  }
  // What is wanted to the full goes on by itself: the next range of a walk, the next resolution.
  if (report.wrote && (!everything_.empty() || !watched_.empty())) replan(false);
  for (const std::string & notice : fetched.notices) report.messages.push_back("history: " + notice);
  if (refused && fetched.before) report.messages.push_back("history: " + fetched.before->name(batch.asks.front().edge.dataset) + " refused the request, stopping it");
  return report;
}

bool Coordinator::run(Http & http, const Wait & wait, Report * report) {
  Next n = next();
  if (!n.batch) return false;
  Fetched fetched = fetch(*n.batch, http, wait);
  Report r = finished(*n.batch, std::move(fetched));
  if (report) {
    report->wrote = report->wrote || r.wrote;
    for (std::string & m : r.messages) report->messages.push_back(std::move(m));
  }
  return true;
}

std::optional<RecordData> Coordinator::recordToKeep(bool force) {
  if (!options_.record || !record_dirty_) return std::nullopt;
  const int64_t now = clock_.steady_ms();
  if (!force && record_kept_ != INT64_MIN && now - record_kept_ < options_.record_interval.count()) return std::nullopt;
  record_dirty_ = false;
  record_kept_ = now;
  return RecordData{record_.entries(), record_.spans(), record_.tallies()};
}

}  // namespace load
