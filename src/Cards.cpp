#include "Cards.h"

#include "Quotes.h"

#include <algorithm>
#include <set>

namespace {

// "Nasdaq Helsinki" for a card of one market or of an instrument that is on one; else how many the numbers are made from.
std::string whereText(const Snapshot & snapshot, const Mix & mix, std::optional<MarketId> market) {
  if (market) return snapshot.name(NodeRef(*market));
  std::set<MarketId> markets;
  for (const Member & m : mix.members)
    if (m.state == MemberState::Used) markets.insert(m.edge.market);
  if (markets.size() == 1) return snapshot.name(NodeRef(*markets.begin()));
  return markets.empty() ? std::string() : std::to_string(markets.size()) + " markets";
}

}  // namespace

cellui::CardContent cardOf(const Snapshot & snapshot, const EdgeKey & edge, Period period, const CardScope & scope, const Mix * given) {
  const GroupKey group = groupOf(edge);
  Mix own;
  if (!given) own = mixOf(snapshot, group, scope.filter, scope.market, scope.clock ? scope.clock() : 0);
  const Mix & mix = given ? *given : own;
  const PeriodView view = groupPeriodView(snapshot, group, period, true, scope.filter, &mix);

  cellui::CardContent card;
  const std::string ticker = snapshot.ticker(edge.base);
  card.title = snapshot.name(NodeRef(edge.base));
  if (card.title.empty()) card.title = ticker;
  const std::string where = whereText(snapshot, mix, scope.market);
  card.subtitle = ticker + (where.empty() ? "" : " · " + where);

  if (isDefined(mix.price)) {
    card.value = priceText(snapshot, edge, mix.price);
    if (!view.rate) card.value += " " + snapshot.symbol(edge.quote);
  }
  // The change is the one the table sorts by (what the datasets say of the period), which is there before any history is loaded.
  const double change = groupChange(snapshot, mix, period);
  card.change = changeText(change, view.rate);
  card.accent = trendColor(change);
  card.trace = view.closes;
  card.light = view.light;
  card.trace_span = view.span;
  return card;
}
