#pragma once

#include "model/Group.h"
#include "model/Period.h"
#include "model/Store.h"
#include "source/SourceRunner.h"

#include <cellui/StyledText.h>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// What the screen shows, as styled lines for a line prompt or a log: each is built from the model or the builder the screen uses (Positions,
// buildInfo, buildTransactionTable, NewsTable, buildSourceStatusTable, periodView), so the numbers and the words are the screen's. Nothing
// here writes or opens a dialog. Every report says so when there is nothing to show.
namespace reports {

using Lines = std::vector<cellui::StyledLine>;

struct Layout {
  int width = 72;
  std::string ellipsis = "~";  // what cuts a cell that is too long
};

// The portfolios, a row each: name, currency, positions, value.
Lines portfolioList(const Snapshot &, const Layout &);
// What one portfolio holds, a row to a position, with the period's change.
Lines holdings(std::shared_ptr<const Snapshot>, PortfolioId, Period, const TimeFn & clock, const Layout &);
// What a portfolio did, a table to a position (an instrument in a currency) with how many were held after each transaction; only `only`'s where given.
Lines transactions(const Snapshot &, PortfolioId, const std::optional<GroupKey> & only, const Layout &);
// Everything known of an instrument priced in one unit, section by section.
Lines info(const Snapshot &, const GroupKey &, const TimeFn & clock, const Layout &);
// The data source adapters and whether each is working; `now` is UTC seconds.
Lines sourceStatus(const std::vector<SourceRunner::Status> &, int64_t now, const Layout &);
// The newest `count` items that `keep` accepts (all where empty), each with its time, kind, source, what it is about, headline and URL.
Lines news(const Snapshot &, const std::string & title, const std::function<bool(const NewsItem &)> & keep, size_t count, const Layout &);
// The price of a group over a period: base, last, change, range and then the closes with their times, at most `rows` of them (evenly spread).
Lines history(const Snapshot &, const GroupKey &, Period, const TimeFn & clock, size_t rows, const Layout &);

}  // namespace reports
