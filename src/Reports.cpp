#include "Reports.h"

#include "AttributeView.h"
#include "InstrumentLookup.h"
#include "News.h"
#include "Operations.h"
#include "Positions.h"
#include "Quotes.h"
#include "SourceStatus.h"
#include "TransactionsView.h"
#include "model/Dates.h"
#include "portfolio/Portfolio.h"

#include <algorithm>
#include <cmath>
#include <set>

using cellui::StyledLine;
using cellui::TextRole;

namespace reports {

namespace {

StyledLine quiet(const std::string & text) { return StyledLine().add(text, TextRole::QUIET); }
StyledLine title(const std::string & text, const std::string & more = {}) {
  StyledLine line;
  line.add(text, TextRole::EMPHASIS);
  if (!more.empty()) line.add(", " + more, TextRole::QUIET);
  return line;
}
void append(Lines & into, Lines more) {
  for (StyledLine & line : more) into.push_back(std::move(line));
}
std::string timeOf(Timestamp t) { return NewsTable::timeText(t); }

}  // namespace

Lines portfolioList(const Snapshot & snapshot, const Layout & layout) {
  Lines lines;
  const std::vector<PortfolioId> ids = snapshot.portfolios();
  lines.push_back(title("Portfolios"));
  if (ids.empty()) {
    lines.push_back(quiet("none yet: new-portfolio NAME CURRENCY makes one"));
    return lines;
  }
  std::vector<std::vector<StyledLine>> rows;
  rows.push_back({quiet("Name"), quiet("Currency"), quiet("Positions"), quiet("Transactions"), quiet("Value")});
  const auto shared = std::make_shared<const Snapshot>(snapshot);
  for (PortfolioId id : ids) {
    const Positions positions(shared, id);
    const portfolio::Valuation & valuation = positions.valuation();
    const std::string value = positions.rowCount() == 0 ? "-" : fixed(valuation.total, 2) + (valuation.incomplete ? " (incomplete)" : "");
    rows.push_back({StyledLine().add(snapshot.name(NodeRef(id)), TextRole::STRONG), StyledLine(unitCode(snapshot, valuation.currency)),
                    StyledLine(std::to_string(positions.rowCount())), StyledLine(std::to_string(transactionCount(snapshot, id))), StyledLine(value)});
  }
  append(lines, cellui::alignColumns(rows, layout.width, 2, layout.ellipsis, {false, false, true, true, true}));
  return lines;
}

Lines holdings(std::shared_ptr<const Snapshot> snapshot, PortfolioId id, Period period, const TimeFn & clock, const Layout & layout) {
  Lines lines;
  const auto all = snapshot->portfolios();
  if (!id.valid() || std::find(all.begin(), all.end(), id) == all.end()) {
    lines.push_back(StyledLine("No such portfolio (show-portfolios lists them)"));
    return lines;
  }
  Positions positions(snapshot, id, nullptr, clock);
  positions.setPeriod(period);
  lines.push_back(title(positions.summary(), info(period).trace));
  if (positions.rowCount() == 0) return lines;
  std::vector<std::vector<StyledLine>> rows;
  rows.push_back({quiet("Symbol"), quiet("Name"), quiet("Quantity"), quiet("Avg cost"), quiet("Price"), quiet(positions.valueTitle()), quiet("Weight"), quiet("P&L"),
                  quiet("P&L %"), quiet(std::string("Change ") + info(period).label)});
  const int columns[] = {Positions::SYMBOL, Positions::NAME, Positions::QUANTITY, Positions::COST, Positions::PRICE, Positions::VALUE,
                         Positions::WEIGHT, Positions::PROFIT, Positions::PROFIT_PERCENT, Positions::CHANGE};
  for (int r = 0; r < positions.rowCount(); r++) {
    std::vector<StyledLine> row;
    for (int c : columns) {
      StyledLine cell;
      const std::string text = positions.text(r, c);
      if (c == Positions::SYMBOL) cell.add(text, TextRole::STRONG);
      else if (c == Positions::PROFIT || c == Positions::PROFIT_PERCENT || c == Positions::CHANGE) cell.add(text, TextRole::PLAIN, positions.color(r, c));
      else cell.add(text);
      row.push_back(std::move(cell));
    }
    rows.push_back(std::move(row));
  }
  append(lines, cellui::alignColumns(rows, layout.width, 2, layout.ellipsis, {false, false, true, true, true, true, true, true, true, true}));
  return lines;
}

Lines transactions(const Snapshot & snapshot, PortfolioId id, const std::optional<GroupKey> & only, const Layout & layout) {
  Lines lines;
  const auto all = snapshot.portfolios();
  if (!id.valid() || std::find(all.begin(), all.end(), id) == all.end()) {
    lines.push_back(StyledLine("No such portfolio (show-portfolios lists them)"));
    return lines;
  }
  const std::string name = snapshot.name(NodeRef(id));
  const LedgerKey ledger{id, portfolio::ledgerOf(snapshot, id)};
  std::vector<GroupKey> positions;
  {
    std::set<GroupKey> seen;
    for (const portfolio::Transaction & t : snapshot.transactions(ledger)) {
      const GroupKey g{t.instrument, t.quote};
      if (only && !(*only == g)) continue;
      if (seen.insert(g).second) positions.push_back(g);
    }
  }
  lines.push_back(title("Transactions of " + name));
  if (positions.empty()) {
    lines.push_back(quiet(only ? "none for " + describeGroup(snapshot, *only) : "none yet: buy records the first"));
    return lines;
  }
  for (const GroupKey & g : positions) {
    const TransactionTable table = buildTransactionTable(snapshot, id, g.base, g.quote);
    std::string label = snapshot.ticker(g.base);
    if (label.empty()) label = snapshot.name(NodeRef(g.base));
    lines.push_back(StyledLine().add(label, TextRole::STRONG).add("  " + describeGroup(snapshot, g) + "; prices in " + table.currency, TextRole::QUIET));
    std::vector<std::vector<StyledLine>> rows;
    std::vector<StyledLine> head;
    std::vector<bool> right;
    for (int c = 0; c < TransactionTable::COLUMN_COUNT; c++) {
      head.push_back(quiet(TransactionTable::heading(static_cast<TransactionTable::Column>(c))));
      right.push_back(TransactionTable::numeric(static_cast<TransactionTable::Column>(c)));
    }
    rows.push_back(std::move(head));
    for (const TransactionTable::Row & row : table.rows) {
      std::vector<StyledLine> cells;
      for (int c = 0; c < TransactionTable::COLUMN_COUNT; c++) cells.push_back(StyledLine(row.cells[c]));
      if (!row.refused.empty()) cells.back() = StyledLine(row.cells[TransactionTable::NOTE] + (row.cells[TransactionTable::NOTE].empty() ? "" : " ") + "[left out: " + row.refused + "]");
      rows.push_back(std::move(cells));
    }
    append(lines, cellui::alignColumns(rows, layout.width, 2, layout.ellipsis, right));
  }
  return lines;
}

Lines info(const Snapshot & snapshot, const GroupKey & group, const TimeFn & clock, const Layout & layout) {
  Lines lines;
  const std::vector<EdgeKey> members = membersOf(snapshot, group);
  if (members.empty()) {
    lines.push_back(StyledLine("Nothing is known of " + describeGroup(snapshot, group) + " yet"));
    return lines;
  }
  const Mix mix = mixOf(snapshot, group, {}, std::nullopt, clock ? clock() : 0);
  std::string label = snapshot.ticker(group.base);
  if (label.empty()) label = snapshot.name(NodeRef(group.base));
  lines.push_back(title("Info: " + label));
  const int predicate_cols = 22;
  const int value_cols = std::max(20, layout.width - predicate_cols - 2);
  for (const InfoSection & section : buildInfo(snapshot, members.front(), &mix)) {
    if (section.rows.empty()) continue;
    lines.push_back(StyledLine());
    lines.push_back(StyledLine().add(section.title, TextRole::STRONG));
    for (const InfoRow & row : section.rows) {
      const std::vector<std::string> wrapped = wrapText(row.value.text, value_cols);
      for (size_t i = 0; i < wrapped.size(); i++) {
        std::string key = i == 0 ? row.predicate : "";
        if (static_cast<int>(key.size()) > predicate_cols) key = key.substr(0, static_cast<size_t>(predicate_cols));
        key.resize(static_cast<size_t>(predicate_cols), ' ');
        lines.push_back(StyledLine().add("  " + key, TextRole::QUIET).add(wrapped[i]));
      }
    }
  }
  return lines;
}

Lines sourceStatus(const std::vector<SourceRunner::Status> & statuses, int64_t now, const Layout & layout) {
  Lines lines;
  lines.push_back(title("Data sources"));
  if (statuses.empty()) {
    lines.push_back(quiet("no data sources are running"));
    return lines;
  }
  const SourceStatusTable table = buildSourceStatusTable(statuses, now);
  std::vector<std::vector<StyledLine>> rows;
  std::vector<StyledLine> head;
  for (int c = 0; c < SourceStatusTable::COLUMN_COUNT; c++) head.push_back(quiet(SourceStatusTable::heading(static_cast<SourceStatusTable::Column>(c))));
  rows.push_back(std::move(head));
  for (const SourceStatusTable::Row & row : table.rows) {
    std::vector<StyledLine> cells;
    for (int c = 0; c < SourceStatusTable::COLUMN_COUNT; c++)
      cells.push_back(c == SourceStatusTable::SOURCE ? StyledLine().add(row.cells[c], TextRole::STRONG) : StyledLine(row.cells[c]));
    rows.push_back(std::move(cells));
  }
  append(lines, cellui::alignColumns(rows, layout.width, 2, layout.ellipsis));
  return lines;
}

Lines news(const Snapshot & snapshot, const std::string & heading, const std::function<bool(const NewsItem &)> & keep, size_t count, const Layout & layout) {
  Lines lines;
  NewsQuery query;
  query.keep = keep;
  query.limit = count;
  const std::vector<NewsItem> items = snapshot.news(query);
  lines.push_back(title(heading, items.empty() ? std::string() : "newest " + std::to_string(items.size())));
  if (items.empty()) {
    lines.push_back(quiet("no news yet: a source that has news loads it as it runs"));
    return lines;
  }
  for (const NewsItem & item : items) {
    std::string head = timeOf(item.time);
    for (const std::string & part : {newsText(item, predicate::kind), snapshot.name(NodeRef(item.dataset)), NewsTable::aboutText(snapshot, item)})
      if (!part.empty()) head += "  " + part;
    lines.push_back(quiet(head));
    for (const std::string & text : wrapText(item.headline, std::max(20, layout.width - 2))) lines.push_back(StyledLine().add("  " + text, TextRole::STRONG));
    if (!item.url.empty()) lines.push_back(quiet("  " + item.url));
  }
  return lines;
}

Lines history(const Snapshot & snapshot, const GroupKey & group, Period period, const TimeFn & clock, size_t rows, const Layout & layout) {
  Lines lines;
  std::string label = snapshot.ticker(group.base);
  if (label.empty()) label = snapshot.name(NodeRef(group.base));
  lines.push_back(title(label + " in " + unitCode(snapshot, group.quote), info(period).trace));
  const Mix mix = mixOf(snapshot, group, {}, std::nullopt, clock ? clock() : 0);
  const PeriodView view = groupPeriodView(snapshot, group, period, true, {}, &mix);
  if (view.closes.empty()) {
    lines.push_back(quiet("no prices for this period yet"));
    return lines;
  }
  auto num = [](double v) { return isDefined(v) ? realText(v) : std::string("-"); };
  const double change = view.change();
  lines.push_back(quiet("first " + num(view.base) + "  last " + num(view.last) + "  low " + num(view.low) + "  high " + num(view.high) + "  change " +
                        (isDefined(change) ? fixed(change, 2, true) + (view.rate ? " bp" : "%") : std::string("-"))));
  const size_t n = view.closes.size();
  std::vector<size_t> pick;
  if (rows == 0 || n <= rows) {
    for (size_t i = 0; i < n; i++) pick.push_back(i);
  } else {
    for (size_t k = 0; k < rows; k++) pick.push_back(rows == 1 ? n - 1 : k * (n - 1) / (rows - 1));
    pick.erase(std::unique(pick.begin(), pick.end()), pick.end());
  }
  std::vector<std::vector<StyledLine>> table;
  table.push_back({quiet(view.dated ? "Date" : "Time (UTC)"), quiet("Close")});
  for (size_t i : pick) {
    const Timestamp t = i < view.times.size() ? view.times[i] : 0;
    const std::string when = view.dated ? dateText(dayNumberOfInstant(t)) : timeOf(t);
    table.push_back({StyledLine(when), StyledLine(num(static_cast<double>(view.closes[i])))});
  }
  append(lines, cellui::alignColumns(table, layout.width, 2, layout.ellipsis, {false, true}));
  if (pick.size() < n) lines.push_back(quiet("showing " + std::to_string(pick.size()) + " of " + std::to_string(n) + " points (rows=N changes it, rows=0 shows all)"));
  return lines;
}

}  // namespace reports
