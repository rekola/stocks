#include "model/Period.h"

#include "model/Dates.h"

#include <algorithm>
#include <cstddef>
#include <limits>

namespace {

using R = Resolution;
const PeriodInfo kInfo[kPeriodCount] = {
    {"day", "1d", "1 day", 1, {R::Min5, R::Min1, R::Min2, R::Min15, R::Min30}, 5, 5},
    {"week", "1w", "1 week", 7, {R::Hour1, R::Day}, 2, 1},
    {"month", "1m", "1 month", 30, {R::Day}, 1, 1},
    {"quarter", "3m", "3 months", 90, {R::Day}, 1, 1},
    {"year", "1y", "1 year", 365, {R::Week, R::Day}, 2, 2},
    {"year3", "3y", "3 years", 3 * 365, {R::Week}, 1, 1},
    {"year10", "10y", "10 years", 10 * 365, {R::Week}, 1, 1},
};

int64_t dayOf(Resolution r, int64_t key) { return isDateResolution(r) ? key : dayNumberOfInstant(instantOfSlot(r, key)); }
// The first key of a bar that is on `day` or later.
int64_t keyOf(Resolution r, int64_t day) { return isDateResolution(r) ? day : slotOfInstant(r, (day - kUnixEpochDayNumber) * 86400); }

// The last day of a period: the day of the price (the quote's), or of the queue's last bar where that is later or there is no quote. A queue that
// has no bars for the last days (the source is behind, or has stopped) still has the bar that was a month ago a month ago, so the period is
// counted back from the present the data knows of, not from where the queue happens to end.
int64_t lastDayOf(const std::optional<Quote> & quote, int64_t lastBarDay) {
  return quote && quote->time != 0 ? std::max(lastBarDay, dayNumberOfInstant(quote->time)) : lastBarDay;
}

// A bar's start as UTC seconds: a date is its midnight.
Timestamp instantOf(Resolution r, int64_t key) { return isDateResolution(r) ? (key - kUnixEpochDayNumber) * 86400 : instantOfSlot(r, key); }

}  // namespace

int64_t barSeconds(Resolution r) {
  switch (r) {
    case Resolution::Day: return 86400;
    case Resolution::Week: return 7 * 86400;
    case Resolution::Month: return 30 * 86400;
    case Resolution::Quarter: return 90 * 86400;
    default: return seconds(r);
  }
}

namespace {

void trace(Resolution r, const Seq<Candle> & bars, PeriodView & v) {
  v.closes.reserve(bars.size());
  v.times.reserve(bars.size() + 1);
  for (const Candle & c : bars) {
    v.closes.push_back(static_cast<float>(c.close));
    v.times.push_back(instantOf(r, c.time));
    v.volumes.push_back(c.volume);
  }
  if (std::none_of(v.volumes.begin(), v.volumes.end(), [](double x) { return isDefined(x) && x > 0; })) v.volumes.clear();
  v.dated = isDateResolution(r);
  v.light = activity(bars);
}

// The bars of a queue from the first one at or after `key`.
Seq<Candle> from(const Seq<Candle> & bars, int64_t key) {
  const auto at = std::lower_bound(bars.begin(), bars.end(), key, [](const Candle & c, int64_t k) { return c.time < k; });
  return bars.drop(static_cast<size_t>(at - bars.begin()));
}

// The highest high and the lowest low of the bars, and the period's last price with them: the Price column's number is never outside the range
// beside it. A bar that lacks its high or its low counts at its close there (a metal that gives only a last price, a bar stored with no open): high =
// max(its high, its close), low = min(its low, its close); a bar with nothing defined says nothing. Called only where bars cover the period, so a
// period with none stays undefined.
void extent(const Seq<Candle> & bars, PeriodView & v) {
  const auto take = [&](double high, double low) {
    if (isDefined(high) && (!isDefined(v.high) || high > v.high)) v.high = high;
    if (isDefined(low) && (!isDefined(v.low) || low < v.low)) v.low = low;
  };
  for (const Candle & c : bars) {
    if (isDefined(c.high) && isDefined(c.low)) take(c.high, c.low);
    else if (isDefined(c.close)) take(isDefined(c.high) ? std::max(c.high, c.close) : c.close, isDefined(c.low) ? std::min(c.low, c.close) : c.close);
    else take(c.high, c.low);
  }
  if (isDefined(v.high) && isDefined(v.last)) v.high = std::max(v.high, v.last);
  if (isDefined(v.low) && isDefined(v.last)) v.low = std::min(v.low, v.last);
}

// What the bars traded, in the quote currency: each bar's volume at its close. Undefined where no bar has a volume.
void addTraded(const Seq<Candle> & bars, PeriodView & v) {
  double sum = 0;
  for (const Candle & c : bars)
    if (isDefined(c.volume) && c.volume > 0 && isDefined(c.close)) sum += c.volume * c.close;
  if (sum > 0) v.traded = sum;
}

// Fills in the last price and the trace of a period from its bars (of resolution `r`). The last price is the quote's, the one the Price column shows (the store
// sets it from any bar newer than it, so it is never older than the bars); with no quote it is the last bar's close. The trace is the bars' closes alone: the
// live price is not a point of it, so a tick moves the Price and the Change and leaves the line (and the picture drawn from it) as it was.
void finish(Resolution r, const Seq<Candle> & bars, const std::optional<Quote> & quote, PeriodView & v, bool withTrace) {
  v.last = quote && isDefined(quote->last) ? quote->last : bars.back().close;
  // The price's time: the quote's, else where the last bar ends (a bar is stamped with its start; its close is at its end).
  v.time = quote && quote->time != 0 ? quote->time : instantOf(r, bars.back().time) + barSeconds(r);
  if (!withTrace) return;
  trace(r, bars, v);
  v.bar = barSeconds(r);
}

}  // namespace

std::vector<float> activity(const Seq<Candle> & bars) {
  std::vector<double> traded;
  for (const Candle & c : bars)
    if (isDefined(c.volume) && c.volume > 0) traded.push_back(c.volume);
  if (traded.empty()) return {};
  std::nth_element(traded.begin(), traded.begin() + static_cast<std::ptrdiff_t>(traded.size() / 2), traded.end());
  const double usual = traded[traded.size() / 2];
  std::vector<float> light;
  light.reserve(bars.size());
  for (const Candle & c : bars) {
    const double v = isDefined(c.volume) && c.volume > 0 ? c.volume : 0.0;
    light.push_back(static_cast<float>(std::min(1.0, v / usual / 4.0)));
  }
  return light;
}

const PeriodInfo & info(Period p) { return kInfo[static_cast<size_t>(p)]; }

std::optional<std::chrono::seconds> defaultKeep(Resolution r) {
  int64_t days = 0;
  for (const PeriodInfo & in : kInfo)
    for (size_t f = 0; f < in.feedCount; f++)
      if (in.feeds[f] == r) days = std::max(days, in.days);
  if (days == 0) return std::nullopt;
  return std::chrono::seconds(days * 86400);
}

std::vector<Resolution> readsOf(Period p) {
  const PeriodInfo & in = info(p);
  std::vector<Resolution> out(in.feeds.begin(), in.feeds.begin() + static_cast<std::ptrdiff_t>(in.feedCount));
  if (p == Period::Day) out.push_back(Resolution::Day);  // the change of the day is measured from a daily bar where there is no close before the session
  return out;
}

Covered periodCovered(const Snapshot & snapshot, const EdgeKey & edge, Period period) {
  const PeriodInfo & in = info(period);
  Covered out;
  if (period == Period::Day) {
    const auto days = snapshot.coverage(edge, Resolution::Day);
    for (size_t f = 0; f < in.feedCount; f++) {
      const auto c = snapshot.coverage(edge, in.feeds[f]);
      if (!c) continue;
      if (days && dayOf(in.feeds[f], c->last_key) < days->last_key) continue;  // older than the daily bars: a session gone by
      out.covered = true;
      out.fetched = c->fetched;
      return out;
    }
    return out;
  }
  for (size_t f = 0; f < in.feedCount; f++) {
    const Resolution r = in.feeds[f];
    const auto c = snapshot.coverage(edge, r);
    if (!c) continue;
    const int64_t end = lastDayOf(snapshot.quote(edge), dayOf(r, c->last_key)), start = end - in.days + 1;
    if (dayOf(r, c->first_key) > start + in.days / 3) continue;  // does not reach back far enough
    out.covered = f < in.primary;
    out.fetched = c->fetched;
    return out;
  }
  return out;
}
Period nextPeriod(Period p) { return static_cast<Period>((static_cast<size_t>(p) + 1) % kPeriodCount); }
Period previousPeriod(Period p) { return static_cast<Period>((static_cast<size_t>(p) + kPeriodCount - 1) % kPeriodCount); }

std::optional<bool> trendUp(double change) {
  if (!isDefined(change)) return std::nullopt;
  return change >= 0;
}

bool isRate(const Snapshot & snapshot, const EdgeKey & edge) {
  return snapshot.kind(edge.quote) == InstrumentKind::Unit && snapshot.symbol(edge.quote) == kPercentUnit;
}

PeriodView periodView(const Snapshot & snapshot, const EdgeKey & edge, Period period, bool withTrace) {
  const PeriodInfo & in = info(period);
  PeriodView v;
  v.rate = isRate(snapshot, edge);
  const bool money = snapshot.kind(edge.quote) == InstrumentKind::Currency;  // what is traded has a value only in a currency (not points, not per cent)
  const std::optional<Quote> quote = snapshot.quote(edge);
  if (period == Period::Day) {
    const Seq<Candle> days = snapshot.queue(edge, Resolution::Day);
    for (size_t f = 0; f < in.feedCount; f++) {
      const Resolution r = in.feeds[f];
      const Seq<Candle> queue = snapshot.queue(edge, r);
      if (queue.empty()) continue;
      const int64_t session = dayOf(r, queue.back().time);
      if (!days.empty() && session < days.back().time) continue;  // older than the daily bars: a session gone by
      // Older than the price's day: the bars are of a session gone by (a list has said a newer price). Neither their range nor their change is the day's.
      if (quote && quote->time != 0 && dayNumberOfInstant(quote->time) > session) continue;
      const Seq<Candle> bars = from(queue, keyOf(r, session));
      v.primary = true;
      finish(r, bars, quote, v, withTrace);
      extent(bars, v);
      if (money) addTraded(bars, v);
      if (auto previous = snapshot.previousClose(edge, session)) v.base = *previous;
      else
        for (size_t i = days.size(); i-- > 0;)
          if (days[i].time < session) {
            v.base = days[i].close;
            break;
          }
      return v;
    }
    // No intraday bars: the change since the daily bar before the day of the price, and no trace.
    if (!days.empty()) {
      const int64_t today = quote && quote->time != 0 ? dayNumberOfInstant(quote->time) : days.back().time;
      for (size_t i = days.size(); i-- > 0;)
        if (days[i].time < today) {
          v.base = days[i].close;
          v.last = quote && isDefined(quote->last) ? quote->last : days.back().close;
          if (days.back().time == today) {
            extent(days.drop(days.size() - 1), v);  // the day's own daily bar
            if (money) addTraded(days.drop(days.size() - 1), v);
          }
          break;
        }
    }
    return v;
  }
  for (size_t f = 0; f < in.feedCount; f++) {
    const Resolution r = in.feeds[f];
    const Seq<Candle> queue = snapshot.queue(edge, r);
    if (queue.empty()) continue;
    const int64_t end = lastDayOf(quote, dayOf(r, queue.back().time)), start = end - in.days + 1;
    const Seq<Candle> bars = from(queue, keyOf(r, start));
    if (bars.empty() || dayOf(r, bars[0].time) > start + in.days / 3) continue;  // does not reach back far enough
    v.primary = f < in.primary;
    v.base = bars[0].close;
    finish(r, bars, quote, v, withTrace);
    extent(bars, v);
    if (money) addTraded(bars, v);
    return v;
  }
  // No feed reaches back far enough: the trace is what there is (a new instrument, a source with a short history), and there is no change, since it
  // would be over a shorter time than the heading says. The feed that reaches back furthest has it (the finest of those that reach as far): a year of
  // weekly bars that are a few weeks old is not a better trace than the daily ones they were made of.
  std::optional<Resolution> best;
  Seq<Candle> widest;
  int64_t first = std::numeric_limits<int64_t>::max();
  for (size_t f = 0; f < in.feedCount; f++) {
    const Resolution r = in.feeds[f];
    const Seq<Candle> queue = snapshot.queue(edge, r);
    if (queue.empty()) continue;
    const Seq<Candle> bars = from(queue, keyOf(r, dayOf(r, queue.back().time) - in.days + 1));
    if (bars.empty() || dayOf(r, bars[0].time) >= first) continue;
    best = r;
    widest = bars;
    first = dayOf(r, bars[0].time);
  }
  if (best) {
    finish(*best, widest, quote, v, withTrace);
    v.base = kUndefined;
    // The trace is as wide as the days it has, of the days the period has: a month of bars in a year is a twelfth of its chart.
    v.span = std::clamp(static_cast<double>(lastDayOf(quote, dayOf(*best, widest.back().time)) - first + 1) / static_cast<double>(in.days), 0.0, 1.0);
    return v;
  }
  return v;
}
