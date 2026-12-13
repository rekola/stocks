#include "PresetList.h"

#include "Quotes.h"

std::vector<cellui::StyledLine> presetLines(const Snapshot & snapshot, const std::vector<EdgeKey> & edges, const PresetListScope & scope, int width, int columns,
                                            const std::string & ellipsis) {
  std::vector<cellui::StyledLine> lines;
  if (edges.empty()) {
    lines.emplace_back("loading: no instruments yet");
    return lines;
  }
  const TopLists lists = topPerformers(snapshot, edges, scope.count, scope.top);
  for (Period period : scope.periods) {
    const size_t p = static_cast<size_t>(period);
    cellui::StyledLine heading;
    heading.add(info(period).trace, cellui::TextRole::EMPHASIS);
    if (lists.best[p].empty()) {
      heading.add("  no numbers for this period yet", cellui::TextRole::QUIET);
      lines.push_back(heading);
      continue;
    }
    heading.add("  of " + std::to_string(lists.ranked[p]), cellui::TextRole::QUIET);
    lines.push_back(heading);
    std::vector<cellui::StyledLine> cells;
    for (const Performer & performer : lists.best[p]) {
      cellui::StyledLine cell;
      std::string ticker = snapshot.ticker(performer.edge.base);
      std::string name = snapshot.name(NodeRef(performer.edge.base));
      if (ticker.empty()) ticker = name;
      cell.add(ticker, cellui::TextRole::STRONG);
      const std::optional<cellui::Color> colour = trendColor(performer.change);
      cellui::StyledSpan change{"  " + changeText(performer.change, false), cellui::TextRole::PLAIN, colour};
      cell.spans.push_back(std::move(change));
      if (!name.empty() && name != ticker) cell.add("  " + name, cellui::TextRole::QUIET);
      cells.push_back(std::move(cell));
    }
    for (cellui::StyledLine & line : cellui::flowColumns(cells, width, columns, 2, ellipsis)) lines.push_back(std::move(line));
  }
  return lines;
}
