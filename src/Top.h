#pragma once

#include "model/Group.h"
#include "model/Period.h"
#include "model/Store.h"

#include <array>
#include <vector>

// The top performers: of the groups given, the ones that rose most, and the ones that fell most over each period. The page of cards that shows them is the browser's
// Top context; this is the ranking, which knows no screen.
//
// A group's change is the one a table row has (`groupChange`: what the datasets that count say together), so a card and the row of the same instrument
// agree, and a period for which a group has no number leaves it out of that period's list only. A rate is not a price (its change is in basis points) and
// is never ranked with prices. A group whose bars reach back over only part of a period is not ranked for it, whatever number a source gives
// for that period: the line on its card would not be the one the number is of. Ties are broken by the group's key, so the same data always gives the same page.
struct Performer {
  EdgeKey edge;  // one member of the group, which stands for it (as the edge of a row does)
  double change = kUndefined;  // per cent
};
struct TopLists {
  std::array<std::vector<Performer>, kPeriodCount> best;   // for each period, best first
  std::array<std::vector<Performer>, kPeriodCount> worst;  // the ones that fell most, worst first; never one that is among the best
  std::array<size_t, kPeriodCount> ranked{};              // how many groups had a number for it: what the best are the best of
};

struct TopScope {
  std::optional<MarketId> market;  // only this market's members count (a preset of one market); none: every market's
  DatasetFilter filter;
  TimeFn clock;
};

// The best `count` and the worst `count` (fewer where there are not as many groups) of each period among `edges` (one edge for each group: what a preset lists), best first.
TopLists topPerformers(const Snapshot &, const std::vector<EdgeKey> & edges, size_t count, const TopScope & = {});
