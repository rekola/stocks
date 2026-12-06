#include "load/Planner.h"

#include <algorithm>
#include <limits>
#include <tuple>

namespace load {

bool servesDataset(const Offer & o, const EdgeKey & edge) {
  for (const std::string & code : o.datasets)
    if (const auto key = datasetKey(code))
      if (key->value == edge.dataset.value) return true;
  return false;
}

bool usableFor(const Offer & o, const Snapshot & snapshot, const EdgeKey & edge) {
  return servesDataset(o, edge) && (!o.serves || o.serves(snapshot, edge));
}

bool usable(const Offer & o, const Snapshot & snapshot, const EdgeKey & edge, Period period) {
  if (!usableFor(o, snapshot, edge)) return false;
  if (!o.fills.empty()) return std::find(o.fills.begin(), o.fills.end(), period) != o.fills.end();
  const std::vector<Resolution> reads = readsOf(period);
  return std::any_of(o.gives.begin(), o.gives.end(), [&](Resolution r) { return std::find(reads.begin(), reads.end(), r) != reads.end(); });
}

NewestBar newestFromQuotes(const Snapshot & snapshot, Timestamp now) {
  return [&snapshot, now](const EdgeKey & edge) {
    const auto quote = snapshot.quote(edge);
    return dayNumberOfInstant(quote && quote->time != 0 ? quote->time : now);
  };
}

CoverageView coverageOf(const Snapshot & snapshot) {
  return [&snapshot](const EdgeKey & edge, Resolution r) { return snapshot.coverage(edge, r); };
}

Gap gapOf(const EdgeKey & edge, Period period, Resolution feed, const CoverageView & coverage, const Record & record, const NewestBar & newest,
          const Freshness & fresh, Timestamp now) {
  const int64_t days = info(period).days;
  return gapBetween(edge, feed, {days, days / 3, 0}, coverage, record, newest, fresh, now);
}

namespace {
Gap gapInner(const EdgeKey & edge, Resolution feed, Depth depth, const CoverageView & coverage, const Record & record, const NewestBar & newest,
             const Freshness & fresh, Timestamp now) {
  const int64_t days = depth.days;
  const int64_t newestDay = newest(edge);
  const auto c = coverage(edge, feed);
  if (!c || c->count == 0) return {GapKind::Reach, feed, newestDay - days + 1, newestDay};
  const int64_t firstDay = dayOfKey(feed, c->first_key), lastDay = dayOfKey(feed, c->last_key);
  const int64_t end = std::max(newestDay, lastDay), start = end - days + 1;
  if (depth.walk > 0) {
    // A walk back: the days below the first bar, a range at a time, until what was found empty runs far enough, or all the way (nothing older to be had).
    const int64_t below = firstDay - 1, low = record.emptyRunBelow(edge, feed, below);
    if (low != std::numeric_limits<int64_t>::min() && below - low + 1 < kWalkEmptyDays) return {GapKind::Reach, feed, low - depth.walk, low - 1, true};
  } else if (firstDay > start + depth.slack && !record.empty(edge, feed, start, firstDay - 1)) {
    // Reach: the first bar is later than the period's start by more than a third of it (the rule of periodCovered()), unless nothing older is to be had.
    return {GapKind::Reach, feed, start, firstDay - 1};
  }
  // The end: the last bar is older than the newest there should be by more than a weekend or a holiday.
  // (A weekly bar is keyed by the first day of its week, so its key is up to six days behind the day it stands for.)
  const int64_t late = kEndTolerance + (feed == Resolution::Week ? 6 : 0);
  if (newestDay - lastDay > late && !record.empty(edge, feed, lastDay + 1, newestDay)) return {GapKind::End, feed, lastDay + 1, newestDay};
  // A hole inside: the deficit has grown past the tolerance since the record's mark. Read from the coverage alone.
  if (feed == Resolution::Day || feed == Resolution::Week) {
    const auto mark = record.mark(edge, feed);
    const uint32_t accepted = mark ? mark->deficit : 0, tolerance = feed == Resolution::Day ? kDailyHoleTolerance : kWeeklyHoleTolerance;
    if (queueDeficit(feed, *c) > accepted + tolerance)
      return {GapKind::Hole, feed, mark && mark->has_bars ? dayOfKey(feed, mark->last_key) : firstDay, lastDay};
  }
  // Stale: the record's time, never the queue's `fetched`, which a list writing today's bar moves.
  if (fresh.kind == Freshness::Kind::Lasts) {
    const auto mark = record.mark(edge, feed);
    if (!mark || now - mark->answered >= fresh.good.count()) return {GapKind::Stale, feed, start, end};
  }
  return {};
}
}  // namespace

Gap gapBetween(const EdgeKey & edge, Resolution feed, Depth depth, const CoverageView & coverage, const Record & record, const NewestBar & newest,
               const Freshness & fresh, Timestamp now) {
  Gap g = gapInner(edge, feed, depth, coverage, record, newest, fresh, now);
  g.depth = depth;
  return g;
}

namespace {

int64_t spanDays(const Offer & o) { return std::max<int64_t>(1, o.span.count() / 86400); }

struct Choice {
  size_t offer = 0;
  Gap gap;
  bool reaches = false;
};

}  // namespace

std::vector<Task> plan(const std::vector<Need> & needs, const Snapshot & snapshot, const CoverageView & coverage, const Record & record,
                       const std::vector<Offer> & offers, const Memory & memory, const NewestBar & newest, Timestamp now) {
  std::vector<size_t> order(needs.size());
  for (size_t i = 0; i < order.size(); i++) order[i] = i;
  std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return needs[a].tier < needs[b].tier; });

  std::vector<Task> tasks;
  std::unordered_map<size_t, std::vector<size_t>> open;  // the tasks of each offer, the last one the open one
  const Timestamp wait = memory.offline_until > now ? memory.offline_until : 0;
  for (size_t index : order) {
    const Need & need = needs[index];
    const bool everything = need.goal == Goal::Everything;
    if (!everything && memory.unmet.count({need.edge, need.period})) continue;
    const auto waiting = memory.not_before.find(need.edge);
    if (waiting != memory.not_before.end() && waiting->second > now) continue;
    const PeriodInfo & in = info(need.period);
    std::optional<Choice> best;
    bool met = false, pending = false;
    const int64_t newestDay = newest(need.edge);
    std::vector<Resolution> feeds;
    if (everything) feeds = {need.feed};
    else feeds.assign(in.feeds.begin(), in.feeds.begin() + static_cast<std::ptrdiff_t>(in.primary));
    for (size_t f = 0; f < feeds.size() && !met && !pending; f++) {
      const Resolution feed = feeds[f];
      std::vector<size_t> candidates;
      for (size_t i = 0; i < offers.size(); i++) {
        const Offer & o = offers[i];
        if (std::find(o.gives.begin(), o.gives.end(), feed) == o.gives.end() || !(everything ? usableFor(o, snapshot, need.edge) : usable(o, snapshot, need.edge, need.period))) continue;
        if (memory.stopped.count(o.adapter)) continue;
        const Ask ask{need.edge, o.adapter, o.id};
        if (memory.in_flight.count(ask)) pending = true;
        if (memory.missing.count(ask)) continue;
        candidates.push_back(i);
      }
      if (pending) break;
      // Staleness is the cheapest candidate's to judge: what is asked for is what it gives.
      Freshness fresh = Freshness::settled();
      if (!candidates.empty()) fresh = offers[*std::min_element(candidates.begin(), candidates.end(), [&](size_t a, size_t b) { return offers[a].cost < offers[b].cost; })].freshness;
      Depth depth{in.days, in.days / 3, 0};
      if (everything) {
        // As deep as the adapters can give: the longest span, and a walk back where one takes a range.
        depth = {1, 7, 0};
        for (size_t i : candidates) {
          depth.days = std::max(depth.days, spanDays(offers[i]));
          if (offers[i].byRange) depth.walk = std::max(depth.walk, spanDays(offers[i]));
        }
      }
      const Gap gap = gapBetween(need.edge, feed, depth, coverage, record, newest, fresh, now);
      if (gap.kind == GapKind::None) {
        met = true;
        break;
      }
      const int64_t needed = gap.ranged ? gap.to_day - gap.from_day + 1 : newestDay - gap.from_day + 1 + kSpanMargin;
      for (size_t i : candidates) {
        const Offer & o = offers[i];
        if (gap.ranged && !o.byRange) continue;
        // The offers that read what this feed holds and are for its gap: a staleness is for the offer whose freshness it is.
        if (gap.kind == GapKind::Stale && o.freshness.kind != Freshness::Kind::Lasts) continue;
        const Choice c{i, gap, spanDays(o) >= needed};
        const auto better = [&](const Choice & a, const Choice & b) {  // is a better than b
          if (a.reaches != b.reaches) return a.reaches;
          if (a.reaches) return std::tie(offers[a.offer].cost, offers[a.offer].span) < std::tie(offers[b.offer].cost, offers[b.offer].span);
          return std::make_tuple(offers[b.offer].span, offers[a.offer].cost) < std::make_tuple(offers[a.offer].span, offers[b.offer].cost);
        };
        if (!best || better(c, *best)) best = c;
      }
    }
    if (met || pending || !best) continue;

    // One task for the edges of an offer, at most `edgesPerRequest`, in the order they are wanted; an edge is in an offer's tasks once.
    const Offer & offer = offers[best->offer];
    bool placed = false;
    for (size_t t : open[best->offer])
      if (std::find(tasks[t].edges.begin(), tasks[t].edges.end(), need.edge) != tasks[t].edges.end()) placed = true;
    if (placed) continue;
    const size_t limit = std::max<size_t>(1, offer.edgesPerRequest);
    if (open[best->offer].empty() || tasks[open[best->offer].back()].edges.size() >= limit) {
      Task t;
      t.offer = best->offer;
      t.tier = need.tier;
      t.not_before = wait;
      open[best->offer].push_back(tasks.size());
      tasks.push_back(std::move(t));
    }
    Task & task = tasks[open[best->offer].back()];
    task.edges.push_back(need.edge);
    task.gaps.push_back(best->gap);
    task.tiers.push_back(need.tier);
    task.tier = std::min(task.tier, need.tier);
  }
  std::stable_sort(tasks.begin(), tasks.end(), [](const Task & a, const Task & b) { return a.tier < b.tier; });
  return tasks;
}

}  // namespace load
