#include "FakeHttp.h"
#include "TestFramework.h"
#include "model/Dates.h"
#include "source/YahooBars.h"

#include <nlohmann/json.hpp>

using nlohmann::json;

namespace {

constexpr int64_t kDay = daysSinceUnixEpoch(2026, 12, 23) * 86400;  // a Wednesday, UTC midnight
constexpr Timestamp kOpen = kDay + 14 * 3600 + 1800, kClose = kDay + 21 * 3600;
constexpr Timestamp kEvening = kClose + 3600;

// An answer of the chart endpoint, in the shape the real ones had in December 2026: bars with these starts and closes (null: no trade). The session is the 23rd's.
json chart(const std::string & granularity, const std::vector<std::pair<Timestamp, std::optional<double>>> & rows, Timestamp sessionEnd = kClose) {
  json times = json::array(), prices = json::array(), volumes = json::array();
  for (const auto & [t, close] : rows) {
    times.push_back(t);
    prices.push_back(close ? json(*close) : json(nullptr));
    volumes.push_back(close ? json(100) : json(nullptr));
  }
  json result = {{"meta",
                  {{"dataGranularity", granularity}, {"gmtoffset", -18000}, {"currentTradingPeriod", {{"regular", {{"start", kOpen}, {"end", sessionEnd}}}}}}},
                 {"timestamp", times},
                 {"indicators", {{"quote", {{{"open", prices}, {"high", prices}, {"low", prices}, {"close", prices}, {"volume", volumes}}}}}}};
  return {{"chart", {{"result", {result}}, {"error", nullptr}}}};
}

BarRequest requestOf(Resolution r, Timestamp now = kEvening) { return {"XLK", false, r, std::nullopt, now}; }

YahooPace fast() {
  YahooPace pace;
  pace.interval = std::chrono::milliseconds(0);
  return pace;
}
bool noWait(std::chrono::milliseconds) { return true; }

}  // namespace

TEST(yahoo_bars_refuses_coarser_bars_than_it_asked_for) {
  BarAnswer answer;
  std::string error;
  CHECK(YahooBars::parse(chart("1mo", {{kOpen, 1.0}}).dump(), requestOf(Resolution::Day), answer, error) == BarFeed::Outcome::Invalid);
  CHECK(answer.bars.empty() && error.find("1d") != std::string::npos && error.find("1mo") != std::string::npos);
  CHECK(YahooBars::parse(chart("1d", {{kOpen, 1.0}}).dump(), requestOf(Resolution::Hour1), answer, error) == BarFeed::Outcome::Invalid);
  CHECK(YahooBars::parse("<html>", requestOf(Resolution::Hour1), answer, error) == BarFeed::Outcome::Invalid);
}

TEST(yahoo_bars_leaves_out_nulls_and_what_has_not_ended) {
  BarAnswer answer;
  std::string error;
  // Asked at 14:47: the bar of 14:45 goes on, and the price of the moment is put after it, off the grid.
  const auto body = chart("5m", {{kOpen, 10.0}, {kOpen + 300, std::nullopt}, {kOpen + 600, 11.0}, {kOpen + 900, 12.0}, {kOpen + 1011, 12.5}});
  CHECK(YahooBars::parse(body.dump(), requestOf(Resolution::Min5, kOpen + 1020), answer, error) == BarFeed::Outcome::Ok);
  CHECK(answer.bars.size() == 2);
  if (answer.bars.size() == 2) {
    CHECK(answer.bars[0].time == slotOfInstant(Resolution::Min5, kOpen) && answer.bars[0].close == 10.0);
    CHECK(answer.bars[1].time == slotOfInstant(Resolution::Min5, kOpen + 600) && answer.bars[1].close == 11.0);
  }
}

TEST(yahoo_bars_keys_an_hour_from_half_past_by_the_hour_it_starts_in) {
  BarAnswer answer;
  std::string error;
  const Timestamp last = kOpen + 6 * 3600;  // 20:30: half an hour, to the close
  const auto body = chart("1h", {{kOpen, 10.0}, {last, 11.0}, {kClose, 11.5}});
  CHECK(YahooBars::parse(body.dump(), requestOf(Resolution::Hour1, kClose + 60), answer, error) == BarFeed::Outcome::Ok);
  CHECK(answer.bars.size() == 2);  // the closing print, on the hour, is no bar
  if (answer.bars.size() == 2) {
    CHECK(answer.bars[0].time == slotOfInstant(Resolution::Hour1, kDay + 14 * 3600));
    CHECK(answer.bars[1].time == slotOfInstant(Resolution::Hour1, kDay + 20 * 3600));
  }
  // The hours of a currency pair start on the hour.
  BarRequest pair{"EURUSD", true, Resolution::Hour1, std::nullopt, kEvening};
  BarAnswer rates;
  CHECK(YahooBars::parse(chart("1h", {{kDay + 14 * 3600, 1.1}, {kOpen, 1.2}}).dump(), pair, rates, error) == BarFeed::Outcome::Ok);
  CHECK(rates.bars.size() == 1 && rates.bars[0].close == 1.1);
}

TEST(yahoo_bars_drops_the_closing_print_of_a_half_day) {
  BarAnswer answer;
  std::string error;
  const Timestamp noon = kDay + 18 * 3600;  // 13:00 in New York
  const auto body = chart("5m", {{noon - 300, 10.0}, {noon, 10.5}}, noon);
  CHECK(YahooBars::parse(body.dump(), requestOf(Resolution::Min5), answer, error) == BarFeed::Outcome::Ok);
  CHECK(answer.bars.size() == 1 && answer.bars[0].close == 10.0);
}

TEST(yahoo_bars_adjusts_the_days_and_tells_of_dividends_and_splits) {
  auto body = chart("1d", {{kOpen - 2 * 86400, 100.0}, {kOpen - 86400, 98.0}, {kOpen, 99.0}});
  json & result = body["chart"]["result"][0];
  result["indicators"]["adjclose"] = {{{"adjclose", {50.0, 98.0, 99.0}}}};
  result["events"] = {{"dividends", {{"a", {{"amount", 1.0}, {"date", kOpen - 86400}}}}}, {"splits", {{"b", {{"numerator", 2}, {"denominator", 1}, {"date", kOpen}}}}}};
  BarAnswer answer;
  std::string error;
  CHECK(YahooBars::parse(body.dump(), requestOf(Resolution::Day), answer, error) == BarFeed::Outcome::Ok);
  const int64_t day = dayNumber(2026, 12, 23);
  CHECK(answer.bars.size() == 3 && answer.bars[0].time == day - 2 && answer.bars[0].open == 50.0 && answer.bars[0].close == 50.0);
  CHECK(answer.adjustments == (std::vector<int64_t>{day - 1, day}));
  // Before the close the day's bar has not ended.
  BarAnswer early;
  CHECK(YahooBars::parse(body.dump(), requestOf(Resolution::Day, kClose - 1), early, error) == BarFeed::Outcome::Ok);
  CHECK(early.bars.size() == 2);
  // Without the adjusted closes the bars would jump at a dividend.
  result["indicators"].erase("adjclose");
  CHECK(YahooBars::parse(body.dump(), requestOf(Resolution::Day), early, error) == BarFeed::Outcome::Invalid);
}

TEST(yahoo_bars_asks_within_the_limits_of_the_endpoint) {
  // 30 days of minutes, in windows of less than 8 days that follow each other.
  const auto minutes = YahooBars::queries(requestOf(Resolution::Min1));
  CHECK(minutes.size() == 4);
  for (size_t i = 0; i + 1 < minutes.size(); i++) {
    const auto valueOf = [](const std::string & q, const std::string & name) {
      const size_t from = q.find(name) + name.size();
      return q.substr(from, q.find('&', from) - from);
    };
    CHECK(valueOf(minutes[i], "period2=") == valueOf(minutes[i + 1], "period1="));
    CHECK(std::stoll(valueOf(minutes[i], "period2=")) - std::stoll(valueOf(minutes[i], "period1=")) < 8 * 86400);
  }
  // The days by dates from the beginning, never range=max, which gives months.
  const auto days = YahooBars::queries(requestOf(Resolution::Day));
  CHECK(days.size() == 1 && days[0].rfind("period1=0&", 0) == 0);
  // From an instant where there is one, else (or where it is too long ago) all there is.
  BarRequest hours = requestOf(Resolution::Hour1);
  CHECK(YahooBars::queries(hours).at(0).rfind("range=730d&", 0) == 0);
  hours.from = kOpen;
  CHECK(YahooBars::queries(hours).at(0).rfind("period1=" + std::to_string(kOpen) + "&", 0) == 0);
  hours.from = kOpen - 800 * 86400;
  CHECK(YahooBars::queries(hours).at(0).rfind("range=730d&", 0) == 0);
  CHECK(YahooBars::queries(requestOf(Resolution::Week)).empty());
}

TEST(yahoo_bars_joins_its_windows_and_asks_again_after_a_refusal) {
  FakeHttp http;
  int asked = 0;
  http.answer = [&](const std::string &) { return ok(chart("1m", {{kOpen + 60 * asked++, 10.0}}).dump()); };
  YahooBars feed(fast());
  BarAnswer answer;
  std::string error;
  CHECK(feed.fetch(http, requestOf(Resolution::Min1), noWait, answer, error) == BarFeed::Outcome::Ok);
  CHECK(http.urls.size() == 4 && answer.bars.size() == 4);
  http.answer = [](const std::string &) { return failed(429); };
  CHECK(feed.fetch(http, requestOf(Resolution::Hour1), noWait, answer, error) == BarFeed::Outcome::Refused);
  CHECK(answer.bars.empty());
  http.answer = [](const std::string &) { return failed(500); };
  CHECK(feed.fetch(http, requestOf(Resolution::Hour1), noWait, answer, error) == BarFeed::Outcome::Offline);
  http.answer = [](const std::string &) { return failed(404); };
  const BarRequest pair{"EURUSD", true, Resolution::Min5, std::nullopt, kEvening};
  CHECK(feed.fetch(http, pair, noWait, answer, error) == BarFeed::Outcome::Missing);
  CHECK(http.urls.back().find("/EURUSD=X?") != std::string::npos);
}
