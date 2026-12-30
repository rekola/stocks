#include "source/YahooBars.h"

#include "model/Dates.h"
#include "source/YahooChart.h"

#include <algorithm>

using nlohmann::json;

namespace {

constexpr int64_t kDaySeconds = 86400;

struct Interval {
  const char * name;   // the endpoint's, and what `dataGranularity` says
  const char * range;  // what asks for all there is; null: asked for by dates
  int64_t reach;       // how far back from now a date may be, in seconds; 0: no limit
  int64_t window;      // the most one request may span, in seconds; 0: no limit
};

// An hour inside the provider's limits: the request arrives later than `now`.
const Interval * intervalOf(Resolution r) {
  static const Interval minute{"1m", nullptr, 30 * kDaySeconds - 3600, 8 * kDaySeconds - 3600}, five{"5m", "60d", 60 * kDaySeconds - 3600, 0},
      hour{"1h", "730d", 730 * kDaySeconds - 3600, 0}, day{"1d", nullptr, 0, 0};
  switch (r) {
    case Resolution::Min1: return &minute;
    case Resolution::Min5: return &five;
    case Resolution::Hour1: return &hour;
    case Resolution::Day: return &day;
    case Resolution::Min2:
    case Resolution::Min15:
    case Resolution::Min30:
    case Resolution::Hour4:
    case Resolution::Week:
    case Resolution::Month:
    case Resolution::Quarter: break;
  }
  return nullptr;
}

int64_t integerOf(const json * v) { return v && v->is_number_integer() ? v->get<int64_t>() : 0; }

// When the regular session the answer was made in, or the last one before it, ends; 0 where it does not say. It knows of half days.
Timestamp sessionEndOf(const json & meta) {
  const json * periods = yahoo::member(meta, "currentTradingPeriod");
  const json * regular = periods ? yahoo::member(*periods, "regular") : nullptr;
  return regular ? integerOf(yahoo::member(*regular, "end")) : 0;
}

void put(std::vector<Candle> & bars, const Candle & bar) {
  const auto at = std::lower_bound(bars.begin(), bars.end(), bar.time, [](const Candle & c, int64_t key) { return c.time < key; });
  if (at != bars.end() && at->time == bar.time) *at = bar;
  else bars.insert(at, bar);
}

}  // namespace

YahooPace YahooBars::defaultPace() {
  YahooPace pace;
  pace.interval = std::chrono::milliseconds(1000);  // beside the four a second of YahooSource
  return pace;
}

YahooBars::YahooBars(YahooPace pace) : pace_(std::move(pace)), session_(std::make_unique<YahooSession>(pace_)) {}

std::vector<std::string> YahooBars::queries(const BarRequest & request) {
  const Interval * interval = intervalOf(request.resolution);
  if (!interval) return {};
  const std::string rest = std::string("&interval=") + interval->name + "&events=div%7Csplit";
  const Timestamp earliest = interval->reach ? request.now - interval->reach : 0;
  if (interval->range && (!request.from || *request.from < earliest)) return {std::string("range=") + interval->range + rest};
  std::vector<std::string> out;
  for (Timestamp from = std::max(request.from.value_or(earliest), earliest); from < request.now;) {
    const Timestamp to = interval->window ? std::min(from + interval->window, request.now) : request.now;
    out.push_back("period1=" + std::to_string(from) + "&period2=" + std::to_string(to) + rest);
    from = to;
  }
  return out;
}

BarFeed::Outcome YahooBars::parse(const std::string & body, const BarRequest & request, BarAnswer & answer, std::string & error) {
  const auto invalid = [&](std::string why) {
    error = std::move(why);
    return Outcome::Invalid;
  };
  const Interval * interval = intervalOf(request.resolution);
  if (!interval) return invalid("no such bars");
  const json doc = json::parse(body, nullptr, /*allow_exceptions=*/false);
  const json * chart = yahoo::member(doc, "chart");
  const json * results = chart ? yahoo::member(*chart, "result") : nullptr;
  if (!results || !results->is_array() || results->empty()) return invalid("not a chart response");
  const json & result = results->front();
  const json * meta = yahoo::member(result, "meta");
  if (!meta) return invalid("a chart that does not say what its bars are");
  const json * granularity = yahoo::member(*meta, "dataGranularity");
  if (!granularity || *granularity != interval->name)
    return invalid(std::string("asked for ") + interval->name + " bars and got " + (granularity ? granularity->dump() : "unnamed ones"));

  const json * timestamps = yahoo::member(result, "timestamp");
  if (!timestamps) return Outcome::Ok;  // nothing traded in the time asked for
  const json * indicators = yahoo::member(result, "indicators");
  // The first (and only) row of columns of a kind of indicator.
  const auto columns = [&](const char * kind) -> const json * {
    const json * rows = indicators ? yahoo::member(*indicators, kind) : nullptr;
    return rows && rows->is_array() && !rows->empty() && rows->front().is_object() ? &rows->front() : nullptr;
  };
  const json * quote = columns("quote");
  if (!timestamps->is_array() || !quote) return invalid("no columns of prices");
  const json *open = yahoo::member(*quote, "open"), *high = yahoo::member(*quote, "high"), *low = yahoo::member(*quote, "low"), *close = yahoo::member(*quote, "close"),
             *volume = yahoo::member(*quote, "volume");
  const bool daily = request.resolution == Resolution::Day;
  const json * adjustedColumns = daily ? columns("adjclose") : nullptr;
  const json * adjusted = adjustedColumns ? yahoo::member(*adjustedColumns, "adjclose") : nullptr;
  if (daily && !adjusted) return invalid("daily bars without their adjusted closes");
  const int offset = static_cast<int>(integerOf(yahoo::member(*meta, "gmtoffset")));
  const Timestamp sessionEnd = request.currencyPair ? 0 : sessionEndOf(*meta);
  const int64_t sessionDay = dayNumberOfInstant(sessionEnd);

  for (size_t i = 0; i < timestamps->size(); i++) {
    if (!(*timestamps)[i].is_number_integer()) continue;
    const Timestamp at = (*timestamps)[i].get<int64_t>();
    const auto o = yahoo::number(open, i), h = yahoo::number(high, i), l = yahoo::number(low, i), c = yahoo::number(close, i);
    if (!o || !h || !l || !c || !(*o > 0) || !(*h > 0) || !(*l > 0) || !(*c > 0)) continue;  // a bar with no trade
    Candle bar{0, *o, *h, *l, *c, yahoo::number(volume, i).value_or(kUndefined)};
    if (daily) {
      const auto a = yahoo::number(adjusted, i);
      if (!a || !(*a > 0)) continue;
      bar.time = tradingDateOfDailyStamp(at, offset);
      // The bar of the session that has not ended yet.
      if (sessionEnd ? bar.time >= sessionDay && request.now < sessionEnd : bar.time >= dayNumberOfInstant(request.now, offset)) continue;
      const double factor = *a / *c;
      bar.open *= factor, bar.high *= factor, bar.low *= factor, bar.close = *a;
    } else {
      // The bars of a US session of hours start at half past; every other bar on a multiple of its length. What starts anywhere else is the price
      // of the moment or the closing print, put after the bars, and no bar.
      const int64_t length = seconds(request.resolution);
      const int64_t phase = request.resolution == Resolution::Hour1 && !request.currencyPair ? length / 2 : 0;
      if (at % length != phase) continue;
      const Timestamp end = sessionEnd && dayNumberOfInstant(at) == sessionDay ? std::min(at + length, sessionEnd) : at + length;  // the last hour is a short one
      if (end > request.now || end <= at) continue;
      bar.time = slotOfInstant(request.resolution, at);
    }
    put(answer.bars, bar);
  }
  if (const json * events = yahoo::member(result, "events"))
    for (const char * kind : {"dividends", "splits"})
      if (const json * list = yahoo::member(*events, kind); list && list->is_object())
        for (const auto & [key, event] : list->items())
          if (const Timestamp date = integerOf(yahoo::member(event, "date"))) answer.adjustments.push_back(tradingDateOfDailyStamp(date, offset));
  return Outcome::Ok;
}

BarFeed::Outcome YahooBars::fetch(Http & http, const BarRequest & request, const Wait & wait, BarAnswer & answer, std::string & error) {
  answer = {};
  if (session_->refused()) session_ = std::make_unique<YahooSession>(pace_);  // whoever asks has waited
  const std::string ticker = request.currencyPair ? request.symbol + "=X" : request.symbol;
  for (const std::string & query : queries(request)) {
    std::string body;
    switch (session_->chart(http, ticker, query, /*onDemand=*/false, wait, body, error)) {
      case YahooSession::Answer::Ok: break;
      case YahooSession::Answer::Missing: return Outcome::Missing;
      case YahooSession::Answer::Refused: return Outcome::Refused;
      case YahooSession::Answer::Offline: return Outcome::Offline;
      case YahooSession::Answer::Stopped: return Outcome::Stopped;
    }
    if (const Outcome outcome = parse(body, request, answer, error); outcome != Outcome::Ok) return outcome;
  }
  std::sort(answer.adjustments.begin(), answer.adjustments.end());
  answer.adjustments.erase(std::unique(answer.adjustments.begin(), answer.adjustments.end()), answer.adjustments.end());
  return Outcome::Ok;
}
