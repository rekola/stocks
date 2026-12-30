#pragma once

#include "model/Dates.h"

// The regular session of the US exchanges, 09:30 to 16:00 in New York, as instants. Pure arithmetic, no time zone data: the daylight saving
// rule is the one in force since 2007 (from the second Sunday of March to the first Sunday of November), so a day before 2007 can be an hour
// off. Holidays and half days are not known here: a holiday has a session with no bars in it, and a half day one with bars for its first half.
struct SessionBounds {
  Timestamp open = 0, close = 0;  // [open, close), UTC seconds
};

// The `n`th Sunday (from 1) of a month, as a day number.
constexpr int64_t nthSunday(int year, unsigned month, int n) {
  const int64_t first = dayNumber(year, month, 1);
  return first + (6 - weekday(first)) + 7 * (n - 1);
}

constexpr SessionBounds usSession(int64_t day) {
  const int year = dateOfDayNumber(day).year;
  // The clocks change at night on a Sunday, so a trading day is wholly on one side.
  const bool summer = day >= nthSunday(year, 3, 2) && day < nthSunday(year, 11, 1);
  const Timestamp open = (day - kUnixEpochDayNumber) * 86400 + 9 * 3600 + 1800 + (summer ? 4 : 5) * 3600;
  return {open, open + 6 * 3600 + 1800};
}

constexpr bool isWeekend(int64_t day) { return weekday(day) >= 5; }
