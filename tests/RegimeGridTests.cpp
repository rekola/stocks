#include "TestFramework.h"
#include "model/RegimeGrid.h"

#include <set>
#include <algorithm>

namespace {

Timestamp at(int year, unsigned month, unsigned day, int hour = 0, int minute = 0) {
  return daysSinceUnixEpoch(year, month, day) * 86400 + hour * 3600 + minute * 60;
}

}  // namespace

TEST(regime_grid_every_period_has_one_and_the_long_ones_share_it) {
  std::set<RegimeGrid> used;
  for (size_t i = 0; i < kPeriodCount; i++) used.insert(gridOf(static_cast<Period>(i)));
  CHECK(used.size() == kRegimeGrids.size());
  CHECK(gridOf(Period::Year3) == gridOf(Period::Year10));
  for (const RegimeGrid grid : kRegimeGrids) {
    CHECK(gridOfId(info(grid).id) == grid);
    CHECK(info(grid).rows > 0 && info(grid).halfLife > 0);
  }
  CHECK(!gridOfId("1y/1d") && !gridOfId(""));
}

TEST(us_session_moves_an_hour_with_daylight_saving) {
  // In 2026 the clocks change on 8 March and 1 November.
  CHECK(usSession(dayNumber(2026, 3, 6)).open == at(2026, 3, 6, 14, 30));
  CHECK(usSession(dayNumber(2026, 3, 9)).open == at(2026, 3, 9, 13, 30));
  CHECK(usSession(dayNumber(2026, 10, 30)).close == at(2026, 10, 30, 20, 0));
  CHECK(usSession(dayNumber(2026, 11, 2)).close == at(2026, 11, 2, 21, 0));
  // A March that begins on a Sunday, and a November that does.
  CHECK(nthSunday(2026, 3, 2) == dayNumber(2026, 3, 8) && nthSunday(2026, 11, 1) == dayNumber(2026, 11, 1));
}

TEST(regime_grid_puts_a_bar_in_its_slot) {
  const Timestamp t = at(2026, 12, 31, 20, 55);  // a Thursday, the last minutes of the year's last session
  const auto slot = [&](RegimeGrid grid) { return slotOfBar(grid, slotOfInstant(info(grid).bar, t)); };
  CHECK(boundsOf(RegimeGrid::HalfHourOfMinutes, slot(RegimeGrid::HalfHourOfMinutes)).open == at(2026, 12, 31, 20, 30));
  CHECK(boundsOf(RegimeGrid::HourOfMin5, slot(RegimeGrid::HourOfMin5)).open == at(2026, 12, 31, 20, 30));
  CHECK(slot(RegimeGrid::DayOfMin5) == dayNumber(2026, 12, 31));
  CHECK(slot(RegimeGrid::DayOfHours) == dayNumber(2026, 12, 31));
  CHECK(slot(RegimeGrid::WeekOfHours) == dayNumber(2026, 12, 28));  // the week goes on into the next year
  CHECK(slotOfBar(RegimeGrid::MonthOfDays, dayNumber(2026, 12, 31)) == dayNumber(2026, 12, 1));
  CHECK(slotOfBar(RegimeGrid::MonthOfDays, dayNumber(2027, 1, 1)) == dayNumber(2027, 1, 1));
}

TEST(regime_grid_bounds_run_from_the_first_open_to_the_last_close) {
  // The week in which the clocks change (Sunday 8 March 2026) opens an hour earlier than the one before.
  CHECK(boundsOf(RegimeGrid::WeekOfHours, dayNumber(2026, 3, 2)).open == at(2026, 3, 2, 14, 30));
  CHECK(boundsOf(RegimeGrid::WeekOfHours, dayNumber(2026, 3, 9)).open == at(2026, 3, 9, 13, 30));
  // March 2026 begins and November 2026 begins on a Sunday; January 2027 ends on one.
  const SessionBounds march = boundsOf(RegimeGrid::MonthOfDays, dayNumber(2026, 3, 1));
  CHECK(march.open == at(2026, 3, 2, 14, 30) && march.close == at(2026, 3, 31, 20, 0));
  const SessionBounds january = boundsOf(RegimeGrid::MonthOfDays, dayNumber(2027, 1, 1));
  CHECK(january.open == at(2027, 1, 1, 14, 30) && january.close == at(2027, 1, 29, 21, 0));
  // A leap February and a plain one.
  CHECK(boundsOf(RegimeGrid::MonthOfDays, dayNumber(2024, 2, 1)).close == at(2024, 2, 29, 21, 0));
  CHECK(boundsOf(RegimeGrid::MonthOfDays, dayNumber(2023, 2, 1)).close == at(2023, 2, 28, 21, 0));
}

TEST(regime_hour_slots_begin_at_the_open_and_end_at_the_close) {
  for (const int64_t day : {dayNumber(2026, 3, 6), dayNumber(2026, 3, 9)}) {
    const auto session = usSession(day);
    for (int i = 0; i < 78; ++i) {
      const auto t = session.open + i * 300;
      const auto slot = slotOfBar(RegimeGrid::HourOfMin5, slotOfInstant(Resolution::Min5, t));
      const auto bounds = boundsOf(RegimeGrid::HourOfMin5, slot);
      CHECK(bounds.open == session.open + (i / 12) * 3600);
      CHECK(bounds.close == std::min(bounds.open + 3600, session.close));
      CHECK(t >= bounds.open && t < bounds.close);
    }
  }
}
