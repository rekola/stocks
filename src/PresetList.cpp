#include "PresetList.h"

#include "Cards.h"
#include "Quotes.h"

std::vector<cellui::StyledLine> presetLines(const Snapshot & snapshot, const std::vector<EdgeKey> & edges, const PresetListScope & scope, int width,
                                            const std::string & ellipsis) {
  using cellui::StyledLine;
  using cellui::TextRole;
  std::vector<StyledLine> lines;
  StyledLine title;
  title.add(scope.title, TextRole::EMPHASIS).add(", " + std::string(info(scope.period).trace), TextRole::QUIET);
  lines.push_back(title);
  if (edges.empty()) {
    lines.push_back(StyledLine("loading: no instruments yet"));
    return lines;
  }
  const size_t p = static_cast<size_t>(scope.period);
  const TopLists lists = topPerformers(snapshot, edges, scope.count, scope.top);
  if (lists.best[p].empty()) {
    lines.push_back(StyledLine().add("no numbers for this period yet", TextRole::QUIET));
    return lines;
  }
  std::vector<std::vector<StyledLine>> rows;
  rows.push_back({StyledLine().add("Symbol", TextRole::QUIET), StyledLine().add("Price", TextRole::QUIET),
                  StyledLine().add(std::string("Change ") + info(scope.period).label, TextRole::QUIET), StyledLine().add("Name", TextRole::QUIET)});
  for (const Performer & performer : lists.best[p]) {
    // The price, the change and the name are the card's, which is the table's: they never disagree.
    const cellui::CardContent card = cardOf(snapshot, performer.edge, scope.period, scope.top.market ? CardScope{scope.top.market, scope.top.filter, scope.top.clock} : CardScope{{}, scope.top.filter, scope.top.clock});
    std::string ticker = snapshot.ticker(performer.edge.base);
    if (ticker.empty()) ticker = card.title;
    rows.push_back({StyledLine().add(ticker, TextRole::STRONG), StyledLine().add(card.value),
                    StyledLine().add(card.change, TextRole::PLAIN, card.accent), StyledLine().add(card.title)});
  }
  for (StyledLine & line : cellui::alignColumns(rows, width, 2, ellipsis, {false, true, true, false})) lines.push_back(std::move(line));
  return lines;
}
