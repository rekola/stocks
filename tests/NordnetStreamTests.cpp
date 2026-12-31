#include "TestFramework.h"

#include "FakeHttp.h"
#include "TestIsin.h"
#include "load/Stream.h"
#include "model/Period.h"
#include "source/DatasetCodes.h"
#include "source/InstrumentLists.h"
#include "source/NordnetBooks.h"
#include "source/NordnetPrice.h"
#include "source/NordnetSource.h"
#include "source/NordnetStream.h"
#include "source/Sse.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <thread>

// Nordnet's stream (source/NordnetStream.h): what a message writes, against recordings of the live endpoints (tests/fixtures/nordnet/stream-*.txt), the
// adapter against an Http that scripts a connection, a silence and a drop, and the adapter joined to a load::StreamSession on a clock only the test moves.
using nlohmann::json;
using namespace std::chrono_literals;

namespace {

std::string fixture(const std::string & name) {
  std::ifstream in(std::string(STOCKS_FIXTURES_DIR) + "/nordnet/" + name);
  std::stringstream s;
  s << in.rdbuf();
  return s.str();
}

bool waitFor(const std::function<bool()> & ok, std::chrono::milliseconds limit = 5000ms) {
  const auto end = std::chrono::steady_clock::now() + limit;
  while (std::chrono::steady_clock::now() < end) {
    if (ok()) return true;
    std::this_thread::sleep_for(1ms);
  }
  return ok();
}

// A server that scripts each connection to a URL, the last part of which names it ("DE_INDEX", or an order book): `plan()` is what the next connection
// to it gets, and a connection that is held stays open and quiet until the test pushes to it, closes it, or the client cancels.
struct Server {
  struct Plan {
    int status = 200;
    std::vector<std::string> chunks;  // sent at once, in the pieces given
    bool hold = false;                // stays open after them
  };
  struct Conn {
    std::deque<std::string> inbox;
    bool closed = false, hold = false;
    int status = 200;
  };
  std::atomic<bool> delay_cancel{false};
  std::atomic<int> clients{0}, cancelling{0};
  std::mutex m;
  std::map<std::string, std::deque<Plan>> plans;
  std::map<std::string, std::shared_ptr<Conn>> current;
  std::vector<std::string> urls;
  std::vector<HttpHeaders> headers;

  void plan(const std::string & name, Plan p) {
    std::lock_guard<std::mutex> l(m);
    plans[name].push_back(std::move(p));
  }
  void push(const std::string & name, const std::string & chunk) {
    std::lock_guard<std::mutex> l(m);
    if (current.count(name)) current[name]->inbox.push_back(chunk);
  }
  void close(const std::string & name) {
    std::lock_guard<std::mutex> l(m);
    if (current.count(name)) current[name]->closed = true;
  }
  size_t connections(const std::string & name) {
    std::lock_guard<std::mutex> l(m);
    size_t n = 0;
    for (const std::string & u : urls) n += u.substr(u.rfind('/') + 1) == name;
    return n;
  }
};

class ScriptedHttp : public Http {
 public:
  explicit ScriptedHttp(Server & s) : server_(s) { ++server_.clients; }
  ~ScriptedHttp() override { --server_.clients; }
  HttpResult get(const std::string &, const HttpHeaders &) override { return failed(404); }
  HttpResult stream(const std::string & url, const HttpHeaders & h, const std::function<void(int)> & onOpen, const std::function<bool(std::string_view)> & onChunk,
                    int) override {
    const std::string name = url.substr(url.rfind('/') + 1);
    auto conn = std::make_shared<Server::Conn>();
    {
      std::lock_guard<std::mutex> l(server_.m);
      server_.urls.push_back(url);
      server_.headers.push_back(h);
      auto & queue = server_.plans[name];
      if (queue.empty()) {
        HttpResult none;
        none.error = "no answer";
        return none;
      }
      const Server::Plan plan = queue.front();
      queue.pop_front();
      conn->inbox.insert(conn->inbox.end(), plan.chunks.begin(), plan.chunks.end());
      conn->hold = plan.hold;
      conn->status = plan.status;
      server_.current[name] = conn;
    }
    HttpResult r;
    r.status = conn->status;
    if (conn->status < 200 || conn->status >= 300) {
      onOpen(conn->status);
      return r;
    }
    bool begun = false;
    for (;;) {
      std::string next;
      {
        std::unique_lock<std::mutex> l(server_.m);
        while (!cancelled() && conn->inbox.empty() && !conn->closed && conn->hold) {
          l.unlock();
          std::this_thread::sleep_for(1ms);
          l.lock();
        }
        if (cancelled() || conn->inbox.empty()) break;  // cancelled, or closed, or a plan that ends after its chunks
        next = std::move(conn->inbox.front());
        conn->inbox.pop_front();
      }
      if (!begun) {
        begun = true;
        onOpen(conn->status);
      }
      if (!onChunk(next)) break;
    }
    if (cancelled()) {
      ++server_.cancelling;
      waitFor([&] { return !server_.delay_cancel; });
      --server_.cancelling;
      r.error = "cancelled";
    }
    return r;
  }

 private:
  Server & server_;
};

struct Recorder : load::StreamEvents {
  std::mutex m;
  std::vector<std::string> log;
  std::vector<std::pair<std::string, EdgeKey>> messages;
  load::StreamEvents * next = nullptr;  // told after (a session's)
  void opened(const std::string & c) override { add("opened " + c, [&] { if (next) next->opened(c); }); }
  void message(const std::string & c, const EdgeKey & e) override {
    add("message " + c, [&] { if (next) next->message(c, e); }, [&] { messages.push_back({c, e}); });
  }
  void heartbeat(const std::string & c) override { add("heartbeat " + c, [&] { if (next) next->heartbeat(c); }); }
  void dropped(const std::string & c) override { add("dropped " + c, [&] { if (next) next->dropped(c); }); }
  size_t count(const std::string & what) {
    std::lock_guard<std::mutex> l(m);
    return static_cast<size_t>(std::count(log.begin(), log.end(), what));
  }
  std::vector<std::string> all() {
    std::lock_guard<std::mutex> l(m);
    return log;
  }

 private:
  template <class... F>
  void add(const std::string & what, F &&... f) {
    std::lock_guard<std::mutex> l(m);
    log.push_back(what);
    (f(), ...);
  }
};

std::vector<NordnetSource::List> listsNamed(std::initializer_list<const char *> names) {
  std::vector<NordnetSource::List> out;
  for (const char * name : names)
    for (const NordnetSource::List & list : NordnetSource::defaultLists())
      if (list.name == name) out.push_back(list);
  return out;
}

// Discovery of the lists named, each answered by the fixture given (by the screening list's name).
struct Discovery {
  std::unique_ptr<Store> store = makeMemoryStore();
  std::unique_ptr<NordnetSource> source;
  Discovery(std::initializer_list<const char *> lists, std::map<std::string, std::string> answers) {
    FakeHttp http;
    http.answer = [&](const std::string & url) {
      const auto it = answers.find(nordnet::listNameOfUrl(url));
      return it == answers.end() ? failed(404) : ok(it->second);
    };
    Listener listener;
    source = std::make_unique<NordnetSource>(listsNamed(lists), std::chrono::milliseconds(0));
    source->load(*store, http, listener);
  }
};

// What a recording of a stream holds: its `price` events' data, in order.
std::vector<json> pricesOf(const std::string & recording) {
  sse::Parser p;
  std::vector<json> out;
  for (const sse::Item & i : p.feed(recording))
    if (i.kind == sse::Item::Kind::Event && i.event.type == "price") out.push_back(json::parse(i.event.data));
  return out;
}

std::vector<std::string> pieces(const std::string & text, size_t n) {
  std::vector<std::string> out;
  for (size_t i = 0; i < text.size(); i += n) out.push_back(text.substr(i, n));
  return out;
}

const char * const kHeartbeat = "id:1\nevent:heartbeat\ndata:{\"timeStampUTC\":\"2026-12-06 23:52:12\",\"disconnectNow\":null}\n\n";

EdgeKey indexEdge(const Snapshot & s, const std::string & isin) {
  return {*s.findInstrumentByIsin(isin), *s.findInstrument("pts"), *s.findMarket("XXXX"), *s.findDataset(kMorningstarDataset)};
}
EdgeKey pairEdge(const Snapshot & s, const std::string & base, const std::string & quote) {
  return {*s.findInstrument(base), *s.findInstrument(quote), *s.findMarket("XXXX"), *s.findDataset(kMorningstarDataset)};
}

// The adapter on a scripted server and a recorder, over a store that discovery filled.
struct Rig {
  Discovery found;
  Server server;
  Recorder recorder;
  std::mutex session_lock;
  std::vector<std::string> said;
  nordnet::NordnetStream::Options options;
  std::shared_ptr<nordnet::NordnetStream> adapter;
  // `coalesce`: none by default, so that a message is in the store when it is told; the tests of the flush ask for one.
  Rig(std::initializer_list<const char *> lists, std::map<std::string, std::string> answers, std::chrono::milliseconds coalesce = 0ms) : found(lists, std::move(answers)) {
    options.coalesce = coalesce;
    adapter = std::make_shared<nordnet::NordnetStream>(*found.store, found.source->books(), [this] { return std::make_unique<ScriptedHttp>(server); }, options);
    nordnet::NordnetStream::Hooks hooks;
    hooks.say = [this](const std::string & s) {
      std::lock_guard<std::mutex> l(session_lock);
      said.push_back(s);
    };
    adapter->attach(recorder, hooks);
  }
  ~Rig() { adapter->closeAll(); }
  std::shared_ptr<const Snapshot> snapshot() { return found.store->snapshot(); }
};

}  // namespace

// ---- the channels and discovery -------------------------------------------------------------------------------------------------------------------

TEST(nordnets_stream_offers_the_lists_it_follows_and_a_silence_longer_than_its_heartbeats) {
  Discovery none({}, {});
  nordnet::NordnetStream adapter(*none.store, none.source->books());
  const load::StreamOffer offer = adapter.offer();
  const std::vector<std::string> expected = {"WORLDMAP",  "COMMODITIES",     "FI_INDEX",    "SE_INDEX",    "NO_INDEX",    "DK_INDEX",   "DE_INDEX",
                                             "CURRENCY_GLOBAL", "FI_CURRENCY", "SE_CURRENCY", "NO_CURRENCY", "DK_CURRENCY", "DE_CURRENCY"};
  CHECK(offer.channels == expected);
  // The server's heartbeat comes every 10 seconds, whatever the market does: three missed, and a little, is broken; a quiet market is not.
  CHECK(offer.silence > 30s && offer.silence <= 60s);
  CHECK(offer.backoff_min >= 1s && offer.backoff_max >= 1min);
  CHECK(adapter.connections() == 0);
}

TEST(every_list_the_stream_follows_is_a_list_discovery_reads_and_every_indicator_list_discovery_reads_is_streamed) {
  std::set<std::string> read;
  for (const NordnetSource::List & list : NordnetSource::defaultLists())
    if (list.shape == NordnetSource::List::Shape::Indicators) read.insert(nordnet::listNameOfUrl(list.url));
  std::set<std::string> streamed(std::begin(nordnet::kListChannels), std::end(nordnet::kListChannels));
  CHECK(streamed.size() == 13);
  CHECK(read == streamed);  // a message can only be written for an order book that discovery found; and a list read but not streamed is polled for nothing
  for (const std::string & name : streamed) CHECK(read.count(name) == 1);
}

TEST(the_order_books_of_a_list_discovery_read_are_the_edges_its_channel_carries) {
  Discovery d({"indices-de"}, {{"DE_INDEX", fixture("indicators-de-index.json")}});
  const auto edges = d.source->books()->edgesOf("DE_INDEX");
  CHECK(edges.size() == 7);
  const auto s = d.store->snapshot();
  const EdgeKey dax = indexEdge(*s, "DE0008469008");
  CHECK(std::find(edges.begin(), edges.end(), dax) != edges.end());
  CHECK(d.source->books()->find("dd5ccb41-53bd-4ef8-97ef-364861479aa2") == dax);
  CHECK(!d.source->books()->find("00000000-0000-0000-0000-000000000000"));
  CHECK(d.source->books()->edgesOf("FI_INDEX").empty());  // a list not read carries nothing yet
  CHECK(d.source->books()->onAnyList(dax));
  nordnet::NordnetStream adapter(*d.store, d.source->books());
  CHECK(adapter.carries("DE_INDEX") == edges);
}

TEST(a_currency_pair_another_list_repeated_is_on_this_lists_channel_all_the_same) {
  // The same list answers for the global one and then for Germany's: every pair of the second is a repeat, kept once by discovery.
  Discovery d({"currencies", "currencies-de"}, {{"CURRENCY_GLOBAL", fixture("indicators-de-currency.json")}, {"DE_CURRENCY", fixture("indicators-de-currency.json")}});
  CHECK(d.source->indicators().size() == 8);  // once
  const auto global = d.source->books()->edgesOf("CURRENCY_GLOBAL"), german = d.source->books()->edgesOf("DE_CURRENCY");
  CHECK(global.size() == 8 && german == global);
}

// ---- what a message writes -----------------------------------------------------------------------------------------------------------------------

TEST(a_message_of_a_list_writes_what_a_poll_of_the_same_price_writes) {
  const std::string list = fixture("indicators-de-index.json");
  const std::vector<json> messages = pricesOf(fixture("stream-de-index.txt"));
  CHECK(messages.size() == 7);
  // The poll: the list as the stream's prices say it (each row's price block is the message's data).
  json rows = json::parse(list);
  for (json & row : rows)
    for (const json & m : messages)
      if (m["orderBookId"] == row["orderBookId"]) row["price"] = m;
  Discovery polled({"indices-de"}, {{"DE_INDEX", rows.dump()}});
  // The stream: the list as it was polled before, then the messages.
  Rig rig({"indices-de"}, {{"DE_INDEX", list}});
  rig.server.plan("DE_INDEX", {200, pieces(fixture("stream-de-index.txt"), 211), false});
  rig.adapter->connect("DE_INDEX");
  CHECK(waitFor([&] { return rig.recorder.count("dropped DE_INDEX") == 1; }));  // the recording ends: a drop
  CHECK(rig.recorder.count("opened DE_INDEX") == 1 && rig.recorder.count("message DE_INDEX") == 7 && rig.recorder.count("heartbeat DE_INDEX") == 2);
  const auto a = polled.store->snapshot(), b = rig.snapshot();
  size_t compared = 0;
  for (const char * isin : {"DE0008469008", "DE0008469594", "DE0008467416", "DE0008469016", "DE0009653394", "DE0009653386", "DE0007203275"}) {
    const EdgeKey ea = indexEdge(*a, isin), eb = indexEdge(*b, isin);
    CHECK(a->quote(ea) && b->quote(eb) && *a->quote(ea) == *b->quote(eb));  // the last price and the time of it
    CHECK(a->ranges(ea) == b->ranges(eb));                                   // the day's high and low
    CHECK(a->changes(ea) == b->changes(eb) && !b->changes(eb).says());       // none says a change: the lists give none
    CHECK(b->listing(eb) == a->listing(ea));                                 // and the listing is as discovery made it
    compared++;
  }
  CHECK(compared == 7);
  // The DAX, in the words of the message.
  const auto dax = b->quote(indexEdge(*b, "DE0008469008"));
  CHECK(dax && dax->last == 25917.05 && dax->time == 1796403000);
  CHECK(b->ranges(indexEdge(*b, "DE0008469008")).high[static_cast<size_t>(Period::Day)] == 25996.25);
  CHECK(b->ranges(indexEdge(*b, "DE0008469008")).low[static_cast<size_t>(Period::Day)] == 25683.29);
}

TEST(a_message_is_a_price_the_poll_would_have_written_when_it_has_no_range_or_no_time) {
  const std::string book = "dd5ccb41-53bd-4ef8-97ef-364861479aa2";
  Rig rig({"indices-de"}, {{"DE_INDEX", fixture("indicators-de-index.json")}});
  const auto edge = indexEdge(*rig.snapshot(), "DE0008469008");
  const auto data = [&](const std::string & body) { return "id:1\nevent:price\ndata:" + body + "\n\n"; };
  rig.server.plan("DE_INDEX", {200, {data("{\"accessType\":\"DELAYED\",\"last\":26000.5,\"orderBookId\":\"" + book + "\",\"priceSource\":\"MORNINGSTAR\",\"timestamp\":1796500000000}"),
                                      data("{\"accessType\":\"DELAYED\",\"last\":1.0,\"orderBookId\":\"" + book + "\",\"priceSource\":\"MORNINGSTAR\"}"),
                                      data("{\"accessType\":\"DELAYED\",\"high\":9,\"low\":1,\"orderBookId\":\"" + book + "\",\"priceSource\":\"MORNINGSTAR\",\"timestamp\":1796500001000}")},
                               true});
  rig.adapter->connect("DE_INDEX");
  CHECK(waitFor([&] { return rig.recorder.count("message DE_INDEX") + rig.recorder.count("heartbeat DE_INDEX") == 3; }));
  CHECK(rig.recorder.count("message DE_INDEX") == 1 && rig.recorder.count("heartbeat DE_INDEX") == 2);  // a price with no time, or with no last price, says nothing
  const auto s = rig.snapshot();
  CHECK(s->quote(edge)->last == 26000.5 && s->quote(edge)->time == 1796500000);
  // A price with a last price and no range leaves the range there is (as a poll's setRanges does): the day's high and low of the list's row stand.
  CHECK(s->ranges(edge).high[static_cast<size_t>(Period::Day)] == 25996.25);
}

TEST(a_message_for_an_order_book_discovery_did_not_find_is_ignored_and_is_a_sign_of_life) {
  Rig rig({"indices-de"}, {{"DE_INDEX", fixture("indicators-de-index.json")}});
  const std::string unknown = "id:1\nevent:price\ndata:{\"accessType\":\"REALTIME\",\"last\":5.0,\"orderBookId\":\"11111111-2222-3333-4444-555555555555\",\"priceSource\":\"MORNINGSTAR\",\"timestamp\":1796500000000}\n\n";
  const std::string garbage = "id:2\nevent:price\ndata:{not json\n\nid:3\nevent:price\ndata:[1,2]\n\nid:4\nevent:whatever\ndata:x\n\n:keep-alive\n\n";
  rig.server.plan("DE_INDEX", {200, {unknown, garbage}, true});
  const size_t quotes = rig.snapshot()->quoteRowCount();
  rig.adapter->connect("DE_INDEX");
  CHECK(waitFor([&] { return rig.recorder.count("heartbeat DE_INDEX") == 5; }));  // the unknown book, two bad events, an unknown kind and a comment
  CHECK(rig.recorder.count("message DE_INDEX") == 0 && rig.recorder.count("dropped DE_INDEX") == 0);
  CHECK(rig.snapshot()->quoteRowCount() == quotes);
}

TEST(a_message_of_a_currency_list_is_written_under_its_own_pair_and_no_other) {
  const std::string recording = fixture("stream-de-currency.txt");
  // The list as it stood before the recording (the fixture was fetched after it, and the newest price says: an older message is left out, as it should be).
  json list = json::parse(fixture("indicators-de-currency.json"));
  for (json & row : list) row["price"]["timestamp"] = 1796000000000;
  Rig rig({"currencies-de"}, {{"DE_CURRENCY", list.dump()}});
  std::map<std::string, std::string> pairOfBook;  // "EUR/USD"
  for (const json & row : list) pairOfBook[row["orderBookId"]] = row["name"];
  CHECK(pairOfBook.size() == 8);
  rig.server.plan("DE_CURRENCY", {200, pieces(recording, 500), false});
  rig.adapter->connect("DE_CURRENCY");
  CHECK(waitFor([&] { return rig.recorder.count("dropped DE_CURRENCY") == 1; }));
  const auto prices = pricesOf(recording);
  CHECK(prices.size() > 8 && rig.recorder.count("message DE_CURRENCY") == prices.size() && rig.recorder.count("heartbeat DE_CURRENCY") == 1);
  const auto after = rig.snapshot();
  std::map<std::string, json> last;  // the last message of each book
  for (const json & m : prices) last[m["orderBookId"]] = m;
  CHECK(last.size() == 8);
  std::set<EdgeKey> told;
  for (const auto & [book, name] : pairOfBook) {
    const size_t slash = name.find('/');
    const EdgeKey edge = pairEdge(*after, name.substr(0, slash), name.substr(slash + 1));
    told.insert(edge);
    CHECK(after->quote(edge) && after->quote(edge)->last == last[book]["last"].get<double>());
    CHECK(after->quote(edge)->time == last[book]["timestamp"].get<int64_t>() / 1000);
    CHECK(after->listing(edge)->orderBook == book && after->listing(edge)->name == name);  // the edge discovery made of the book
  }
  CHECK(told.size() == 8);  // eight pairs, eight edges: no message went to another's
  // The edge a message was told under is the pair's, by its book.
  for (const auto & [channel, edge] : rig.recorder.messages) {
    CHECK(channel == "DE_CURRENCY" && told.count(edge) == 1);
  }
  // Nothing was written under the same pair turned round.
  CHECK(!after->quote(pairEdge(*after, "USD", "EUR")));
}

TEST(the_timeliness_a_dataset_says_keeps_a_delayed_price_out_of_a_realtime_one) {
  const std::string recording = fixture("stream-de-index.txt");  // delayed indices of Morningstar
  for (const char * said : {"", "delayed", "realtime"}) {
    Rig rig({"indices-de"}, {{"DE_INDEX", fixture("indicators-de-index.json")}});
    const DatasetId morningstar = *rig.snapshot()->findDataset(kMorningstarDataset);
    if (*said) rig.found.store->setAttribute(NodeRef(morningstar), {predicate::timeliness, said});
    // The last prices the poll left, to see what changes.
    const EdgeKey dax = indexEdge(*rig.snapshot(), "DE0008469008");
    const Quote polled = *rig.snapshot()->quote(dax);
    json moved = json::parse(pricesOf(recording)[1].dump());
    moved["last"] = 25999.0;
    moved["timestamp"] = 1796500000000;
    rig.server.plan("DE_INDEX", {200, {"id:1\nevent:price\ndata:" + moved.dump() + "\n\n"}, true});
    rig.adapter->connect("DE_INDEX");
    CHECK(waitFor([&] { return rig.recorder.count("message DE_INDEX") + rig.recorder.count("heartbeat DE_INDEX") == 1; }));
    CHECK(moved["orderBookId"] == "dd5ccb41-53bd-4ef8-97ef-364861479aa2" && moved["accessType"] == "DELAYED");
    const bool written = rig.recorder.count("message DE_INDEX") == 1;
    CHECK(written == (std::string(said) != "realtime"));  // a delayed price is not a realtime dataset's: ignored, and still a sign of life
    CHECK(rig.snapshot()->quote(dax)->last == (written ? 25999.0 : polled.last));
  }
}

TEST(a_realtime_price_goes_to_a_realtime_dataset) {
  Rig rig({"currencies-de"}, {{"DE_CURRENCY", fixture("indicators-de-currency.json")}});
  rig.found.store->setAttribute(NodeRef(*rig.snapshot()->findDataset(kMorningstarDataset)), {predicate::timeliness, "realtime"});
  rig.server.plan("DE_CURRENCY", {200, {fixture("stream-de-currency.txt")}, false});
  rig.adapter->connect("DE_CURRENCY");
  CHECK(waitFor([&] { return rig.recorder.count("dropped DE_CURRENCY") == 1; }));
  CHECK(rig.recorder.count("message DE_CURRENCY") > 8);
}

// ---- the connection -------------------------------------------------------------------------------------------------------------------------------

TEST(a_connection_asks_for_an_event_stream_of_its_list_as_a_browser_on_nordnets_site_does) {
  Rig rig({"indices-de"}, {{"DE_INDEX", fixture("indicators-de-index.json")}});
  rig.server.plan("DE_INDEX", {200, {kHeartbeat}, true});
  rig.adapter->connect("DE_INDEX");
  CHECK(waitFor([&] { return rig.recorder.count("opened DE_INDEX") == 1; }));
  CHECK(rig.server.urls.size() == 1 && rig.server.urls[0] == "https://api.prod.nntech.io/market-data/v1/indicator/streaming/sse/list/DE_INDEX");
  const auto has = [&](const std::string & name, const std::string & value) {
    for (const auto & [n, v] : rig.server.headers[0])
      if (n == name && v == value) return true;
    return false;
  };
  CHECK(has("Accept", "text/event-stream") && has("Origin", "https://www.nordnet.fi") && has("Accept-Encoding", "identity") && has("Cache-Control", "no-cache"));
  CHECK(rig.adapter->connections() == 1);
}

TEST(a_connection_that_ends_is_dropped_once_and_one_that_is_refused_never_opened) {
  Rig rig({"indices-de"}, {{"DE_INDEX", fixture("indicators-de-index.json")}});
  rig.server.plan("DE_INDEX", {403, {}, false});
  rig.adapter->connect("DE_INDEX");
  CHECK(waitFor([&] { return rig.recorder.count("dropped DE_INDEX") == 1; }));
  CHECK(rig.recorder.count("opened DE_INDEX") == 0 && rig.recorder.count("message DE_INDEX") == 0);
  CHECK(waitFor([&] { return rig.adapter->connections() == 0; }));
  {
    std::lock_guard<std::mutex> l(rig.session_lock);
    CHECK(rig.said.size() == 1 && rig.said[0].find("HTTP 403") != std::string::npos && rig.said[0].find("DE_INDEX") != std::string::npos);
  }
  // The same channel again, as the session does after its back-off: a new connection, which ends after its chunks.
  rig.server.plan("DE_INDEX", {200, {fixture("stream-de-index.txt")}, false});
  rig.adapter->connect("DE_INDEX");
  CHECK(waitFor([&] { return rig.recorder.count("dropped DE_INDEX") == 2; }));
  CHECK(rig.recorder.count("opened DE_INDEX") == 1 && rig.recorder.count("message DE_INDEX") == 7);
  std::this_thread::sleep_for(20ms);
  CHECK(rig.recorder.count("dropped DE_INDEX") == 2);  // once for each
  // No answer at all (the connection could not be made).
  rig.adapter->connect("DE_INDEX");
  CHECK(waitFor([&] { return rig.recorder.count("dropped DE_INDEX") == 3; }));
}

TEST(a_disconnect_ends_a_held_connection_and_nothing_more_is_said_of_it) {
  Rig rig({"indices-de"}, {{"DE_INDEX", fixture("indicators-de-index.json")}});
  rig.server.plan("DE_INDEX", {200, {kHeartbeat}, true});
  rig.adapter->connect("DE_INDEX");
  CHECK(waitFor([&] { return rig.recorder.count("heartbeat DE_INDEX") == 1; }));
  rig.adapter->disconnect("DE_INDEX");
  CHECK(rig.adapter->connections() == 0);
  rig.server.push("DE_INDEX", kHeartbeat);  // too late: nobody listens
  std::this_thread::sleep_for(50ms);
  CHECK(rig.recorder.count("heartbeat DE_INDEX") == 1 && rig.recorder.count("dropped DE_INDEX") == 0);
  rig.adapter->disconnect("DE_INDEX");  // said again, or of a channel never connected: nothing
  rig.adapter->disconnect("WORLDMAP");
}

TEST(a_server_that_says_disconnect_now_is_left_and_a_heartbeat_that_says_not_is_one) {
  Rig rig({"indices-de"}, {{"DE_INDEX", fixture("indicators-de-index.json")}});
  const std::string go = "id:2\nevent:heartbeat\ndata:{\"timeStampUTC\":\"2026-12-06 23:52:22\",\"disconnectNow\":true}\n\n";
  const std::string stay = "id:1\nevent:heartbeat\ndata:{\"timeStampUTC\":\"2026-12-06 23:52:12\",\"disconnectNow\":false}\n\n";
  rig.server.plan("DE_INDEX", {200, {kHeartbeat, stay, go, kHeartbeat}, true});
  rig.adapter->connect("DE_INDEX");
  CHECK(waitFor([&] { return rig.recorder.count("dropped DE_INDEX") == 1; }));
  CHECK(rig.recorder.count("heartbeat DE_INDEX") == 2);  // the two before it; none for it, and nothing after
}

TEST(each_list_has_its_own_connection_and_thread) {
  Rig rig({}, {});
  for (const char * name : nordnet::kListChannels) {
    rig.server.plan(name, {200, {kHeartbeat}, true});
    rig.adapter->connect(name);
  }
  CHECK(waitFor([&] { return rig.recorder.all().size() == 26; }));  // opened and a heartbeat, 13 times
  CHECK(rig.adapter->connections() == 13);
  for (const char * name : nordnet::kListChannels) CHECK(rig.server.connections(name) == 1);
  rig.adapter->closeAll();
  CHECK(rig.adapter->connections() == 0);
  rig.adapter->closeAll();  // said again
}

// ---- the stream of one instrument -----------------------------------------------------------------------------------------------------------------

namespace {

// Ten shares of Nordnet's, each with an order book; an eleventh with none; one of another dataset; and the DAX, which a list carries.
struct Shares {
  std::vector<EdgeKey> edges;  // book-0 ... book-9
  EdgeKey no_book, other_dataset;
  Shares(Store & store) {
    store.batch([&](Batch & b) {
      const DatasetId nordnet = b.addDataset(kNordnetDataset, "Nordnet"), yahoo = b.addDataset(kYahooDataset, "Yahoo");
      const MarketId market = b.addMarket("XHEL", "Nasdaq Helsinki");
      const InstrumentId eur = currencyNode(b, "EUR");
      for (int i = 0; i < 12; i++) {
        const InstrumentId base = b.addInstrument("", "Share " + std::to_string(i), InstrumentKind::Company, testIsin(i + 1), "ESH");
        const EdgeKey edge{base, eur, market, i == 11 ? yahoo : nordnet};
        b.setQuote(edge, {10.0 + i, kUndefined, kUndefined, 1796000000});
        b.setListing({edge, "S" + std::to_string(i), "", i == 10 ? "" : "book-" + std::to_string(i), "ESH", "Share " + std::to_string(i)});
        if (i < 10) edges.push_back(edge);
        else if (i == 10) no_book = edge;
        else other_dataset = edge;
      }
    });
  }
};

}  // namespace

TEST(the_few_instruments_looked_at_that_no_list_carries_get_a_stream_each_up_to_a_ceiling) {
  Rig rig({"indices-de"}, {{"DE_INDEX", fixture("indicators-de-index.json")}});
  Shares shares(*rig.found.store);
  const EdgeKey dax = indexEdge(*rig.snapshot(), "DE0008469008");
  std::vector<EdgeKey> looked_at = {dax, shares.no_book, shares.other_dataset};
  looked_at.insert(looked_at.end(), shares.edges.begin(), shares.edges.end());
  CHECK(nordnet::NordnetStream::kMaxInstrumentChannels >= 5 && nordnet::NordnetStream::kMaxInstrumentChannels <= 10);
  const auto channels = rig.adapter->instrumentChannelsFor(looked_at);
  CHECK(channels.size() == nordnet::NordnetStream::kMaxInstrumentChannels);
  for (size_t i = 0; i < channels.size(); i++) {
    CHECK(channels[i] == "returns:book-" + std::to_string(i));  // not the DAX (a list's), not the ones with no book or of another dataset; in the order given
    CHECK(nordnet::NordnetStream::isInstrumentChannel(channels[i]));
    CHECK(rig.adapter->carries(channels[i]) == std::vector<EdgeKey>{shares.edges[i]});
  }
  CHECK(!nordnet::NordnetStream::isInstrumentChannel("DE_INDEX"));
  // What is looked at changes: the channels are the new ones, and the old ones carry nothing.
  const auto next = rig.adapter->instrumentChannelsFor({shares.edges[9]});
  CHECK(next == std::vector<std::string>{"returns:book-9"} && rig.adapter->carries("returns:book-0").empty());
  CHECK(rig.adapter->instrumentChannelsFor({}).empty());
  // A ceiling of its own, if the options say.
  nordnet::NordnetStream::Options two;
  two.max_instrument_channels = 2;
  nordnet::NordnetStream limited(*rig.found.store, rig.found.source->books(), [&] { return std::make_unique<ScriptedHttp>(rig.server); }, two);
  CHECK(limited.instrumentChannelsFor(shares.edges).size() == 2);
}

TEST(scrolling_past_slowly_cancelling_streams_only_opens_the_latest_rows) {
  Rig rig({"indices-de"}, {{"DE_INDEX", fixture("indicators-de-index.json")}});
  Shares shares(*rig.found.store);
  auto & server = rig.server;
  const auto initial = rig.adapter->instrumentChannelsFor(shares.edges);
  for (size_t i = 0; i < initial.size(); ++i) {
    server.plan("book-" + std::to_string(i), {200, {}, true});
    rig.adapter->connect(initial[i]);
  }
  CHECK(waitFor([&] {
    std::lock_guard<std::mutex> l(server.m);
    return server.urls.size() == initial.size();
  }));
  server.delay_cancel = true;
  for (const auto & channel : initial) rig.adapter->disconnect(channel);
  const int limit = static_cast<int>(initial.size());
  CHECK(waitFor([&] { return server.cancelling == limit; }));

  for (size_t i = 0; i < 200; ++i) {
    const auto channel = rig.adapter->instrumentChannelsFor({shares.edges[7 + i % 2]}).at(0);
    rig.adapter->connect(channel);
    rig.adapter->disconnect(channel);
  }
  server.plan("book-9", {200, {}, true});
  rig.adapter->connect(rig.adapter->instrumentChannelsFor({shares.edges[9]}).at(0));
  CHECK(server.clients == limit);
  CHECK(rig.adapter->connections() == 0);

  // The lists still have their own capacity.
  server.plan("DE_INDEX", {200, {}, true});
  rig.adapter->connect("DE_INDEX");
  CHECK(waitFor([&] { return server.connections("DE_INDEX") == 1; }));
  CHECK(server.clients == limit + 1);
  server.delay_cancel = false;
  CHECK(waitFor([&] { return server.connections("book-9") == 1 && server.clients == 2; }));
  CHECK(server.connections("book-7") == 0 && server.connections("book-8") == 0);
  rig.adapter->closeAll();
  CHECK(server.clients == 0);
}

TEST(the_returns_of_one_instrument_are_its_changes_and_the_days_range_and_no_price) {
  Rig rig({"indices-de"}, {{"DE_INDEX", fixture("indicators-de-index.json")}});
  Shares shares(*rig.found.store);
  const std::string book = "b5dd0c9b-2f7c-4a2b-9a19-a3b17abe7ec1";
  rig.found.store->batch([&](Batch & b) { b.setListing({shares.edges[0], "S0", "", book, "ESH", "Share 0"}); });
  const auto channels = rig.adapter->instrumentChannelsFor({shares.edges[0]});
  CHECK(channels == std::vector<std::string>{"returns:" + book});
  const Quote before = *rig.snapshot()->quote(shares.edges[0]);
  rig.server.plan(book, {200, pieces(fixture("stream-returns-all.txt"), 97), false});
  rig.adapter->connect(channels[0]);
  CHECK(waitFor([&] { return rig.recorder.count("dropped " + channels[0]) == 1; }));
  CHECK(rig.server.urls.size() == 1 && rig.server.urls[0] == "https://api.prod.nntech.io/market-data/v1/streaming/returns/" + book);  // all the periods, no query
  CHECK(rig.recorder.count("opened " + channels[0]) == 1 && rig.recorder.count("message " + channels[0]) == 1 && rig.recorder.count("heartbeat " + channels[0]) == 3);
  CHECK(rig.recorder.messages.size() == 1 && rig.recorder.messages[0].second == shares.edges[0]);
  const auto s = rig.snapshot();
  const Changes c = s->changes(shares.edges[0]);
  const auto at = [](Period p) { return static_cast<size_t>(p); };
  // Nordnet's names against ours: DAY_1 WEEK_1 MONTH_1 MONTH_3 YEAR_1 YEAR_3 YEAR_10, in per cent as the lists' yield_* are.
  CHECK(c.pct[at(Period::Day)] == -0.03 && c.pct[at(Period::Week)] == 0.7 && c.pct[at(Period::Month)] == -0.66 && c.pct[at(Period::Quarter)] == -6.72);
  CHECK(c.pct[at(Period::Year)] == 6.56 && c.pct[at(Period::Year3)] == 53.9 && c.pct[at(Period::Year10)] == 150.4);
  // Day's high and low, as the lists' price block says them; none of the other periods' (the bars say those).
  const Ranges r = s->ranges(shares.edges[0]);
  CHECK(r.high[at(Period::Day)] == 807.17 && r.low[at(Period::Day)] == 807.05);
  CHECK(!isDefined(r.high[at(Period::Year)]) && !isDefined(r.low[at(Period::Quarter)]));
  // No price: the returns do not say the last price at a time of its own.
  CHECK(*s->quote(shares.edges[0]) == before);
}

TEST(the_names_of_nordnets_periods_are_ours_where_they_are_and_none_where_they_are_not) {
  using nordnet::periodOfReturnsName;
  CHECK(periodOfReturnsName("DAY_1") == static_cast<size_t>(Period::Day) && periodOfReturnsName("WEEK_1") == static_cast<size_t>(Period::Week));
  CHECK(periodOfReturnsName("MONTH_1") == static_cast<size_t>(Period::Month) && periodOfReturnsName("MONTH_3") == static_cast<size_t>(Period::Quarter));
  CHECK(periodOfReturnsName("YEAR_1") == static_cast<size_t>(Period::Year) && periodOfReturnsName("YEAR_3") == static_cast<size_t>(Period::Year3));
  CHECK(periodOfReturnsName("YEAR_10") == static_cast<size_t>(Period::Year10));
  for (const char * none : {"MONTH_6", "YTD", "YEAR_5", "ALL", "", "year_1", "1Y"}) CHECK(!periodOfReturnsName(none));
}

TEST(a_returns_event_of_only_a_period_that_has_no_match_or_of_another_book_writes_nothing) {
  Rig rig({"indices-de"}, {{"DE_INDEX", fixture("indicators-de-index.json")}});
  Shares shares(*rig.found.store);
  const std::string book = "b5dd0c9b-2f7c-4a2b-9a19-a3b17abe7ec1";
  rig.found.store->batch([&](Batch & b) { b.setListing({shares.edges[0], "S0", "", book, "ESH", "Share 0"}); });
  const auto channel = rig.adapter->instrumentChannelsFor({shares.edges[0]})[0];
  // The YTD recording says only YTD (and a heartbeat now and then): none of it is a period of ours.
  const std::string other = "id:9\nevent:returns\ndata:{\"timestamp\":1,\"orderBookId\":\"other\",\"rows\":[{\"development\":5.0,\"period\":\"DAY_1\",\"high\":2,\"low\":1}]}\n\n";
  rig.server.plan(book, {200, {fixture("stream-returns-ytd.txt"), other}, false});
  rig.adapter->connect(channel);
  CHECK(waitFor([&] { return rig.recorder.count("dropped " + channel) == 1; }));
  CHECK(rig.recorder.count("message " + channel) == 0 && rig.recorder.count("heartbeat " + channel) == 7);  // 3 returns, 3 heartbeats, the other book's
  CHECK(!rig.snapshot()->changes(shares.edges[0]).says() && !rig.snapshot()->ranges(shares.edges[0]).says());
}

TEST(a_channel_of_one_instrument_that_was_not_chosen_has_no_order_book_and_is_dropped) {
  Rig rig({"indices-de"}, {{"DE_INDEX", fixture("indicators-de-index.json")}});
  rig.adapter->connect("returns:unknown");
  CHECK(waitFor([&] { return rig.recorder.count("dropped returns:unknown") == 1; }));
  CHECK(rig.server.urls.empty());
}

// ---- the adapter and the session ------------------------------------------------------------------------------------------------------------------

TEST(a_session_follows_the_lists_falls_back_to_polling_when_one_goes_quiet_and_closes_its_gap_when_it_is_back) {
  struct Time {
    int64_t ms = 1'000'000;
    load::Clock clock() {
      return {[this] { return ms; }, [this] { return ms; }};
    }
  } time;
  Rig rig({"indices-de"}, {{"DE_INDEX", fixture("indicators-de-index.json")}});
  const std::string recording = fixture("stream-de-index.txt");
  // The first connection of DE_INDEX says its snapshot and then nothing (its heartbeats stop); the second says it again. The other lists only beat.
  rig.server.plan("DE_INDEX", {200, pieces(recording, 300), true});
  rig.server.plan("DE_INDEX", {200, pieces(recording, 300), true});
  for (const char * name : nordnet::kListChannels)
    if (std::string(name) != "DE_INDEX") rig.server.plan(name, {200, {kHeartbeat}, true});
  const auto others = [&](const std::function<void(const std::string &)> & f) {
    for (const char * name : nordnet::kListChannels)
      if (std::string(name) != "DE_INDEX") f(name);
  };

  // Every list but DE_INDEX has said its `n`th heartbeat (a tick before the last has been heard would find a list silent that was not).
  const auto heardAll = [&](size_t n) {
    return waitFor([&] {
      for (const char * name : nordnet::kListChannels)
        if (std::string(name) != "DE_INDEX" && rig.recorder.count(std::string("heartbeat ") + name) != n) return false;
      return true;
    });
  };
  std::vector<EdgeKey> expired;
  const std::shared_ptr<nordnet::NordnetStream> adapter = rig.adapter;
  load::StreamSession session(adapter, time.clock(), [&](const std::vector<EdgeKey> & e) { expired.insert(expired.end(), e.begin(), e.end()); });
  rig.recorder.next = &session.events();  // the recorder tells what it hears to the session, too
  nordnet::NordnetStream::Hooks hooks;
  hooks.lock = &rig.session_lock;
  adapter->attach(rig.recorder, hooks);

  const auto locked = [&](const std::function<void()> & f) {
    std::lock_guard<std::mutex> l(rig.session_lock);
    f();
  };
  const EdgeKey dax = indexEdge(*rig.snapshot(), "DE0008469008");

  locked([&] { session.follow(true); });
  locked([&] { session.tick(); });
  CHECK(waitFor([&] { return adapter->connections() == 13; }));
  CHECK(heardAll(1));  // every list is connected and has said its first: a push to a connection not yet there would be lost
  CHECK(waitFor([&] { return rig.recorder.count("opened DE_INDEX") == 1 && rig.recorder.count("message DE_INDEX") == 7 && rig.recorder.count("heartbeat WORLDMAP") == 1; }));
  locked([&] { session.tick(); });  // asks what the channels carry
  locked([&] {
    CHECK(session.streams().healthy("DE_INDEX") && session.streams().healthy("WORLDMAP"));
    CHECK(!session.shouldPoll(dax));  // a healthy channel carries it: not polled
    CHECK(session.takePollNow().empty() && expired.empty());
  });

  // Twenty seconds on, the other lists beat once more; DE_INDEX says nothing (a quiet market sends heartbeats: this one has stopped).
  locked([&] { time.ms += 20'000; });
  others([&](const std::string & name) { rig.server.push(name, kHeartbeat); });
  CHECK(heardAll(2));  // every other list, or the one not heard by the tick below would be taken for silent
  locked([&] { session.tick(); });
  locked([&] { CHECK(session.streams().healthy("DE_INDEX")); });  // 20 s is not yet 35

  locked([&] { time.ms += 16'000; });
  locked([&] { session.tick(); });
  locked([&] {
    CHECK(!session.streams().healthy("DE_INDEX") && session.streams().healthy("WORLDMAP"));
    CHECK(session.shouldPoll(dax));  // broken: polled again
    CHECK(session.takePollNow().size() == 7);  // at once, every edge it carried
  });
  CHECK(waitFor([&] { return adapter->connections() == 12; }));  // the quiet connection was closed
  CHECK(waitFor([&] { return rig.server.connections("DE_INDEX") == 1; }));

  // After its back-off the session connects it again; the server says the snapshot again, and the gap of what it carried is to be closed.
  locked([&] { time.ms += 1'100; });
  others([&](const std::string & name) { rig.server.push(name, kHeartbeat); });
  CHECK(heardAll(3));
  locked([&] { session.tick(); });
  CHECK(waitFor([&] { return rig.recorder.count("opened DE_INDEX") == 2 && rig.recorder.count("message DE_INDEX") == 14; }));
  locked([&] { session.tick(); });
  locked([&] {
    CHECK(session.streams().healthy("DE_INDEX") && !session.shouldPoll(dax));
    CHECK(expired.size() == 7 && std::find(expired.begin(), expired.end(), dax) != expired.end());
  });
  CHECK(waitFor([&] { return adapter->connections() == 13 && rig.server.connections("DE_INDEX") == 2; }));

  // The program ends: the stream stops following, and then the adapter's threads go before the session does.
  locked([&] { session.follow(false); });
  locked([&] { session.tick(); });
  CHECK(adapter->connections() == 0);
  adapter->closeAll();
}

TEST(a_connection_made_before_the_events_are_attached_waits_for_them_and_one_closed_meanwhile_never_opens) {
  Discovery found({"indices-de"}, {{"DE_INDEX", fixture("indicators-de-index.json")}});
  Server server;
  server.plan("DE_INDEX", {200, pieces(fixture("stream-de-index.txt"), 300), true});
  server.plan("WORLDMAP", {200, {kHeartbeat}, true});
  Recorder recorder;
  nordnet::NordnetStream adapter(*found.store, found.source->books(), [&] { return std::make_unique<ScriptedHttp>(server); }, nordnet::NordnetStream::Options());
  adapter.connect("DE_INDEX");  // as `followStreams` does, before the owner has the events to give
  adapter.connect("WORLDMAP");
  adapter.disconnect("WORLDMAP");
  std::this_thread::sleep_for(50ms);
  CHECK(server.connections("DE_INDEX") == 0 && server.connections("WORLDMAP") == 0);  // nothing was opened that nobody could hear
  adapter.attach(recorder);
  CHECK(waitFor([&] { return recorder.count("opened DE_INDEX") == 1 && recorder.count("message DE_INDEX") == 7; }));
  CHECK(server.connections("WORLDMAP") == 0 && recorder.count("opened WORLDMAP") == 0 && recorder.count("dropped WORLDMAP") == 0);
  adapter.closeAll();
}

TEST(coalesced_messages_of_every_connection_are_written_together_and_are_what_one_by_one_writes) {
  const std::string list = fixture("indicators-de-index.json");
  const std::string recording = fixture("stream-de-index.txt");
  // One by one, as the earlier tests have it.
  Rig direct({"indices-de"}, {{"DE_INDEX", list}});
  direct.server.plan("DE_INDEX", {200, pieces(recording, 211), false});
  direct.adapter->connect("DE_INDEX");
  CHECK(waitFor([&] { return direct.recorder.count("dropped DE_INDEX") == 1; }));
  // Coalesced: the same messages, told as before, written at the flush.
  Rig rig({"indices-de"}, {{"DE_INDEX", list}}, 150ms);
  const uint64_t before = rig.snapshot()->version();
  rig.server.plan("DE_INDEX", {200, pieces(recording, 211), false});
  rig.adapter->connect("DE_INDEX");
  CHECK(waitFor([&] { return rig.recorder.count("dropped DE_INDEX") == 1; }));
  CHECK(rig.recorder.count("message DE_INDEX") == 7 && rig.recorder.count("heartbeat DE_INDEX") == 2);  // told as it arrived
  rig.adapter->closeAll();  // what was said is written before it returns
  const auto a = direct.snapshot(), b = rig.snapshot();
  size_t compared = 0;
  for (const char * isin : {"DE0008469008", "DE0008469594", "DE0008467416", "DE0008469016", "DE0009653394", "DE0009653386", "DE0007203275"}) {
    const EdgeKey ea = indexEdge(*a, isin), eb = indexEdge(*b, isin);
    CHECK(a->quote(ea) && b->quote(eb) && *a->quote(ea) == *b->quote(eb));
    CHECK(a->ranges(ea) == b->ranges(eb));
    compared++;
  }
  CHECK(compared == 7);
  // Seven messages in a few milliseconds of recording: a publication or two, not seven.
  CHECK(rig.snapshot()->version() - before <= 3);
}

TEST(a_coalesced_message_is_in_the_store_within_the_interval_without_another_to_push_it) {
  Rig rig({"indices-de"}, {{"DE_INDEX", fixture("indicators-de-index.json")}}, 100ms);
  rig.server.plan("DE_INDEX", {200, pieces(fixture("stream-de-index.txt"), 5000), true});  // says its snapshot and goes quiet, still open
  rig.adapter->connect("DE_INDEX");
  CHECK(waitFor([&] { return rig.recorder.count("message DE_INDEX") == 7; }));
  const EdgeKey dax = indexEdge(*rig.snapshot(), "DE0008469008");
  CHECK(waitFor([&] { const auto q = rig.snapshot()->quote(dax); return q && q->last == 25917.05; }));
  rig.adapter->closeAll();
}

TEST(the_adapter_says_the_store_changed_after_it_wrote_prices_flushed_or_chunk_by_chunk_and_not_for_a_heartbeat) {
  for (const auto coalesce : {0ms, 100ms}) {
    Discovery found({"indices-de"}, {{"DE_INDEX", fixture("indicators-de-index.json")}});
    Server server;
    server.plan("DE_INDEX", {200, pieces(fixture("stream-de-index.txt"), 5000), true});
    server.plan("WORLDMAP", {200, {kHeartbeat}, true});
    Recorder recorder;
    nordnet::NordnetStream::Options options;
    options.coalesce = coalesce;
    nordnet::NordnetStream adapter(*found.store, found.source->books(), [&] { return std::make_unique<ScriptedHttp>(server); }, options);
    std::atomic<int> changed{0};
    nordnet::NordnetStream::Hooks hooks;
    hooks.changed = [&] { changed++; };
    adapter.attach(recorder, hooks);
    adapter.connect("WORLDMAP");  // a heartbeat only
    CHECK(waitFor([&] { return recorder.count("heartbeat WORLDMAP") == 1; }));
    std::this_thread::sleep_for(250ms);
    CHECK(changed == 0);
    adapter.connect("DE_INDEX");  // its snapshot: seven prices in one chunk
    CHECK(waitFor([&] { return changed >= 1; }));
    const EdgeKey dax = indexEdge(*found.store->snapshot(), "DE0008469008");
    CHECK(found.store->snapshot()->quote(dax) && found.store->snapshot()->quote(dax)->last == 25917.05);  // it is in the store when it is told
    adapter.closeAll();
  }
}
