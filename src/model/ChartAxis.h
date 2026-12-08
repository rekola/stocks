#pragma once

#include "model/Period.h"

#include <cstdint>
#include <vector>

// Where the points of a period's large chart are in time, and which stretches of its line the data does not support: the bars' closes at the
// ends of their bars, and the live price as a last point where it is later than the last bar. Nothing here knows the screen.
//
// A bar is stamped with its start, but its close belongs to its end, so the point of bar i is at `times[i] + bar`. The price is at the quote's
// time (PeriodView::time). A price in the last bar's own time (after its start, before its end: the bar is still forming) replaces that bar's close,
// at the price's time; a price at the bar's end replaces it where it differs; a price at or before the bar's start (a bar-only source's quote is
// stamped with the bar) says nothing more than the bar and is no point; a later one is a point of its own.
//
// What is a gap. The time missing before a point is where the point's data starts (a bar's start, the price's time) less where the point before it
// ends, with the closed days taken out of it. A stretch of up to `kBridgeBars` bars missing is joined with a solid line. A longer one is solid
// only where the series itself shows it is how the series goes: the same closure happens elsewhere in it (a night, a weekend, a holiday, a
// lunch break: another stretch of about the same length). The weekend, being closed, is taken out first, so a market that is shut on Saturday and
// Sunday has a weekend like any night; one that trades them (crypto) has no days taken out, and any hole in it is a hole. A stretch that is long and
// unlike any other is *broken*: the chart draws it dashed and dim, and for the live price a dot at its end, so it reads as data that is not
// there and not as a trend. It is judged from the data alone (no market calendars yet), so a closure that happens once in the series (a
// single lunch break in a day's bars) is shown as missing; that errs towards saying less than is known and never towards a slope that is not.
inline constexpr int kBridgeBars = 3;

struct ChartAxis {
  enum class Price : uint8_t {
    None,      // the price adds nothing to the bars (none, or in the bar's own past): the points are the bars
    Replaces,  // the price is the last bar's close so far: it replaces it (at the price's time while the bar forms)
    Appended   // the price is a point of its own, after the last bar
  };
  Price price = Price::None;
  std::vector<float> values;     // the closes, the last one the price where the price replaces or is appended
  std::vector<double> at;        // where each is along time, UTC seconds, never decreasing
  std::vector<uint8_t> broken;   // for each point, from the second on: the stretch before it is missing data and not drawn solid
  std::vector<int64_t> missing;  // for each point: seconds missing before it, closed days taken out (0 where the bars join)
  size_t bars = 0;               // how many of the points are bars (the rest is the price)
  bool empty() const { return values.empty(); }
};

ChartAxis chartAxis(const PeriodView &);
