#include "PlanHelper.h"
#include "source/DatasetCodes.h"
#include "TestFramework.h"

#include "FakeHttp.h"
#include "Synthetic.h"
#include "model/Dates.h"
#include "model/Isin.h"
#include "source/EcbSource.h"
#include "source/SifterSource.h"
#include "source/GoldApiSource.h"
#include "source/GoldPriceSource.h"
#include "source/PhysicalSource.h"
#include "source/SuomenPankkiSource.h"
#include "source/FundSource.h"
#include "source/InstrumentLists.h"
#include "source/NordnetSource.h"
#include "source/SourceRunner.h"
#include "source/YahooHistory.h"
#include "source/YahooSource.h"

#include <algorithm>
#include <optional>
#include <atomic>
#include <chrono>
#include <set>
#include <filesystem>
#include <thread>
#include <fstream>
#include <functional>
#include <mutex>
#include <sstream>
#include <stdexcept>

#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {

std::string fixture(const std::string & name) {
  std::ifstream in(std::string(STOCKS_FIXTURES_DIR) + "/yahoo/" + name);
  std::stringstream s;
  s << in.rdbuf();
  return s.str();
}

// No wait between requests: the pace of the real thing is tested with its own clock below.
YahooPace fast() {
  YahooPace p;
  p.interval = std::chrono::milliseconds(0);
  p.demandHold = std::chrono::milliseconds(0);
  return p;
}
const Timestamp kOldTime = (dayNumber(2026, 11, 1) - kUnixEpochDayNumber) * 86400 + 15 * 3600 + 1800;  // before the fixtures' real quotes (20 November)

// A small list of its own, so the tests do not depend on what the lists on disk hold.
const InstrumentList & testList() {
  static const InstrumentList u = {
      {"Nasdaq Helsinki", "NOKIA", "EUR", "Nokia", "NOKIA.HE",
       InstrumentKind::Company, "FI0009000681", "XHEL", 40e9, 7.0, kOldTime},
      {"Nasdaq Helsinki", "FORTUM", "EUR", "Fortum", "FORTUM.HE",
       InstrumentKind::Company, "FI0009007132", "XHEL", 10e9, 15.0, kOldTime},
      {"Nasdaq Helsinki", "SAMPO", "EUR", "Sampo", "SAMPO.HE",
       InstrumentKind::Company, "FI4000552500", "XHEL", 20e9, 12.0, kOldTime},
      {"Commodities", "XAU", "USD", "Gold", "GC=F", InstrumentKind::Commodity,
       "XC0009655157", "XXXX", 0, 2600.0, kOldTime},
      {"Commodities", "XAG", "USD", "Silver", "SI=F", InstrumentKind::Commodity,
       "XC0009653103", "XXXX", 0, 30.0, kOldTime},
      {"Currencies", "EUR", "USD", "Euro", "EURUSD=X", InstrumentKind::Currency,
       "", "XXXX", 0, 1.16, kOldTime},
  };
  return u;
}

const ListEntry & entry(const std::string & yahoo) {
  for (const ListEntry & e : testList())
    if (yahoo == e.yahoo) return e;
  static const ListEntry none{};
  return none;
}

// An edge by what is in the list: an instrument's ISIN, or a currency's code.
EdgeKey edgeOf(const Snapshot & s, const char * base, const char * quote, const char * market, const char * dataset) {
  auto b = s.findInstrumentByIsin(base);
  return {b ? *b : *s.findInstrument(base), *s.findInstrument(quote), *s.findMarket(market), *s.findDataset(dataset)};
}

constexpr const char * kNokia = "FI0009000681", * kGold = "XC0009655157";

}  // namespace

TEST(a_yahoo_entry_whose_list_gives_an_invalid_isin_is_left_out_and_the_next_one_is_loaded) {
  // Nokia's ISIN with a wrong check digit, then Fortum.
  const std::string bad = "FI0009000680";
  CHECK(!isValidIsin(bad));
  const InstrumentList list = {
      {"Nasdaq Helsinki", "NOKIA", "EUR", "Nokia", "NOKIA.HE", InstrumentKind::Company, bad, "XHEL", 0, 7.0, kOldTime},
      {"Nasdaq Helsinki", "FORTUM", "EUR", "Fortum", "FORTUM.HE", InstrumentKind::Company, "FI0009007132", "XHEL", 0, 15.0, kOldTime},
  };
  auto store = makeMemoryStore();
  FakeHttp http;
  http.answer = [](const std::string &) { return ok(fixture("nokia.json")); };
  Listener listener;
  YahooSource(list, fast()).load(*store, http, listener);  // does not throw
  const auto s = store->snapshot();
  CHECK(http.urls.size() == 1);  // the one that cannot be named is left out at the first start, and not asked for
  CHECK(!s->findInstrumentByIsin(bad).has_value() && s->findInstrumentByIsin("FI0009007132").has_value());
  CHECK(s->edges(*s->findMarket("XHEL")).size() == 1 && listener.changes == 2);  // the first start's, and the fill's
  CHECK(listener.messages.size() == 1 && listener.messages[0].find("1 entry left out") != std::string::npos &&
        listener.messages[0].find(bad) != std::string::npos);
  std::string error;
  CHECK(!YahooSource::parse(fixture("nokia.json"), list[0], *store, error) && error.find("left out") != std::string::npos);
}

TEST(a_synthetic_entry_that_cannot_be_named_is_left_out_and_the_rest_are_filled) {
  const std::string bad = "FI0009000680";  // a wrong check digit
  const InstrumentList list = {
      {"Nasdaq Helsinki", "NOKIA", "EUR", "Nokia", "NOKIA.HE", InstrumentKind::Company, bad, "XHEL", 0, 7.0, kOldTime},
      {"Nasdaq Helsinki", "FORTUM", "EUR", "Fortum", "FORTUM.HE", InstrumentKind::Company, "FI0009007132", "XHEL", 0, 15.0, kOldTime},
  };
  auto store = makeMemoryStore();
  FakeHttp http;
  Listener listener;
  SyntheticSource(list).load(*store, http, listener);  // does not throw
  CHECK(store->snapshot()->quoteRowCount() == 1 && store->snapshot()->findInstrumentByIsin("FI0009007132").has_value());
  CHECK(listener.messages.size() == 1 && listener.messages[0].find("1 entry left out") != std::string::npos &&
        listener.messages[0].find(bad) != std::string::npos);
}

TEST(a_yahoo_chart_becomes_candles_on_the_edge_of_its_market) {
  auto store = makeMemoryStore();
    std::string error;
  CHECK(YahooSource::parse(fixture("nokia.json"), entry("NOKIA.HE"), *store, error));
  auto s = store->snapshot();
  EdgeKey k = edgeOf(*s, kNokia, "EUR", "XHEL", kYahooDataset);
  CandleSeries c = s->candles(k, Resolution::Day);
  CHECK(c.resolution == Resolution::Day && c.candles.size() > 400);
  // Keyed by trading date: the exchange's date of the first bar, not an instant.
  CHECK(c.candles[0].time == 739210 && c.candles[c.candles.size() - 1].time == 739940);
  bool ordered = true, sane = true;
  for (size_t i = 0; i < c.candles.size(); i++) {
    if (i && c.candles[i].time <= c.candles[i - 1].time) ordered = false;
    const Candle & b = c.candles[i];
    if (!(b.low <= b.high && b.low <= b.close && b.close <= b.high && b.volume >= 0)) sane = false;
  }
  CHECK(ordered && sane);
  CHECK(s->kind(k.base) == InstrumentKind::Company && s->name(k.base) == "Nokia");
  CHECK(s->edges(k.market).size() == 1);
  // Its own edge has what Yahoo calls it and its own type; the instrument is the one the other source made.
  CHECK(s->symbol(k) == "NOKIA.HE");
}

TEST(a_row_goes_to_the_market_of_its_code) {
  auto store = makeMemoryStore();
  MarketId helsinki = store->addMarket(
      "XHEL",
      "Helsinki (other name)"); // another provider made it, and named it
  ListEntry e = entry("NOKIA.HE");
  e.market = "Nasdaq Helsinki";
  e.mic = "XHEL";
  std::string error;
  CHECK(YahooSource::parse(fixture("nokia.json"), e, *store, error));
  auto s = store->snapshot();
  CHECK(*s->findMarket("XHEL") ==
        helsinki); // the same market, no second Helsinki (the last name said
                   // stands)
  CHECK(marketCode(helsinki) == "XHEL");
  auto edges = s->edges(helsinki);
  CHECK(edges.size() == 1);
}

TEST(yahoo_dividends_become_corporate_actions_in_the_quote_currency) {
  auto store = makeMemoryStore();
    std::string error;
  CHECK(YahooSource::parse(fixture("nokia.json"), entry("NOKIA.HE"), *store, error));
  auto s = store->snapshot();
  EventKey k{*s->findInstrumentByIsin(kNokia), *s->findDataset(kYahooDataset)};
  auto actions = s->actions(k);
  CHECK(actions.size() >= 2);
  for (const CorporateAction & a : actions) {
    CHECK(a.kind == ActionKind::Dividend && a.value > 0 && a.currency == *s->findInstrument("EUR"));
  }
  CHECK(actions[0].time < actions[1].time);
  CHECK(s->events(k.instrument).size() == 1);
}

TEST(a_yahoo_split_is_new_shares_per_old) {
  const char * body = R"({"chart":{"result":[{"timestamp":[1700000000,1700086400],"events":{"splits":{"1700086400":
      {"date":1700006400,"numerator":2,"denominator":1,"splitRatio":"2:1"}}},"indicators":{"quote":[{
      "open":[1,2],"high":[1,2],"low":[1,2],"close":[1,2],"volume":[5,6]}]}}],"error":null}})";
  auto store = makeMemoryStore();
    std::string error;
  CHECK(YahooSource::parse(body, entry("NOKIA.HE"), *store, error));
  auto s = store->snapshot();
  auto actions = s->actions({*s->findInstrumentByIsin(kNokia), *s->findDataset(kYahooDataset)});
  CHECK(actions.size() == 1 && actions[0].kind == ActionKind::Split && actions[0].value == 2.0 && actions[0].note == "2:1");
  CHECK(actions[0].time == dayNumber(2023, 11, 15));  // an ex-date is a date, not an instant
}

TEST(days_yahoo_has_no_price_for_are_skipped) {
  auto store = makeMemoryStore();
    std::string error;
  CHECK(YahooSource::parse(fixture("gold.json"), entry("GC=F"), *store, error));
  auto s = store->snapshot();
  CandleSeries c =
      s->candles(edgeOf(*s, kGold, "USD", "XXXX", kYahooDataset), Resolution::Day);
  CHECK(c.candles.size() == 504);  // 506 days, two of them null
  CHECK(s->kind(*s->findInstrumentByIsin(kGold)) == InstrumentKind::Commodity);
}

TEST(a_currency_pair_is_an_edge_between_two_currencies) {
  auto store = makeMemoryStore();
  std::string error;
  CHECK(YahooSource::parse(fixture("eurusd.json"), entry("EURUSD=X"), *store, error));
  auto s = store->snapshot();
  EdgeKey k = edgeOf(*s, "EUR", "USD", "XXXX", kYahooDataset);
  CHECK(s->lastCandles(k, Resolution::Day, 1).candles.size() == 1);
  CHECK(s->kind(k.base) == InstrumentKind::Currency && s->name(k.quote) == "US dollar");
}

TEST(a_response_that_holds_no_data_is_refused_and_changes_nothing) {
  const char * bad[] = {
    "", "not json", "{}", R"({"chart":{"result":null,"error":{"code":"Not Found","description":"No data found"}}})",
    R"({"chart":{"result":[],"error":null}})",
    R"({"chart":{"result":[{"timestamp":[1],"indicators":{"quote":[{"open":[null],"high":[null],"low":[null],"close":[null]}]}}]}})"};
  for (const char * body : bad) {
    auto store = makeMemoryStore();
    std::string error;
    CHECK(!YahooSource::parse(body, entry("NOKIA.HE"), *store, error));
    CHECK(!error.empty());
    CHECK(store->snapshot()->version() == 0);
  }
  auto store = makeMemoryStore();
  std::string error;
  CHECK(!YahooSource::parse(R"({"chart":{"result":null,"error":{"description":"No data found"}}})", entry("NOKIA.HE"), *store, error));
  CHECK(error == "No data found");
}

TEST(the_fill_asks_for_every_instrument_no_market_first_then_in_decreasing_cap_and_remembers_the_ones_it_has_no_data_for) {
  auto store = makeMemoryStore();
  FakeHttp http;
  http.answer = [](const std::string & url) {
    if (url.find("/NOKIA.HE?") != std::string::npos) return ok(fixture("nokia.json"));
    if (url.find("/GC=F?") != std::string::npos) return ok(fixture("gold.json"));
    if (url.find("/EURUSD=X?") != std::string::npos) return ok(fixture("eurusd.json"));
    if (url.find("/FORTUM.HE?") != std::string::npos) return ok("garbage");
    return failed(404);
  };
  Listener listener;
  YahooSource yahoo(testList(), fast());
  yahoo.load(*store, http, listener);
  CHECK(listener.changes == 4);  // the first start's, and three loaded
  // The ones that are on no market first (in the order of the list), then the largest: Nokia (40), Sampo (20), Fortum (10).
  CHECK(http.urls.size() == 6);
  const char * order[] = {"/GC=F?", "/SI=F?", "/EURUSD=X?", "/NOKIA.HE?", "/SAMPO.HE?", "/FORTUM.HE?"};
  for (size_t i = 0; i < 6; i++) CHECK(http.urls[i].find(order[i]) != std::string::npos);
  CHECK(listener.messages.size() == 1 && listener.messages[0] == "yahoo: 3 tickers it has no data for, not asked again");
  CHECK(http.urls.front().find("https://query1.finance.yahoo.com/v8/finance/chart/") == 0);
  CHECK(http.urls.front().find("range=1y&interval=1d&events=div%7Csplit") != std::string::npos);
  // A second pass asks for none of them again: three are loaded and fresh, three have nothing (the session remembers).
  const size_t before = http.urls.size();
  yahoo.load(*store, http, listener);
  CHECK(http.urls.size() == before);
}

TEST(loading_tries_the_second_host_when_the_first_does_not_answer) {
  auto store = makeMemoryStore();
    FakeHttp http;
  http.answer = [](const std::string & url) {
    if (url.find("query1") != std::string::npos) return failed(0);
    return url.find("/NOKIA.HE?") != std::string::npos ? ok(fixture("nokia.json")) : failed(404);
  };
  Listener listener;
  YahooSource(testList(), fast()).load(*store, http, listener);
  CHECK(listener.changes == 2);  // the first start's, and Nokia
  bool second = false;
  for (const std::string & u : http.urls) second = second || (u.find("query2") != std::string::npos && u.find("NOKIA.HE") != std::string::npos);
  CHECK(second);
}

TEST(a_rate_limit_stops_the_load) {
  auto store = makeMemoryStore();
  FakeHttp http;
  http.answer = [](const std::string &) { return failed(429); };
  Listener listener;
  YahooSource(testList(), fast()).load(*store, http, listener);
  CHECK(http.urls.size() == 1 && listener.messages.size() == 1 && listener.changes == 1);  // the first start's, and none loaded
}

TEST(a_refusal_stops_the_load_as_a_rate_limit_does) {
  auto store = makeMemoryStore();
  FakeHttp http;
  http.answer = [](const std::string &) { return failed(403); };
  Listener listener;
  YahooSource(testList(), fast()).load(*store, http, listener);
  CHECK(http.urls.size() == 1 && listener.messages.size() == 1 && listener.changes == 1);  // the first start's, and none loaded
  CHECK(listener.messages[0] == "yahoo: refused, stopping");
}

TEST(a_cancelled_load_stops_between_requests) {
  auto store = makeMemoryStore();
  FakeHttp http;
  http.answer = [](const std::string &) { return failed(404); };
  struct Cancelling : Listener {
    FakeHttp & http;
    explicit Cancelling(FakeHttp & h) : http(h) {}
    bool cancelled() const override { return !http.urls.empty(); }
  } listener(http);
  YahooSource(testList(), fast()).load(*store, http, listener);
  CHECK(http.urls.size() == 1);  // the first request, then stop
}

TEST(the_runner_runs_the_sources_on_its_own_thread_and_reports_changes) {
  std::shared_ptr<Store> store = makeMemoryStore();
  std::atomic<int> changes{0};
  std::vector<std::unique_ptr<Source>> sources;
  sources.push_back(std::make_unique<SyntheticSource>(testList()));
  SourceRunner runner(store, std::move(sources), [&] { changes++; }, [](std::string) {});
  runner.wait();
  CHECK(changes == 1);
  CHECK(
      store->snapshot()->edges(*store->snapshot()->findMarket("XXXX")).size() ==
      3); // the gold, the silver and the euro
}

TEST(the_sources_say_so_when_their_lists_are_missing_and_do_nothing) {
  auto store = makeMemoryStore();
  FakeHttp http;
  http.answer = [](const std::string &) { return failed(404); };
  Listener a, b;
  YahooSource(ListSpec{"/no/such/directory", {}}).load(*store, http, a);
  SyntheticSource(ListSpec{"/no/such/directory", {}}).load(*store, http, b);
  CHECK(http.urls.empty() && store->snapshot()->version() == 0);
  CHECK(a.messages.size() == 1 && a.messages[0].find("yahoo: ") == 0);
  CHECK(b.messages.size() == 1 && b.messages[0].find("synthetic: ") == 0);
}

TEST(the_sources_read_the_lists_on_disk_when_they_load) {
  auto store = makeMemoryStore();
  FakeHttp http;
  http.answer = [](const std::string &) { return failed(404); };
  Listener listener;
  YahooSource(ListSpec{"", {"XXXX"}}, fast())
      .load(*store, http, listener);
  CHECK(http.urls.size() >= 80 && http.urls[0].find("=X") != std::string::npos);  // the currency pairs, one request each
  auto store2 = makeMemoryStore();
  Listener l2;
  SyntheticSource(ListSpec{"", {"XXXX"}}).load(*store2, http, l2);
  CHECK(l2.changes == 1 &&
        store2->snapshot()
                ->edges(*store2->snapshot()->findMarket("XXXX"))
                .size() >= 4);
  CHECK(!store2->snapshot()->findMarket(
      "XHEL")); // the other markets of the lists are not loaded
}

namespace {
// A source that counts its loads and asks to be loaded again.
class CountingSource : public Source {
 public:
  CountingSource(std::atomic<int> & loads, std::chrono::milliseconds interval) : loads_(loads), interval_(interval) {}
  std::string name() const override { return "counting"; }
  std::string description() const override { return ""; }
  void load(Store &, Http &, SourceListener & listener) override {
    loads_++;
    listener.changed();
  }
  std::chrono::milliseconds refreshInterval() const override { return interval_; }

 private:
  std::atomic<int> & loads_;
  std::chrono::milliseconds interval_;
};

bool waitFor(const std::function<bool()> & done) {
  for (int i = 0; i < 400 && !done(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
  return done();
}
}  // namespace

TEST(a_source_that_asks_to_be_refreshed_is_loaded_again_and_again_until_the_runner_stops) {
  std::shared_ptr<Store> store = makeMemoryStore();
  std::atomic<int> loads{0}, once{0}, changes{0};
  int after = 0;
  {
    std::vector<std::unique_ptr<Source>> sources;
    sources.push_back(std::make_unique<CountingSource>(loads, std::chrono::milliseconds(10)));
    sources.push_back(std::make_unique<CountingSource>(once, std::chrono::milliseconds(0)));  // not again
    SourceRunner runner(store, std::move(sources), [&] { changes++; }, [](std::string) {});
    CHECK(waitFor([&] { return loads >= 4; }));
    CHECK(once == 1);  // loaded in the first pass only
    CHECK(changes >= 5);
    after = loads;
  }  // the destructor stops the thread, even though a source still wants to be loaded
  int stopped = loads;
  std::this_thread::sleep_for(std::chrono::milliseconds(60));
  CHECK(loads == stopped && stopped >= after);
}

TEST(a_runner_with_no_refreshing_source_finishes_by_itself) {
  std::shared_ptr<Store> store = makeMemoryStore();
  std::atomic<int> a{0}, b{0};
  std::vector<std::unique_ptr<Source>> sources;
  sources.push_back(std::make_unique<CountingSource>(a, std::chrono::milliseconds(0)));
  sources.push_back(std::make_unique<CountingSource>(b, std::chrono::milliseconds(0)));
  SourceRunner runner(store, std::move(sources), [] {}, [](std::string) {});
  runner.wait();  // returns: nothing refreshes
  CHECK(a == 1 && b == 1);
}

namespace {
// A source that does not finish until another is loading too: it can only, if the runner loads them at once.
class MeetingSource : public Source {
 public:
  MeetingSource(std::atomic<int> & arrived, std::atomic<bool> & met) : arrived_(arrived), met_(met) {}
  std::string name() const override { return "meeting"; }
  std::string description() const override { return ""; }
  void load(Store &, Http &, SourceListener &) override {
    arrived_++;
    for (int i = 0; i < 400 && arrived_ < 2; i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    if (arrived_ >= 2) met_ = true;
  }

 private:
  std::atomic<int> & arrived_;
  std::atomic<bool> & met_;
};
}  // namespace

namespace {
// A source that is realtime, and counts its loads.
class RealtimeSource : public Source {
 public:
  RealtimeSource(std::string code, std::vector<size_t> & starts, std::mutex & mutex) : code_(std::move(code)), starts_(starts), mutex_(mutex) {}
  std::string name() const override { return "realtime-" + code_; }
  std::string description() const override { return ""; }
  std::vector<std::string> datasetCodes() const override { return {code_}; }
  Timeliness timeliness() const override { return Timeliness::Realtime; }
  void load(Store &, Http &, SourceListener &) override {
    std::lock_guard lock(mutex_);
    starts_.push_back(starts_.size());
  }
  std::chrono::milliseconds refreshInterval() const override { return std::chrono::hours(1); }  // not asked of a realtime source

 private:
  std::string code_;
  std::vector<size_t> & starts_;
  std::mutex & mutex_;
};
}  // namespace

// That they start together, on the grid of the clock, is the schedule's (LoadScheduleTests, on a clock of its own); here the threads run for real, so
// nothing is said of when a load began.
TEST(realtime_sources_are_loaded_again_and_again_and_their_datasets_say_how_timely_they_are) {
  std::shared_ptr<Store> store = makeMemoryStore();
  std::vector<size_t> first, second;
  std::mutex mutex;
  {
    std::vector<std::unique_ptr<Source>> sources;
    sources.push_back(std::make_unique<RealtimeSource>("RTA", first, mutex));
    sources.push_back(std::make_unique<RealtimeSource>("RTB", second, mutex));
    SourceRunner runner(store, std::move(sources), [] {}, [](std::string) {}, std::chrono::milliseconds(300));
    CHECK(waitFor([&] { std::lock_guard lock(mutex); return first.size() >= 4 && second.size() >= 4; }));
    // The facts are said as soon as the runner is made.
    CHECK(store->snapshot()->said(NodeRef(*store->snapshot()->findDataset("RTA")), predicate::timeliness) == "realtime");
  }
  CHECK(first.size() >= 4 && second.size() >= 4);
}

TEST(a_runner_says_a_source_is_daily_or_delayed_by_a_fact_of_its_datasets) {
  std::shared_ptr<Store> store = makeMemoryStore();
  std::vector<std::unique_ptr<Source>> sources;
  sources.push_back(std::make_unique<EcbSource>());
  sources.push_back(std::make_unique<GoldPriceSource>());
  SourceRunner runner(store, std::move(sources), [] {}, [](std::string) {});
  const auto snapshot = store->snapshot();
  CHECK(snapshot->said(NodeRef(*snapshot->findDataset(kEcbDataset)), predicate::timeliness) == "daily");
  CHECK(snapshot->said(NodeRef(*snapshot->findDataset(kGoldPriceDataset)), predicate::timeliness) == "delayed");
}

TEST(the_runner_loads_its_sources_at_once) {
  std::shared_ptr<Store> store = makeMemoryStore();
  std::atomic<int> arrived{0};
  std::atomic<bool> first{false}, second{false};
  std::vector<std::unique_ptr<Source>> sources;
  sources.push_back(std::make_unique<MeetingSource>(arrived, first));
  sources.push_back(std::make_unique<MeetingSource>(arrived, second));
  SourceRunner runner(store, std::move(sources), [] {}, [](std::string) {});
  runner.wait();
  CHECK(first && second);  // one after the other, the first would have waited for the second in vain
}

TEST(yahoo_makes_the_instrument_from_the_isin_in_its_list_and_the_same_node_as_another_source) {
  auto store = makeMemoryStore();
  // Nordnet made it first, by its ISIN, with its own edge.
  InstrumentId made = store->addInstrument("", "Nokia Oyj", InstrumentKind::Company, kNokia, "ESH");
  std::string error;
  CHECK(YahooSource::parse(fixture("nokia.json"), entry("NOKIA.HE"), *store, error));
  auto s = store->snapshot();
  EdgeKey k = edgeOf(*s, kNokia, "EUR", "XHEL", kYahooDataset);
  CHECK(k.base == made && s->nodeCount(NodeType::Instrument) == 2);  // the one instrument, and the euro
  CHECK(s->symbol(k) == "NOKIA.HE");                          // what Yahoo calls it
  // Where Yahoo's history begins is said of the instrument.
  auto first = s->attribute(k.base, predicate::startDay);
  CHECK(first && *asInteger(*first) >= dayNumber(2000, 1, 1) && *asInteger(*first) < dayNumber(2000, 1, 10));

  // Run first, Yahoo makes the instrument itself: the ISIN is in the data.
  auto alone = makeMemoryStore();
  CHECK(YahooSource::parse(fixture("nokia.json"), entry("NOKIA.HE"), *alone, error));
  CHECK(alone->snapshot()->name(*alone->snapshot()->findInstrumentByIsin(kNokia)) == "Nokia");
}

TEST(yahoo_keeps_its_own_type_on_the_edge) {
  auto store = makeMemoryStore();
    std::string error;
  CHECK(YahooSource::parse(fixture("nokia.json"), entry("NOKIA.HE"), *store, error));
  CHECK(YahooSource::parse(fixture("gold.json"), entry("GC=F"), *store, error));
  auto s = store->snapshot();
  auto typeOf = [&](const EdgeKey & k) { return s->listing(k)->type; };
  CHECK(typeOf(edgeOf(*s, kNokia, "EUR", "XHEL", kYahooDataset)) == "EQUITY");
  CHECK(typeOf(edgeOf(*s, kGold, "USD", "XXXX", kYahooDataset)) ==
        "FUTURE"); // the contract, not the metal
  CHECK(s->kind(*s->findInstrumentByIsin(kGold)) == InstrumentKind::Commodity);
}

TEST(yahoos_day_and_52_week_range_are_stored_and_shown_before_history_and_bars_that_cover_a_period_override_them) {
  // A short answer: 30 daily bars with the real meta. Only the session is covered: the year is what Yahoo says.
  nlohmann::json doc = nlohmann::json::parse(fixture("nokia.json"));
  auto & result = doc["chart"]["result"][0];
  const size_t n = result["timestamp"].size(), keep = 30;
  result["timestamp"] = nlohmann::json(std::vector<nlohmann::json>(result["timestamp"].begin() + static_cast<std::ptrdiff_t>(n - keep), result["timestamp"].end()));
  for (const char * column : {"open", "high", "low", "close", "volume"}) {
    auto & c = result["indicators"]["quote"][0][column];
    c = nlohmann::json(std::vector<nlohmann::json>(c.begin() + static_cast<std::ptrdiff_t>(n - keep), c.end()));
  }
  auto store = makeMemoryStore();
  std::string error;
  CHECK(YahooSource::parse(doc.dump(), entry("NOKIA.HE"), *store, error));
  auto s = store->snapshot();
  const EdgeKey k = edgeOf(*s, kNokia, "EUR", "XHEL", kYahooDataset);
  const Ranges r = s->ranges(k);
  CHECK(r.high[static_cast<size_t>(Period::Year)] == 14.995 && r.low[static_cast<size_t>(Period::Year)] == 5.072);  // fiftyTwoWeekHigh and Low
  CHECK(!isDefined(r.high[static_cast<size_t>(Period::Year3)]) && !isDefined(r.low[static_cast<size_t>(Period::Year10)]));
  // The last daily bar covers the day, and it overrides regularMarketDayHigh and Low (which are the same numbers here).
  CHECK(r.high[static_cast<size_t>(Period::Day)] == s->queue(k, Resolution::Day).back().high && r.low[static_cast<size_t>(Period::Day)] == s->queue(k, Resolution::Day).back().low);
  // What the provider says of a year the bars do cover is not kept over them: the whole answer has two years of days.
  auto full = makeMemoryStore();
  CHECK(YahooSource::parse(fixture("nokia.json"), entry("NOKIA.HE"), *full, error));
  auto f = full->snapshot();
  const EdgeKey fk = edgeOf(*f, kNokia, "EUR", "XHEL", kYahooDataset);
  const PeriodView year = periodView(*f, fk, Period::Year, false);
  CHECK(isDefined(year.high) && f->ranges(fk).high[static_cast<size_t>(Period::Year)] == year.high && f->ranges(fk).low[static_cast<size_t>(Period::Year)] == year.low);
}

TEST(two_sources_do_not_write_the_same_dataset) {
  std::vector<std::unique_ptr<Source>> sources;
  sources.push_back(std::make_unique<NordnetSource>());
  sources.push_back(std::make_unique<YahooSource>(InstrumentList{}));
  sources.push_back(std::make_unique<SyntheticSource>(InstrumentList{}));
  CHECK(datasetCodeClash(sources).empty());
  // Nordnet twice would put one's data under the other's.
  sources.push_back(std::make_unique<NordnetSource>());
  CHECK(datasetCodeClash(sources).find("nordnet") != std::string::npos);
  std::vector<std::unique_ptr<Source>> twice;
  twice.push_back(std::make_unique<NordnetSource>());
  twice.push_back(std::make_unique<NordnetSource>());
  CHECK(!datasetCodeClash(twice).empty());
}

TEST(the_datasets_of_the_shipped_fund_schemas_are_codes_that_no_other_source_has) {
  std::set<std::string> codes = {kNordnetDataset, kYahooDataset, kSyntheticDataset};
  size_t schemas = 0;
  for (const auto & entry : std::filesystem::directory_iterator(std::string(STOCKS_DATA_DIR) + "/funds")) {
    if (entry.path().extension() != ".json") continue;
    FundSchema schema;
    std::string error;
    CHECK(FundSchema::load(entry.path().string(), schema, error));  // a schema is refused with a dataset that is no code
    CHECK(codes.insert(schema.dataset).second);                     // and no two have the same
    schemas++;
  }
  CHECK(schemas >= 2);
}

namespace {
// A source that waits a minute between two requests, and says whether the wait was cut short.
class PausingSource : public Source {
 public:
  PausingSource(std::atomic<bool> & waiting, std::atomic<bool> & cut) : waiting_(waiting), cut_(cut) {}
  std::string name() const override { return "pausing"; }
  std::string description() const override { return ""; }
  void load(Store &, Http &, SourceListener & listener) override {
    waiting_ = true;
    cut_ = !listener.pause(std::chrono::minutes(1));
  }

 private:
  std::atomic<bool> & waiting_;
  std::atomic<bool> & cut_;
};
}  // namespace

TEST(the_runner_stopping_cuts_a_sources_pause_short) {
  std::shared_ptr<Store> store = makeMemoryStore();
  std::atomic<bool> waiting{false}, cut{false};
  const auto start = std::chrono::steady_clock::now();
  {
    std::vector<std::unique_ptr<Source>> sources;
    sources.push_back(std::make_unique<PausingSource>(waiting, cut));
    SourceRunner runner(store, std::move(sources), [] {}, [](std::string) {});
    CHECK(waitFor([&] { return waiting.load(); }));
  }  // the destructor wakes the pause and joins
  CHECK(cut);
  CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(10));
}

TEST(a_pause_outside_a_runner_sleeps_and_one_after_a_cancel_does_not) {
  Listener listener;
  CHECK(listener.pause(std::chrono::milliseconds(1)));
  struct Cancelled : Listener {
    bool cancelled() const override { return true; }
  } cancelled;
  CHECK(!cancelled.pause(std::chrono::hours(1)));
}

TEST(a_source_returns_when_its_pause_is_cut_short) {
  auto store = makeMemoryStore();
  FakeHttp http;
  http.answer = [](const std::string &) { return failed(404); };
  struct Stopping : Listener {
    int pauses = 0;
    bool pause(std::chrono::milliseconds) override {
      pauses++;
      return false;
    }
  } listener;
  YahooPace pace;
  pace.clock = [] { return int64_t(1000); };  // a clock that does not move: the second request has to wait
  YahooSource(testList(), pace).load(*store, http, listener);
  CHECK(listener.pauses == 1 && http.urls.size() == 1);  // the first one asked at once, then the wait said stop
}

namespace {
// A source whose load throws every time, and whose details throw something that is not an exception, and that counts both.
class ThrowingSource : public Source {
 public:
  ThrowingSource(std::atomic<int> & loads, std::atomic<int> & details) : loads_(loads), details_(details) {}
  std::string name() const override { return "throwing"; }
  std::string description() const override { return "A source that throws"; }
  void load(Store &, Http &, SourceListener &) override {
    loads_++;
    throw std::runtime_error("broken answer");
  }
  std::chrono::milliseconds refreshInterval() const override { return std::chrono::milliseconds(5); }
  bool loadDetails(Store &, Http &, SourceListener &) override {
    details_++;
    throw 42;
  }

 private:
  std::atomic<int> & loads_;
  std::atomic<int> & details_;
};
}  // namespace

TEST(a_source_that_throws_is_said_and_the_runner_goes_on_with_its_schedule) {
  std::shared_ptr<Store> store = makeMemoryStore();
  std::atomic<int> loads{0}, details{0}, other{0};
  std::mutex mutex;
  std::vector<std::string> messages;
  {
    std::vector<std::unique_ptr<Source>> sources;
    sources.push_back(std::make_unique<ThrowingSource>(loads, details));
    sources.push_back(std::make_unique<CountingSource>(other, std::chrono::milliseconds(0)));
    SourceRunner runner(store, std::move(sources), [] {}, [&](std::string m) {
      std::lock_guard lock(mutex);
      messages.push_back(std::move(m));
    });
    CHECK(waitFor([&] { return loads >= 3 && details >= 3; }));  // loaded again and again, its details asked for after each
  }
  CHECK(other == 1);  // the other source is not disturbed
  std::lock_guard lock(mutex);
  CHECK(std::count(messages.begin(), messages.end(), "throwing: broken answer") >= 3);
  CHECK(std::count(messages.begin(), messages.end(), "throwing: failed") >= 3);
}

TEST(a_yahoo_answer_that_lacks_a_column_parses_without_crashing) {
  // No volume: the bars have none.
  {
    auto store = makeMemoryStore();
    std::string error;
    CHECK(YahooSource::parse(
        R"({"chart":{"result":[{"timestamp":[1767254400],"indicators":{"quote":[{"open":[1],"high":[2],"low":[0.5],"close":[1.5]}]}}]}})",
        entry("NOKIA.HE"), *store, error));
    auto s = store->snapshot();
    CandleSeries c = s->candles(edgeOf(*s, kNokia, "EUR", "XHEL", kYahooDataset), Resolution::Day);
    CHECK(c.candles.size() == 1 && c.candles[0].close == 1.5 && !isDefined(c.candles[0].volume));
  }
  // No open, a quote that is not an object, events of the wrong shape: no candles, or none of the bad events, and no throw.
  const char * bad[] = {
      R"({"chart":{"result":[{"timestamp":[1767254400],"indicators":{"quote":[{"high":[2],"low":[0.5],"close":[1.5],"volume":[3]}]}}]}})",
      R"({"chart":{"result":[{"timestamp":[1767254400],"indicators":{"quote":[[1,2,3]]}}]}})",
      R"({"chart":{"result":[{"timestamp":[1767254400],"indicators":{"quote":{"open":[1]}}}]}})",
      R"({"chart":{"result":[{"timestamp":[1767254400],"indicators":[]}]}})",
      R"({"chart":{"result":[7]}})",
      R"({"chart":[1]})",
      R"({"chart":{"error":{"description":7}}})",
      R"([1, 2])"};
  for (const char * body : bad) {
    auto store = makeMemoryStore();
    std::string error;
    bool parsed = true;
    try {
      parsed = YahooSource::parse(body, entry("NOKIA.HE"), *store, error);
    } catch (...) {
      CHECK(false);
    }
    CHECK(!parsed && !error.empty());
  }
  auto store = makeMemoryStore();
  std::string error;
  CHECK(YahooSource::parse(
      R"({"chart":{"result":[{"timestamp":[1767254400],"indicators":{"quote":[{"open":[1],"high":[2],"low":[0.5],"close":[1.5]}]},)"
      R"("events":{"dividends":{"a":7,"b":{"date":"x"}},"splits":{"a":[1],"b":{"date":1767254400,"numerator":"2","denominator":1}}}}]}})",
      entry("NOKIA.HE"), *store, error));
}

#ifndef _WIN32
TEST(a_cancelled_http_ends_the_request_in_progress_and_makes_no_more) {
  // A server on this machine that takes the connection and never answers: without a cancel the request would wait for
  // the read timeout (20 s).
  const int server = socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  CHECK(bind(server, reinterpret_cast<sockaddr *>(&address), sizeof address) == 0 && listen(server, 4) == 0);
  socklen_t length = sizeof address;
  getsockname(server, reinterpret_cast<sockaddr *>(&address), &length);
  const std::string url = "http://127.0.0.1:" + std::to_string(static_cast<int>(ntohs(address.sin_port))) + "/";

  std::unique_ptr<Http> http = makeHttp();
  std::atomic<bool> returned{false};
  HttpResult result;
  std::thread request([&] {
    result = http->get(url);
    returned = true;
  });
  const int connection = accept(server, nullptr, nullptr);  // the request is in progress
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  CHECK(!returned);
  const auto cancelled = std::chrono::steady_clock::now();
  http->cancel();
  request.join();
  CHECK(std::chrono::steady_clock::now() - cancelled < std::chrono::seconds(5));
  CHECK(result.status == 0 && result.error == "cancelled");
  // A later request is not made.
  const auto again = std::chrono::steady_clock::now();
  CHECK(http->get(url).status == 0 && std::chrono::steady_clock::now() - again < std::chrono::milliseconds(500));
  if (connection >= 0) close(connection);
  close(server);
}
#endif

namespace {
// A source whose load waits like a request that gets no answer, until its Http is cancelled (for a minute at most).
class WaitingSource : public Source {
 public:
  explicit WaitingSource(std::atomic<bool> & waiting) : waiting_(waiting) {}
  std::string name() const override { return "waiting"; }
  std::string description() const override { return ""; }
  void load(Store &, Http & http, SourceListener &) override {
    waiting_ = true;
    for (int i = 0; i < 6000 && !http.cancelled(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }

 private:
  std::atomic<bool> & waiting_;
};
}  // namespace

TEST(the_runner_stopping_cancels_its_sources_http) {
  std::shared_ptr<Store> store = makeMemoryStore();
  std::atomic<bool> waiting{false};
  const auto start = std::chrono::steady_clock::now();
  {
    std::vector<std::unique_ptr<Source>> sources;
    sources.push_back(std::make_unique<WaitingSource>(waiting));
    SourceRunner runner(store, std::move(sources), [] {}, [](std::string) {});
    CHECK(waitFor([&] { return waiting.load(); }));
  }
  CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(10));
}

TEST(yahoo_types_are_mapped_onto_the_same_vocabulary) {
  CHECK(YahooSource::kindOfType("EQUITY") == InstrumentKind::Company && YahooSource::kindOfType("ETF") == InstrumentKind::Etf);
  CHECK(YahooSource::kindOfType("INDEX") == InstrumentKind::Index && YahooSource::kindOfType("FUTURE") == InstrumentKind::Commodity);
  CHECK(YahooSource::kindOfType("CURRENCY") == InstrumentKind::Currency);
  CHECK(YahooSource::kindOfType("") == InstrumentKind::Other && YahooSource::kindOfType("MUTUALFUND") == InstrumentKind::Other);
}

TEST(an_etf_is_an_etf_from_either_provider) {
  CHECK(NordnetSource::kindOfType("UETF") == YahooSource::kindOfType("ETF"));
}

// What the user types after --source is what the dataset is called (a dataset's code is what the table shows, so a name that differs says one
// thing on the command line and another on the screen).
TEST(a_source_is_named_by_the_dataset_it_writes) {
  std::vector<std::unique_ptr<Source>> sources;
  sources.push_back(std::make_unique<NordnetSource>());
  sources.push_back(std::make_unique<YahooSource>(testList(), fast()));
  sources.push_back(std::make_unique<SyntheticSource>(testList()));
  sources.push_back(std::make_unique<SuomenPankkiSource>());
  sources.push_back(std::make_unique<EcbSource>());
  sources.push_back(std::make_unique<GoldApiSource>());
  sources.push_back(std::make_unique<GoldPriceSource>());
  sources.push_back(std::make_unique<SifterSource>());
  PhysicalTable table;
  std::string error;
  CHECK(parsePhysicalTable("spot,gold,XAU\nitem,gold,GOLDBAR,Gold bar,1,1,1\n", table, error));
  sources.push_back(std::make_unique<PhysicalSource>(table));
  auto lower = [](std::string text) {
    for (char & c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
  };
  for (const auto & source : sources) {
    const std::vector<std::string> codes = source->datasetCodes();
    // A source may write more datasets than its own (Nordnet also writes the Morningstar ratings), but one of them is named as it is.
    const bool named = std::any_of(codes.begin(), codes.end(), [&](const std::string & code) { return lower(code) == source->name(); });
    CHECK(named);
    if (!named) std::fprintf(stderr, "  source %s writes %s\n", source->name().c_str(), codes.empty() ? "none" : codes[0].c_str());
  }
}

TEST(yahoo_history_loads_ten_years_of_weekly_bars_for_the_long_periods_once_the_daily_bars_are_there) {
  auto store = makeMemoryStore();
  FakeHttp http;
  http.answer = [](const std::string &) { return ok(fixture("nokia.json")); };
  Listener listener;
  YahooSource yahoo(testList(), fast());
  yahoo.load(*store, http, listener);
  const auto snapshot = store->snapshot();
  const EdgeKey edge = snapshot->edges(*snapshot->findMarket("XHEL")).at(0);

  auto history = yahoo.historyProvider();
  CHECK(history != nullptr);
  CHECK(history->dataset() == kYahooDataset);
  const load::Record filled = answeredRecord(*snapshot, edge);
  CHECK(!requestFor(*history, *snapshot, edge, Period::Year, filled));  // the daily bars (the fill has loaded them) are what the other periods need
  const auto need = requestFor(*history, *snapshot, edge, Period::Year10, filled);
  CHECK(need == YahooHistory::kWeekly);
  CHECK(requestFor(*history, *snapshot, edge, Period::Year3, filled));

  std::string body = R"({"chart":{"result":[{"meta":{"gmtoffset":0},"timestamp":[)";
  std::string closes;
  const int weeks = 520;
  for (int i = 0; i < weeks; i++) {
    body += (i ? "," : "") + std::to_string(1795192199 - 604800LL * (weeks - 1 - i));
    closes += (i ? "," : "") + std::to_string(10 + i % 7);
  }
  body += R"(],"indicators":{"quote":[{"open":[)" + closes + R"(],"high":[)" + closes + R"(],"low":[)" + closes + R"(],"close":[)" + closes +
          R"(],"volume":[)" + closes + "]}]}}]}}";
  http.urls.clear();
  http.answer = [&](const std::string &) { return ok(body); };
  CHECK(history->load(*store, http, edge, *need, [] { return true; }) == HistoryProvider::Outcome::Ok);
  CHECK(http.urls.size() == 1 && http.urls[0].find("range=10y&interval=1wk") != std::string::npos);
  CHECK(store->snapshot()->candles(edge, Resolution::Week).candles.size() == static_cast<size_t>(weeks));
  const load::Record weekly = answeredRecord(*store->snapshot(), edge);
  CHECK(!requestFor(*history, *store->snapshot(), edge, Period::Year10, weekly));
  CHECK(!requestFor(*history, *store->snapshot(), edge, Period::Year3, weekly));
  CHECK(periodView(*store->snapshot(), edge, Period::Year3, true).closes.size() > 100);

  http.answer = [](const std::string &) { return failed(429); };
  CHECK(history->load(*store, http, edge, 0, [] { return true; }) == HistoryProvider::Outcome::Refused);
  YahooHistory another;  // a refusal stops the session: this is another one
  http.answer = [](const std::string &) { return failed(404); };
  CHECK(another.load(*store, http, edge, 0, [] { return true; }) == HistoryProvider::Outcome::Missing);
  CHECK(history->load(*store, http, edge, 0, [] { return true; }) == HistoryProvider::Outcome::Refused);  // and the refusal stands
}

namespace {

std::string headerValue(const HttpHeaders & h, const std::string & name) {
  std::string found = "(none)";
  int count = 0;
  for (const auto & [n, v] : h)
    if (n == name) found = v, count++;
  return count > 1 ? "(" + std::to_string(count) + " times)" : found;
}

}  // namespace

TEST(a_browsers_fetch_says_whose_page_asks_by_its_referer) {
  // Yahoo's page asks its API on another host of the same site.
  HttpHeaders h = browserHeaders("https://query1.finance.yahoo.com/v8/finance/chart/X", {{"Referer", "https://finance.yahoo.com/"}});
  CHECK(headerValue(h, "Sec-Fetch-Site") == "same-site");
  CHECK(headerValue(h, "Origin") == "https://finance.yahoo.com");  // a cross-origin fetch says where it is from
  CHECK(headerValue(h, "Sec-Fetch-Mode") == "cors" && headerValue(h, "Accept") == "*/*");
  // Nordnet's page asks an API on another site; its search is on its own origin, and sends no Origin of its own.
  CHECK(headerValue(browserHeaders("https://api.prod.nntech.io/x", {{"Referer", "https://www.nordnet.fi/"}}), "Sec-Fetch-Site") == "cross-site");
  HttpHeaders search = browserHeaders("https://www.nordnet.fi/api/2/x", {{"Referer", "https://www.nordnet.fi/"}});
  CHECK(headerValue(search, "Sec-Fetch-Site") == "same-origin" && headerValue(search, "Origin") == "(none)");
  // Without a Referer the fetch is the URL's own page's.
  CHECK(headerValue(browserHeaders("https://a.example/data"), "Sec-Fetch-Site") == "same-origin");
}

TEST(a_browsers_page_is_typed_in_unless_a_referer_says_where_it_was_followed_from) {
  HttpHeaders typed = browserHeaders("https://a.example/funds", {}, BrowserRequest::Page);
  CHECK(headerValue(typed, "Sec-Fetch-Site") == "none" && headerValue(typed, "Sec-Fetch-Mode") == "navigate");
  CHECK(headerValue(typed, "Sec-Fetch-Dest") == "document" && headerValue(typed, "Origin") == "(none)");
  CHECK(headerValue(typed, "Accept").rfind("text/html", 0) == 0);
  CHECK(headerValue(browserHeaders("https://a.example/funds", {{"Referer", "https://b.example/"}}, BrowserRequest::Page), "Sec-Fetch-Site") ==
        "cross-site");
}

TEST(a_browsers_headers_are_replaced_by_an_adapters_own_of_any_case_and_left_out_when_empty) {
  HttpHeaders h = browserHeaders("https://a.example/", {{"accept", "application/json"}, {"sec-ch-ua", ""}, {"X-One", "1"}, {"X-One", "2"}});
  CHECK(headerValue(h, "Accept") == "(none)" && headerValue(h, "accept") == "application/json");
  CHECK(headerValue(h, "sec-ch-ua") == "(none)");
  CHECK(headerValue(h, "X-One") == "(2 times)");  // the adapter's own are all sent
}

TEST(a_browsers_user_agent_and_client_hints_name_the_same_chrome) {
  HttpHeaders h = browserHeaders("https://a.example/");
  const std::string agent = headerValue(h, "User-Agent"), hints = headerValue(h, "sec-ch-ua");
  const size_t at = agent.find("Chrome/");
  CHECK(at != std::string::npos);
  if (at == std::string::npos) return;
  const std::string major = agent.substr(at + 7, agent.find('.', at) - at - 7);
  CHECK(hints.find("\"Google Chrome\";v=\"" + major + "\"") != std::string::npos);
  CHECK(hints.find("\"Chromium\";v=\"" + major + "\"") != std::string::npos);
  CHECK(hints.find("Brand\";v=\"") != std::string::npos);
}

namespace {
// A source read once, with a check on an interval of its own.
class CheckingSource : public Source {
 public:
  CheckingSource(std::atomic<int> & loads, std::atomic<int> & checks) : loads_(loads), checks_(checks) {}
  std::string name() const override { return "checking"; }
  std::string description() const override { return "test"; }
  void load(Store &, Http &, SourceListener &) override { loads_++; }
  void check(Store &, Http &, SourceListener &) override { checks_++; }
  std::chrono::milliseconds checkInterval() const override { return std::chrono::milliseconds(15); }

 private:
  std::atomic<int> & loads_;
  std::atomic<int> & checks_;
};
}  // namespace

TEST(a_runner_checks_a_source_on_its_own_interval_and_loads_it_once) {
  std::shared_ptr<Store> store = makeMemoryStore();
  std::atomic<int> loads{0}, checks{0};
  std::vector<std::unique_ptr<Source>> sources;
  sources.push_back(std::make_unique<CheckingSource>(loads, checks));
  SourceRunner runner(store, std::move(sources), [] {}, [](std::string) {});
  for (int i = 0; i < 200 && checks < 4; i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  CHECK(loads == 1 && checks >= 4);
}

namespace {
// A source of three polls, each on an interval of its own: the first two quick, the last once. `refuse`: the one that says it was refused.
class PollingSource : public Source {
 public:
  PollingSource(std::mutex & m, std::vector<std::string> & log, std::string refuse = "", std::vector<std::chrono::steady_clock::time_point> * times = nullptr)
      : m_(m), log_(log), refuse_(std::move(refuse)), times_(times) {}
  std::string name() const override { return "polling"; }
  std::string description() const override { return "test"; }
  void load(Store &, Http &, SourceListener &) override {
    std::lock_guard l(m_);
    log_.push_back("load");
  }
  std::vector<SourcePoll> polls() const override { return {{"fast", std::chrono::milliseconds(20)}, {"slow", std::chrono::milliseconds(200)}, {"once", std::chrono::milliseconds(0)}}; }
  PollResult poll(const std::string & name, Store &, Http &, SourceListener &) override {
    std::lock_guard l(m_);
    log_.push_back(name);
    if (times_) times_->push_back(std::chrono::steady_clock::now());
    return name == refuse_ ? PollResult::Refused : PollResult::Done;
  }

 private:
  std::mutex & m_;
  std::vector<std::string> & log_;
  std::string refuse_;
  std::vector<std::chrono::steady_clock::time_point> * times_;
};
}  // namespace

TEST(a_runner_reads_each_poll_of_a_source_on_its_own_interval_and_never_the_whole_load) {
  std::shared_ptr<Store> store = makeMemoryStore();
  std::mutex m;
  std::vector<std::string> log;
  std::vector<std::chrono::steady_clock::time_point> times;
  std::vector<std::unique_ptr<Source>> sources;
  sources.push_back(std::make_unique<PollingSource>(m, log, "", &times));
  SourceRunner runner(store, std::move(sources), [] {}, [](std::string) {});
  const auto count = [&](const std::string & what) {
    std::lock_guard l(m);
    return std::count(log.begin(), log.end(), what);
  };
  // Until the slow one has been read twice: only what a stall cannot undo is asserted below, so the wait is long.
  for (int i = 0; i < 1000 && (count("slow") < 2 || count("fast") < 5); i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  std::vector<std::string> seen;
  std::vector<std::chrono::steady_clock::time_point> at;
  {
    std::lock_guard l(m);
    seen = log;
    at = times;
  }
  // The first read of each is at the start, in order; "once" is read once and "load" never.
  CHECK(count("fast") >= 5 && count("slow") >= 2 && count("once") == 1 && count("load") == 0);
  CHECK(seen.size() >= 3 && seen[0] == "fast" && seen[1] == "slow" && seen[2] == "once");
  // Each is read again its interval after its last read ended: a stall makes a gap longer, never shorter, so a gap under the interval is a poll read on another's.
  const auto shortest_gap = [&](const std::string & what) {
    std::optional<std::chrono::steady_clock::time_point> last;
    std::chrono::milliseconds shortest = std::chrono::hours(1);
    for (size_t i = 0; i < seen.size() && i < at.size(); i++) {
      if (seen[i] != what) continue;
      if (last) shortest = std::min(shortest, std::chrono::duration_cast<std::chrono::milliseconds>(at[i] - *last));
      last = at[i];
    }
    return shortest;
  };
  // The schedule counts whole milliseconds, so a gap may be one short of its interval.
  CHECK(shortest_gap("fast") >= std::chrono::milliseconds(19) && shortest_gap("slow") >= std::chrono::milliseconds(199));
}

TEST(a_refusal_of_one_poll_holds_back_the_others_of_its_source) {
  std::shared_ptr<Store> store = makeMemoryStore();
  std::mutex m;
  std::vector<std::string> log;
  std::vector<std::unique_ptr<Source>> sources;
  sources.push_back(std::make_unique<PollingSource>(m, log, "slow"));
  SourceRunner runner(store, std::move(sources), [] {}, [](std::string) {});
  std::this_thread::sleep_for(std::chrono::milliseconds(400));
  std::lock_guard l(m);
  // Read at the start in order until "slow" was refused: then none is read, "fast" (due every 20 ms) and "once" (due at the start) included, for a minute at least.
  CHECK((log == std::vector<std::string>{"fast", "slow"}));
}
