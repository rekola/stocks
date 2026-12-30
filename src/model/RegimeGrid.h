#pragma once

#include "model/Period.h"
#include "model/UsSession.h"

#include <array>
#include <optional>
#include <string>

// How time is cut for the regime vectors (plans/embeddings.md): a grid is a length of slot and the bars (sub-bars) each slot is made of.
// Each period of the application has one grid; the 3 and the 10 years share theirs, and so their vectors. Vectors of different grids
// are never compared.
//
//   30m/1m  the day       half hours from session open     1-minute bars
//   1h/5m   the week      hours from session open          5-minute bars
//   1d/5m   the month     trading days                5-minute bars
//   1d/1h   the quarter   trading days                hourly bars
//   1w/1h   the year      weeks, from Monday          hourly bars
//   1M/1d   3 and 10 years, months                    daily bars
//
// The key of a slot is what its length is keyed by in Dates.h: the slot number (UTC seconds divided by the length) within a day, else the day number
// of the first day. The 1h/5m grid starts on the session open (half past); its key is the UTC hour containing that start.
// Its last slot is only 30 minutes, so boundsOf() ends it at the close rather than including after-hours prices.
enum class RegimeGrid : uint8_t { HalfHourOfMinutes, HourOfMin5, DayOfMin5, DayOfHours, WeekOfHours, MonthOfDays };

inline constexpr std::array<RegimeGrid, 6> kRegimeGrids = {RegimeGrid::HalfHourOfMinutes, RegimeGrid::HourOfMin5,  RegimeGrid::DayOfMin5,
                                                           RegimeGrid::DayOfHours,        RegimeGrid::WeekOfHours, RegimeGrid::MonthOfDays};

struct RegimeGridInfo {
  const char * id;      // "1d/1h": the slot and the sub-bar, as the files and the endpoint name the grid
  Resolution bar;       // the sub-bars
  int rows;             // how many a full slot has (a month: the usual number)
  int halfLife;         // of the volatility that the returns are divided by
  bool halfLifeInSessions;  // the half-life is counted in trading days, else in slots
};
const RegimeGridInfo & info(RegimeGrid);
RegimeGrid gridOf(Period);
std::optional<RegimeGrid> gridOfId(const std::string & id);

// The slot that a bar of the grid's resolution is in, by the bar's key. A session never crosses midnight UTC, so an intraday bar's UTC date is its trading date.
int64_t slotOfBar(RegimeGrid, int64_t barKey);
// From when to when a slot is, UTC seconds, the end not included. A day, a week and a month run from the open of their first weekday to the close of their last;
// that one of these may be a holiday is not known.
SessionBounds boundsOf(RegimeGrid, int64_t slot);
