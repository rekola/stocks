#include "source/NordnetPrice.h"

#include "model/Dates.h"
#include "model/Period.h"
#include "source/DatasetCodes.h"

#include <nlohmann/json.hpp>

using nlohmann::json;

namespace nordnet {
namespace {

std::string textOf(const json & o, const char * key) {
  auto it = o.find(key);
  return it != o.end() && it->is_string() ? it->get<std::string>() : std::string();
}

std::optional<double> numberOf(const json & o, const char * key) {
  auto it = o.find(key);
  return it != o.end() && it->is_number() ? std::optional<double>(it->get<double>()) : std::nullopt;
}

}  // namespace

std::optional<IndicatorPrice> parseIndicatorPrice(const json & p) {
  if (!p.is_object()) return std::nullopt;
  IndicatorPrice r;
  r.orderBookId = textOf(p, "orderBookId");
  r.priceSource = textOf(p, "priceSource");
  r.accessType = textOf(p, "accessType");
  r.status = textOf(p, "orderBookStatus");
  // The prices are bare numbers here, not {"price": ...} as in the search lists.
  int64_t tick = 0;  // milliseconds in the answer, seconds from here on
  if (auto it = p.find("timestamp"); it != p.end() && it->is_number_integer()) tick = it->get<int64_t>() / 1000;
  const auto h = numberOf(p, "high"), l = numberOf(p, "low"), c = numberOf(p, "last");
  if (c && tick > 0) {
    r.hasQuote = true;
    r.quote = {*c, numberOf(p, "bid").value_or(kUndefined), numberOf(p, "ask").value_or(kUndefined), tick};
    r.hasBar = true;
    // No open and no volume: undefined, and so are the high and the low where the row has none (the London metals give only the last price).
    // Keyed by the date of the last tick in UTC.
    r.bar = {dayNumberOfInstant(tick), kUndefined, h.value_or(kUndefined), l.value_or(kUndefined), *c, kUndefined};
    r.ranges.high[static_cast<size_t>(Period::Day)] = h.value_or(kUndefined);  // the session's high and low: the day's
    r.ranges.low[static_cast<size_t>(Period::Day)] = l.value_or(kUndefined);
  }
  return r;
}

DatasetId datasetOfPriceSource(StoreWrites & w, const std::string & priceSource) {
  return priceSource == "MORNINGSTAR" ? w.addDataset(kMorningstarDataset, "Morningstar") : w.addDataset(kNordnetDataset, "Nordnet");
}

std::optional<EdgeKey> writeIndicatorPrice(StoreWrites & w, InstrumentId base, InstrumentId quote, MarketId market, const IndicatorPrice & price) {
  if (!price.hasBar) return std::nullopt;
  const EdgeKey edge{base, quote, market, datasetOfPriceSource(w, price.priceSource)};
  // The quote, which makes the edge: the realtime price is no bar (a bar is history, and written at random days it misleads).
  if (price.hasQuote) w.setQuote(edge, price.quote);
  w.setRanges(edge, price.ranges);
  return edge;
}

std::optional<size_t> periodOfReturnsName(const std::string & name) {
  // The names of the price history's periods (NordnetHistory), against ours; the ones with no row here have no period of ours.
  static const std::pair<const char *, Period> table[] = {{"DAY_1", Period::Day},      {"WEEK_1", Period::Week},    {"MONTH_1", Period::Month},
                                                          {"MONTH_3", Period::Quarter}, {"YEAR_1", Period::Year},    {"YEAR_3", Period::Year3},
                                                          {"YEAR_10", Period::Year10}};
  for (const auto & [id, period] : table)
    if (name == id) return static_cast<size_t>(period);
  return std::nullopt;
}

std::optional<ReturnsBlock> parseReturns(const json & e) {
  if (!e.is_object()) return std::nullopt;
  auto rows = e.find("rows");
  if (rows == e.end() || !rows->is_array()) return std::nullopt;
  ReturnsBlock r;
  r.orderBookId = textOf(e, "orderBookId");
  r.accessType = textOf(e, "accessType");
  r.priceSource = textOf(e, "priceSource");
  for (const json & row : *rows) {
    if (!row.is_object()) continue;
    const auto period = periodOfReturnsName(textOf(row, "period"));
    if (!period) continue;
    if (const auto d = numberOf(row, "development")) r.changes.pct[*period] = *d;
    // Only the day's range is what a poll writes (the list's price block): the other periods' are the bars' to say.
    if (*period == static_cast<size_t>(Period::Day)) {
      r.ranges.high[*period] = numberOf(row, "high").value_or(kUndefined);
      r.ranges.low[*period] = numberOf(row, "low").value_or(kUndefined);
    }
  }
  return r;
}

bool writeReturns(StoreWrites & w, const EdgeKey & edge, const ReturnsBlock & block) {
  if (!block.changes.says() && !block.ranges.says()) return false;
  if (block.changes.says()) w.setChanges(edge, block.changes);
  if (block.ranges.says()) w.setRanges(edge, block.ranges);
  return true;
}

}  // namespace nordnet
