#include "model/RegimeGrid.h"

#include <algorithm>

namespace {

const RegimeGridInfo kInfo[kRegimeGrids.size()] = {
    {"30m/1m", Resolution::Min1, 30, 3, true},   {"1h/5m", Resolution::Min5, 12, 10, true},  {"1d/5m", Resolution::Min5, 78, 20, false},
    {"1d/1h", Resolution::Hour1, 7, 20, false},  {"1w/1h", Resolution::Hour1, 35, 13, false}, {"1M/1d", Resolution::Day, 21, 6, false},
};

// The session of the first weekday at or after `day`, and of the last one at or before it.
SessionBounds sessionFrom(int64_t day) {
  while (isWeekend(day)) day++;
  return usSession(day);
}
SessionBounds sessionUpTo(int64_t day) {
  while (isWeekend(day)) day--;
  return usSession(day);
}

}  // namespace

const RegimeGridInfo & info(RegimeGrid grid) { return kInfo[static_cast<size_t>(grid)]; }

RegimeGrid gridOf(Period period) {
  switch (period) {
    case Period::Day: return RegimeGrid::HalfHourOfMinutes;
    case Period::Week: return RegimeGrid::HourOfMin5;
    case Period::Month: return RegimeGrid::DayOfMin5;
    case Period::Quarter: return RegimeGrid::DayOfHours;
    case Period::Year: return RegimeGrid::WeekOfHours;
    case Period::Year3:
    case Period::Year10: break;
  }
  return RegimeGrid::MonthOfDays;
}

std::optional<RegimeGrid> gridOfId(const std::string & id) {
  for (const RegimeGrid grid : kRegimeGrids)
    if (id == info(grid).id) return grid;
  return std::nullopt;
}

int64_t slotOfBar(RegimeGrid grid, int64_t barKey) {
  const Resolution bar = info(grid).bar;
  if (grid == RegimeGrid::MonthOfDays) return monthStart(barKey);
  const Timestamp start = instantOfSlot(bar, barKey);
  switch (grid) {
    case RegimeGrid::HalfHourOfMinutes: return slotOfInstant(Resolution::Min30, start);
    case RegimeGrid::HourOfMin5: return slotOfInstant(Resolution::Hour1, start - 1800);
    case RegimeGrid::WeekOfHours: return weekStart(dayNumberOfInstant(start));
    case RegimeGrid::DayOfMin5:
    case RegimeGrid::DayOfHours:
    case RegimeGrid::MonthOfDays: break;
  }
  return dayNumberOfInstant(start);
}

SessionBounds boundsOf(RegimeGrid grid, int64_t slot) {
  switch (grid) {
    case RegimeGrid::HalfHourOfMinutes: return {instantOfSlot(Resolution::Min30, slot), instantOfSlot(Resolution::Min30, slot + 1)};
    case RegimeGrid::HourOfMin5: {
      const Timestamp start = instantOfSlot(Resolution::Hour1, slot) + 1800;
      const auto session = usSession(dayNumberOfInstant(start));
      return {start, std::min(start + 3600, session.close)};
    }
    case RegimeGrid::DayOfMin5:
    case RegimeGrid::DayOfHours: return usSession(slot);
    case RegimeGrid::WeekOfHours: return {usSession(slot).open, usSession(slot + 4).close};
    case RegimeGrid::MonthOfDays: break;
  }
  const int64_t next = monthStart(slot + 31);  // the first of the next month: no month is longer
  return {sessionFrom(slot).open, sessionUpTo(next - 1).close};
}
