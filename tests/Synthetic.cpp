#include "Synthetic.h"

#include "model/Dates.h"
#include "source/InstrumentLists.h"

#include <map>
#include <random>

LeftOut fillSyntheticData(Store & store, const InstrumentList & list) {
  const int64_t kStart = dayNumber(2026, 1, 1);  // the first trading date: a day number
  const DatasetId synthetic = store.addDataset(kSyntheticDataset, "Synthetic");
  LeftOut leftOut;
  std::map<std::string, std::mt19937> walks;  // one random walk sequence per market, the same every run whatever the order of the list
  std::uniform_real_distribution<double> step(-0.03, 0.032), start(1.5, 300.0), wick(0.0, 0.01), volume(1e3, 1e6);
  for (const ListEntry & e : list) {
    auto walk = walks.find(e.market);
    if (walk == walks.end()) walk = walks.emplace(e.market, std::mt19937(static_cast<unsigned>(walks.size()) * 7919u + 1u)).first;
    std::mt19937 & rng = walk->second;
    const MarketId m = store.addMarket(e.mic, e.market);
    const InstrumentId base = e.kind == InstrumentKind::Currency ? currencyNode(store, e.base) : store.addInstrument("", e.name, e.kind, e.isin);
    const InstrumentId quote = quoteNode(store, e.quote);
    if (!m.valid() || !base.valid() || !quote.valid() || !synthetic.valid()) {
      leftOut.add(e.isin.empty() ? e.name : e.isin);
      continue;
    }
    std::vector<Candle> bars;
    double p = start(rng);
    for (int d = 0; d < 60; d++) {
      double open = p;
      p *= 1.0 + step(rng);
      bars.push_back({kStart + d, open, std::max(open, p) * (1 + wick(rng)), std::min(open, p) * (1 - wick(rng)), p,
                      volume(rng)});
    }
    store.appendCandles({base, quote, m, synthetic}, Resolution::Day, bars);
  }
  return leftOut;
}
