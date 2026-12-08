#include "ChartData.h"

#include "Quotes.h"
#include "model/ChartAxis.h"
#include "model/Dates.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

std::string chartTimeLabel(Timestamp at, bool dated) {
  const int64_t day = dayNumberOfInstant(at);
  const Date d = dateOfDayNumber(day);
  char buf[32];
  if (dated) {
    std::snprintf(buf, sizeof buf, "%04d-%02u-%02u", d.year, d.month, d.day);
  } else {
    const int64_t second = at - (day - kUnixEpochDayNumber) * 86400;
    std::snprintf(buf, sizeof buf, "%02u-%02u %02d:%02d", d.month, d.day, static_cast<int>(second / 3600), static_cast<int>(second % 3600 / 60));
  }
  return buf;
}

std::string durationText(int64_t seconds) {
  if (seconds >= 2 * 86400) return std::to_string((seconds + 43200) / 86400) + " d";
  if (seconds >= 2 * 3600) return std::to_string((seconds + 1800) / 3600) + " h";
  return std::to_string(std::max<int64_t>(1, (seconds + 30) / 60)) + " min";
}

namespace {

// A volume as a short number: 1.23M, 45.6k, 789.
std::string volumeText(double v) {
  if (v >= 1e9) return fixed(v / 1e9, 2) + "B";
  if (v >= 1e6) return fixed(v / 1e6, 2) + "M";
  if (v >= 1e3) return fixed(v / 1e3, 1) + "k";
  return fixed(v, 0);
}

}  // namespace

std::optional<cellui::ChartData> chartDataOf(const Snapshot & snapshot, const EdgeKey & found, const PeriodView & view, Period period, bool loading, std::string & why) {
  const ChartAxis axis = chartAxis(view);
  const bool drawable = axis.values.size() >= 2;
  if (!drawable && !loading) {
    why = "No history over this period to chart";
    return std::nullopt;
  }
  std::string label = snapshot.ticker(found.base);
  if (label.empty()) label = snapshot.name(found.base);
  const bool rate = view.rate;
  cellui::ChartData data;
  data.title = label + "  " + info(period).trace;
  if (view.sources > 1) data.title += "  " + std::to_string(view.sources) + " datasets";
  if (!drawable) {
    data.status = "Loading history...";
    return data;
  }
  if (loading) data.status = "Loading more history...";
  data.values = axis.values;
  data.at.assign(axis.at.begin(), axis.at.end());
  data.broken = axis.broken;
  // The line is where the bars are in time. A history shorter than the period is that part of the width at the right end, as in the table.
  if (view.span < 1.0 && view.span > 0.0 && data.at.back() > data.at.front()) data.domain = std::make_pair(data.at.back() - (data.at.back() - data.at.front()) / view.span, data.at.back());
  data.light = view.light;  // the volume traded at each point, as how bright the line is there, as in the table
  if (!data.light.empty() && data.light.size() < data.values.size()) data.light.resize(data.values.size(), data.light.back());  // the price is as bright as the bar before it
  const bool priced = axis.price != ChartAxis::Price::None;
  const size_t last = data.values.size() - 1;
  for (size_t i = 0; i < data.values.size(); i++) {
    const bool is_price = priced && i == last;
    data.labels.push_back(is_price && axis.price == ChartAxis::Price::Appended ? chartTimeLabel(view.time, false) : chartTimeLabel(view.times[std::min(i, view.times.size() - 1)], view.dated));
    std::string note;
    if (i < axis.bars) {
      const bool traded = i < view.volumes.size() && isDefined(view.volumes[i]) && view.volumes[i] > 0;
      if (traded) note = "vol " + volumeText(view.volumes[i]);
      // How much the datasets disagree at this point: the typical distance of one from the combined value.
      if (i < view.spread.size() && view.sources > 1) note += std::string(note.empty() ? "" : "  ") + "spread " + fixed(view.spread[i] * 100, 2) + "%";
    }
    if (is_price) note += std::string(note.empty() ? "" : "  ") + "price now";
    // What the line does not know: said where the cursor stands on the point after it.
    if (i > 0 && axis.broken[i]) note += std::string(note.empty() ? "" : "  ") + "no data for " + durationText(axis.missing[i]) + " before";
    data.notes.push_back(std::move(note));
  }
  // Decimals enough that the labels at the bottom, middle and top of the axis differ: a narrow range (a currency pair) needs more
  // than the usual two (three for a rate).
  int decimals = rate ? 3 : 2;
  if (const auto [low, high] = std::minmax_element(data.values.begin(), data.values.end()); low != data.values.end() && *high > *low) {
    const double step = (static_cast<double>(*high) - static_cast<double>(*low)) / 4;
    decimals = std::clamp(std::max(decimals, static_cast<int>(std::ceil(-std::log10(step)))), 0, 8);
  }
  data.format = [rate, decimals](float v) { return rate ? fixed(v, decimals) + "%" : fixed(v, decimals); };
  // The line is the colour of the period's change, as the table's trace is.
  if (const std::optional<cellui::Color> color = trendColor(view.change())) data.color = *color;
  return data;
}
