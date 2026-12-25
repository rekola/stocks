// httplib first: the model declares a global seconds(Resolution) that its own `seconds` would otherwise be ambiguous with.
#include <httplib.h>

#include "TestFramework.h"
#include "MarketTestSupport.h"
#include "market/Bars.h"
#include "market/Runtime.h"
#include "source/DatasetCodes.h"
#include "source/NordnetHistory.h"

#include <nlohmann/json.hpp>

#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <future>
#include <mutex>
#include <thread>
#include "load/Planner.h"

using namespace market;
using nlohmann::json;
using namespace std::chrono_literals;

namespace {

const int64_t kDay = barKey(Resolution::Day, 1794607080);  // 2026-11-13

// A source that writes one edge, EUR/USD under its own dataset, with a daily bar and a listing, on its first load: no network.
class DummySource : public Source {
 public:
  DummySource(std::string name, std::string dataset, std::string base) : name_(std::move(name)), dataset_(std::move(dataset)), base_(std::move(base)) {}
  std::string name() const override { return name_; }
  std::string description() const override { return "a dummy"; }
  std::vector<std::string> datasetCodes() const override { return {dataset_}; }
  void load(Store & store, Http &, SourceListener & listener) override {
    store.batch([&](Batch & b) {
      const DatasetId dataset = b.addDataset(dataset_, dataset_ + " set");
      const MarketId none = b.addMarket("XXXX", "none");
      const InstrumentId usd = b.addInstrument("USD", "US dollar", InstrumentKind::Currency);
      const InstrumentId base = b.addInstrument(base_, base_, InstrumentKind::Currency);
      const EdgeKey edge{base, usd, none, dataset};
      b.setListing({edge, base_ + "USD", "", "", "CURRENCY", base_ + "/USD"});
      b.appendCandles(edge, Resolution::Day, {{kDay - 1, 1, 2, 0.5, 1.25, kUndefined}, {kDay, 1.25, 2, 1, 1.5, kUndefined}});
    });
    listener.changed();
    (*loads)++;
  }
  // Shared with the test: a source that is loaded once is gone (the runner lets go of it) when its thread ends.
  std::shared_ptr<std::atomic<int>> loads = std::make_shared<std::atomic<int>>(0);

 private:
  std::string name_, dataset_, base_;
};

// A source that throws on every load.
class ThrowingSource : public Source {
 public:
  std::string name() const override { return "broken"; }
  std::string description() const override { return "a source that fails"; }
  std::vector<std::string> datasetCodes() const override { return {"BROKEN"}; }
  void load(Store &, Http &, SourceListener &) override {
    (*loads)++;
    throw std::runtime_error("the provider said no");
  }
  std::shared_ptr<std::atomic<int>> loads = std::make_shared<std::atomic<int>>(0);
};

// A source that supplies all data.
class AllDataSource : public Source {
 public:
  std::string name() const override { return "everything"; }
  std::string description() const override { return "all"; }
  bool suppliesAllData() const override { return true; }
  void load(Store &, Http &, SourceListener &) override {}
};

struct Lines {
  std::mutex mutex;
  std::vector<std::string> lines;
  void add(const std::string & line) {
    std::lock_guard lock(mutex);
    lines.push_back(line);
  }
  bool has(const std::string & part) {
    std::lock_guard lock(mutex);
    for (const std::string & l : lines)
      if (l.find(part) != std::string::npos) return true;
    return false;
  }
};

RuntimeOptions optionsOf(Lines & lines) {
  RuntimeOptions o;
  o.listen = "127.0.0.1";
  o.port = 0;
  o.log = [&lines](const std::string & line) { lines.add(line); };
  o.realtime_period = 20s;
  return o;
}

std::vector<std::unique_ptr<Source>> listOf(std::unique_ptr<Source> a, std::unique_ptr<Source> b = nullptr) {
  std::vector<std::unique_ptr<Source>> out;
  out.push_back(std::move(a));
  if (b) out.push_back(std::move(b));
  return out;
}

// A running server: bound on a free port, serving on a thread of its own.
struct Running {
  explicit Running(Runtime & r) : runtime(r) {
    std::string error;
    CHECK(runtime.bind(error));
    thread = std::thread([this] { runtime.serve(); });
  }
  ~Running() {
    runtime.interrupt();
    if (thread.joinable()) thread.join();
  }
  struct Answer {
    int status = 0;
    json body;
  };
  Answer get(const std::string & path) {
    httplib::Client client("127.0.0.1", runtime.port());
    client.set_connection_timeout(5);
    client.set_read_timeout(10);
    Answer a;
    if (auto res = client.Get(path)) {
      a.status = res->status;
      a.body = json::parse(res->body, nullptr, false);
    }
    return a;
  }
  Runtime & runtime;
  std::thread thread;
};

template <class F>
bool eventually(F && done, std::chrono::milliseconds limit = 15s) {
  const auto until = std::chrono::steady_clock::now() + limit;
  while (std::chrono::steady_clock::now() < until) {
    if (done()) return true;
    std::this_thread::sleep_for(10ms);
  }
  return done();
}

bool listsSymbol(Running & server, const std::string & symbol) {
  const auto answer = server.get("/instruments");
  if (answer.status != 200 || !answer.body.contains("instruments")) return false;
  for (const json & i : answer.body["instruments"])
    if (i["listing"]["symbol"] == symbol) return true;
  return false;
}

const json * sourceNamed(const json & health, const std::string & name) {
  for (const json & s : health["sources"])
    if (s["name"] == name) return &s;
  return nullptr;
}

}  // namespace

TEST(runtime_serves_what_a_source_writes_without_a_restart) {
  ScratchDb db("sqlite");
  Lines lines;
  Runtime runtime(storeOptionsOf(db.config, [&](const std::string & l) { lines.add(l); }), listOf(std::make_unique<DummySource>("dummy", "DUMMYA", "EUR")), optionsOf(lines));
  Running server(runtime);
  CHECK(eventually([&] { return listsSymbol(server, "EURUSD"); }));
  const std::string id = "EUR/USD/XXXX/DUMMYA";
  const auto summary = server.get("/summary?edge=" + id + "&resolution=1d");
  CHECK(summary.status == 200 && summary.body["instruments"].size() == 1);
  if (summary.body["instruments"].size() == 1) {
    const json & queue = summary.body["instruments"][0]["queues"]["1d"];
    CHECK(queue["count"] == 2 && queue["close"][1] == 1.5);
  }
  // A second thing the source says later is served as well, with nobody restarting anything: another edge written into the same live store.
  runtime.store()->batch([&](Batch & b) {
    const EdgeKey edge{b.addInstrument("GBP", "GBP", InstrumentKind::Currency), b.addInstrument("USD", "US dollar", InstrumentKind::Currency), b.addMarket("XXXX", "none"), b.addDataset("DUMMYA", "")};
    b.setListing({edge, "GBPUSD", "", "", "CURRENCY", "GBP/USD"});
    b.appendCandles(edge, Resolution::Day, {{kDay, 1, 2, 0.5, 1.5, kUndefined}});
  });
  CHECK(listsSymbol(server, "GBPUSD"));
  runtime.stop();
}

TEST(runtime_health_says_restoring_the_sources_their_last_load_and_what_failed) {
  ScratchDb db("sqlite");
  Lines lines;
  RuntimeOptions options = optionsOf(lines);
  std::promise<void> release;
  std::shared_future<void> released = release.get_future().share();
  options.after_restore = [released] { released.wait(); };  // holds the start of the sources: the server is restoring
  Runtime runtime(storeOptionsOf(db.config, [&](const std::string &) {}), listOf(std::make_unique<DummySource>("dummy", "DUMMYA", "EUR"), std::make_unique<ThrowingSource>()), options);
  Running server(runtime);
  {
    const auto health = server.get("/health");
    CHECK(health.status == 200 && health.body["status"] == "ok" && health.body["restoring"] == true);
    CHECK(health.body["instruments"] == 0 && health.body["sources"].size() == 2);
    const json * dummy = sourceNamed(health.body, "dummy");
    CHECK(dummy && (*dummy)["datasets"] == json::array({"DUMMYA"}) && (*dummy)["last_load"].is_null() && (*dummy)["error"].is_null());
    // The API does not answer from a store that is not ready.
    const auto instruments = server.get("/instruments");
    CHECK(instruments.status == 503);
    CHECK(server.get("/summary").status == 503);
    CHECK(!runtime.ready());
  }
  release.set_value();
  CHECK(eventually([&] {
    const auto h = server.get("/health");
    const json * dummy = h.status == 200 ? sourceNamed(h.body, "dummy") : nullptr;
    const json * broken = h.status == 200 ? sourceNamed(h.body, "broken") : nullptr;
    return h.status == 200 && h.body["restoring"] == false && dummy && broken && !(*dummy)["last_load"].is_null() && !(*broken)["error"].is_null();
  }));
  const auto health = server.get("/health");
  const json * dummy = sourceNamed(health.body, "dummy");
  const json * broken = sourceNamed(health.body, "broken");
  CHECK(dummy && broken);
  if (dummy && broken) {
    const int64_t now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    CHECK((*dummy)["last_load"].is_number() && std::llabs((*dummy)["last_load"].get<int64_t>() - now) < 60);
    CHECK((*dummy)["error"].is_null());
    CHECK((*broken)["error"] == "the provider said no" && (*broken)["last_load"].is_null());
  }
  CHECK(health.body["instruments"] == 1);
  // A source that throws said so in the log, one line, with its name, and did not stop the other: its edge is served.
  CHECK(lines.has("broken: the provider said no"));
  CHECK(listsSymbol(server, "EURUSD"));
  runtime.stop();
}

TEST(runtime_a_source_that_throws_does_not_stop_the_others) {
  ScratchDb db("sqlite");
  Lines lines;
  auto thrower = std::make_unique<ThrowingSource>();
  const auto broken = thrower->loads;
  auto dummy = std::make_unique<DummySource>("dummy", "DUMMYA", "EUR");
  const auto good = dummy->loads;
  Runtime runtime(storeOptionsOf(db.config, [](const std::string &) {}), listOf(std::move(thrower), std::move(dummy)), optionsOf(lines));
  CHECK(eventually([&] { return *broken >= 1 && *good >= 1; }));
  CHECK(eventually([&] { return runtime.store()->snapshot()->quoteRowCount() == 1; }));
  runtime.stop();
}

TEST(runtime_refuses_sources_that_cannot_run_together) {
  ScratchDb db("sqlite");
  Lines lines;
  bool thrown = false;
  try {
    Runtime runtime(storeOptionsOf(db.config, [](const std::string &) {}), listOf(std::make_unique<DummySource>("one", "SAME", "EUR"), std::make_unique<DummySource>("two", "SAME", "GBP")), optionsOf(lines));
  } catch (const std::invalid_argument & e) {
    thrown = std::string(e.what()).find("both write the dataset SAME") != std::string::npos;
  }
  CHECK(thrown);
  thrown = false;
  try {
    Runtime runtime(storeOptionsOf(db.config, [](const std::string &) {}), listOf(std::make_unique<AllDataSource>(), std::make_unique<DummySource>("two", "OTHER", "GBP")), optionsOf(lines));
  } catch (const std::invalid_argument & e) {
    thrown = std::string(e.what()).find("supplies every dataset") != std::string::npos;
  }
  CHECK(thrown);
}

TEST(runtime_a_new_runtime_on_the_same_database_has_what_the_first_flushed) {
  ScratchDb db("sqlite");
  Lines lines;
  {
    auto dummy = std::make_unique<DummySource>("dummy", "DUMMYA", "EUR");
    Runtime first(storeOptionsOf(db.config, [](const std::string &) {}), listOf(std::move(dummy)), optionsOf(lines));
    CHECK(eventually([&] { return first.store()->snapshot()->quoteRowCount() == 1; }));
    first.stop();  // flushes
    CHECK(lines.has("stopped"));
    first.stop();  // and again: nothing
  }
  // No source this time: what is served is what the database has.
  Runtime second(storeOptionsOf(db.config, [](const std::string &) {}), {}, optionsOf(lines));
  Running server(second);
  CHECK(eventually([&] {
    const auto h = server.get("/health");
    return h.status == 200 && h.body["restoring"] == false;
  }));
  CHECK(listsSymbol(server, "EURUSD"));
  const auto summary = server.get("/summary?edge=EUR/USD/XXXX/DUMMYA&resolution=1d");
  CHECK(summary.status == 200 && summary.body["instruments"].size() == 1);
  if (summary.body["instruments"].size() == 1) CHECK(summary.body["instruments"][0]["queues"]["1d"]["count"] == 2);
  CHECK(server.get("/health").body["sources"].empty());
  second.stop();
}

TEST(runtime_killed_in_the_middle_comes_back_with_what_was_flushed) {
  ScratchDb db("sqlite");
  int toParent[2];
  CHECK(pipe(toParent) == 0);
  fflush(nullptr);
  const pid_t child = fork();
  if (child == 0) {
    // The server, until it is killed: it flushes once the source has written and says so, and then waits to be killed with more to say.
    Lines lines;
    auto dummy = std::make_unique<DummySource>("dummy", "DUMMYA", "EUR");
    Runtime runtime(storeOptionsOf(db.config, [](const std::string &) {}), listOf(std::move(dummy)), optionsOf(lines));
    if (!eventually([&] { return runtime.store()->snapshot()->quoteRowCount() == 1; })) _exit(3);
    runtime.flush();
    const char byte = 'f';
    if (write(toParent[1], &byte, 1) != 1) _exit(4);
    for (;;) pause();
  }
  CHECK(child > 0);
  close(toParent[1]);
  char byte = 0;
  CHECK(read(toParent[0], &byte, 1) == 1 && byte == 'f');
  close(toParent[0]);
  kill(child, SIGKILL);
  int status = 0;
  waitpid(child, &status, 0);
  CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);

  Lines lines;
  Runtime back(storeOptionsOf(db.config, [](const std::string &) {}), {}, optionsOf(lines));
  Running server(back);
  CHECK(eventually([&] { return back.ready(); }));
  CHECK(listsSymbol(server, "EURUSD"));
  const auto summary = server.get("/summary?edge=EUR/USD/XXXX/DUMMYA&resolution=1d");
  CHECK(summary.status == 200 && summary.body["instruments"].size() == 1);
  back.stop();
}

TEST(runtime_stops_at_once_while_the_sources_are_starting) {
  ScratchDb db("sqlite");
  Lines lines;
  RuntimeOptions options = optionsOf(lines);
  std::promise<void> release;
  std::shared_future<void> released = release.get_future().share();
  options.after_restore = [released] { released.wait_for(200ms); };
  const auto begin = std::chrono::steady_clock::now();
  {
    Runtime runtime(storeOptionsOf(db.config, [](const std::string &) {}), listOf(std::make_unique<DummySource>("dummy", "DUMMYA", "EUR")), options);
    runtime.stop();
  }
  CHECK(std::chrono::steady_clock::now() - begin < 5s);
}

TEST(runtime_serve_returns_when_it_is_interrupted) {
  ScratchDb db("sqlite");
  Lines lines;
  Runtime runtime(storeOptionsOf(db.config, [](const std::string &) {}), {}, optionsOf(lines));
  std::string error;
  CHECK(runtime.bind(error));
  std::thread serving([&] { runtime.serve(); });
  CHECK(eventually([&] { return runtime.ready(); }));
  runtime.interrupt();
  serving.join();
  runtime.stop();
}

namespace {

// A source that writes one edge with an order book and ten daily bars: what a discovery and a history load leave of a listed instrument.
class ListedSource : public Source {
 public:
  std::string name() const override { return "listed"; }
  std::string description() const override { return "a listed instrument"; }
  std::vector<std::string> datasetCodes() const override { return {kNordnetDataset}; }
  void load(Store & store, Http &, SourceListener & listener) override {
    store.batch([&](Batch & b) {
      const DatasetId dataset = b.addDataset(kNordnetDataset, "listed");
      const MarketId market = b.addMarket("XHEL", "Helsinki");
      const InstrumentId eur = b.addInstrument("EUR", "Euro", InstrumentKind::Currency);
      const InstrumentId stock = b.addInstrument("", "A company", InstrumentKind::Company, "FI0009000681");
      const EdgeKey edge{stock, eur, market, dataset};
      b.setListing({edge, "COMP", "", "book-1", "STOCK", "A company"});
      std::vector<Candle> bars;
      for (int i = 0; i < 10; i++) bars.push_back({kDay - 10 + i, 1, 2, 0.5, 1.5, 100});
      b.appendCandles(edge, Resolution::Day, bars);
    });
    listener.changed();
  }
};

}  // namespace

TEST(runtime_after_a_restart_the_full_history_of_an_edge_is_stored_by_what_the_disk_has) {
  ScratchDb db("sqlite");
  Lines lines;
  {
    std::vector<std::unique_ptr<Source>> sources;
    sources.push_back(std::make_unique<ListedSource>());
    Runtime first(storeOptionsOf(db.config, [](const std::string &) {}), std::move(sources), optionsOf(lines));
    CHECK(eventually([&] { return first.store()->snapshot()->quoteRowCount() == 1; }));
    first.stop();
  }
  Runtime second(storeOptionsOf(db.config, [](const std::string &) {}), {}, optionsOf(lines));
  CHECK(eventually([&] { return second.ready(); }));
  auto snapshot = second.store()->snapshot();
  CHECK(snapshot->quoteRowCount() == 1);
  if (snapshot->quoteRowCount() == 1) {
    NordnetHistory::Options options;
    options.depth = NordnetHistory::Depth::Full;
    // The disk's queue is what the planner reads (the coverage), and the record says it was answered and found to go no further back or on: not asked
    // for all over again.
    const EdgeKey edge = snapshot->quoteRowsSince(0)[0];
    const auto coverage = snapshot->coverage(edge, Resolution::Day);
    CHECK(coverage.has_value());
    load::Record record;
    load::Answer answer;
    answer.edge = edge;
    answer.resolution = Resolution::Day;
    answer.before = answer.after = coverage;
    answer.gap = load::GapKind::Reach;
    answer.empty.answers = 1;
    answer.newest_day = kDay;
    record.answered(answer);
    const NordnetHistory history(options);
    const auto tasks = load::plan({{edge, Period::Month, load::Tier::Visible}}, *snapshot, load::coverageOf(*snapshot), record, history.offers(), {},
                                  [](const EdgeKey &) { return kDay; }, (kDay - kUnixEpochDayNumber) * 86400);
    CHECK(tasks.empty());
  }
  second.stop();
}

namespace {

// A feed with one bar of whatever it is asked for, in the session of 9 December 2026.
class OneBarFeed : public BarFeed {
 public:
  Outcome fetch(Http &, const BarRequest & r, const Wait &, BarAnswer & answer, std::string &) override {
    const int64_t day = dayNumber(2026, 12, 9);
    answer.bars = {{isDateResolution(r.resolution) ? day : slotOfInstant(r.resolution, usSession(day).open), 1, 1, 1, 1, 1}};
    return Outcome::Ok;
  }
};

}  // namespace

TEST(runtime_collects_the_basket_into_the_bars_and_not_into_the_store) {
  ScratchDb db("sqlite");
  Lines lines;
  RuntimeOptions options = optionsOf(lines);
  const BasketInstrument fund{"XLK", "US81369Y8030", AssetClass::Equity, "growth", {RegimeGrid::MonthOfDays}};
  options.basket = {fund};
  options.basket_feed = std::make_shared<OneBarFeed>();
  options.collector.clock = [] { return usSession(dayNumber(2026, 12, 9)).close + 3600; };
  StoreOptions store = storeOptionsOf(db.config, [](const std::string &) {});
  const std::shared_ptr<BarStore> bars = store.bars;
  Runtime runtime(std::move(store), {}, options);
  Running server(runtime);
  CHECK(eventually([&] {
    const auto h = server.get("/health");
    return h.status == 200 && h.body["basket"].is_object() && h.body["basket"]["due"] == 0;
  }));
  const auto health = server.get("/health");
  CHECK(health.body["basket"]["series"] == 4 && health.body["basket"]["error"].is_null() && health.body["instruments"] == 0);
  int found = 0;
  bars->read(fund.edge(), Resolution::Day, 0, 1000000, [&](const Candle &) { found++; });
  CHECK(found == 1);
  runtime.stop();
}
