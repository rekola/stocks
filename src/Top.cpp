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
    // A number a source gave for a period its bars reach back over only in part is not of the line the card draws, and is no match for the others' (a
    // listing of three years has ten years from a list, in thousands of per cent): such a group is left out. Only the ones that would be shown are looked at.
    const auto whole = [&](const Performer & performer) {
      const GroupKey group = groupOf(performer.edge);
      const Mix mix = mixOf(snapshot, group, scope.filter, scope.market, now);
      bool partial = false;
      for (const Member & m : mix.members) {
        if (m.state != MemberState::Used) continue;
        const PeriodView v = periodView(snapshot, m.edge, static_cast<Period>(p), false);
        if (isDefined(v.base)) return true;  // a member whose bars reach back the whole period says it
        partial = partial || v.span < 1.0;
      }
      return !partial;  // no bars at all (a price a list says) or a trace that is only a part of the period
    };
    const size_t n = list.size();
    std::vector<Performer> best, worst;
    size_t front = 0;
    for (; front < n && best.size() < count; front++)
      if (whole(list[front])) best.push_back(list[front]);
    for (size_t back = n; back > front && worst.size() < count; back--)
      if (whole(list[back - 1])) worst.push_back(list[back - 1]);  // the worst first
    lists.best[p] = std::move(best);
    lists.worst[p] = std::move(worst);
  }
  return lists;
}
