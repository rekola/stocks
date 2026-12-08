#pragma once

#include "model/Period.h"
#include "model/Store.h"

#include <cellui/ChartModal.h>

#include <optional>
#include <string>

// The large chart of a period's view (cellui's ChartModal): its closes on a time axis (the model's chartAxis(): each bar's close at its end, the live
// price as a last point at the quote's time), the dates and the volume of each bar as its label and note, the line in the colour of the change, and
// the stretches that are not known (a stale last bar, a gap in the bars) marked for the chart to draw dashed.
//
// A period whose history is shorter than it is (`PeriodView::span` below 1: no change either) is that part of the chart, at its right end, as the
// table draws it. `loading` is whether the history of the row is on its way: with too little to draw it is a chart of a title and "Loading history...",
// and with some bars the chart says it is loading more. None, and why, where there is too little to draw and nothing is coming.
std::optional<cellui::ChartData> chartDataOf(const Snapshot &, const EdgeKey &, const PeriodView &, Period, bool loading, std::string & why);

// When something is, for the chart's axis: a date for a daily or longer bar, else the date and the time in UTC (no market calendars yet).
std::string chartTimeLabel(Timestamp at, bool dated);
// A length of time in a few characters: "40 min", "3 h", "4 d".
std::string durationText(int64_t seconds);
