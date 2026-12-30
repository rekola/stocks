#include "TestFramework.h"
#include "MarketTestSupport.h"
#include "market/regime/Basket.h"

#include <fstream>
#include <set>

using namespace market;

namespace {

// What is wrong with the shipped file when `lines` are put after it; empty for nothing.
std::string errorWith(const std::string & lines) {
  std::ifstream in(findBasketFile());
  TempDir dir;
  const auto file = dir.path / "basket.csv";
  std::ofstream(file) << in.rdbuf() << lines;
  std::string error;
  const Basket basket = loadBasket(file, error);
  CHECK(basket.empty() == !error.empty());
  return error;
}

}  // namespace

TEST(basket_the_shipped_file_fills_every_grid) {
  std::string error;
  const Basket basket = loadBasket(findBasketFile(), error);
  CHECK(error.empty());
  CHECK(std::count_if(basket.begin(), basket.end(), [](const BasketInstrument & i) { return !i.isPair(); }) == 32);
  CHECK(std::count_if(basket.begin(), basket.end(), [](const BasketInstrument & i) { return i.isPair(); }) == 6);
  // Every class has four blocks on every grid, but for the metals, which have too few 1-minute bars.
  for (const RegimeGrid grid : kRegimeGrids)
    for (const AssetClass c : {AssetClass::Equity, AssetClass::Bond, AssetClass::Commodity, AssetClass::Currency}) {
      const bool noMetals = grid == RegimeGrid::HalfHourOfMinutes && c == AssetClass::Commodity;
      CHECK(blocksOf(basket, c, grid).size() == (noMetals ? 3u : 4u));
    }
  std::set<EdgeKey> edges;
  for (const BasketInstrument & i : basket) {
    const EdgeKey e = i.edge();
    CHECK(e.base.valid() && e.quote.valid() && e.market.valid() && datasetCode(e.dataset) == "BASKET");
    edges.insert(e);
    CHECK(i.resolutions().size() == (i.isPair() ? 2u : 4u));
    for (const RegimeGrid grid : i.grids) {
      const auto collected = i.resolutions();
      CHECK(std::find(collected.begin(), collected.end(), info(grid).bar) != collected.end());
    }
  }
  CHECK(edges.size() == basket.size());
}

TEST(basket_a_pair_per_dollar_is_inverted) {
  BasketInstrument i;
  i.ticker = "USDJPY";
  CHECK(i.isPair() && i.inverted());
  i.ticker = "EURUSD";
  CHECK(!i.inverted());
}

TEST(basket_refuses_what_is_wrong) {
  CHECK(errorWith("").empty());
  CHECK(errorWith("SPY,US78462F1031,equity,growth,1M/1d\n").find("valid ISIN") != std::string::npos);  // the check digit
  CHECK(errorWith("XLK,US78462F1030,equity,growth,1M/1d\n").find("twice") != std::string::npos);
  CHECK(errorWith("SPY,US81369Y8030,equity,growth,1M/1d\n").find("twice") != std::string::npos);
  CHECK(errorWith("SPY,,equity,growth,1M/1d\n").find("no ISIN") != std::string::npos);
  CHECK(errorWith("EURGBP,,currency,pound,1h/5m\n").find("dollar") != std::string::npos);
  CHECK(errorWith("SPY,US78462F1030,stocks,growth,1M/1d\n").find("class") != std::string::npos);
  CHECK(errorWith("SPY,US78462F1030,equity,growth,1y/1d\n").find("grid") != std::string::npos);
  CHECK(errorWith("SPY,US78462F1030,equity,growth\n").find("5 fields") != std::string::npos);
  TempDir dir;
  const auto file = dir.path / "basket.csv";
  std::ofstream(file) << "XLK,US81369Y8030,equity,growth,1M/1d\n";
  std::string error;
  CHECK(loadBasket(file, error).empty() && !error.empty());  // the grids have no other class
}
