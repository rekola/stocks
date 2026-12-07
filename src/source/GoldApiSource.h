#pragma once

#include "history/HistoryProvider.h"
#include "source/DatasetCodes.h"
#include "source/Source.h"

#include <chrono>
#include <string>
#include <vector>

// gold-api.com (https://api.gold-api.com): the spot prices of metals and a few coins, no key. One request lists the symbols
// (`/symbols`: Gold XAU, Silver XAG, Platinum XPT, Palladium XPD, Copper HG, Bitcoin BTC, Ethereum ETH ...), and one request a price
// for a symbol in a currency (`/price/XAU/USD`: the price, the currency, the time it was updated). Every symbol is asked for in dollars only:
// the API takes other currencies (EUR, GBP, SEK, JPY, CHF ...), but a price in one is the dollar price of the same instant times a constant
// `exchangeRate` it says (measured, docs/prices-in-other-currencies.md), so it is no second price and we convert ourselves where we need one.
//
// Each symbol is an instrument (by the ISIN source/KnownIsins.h gives it: the real one of the commodity for the metals, one of ours for the coins), priced as it is quoted on XXXX (the market of what is priced and
// not traded), one edge for each currency (the constructor's `currencies`, dollars) in the dataset "GOLD-API": its quote, at the instant the API says it was updated,
// whose last price is the price (no bar: a live price is not history, and the API has no history), replaced at every load.
// A price is for the unit its row names ("Gold, per troy oz", "Copper, per tonne", a coin per coin): the unit goes with the ISIN (every source
// that has the instrument gives it in that one), and the API says none, so it is the adapter's (the table in GoldApiSource.cpp), which also
// converts what the API quotes otherwise (copper, per pound, is multiplied to be per metric tonne). The physical estimate (PhysicalSource) uses gold and platinum per troy ounce.
// The API says of its prices only that they come from several data providers, the next one taking over when one is down, and that it checks them
// against each other; not which provider answered, nor how a price is made of them (no median or mean is claimed). So a price is the API's own: it
// may differ a little from any one market's or source's, and which provider gave it can change between two loads. The API itself says it cannot
// guarantee the data and that prices are to be verified before a financial decision.
// The metals are commodities, so they are in the Commodities preset; the coins are of no kind. The physical metals estimate (PhysicalSource)
// reads the gold here.
//
// The symbols (and the currencies, if more than one is asked for) are loaded one answer at a time with a pause, gold first so that what is estimated from it need not
// wait; each symbol is one publication. A refusal (403, 429) ends the load; another failure ends only that request.
//
// The price of a row that is shown is read again and again by the load coordinator as a `Live` offer (`historyProvider()`, load/Offer.h): one edge a
// request, each `liveInterval` after its last, at the API's published rate (six requests a second: `perMinute`, with room left for the whole-source load
// above, which finds the symbols and keeps the rows that are not shown). The API only publishes a new price every 30 seconds (its `updatedAt`), so a
// price is seen at most a second or two after it appears, instead of up to the load's 20 s later.
class GoldApiSource : public Source {
 public:
  explicit GoldApiSource(std::chrono::milliseconds refresh = std::chrono::minutes(2), std::chrono::milliseconds pause = std::chrono::milliseconds(250),
                           std::vector<std::string> currencies = {"USD"}, std::chrono::milliseconds liveInterval = std::chrono::seconds(1));

  std::string name() const override { return "gold-api"; }
  std::vector<std::string> datasetCodes() const override { return {kGoldApiDataset}; }
  std::string description() const override { return "gold-api.com: spot prices of gold, silver, platinum, palladium, copper and two coins, in dollars (no key)"; }
  void load(Store &, Http &, SourceListener &) override;
  Timeliness timeliness() const override { return Timeliness::Realtime; }  // the price is the API's of the moment (its `updatedAt` says when)
  std::chrono::milliseconds refreshInterval() const override { return refresh_; }
  std::shared_ptr<HistoryProvider> historyProvider() override { return live_; }

  struct Symbol {
    std::string symbol, name;
  };
  struct Price {
    std::string symbol, name, currency;
    double price = 0;
    Timestamp time = 0;  // when the price was updated, in UTC seconds
  };
  // The `/symbols` answer; false, with `error` set, when it is not a list of symbols. A row without a symbol is left out.
  static bool parseSymbols(const std::string & body, std::vector<Symbol> & out, std::string & error);
  // A `/price` answer; false, with `error` set, when it has no price above zero, or no currency, symbol or update time.
  static bool parsePrice(const std::string & body, Price & out, std::string & error);

 private:
  std::chrono::milliseconds refresh_, pause_;
  std::vector<std::string> currencies_;
  std::vector<Symbol> known_;  // the last list that was read: kept where a later request fails
  std::shared_ptr<HistoryProvider> live_;  // the Live offer: the price of an edge, read on its own
};
