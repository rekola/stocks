#include "market/regime/Basket.h"

#include "model/Isin.h"
#include "source/DataDirectory.h"
#include "source/DatasetCodes.h"

#include <algorithm>
#include <fstream>
#include <optional>
#include <set>
#include <sstream>

namespace market {

namespace {

constexpr AssetClass kClasses[kAssetClassCount] = {AssetClass::Equity, AssetClass::Bond, AssetClass::Commodity, AssetClass::Currency};

std::vector<std::string> split(const std::string & text, char separator) {
  std::vector<std::string> out(1);
  for (const char c : text) {
    if (c == separator) out.emplace_back();
    else out.back() += c;
  }
  return out;
}

std::optional<AssetClass> classOfName(const std::string & text) {
  for (const AssetClass c : kClasses)
    if (text == name(c)) return c;
  return std::nullopt;
}

bool isDollarPair(const std::string & ticker) {
  if (ticker.size() != 6 || !std::all_of(ticker.begin(), ticker.end(), [](char c) { return c >= 'A' && c <= 'Z'; })) return false;
  return (ticker.substr(0, 3) == "USD") != (ticker.substr(3) == "USD");
}

// The instrument a line says; none, with `error`, where it says none.
std::optional<BasketInstrument> parseLine(const std::string & line, std::string & error) {
  const std::vector<std::string> f = split(line, ',');
  if (f.size() != 5) {
    error = "expected 5 fields (ticker,isin,class,block,grids), found " + std::to_string(f.size());
    return std::nullopt;
  }
  BasketInstrument i;
  i.ticker = f[0];
  i.isin = f[1];
  i.block = f[3];
  if (i.ticker.empty() || i.block.empty()) {
    error = "the ticker and the block cannot be empty";
    return std::nullopt;
  }
  if (!i.isin.empty() && !isValidIsin(i.isin)) {
    error = "'" + i.isin + "' is not a valid ISIN";
    return std::nullopt;
  }
  if (i.isin.empty() && !isDollarPair(i.ticker)) {
    error = "'" + i.ticker + "' has no ISIN and is not a currency pair with the dollar on one side";
    return std::nullopt;
  }
  const auto assetClass = classOfName(f[2]);
  if (!assetClass) {
    error = "unknown class '" + f[2] + "'";
    return std::nullopt;
  }
  i.assetClass = *assetClass;
  for (const std::string & id : split(f[4], ' ')) {
    const auto grid = gridOfId(id);
    if (!grid || i.usedOn(*grid)) {
      error = (grid ? "the grid is given twice: '" : "unknown grid '") + id + "'";
      return std::nullopt;
    }
    i.grids.push_back(*grid);
  }
  return i;
}

}  // namespace

const char * name(AssetClass c) {
  switch (c) {
    case AssetClass::Equity: return "equity";
    case AssetClass::Bond: return "bond";
    case AssetClass::Commodity: return "commodity";
    case AssetClass::Currency: return "currency";
  }
  return "";
}

bool BasketInstrument::usedOn(RegimeGrid grid) const { return std::find(grids.begin(), grids.end(), grid) != grids.end(); }

EdgeKey BasketInstrument::edge() const {
  const auto key = [](const std::optional<NodeKey> & k) { return k ? k->value : 0; };
  EdgeKey e;
  e.base.value = key(isPair() ? currencyKey(ticker.substr(0, 3)) : instrumentKey(isin));
  e.quote.value = key(currencyKey(isPair() ? ticker.substr(3) : "USD"));
  e.market.value = key(marketKey(kNoMarket));
  e.dataset.value = key(datasetKey(kBasketDataset));
  return e;
}

std::vector<Resolution> BasketInstrument::resolutions() const {
  std::vector<Resolution> out;
  for (const RegimeGrid grid : kRegimeGrids)
    if (const Resolution r = info(grid).bar; (!isPair() || usedOn(grid)) && std::find(out.begin(), out.end(), r) == out.end()) out.push_back(r);
  return out;
}

Basket loadBasket(const std::filesystem::path & file, std::string & error) {
  error.clear();
  std::ifstream in(file);
  if (!in) {
    error = file.string() + ": cannot be read";
    return {};
  }
  Basket basket;
  std::set<std::string> said;
  std::string line;
  for (int number = 1; std::getline(in, line); number++) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty() || line[0] == '#' || line == "ticker,isin,class,block,grids") continue;
    std::string why;
    auto instrument = parseLine(line, why);
    if (instrument && !said.insert(instrument->ticker).second) why = "the ticker " + instrument->ticker + " is given twice";
    if (instrument && !instrument->isin.empty() && !said.insert(instrument->isin).second) why = "the ISIN " + instrument->isin + " is given twice";
    if (!why.empty()) {
      error = file.string() + ":" + std::to_string(number) + ": " + why;
      return {};
    }
    basket.push_back(std::move(*instrument));
  }
  for (const RegimeGrid grid : kRegimeGrids)
    for (const AssetClass c : kClasses)
      if (blocksOf(basket, c, grid).empty()) {
        error = file.string() + ": the grid " + info(grid).id + " has no " + name(c);
        return {};
      }
  return basket;
}

std::filesystem::path findBasketFile() {
  const std::filesystem::path directory = findDataDirectory("regimes");
  return directory.empty() ? directory : directory / "basket.csv";
}

std::vector<std::string> blocksOf(const Basket & basket, AssetClass c, RegimeGrid grid) {
  std::vector<std::string> out;
  for (const BasketInstrument & i : basket)
    if (i.assetClass == c && i.usedOn(grid) && std::find(out.begin(), out.end(), i.block) == out.end()) out.push_back(i.block);
  return out;
}

std::string describe(const Basket & basket) {
  std::ostringstream out;
  for (const RegimeGrid grid : kRegimeGrids) {
    out << info(grid).id << "\n";
    for (const AssetClass c : kClasses)
      for (const std::string & block : blocksOf(basket, c, grid)) {
        out << "  " << name(c) << " / " << block << ":";
        for (const BasketInstrument & i : basket)
          if (i.assetClass == c && i.block == block && i.usedOn(grid)) out << " " << i.ticker << (i.inverted() ? " (inverted)" : "");
        out << "\n";
      }
  }
  return out.str();
}

}  // namespace market
