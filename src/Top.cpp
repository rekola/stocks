#include "Top.h"

#include "Quotes.h"

#include <algorithm>

TopLists topPerformers(const Snapshot & snapshot, const std::vector<EdgeKey> & edges, size_t count, const TopScope & scope) {
  TopLists lists;
  if (count == 0) return lists;
  const Timestamp now = scope.clock ? scope.clock() : 0;
  for (const EdgeKey & edge : edges) {
    if (isRate(snapshot, edge)) continue;
    const GroupKey group = groupOf(edge);
    const Mix mix = mixOf(snapshot, group, scope.filter, scope.market, now);
    if (!isDefined(mix.price)) continue;  // nothing says what it costs: no card to show
    for (size_t p = 0; p < kPeriodCount; p++) {
      const double change = groupChange(snapshot, mix, static_cast<Period>(p));
      if (!isDefined(change)) continue;
      lists.best[p].push_back({edge, change});
      lists.ranked[p]++;
    }
  }
  const auto better = [](const Performer & a, const Performer & b) {
    if (a.change != b.change) return a.change > b.change;
    return groupOf(a.edge) < groupOf(b.edge);
  };
  for (size_t p = 0; p < kPeriodCount; p++) {
    auto & list = lists.best[p];
    std::sort(list.begin(), list.end(), better);
    // The losers are the other end of the same order, the worst first, from what the winners left.
    const size_t keep = std::min(count, list.size());
    const size_t lose = std::min(count, list.size() - keep);
    lists.worst[p].assign(list.rbegin(), list.rbegin() + static_cast<std::ptrdiff_t>(lose));
    list.resize(keep);
  }
  return lists;
}
