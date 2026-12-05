#include "history/HistoryLoader.h"

#include <algorithm>
#include <atomic>

// The loader's Http as a provider sees it: every request goes through to it, and is counted, so that the loader knows whether a load
// made one (and pauses after it) without a provider having to say so. Cancelling is the loader's own, on the Http behind, which every
// request reaches: this one's own flag is never set or read.
class CountedHttp : public Http {
 public:
  explicit CountedHttp(Http & inner) : inner_(inner) {}
  HttpResult get(const std::string & url, const HttpHeaders & headers) override {
    requests_++;
    return inner_.get(url, headers);
  }
  int requests() const { return requests_; }

 private:
  Http & inner_;
  std::atomic<int> requests_{0};
};

HistoryLoader::HistoryLoader(std::shared_ptr<Store> store, std::unique_ptr<Http> http, Options options, std::function<void()> changed,
                             std::function<void(std::string)> message)
    : store_(std::move(store)), http_(std::move(http)), counted_(http_ ? std::make_unique<CountedHttp>(*http_) : nullptr), options_(options), changed_(std::move(changed)), message_(std::move(message)) {
  if (options_.record) {
    load::RecordData data = options_.record->read();
    record_.restore(std::move(data.entries), std::move(data.spans), std::move(data.tallies));
  }
  thread_ = std::thread([this] { run(); });
}

void HistoryLoader::saveRecord(bool force) {
  if (!options_.record) return;
  load::RecordData data;
  {
    std::lock_guard lock(mutex_);
    const auto now = std::chrono::steady_clock::now();
    if (!record_dirty_ || (!force && now - record_saved_ < options_.record_interval)) return;
    data.entries = record_.entries();
    data.spans = record_.spans();
    data.tallies = record_.tallies();
    record_dirty_ = false;
    record_saved_ = now;
  }
  options_.record->write(data);
}

HistoryLoader::~HistoryLoader() {
  {
    std::lock_guard lock(mutex_);
    stop_ = true;
  }
  if (http_) http_->cancel();  // a request in progress ends too
  wake_.notify_all();
  if (thread_.joinable()) thread_.join();
  saveRecord(true);
}

bool HistoryLoader::refused() const {
  std::lock_guard lock(mutex_);
  for (const auto & [code, until] : blocked_)
    if (blocked(code)) return true;
  return false;
}

bool HistoryLoader::blocked(const std::string & dataset) const {
  const auto it = blocked_.find(dataset);
  return it != blocked_.end() && (options_.refusal_pause.count() <= 0 || std::chrono::steady_clock::now() < it->second);
}

void HistoryLoader::waitIdle() {
  std::unique_lock lock(mutex_);
  idle_.wait(lock, [&] { return queue_.empty() && !busy_; });
}

bool HistoryLoader::waitIdleFor(std::chrono::milliseconds timeout) {
  std::unique_lock lock(mutex_);
  return idle_.wait_for(lock, timeout, [&] { return stop_ || (queue_.empty() && !busy_); });
}

void HistoryLoader::addProvider(std::shared_ptr<HistoryProvider> provider) {
  if (!provider) return;
  // What the summary keeps of each queue of its dataset's edges is the provider's to say.
  for (const std::string & code : provider->datasets())
    if (const auto dataset = datasetKey(code))
      for (int r = 0; r <= static_cast<int>(Resolution::Quarter); r++)
        store_->setRetention(DatasetId{dataset->value}, static_cast<Resolution>(r), provider->keep(static_cast<Resolution>(r)));
  std::lock_guard lock(mutex_);
  providers_.push_back(std::move(provider));
}

std::shared_ptr<HistoryProvider> HistoryLoader::providerOf(const std::string & dataset) const {
  // By key, not by text: the case of a code is not kept (NodeKey.h), so a provider that says "other" serves the dataset the store calls OTHER.
  const auto key = datasetKey(dataset);
  if (!key) return nullptr;
  for (const auto & p : providers_)
    for (const std::string & code : p->datasets())
      if (datasetKey(code) == key) return p;
  return nullptr;
}

Timestamp HistoryLoader::nowSeconds() const {
  const TimestampMs ms = options_.clock ? options_.clock()
                                        : std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
  return ms / 1000;
}

int HistoryLoader::adapterOf(const std::string & dataset) const {
  const auto provider = providerOf(dataset);
  for (size_t i = 0; i < providers_.size(); i++)
    if (providers_[i] == provider) return static_cast<int>(i);
  return -1;
}

load::Memory HistoryLoader::memory() const {
  load::Memory m;
  const auto now = std::chrono::steady_clock::now();
  const Timestamp seconds = nowSeconds();
  const auto ask = [&](const Ask & a) { return load::Ask{a.edge, adapterOf(datasetCode(a.edge.dataset)), a.request}; };
  for (const Ask & a : loading_) m.in_flight.insert(ask(a));
  for (const Ask & a : failed_) m.missing.insert(ask(a));
  for (const auto & [a, until] : not_before_)
    if (until > now) m.not_before[a.edge] = seconds + std::chrono::duration_cast<std::chrono::seconds>(until - now).count() + 1;
  return m;
}

void HistoryLoader::want(const std::vector<EdgeKey> & edges, Period period) {
  // The queues the rows need are read from the disk, if they are not in memory (a thread of the store's own; nothing here waits for it).
  {
    std::vector<SeriesKey> series;
    const std::vector<Resolution> reads = readsOf(period);
    series.reserve(edges.size() * reads.size());
    for (const EdgeKey & k : edges)
      for (Resolution r : reads) series.push_back(SeriesKey{k, r});
    store_->want(series);
  }
  auto snapshot = store_->snapshot();
  std::vector<std::shared_ptr<HistoryProvider>> providers;
  {
    std::lock_guard lock(mutex_);
    providers = providers_;
  }
  // What the providers offer now (a provider's datasets can change), each offer told which adapter it is.
  std::vector<load::Offer> offers;
  for (size_t i = 0; i < providers.size(); i++)
    for (load::Offer o : providers[i]->offers()) {
      o.adapter = static_cast<int>(i);
      offers.push_back(std::move(o));
    }
  {
    std::lock_guard lock(mutex_);
    queue_.clear();
    std::erase_if(planned_, [&](const auto & entry) { return loading_.count(entry.first) == 0; });  // what is being loaded is told of its answer
    std::vector<load::Need> needs;
    std::unordered_map<EdgeKey, Period> periods;
    for (const EdgeKey & k : edges) {
      const std::string dataset = datasetCode(k.dataset);  // a dataset is looked up by its code: its name is a fact that can change
      if (dataset.empty() || blocked(dataset)) continue;
      const auto provider = providerOf(dataset);
      if (!provider || !periods.emplace(k, provider->needFor(*snapshot, k, period)).second) continue;
      needs.push_back({k, periods.at(k), load::Tier::Visible});
    }
    const Timestamp now = nowSeconds();
    const auto tasks = load::plan(needs, *snapshot, load::coverageOf(*snapshot), record_, offers, memory(), load::newestFromQuotes(*snapshot, now), now);
    for (const load::Task & task : tasks) {
      const auto offer = std::make_shared<const load::Offer>(offers[task.offer]);
      for (size_t i = 0; i < task.edges.size(); i++) {
        const Ask ask{task.edges[i], offer->id};
        queue_.push_back(ask);
        planned_[ask] = Planned{task.gaps[i], periods.at(task.edges[i]), offer};
      }
    }
  }
  wake_.notify_all();
}

bool HistoryLoader::settled(const Ask & ask) const { return failed_.count(ask) > 0; }

void HistoryLoader::answered(const Ask & ask, const Snapshot & before, const Snapshot & after, std::chrono::steady_clock::time_point) {
  const auto planned = planned_.find(ask);
  if (planned == planned_.end() || !planned->second.offer) return;
  const Planned & p = planned->second;
  const load::Offer & offer = *p.offer;
  const Timestamp now = nowSeconds();
  const load::NewestBar newest = load::newestFromQuotes(after, now);
  // The mark moves for the resolutions the answer wrote to, and for the queue the request was for.
  for (Resolution r : offer.gives) {
    const auto b = before.coverage(ask.edge, r), a = after.coverage(ask.edge, r);
    const bool changed = b.has_value() != a.has_value() || (b && a && (b->count != a->count || b->first_key != a->first_key || b->last_key != a->last_key || b->last_hash != a->last_hash));
    const bool asked = r == p.gap.feed;
    if (!changed && !asked) continue;
    load::Answer answer;
    answer.edge = ask.edge;
    answer.resolution = r;
    answer.before = b;
    answer.after = a;
    answer.gap = asked ? p.gap.kind : load::GapKind::None;
    answer.gap_from_day = p.gap.from_day;
    answer.gap_to_day = p.gap.to_day;
    answer.empty = offer.empty;
    answer.now = now;
    answer.newest_day = newest(ask.edge);
    record_.answered(answer);
    record_dirty_ = true;
  }
  // A gap the answer did not close is not asked for again this session (the next offer that gives the queue is tried instead).
  if (load::gapOf(ask.edge, p.period, p.gap.feed, load::coverageOf(after), record_, newest, offer.freshness, now).kind != load::GapKind::None) failed_.insert(ask);
}

void HistoryLoader::run() {
  std::unique_lock lock(mutex_);
  while (true) {
    wake_.wait(lock, [&] { return stop_ || !queue_.empty(); });
    if (stop_) return;
    if (std::chrono::steady_clock::now() < offline_until_) {
      // No answer lately: wait it out (a destructor cuts it short).
      wake_.wait_until(lock, offline_until_, [&] { return stop_; });
      continue;
    }
    // The first ask that is not waiting for its time (an edge answered "not ready" waits; the others do not).
    const auto now = std::chrono::steady_clock::now();
    const auto ready = [&](const Ask & a) {
      const auto it = not_before_.find(a);
      return it == not_before_.end() || it->second <= std::chrono::steady_clock::now();
    };
    const auto first = std::find_if(queue_.begin(), queue_.end(), ready);
    if (first == queue_.end()) {
      auto earliest = now + std::chrono::hours(1);
      for (const Ask & a : queue_) earliest = std::min(earliest, not_before_.at(a));
      // Woken by a want() that queues something that is ready, and by a stop.
      wake_.wait_until(lock, earliest, [&] { return stop_ || std::any_of(queue_.begin(), queue_.end(), ready); });
      continue;
    }
    const Ask head = *first;
    queue_.erase(first);
    // Queued before its answer came: not asked again.
    if (settled(head)) {
      if (queue_.empty()) idle_.notify_all();
      continue;
    }
    // The batch: the head, and the next wanted asks of the same provider and request, in the order they are wanted.
    std::vector<Ask> batch{head};
    const auto provider = providerOf(datasetCode(head.edge.dataset));
    const auto headPlan = planned_.find(head);
    const size_t limit = headPlan != planned_.end() && headPlan->second.offer ? std::max<size_t>(1, headPlan->second.offer->edgesPerRequest) : 1;
    for (auto it = queue_.begin(); it != queue_.end() && batch.size() < limit;) {
      if (it->request == head.request && ready(*it) && providerOf(datasetCode(it->edge.dataset)) == provider && !settled(*it)) {
        batch.push_back(*it);
        it = queue_.erase(it);
      } else {
        ++it;
      }
    }
    busy_ = true;
    loading_.insert(batch.begin(), batch.end());  // want() leaves them out until they are done or failed
    lock.unlock();
    bool network = false;
    bool wrote = false;
    std::vector<Ask> retries, later;
    std::string thrown;
    try {
      wrote = loadBatch(batch, network, retries, later);
    } catch (const std::exception & e) {
      thrown = e.what();
    } catch (...) {
      thrown = "failed";
    }
    if (!thrown.empty()) {
      // Counted as missing: not asked for again this session, and the queue goes on.
      if (message_) message_("history: " + thrown);
      std::lock_guard failed(mutex_);
      failed_.insert(batch.begin(), batch.end());
    }
    if (wrote && changed_) changed_();
    lock.lock();
    for (const Ask & ask : batch) loading_.erase(ask);
    // No answer: first in the queue, in their order, for after the pause. Here and not in loadBatch(), so that a want() meanwhile, which left
    // them out as the ones being loaded, does not drop them; and only once.
    for (auto it = retries.rbegin(); it != retries.rend(); ++it) {
      std::erase(queue_, *it);
      queue_.push_front(*it);
    }
    // Not ready: the back of the queue, after the edges wanted before them, and not before their time.
    for (const Ask & ask : later) {
      std::erase(queue_, ask);
      queue_.push_back(ask);
    }
    busy_ = false;
    if (network) {
      const auto pause = std::max(options_.pause, extra_pause_);
      if (pause.count() > 0) wake_.wait_for(lock, pause, [&] { return stop_; });
    }
    if (queue_.empty()) {
      lock.unlock();
      saveRecord(false);
      lock.lock();
      if (queue_.empty()) idle_.notify_all();
    }
  }
}

bool HistoryLoader::loadBatch(const std::vector<Ask> & wanted, bool & network, std::vector<Ask> & retries, std::vector<Ask> & later) {
  extra_pause_ = std::chrono::milliseconds(0);  // a provider's own is set again by its asks
  auto snapshot = store_->snapshot();
  const EdgeKey & first = wanted.front().edge;
  const std::string dataset = datasetCode(first.dataset);
  std::shared_ptr<HistoryProvider> provider;
  {
    std::lock_guard lock(mutex_);
    if (!dataset.empty()) provider = providerOf(dataset);
  }
  if (!provider) return false;
  std::vector<EdgeKey> edges;
  for (const Ask & ask : wanted) edges.push_back(ask.edge);
  const int before = counted_->requests();
  // Between two requests of one load: the loader's pause, cut short when it stops.
  const HistoryProvider::Wait wait = [this] {
    std::unique_lock lock(mutex_);
    if (options_.pause.count() > 0) wake_.wait_for(lock, options_.pause, [&] { return stop_; });
    return !stop_;
  };
  std::vector<HistoryProvider::Outcome> outcomes;
  try {
    outcomes = provider->loadBatch(*store_, *counted_, edges, wanted.front().request, wait);
  } catch (const std::exception & e) {  // as missing: the edges are not asked for again
    if (message_) message_("history: " + snapshot->name(first.dataset) + ": " + e.what());
    outcomes.clear();
  } catch (...) {
    if (message_) message_("history: " + snapshot->name(first.dataset) + ": failed");
    outcomes.clear();
  }
  outcomes.resize(wanted.size(), HistoryProvider::Outcome::Missing);  // a provider that said too few, or threw: the rest are missing
  // Pause after a load that made a request, and only then: one that returned at once (nothing to ask) is followed by the next.
  network = counted_->requests() > before;
  if (network) {
    const auto planned = planned_.find(wanted.front());
    extra_pause_ = planned != planned_.end() && planned->second.offer ? planned->second.offer->pause : std::chrono::milliseconds(0);
  }
  bool wrote = false, refused = false;
  // No answer at all (every edge Offline) is the provider not answering: the loader pauses. An edge Offline among others that were answered is
  // only asked for again, after the same time, and nothing else waits for it.
  const bool silent = std::all_of(outcomes.begin(), outcomes.end(), [](HistoryProvider::Outcome o) { return o == HistoryProvider::Outcome::Offline; });
  std::vector<std::string> notices = provider->takeNotices();
  const auto after = store_->snapshot();
  std::unique_lock lock(mutex_);
  const auto now = std::chrono::steady_clock::now();
  for (size_t i = 0; i < wanted.size(); i++) {
    const Ask & ask = wanted[i];
    switch (outcomes[i]) {
      case HistoryProvider::Outcome::Refused:
        refused = true;
        break;
      case HistoryProvider::Outcome::Offline:
        if (silent) {
          offline_until_ = now + options_.offline_pause;
          retries.push_back(ask);  // again afterwards
        } else {
          not_before_[ask] = now + options_.offline_pause;
          later.push_back(ask);
        }
        break;
      case HistoryProvider::Outcome::Later:
        not_before_[ask] = now + options_.later_pause;
        later.push_back(ask);
        break;
      case HistoryProvider::Outcome::Missing:
        failed_.insert(ask);
        not_before_.erase(ask);
        break;
      case HistoryProvider::Outcome::Ok:
        not_before_.erase(ask);
        answered(ask, *snapshot, *after, now);
        wrote = true;
        break;
    }
  }
  if (refused) {
    // The provider stops, for every dataset it serves; what is still queued for them is not asked.
    std::unordered_set<std::string> stopped;
    for (const std::string & code : provider->datasets())
      if (const auto key = datasetKey(code)) stopped.insert(text(*key));
    stopped.insert(dataset);
    for (const std::string & code : stopped) blocked_[code] = now + options_.refusal_pause;
    std::erase_if(queue_, [&](const Ask & a) { return stopped.count(datasetCode(a.edge.dataset)) > 0; });
    idle_.notify_all();
  }
  lock.unlock();
  if (message_) {
    for (const std::string & notice : notices) message_("history: " + notice);
    if (refused) message_("history: " + snapshot->name(first.dataset) + " refused the request, stopping it");
  }
  return wrote;
}
