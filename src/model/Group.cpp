#include "model/Group.h"

#include "model/Dates.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <optional>

std::vector<EdgeKey> membersOf(const Snapshot & snapshot, const GroupKey & group, std::optional<MarketId> market) {
  std::vector<EdgeKey> out;
  for (const EdgeKey & e : snapshot.edgesOf(group.base))  // sorted by market, base, quote, dataset
    if (e.quote == group.quote && (!market || e.market == *market) && snapshot.listed(e)) out.push_back(e);
  return out;
}

namespace {

double median(std::vector<double> & v) {
  const size_t mid = v.size() / 2;
  std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(mid), v.end());
  const double upper = v[mid];
  if (v.size() % 2 == 1) return upper;
  return (*std::max_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(mid)) + upper) / 2;
}

std::vector<double> defined(const std::vector<double> & values) {
  std::vector<double> out;
  out.reserve(values.size());
  for (double v : values)
    if (isDefined(v)) out.push_back(v);
  return out;
}

}  // namespace

double combine(std::vector<double> values) {
  values = defined(values);
  if (values.empty()) return kUndefined;
  if (values.size() == 2) return (values[0] + values[1]) / 2;
  return median(values);
}

double disagreement(const std::vector<double> & values) {
  const std::vector<double> v = defined(values);
  if (v.size() < 2) return kUndefined;
  const double c = combine(v);
  if (c == 0) return kUndefined;
  std::vector<double> distance;
  distance.reserve(v.size());
  for (double x : v) distance.push_back(std::abs(x - c));
  return median(distance) / std::abs(c);
}

Timeliness timelinessOf(const Snapshot & snapshot, DatasetId dataset) {
  const std::string said = snapshot.said(NodeRef(dataset), predicate::timeliness);
  return said == "realtime" ? Timeliness::Realtime : said == "delayed" ? Timeliness::Delayed : said == "daily" ? Timeliness::Daily : Timeliness::Unknown;
}

Timestamp systemNow() { return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }

Mix mixOf(const Snapshot & snapshot, const GroupKey & group, const DatasetFilter & filter, std::optional<MarketId> market, Timestamp now) {
  Mix mix;
  for (const EdgeKey & e : membersOf(snapshot, group, market)) {
    Member m;
    m.edge = e;
    const std::optional<Quote> quote = snapshot.quote(e);
    if (quote && isDefined(quote->last)) {
      m.price = quote->last;
      m.time = quote->time;
    }
    if (filter && !filter(e.dataset)) m.state = MemberState::Off;
    else if (!isDefined(m.price)) m.state = MemberState::NoPrice;
    else {
      m.state = MemberState::Used;
    }
    m.timeliness = timelinessOf(snapshot, e.dataset);
    mix.members.push_back(m);
  }
  if (now == 0) now = systemNow();
  // The fastest kind that has a member that counts and is not long dead (a realtime dataset that stopped days ago does not hide the others).
  std::optional<Timestamp> overall;
  for (const Member & m : mix.members)
    if (m.state == MemberState::Used && m.time != 0) overall = overall ? std::max(*overall, m.time) : m.time;
  // The newest of those that decide what is live: the kind chosen and the ones that say nothing of theirs.
  auto newestOf = [&](std::optional<Timeliness> kind) {
    std::optional<Timestamp> t;
    for (const Member & m : mix.members)
      if (m.state == MemberState::Used && m.time != 0 && (m.timeliness == Timeliness::Unknown || !kind || m.timeliness == *kind)) t = t ? std::max(*t, m.time) : m.time;
    return t;
  };
  std::optional<Timeliness> kind;  // the fastest kind that has a member that is not long dead (a realtime dataset that stopped days ago hides nothing)
  for (Timeliness k : {Timeliness::Realtime, Timeliness::Delayed, Timeliness::Daily}) {
    bool any = false;
    for (const Member & m : mix.members) any = any || (m.state == MemberState::Used && m.timeliness == k && (m.time == 0 || !overall || *overall - m.time <= kClosedWindow));
    if (any) {
      kind = k;
      break;
    }
  }
  const std::optional<Timestamp> newest = newestOf(kind);
  // A realtime kind is live within a minute, delayed ones (and where nothing says) within an hour; a daily one never is, its time is a date.
  const int64_t live = kind && *kind == Timeliness::Daily ? -1 : kind && *kind == Timeliness::Realtime ? kRealtimeWindow : kDelayedWindow;
  const int64_t window = newest && live >= 0 && now - *newest <= live ? live : kClosedWindow;
  std::vector<double> prices;
  for (Member & m : mix.members) {
    if (m.state != MemberState::Used) continue;
    if (kind && m.timeliness != Timeliness::Unknown && m.timeliness != *kind) m.state = m.time != 0 && overall && *overall - m.time > kClosedWindow ? MemberState::Stale : MemberState::Behind;
    else if (m.time != 0 && newest && *newest - m.time > window) m.state = MemberState::Stale;  // a time of 0 is not known: not stale
    if (m.state == MemberState::Used) prices.push_back(m.price);
  }
  mix.used = prices.size();
  mix.price = combine(prices);
  mix.disagreement = disagreement(prices);
  for (Member & m : mix.members)
    if (isDefined(m.price) && isDefined(mix.price) && mix.price != 0) m.offset = m.price / mix.price - 1;
  return mix;
}

double groupChange(const Snapshot & snapshot, const GroupKey & group, Period period, const DatasetFilter & filter) {
  return groupChange(snapshot, mixOf(snapshot, group, filter), period);
}

namespace {

// How early a kind of dataset is to be taken where the ones that make the price have nothing for a period (an unknown one is as good as a delayed one).
int rankOf(Timeliness t) { return t == Timeliness::Realtime ? 0 : t == Timeliness::Daily ? 2 : 1; }

// The members whose own numbers a period is made of: the ones that count and have something for it, and where none does (a realtime price that has
// no history: the longer the period, the fewer datasets reach it) the members that were left out for being of another kind or stale, the fastest kind
// of them that has. The price is the one of the members that count, and what a period says of it is from whoever has it.
template <class Has>
std::vector<const Member *> membersWith(const Mix & mix, Has has) {
  std::vector<const Member *> out;
  for (const Member & m : mix.members)
    if (m.state == MemberState::Used && has(m)) out.push_back(&m);
  if (!out.empty()) return out;
  int best = 3;
  for (const Member & m : mix.members)
    if ((m.state == MemberState::Behind || m.state == MemberState::Stale) && has(m)) best = std::min(best, rankOf(m.timeliness));
  for (const Member & m : mix.members)
    if ((m.state == MemberState::Behind || m.state == MemberState::Stale) && rankOf(m.timeliness) == best && has(m)) out.push_back(&m);
  return out;
}

}  // namespace

std::optional<int64_t> startDayOf(const Snapshot & snapshot, InstrumentId instrument) {
  const std::optional<TripleValue> v = snapshot.attribute(NodeRef(instrument), predicate::startDay);
  return v ? asInteger(*v) : std::nullopt;
}

namespace {

// Whether the group is younger than the period, so that a number for the whole period cannot be its own: whatever a source says for such a period is of
// another time (Nordnet gives the ten years of a listing of five as 3895100 %), and a line drawn beside it covers a part of the period only.
// Said by the instrument's start day where one is known (the period begins before it, by more than a third of the period, as for bars), and for the
// 3 and 10 years also by the bars: the members' bars for the period start too late and none of them reaches back far enough. A period no member has
// bars for says nothing about it (the loader has not got there, or only a list says the number), so the source's number is all there is.
bool youngerThan(const Snapshot & snapshot, const Mix & mix, Period period) {
  if (period == Period::Day) return false;
  const PeriodInfo & in = info(period);
  int64_t last = 0;
  std::optional<int64_t> start;
  for (const Member & m : mix.members) {
    if (const std::optional<Quote> q = snapshot.quote(m.edge); q && q->time != 0) last = std::max(last, dayNumberOfInstant(q->time));
    if (const std::optional<int64_t> s = startDayOf(snapshot, m.edge.base)) start = start ? std::min(*start, *s) : *s;
  }
  if (start && last != 0 && *start > last - in.days + 1 + in.days / 3) return true;
  if (period != Period::Year3 && period != Period::Year10) return false;  // the bars of the shorter periods may be only what a run has seen live
  bool partial = false;
  for (const Member & m : mix.members) {
    if (m.state != MemberState::Used && m.state != MemberState::Behind && m.state != MemberState::Stale) continue;
    const PeriodView v = periodView(snapshot, m.edge, period, false);
    if (isDefined(v.base)) return false;
    partial = partial || v.span < 1.0;
  }
  return partial;
}

}  // namespace

double groupChange(const Snapshot & snapshot, const Mix & mix, Period period) {
  std::vector<double> changes;
  for (const Member * m : membersWith(mix, [&](const Member & x) { return isDefined(snapshot.changes(x.edge).pct[static_cast<size_t>(period)]); }))
    changes.push_back(snapshot.changes(m->edge).pct[static_cast<size_t>(period)]);
  if (!changes.empty() && youngerThan(snapshot, mix, period)) return kUndefined;
  return combine(changes);
}

double groupRange(const Snapshot & snapshot, const Mix & mix, Period period, bool high) {
  const auto of = [&](const Member & m) {
    const Ranges r = snapshot.ranges(m.edge);
    return (high ? r.high : r.low)[static_cast<size_t>(period)];
  };
  std::vector<double> values;
  for (const Member * m : membersWith(mix, [&](const Member & x) { return isDefined(of(x)); })) values.push_back(of(*m));
  return combine(values);
}

double groupBidAsk(const Snapshot & snapshot, const Mix & mix, bool bid) {
  std::vector<double> values;
  for (const Member & m : mix.members) {
    if (m.state != MemberState::Used) continue;
    if (const std::optional<Quote> q = snapshot.quote(m.edge)) values.push_back(bid ? q->bid : q->ask);
  }
  return combine(values);
}

double groupTraded(const Snapshot & snapshot, const Mix & mix, Period period) {
  std::vector<double> values;
  for (const Member & m : mix.members)
    if (m.state == MemberState::Used) values.push_back(snapshot.ranges(m.edge).traded[static_cast<size_t>(period)]);
  return combine(values);
}

PeriodView groupPeriodView(const Snapshot & snapshot, const GroupKey & group, Period period, bool withTrace, const DatasetFilter & filter, const Mix * given) {
  const Mix own = given ? Mix{} : mixOf(snapshot, group, filter);
  const Mix & mix = given ? *given : own;
  // The views of the members that count and have the period; none of them has it: the fastest kind of the others that has (see `membersWith`).
  std::vector<PeriodView> views;
  std::vector<PeriodView> seen(mix.members.size());
  std::vector<bool> read(mix.members.size(), false);
  const auto viewOf = [&](const Member & m) -> const PeriodView & {
    const size_t i = static_cast<size_t>(&m - mix.members.data());
    if (!read[i]) {
      seen[i] = periodView(snapshot, m.edge, period, withTrace);
      read[i] = true;
    }
    return seen[i];
  };
  for (const Member * m : membersWith(mix, [&](const Member & x) { const PeriodView & v = viewOf(x); return v.hasChange() || !v.closes.empty(); })) views.push_back(viewOf(*m));
  if (views.empty()) return {};
  if (views.size() == 1) return std::move(views[0]);  // sources is 1, its own

  PeriodView out;
  out.rate = views[0].rate;  // one unit for the group
  out.sources = views.size();
  out.dated = true;
  out.span = 0;
  std::vector<double> bases, lasts, highs, lows;
  for (const PeriodView & v : views) {
    out.primary = out.primary || v.primary;
    out.dated = out.dated && v.dated;
    out.span = std::max(out.span, v.span);
    out.time = std::max(out.time, v.time);
    if (v.bar > 0) out.bar = out.bar > 0 ? std::min(out.bar, v.bar) : v.bar;  // the union of the members' times is as fine as the finest
    bases.push_back(v.base);
    lasts.push_back(v.last);
    highs.push_back(v.high);
    lows.push_back(v.low);
  }
  out.base = combine(bases);
  out.last = combine(lasts);
  out.high = combine(highs);
  out.low = combine(lows);
  if (!withTrace) return out;

  // The trace: at each time any member has a bar, the members' closes made one.
  std::vector<Timestamp> times;
  bool volumes = false;
  for (const PeriodView & v : views) {
    times.insert(times.end(), v.times.begin(), v.times.end());
    volumes = volumes || !v.volumes.empty();
  }
  std::sort(times.begin(), times.end());
  times.erase(std::unique(times.begin(), times.end()), times.end());
  // A member's last close is carried over only as far as it is still live: an hour, or four of its own bars where they are further apart (daily bars
  // over a holiday; four days at least), so a market that has closed does not stay in the median while another trades on.
  std::vector<int64_t> reach(views.size(), kDelayedWindow);
  for (size_t i = 0; i < views.size(); i++) {
    if (views[i].dated) reach[i] = 4 * 86400;  // a bar is a day: a market that was shut for a holiday is carried over it
    if (views[i].times.size() > 1) reach[i] = std::max<int64_t>(reach[i], 4 * (views[i].times.back() - views[i].times.front()) / static_cast<int64_t>(views[i].times.size() - 1));
  }
  std::vector<size_t> at(views.size(), 0);  // the member's next bar to look at
  std::vector<double> values, traded;
  for (Timestamp t : times) {
    values.clear();
    traded.clear();
    float bright = 0;
    for (size_t i = 0; i < views.size(); i++) {
      const PeriodView & v = views[i];
      while (at[i] < v.times.size() && v.times[at[i]] <= t) at[i]++;
      if (at[i] == 0) continue;  // not begun
      const size_t bar = at[i] - 1;
      if (t - v.times[bar] > reach[i]) continue;  // it has stopped: no longer what the others say
      values.push_back(v.closes[bar]);
      if (v.times[bar] != t) continue;  // carried over from an earlier bar: no volume of its own here
      if (bar < v.volumes.size() && isDefined(v.volumes[bar])) traded.push_back(v.volumes[bar]);
      if (bar < v.light.size()) bright = std::max(bright, v.light[bar]);
    }
    out.times.push_back(t);
    out.closes.push_back(static_cast<float>(combine(values)));
    const double spread = disagreement(values);
    out.spread.push_back(isDefined(spread) ? static_cast<float>(spread) : 0.0f);
    if (volumes) {
      double sum = 0;
      for (double x : traded) sum += x;
      out.volumes.push_back(traded.empty() ? kUndefined : sum);
      out.light.push_back(bright);
    }
  }
  return out;
}
