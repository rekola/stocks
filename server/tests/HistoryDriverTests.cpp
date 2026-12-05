// The server's history driver, against the real HistoryLoader and a provider of the test's own (no network, no provider of the application's).
#include "TestFramework.h"
#include "FakeHttp.h"
#include "market/HistoryDriver.h"
#include "model/Period.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <set>
#include <thread>

namespace {

using namespace std::chrono_literals;

// A provider that says what it is told of each edge (by the symbol of its listing) and records what it was asked.
int64_t today();

class ScriptedProvider : public HistoryProvider {
 public:
  std::string dataset() const override { return "SCRIPT"; }
  // One offer for the edges of the dataset, as many at once as `batch`. An edge the store has (`stored`) is one the offer does not serve: what the
  // planner makes of the coverage is its own tests'; here it is only that the driver does not ask for what the loader leaves out.
  std::vector<load::Offer> offers() const override {
    load::Offer o;
    o.id = 0;
    o.datasets = {dataset()};
    o.serves = [this](const Snapshot & s, const EdgeKey & edge) { return stored.count(s.symbol(edge)) == 0; };
    o.gives = {Resolution::Day};
    o.span = load::days(100000);
    o.edgesPerRequest = batch;
    o.freshness = life.count() > 0 ? load::Freshness::lasts(life) : load::Freshness::settled();
    return {o};
  }
  Outcome load(Store & store, Http &, const EdgeKey & edge, int, const Wait &) override {
    const std::string symbol = store.snapshot()->symbol(edge);
    {
      std::lock_guard lock(mutex);
      asked.push_back(symbol);
    }
    if (loadDelay.count()) std::this_thread::sleep_for(loadDelay);
    const Outcome outcome = outcomeOf(symbol);
    if (outcome == Outcome::Ok && life.count() > 0) {  // what is good for a time is something that was written: four hundred days up to today
      std::vector<Candle> bars;
      for (int64_t d = today() - 399; d <= today(); d++) bars.push_back({d, 1, 2, 0.5, 1.5, kUndefined});
      store.appendCandles(edge, Resolution::Day, bars);
    }
    return outcome;
  }
  std::vector<Outcome> loadBatch(Store & store, Http & http, const std::vector<EdgeKey> & edges, int request, const Wait & wait) override {
    {
      std::lock_guard lock(mutex);
      batches.push_back(edges.size());
    }
    return HistoryProvider::loadBatch(store, http, edges, request, wait);
  }
  Outcome outcomeOf(const std::string & symbol) const { return missing.count(symbol) ? Outcome::Missing : Outcome::Ok; }

  std::vector<std::string> askedList() {
    std::lock_guard lock(mutex);
    return asked;
  }
  size_t count(const std::string & symbol) {
    std::lock_guard lock(mutex);
    return static_cast<size_t>(std::count(asked.begin(), asked.end(), symbol));
  }
  size_t askedCount() {
    std::lock_guard lock(mutex);
    return asked.size();
  }

  std::set<std::string> stored, missing;
  std::chrono::seconds life{0};
  std::chrono::milliseconds loadDelay{0};
  size_t batch = 1;
  std::mutex mutex;
  std::vector<std::string> asked;
  std::vector<size_t> batches;
};

// Today's day number: the bars the tests make are recent, as the planner (which reads the days between the first and the last bar) would have them.
int64_t today() { return dayNumberOfInstant(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count()); }

// The edges: a symbol and a market capitalisation each (a negative one: none said), every one with a daily bar so that it is a row.
std::shared_ptr<Store> seeded(const std::vector<std::pair<std::string, double>> & edges) {
  std::shared_ptr<Store> store(makeMemoryStore().release());
  store->batch([&](Batch & b) {
    const DatasetId dataset = b.addDataset("SCRIPT", "Script");
    const MarketId market = b.addMarket("XXXX", "none");
    const InstrumentId usd = b.addInstrument("USD", "US dollar", InstrumentKind::Currency);
    int n = 0;
    for (const auto & [symbol, cap] : edges) {
      const InstrumentId base = b.addInstrument(symbol, symbol, InstrumentKind::Currency);
      const EdgeKey edge{base, usd, market, dataset};
      b.setListing({edge, symbol, "id-" + symbol, "book-" + symbol, "T", symbol});
      b.appendCandles(edge, Resolution::Day, {{today() - 5 + n++, 1, 2, 0.5, 1.5, kUndefined}});
      if (cap >= 0) b.setAttribute(NodeRef(base), {"market-cap", cap});
    }
  });
  return store;
}

HistoryLoader::Options quickLoader() {
  HistoryLoader::Options o;
  o.pause = 0ms;
  return o;
}

template <class F>
bool eventually(F && done, std::chrono::milliseconds limit = 10s) {
  const auto until = std::chrono::steady_clock::now() + limit;
  while (std::chrono::steady_clock::now() < until) {
    if (done()) return true;
    std::this_thread::sleep_for(5ms);
  }
  return done();
}

HistoryDriver::Options quickDriver(size_t batch) {
  HistoryDriver::Options o;
  o.batch = batch;
  o.sweep_pause = 10ms;
  o.empty_pause = 10ms;
  o.slice = 5ms;
  return o;
}

}  // namespace

TEST(history_driver_orders_the_edges_by_market_cap_the_largest_first) {
  const auto store = seeded({{"NONE1", -1}, {"SMALL", 5}, {"HUGE", 5e11}, {"NONE2", -1}, {"MID", 3e6}});
  const auto edges = HistoryDriver::order(*store->snapshot());
  std::vector<std::string> symbols;
  for (const EdgeKey & e : edges) symbols.push_back(store->snapshot()->symbol(e));
  // The ones that have a capitalisation, the largest first, then the rest in the order the store lists them.
  CHECK((symbols == std::vector<std::string>{"HUGE", "MID", "SMALL", "NONE1", "NONE2"}));
}

TEST(history_driver_asks_in_batches_in_decreasing_market_cap) {
  const auto store = seeded({{"A", 10}, {"B", 50}, {"C", 30}, {"D", -1}, {"E", 40}, {"F", 20}});
  auto provider = std::make_shared<ScriptedProvider>();
  provider->batch = 10;  // the provider takes more than the driver gives it at once
  HistoryLoader loader(store, std::make_unique<FakeHttp>(), quickLoader(), [] {});
  loader.addProvider(provider);
  HistoryDriver driver(store, loader, quickDriver(4));
  CHECK(eventually([&] { return provider->askedCount() >= 6; }));
  driver.stop();
  const auto asked = provider->askedList();
  CHECK((std::vector<std::string>(asked.begin(), asked.begin() + 6) == std::vector<std::string>{"B", "E", "C", "F", "A", "D"}));
  // Four edges at a time at most: the first batch holds the four largest, and what is left is the second.
  {
    std::lock_guard lock(provider->mutex);
    CHECK(!provider->batches.empty() && provider->batches.front() == 4);
    CHECK(std::all_of(provider->batches.begin(), provider->batches.end(), [](size_t n) { return n <= 4; }));
  }
}

TEST(history_driver_does_not_ask_for_what_is_stored_or_missing) {
  const auto store = seeded({{"FULL", 3}, {"GONE", 2}, {"NEW", 1}});
  auto provider = std::make_shared<ScriptedProvider>();
  provider->stored = {"FULL"};   // the store has it: no request
  provider->missing = {"GONE"};  // the provider has nothing of it: asked once
  HistoryLoader loader(store, std::make_unique<FakeHttp>(), quickLoader(), [] {});
  loader.addProvider(provider);
  HistoryDriver driver(store, loader, quickDriver(2));
  CHECK(eventually([&] { return driver.sweeps() >= 4; }));  // sweeps go on, and none of them asks again
  driver.stop();
  CHECK(provider->count("FULL") == 0);
  CHECK(provider->count("GONE") == 1);
  CHECK(provider->count("NEW") == 1);  // done once, and good for ever (the provider's lifetime is none)
}

TEST(history_driver_wants_an_edge_that_went_stale_again) {
  const auto store = seeded({{"OLD", 2}, {"FRESH", 1}});
  auto provider = std::make_shared<ScriptedProvider>();
  provider->life = 1s;  // what is loaded is good for a second
  HistoryLoader loader(store, std::make_unique<FakeHttp>(), quickLoader(), [] {});
  loader.addProvider(provider);
  HistoryDriver driver(store, loader, quickDriver(10));
  CHECK(eventually([&] { return provider->count("OLD") >= 3 && provider->count("FRESH") >= 3; }));
  driver.stop();
}

TEST(history_driver_takes_the_edges_a_source_finds_later) {
  const auto store = seeded({{"FIRST", 2}});
  auto provider = std::make_shared<ScriptedProvider>();
  HistoryLoader loader(store, std::make_unique<FakeHttp>(), quickLoader(), [] {});
  loader.addProvider(provider);
  HistoryDriver driver(store, loader, quickDriver(10));
  CHECK(eventually([&] { return provider->count("FIRST") == 1; }));
  store->batch([&](Batch & b) {
    const DatasetId dataset = b.addDataset("SCRIPT", "Script");
    const EdgeKey edge{b.addInstrument("LATE", "LATE", InstrumentKind::Currency), b.addInstrument("USD", "US dollar", InstrumentKind::Currency), b.addMarket("XXXX", "none"), dataset};
    b.setListing({edge, "LATE", "id", "book", "T", "LATE"});
    b.appendCandles(edge, Resolution::Day, {{today() - 3, 1, 2, 0.5, 1.5, kUndefined}});
  });
  CHECK(eventually([&] { return provider->count("LATE") == 1; }));
  driver.stop();
}

TEST(history_driver_stops_promptly_while_the_loader_is_busy) {
  std::vector<std::pair<std::string, double>> edges;
  for (int i = 0; i < 40; i++) edges.push_back({"E" + std::to_string(i), 100.0 - i});
  const auto store = seeded(edges);
  auto provider = std::make_shared<ScriptedProvider>();
  provider->loadDelay = 100ms;  // 40 edges take four seconds
  HistoryLoader loader(store, std::make_unique<FakeHttp>(), quickLoader(), [] {});
  loader.addProvider(provider);
  HistoryDriver::Options options = quickDriver(40);
  options.sweep_pause = 1h;
  auto driver = std::make_unique<HistoryDriver>(store, loader, options);
  CHECK(eventually([&] { return provider->askedCount() >= 2; }));
  const auto start = std::chrono::steady_clock::now();
  driver->stop();
  CHECK(std::chrono::steady_clock::now() - start < 500ms);
  driver.reset();
  // Stopped between sweeps too: a driver that waits an hour for the next sweep ends at once.
  auto idle = seeded({{"ONLY", 1}});
  auto none = std::make_shared<ScriptedProvider>();
  HistoryLoader loader2(idle, std::make_unique<FakeHttp>(), quickLoader(), [] {});
  loader2.addProvider(none);
  HistoryDriver::Options slow = quickDriver(10);
  slow.sweep_pause = 1h;
  HistoryDriver sleeping(idle, loader2, slow);
  CHECK(eventually([&] { return sleeping.sweeps() >= 1; }));
  const auto begin = std::chrono::steady_clock::now();
  sleeping.stop();
  CHECK(std::chrono::steady_clock::now() - begin < 500ms);
}

TEST(history_driver_looks_again_soon_when_there_is_no_edge_yet) {
  // At the start the sources have found nothing: the first sweep is over no edge, and the next is not a sweep pause away.
  const auto store = seeded({});
  auto provider = std::make_shared<ScriptedProvider>();
  HistoryLoader loader(store, std::make_unique<FakeHttp>(), quickLoader(), [] {});
  loader.addProvider(provider);
  HistoryDriver::Options options = quickDriver(10);
  options.sweep_pause = 1h;
  options.empty_pause = 20ms;
  HistoryDriver driver(store, loader, options);
  CHECK(eventually([&] { return driver.sweeps() >= 1; }));
  store->batch([&](Batch & b) {
    const DatasetId dataset = b.addDataset("SCRIPT", "Script");
    const EdgeKey edge{b.addInstrument("FOUND", "FOUND", InstrumentKind::Currency), b.addInstrument("USD", "US dollar", InstrumentKind::Currency), b.addMarket("XXXX", "none"), dataset};
    b.setListing({edge, "FOUND", "id", "book", "T", "FOUND"});
    b.appendCandles(edge, Resolution::Day, {{today() - 3, 1, 2, 0.5, 1.5, kUndefined}});
  });
  CHECK(eventually([&] { return provider->count("FOUND") == 1; }, 5s));
  driver.stop();
}
