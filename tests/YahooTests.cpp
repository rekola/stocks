#include "PlanHelper.h"
#include "TestFramework.h"

#include "FakeHttp.h"
#include "history/HistoryLoader.h"
#include "PricePopup.h"
#include "model/Dates.h"
#include "model/Group.h"
#include "model/SqliteFactStore.h"
#include "model/SqliteSummaryStore.h"
#include "source/DatasetCodes.h"
#include "source/InstrumentLists.h"
#include "source/YahooHistory.h"
#include "source/YahooSession.h"
#include "source/YahooSource.h"

#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>

// The Yahoo adapter's first start (the list's old prices make every entry's edge at once), its on-demand loads through the history loader, its slow
// fill and the one pace they share. Plain TEST functions over FakeHttp, a fake clock and summary files in a directory of the test's own.

namespace {

namespace fs = std::filesystem;
using std::chrono::milliseconds;

std::string fixture(const std::string & name) {
  std::ifstream in(std::string(STOCKS_FIXTURES_DIR) + "/yahoo/" + name);
  std::stringstream s;
  s << in.rdbuf();
  return s.str();
}

// What the chart fixtures say is of 20 November 2026; the list's prices are older.
const Timestamp kOldTime = (dayNumber(2026, 11, 1) - kUnixEpochDayNumber) * 86400 + 15 * 3600 + 1800;  // not midnight

constexpr const char * kNokia = "FI0009000681", * kFortum = "FI0009007132", * kSampo = "FI4000552500";
// Nokia is the largest, then Sampo, then Fortum; the gold and the pair have no market, and the fill takes them first. The list is in neither order.
// Nokia is the largest, then Sampo, then Fortum; the gold and the pair have no market value. In this order of the list the fill must not go.
InstrumentList theList() {
  return {
      {"Nasdaq Helsinki", "FORTUM", "EUR", "Fortum", "FORTUM.HE", InstrumentKind::Company, kFortum, "XHEL", 10e9, 15.0, kOldTime},
      {"Nasdaq Helsinki", "NOKIA", "EUR", "Nokia", "NOKIA.HE", InstrumentKind::Company, kNokia, "XHEL", 40e9, 7.0, kOldTime},
      {"Commodities", "XAU", "USD", "Gold", "GC=F", InstrumentKind::Commodity, "XC0009655157", "XXXX", 0, 2600.0, kOldTime},
      {"Nasdaq Helsinki", "SAMPO", "EUR", "Sampo", "SAMPO.HE", InstrumentKind::Company, kSampo, "XHEL", 20e9, 12.0, kOldTime},
      {"Currencies", "EUR", "USD", "Euro", "EURUSD=X", InstrumentKind::Currency, "", "XXXX", 0, 1.16, kOldTime},
  };
}

YahooPace fast() {
  YahooPace p;
  p.interval = milliseconds(0);
  p.demandHold = milliseconds(0);
  return p;
}

HttpResult chartFor(const std::string & url) {
  if (url.find("/NOKIA.HE?") != std::string::npos || url.find("/FORTUM.HE?") != std::string::npos || url.find("/SAMPO.HE?") != std::string::npos)
    return ok(fixture("nokia.json"));
  if (url.find("/GC=F?") != std::string::npos) return ok(fixture("gold.json"));
  if (url.find("/EURUSD=X?") != std::string::npos) return ok(fixture("eurusd.json"));
  return failed(404);
}

template <class F>
bool waitFor(F done, milliseconds limit = milliseconds(5000)) {
  const auto end = std::chrono::steady_clock::now() + limit;
  while (std::chrono::steady_clock::now() < end) {
    if (done()) return true;
    std::this_thread::sleep_for(milliseconds(2));
  }
  return done();
}

// A directory of the test's own, gone with it.
struct Disk {
  fs::path dir;
  Disk() {
    static std::atomic<int> counter{0};
    dir = fs::temp_directory_path() / ("stocks-yahoo-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(counter++));
    fs::create_directories(dir);
  }
  ~Disk() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  StoreOptions options(std::shared_ptr<SummaryStores> stores = nullptr, StoreOptions::Restore restore = StoreOptions::Restore::Now) const {
    StoreOptions o;
    o.facts = openSqliteFactStore(dir / "facts.sqlite", [](const std::string &) {});
    o.writer.changed_delay = o.writer.rechecked_delay = milliseconds(1);
    o.summaries = stores ? stores : openSqliteSummaries(dir / "summaries", [](const std::string &) {});
    o.summary_writer.delay = o.summary_writer.queue_delay = milliseconds(1);
    o.restore = restore;
    return o;
  }
};

// A summary store that does not give its edges until it is told to: a restore that takes a while.
class GatedStores : public SummaryStores {
 public:
  explicit GatedStores(std::shared_ptr<SummaryStores> inner) : inner_(std::move(inner)) {}
  std::vector<std::string> datasets() override { return inner_->datasets(); }
  std::shared_ptr<SummaryStore> open(const std::string & dataset) override { return std::make_shared<Gated>(inner_->open(dataset), *this); }
  void release() {
    std::lock_guard lock(mutex_);
    open_ = true;
    wake_.notify_all();
  }

 private:
  struct Gated : SummaryStore {
    Gated(std::shared_ptr<SummaryStore> inner, GatedStores & gate) : inner_(std::move(inner)), gate_(gate) {}
    std::vector<StoredEdge> loadEdges() override {
      std::unique_lock lock(gate_.mutex_);
      gate_.wake_.wait(lock, [&] { return gate_.open_; });
      lock.unlock();
      return inner_->loadEdges();
    }
    std::optional<StoredQueue> readQueue(const EdgeKey & e, Resolution r) override { return inner_->readQueue(e, r); }
    void apply(const SummaryBatch & b) override { inner_->apply(b); }
    std::shared_ptr<SummaryStore> inner_;
    GatedStores & gate_;
  };
  std::shared_ptr<SummaryStores> inner_;
  std::mutex mutex_;
  std::condition_variable wake_;
  bool open_ = false;
};

// A listener whose wait moves a fake clock, so that the pace can be counted without waiting.
struct FakeClock : Listener {
  std::atomic<int64_t> now{1'000'000};
  std::vector<int64_t> waits;
  bool pause(milliseconds d) override {
    waits.push_back(d.count());
    now += d.count();
    return true;
  }
  YahooPace pace() {
    YahooPace p;
    p.clock = [this] { return now.load(); };
    return p;
  }
};

std::optional<EdgeKey> yahooEdge(const Snapshot & s, const char * isinOrCode, const char * quote, const char * mic) {
  const auto base = std::string(isinOrCode).size() == 12 ? s.findInstrumentByIsin(isinOrCode) : s.findInstrument(isinOrCode);
  const auto q = s.findInstrument(quote);
  const auto m = s.findMarket(mic);
  const auto d = s.findDataset(kYahooDataset);
  if (!base || !q || !m || !d) return std::nullopt;
  return EdgeKey{*base, *q, *m, *d};
}

}  // namespace

TEST(the_first_start_makes_every_entrys_edge_from_its_old_price_with_no_request_and_no_bar) {
  auto store = makeMemoryStore();
  FakeHttp http;
  http.answer = chartFor;
  Listener listener;
  YahooPace pace = fast();
  pace.passLimit = 0;  // no fill: what load() does without a request is the priming
  YahooSource(theList(), pace).load(*store, http, listener);
  CHECK(http.urls.empty());
  const auto s = store->snapshot();
  for (const ListEntry & e : theList()) {
    const auto edge = yahooEdge(*s, e.isin.empty() ? e.base.c_str() : e.isin.c_str(), e.quote.c_str(), e.mic.c_str());
    CHECK(edge.has_value());
    if (!edge) continue;
    const auto quote = s->quote(*edge);
    // The price of the entry, at the START of its day in UTC: not zero, and not the end of the day.
    CHECK(quote && quote->last == e.price && quote->time == kOldTime && quote->time > 0);
    CHECK(s->listing(*edge) && s->listing(*edge)->symbol == e.yahoo);
    CHECK(!s->hasCandles(*edge, Resolution::Day) && s->queues(*edge).empty());  // no bar
    CHECK(s->listed(*edge));                                                    // a row
  }
  CHECK(s->kind(*s->findInstrumentByIsin(kNokia)) == InstrumentKind::Company && s->name(*s->findInstrumentByIsin(kNokia)) == "Nokia");
  CHECK(s->quoteRowCount() == 5 && listener.changes == 1);
}

TEST(a_store_that_has_yahoo_edges_is_not_primed_again_and_what_it_kept_stands) {
  Disk d;
  {
    auto store = makeMemoryStore(d.options());
    FakeHttp http;
    http.answer = chartFor;
    Listener listener;
    YahooPace pace = fast();
    pace.passLimit = 0;
    InstrumentList first = {theList()[1]};  // only Nokia
    YahooSource(first, pace).load(*store, http, listener);
    store->flush();
  }
  // The summary file is read, and it has an edge of the dataset: nothing is written, though the list has more than that edge.
  auto store = makeMemoryStore(d.options());
  CHECK(YahooSource::hasEdges(*store->snapshot()));
  FakeHttp http;
  http.answer = chartFor;
  Listener listener;
  YahooPace pace = fast();
  pace.passLimit = 0;
  const uint64_t version = store->snapshot()->version();
  YahooSource(theList(), pace).load(*store, http, listener);
  CHECK(http.urls.empty() && listener.changes == 0 && store->snapshot()->version() == version);
  CHECK(!store->snapshot()->findInstrumentByIsin(kFortum).has_value());
  const auto nokia = yahooEdge(*store->snapshot(), kNokia, "EUR", "XHEL");
  CHECK(nokia && store->snapshot()->quote(*nokia)->last == 7.0);
}

TEST(while_the_restore_is_running_the_source_waits_and_then_decides_on_what_the_restore_found) {
  Disk d;
  {
    auto store = makeMemoryStore(d.options());
    FakeHttp http;
    http.answer = chartFor;
    Listener listener;
    YahooPace pace = fast();
    pace.passLimit = 0;
    InstrumentList first = {theList()[1]};
    YahooSource(first, pace).load(*store, http, listener);
    store->flush();
  }
  auto gate = std::make_shared<GatedStores>(openSqliteSummaries(d.dir / "summaries", [](const std::string &) {}));
  auto store = makeMemoryStore(d.options(gate, StoreOptions::Restore::InBackground));
  CHECK(store->restoring());  // the summary of the dataset has not come
  FakeHttp http;
  http.answer = chartFor;
  Listener listener;
  YahooPace pace = fast();
  pace.passLimit = 0;
  std::thread running([&] { YahooSource(theList(), pace).load(*store, http, listener); });
  std::this_thread::sleep_for(milliseconds(150));
  // It is waiting: nothing written, though the store has no Yahoo edge yet (it would have primed every entry if it had decided now).
  CHECK(listener.changes == 0 && store->restoring() && !store->snapshot()->findInstrumentByIsin(kFortum).has_value());
  gate->release();
  running.join();
  store->waitRestored();
  // What the restore found was an edge: nothing is primed.
  CHECK(listener.changes == 0 && !store->snapshot()->findInstrumentByIsin(kFortum).has_value());
  const auto nokia = yahooEdge(*store->snapshot(), kNokia, "EUR", "XHEL");
  CHECK(nokia && store->snapshot()->quote(*nokia)->last == 7.0);
}

TEST(a_placeholder_never_replaces_a_quote_with_a_later_time_whatever_the_order_of_the_writes) {
  FakeHttp http;
  Listener listener;
  // In memory: a real quote is there before the first start's writes.
  auto store = makeMemoryStore();
  const InstrumentList list = theList();
  YahooSource source(list, fast());
  source.prime(*store, {list[1]}, listener);
  const auto edge = *yahooEdge(*store->snapshot(), kNokia, "EUR", "XHEL");
  store->setQuote(edge, Quote{6.5, kUndefined, kUndefined, kOldTime + 7 * 86400});
  source.prime(*store, {list[1]}, listener);  // again: the placeholder is older
  CHECK(store->snapshot()->quote(edge)->last == 6.5 && store->snapshot()->quote(edge)->time == kOldTime + 7 * 86400);
  // The quote of another time of that day, later than its start, stands too.
  store->setQuote(edge, Quote{6.6, kUndefined, kUndefined, kOldTime + 3600});
  CHECK(store->snapshot()->quote(edge)->last == 6.5);  // the newest says: this one is older than the one there
  // Restored from the disk: a later quote is kept in the file and a placeholder written after the restore does not replace it.
  Disk d;
  {
    auto first = makeMemoryStore(d.options());
    source.prime(*first, {list[1]}, listener);
    first->setQuote(edge, Quote{6.5, kUndefined, kUndefined, kOldTime + 7 * 86400});
    first->flush();
  }
  auto second = makeMemoryStore(d.options());
  source.prime(*second, list, listener);  // every entry, Nokia's too
  const auto restored = *yahooEdge(*second->snapshot(), kNokia, "EUR", "XHEL");
  CHECK(second->snapshot()->quote(restored)->last == 6.5);
  CHECK(second->snapshot()->quote(*yahooEdge(*second->snapshot(), kFortum, "EUR", "XHEL"))->last == 15.0);
}

TEST(a_placeholder_is_replaced_by_the_first_real_quote_and_is_not_data) {
  auto store = makeMemoryStore();
  FakeHttp http;
  http.answer = chartFor;
  Listener listener;
  YahooPace pace = fast();
  pace.passLimit = 0;
  YahooSource source(theList(), pace);
  source.load(*store, http, listener);
  const auto edge = *yahooEdge(*store->snapshot(), kNokia, "EUR", "XHEL");
  // A placeholder is no queue: the edge needs the daily request, for every period, and the store has nothing of it.
  auto history = source.historyProvider();
  for (Period p : {Period::Day, Period::Quarter, Period::Year, Period::Year3, Period::Year10}) {
    CHECK(requestFor(*history, *store->snapshot(), edge, p) == YahooHistory::kDaily);
  }
  // The first real answer: the chart's own last price at its own time.
  CHECK(history->load(*store, http, edge, YahooHistory::kDaily, [] { return true; }) == HistoryProvider::Outcome::Ok);
  const auto quote = store->snapshot()->quote(edge);
  CHECK(quote && quote->last == 6.444 && quote->time == 1795192199);
  CHECK(store->snapshot()->candles(edge, Resolution::Day).candles.size() > 400);
  const load::Record record = answeredRecord(*store->snapshot(), edge);
  CHECK(!requestFor(*history, *store->snapshot(), edge, Period::Quarter, record));
  CHECK(requestFor(*history, *store->snapshot(), edge, Period::Year10, record) == YahooHistory::kWeekly);  // the daily bars are there: the weekly ones now
}

TEST(a_wanted_edge_with_only_a_placeholder_is_loaded_once_through_the_loader_and_then_has_bars) {
  std::shared_ptr<Store> store = makeMemoryStore();
  FakeHttp http;
  http.answer = chartFor;
  Listener listener;
  YahooPace pace = fast();
  pace.passLimit = 0;
  YahooSource source(theList(), pace);
  source.load(*store, http, listener);
  const auto edge = *yahooEdge(*store->snapshot(), kNokia, "EUR", "XHEL");
  struct Borrowed : Http {
    FakeHttp * inner = nullptr;
    HttpResult get(const std::string & url, const HttpHeaders & h) override { return inner->get(url, h); }
  };
  auto lend = std::make_unique<Borrowed>();
  lend->inner = &http;
  HistoryLoader::Options quick;
  quick.pause = milliseconds(0);
  HistoryLoader loader(store, std::move(lend), quick, [] {});
  loader.addProvider(source.historyProvider());
  loader.want({edge}, Period::Quarter);
  loader.waitIdle();
  CHECK(http.urls.size() == 1 && http.urls[0].find("/NOKIA.HE?range=1y&interval=1d&events=div%7Csplit") != std::string::npos);
  CHECK(store->snapshot()->candles(edge, Resolution::Day).candles.size() > 400);
  loader.want({edge}, Period::Quarter);  // again, and for another period: it has them
  loader.want({edge}, Period::Month);
  loader.waitIdle();
  CHECK(http.urls.size() == 1);
  // The fill finds it fresh and does not ask for it.
  YahooPace again = fast();
  YahooSource fill(theList(), again);
  fill.load(*store, http, listener);
  for (const std::string & u : http.urls) CHECK(u.find("/NOKIA.HE?") == std::string::npos || &u == &http.urls[0]);
}

TEST(the_edges_wanted_are_loaded_before_the_fill_and_the_fill_waits_for_them) {
  // The pace, with a clock of the test's: a request for the screen is served at its turn, and the fill is held off for a while after it.
  int64_t now = 1000;
  YahooPace pace;
  pace.clock = [&] { return now; };
  YahooSession session(pace);
  std::vector<int64_t> slept;
  const YahooSession::Sleep sleep = [&](milliseconds d) {
    slept.push_back(d.count());
    now += d.count();
    return true;
  };
  CHECK(session.acquire(false, sleep) && now == 1000);  // the fill's first turn: at once
  CHECK(session.acquire(true, sleep) && now == 1250);   // the screen's: the next turn
  CHECK(session.acquire(false, sleep) && now == 2250);  // the fill's: a second after the screen's (the loader pauses between its requests)
  CHECK(session.acquire(false, sleep) && now == 2500);  // and then at its own pace
}

TEST(the_fill_goes_with_no_market_first_then_in_decreasing_cap_obeys_the_pass_limit_and_keeps_four_requests_a_second) {
  auto store = makeMemoryStore();
  FakeHttp http;
  http.answer = chartFor;
  FakeClock clock;
  YahooPace pace = clock.pace();
  pace.passLimit = 3;
  YahooSource source(theList(), pace);
  source.load(*store, http, clock);
  // The gold and the pair (no market: first, in the order of the list), then Nokia (40): the pass ends at its limit.
  CHECK(http.urls.size() == 3);
  CHECK(http.urls[0].find("/GC=F?") != std::string::npos && http.urls[1].find("/EURUSD=X?") != std::string::npos &&
        http.urls[2].find("/NOKIA.HE?") != std::string::npos);
  // Four a second: a quarter of a second between two requests, and the first at once.
  CHECK(clock.waits.size() == 2 && clock.waits[0] == 250 && clock.waits[1] == 250);
  CHECK(std::chrono::milliseconds(1000 / kYahooRequestsPerSecond) == milliseconds(250));
  // The next pass (after refreshInterval) goes on with the ones that have no daily queue; the ones loaded are fresh.
  CHECK(source.refreshInterval() == pace.refresh && pace.refresh == std::chrono::hours(6));
  source.load(*store, http, clock);
  CHECK(http.urls.size() == 5 && http.urls[3].find("/SAMPO.HE?") != std::string::npos && http.urls[4].find("/FORTUM.HE?") != std::string::npos);
  // Every request, from the first to the last of the two passes, was at least a quarter second after the one before.
  for (int64_t w : clock.waits) CHECK(w <= 250);
  CHECK(clock.now - 1'000'000 >= static_cast<int64_t>(http.urls.size() - 1) * 250);
  // And the third has nothing to ask.
  source.load(*store, http, clock);
  CHECK(http.urls.size() == 5);
}

TEST(a_fresh_edge_is_not_asked_for_and_a_stale_one_is) {
  constexpr TimestampMs start = kPlanNow * 1000;
  TimestampMs now = start;
  StoreOptions options;
  options.clock = [&] { return now; };
  auto store = makeMemoryStore(options);
  FakeHttp http;
  http.answer = chartFor;
  Listener listener;
  YahooPace pace = fast();
  pace.wall = [&] { return now; };
  const InstrumentList nokia = {theList()[1]};
  YahooSource source(nokia, pace);
  source.load(*store, http, listener);
  CHECK(http.urls.size() == 1);
  now = start + 23 * 3600 * 1000;  // a day less an hour later
  source.load(*store, http, listener);
  CHECK(http.urls.size() == 1);
  now = start + 25 * 3600 * 1000;
  source.load(*store, http, listener);
  CHECK(http.urls.size() == 2);
}

TEST(an_entry_with_no_edge_is_made_by_the_fills_first_answer) {
  Disk d;
  FakeHttp http;
  http.answer = chartFor;
  Listener listener;
  {
    auto store = makeMemoryStore(d.options());
    YahooPace pace = fast();
    pace.passLimit = 0;
    YahooSource({theList()[1]}, pace).load(*store, http, listener);  // the first start, of a list that has only Nokia
    store->flush();
  }
  // The list grew: Fortum was added after the first start, so it was never primed.
  auto store = makeMemoryStore(d.options());
  CHECK(!store->snapshot()->findInstrumentByIsin(kFortum).has_value());
  YahooSource source(theList(), fast());
  source.load(*store, http, listener);
  const auto s = store->snapshot();
  const auto fortum = yahooEdge(*s, kFortum, "EUR", "XHEL");
  CHECK(fortum.has_value());
  if (!fortum) return;
  CHECK(s->candles(*fortum, Resolution::Day).candles.size() > 400 && s->name(fortum->base) == "Fortum" && s->kind(fortum->base) == InstrumentKind::Company);
  CHECK(s->quote(*fortum)->time == 1795192199);  // its first real answer: no placeholder ever
  CHECK(s->listing(*fortum)->type == "EQUITY" && s->listing(*fortum)->name == "Fortum");
}

TEST(a_refusal_stops_the_fill_and_the_history_for_the_session_and_the_other_way_round) {
  YahooPace open = fast();
  open.passLimit = 10;
  {
    // The loader's request is refused: the fill, which has leave to ask, does not.
    auto store = makeMemoryStore();
    FakeHttp http;
    Listener listener;
    YahooSource source(theList(), open);
    source.prime(*store, theList(), listener);
    const auto edge = *yahooEdge(*store->snapshot(), kNokia, "EUR", "XHEL");
    http.answer = [](const std::string &) { return failed(429); };
    CHECK(source.historyProvider()->load(*store, http, edge, YahooHistory::kDaily, [] { return true; }) == HistoryProvider::Outcome::Refused);
    CHECK(http.urls.size() == 1);
    http.answer = chartFor;
    source.load(*store, http, listener);
    CHECK(http.urls.size() == 1);
  }
  {
    // The fill's request is refused: it stops, the loader's side asks no more, and a later pass of the session asks nothing.
    auto store = makeMemoryStore();
    FakeHttp http;
    http.answer = [](const std::string &) { return failed(403); };
    Listener listener;
    YahooSource source(theList(), open);
    source.load(*store, http, listener);
    CHECK(http.urls.size() == 1 && listener.messages.size() == 1 && listener.messages[0] == "yahoo: refused, stopping");
    const auto edge = *yahooEdge(*store->snapshot(), kNokia, "EUR", "XHEL");
    CHECK(source.historyProvider()->load(*store, http, edge, YahooHistory::kDaily, [] { return true; }) == HistoryProvider::Outcome::Refused);
    source.load(*store, http, listener);
    CHECK(http.urls.size() == 1);
  }
}

TEST(a_ticker_yahoo_has_none_of_is_not_asked_again_by_the_fill_or_the_loader) {
  auto store = makeMemoryStore();
  FakeHttp http;
  http.answer = [](const std::string &) { return failed(404); };
  Listener listener;
  YahooSource source(theList(), fast());
  source.load(*store, http, listener);
  CHECK(http.urls.size() == 5);  // one request each: a 404 is the answer of both hosts
  source.load(*store, http, listener);
  CHECK(http.urls.size() == 5);
  const auto edge = *yahooEdge(*store->snapshot(), kNokia, "EUR", "XHEL");
  CHECK(!requestFor(*source.historyProvider(), *store->snapshot(), edge, Period::Quarter));  // the loader does not even queue it
  // An answer with no data is the same.
  auto other = makeMemoryStore();
  FakeHttp empty;
  empty.answer = [](const std::string &) { return ok(R"({"chart":{"result":null,"error":{"description":"No data found"}}})"); };
  YahooSource second({theList()[1]}, fast());
  Listener l2;
  second.load(*other, empty, l2);
  second.load(*other, empty, l2);
  CHECK(empty.urls.size() == 1);
}

// ---- A row primed with an old price (point 6 of the task: what the rest of the program does with it; nothing in the model changed for it) ----

namespace {
}

TEST(an_old_placeholder_is_left_out_beside_a_real_quote_of_another_dataset_and_the_popup_says_it_is_old) {
  auto store = makeMemoryStore();
  Listener quiet;
  YahooPace pace;
  pace.passLimit = 0;
  const InstrumentList list = {theList()[1]};  // Nokia, priced at 7.0 on 2026-11-01
  YahooSource(list, pace).prime(*store, list, quiet);
  const auto s0 = store->snapshot();
  const auto yahoo = *yahooEdge(*s0, kNokia, "EUR", "XHEL");
  const DatasetId other = store->addDataset("OTHER");
  store->setAttribute(NodeRef(other), {predicate::timeliness, "delayed"});
  const EdgeKey real{yahoo.base, yahoo.quote, yahoo.market, other};
  const Timestamp now = kOldTime + 33 * 86400;  // a month later
  store->setQuote(real, Quote{7.5, kUndefined, kUndefined, now - 600});
  store->appendCandles(real, Resolution::Day, {{dayNumberOfInstant(now), 7.4, 7.6, 7.3, 7.5, 1}});
  const auto s = store->snapshot();
  const Mix mix = mixOf(*s, GroupKey{yahoo.base, yahoo.quote}, {}, std::nullopt, now);
  CHECK(mix.members.size() == 2 && mix.used == 1 && mix.price == 7.5);  // the real quote is the row's price
  for (const Member & m : mix.members) CHECK((m.edge == yahoo) == (m.state == MemberState::Stale));
  // The popup, which is where a row shows times, says the placeholder is a month old and left out.
  const auto lines = priceLines(*s, mix, [](double v) { return std::to_string(v); }, now);
  bool seen = false;
  for (const PriceLine & l : lines)
    if (l.dataset.find("YAHOO") != std::string::npos || l.dataset.find("Yahoo") != std::string::npos) {
      seen = l.time == "1mo" && l.status == "stale" && !l.used;
    }
  CHECK(seen);
  // Where it is the only member, it is the row's price (an old one: its age is in the popup).
  auto alone = makeMemoryStore();
  YahooSource(list, pace).prime(*alone, list, quiet);
  const auto onlyMix = mixOf(*alone->snapshot(), GroupKey{yahoo.base, yahoo.quote}, {}, std::nullopt, now);
  CHECK(onlyMix.used == 1 && onlyMix.price == 7.0 && onlyMix.members[0].time == kOldTime);
}
