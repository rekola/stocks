#pragma once

#include "model/Store.h"

#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <string>

// What Nordnet's price blocks say and how they are written to the store, in ONE place, so that nothing that reads the store knows whether a price came
// by a poll (a row of an indicator list, read every few minutes) or by a stream (a message of a list's channel, as it happens): both parse the same
// block with `parseIndicatorPrice()` and both write it with `writeIndicatorPrice()`, and the tests of the one are the tests of the other.
// Only the Nordnet adapter's files include this.
namespace nordnet {

// The price block of an indicator (an index, a currency pair, a commodity): the "price" object of a row of the lists
//   {"absoluteDevelopment":..,"accessType":"REALTIME","close":..,"development":..,"high":..,"last":..,"low":..,"orderBookId":"..",
//    "orderBookStatus":"CONTINUOUS_TRADING","priceSource":"MORNINGSTAR","timestamp":1796600178000}
// and the data of a `price` event of the stream of a list, which is the same object. The prices are bare numbers, the time is in milliseconds, and
// `close` is the previous close and `development` a percentage, which neither a poll nor a message writes (the table works them out from the bars
// and the quote). A price with no last price or no time says nothing: no quote, no range.
struct IndicatorPrice {
  std::string orderBookId;
  std::string priceSource;  // whose price it is (MORNINGSTAR): which dataset it is written to
  std::string accessType;   // REALTIME or DELAYED: what the provider says of this price (see `NordnetStream`, which keeps a delayed one from a realtime dataset)
  std::string status;       // the order book's status (CONTINUOUS_TRADING, CLOSED, POST_TRADING, UNKNOWN): said, not used
  bool hasQuote = false;
  Quote quote;
  // Today's bar of the row, with no open and no volume: kept on the row for the history step, never written (a bar is history, and one written at
  // random days misleads: the quote is what a realtime price is).
  bool hasBar = false;
  Candle bar;
  Ranges ranges;  // the day's high and low where the block has them
};

// False if `block` is not an object.
std::optional<IndicatorPrice> parseIndicatorPrice(const nlohmann::json & block);

// The dataset a price of this source is written to: Morningstar's where it says MORNINGSTAR (the lists name the price source of every row), else
// Nordnet's own.
DatasetId datasetOfPriceSource(StoreWrites &, const std::string & priceSource);

// What a price writes: the quote and the day's range of the edge `{base, quote, market, dataset of its source}`, and the edge it wrote, so that the poll
// can say the listing of it; none for a price that says nothing (nothing written). The same call for every price of every list, polled or pushed.
std::optional<EdgeKey> writeIndicatorPrice(StoreWrites &, InstrumentId base, InstrumentId quote, MarketId market, const IndicatorPrice &);

// The returns of one instrument over its periods, from the single-instrument stream (`.../streaming/returns/<orderBookId>`): the event
//   {"timestamp":..,"accessType":"DELAYED","priceSource":"MORNINGSTAR","orderBookId":"..","rows":[{"absoluteDevelopment":46.31,"close":760.77,
//    "development":6.09,"high":872.24,"low":721.08,"period":"YTD","turnOverPerDay":0}, ...]}
// where each row is a period named as the price history names them (DAY_1, WEEK_1, MONTH_1, MONTH_3, MONTH_6, YTD, YEAR_1, YEAR_3, YEAR_5, YEAR_10, ALL),
// `development` its change in per cent, `close` the price it is measured from and `high`/`low` the period's. A period of ours that has a row gets
// its change (the same per cent as the lists' `yield_*`, written the same way: `setChanges`), and the day gets its high and low as the lists' day range
// is (`setRanges`); a period of Nordnet's that is none of ours (MONTH_6, YTD, YEAR_5, ALL) says nothing. No last price comes: it is not written.
struct ReturnsBlock {
  std::string orderBookId, accessType, priceSource;
  Changes changes;
  Ranges ranges;
};
std::optional<ReturnsBlock> parseReturns(const nlohmann::json & event);
// The period of ours that Nordnet's name stands for, as an index into `Changes::pct`; none for a name that is none of ours.
std::optional<size_t> periodOfReturnsName(const std::string & name);
// Writes what the block says to the edge (a change or a range it leaves undefined keeps what is there). False when it says nothing.
bool writeReturns(StoreWrites &, const EdgeKey &, const ReturnsBlock &);

}  // namespace nordnet
