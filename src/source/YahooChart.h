#pragma once

#include "model/Store.h"

#include <nlohmann/json.hpp>

#include <optional>
#include <string>
#include <vector>

// What Yahoo's chart endpoint says and how it is read: the one place that knows the daily chart's layout. The adapter's fill and the history provider
// (YahooHistory) both read it through here.
namespace yahoo {

inline constexpr const char * kHosts[] = {"query1.finance.yahoo.com", "query2.finance.yahoo.com"};
// The URL of the chart of `ticker` (an index's caret is escaped); `query` follows the `?`.
std::string chartUrl(const char * host, const std::string & ticker, const std::string & query);
// The query of a year of daily bars with dividends and splits, and of ten years of weekly ones.
std::string dailyQuery(const std::string & range);
inline const char * weeklyQuery() { return "range=10y&interval=1wk"; }

// The member `key` of `o`, if `o` is an object and has it.
const nlohmann::json * member(const nlohmann::json & o, const char * key);
// Element i of a column of numbers, or nothing where Yahoo has a null (a day it has no price for).
std::optional<double> number(const nlohmann::json * column, size_t i);

// A daily chart, read: what is written of it to an edge.
struct DailyChart {
  std::vector<Candle> bars;
  std::string type;                      // the chart's instrumentType
  std::optional<int64_t> firstTradeDay;  // a day number (said of the instrument as its `startDay`)
  Ranges ranges;                         // the session's and the 52 weeks' highs and lows
  std::string timezone;                  // the market's
  double lastPrice = kUndefined;         // the chart's regularMarketPrice and the instant of it: a real quote, which replaces a placeholder
  Timestamp lastTime = 0;
  struct Dividend { int64_t day; double amount; };
  struct Split { int64_t day; double ratio; std::string text; };
  std::vector<Dividend> dividends;
  std::vector<Split> splits;
};
// False, with `error` set, when the body is no chart or holds no candle.
bool parseDaily(const std::string & body, DailyChart &, std::string & error);
// Writes it to `edge`: the bars, the listing (given, with the chart's type), the quote, what is said of the instrument and the market.
void storeDaily(Batch &, const EdgeKey & edge, Listing listing, const DailyChart &);

}  // namespace yahoo
