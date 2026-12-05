#include "source/YahooHistory.h"

#include "model/Dates.h"
#include "source/DatasetCodes.h"
#include "source/YahooChart.h"

#include <cmath>

using nlohmann::json;

std::string YahooHistory::dataset() const { return kYahooDataset; }

std::optional<HistoryProvider::Need> YahooHistory::need(const Snapshot & snapshot, const EdgeKey & edge, Period period) const {
  auto listing = snapshot.listing(edge);
  if (!listing || listing->symbol.empty() || session_->isMissing(listing->symbol)) return std::nullopt;
  // The daily queue first, whatever the period: the row's price, change and trace are made of it. Only a queue counts as having it; the placeholder
  // quote that an entry starts with is not data.
  const auto days = snapshot.coverage(edge, Resolution::Day);
  if (!days || (period != Period::Year3 && period != Period::Year10)) return Need{kDaily, days.has_value(), days ? days->fetched : 0};
  const Covered covered = periodCovered(snapshot, edge, period);
  return Need{kWeekly, covered.covered, covered.fetched};
}

bool YahooHistory::parse(const std::string & body, std::vector<Candle> & bars, std::string & error) {
  const json doc = json::parse(body, nullptr, /*allow_exceptions=*/false);
  const json * chart = yahoo::member(doc, "chart");
  const json * results = chart ? yahoo::member(*chart, "result") : nullptr;
  if (!results || !results->is_array() || results->empty() || !results->front().is_object()) {
    error = "no result";
    return false;
  }
  const json & result = results->front();
  const json * timestamps = yahoo::member(result, "timestamp");
  const json * indicators = yahoo::member(result, "indicators");
  const json * quotes = indicators ? yahoo::member(*indicators, "quote") : nullptr;
  if (!timestamps || !timestamps->is_array() || !quotes || !quotes->is_array() || quotes->empty() || !quotes->front().is_object()) {
    error = "no candles";
    return false;
  }
  int utcOffset = 0;
  if (const json * meta = yahoo::member(result, "meta")) {
    const json * offset = yahoo::member(*meta, "gmtoffset");
    if (offset && offset->is_number_integer()) utcOffset = offset->get<int>();
  }
  const json & q = quotes->front();
  const json *open = yahoo::member(q, "open"), *high = yahoo::member(q, "high"), *low = yahoo::member(q, "low"), *close = yahoo::member(q, "close"),
             *volume = yahoo::member(q, "volume");
  bars.clear();
  for (size_t i = 0; i < timestamps->size(); i++) {
    const json & t = (*timestamps)[i];
    auto o = yahoo::number(open, i), h = yahoo::number(high, i), l = yahoo::number(low, i), c = yahoo::number(close, i);
    if (!t.is_number_integer() || !o || !h || !l || !c) continue;
    const int64_t key = weekStart(tradingDateOfDailyStamp(t.get<int64_t>(), utcOffset));
    const Candle bar{key, *o, *h, *l, *c, yahoo::number(volume, i).value_or(kUndefined)};
    if (!bars.empty() && bars.back().time == key) bars.back() = bar;  // the same week twice: the later
    else bars.push_back(bar);
  }
  if (bars.empty()) {
    error = "no candles";
    return false;
  }
  return true;
}

HistoryProvider::Outcome YahooHistory::load(Store & store, Http & http, const EdgeKey & edge, int request, const Wait &) {
  auto listing = store.snapshot()->listing(edge);
  if (!listing || listing->symbol.empty()) return Outcome::Missing;
  const std::string & ticker = listing->symbol;
  if (session_->isMissing(ticker)) return Outcome::Missing;
  const bool daily = request == kDaily;
  std::string body, error;
  switch (session_->chart(http, ticker, daily ? yahoo::dailyQuery(session_->pace().range) : yahoo::weeklyQuery(), /*onDemand=*/true, YahooSession::sleepFor, body, error)) {
    case YahooSession::Answer::Refused: return Outcome::Refused;
    case YahooSession::Answer::Stopped:
    case YahooSession::Answer::Offline: return Outcome::Offline;
    case YahooSession::Answer::Missing: session_->missing(ticker); return Outcome::Missing;
    case YahooSession::Answer::Ok: break;
  }
  if (daily) {
    yahoo::DailyChart chart;
    if (!yahoo::parseDaily(body, chart, error)) {
      session_->missing(ticker);
      return Outcome::Missing;
    }
    store.batch([&](Batch & b) { yahoo::storeDaily(b, edge, *listing, chart); });
    return Outcome::Ok;
  }
  std::vector<Candle> bars;
  if (!parse(body, bars, error)) return Outcome::Missing;
  store.appendCandles(edge, Resolution::Week, bars);
  return Outcome::Ok;
}
