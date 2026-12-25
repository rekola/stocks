#pragma once

#include "model/RegimeGrid.h"
#include "model/Types.h"

#include <filesystem>
#include <string>
#include <vector>

// The basket: the fixed list of instruments that the regime vectors are made from (data/regimes/basket.csv), each in a block of an asset class.
// It is a file, not code, and it names no provider: a ticker is the exchange's, a pair is its two currencies.
namespace market {

enum class AssetClass : uint8_t { Equity, Bond, Commodity, Currency };
inline constexpr size_t kAssetClassCount = 4;
const char * name(AssetClass);

struct BasketInstrument {
  std::string ticker;  // "XLK", or a currency pair as its two codes, "USDJPY"
  std::string isin;    // empty for a pair
  AssetClass assetClass = AssetClass::Equity;
  std::string block;
  std::vector<RegimeGrid> grids;  // where it is used

  bool isPair() const { return isin.empty(); }
  // A pair quoted per dollar (USDJPY), whose returns are turned round so that up is always up against the dollar. The bars are stored as quoted.
  bool inverted() const { return isPair() && ticker.rfind("USD", 0) == 0; }
  bool usedOn(RegimeGrid) const;
  // The key its bars are stored under, in the dataset BASKET. An ETF has no market (XXXX), like a pair: its bars are of all the venues it trades on,
  // and a fund that moves its listing is one series still.
  EdgeKey edge() const;
  // The resolutions that are collected: every one a grid has for an ETF, also where its grids do not use it yet, since a bar that is not collected in time cannot be had
  // later; for a pair the ones of its grids.
  std::vector<Resolution> resolutions() const;
};
using Basket = std::vector<BasketInstrument>;

// Reads the file. Empty, with `error` naming the line, for a wrong number of fields, an unknown class or grid, an ISIN that is not valid, a pair that is not two currencies with the
// dollar on one side, a ticker or an ISIN given twice, and a grid with no instrument of some class.
Basket loadBasket(const std::filesystem::path & file, std::string & error);
// The file of the data directory; empty where there is none.
std::filesystem::path findBasketFile();
// The blocks of a class that have an instrument on the grid, in the order of the file.
std::vector<std::string> blocksOf(const Basket &, AssetClass, RegimeGrid);
// A line for each block, for a person to read.
std::string describe(const Basket &);

}  // namespace market
