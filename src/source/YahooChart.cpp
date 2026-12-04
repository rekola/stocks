#include "source/YahooChart.h"

#include "model/Dates.h"
#include "model/Period.h"

#include <cmath>

using nlohmann::json;

namespace yahoo {

std::string chartUrl(const char * host, const std::string & ticker, const std::string & query) {
  std::string encoded;
  for (char c : ticker) encoded += c == '^' ? std::string("%5E") : std::string(1, c);
  return std::string("https://") + host + "/v8/finance/chart/" + encoded + "?" + query;
}

std::string dailyQuery(const std::string & range) { return "range=" + range + "&interval=1d&events=div%7Csplit"; }

const json * member(const json & o, const char * key) {
  if (!o.is_object()) return nullptr;
  auto it = o.find(key);
  return it == o.end() ? nullptr : &*it;
}

std::optional<double> number(const json * column, size_t i) {
  if (!column || !column->is_array() || i >= column->size() || !(*column)[i].is_number()) return std::nullopt;
  const double v = (*column)[i].get<double>();
  return std::isfinite(v) ? std::optional<double>(v) : std::nullopt;
}

bool parseDaily(const std::string & body, DailyChart & out, std::string & error) {
  // What the answer holds is looked up with find() on what is checked to be an object: a const operator[] on a key that is not
  // there is undefined, and on what is not an object it throws.
  const json doc = json::parse(body, nullptr, /*allow_exceptions=*/false);
  const json * chart = member(doc, "chart");
  if (!chart || !chart->is_object()) {
    error = "not a chart response";
    return false;
  }
  if (const json * failure = member(*chart, "error"); failure && failure->is_object()) {
    const json * description = member(*failure, "description");
    error = description && description->is_string() ? description->get<std::string>() : "the provider reported an error";
    return false;
  }
  const json * results = member(*chart, "result");
  if (!results || !results->is_array() || results->empty() || !results->front().is_object()) {
    error = "no result";
    return false;
  }
  const json & result = results->front();
  const json * timestamps = member(result, "timestamp");
  const json * indicators = member(result, "indicators");
  const json * quotes = indicators ? member(*indicators, "quote") : nullptr;
  if (!timestamps || !timestamps->is_array() || !quotes || !quotes->is_array() || quotes->empty() || !quotes->front().is_object()) {
    error = "no candles";
    return false;
  }
  const json & ts = *timestamps;
  const json & q = quotes->front();
  const json *open = member(q, "open"), *high = member(q, "high"), *low = member(q, "low"), *close = member(q, "close"), *volume = member(q, "volume");

  // A daily bar is keyed by its trading date, not by the instant Yahoo stamps it with: the start of the trading day in the
  // exchange's time zone, for which the chart's meta has today's offset from UTC (see tradingDateOfDailyStamp).
  const json * meta = member(result, "meta");
  int utcOffset = 0;
  if (meta) {
    const json * offset = member(*meta, "gmtoffset");
    if (offset && offset->is_number_integer()) utcOffset = offset->get<int>();
  }
  out = DailyChart{};
  for (size_t i = 0; i < ts.size(); i++) {
    auto o = number(open, i), h = number(high, i), l = number(low, i), c = number(close, i);
    if (!ts[i].is_number_integer() || !o || !h || !l || !c) continue;  // a day without a price
    out.bars.push_back({tradingDateOfDailyStamp(ts[i].get<int64_t>(), utcOffset), *o, *h, *l, *c, number(volume, i).value_or(kUndefined)});
  }
  if (out.bars.empty()) {
    error = "no candles";
    return false;
  }
  if (meta && meta->is_object()) {
    const auto text = [&](const char * key) -> std::string {
      const json * v = member(*meta, key);
      return v && v->is_string() ? v->get<std::string>() : std::string();
    };
    const auto numeric = [&](const char * key, double & into) {
      const json * v = member(*meta, key);
      if (v && v->is_number() && std::isfinite(v->get<double>())) into = v->get<double>();
    };
    out.type = text("instrumentType");
    out.timezone = text("exchangeTimezoneName");
    // Where the history begins.
    const json * first = member(*meta, "firstTradeDate");
    if (first && first->is_number_integer() && first->get<int64_t>() > 0) out.firstTradeDay = dayNumberOfInstant(first->get<int64_t>(), utcOffset);
    // What Yahoo says of the highest and the lowest price: the session's (the day) and the 52 weeks' (the year). The bars the store has of a
    // period override them.
    numeric("regularMarketDayHigh", out.ranges.high[static_cast<size_t>(Period::Day)]);
    numeric("regularMarketDayLow", out.ranges.low[static_cast<size_t>(Period::Day)]);
    numeric("fiftyTwoWeekHigh", out.ranges.high[static_cast<size_t>(Period::Year)]);
    numeric("fiftyTwoWeekLow", out.ranges.low[static_cast<size_t>(Period::Year)]);
    numeric("regularMarketPrice", out.lastPrice);
    const json * when = member(*meta, "regularMarketTime");
    if (when && when->is_number_integer() && when->get<int64_t>() > 0) out.lastTime = when->get<int64_t>();
    if (!(out.lastPrice > 0) || out.lastTime == 0) {  // a price with no time, or a time with no price, is no quote
      out.lastPrice = kUndefined;
      out.lastTime = 0;
    }
  }
  if (const json * events = member(result, "events"); events && events->is_object()) {
    if (const json * dividends = member(*events, "dividends"); dividends && dividends->is_object())
      for (const auto & [key, d] : dividends->items()) {
        const json *date = member(d, "date"), *amount = member(d, "amount");
        if (date && amount && date->is_number_integer() && amount->is_number())
          out.dividends.push_back({tradingDateOfDailyStamp(date->get<int64_t>(), utcOffset), amount->get<double>()});
      }
    if (const json * splits = member(*events, "splits"); splits && splits->is_object())
      for (const auto & [key, sp] : splits->items()) {
        const json *date = member(sp, "date"), *numerator = member(sp, "numerator"), *denominator = member(sp, "denominator"), *ratio = member(sp, "splitRatio");
        const double num = numerator && numerator->is_number() ? numerator->get<double>() : 0.0;
        const double den = denominator && denominator->is_number() ? denominator->get<double>() : 0.0;
        if (date && date->is_number_integer() && num > 0 && den > 0)
          out.splits.push_back({tradingDateOfDailyStamp(date->get<int64_t>(), utcOffset), num / den, ratio && ratio->is_string() ? ratio->get<std::string>() : std::string()});
      }
  }
  return true;
}

void storeDaily(Batch & b, const EdgeKey & edge, Listing listing, const DailyChart & chart) {
  b.appendCandles(edge, Resolution::Day, chart.bars);
  listing.key = edge;
  if (!chart.type.empty()) listing.type = chart.type;
  std::vector<Attribute> said;
  if (chart.firstTradeDay) said.push_back({predicate::firstTradeDay, *chart.firstTradeDay});
  b.setRanges(edge, chart.ranges);
  if (!chart.timezone.empty()) b.setAttribute(edge.market, {predicate::timezone, chart.timezone});
  b.setListing(listing);
  b.setAttributes(edge.base, said);
  // The chart's own last price at its own time: a real quote, newer than a placeholder of the same day (whose time is the day's start).
  if (isDefined(chart.lastPrice)) b.setQuote(edge, Quote{chart.lastPrice, kUndefined, kUndefined, chart.lastTime});
  std::vector<CorporateAction> actions;
  for (const auto & d : chart.dividends) actions.push_back({d.day, ActionKind::Dividend, d.amount, edge.quote, ""});
  for (const auto & s : chart.splits) actions.push_back({s.day, ActionKind::Split, s.ratio, {}, s.text});
  if (!actions.empty()) b.appendActions({edge.base, edge.dataset}, actions);
}

}  // namespace yahoo
