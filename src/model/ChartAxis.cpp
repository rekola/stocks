#include "model/ChartAxis.h"

#include "model/Dates.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace {

constexpr int64_t kDay = 86400;

// Which days of the week the series trades on: Saturday and Sunday are closed unless its bars are on them about as much as on a weekday (a
// crypto series trades them; the hour of Sunday evening that a currency's week begins with is not a day). Only for bars shorter than a week.
struct Closed {
  bool day[7] = {false, false, false, false, false, true, true};  // Monday first (Dates.h weekday())
  Closed() = default;
  explicit Closed(const std::vector<int64_t> & starts) {
    std::array<int64_t, 7> bars{};
    std::array<std::vector<int64_t>, 7> dates;
    for (int64_t t : starts) {
      const int64_t d = t >= 0 ? t / kDay : -((-t + kDay - 1) / kDay);
      const int w = weekday(d + kUnixEpochDayNumber);
      bars[static_cast<size_t>(w)]++;
      if (dates[static_cast<size_t>(w)].empty() || dates[static_cast<size_t>(w)].back() != d) dates[static_cast<size_t>(w)].push_back(d);
    }
    double reference = 0;
    int counted = 0;
    for (size_t w = 0; w < 5; w++) {
      if (dates[w].empty()) continue;
      reference += static_cast<double>(bars[w]) / static_cast<double>(dates[w].size());
      counted++;
    }
    if (counted > 0) reference /= counted;
    for (size_t w = 5; w < 7; w++) {
      if (dates[w].empty()) continue;
      const double usual = static_cast<double>(bars[w]) / static_cast<double>(dates[w].size());
      day[w] = usual * 3 < reference;  // a day with a third of a weekday's bars is not a trading day
    }
  }
  // Seconds of [from, to) that are on a closed day.
  int64_t within(int64_t from, int64_t to) const {
    if (to <= from) return 0;
    int64_t total = 0;
    const int64_t first = from >= 0 ? from / kDay : -((-from + kDay - 1) / kDay);
    for (int64_t d = first; d * kDay < to && d - first < 4000; d++) {
      if (!day[weekday(d + kUnixEpochDayNumber)]) continue;
      total += std::min(to, (d + 1) * kDay) - std::max(from, d * kDay);
    }
    return total;
  }
};

}  // namespace

ChartAxis chartAxis(const PeriodView & v) {
  ChartAxis a;
  const size_t n = v.closes.size();
  if (n == 0 || v.times.size() != n) return a;
  int64_t bar = v.bar;
  if (bar <= 0) bar = n > 1 ? std::max<int64_t>(1, (v.times.back() - v.times.front()) / static_cast<int64_t>(n - 1)) : kDay;

  a.bars = n;
  std::vector<int64_t> from(n), to(n);  // where the data of each point starts and where the point is
  for (size_t i = 0; i < n; i++) {
    from[i] = v.times[i];
    to[i] = v.times[i] + bar;
    a.values.push_back(v.closes[i]);
  }
  // Group views merge grids that are not one: keep the points in order.
  for (size_t i = 1; i < n; i++) to[i] = std::max(to[i], to[i - 1]);

  const int64_t last_start = v.times.back(), last_end = to[n - 1];
  if (isDefined(v.last) && v.time != 0 && v.time > last_start) {
    if (v.time < last_end && n >= 1) {
      // The last bar is still forming: its close so far is the price, now.
      a.values[n - 1] = static_cast<float>(v.last);
      to[n - 1] = std::max(v.time, n > 1 ? to[n - 2] : v.time);
      a.price = ChartAxis::Price::Replaces;
    } else if (v.time == last_end) {
      if (static_cast<float>(v.last) != a.values[n - 1]) {
        a.values[n - 1] = static_cast<float>(v.last);
        a.price = ChartAxis::Price::Replaces;
      }
    } else {
      a.values.push_back(static_cast<float>(v.last));
      from.push_back(v.time);
      to.push_back(v.time);
      a.price = ChartAxis::Price::Appended;
    }
  }
  const size_t points = a.values.size();
  a.at.assign(to.begin(), to.end());
  a.broken.assign(points, 0);
  a.missing.assign(points, 0);

  const Closed closed = bar < 7 * kDay ? Closed(std::vector<int64_t>(v.times.begin(), v.times.end())) : Closed();
  const bool weekends = bar < 7 * kDay;
  const int64_t bridge = kBridgeBars * bar;
  std::vector<size_t> long_gaps;  // the points whose stretch is longer than a bridge
  for (size_t i = 1; i < points; i++) {
    int64_t missing = from[i] - to[i - 1];
    if (missing <= 0) continue;
    if (weekends) missing -= closed.within(to[i - 1], from[i]);
    a.missing[i] = std::max<int64_t>(0, missing);
    if (a.missing[i] > bridge) long_gaps.push_back(i);
  }
  // A long stretch is a habit of the series where another is about as long: a night, a weekend, a holiday. The price's own is judged against the
  // bars' (it is not a witness for them).
  for (size_t i : long_gaps) {
    const int64_t m = a.missing[i];
    bool habit = false;
    for (size_t j : long_gaps) {
      if (j == i || (a.price == ChartAxis::Price::Appended && j == points - 1)) continue;
      if (std::llabs(a.missing[j] - m) <= std::max<int64_t>(bar, m / 4)) {
        habit = true;
        break;
      }
    }
    a.broken[i] = !habit;
  }
  return a;
}
