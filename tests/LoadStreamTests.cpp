#include "HistoryWorld.h"
#include "load/Stream.h"

#include <set>

// Streams (load/Stream.h): a scripted adapter that connects, speaks, goes silent and drops when the test says, and a clock only the test moves.
using namespace history_test;
using namespace load;
using Millis = std::chrono::milliseconds;

namespace {

struct Time {
  int64_t ms = 1'000'000;
  Clock clock() {
    return {[this] { return ms; }, [this] { return ms; }};
  }
};

struct Scripted : StreamAdapter {
  size_t max = 3;
  Millis silence{30000};
  std::function<bool(const EdgeKey &)> serves;
  std::vector<std::string> log;  // what the session did to it
  std::set<EdgeKey> subscribed;
  StreamOffer offer() const override {
    StreamOffer o;
    o.max_edges = max;
    o.silence = silence;
    o.serves = serves;
    return o;
  }
  void connect() override { log.push_back("connect"); }
  void disconnect() override {
    log.push_back("disconnect");
    subscribed.clear();
  }
  void subscribe(const std::vector<EdgeKey> & e) override {
    log.push_back("subscribe " + std::to_string(e.size()));
    subscribed.insert(e.begin(), e.end());
  }
  void unsubscribe(const std::vector<EdgeKey> & e) override {
    log.push_back("unsubscribe " + std::to_string(e.size()));
    for (const EdgeKey & k : e) subscribed.erase(k);
  }
};

struct Rig {
  World w;
  Time time;
  std::shared_ptr<Scripted> adapter = std::make_shared<Scripted>();
  std::vector<EdgeKey> expired;
  std::unique_ptr<StreamSession> session;
  std::vector<EdgeKey> edges;
  explicit Rig(size_t count = 5) {
    for (size_t i = 0; i < count; i++) edges.push_back(w.edge(InstrumentKind::Company, "", false));
  }
  StreamSession & make() {
    session = std::make_unique<StreamSession>(adapter, time.clock(), [this](const std::vector<EdgeKey> & e) { expired.insert(expired.end(), e.begin(), e.end()); });
    return *session;
  }
  // The stream is up and says one thing.
  void connectAndSpeak() {
    session->tick();
    session->events().opened();
    session->tick();
    session->events().message(edges[0]);
  }
};

}  // namespace

TEST(stream_connects_when_edges_are_wanted_and_subscribes_the_most_wanted_up_to_its_limit) {
  Rig r;
  StreamSession & s = r.make();
  s.tick();
  CHECK(r.adapter->log.empty());  // nothing wanted
  s.want(r.edges);
  s.tick();
  CHECK(r.adapter->log == std::vector<std::string>{"connect"});
  s.tick();
  CHECK(r.adapter->log.size() == 1);  // not subscribed before it is open
  s.events().opened();
  s.tick();
  CHECK((r.adapter->log == std::vector<std::string>{"connect", "subscribe 3"}));
  CHECK((r.adapter->subscribed == std::set<EdgeKey>{r.edges[0], r.edges[1], r.edges[2]}));
}

TEST(stream_does_not_poll_what_it_carries_while_it_is_healthy_and_polls_the_rest) {
  Rig r;
  r.adapter->serves = [&](const EdgeKey & e) { return e != r.edges[1]; };
  StreamSession & s = r.make();
  s.want(r.edges);
  r.connectAndSpeak();
  s.tick();
  CHECK(!s.shouldPoll(r.edges[0]));  // on the stream
  CHECK(s.shouldPoll(r.edges[1]));   // not one it serves
  CHECK(!s.shouldPoll(r.edges[2]) && !s.shouldPoll(r.edges[3]));
  CHECK(s.shouldPoll(r.edges[4]));   // beyond its limit
  // Before the connection is open, every edge is polled.
  Rig q;
  StreamSession & t = q.make();
  t.want(q.edges);
  t.tick();
  CHECK(t.shouldPoll(q.edges[0]));
}

TEST(stream_is_kept_healthy_by_a_heartbeat_and_broken_by_silence) {
  Rig r;
  StreamSession & s = r.make();
  s.want(r.edges);
  r.connectAndSpeak();
  s.tick();
  for (int i = 0; i < 4; i++) {
    r.time.ms += 20000;
    s.events().heartbeat();
    s.tick();
    CHECK(!s.shouldPoll(r.edges[0]));
  }
  // Silence: the stream is not trusted, and what was on it is polled at once.
  r.time.ms += 30000;
  CHECK(s.shouldPoll(r.edges[0]));
  const StreamStep step = const_cast<Streams &>(s.streams()).step();
  CHECK(step.disconnect);
  CHECK(step.poll_now.size() == 3);
  CHECK(s.shouldPoll(r.edges[0]));
}

TEST(stream_connects_again_after_a_back_off_that_doubles_and_starts_over_when_it_works) {
  Rig r;
  StreamSession & s = r.make();
  s.want(r.edges);
  s.tick();  // connect
  s.events().dropped();
  s.tick();
  const auto connects = [&] { return std::count(r.adapter->log.begin(), r.adapter->log.end(), "connect"); };
  CHECK(connects() == 1);
  r.time.ms += 999;
  s.tick();
  CHECK(connects() == 1);
  r.time.ms += 1;  // the first back-off: a second
  s.tick();
  CHECK(connects() == 2);
  s.events().dropped();  // broke again before it said anything: twice as long
  r.time.ms += 1999;
  s.tick();
  CHECK(connects() == 2);
  r.time.ms += 1;
  s.tick();
  CHECK(connects() == 3);
  s.events().opened();
  s.events().message(r.edges[0]);  // it works: the back-off starts over
  s.events().dropped();
  r.time.ms += 1000;
  s.tick();
  CHECK(connects() == 4);
}

TEST(stream_tells_the_coordinator_to_close_the_gap_of_what_was_on_it_when_it_connects_again) {
  Rig r;
  StreamSession & s = r.make();
  s.want(r.edges);
  r.connectAndSpeak();
  s.tick();
  CHECK(r.expired.empty());  // nothing was lost on the first connection
  s.events().dropped();
  s.tick();
  CHECK(r.expired.empty());  // not before it is back
  r.time.ms += 1000;
  s.tick();
  s.events().opened();
  s.tick();
  CHECK(r.expired.size() == 3);
  CHECK((std::set<EdgeKey>(r.expired.begin(), r.expired.end()) == std::set<EdgeKey>{r.edges[0], r.edges[1], r.edges[2]}));
  // And they are subscribed again.
  CHECK(r.adapter->subscribed.size() == 3);
}

TEST(stream_follows_what_is_wanted_while_it_is_open) {
  Rig r;
  StreamSession & s = r.make();
  s.want(r.edges);
  r.connectAndSpeak();
  s.tick();
  s.want({r.edges[4], r.edges[0], r.edges[1], r.edges[2]});  // the one that came on screen leads: the last of the three goes
  s.tick();
  CHECK((r.adapter->subscribed == std::set<EdgeKey>{r.edges[4], r.edges[0], r.edges[1]}));
  CHECK(!s.shouldPoll(r.edges[4]) && s.shouldPoll(r.edges[2]));
  s.want({});
  s.tick();
  CHECK(r.adapter->subscribed.empty());
}

TEST(stream_gives_up_a_connection_that_is_never_made) {
  Rig r;
  StreamSession & s = r.make();
  s.want(r.edges);
  s.tick();
  r.time.ms += 30000;  // no `opened()` in time
  s.tick();
  CHECK(std::count(r.adapter->log.begin(), r.adapter->log.end(), "disconnect") == 1);
  r.time.ms += 1000;
  s.tick();
  CHECK(std::count(r.adapter->log.begin(), r.adapter->log.end(), "connect") == 2);
}
