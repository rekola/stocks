#include "HistoryWorld.h"

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <unordered_map>

// The history loader: it queues what is wanted, paces, retries and remembers, and names no provider. These tests give it a fake one;
// Nordnet's own is in NordnetHistoryTests.cpp.
using namespace history_test;

namespace {

void fill(Store &, const EdgeKey &);

// A provider of the dataset "other" that does what the test says, and keeps what it was asked.
struct FakeProvider : HistoryProvider {
  using Behaviour = std::function<Outcome(Http &, const EdgeKey &, int load)>;  // `load`: how many loads came before this one
  std::string code = "other";
  Behaviour behave = [](Http &, const EdgeKey &, int) { return Outcome::Ok; };
  std::chrono::seconds life{0};  // how long what it gives stays good (zero: for ever)
  std::chrono::milliseconds wait{0};
  size_t size = 1;               // how many edges one request takes
  int requests = 1;              // how many kinds of request it has: an edge is for the one its base's id says
  bool writes = false;           // an answer writes a quarter of daily bars to the store (as a real provider does), so that what it was asked for is there
  std::atomic<int> loads{0};
  mutable std::mutex mutex;
  std::vector<EdgeKey> order;  // the edges, in the order they were loaded

  std::string dataset() const override { return code; }
  std::vector<load::Offer> offers() const override {
    std::vector<load::Offer> out;
    for (int id = 0; id < requests; id++) {
      load::Offer o;
      o.id = id;
      o.datasets = {code};
      o.serves = [n = requests, id](const Snapshot &, const EdgeKey & e) { return static_cast<int>(e.base.value % static_cast<uint64_t>(n)) == id; };
      o.gives = {Resolution::Day};
      o.span = load::days(100000);
      o.pause = wait;
      o.edgesPerRequest = size;
      o.freshness = life.count() > 0 ? load::Freshness::lasts(life) : load::Freshness::settled();
      out.push_back(o);
    }
    return out;
  }
  Outcome load(Store & store, Http & http, const EdgeKey & edge, int, const Wait &) override {
    {
      std::lock_guard lock(mutex);
      order.push_back(edge);
    }
    const Outcome outcome = behave(http, edge, loads++);
    if (writes && outcome == Outcome::Ok) fill(store, edge);
    return outcome;
  }
};

// Bars for the edge as a provider's answer leaves them: a hundred days of daily bars up to today.
void fill(Store & store, const EdgeKey & edge) {
  const int64_t today = dayNumberOfInstant(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count());
  std::vector<Candle> bars;
  for (int64_t d = today - 99; d <= today; d++) bars.push_back({d, 1, 1, 1, 1, kUndefined});
  store.appendCandles(edge, Resolution::Day, bars);
}

// A request the provider makes, so that the test sees it in the FakeHttp.
HttpResult askFor(Http & http, const EdgeKey & edge) { return http.get("fake://" + std::to_string(edge.base.value)); }

std::shared_ptr<FakeProvider> provider(HistoryLoader & loader) {
  auto p = std::make_shared<FakeProvider>();
  loader.addProvider(p);
  return p;
}

}  // namespace

TEST(wanting_an_edge_loads_it_once_through_its_datasets_provider_and_not_again) {
  World w;
  EdgeKey k = w.edge(InstrumentKind::Fund, "", /*mainData=*/false);
  FakeHttp http;
  std::atomic<int> changes{0};
  HistoryLoader loader(w.store, borrow(http), quickly(), [&] { changes++; });
  auto p = provider(loader);
  loader.want({k});
  loader.waitIdle();
  CHECK(p->loads == 1 && changes >= 1);
  loader.want({k});
  loader.waitIdle();
  CHECK(p->loads == 1);
}

TEST(an_edge_of_a_dataset_with_no_provider_or_that_its_provider_cannot_load_is_left_out) {
  World w;
  EdgeKey unknown = w.edge(InstrumentKind::Company, "book-1");  // a dataset with no provider here
  EdgeKey other = w.edge(InstrumentKind::Fund, "", /*mainData=*/false);
  struct Picky : FakeProvider {
    std::vector<load::Offer> offers() const override { return {}; }
  };
  FakeHttp http;
  HistoryLoader loader(w.store, borrow(http), quickly(), [] {});
  auto picky = std::make_shared<Picky>();
  loader.addProvider(picky);
  loader.want({unknown, other});
  loader.waitIdle();
  CHECK(picky->loads == 0);
}

TEST(an_edge_the_store_has_the_bars_for_is_not_asked_for_unless_it_was_loaded_and_has_expired) {
  World w;
  EdgeKey k = w.edge(InstrumentKind::Fund, "", /*mainData=*/false);
  FakeHttp http;
  HistoryLoader loader(w.store, borrow(http), quickly(), [] {});
  auto p = provider(loader);
  fill(*w.store, k);  // the store has it, from an earlier run or another source
  loader.want({k});
  loader.waitIdle();
  CHECK(p->loads == 0);
}

TEST(a_missing_edge_is_remembered_and_a_refusal_stops_that_provider_and_not_the_others) {
  {
    World w;
    EdgeKey k = w.edge(InstrumentKind::Fund, "", false);
    FakeHttp http;
    HistoryLoader loader(w.store, borrow(http), quickly(), [] {});
    auto p = provider(loader);
    p->behave = [](Http &, const EdgeKey &, int) { return HistoryProvider::Outcome::Missing; };
    loader.want({k});
    loader.waitIdle();
    loader.want({k});
    loader.waitIdle();
    CHECK(p->loads == 1);  // not asked for again
  }
  World w;
  EdgeKey a = w.edge(InstrumentKind::Fund, "", false), b = w.edge(InstrumentKind::Fund, "", false);
  FakeHttp http;
  std::vector<std::string> said;
  HistoryLoader loader(w.store, borrow(http), quickly(), [] {}, [&](std::string m) { said.push_back(m); });
  auto refusing = provider(loader);
  refusing->behave = [](Http &, const EdgeKey &, int) { return HistoryProvider::Outcome::Refused; };
  auto fine = std::make_shared<FakeProvider>();
  fine->code = "third";
  loader.addProvider(fine);
  EdgeKey c{w.edge(InstrumentKind::Fund, "", false).base, w.usd, w.market, w.store->addDataset("third")};
  w.store->setListing({c, "SYM", "", "", "ESH", "Instrument"});
  loader.want({a, b, c});
  loader.waitIdle();
  CHECK(loader.refused() && refusing->loads == 1);  // the second edge is not tried
  CHECK(fine->loads == 1);                          // and the other provider goes on
  CHECK(said.size() == 1);
  loader.want({b});
  loader.waitIdle();
  CHECK(refusing->loads == 1);
}

TEST(no_answer_pauses_and_the_edge_is_asked_for_again) {
  World w;
  EdgeKey k = w.edge(InstrumentKind::Fund, "", false);
  FakeHttp http;
  http.answer = [](const std::string &) { return failed(0); };
  HistoryLoader loader(w.store, borrow(http), quickly(), [] {});
  auto p = provider(loader);
  p->behave = [](Http & h, const EdgeKey & e, int n) {
    askFor(h, e);
    return n == 0 ? HistoryProvider::Outcome::Offline : HistoryProvider::Outcome::Ok;
  };
  loader.want({k});
  for (int i = 0; i < 400 && p->loads < 2; i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
  loader.waitIdle();
  CHECK(p->loads == 2);  // the first got no answer, the second was after the pause
  CHECK(http.urls.size() == 2);
}

TEST(edges_are_loaded_in_the_order_they_are_wanted) {
  World w;
  EdgeKey a = w.edge(InstrumentKind::Fund, "", false), b = w.edge(InstrumentKind::Fund, "", false), c = w.edge(InstrumentKind::Fund, "", false);
  FakeHttp http;
  HistoryLoader loader(w.store, borrow(http), quickly(), [] {});
  auto p = provider(loader);
  loader.want({c, a, b});
  loader.waitIdle();
  CHECK(p->order.size() == 3);
  CHECK(p->order[0] == c && p->order[1] == a && p->order[2] == b);
}

TEST(a_wanted_edge_is_requested_again_once_its_request_has_expired_and_not_before) {
  World w;
  EdgeKey a = w.edge(InstrumentKind::Fund, "", false), b = w.edge(InstrumentKind::Fund, "", false);
  FakeHttp http;
  std::atomic<TimestampMs> clock{1'000'000'000'000};
  HistoryLoader::Options options = quickly();
  options.clock = [&] { return clock.load(); };
  HistoryLoader loader(w.store, borrow(http), options, [] {});
  auto p = provider(loader);
  p->writes = true;
  p->life = std::chrono::seconds(60);
  loader.want({a, b});
  loader.waitIdle();
  CHECK(p->loads == 2);
  loader.want({a, b});
  loader.waitIdle();
  CHECK(p->loads == 2);  // the request is young
  clock += 120'000;
  loader.want({a});  // b is not wanted: it is not asked for, whatever its age
  loader.waitIdle();
  CHECK(p->loads == 3 && p->order[2] == a);
  loader.want({a});
  loader.waitIdle();
  CHECK(p->loads == 3);  // the time starts again from the new load
  loader.want({b});
  loader.waitIdle();
  CHECK(p->loads == 4 && p->order[3] == b);
}

TEST(an_expired_request_queued_again_by_want_is_fetched_and_not_dropped_as_done) {
  World w;
  EdgeKey a = w.edge(InstrumentKind::Fund, "", false);
  FakeHttp http;
  std::atomic<TimestampMs> clock{1'000'000'000'000};
  HistoryLoader::Options options = quickly();
  options.clock = [&] { return clock.load(); };
  HistoryLoader loader(w.store, borrow(http), options, [] {});
  auto p = provider(loader);
  p->writes = true;
  p->life = std::chrono::seconds(30);
  for (int round = 1; round <= 3; round++) {
    loader.want({a});  // stale since the last round: planned and loaded
    loader.waitIdle();
    CHECK(p->loads == round);
    clock += 60'000;
  }
}

TEST(a_request_with_no_lifetime_never_expires) {
  World w;
  EdgeKey a = w.edge(InstrumentKind::Fund, "", false);
  FakeHttp http;
  HistoryLoader loader(w.store, borrow(http), quickly(), [] {});
  auto p = provider(loader);
  loader.want({a});
  loader.waitIdle();
  std::this_thread::sleep_for(std::chrono::milliseconds(60));
  loader.want({a});
  loader.waitIdle();
  CHECK(p->loads == 1);
}

TEST(a_dataset_is_found_by_its_code_and_not_by_a_name_that_can_change) {
  World w;
  EdgeKey k = w.edge(InstrumentKind::Fund, "", false);
  w.store->addDataset("other", "Another, as a person calls it");  // the name is a fact, and it was changed
  CHECK(w.store->snapshot()->name(k.dataset) == "Another, as a person calls it");
  FakeHttp http;
  HistoryLoader loader(w.store, borrow(http), quickly(), [] {});
  auto p = provider(loader);
  loader.want({k});
  loader.waitIdle();
  CHECK(p->loads == 1);  // loaded, as before the name changed
}

namespace {

// A gate the loader's thread waits at, in the middle of a request, until the test opens it.
struct Gate {
  std::mutex mutex;
  std::condition_variable cv;
  bool arrived = false, open = false;
  void wait() {  // on the loader's thread
    std::unique_lock lock(mutex);
    arrived = true;
    cv.notify_all();
    cv.wait(lock, [&] { return open; });
  }
  void awaitArrival() {
    std::unique_lock lock(mutex);
    cv.wait(lock, [&] { return arrived; });
  }
  void release() {
    std::lock_guard lock(mutex);
    open = true;
    cv.notify_all();
  }
};

}  // namespace

TEST(an_edge_wanted_again_while_its_request_is_in_flight_is_asked_for_once) {
  World w;
  EdgeKey k = w.edge(InstrumentKind::Fund, "", false);
  FakeHttp http;
  HistoryLoader loader(w.store, borrow(http), quickly(), [] {});
  auto p = provider(loader);
  Gate gate;
  p->behave = [&](Http &, const EdgeKey &, int n) {
    if (n == 0) gate.wait();
    return HistoryProvider::Outcome::Ok;
  };
  loader.want({k});
  gate.awaitArrival();
  // The rows on screen change while the first request is out: the edge is wanted again, with its bars not in the store yet.
  loader.want({k});
  loader.want({k});
  gate.release();
  loader.waitIdle();
  CHECK(p->loads == 1);
  loader.want({k});
  loader.waitIdle();
  CHECK(p->loads == 1);
}

TEST(a_provider_that_throws_counts_as_missing_and_the_queue_goes_on) {
  World w;
  EdgeKey a = w.edge(InstrumentKind::Fund, "", false);
  EdgeKey b = w.edge(InstrumentKind::Fund, "", false);
  FakeHttp http;
  std::mutex mutex;
  std::vector<std::string> messages;
  HistoryLoader loader(w.store, borrow(http), quickly(), [] {}, [&](std::string m) {
    std::lock_guard lock(mutex);
    messages.push_back(std::move(m));
  });
  auto p = provider(loader);
  p->behave = [](Http &, const EdgeKey &, int n) -> HistoryProvider::Outcome {
    if (n == 0) throw std::runtime_error("broken answer");
    return HistoryProvider::Outcome::Ok;
  };
  loader.want({a, b});
  loader.waitIdle();
  CHECK(p->loads == 2);  // the second edge was loaded after the first threw
  loader.want({a, b});
  loader.waitIdle();
  CHECK(p->loads == 2);  // the first is not asked again, nor the second, which is done
  std::lock_guard lock(mutex);
  CHECK(messages.size() == 1 && messages[0].find("broken answer") != std::string::npos);
}

TEST(the_loader_stopping_cancels_the_request_in_progress) {
  World w;
  EdgeKey k = w.edge(InstrumentKind::Fund, "", false);
  // A request that gets no answer until the Http is cancelled (for a minute at most).
  struct Waiting : Http {
    std::atomic<bool> & entered;
    explicit Waiting(std::atomic<bool> & e) : entered(e) {}
    HttpResult get(const std::string &, const HttpHeaders &) override {
      entered = true;
      for (int i = 0; i < 6000 && !cancelled(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
      return failed(0);
    }
  };
  std::atomic<bool> entered{false};
  const auto start = std::chrono::steady_clock::now();
  {
    HistoryLoader loader(w.store, std::make_unique<Waiting>(entered), quickly(), [] {});
    auto p = provider(loader);
    p->behave = [](Http & h, const EdgeKey & e, int) {
      askFor(h, e);
      return HistoryProvider::Outcome::Offline;
    };
    loader.want({k});
    for (int i = 0; i < 1000 && !entered; i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK(entered);
  }
  CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(10));
}

TEST(the_loader_pauses_only_after_a_load_that_made_a_request) {
  using Outcome = HistoryProvider::Outcome;
  const auto pause = std::chrono::milliseconds(400);
  // Two asks, one after the other: how long from the start of the first to the start of the second.
  const auto gap = [&](bool request) {
    World w;
    EdgeKey a = w.edge(InstrumentKind::Fund, "", false), b = w.edge(InstrumentKind::Fund, "", false);
    FakeHttp http;
    http.answer = [](const std::string &) { return ok(""); };
    HistoryLoader::Options options = quickly();
    options.pause = pause;
    HistoryLoader loader(w.store, borrow(http), options, [] {});
    auto p = provider(loader);
    std::vector<std::chrono::steady_clock::time_point> times;
    p->behave = [&](Http & h, const EdgeKey & e, int) {
      times.push_back(std::chrono::steady_clock::now());
      if (!request) return Outcome::Missing;  // nothing to ask for this edge
      askFor(h, e);
      return Outcome::Ok;
    };
    loader.want({a, b});
    loader.waitIdle();
    CHECK(times.size() == 2 && http.urls.size() == (request ? 2u : 0u));
    return times.size() == 2 ? times[1] - times[0] : std::chrono::steady_clock::duration::zero();
  };
  CHECK(gap(false) < pause / 2);  // no request: the next ask follows at once
  CHECK(gap(true) >= pause);      // a request: the next follows after the loader's pause
}

TEST(a_providers_pause_is_not_kept_for_the_asks_of_another_after_it) {
  World w;
  EdgeKey provided = w.edge(InstrumentKind::Fund, "", false);
  EdgeKey a = w.edge(InstrumentKind::Fund, "", false), b = w.edge(InstrumentKind::Fund, "", false);
  // `provided` is in the dataset "slow", whose provider waits 400 ms after each request; a and b are in "other".
  EdgeKey slowEdge{provided.base, w.usd, w.market, w.store->addDataset("slow")};
  w.store->setListing({slowEdge, "SYM", "", "", "ESH", "Instrument"});
  FakeHttp http;
  http.answer = [](const std::string &) { return ok(""); };
  std::vector<std::chrono::steady_clock::time_point> times;
  HistoryLoader::Options options = quickly();
  options.pause = std::chrono::milliseconds(10);
  HistoryLoader loader(w.store, borrow(http), options, [] {});
  auto slow = std::make_shared<FakeProvider>();
  slow->code = "slow";
  slow->wait = std::chrono::milliseconds(400);
  slow->behave = [](Http & h, const EdgeKey & e, int) {  // it asks, so its own pause follows
    askFor(h, e);
    return HistoryProvider::Outcome::Ok;
  };
  loader.addProvider(slow);
  auto p = provider(loader);
  p->behave = [&](Http & h, const EdgeKey & e, int) {
    times.push_back(std::chrono::steady_clock::now());
    askFor(h, e);
    return HistoryProvider::Outcome::Ok;
  };
  loader.want({slowEdge, a, b});
  loader.waitIdle();
  CHECK(slow->loads == 1 && times.size() == 2);
  // The second ask waited the loader's own pause after the first, not the other provider's.
  CHECK(times.size() == 2 && times[1] - times[0] < std::chrono::milliseconds(300));
}

TEST(a_provider_waits_the_loaders_pause_between_the_requests_of_one_load_and_is_told_when_the_loader_stops) {
  World w;
  EdgeKey k = w.edge(InstrumentKind::Fund, "", false);
  FakeHttp http;
  std::atomic<bool> told{false}, inWait{false};
  {
    HistoryLoader::Options options = quickly();
    options.pause = std::chrono::minutes(10);  // only a stop ends it
    HistoryLoader loader(w.store, borrow(http), options, [] {});
    struct Waits : FakeProvider {
      std::atomic<bool> * told = nullptr;
      std::atomic<bool> * inWait = nullptr;
      Outcome load(Store &, Http &, const EdgeKey &, int, const Wait & stop) override {
        *inWait = true;
        *told = !stop();
        return Outcome::Ok;
      }
    };
    auto waits = std::make_shared<Waits>();
    waits->told = &told;
    waits->inWait = &inWait;
    loader.addProvider(waits);
    loader.want({k});
    for (int i = 0; i < 1000 && !inWait; i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK(inWait);
  }
  CHECK(told);  // the destructor cut the wait short
}

// ---- Batches: a provider that answers for several edges in one call

namespace {

// A provider that batches: it keeps each batch it was given, with the request, and answers each edge as the test says. Its request is
// the edge's base number modulo `requests`, so that edges of one dataset can ask for different requests.
struct BatchProvider : FakeProvider {
  BatchProvider() { size = 3; }
  std::function<Outcome(const EdgeKey &, int asked)> answerOf = [](const EdgeKey &, int) { return Outcome::Ok; };
  struct Batch {
    std::vector<EdgeKey> edges;
    int request = 0;
  };
  std::vector<Batch> batches;
  std::unordered_map<EdgeKey, int> asked;
  bool throws = false;

  std::vector<Outcome> loadBatch(Store &, Http & http, const std::vector<EdgeKey> & edges, int request, const Wait &) override {
    std::lock_guard lock(mutex);
    batches.push_back({edges, request});
    if (throws) throw std::runtime_error("the answer was no summary");
    http.get("fake://batch");
    std::vector<Outcome> outcomes;
    for (const EdgeKey & e : edges) outcomes.push_back(answerOf(e, asked[e]++));
    return outcomes;
  }
};

std::vector<EdgeKey> edgesOf(World & w, int n, bool mainData = false) {
  std::vector<EdgeKey> out;
  for (int i = 0; i < n; i++) out.push_back(w.edge(InstrumentKind::Fund, "", mainData));
  return out;
}

}  // namespace

TEST(a_batch_is_the_next_wanted_edges_in_the_order_they_are_wanted_so_that_the_screen_comes_first) {
  World w;
  const auto edges = edgesOf(w, 7);
  FakeHttp http;
  http.answer = [](const std::string &) { return ok(""); };
  HistoryLoader loader(w.store, borrow(http), quickly(), [] {});
  auto p = std::make_shared<BatchProvider>();
  loader.addProvider(p);
  // The screen is the first two; the margin follows.
  loader.want(edges);
  loader.waitIdle();
  CHECK(p->batches.size() == 3);
  CHECK(p->batches[0].edges == (std::vector<EdgeKey>{edges[0], edges[1], edges[2]}));
  CHECK(p->batches[1].edges == (std::vector<EdgeKey>{edges[3], edges[4], edges[5]}));
  CHECK(p->batches[2].edges == (std::vector<EdgeKey>{edges[6]}));
  CHECK(http.urls.size() == 3);  // a request for each batch, not for each edge
  // Once each: wanted again, nothing is asked.
  loader.want(edges);
  loader.waitIdle();
  CHECK(p->batches.size() == 3);
}

TEST(a_batch_never_mixes_two_requests_or_two_providers) {
  World w;
  FakeHttp http;
  http.answer = [](const std::string &) { return ok(""); };
  HistoryLoader loader(w.store, borrow(http), quickly(), [] {});
  auto a = std::make_shared<BatchProvider>();
  a->size = 4;
  a->requests = 2;
  auto b = std::make_shared<BatchProvider>();
  b->code = "third";
  b->size = 4;
  b->requests = 2;
  loader.addProvider(a);
  loader.addProvider(b);
  std::vector<EdgeKey> edges;
  for (int i = 0; i < 12; i++) {
    EdgeKey e = w.edge(InstrumentKind::Fund, "", false);
    if (i % 2) {
      e.dataset = w.store->addDataset("third");
      w.store->setListing({e, "SYM", "", "", "ESH", "Instrument"});
    }
    edges.push_back(e);
  }
  loader.want(edges);
  loader.waitIdle();
  size_t seen = 0;
  for (const auto & p : {a, b})
    for (const auto & batch : p->batches) {
      CHECK(!batch.edges.empty() && batch.edges.size() <= 4);
      for (const EdgeKey & e : batch.edges) {
        CHECK(datasetCode(e.dataset) == (p == a ? "OTHER" : "THIRD"));
        CHECK(static_cast<int>(e.base.value % 2) == batch.request);
        seen++;
      }
    }
  CHECK(seen == 12);  // each edge in exactly one batch
}

TEST(a_batch_has_an_outcome_for_each_edge_and_each_is_remembered_retried_or_done_on_its_own) {
  World w;
  const auto edges = edgesOf(w, 4);
  FakeHttp http;
  http.answer = [](const std::string &) { return ok(""); };
  HistoryLoader loader(w.store, borrow(http), quickly(), [] {});
  auto p = std::make_shared<BatchProvider>();
  p->size = 4;
  // [0] done, [1] missing, [2] no answer the first time, [3] done
  p->answerOf = [&](const EdgeKey & e, int asked) {
    if (e == edges[1]) return HistoryProvider::Outcome::Missing;
    if (e == edges[2] && asked == 0) return HistoryProvider::Outcome::Offline;
    return HistoryProvider::Outcome::Ok;
  };
  loader.addProvider(p);
  loader.want(edges);
  loader.waitIdle();
  CHECK(p->asked[edges[0]] == 1 && p->asked[edges[1]] == 1 && p->asked[edges[3]] == 1);
  CHECK(p->asked[edges[2]] == 2);  // asked again after the pause, alone
  CHECK(p->batches.size() == 2 && p->batches[1].edges == std::vector<EdgeKey>{edges[2]});
  loader.want(edges);
  loader.waitIdle();
  CHECK(p->batches.size() == 2);  // the done, the missing and the retried are not asked again
}

TEST(a_refusal_of_a_batch_stops_that_provider_and_the_edges_it_still_has_queued_and_not_the_others) {
  World w;
  FakeHttp http;
  http.answer = [](const std::string &) { return ok(""); };
  std::vector<std::string> said;
  HistoryLoader loader(w.store, borrow(http), quickly(), [] {}, [&](std::string m) { said.push_back(m); });
  auto refusing = std::make_shared<BatchProvider>();
  refusing->size = 2;
  refusing->answerOf = [](const EdgeKey &, int) { return HistoryProvider::Outcome::Refused; };
  auto fine = std::make_shared<BatchProvider>();
  fine->code = "third";
  fine->size = 2;
  loader.addProvider(refusing);
  loader.addProvider(fine);
  const auto others = edgesOf(w, 5);  // dataset "other": refused
  std::vector<EdgeKey> thirds;
  for (int i = 0; i < 3; i++) {
    EdgeKey e = w.edge(InstrumentKind::Fund, "", false);
    e.dataset = w.store->addDataset("third");
    w.store->setListing({e, "SYM", "", "", "ESH", "Instrument"});
    thirds.push_back(e);
  }
  std::vector<EdgeKey> wanted = others;
  wanted.insert(wanted.end(), thirds.begin(), thirds.end());
  loader.want(wanted);
  loader.waitIdle();
  CHECK(refusing->batches.size() == 1);  // the rest of its edges were not asked
  CHECK(loader.refused());
  CHECK(fine->batches.size() == 2 && fine->asked.size() == 3);
  CHECK(said.size() == 1 && said[0].find("refused") != std::string::npos);
}

TEST(a_batch_that_throws_is_said_once_and_counts_every_edge_of_it_as_missing) {
  World w;
  const auto edges = edgesOf(w, 4);
  FakeHttp http;
  http.answer = [](const std::string &) { return ok(""); };
  std::vector<std::string> said;
  HistoryLoader loader(w.store, borrow(http), quickly(), [] {}, [&](std::string m) { said.push_back(m); });
  auto p = std::make_shared<BatchProvider>();
  p->size = 4;
  p->throws = true;
  loader.addProvider(p);
  loader.want(edges);
  loader.waitIdle();
  loader.want(edges);
  loader.waitIdle();
  CHECK(p->batches.size() == 1);
  CHECK(said.size() == 1 && said[0].find("the answer was no summary") != std::string::npos);
}

TEST(a_provider_that_does_not_batch_is_given_one_edge_at_a_time_as_before) {
  World w;
  const auto edges = edgesOf(w, 4);
  FakeHttp http;
  http.answer = [](const std::string &) { return ok(""); };
  HistoryLoader loader(w.store, borrow(http), quickly(), [] {});
  auto p = provider(loader);  // one edge a request, loadBatch() the default
  CHECK(p->offers().front().edgesPerRequest == 1);
  loader.want(edges);
  loader.waitIdle();
  CHECK(p->loads == 4);
  CHECK(p->order == edges);  // one by one, in the order they are wanted
  // The default batch is its loads in order, and a refusal ends it.
  Store & store = *w.store;
  FakeProvider fake;
  fake.behave = [](Http &, const EdgeKey & e, int load) { return load == 1 ? HistoryProvider::Outcome::Refused : HistoryProvider::Outcome::Ok; };
  const auto out = fake.loadBatch(store, http, {edges[0], edges[1], edges[2]}, 0, [] { return true; });
  CHECK((out == std::vector<HistoryProvider::Outcome>{HistoryProvider::Outcome::Ok, HistoryProvider::Outcome::Refused, HistoryProvider::Outcome::Refused}));
  CHECK(fake.loads == 2);
}

TEST(an_edge_answered_not_ready_goes_to_the_back_for_a_time_of_its_own_and_nothing_else_waits) {
  World w;
  const auto edges = edgesOf(w, 4);
  FakeHttp http;
  http.answer = [](const std::string &) { return ok(""); };
  HistoryLoader::Options options = quickly();
  options.offline_pause = std::chrono::minutes(10);  // were it used, this would not end
  options.later_pause = std::chrono::milliseconds(150);
  HistoryLoader loader(w.store, borrow(http), options, [] {});
  auto p = std::make_shared<BatchProvider>();
  p->size = 2;
  std::chrono::steady_clock::time_point firstAsked, askedAgain;
  p->answerOf = [&](const EdgeKey & e, int asked) {
    if (e != edges[0]) return HistoryProvider::Outcome::Ok;
    if (asked == 0) {
      firstAsked = std::chrono::steady_clock::now();
      return HistoryProvider::Outcome::Later;
    }
    askedAgain = std::chrono::steady_clock::now();
    return HistoryProvider::Outcome::Ok;
  };
  auto other = std::make_shared<BatchProvider>();  // another provider: its edges are not delayed
  other->code = "third";
  loader.addProvider(p);
  loader.addProvider(other);
  EdgeKey third = w.edge(InstrumentKind::Fund, "", false);
  third.dataset = w.store->addDataset("third");
  w.store->setListing({third, "SYM", "", "", "ESH", "Instrument"});
  loader.want({edges[0], edges[1], edges[2], edges[3], third});
  loader.waitIdle();
  CHECK(p->asked[edges[0]] == 2 && p->asked[edges[1]] == 1 && p->asked[edges[2]] == 1 && p->asked[edges[3]] == 1 && other->asked[third] == 1);
  CHECK(askedAgain - firstAsked >= std::chrono::milliseconds(150));  // its own time
  // After the edges wanted before it: the second batch is asked before the edge comes again.
  CHECK(p->batches.size() == 3 && p->batches[1].edges == (std::vector<EdgeKey>{edges[2], edges[3]}) && p->batches[2].edges == std::vector<EdgeKey>{edges[0]});
}

TEST(a_batch_of_which_every_edge_has_no_answer_pauses_the_loader_as_before_and_one_without_an_answer_among_others_does_not) {
  World w;
  const auto edges = edgesOf(w, 4);
  FakeHttp http;
  http.answer = [](const std::string &) { return ok(""); };
  HistoryLoader::Options options = quickly();
  options.offline_pause = std::chrono::milliseconds(200);
  HistoryLoader loader(w.store, borrow(http), options, [] {});
  auto p = std::make_shared<BatchProvider>();
  p->size = 2;
  std::vector<std::chrono::steady_clock::time_point> at;
  p->answerOf = [&](const EdgeKey & e, int asked) {
    if (e == edges[0] || e == edges[1]) {
      if (asked == 0) at.push_back(std::chrono::steady_clock::now());
      return asked == 0 ? HistoryProvider::Outcome::Offline : HistoryProvider::Outcome::Ok;
    }
    return HistoryProvider::Outcome::Ok;
  };
  loader.addProvider(p);
  loader.want({edges[0], edges[1], edges[2], edges[3]});
  loader.waitIdle();
  CHECK(p->batches.size() == 3);  // [0,1] no answer; then [0,1] again, after the pause, before [2,3]: the front of the queue, as before
  CHECK(p->batches[0].edges == (std::vector<EdgeKey>{edges[0], edges[1]}));
  CHECK(p->asked[edges[0]] == 2 && p->asked[edges[2]] == 1);
}

TEST(a_refusal_lasts_the_refusal_pause_and_the_provider_is_asked_again_after_it) {
  World w;
  EdgeKey a = w.edge(InstrumentKind::Fund, "", false);
  FakeHttp http;
  auto options = quickly();
  options.refusal_pause = std::chrono::milliseconds(150);
  HistoryLoader loader(w.store, borrow(http), options, [] {}, [](std::string) {});
  auto p = provider(loader);
  p->behave = [](Http &, const EdgeKey &, int) { return HistoryProvider::Outcome::Refused; };
  loader.want({a});
  loader.waitIdle();
  CHECK(loader.refused() && p->loads == 1);
  loader.want({a});
  loader.waitIdle();
  CHECK(p->loads == 1);  // still stopped
  std::this_thread::sleep_for(std::chrono::milliseconds(250));
  CHECK(!loader.refused());
  loader.want({a});
  loader.waitIdle();
  CHECK(p->loads == 2);  // asked again
}

TEST(a_gap_under_the_bar_a_list_wrote_today_is_asked_for_once_and_then_the_edge_is_left) {
  World w;
  EdgeKey k = w.edge(InstrumentKind::Fund, "", /*mainData=*/false);
  const int64_t today = dayNumberOfInstant(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count());
  std::vector<Candle> bars;
  for (int64_t d = today - 99; d <= today - 11; d++)
    if (weekday(d) < 5) bars.push_back({d, 1, 1, 1, 1, kUndefined});
  w.store->appendCandles(k, Resolution::Day, bars);
  w.store->appendCandles(k, Resolution::Day, {{today, 1, 1, 1, 1, kUndefined}});  // the list's bar: the queue ends today, with ten days missing inside it
  FakeHttp http;
  HistoryLoader loader(w.store, borrow(http), quickly(), [] {});
  auto p = provider(loader);
  p->writes = true;
  loader.want({k});
  loader.waitIdle();
  CHECK(p->loads == 1);
  loader.want({k});
  loader.waitIdle();
  CHECK(p->loads == 1);  // the answer filled it
}

TEST(a_provider_that_cannot_fill_a_gap_is_asked_once_a_session_and_the_record_keeps_it_for_the_next) {
  World w;
  EdgeKey k = w.edge(InstrumentKind::Fund, "", false);
  FakeHttp http;
  const auto asked = load::makeMemoryRecordStore();
  HistoryLoader::Options options = quickly();
  options.record = asked;
  {
    HistoryLoader loader(w.store, borrow(http), options, [] {});
    auto p = provider(loader);  // writes nothing: the edge has a bar and the period wants a quarter of them
    for (int i = 0; i < 3; i++) {
      loader.want({k});
      loader.waitIdle();
    }
    CHECK(p->loads == 1);
  }
  const auto data = asked->read();
  CHECK(data.entries.size() == 1 && data.tallies.size() == 1 && data.tallies[0].count == 1);
}
