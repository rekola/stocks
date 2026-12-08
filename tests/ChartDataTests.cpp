#include "TestFramework.h"

#include "ChartData.h"
#include "model/ChartAxis.h"
#include "model/Dates.h"
#include "model/Period.h"

#include <cmath>

namespace {

constexpr int64_t kMonday = dayNumber(2026, 11, 2);  // a Monday (checked below)
constexpr Timestamp at(int64_t day, int hour, int minute = 0) { return (day - kUnixEpochDayNumber) * 86400 + hour * 3600 + minute * 60; }

// A view of bars with the given starts (a close of 100 + the index), `bar` seconds long, and a price at `time`.
PeriodView viewOf(std::vector<Timestamp> starts, int64_t bar, double last = kUndefined, Timestamp time = 0, bool dated = false) {
  PeriodView v;
  v.bar = bar;
  v.dated = dated;
  v.times = std::move(starts);
  for (size_t i = 0; i < v.times.size(); i++) v.closes.push_back(100.0f + static_cast<float>(i));
  v.last = isDefined(last) ? last : v.closes.back();
  v.time = time != 0 ? time : v.times.back() + bar;
  return v;
}

// Hourly bars 14:00 to 20:00 on each of the days (a market that is shut in the night).
std::vector<Timestamp> sessions(std::initializer_list<int64_t> days) {
  std::vector<Timestamp> out;
  for (int64_t d : days)
    for (int h = 14; h < 21; h++) out.push_back(at(d, h));
  return out;
}

size_t brokenCount(const ChartAxis & a) {
  size_t n = 0;
  for (uint8_t b : a.broken) n += b ? 1 : 0;
  return n;
}

}  // namespace

TEST(the_axis_puts_a_bar_s_close_at_the_end_of_its_bar_and_a_price_just_after_it_joins_with_a_solid_line) {
  CHECK(weekday(kMonday) == 0);
  PeriodView v = viewOf(sessions({kMonday}), 3600, 110.0, at(kMonday, 21, 20));
  const ChartAxis a = chartAxis(v);
  CHECK(a.price == ChartAxis::Price::Appended && a.values.size() == 8 && a.bars == 7);
  CHECK(a.at[0] == at(kMonday, 15));            // the 14:00 bar closes at 15:00
  CHECK(a.at[6] == at(kMonday, 21));            // the last bar ends at 21:00
  CHECK(a.at[7] == at(kMonday, 21, 20));        // the price is 20 minutes after it, no more
  CHECK(a.values[7] == 110.0f && a.missing[7] == 1200);
  CHECK(brokenCount(a) == 0);
}

TEST(a_price_in_the_bar_that_is_still_forming_replaces_its_close_and_one_at_the_bars_start_is_no_point) {
  PeriodView v = viewOf(sessions({kMonday}), 3600, 104.5, at(kMonday, 20, 30));
  ChartAxis a = chartAxis(v);
  CHECK(a.price == ChartAxis::Price::Replaces && a.values.size() == 7 && a.values.back() == 104.5f);
  CHECK(a.at.back() == at(kMonday, 20, 30));  // the close so far, now
  // A bar-only source: the quote is stamped with the bar's start and says what the bar does.
  v = viewOf(sessions({kMonday}), 3600, 106.0, at(kMonday, 20));
  a = chartAxis(v);
  CHECK(a.price == ChartAxis::Price::None && a.values.size() == 7 && a.at.back() == at(kMonday, 21));
}

TEST(a_quote_with_no_time_is_where_the_last_bar_ends_and_does_not_widen_the_chart) {
  PeriodView v = viewOf(sessions({kMonday}), 3600);  // time falls back to the end of the last bar
  CHECK(v.time == at(kMonday, 21));
  ChartAxis a = chartAxis(v);
  CHECK(a.price == ChartAxis::Price::None && a.values.size() == 7 && brokenCount(a) == 0);
  v.last = 107.25;  // it says another price: the last close, at the same time
  a = chartAxis(v);
  CHECK(a.price == ChartAxis::Price::Replaces && a.values.back() == 107.25f && a.at.back() == at(kMonday, 21) && a.values.size() == 7);
}

TEST(the_period_view_takes_the_quotes_time_and_falls_back_to_the_end_of_the_last_bar) {
  auto store = makeMemoryStore();
  const InstrumentId nok = store->addInstrument("NOK", "Nokia", InstrumentKind::Company);
  const InstrumentId eur = store->addInstrument("EUR", "Euro", InstrumentKind::Currency);
  const MarketId xhel = store->addMarket("XHEL", "Helsinki");
  const DatasetId ds = store->addDataset("test");
  const EdgeKey timed{nok, eur, xhel, ds};
  const InstrumentId abc = store->addInstrument("ABC", "Abc", InstrumentKind::Company);
  const EdgeKey untimed{abc, eur, xhel, ds};
  const int64_t today = dayNumber(2026, 12, 1);
  std::vector<Candle> days;
  for (int d = 40; d >= 1; d--) days.push_back({today - d, 1, 1, 1, 10.0 + (40 - d), 1});
  store->setQuote(untimed, Quote{99.0, kUndefined, kUndefined, 0});  // a source that says no time
  store->appendCandles(untimed, Resolution::Day, days);
  store->appendCandles(timed, Resolution::Day, days);
  store->setQuote(timed, Quote{77.0, kUndefined, kUndefined, at(today, 9, 30)});
  const auto snapshot = store->snapshot();
  const PeriodView a = periodView(*snapshot, timed, Period::Month, true), b = periodView(*snapshot, untimed, Period::Month, true);
  CHECK(a.time == at(today, 9, 30) && a.last == 77.0 && a.bar == 86400);
  CHECK(b.last == 99.0 && b.time == at(today, 0));  // the last bar is yesterday's: it ends at midnight
  // The Price and the Change do not depend on it.
  CHECK(a.hasChange() && b.hasChange());
  CHECK(periodView(*snapshot, untimed, Period::Month, false).last == 99.0);
}

TEST(a_last_bar_hours_behind_the_price_is_not_joined_to_it_with_a_solid_line) {
  // Hourly bars of the morning, the price six hours later: the bars between are not there.
  PeriodView v = viewOf({at(kMonday, 8), at(kMonday, 9), at(kMonday, 10), at(kMonday, 11)}, 3600, 120.0, at(kMonday, 18));
  const ChartAxis a = chartAxis(v);
  CHECK(a.price == ChartAxis::Price::Appended && a.values.size() == 5);
  CHECK(a.broken[4] == 1 && a.missing[4] == 6 * 3600 && brokenCount(a) == 1);
  // Two bars behind: within a few bar lengths, joined.
  v.time = at(kMonday, 14);
  CHECK(chartAxis(v).broken[4] == 0);
  // Daily bars, the last a week old (nothing since): a dashed stretch and not a slope.
  PeriodView d = viewOf({at(kMonday - 14, 0), at(kMonday - 13, 0), at(kMonday - 12, 0), at(kMonday - 11, 0), at(kMonday - 10, 0)}, 86400, 90.0, at(kMonday, 12), true);
  const ChartAxis days = chartAxis(d);
  CHECK(days.broken.back() == 1);
}

TEST(expected_gaps_are_not_missing_data_a_night_a_weekend_a_holiday) {
  // Three weeks of sessions, Monday to Friday: a night between days, a weekend between weeks.
  std::vector<int64_t> days;
  for (int w = 0; w < 3; w++)
    for (int d = 0; d < 5; d++) days.push_back(kMonday + 7 * w + d);
  std::vector<Timestamp> starts;
  for (int64_t d : days)
    for (int h = 14; h < 21; h++) starts.push_back(at(d, h));
  ChartAxis a = chartAxis(viewOf(starts, 3600, kUndefined, at(days.back() + 3, 14, 10)));  // the price on the Monday after, ten minutes after the open
  CHECK(brokenCount(a) == 0);  // nights and weekends are habits of the series
  CHECK(a.price == ChartAxis::Price::Appended && a.values.size() == starts.size() + 1);  // after the Friday close: a point of its own, a night's length after it
  // Daily bars with weekends and a holiday Monday: all joined.
  std::vector<Timestamp> daily;
  for (int w = 0; w < 6; w++)
    for (int d = 0; d < 5; d++)
      if (!(w == 3 && d == 0)) daily.push_back(at(kMonday + 7 * w + d, 0));
  a = chartAxis(viewOf(daily, 86400, kUndefined, 0, true));
  CHECK(brokenCount(a) == 0);
  // A series that trades on weekends (crypto): the same hole is not a weekend, and it is missing.
  std::vector<Timestamp> crypto;
  for (int d = 0; d < 20; d++)
    if (d < 8 || d > 12) crypto.push_back(at(kMonday + d, 0));
  a = chartAxis(viewOf(crypto, 86400, kUndefined, 0, true));
  CHECK(brokenCount(a) == 1);
}

TEST(a_gap_inside_the_series_is_dashed_where_nothing_like_it_happens_elsewhere_in_it) {
  // Three sessions; the second has an afternoon missing in the middle (four bars: 16:00 to 19:00).
  std::vector<Timestamp> starts = sessions({kMonday, kMonday + 1, kMonday + 2});
  starts.erase(starts.begin() + 7 + 2, starts.begin() + 7 + 6);
  const ChartAxis a = chartAxis(viewOf(starts, 3600));
  size_t at_hole = 0;
  for (size_t i = 1; i < a.broken.size(); i++)
    if (a.broken[i]) at_hole = i;
  CHECK(brokenCount(a) == 1 && at_hole == 9);  // the night before is a habit of the series, the hole is not
  CHECK(a.missing[at_hole] == 4 * 3600 && a.at[at_hole] - a.at[at_hole - 1] == 5 * 3600);
  // A hole of three bars is joined; one of four is not.
  std::vector<Timestamp> two = sessions({kMonday});
  two.erase(two.begin() + 2, two.begin() + 5);  // three bars
  CHECK(brokenCount(chartAxis(viewOf(two, 3600))) == 0);
  std::vector<Timestamp> four = sessions({kMonday});
  four.erase(four.begin() + 2, four.begin() + 6);
  CHECK(brokenCount(chartAxis(viewOf(four, 3600))) == 1);
}

TEST(a_short_history_is_the_right_part_of_the_chart_and_the_data_carries_the_marks_and_the_status) {
  auto store = makeMemoryStore();
  const InstrumentId nok = store->addInstrument("NOK", "Nokia", InstrumentKind::Company);
  const InstrumentId eur = store->addInstrument("EUR", "Euro", InstrumentKind::Currency);
  const MarketId xhel = store->addMarket("XHEL", "Helsinki");
  const DatasetId ds = store->addDataset("test");
  const EdgeKey edge{nok, eur, xhel, ds};
  const auto snapshot = store->snapshot();
  PeriodView v = viewOf({at(kMonday, 8), at(kMonday, 9), at(kMonday, 10), at(kMonday, 11)}, 3600, 120.0, at(kMonday, 18));
  v.span = 0.25;
  std::string why;
  auto data = chartDataOf(*snapshot, edge, v, Period::Month, false, why);
  CHECK(data && data->values.size() == 5 && data->at.size() == 5 && data->broken.size() == 5);
  CHECK(data->domain && data->domain->second == data->at.back());
  CHECK(std::abs((data->domain->second - data->domain->first) - 4.0 * (data->at.back() - data->at.front())) < 1e-6);  // a quarter of the width
  CHECK(data->labels.size() == 5 && data->labels.back() == chartTimeLabel(at(kMonday, 18), false));  // the price's own time
  CHECK(data->notes.back().find("price now") != std::string::npos && data->notes.back().find("no data for 6 h") != std::string::npos);
  // The whole of a period: no domain, so the line fills the width.
  v.span = 1.0;
  CHECK(!chartDataOf(*snapshot, edge, v, Period::Month, false, why)->domain);
  CHECK(chartDataOf(*snapshot, edge, v, Period::Month, false, why)->status.empty());
}

TEST(a_chart_with_no_bars_yet_says_it_is_loading_and_with_none_coming_says_there_is_no_history) {
  auto store = makeMemoryStore();
  const InstrumentId nok = store->addInstrument("NOK", "Nokia", InstrumentKind::Company);
  const InstrumentId eur = store->addInstrument("EUR", "Euro", InstrumentKind::Currency);
  const EdgeKey edge{nok, eur, store->addMarket("XHEL", "Helsinki"), store->addDataset("test")};
  const auto snapshot = store->snapshot();
  std::string why;
  CHECK(!chartDataOf(*snapshot, edge, PeriodView{}, Period::Quarter, false, why) && why.find("No history") != std::string::npos);
  const auto loading = chartDataOf(*snapshot, edge, PeriodView{}, Period::Quarter, true, why);
  CHECK(loading && loading->values.empty() && loading->status == "Loading history...");
  // Some bars and more coming: the chart is drawn and says so.
  PeriodView v = viewOf(sessions({kMonday}), 3600);
  const auto more = chartDataOf(*snapshot, edge, v, Period::Quarter, true, why);
  CHECK(more && more->values.size() == 7 && more->status == "Loading more history...");
}
