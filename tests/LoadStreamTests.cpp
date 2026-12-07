#include "HistoryWorld.h"
#include "load/Stream.h"
#include "history/HistoryLoader.h"

#include <mutex>
#include <thread>

#include <set>

// Streams (load/Stream.h): a scripted adapter with channels that connect, speak, go silent and drop when the test says, and a clock only the test moves.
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
  std::vector<std::string> names{"WORLD", "OIL"};
  Millis silence{30000};
  std::map<std::string, std::vector<EdgeKey>> members;
  std::vector<std::string> log;  // what the session did to it
  StreamOffer offer() const override {
    StreamOffer o;
    o.channels = names;
    o.silence = silence;
    return o;
  }
  void connect(const std::string & c) override { log.push_back("connect " + c); }
  void disconnect(const std::string & c) override { log.push_back("disconnect " + c); }
  std::vector<EdgeKey> carries(const std::string & c) const override {
    const auto it = members.find(c);
    return it == members.end() ? std::vector<EdgeKey>{} : it->second;
  }
  size_t count(const std::string & what) const { return static_cast<size_t>(std::count(log.begin(), log.end(), what)); }
};

struct Rig {
  World w;
  Time time;
  std::shared_ptr<Scripted> adapter = std::make_shared<Scripted>();
  std::vector<EdgeKey> expired;
  std::unique_ptr<StreamSession> session;
  std::vector<EdgeKey> edges;
  Rig() {
    for (int i = 0; i < 5; i++) edges.push_back(w.edge(InstrumentKind::Company, "", false));
    adapter->members["WORLD"] = {edges[0], edges[1], edges[2]};
    adapter->members["OIL"] = {edges[2], edges[3]};  // edges[2] is on both; edges[4] on none
    session = std::make_unique<StreamSession>(adapter, time.clock(), [this](const std::vector<EdgeKey> & e) { expired.insert(expired.end(), e.begin(), e.end()); });
  }
  StreamSession & start() {
    session->follow(true);
    session->tick();
    session->events().opened("WORLD");
    session->events().opened("OIL");
    session->tick();
    return *session;
  }
};

}  // namespace

TEST(stream_connects_every_channel_only_while_it_is_followed) {
  Rig r;
  r.session->tick();
  CHECK(r.adapter->log.empty());
  r.session->follow(true);
  r.session->tick();
  CHECK((r.adapter->log == std::vector<std::string>{"connect OIL", "connect WORLD"}));
  r.session->tick();
  CHECK(r.adapter->log.size() == 2);  // once
  r.session->events().opened("WORLD");
  r.session->follow(false);
  r.session->tick();
  CHECK(r.adapter->count("disconnect WORLD") == 1 && r.adapter->count("disconnect OIL") == 1);
}

TEST(stream_does_not_poll_what_a_healthy_channel_carries_and_polls_the_rest) {
  Rig r;
  StreamSession & s = r.start();
  CHECK(!s.shouldPoll(r.edges[0]) && !s.shouldPoll(r.edges[2]) && !s.shouldPoll(r.edges[3]));
  CHECK(s.shouldPoll(r.edges[4]));  // on no channel
  // A message names an edge a channel did not list.
  s.events().message("OIL", r.edges[4]);
  CHECK(!s.shouldPoll(r.edges[4]));
  // Before a channel is open, what it carries is polled.
  Rig q;
  q.session->follow(true);
  q.session->tick();
  CHECK(q.session->shouldPoll(q.edges[0]));
}

TEST(stream_is_kept_healthy_by_a_heartbeat_and_a_channel_broken_by_silence_alone) {
  Rig r;
  StreamSession & s = r.start();
  for (int i = 0; i < 4; i++) {
    r.time.ms += 20000;
    s.events().heartbeat("WORLD");  // OIL says nothing
    if (i < 1) s.events().heartbeat("OIL");
    s.tick();
  }
  // OIL has been silent 60 s: its own edge is polled, WORLD's are not, and the shared one is still carried by WORLD.
  CHECK(r.adapter->count("disconnect OIL") == 1 && r.adapter->count("disconnect WORLD") == 0);
  CHECK(s.shouldPoll(r.edges[3]));
  CHECK(!s.shouldPoll(r.edges[0]) && !s.shouldPoll(r.edges[2]));
  const std::vector<EdgeKey> now = s.takePollNow();
  CHECK((std::set<EdgeKey>(now.begin(), now.end()) == std::set<EdgeKey>{r.edges[3]}));  // the shared edge is carried by the other, healthy one
}

TEST(stream_connects_a_channel_again_after_a_back_off_that_doubles_and_starts_over_when_it_works) {
  Rig r;
  StreamSession & s = r.start();
  s.events().dropped("OIL");
  s.tick();
  CHECK(r.adapter->count("connect OIL") == 1);
  r.time.ms += 999;
  s.tick();
  CHECK(r.adapter->count("connect OIL") == 1);
  r.time.ms += 1;  // the first back-off: a second
  s.tick();
  CHECK(r.adapter->count("connect OIL") == 2);
  s.events().dropped("OIL");  // before it said anything: twice as long
  r.time.ms += 1999;
  s.tick();
  CHECK(r.adapter->count("connect OIL") == 2);
  r.time.ms += 1;
  s.tick();
  CHECK(r.adapter->count("connect OIL") == 3);
  s.events().opened("OIL");
  s.events().heartbeat("OIL");  // it works: the back-off starts over
  s.events().dropped("OIL");
  r.time.ms += 1000;
  s.tick();
  CHECK(r.adapter->count("connect OIL") == 4);
  CHECK(r.adapter->count("connect WORLD") == 1);  // the other channel was not touched
}

TEST(stream_tells_the_coordinator_to_close_the_gap_of_what_a_channel_carried_when_it_is_back) {
  Rig r;
  StreamSession & s = r.start();
  CHECK(r.expired.empty());  // nothing was lost on the first connection
  s.events().dropped("WORLD");
  s.tick();
  CHECK(r.expired.empty());  // not before it is back
  const std::vector<EdgeKey> now = s.takePollNow();
  CHECK((std::set<EdgeKey>(now.begin(), now.end()) == std::set<EdgeKey>{r.edges[0], r.edges[1]}));  // edges[2] is still on OIL
  r.time.ms += 1000;
  s.tick();
  s.events().opened("WORLD");
  s.tick();
  CHECK((std::set<EdgeKey>(r.expired.begin(), r.expired.end()) == std::set<EdgeKey>{r.edges[0], r.edges[1], r.edges[2]}));
  CHECK(!s.shouldPoll(r.edges[0]));  // carried again
}

TEST(stream_gives_up_a_connection_that_is_never_made) {
  Rig r;
  r.session->follow(true);
  r.session->tick();
  r.time.ms += 30000;  // no `opened()` in time
  r.session->tick();
  CHECK(r.adapter->count("disconnect WORLD") == 1);
  r.time.ms += 1000;
  r.session->tick();
  CHECK(r.adapter->count("connect WORLD") == 2);
}

TEST(stream_keeps_extra_channels_for_what_is_looked_at_up_to_a_ceiling_and_lets_go_of_them_without_a_gap) {
  Rig r;
  struct Extra : Scripted {
    StreamOffer offer() const override {
      StreamOffer o = Scripted::offer();
      o.max_extra = 2;
      return o;
    }
  };
  auto adapter = std::make_shared<Extra>();
  adapter->members["WORLD"] = r.adapter->members["WORLD"];
  adapter->members["one"] = {r.edges[4]};
  adapter->members["two"] = {r.edges[3]};
  adapter->members["three"] = {r.edges[2]};
  std::vector<EdgeKey> expired;
  StreamSession s(adapter, r.time.clock(), [&](const std::vector<EdgeKey> & e) { expired.insert(expired.end(), e.begin(), e.end()); });
  s.follow(true);
  s.wantExtra({"one", "two", "three"});  // the third is beyond the ceiling
  s.tick();
  CHECK(adapter->count("connect one") == 1 && adapter->count("connect two") == 1 && adapter->count("connect three") == 0);
  s.events().opened("one");
  s.events().message("one", r.edges[4]);
  s.tick();
  CHECK(!s.shouldPoll(r.edges[4]));
  // What is looked at changes: `one` is let go, `three` takes its place.
  s.wantExtra({"two", "three"});
  s.tick();
  CHECK(adapter->count("disconnect one") == 1 && adapter->count("connect three") == 1);
  CHECK(s.shouldPoll(r.edges[4]));  // polled again
  CHECK(s.takePollNow().empty() && expired.empty());  // given up, not broken: nothing to close
  // The offered channels are not touched, and a name the offer has is not an extra one.
  s.wantExtra({"WORLD"});
  s.tick();
  CHECK(adapter->count("disconnect WORLD") == 0 && adapter->count("disconnect two") == 1);
  // Wanted again, it starts afresh.
  s.wantExtra({"one"});
  s.tick();
  CHECK(adapter->count("connect one") == 2);
}

namespace {
// The adapter of a loader that runs on a thread of its own: what it was told is kept under a lock.
struct Threaded : Scripted {
  mutable std::mutex mutex;
  StreamOffer offer() const override {
    StreamOffer o = Scripted::offer();
    o.backoff_min = Millis(20);
    return o;
  }
  void connect(const std::string & c) override {
    std::lock_guard lock(mutex);
    Scripted::connect(c);
  }
  size_t connected(const std::string & what) const {
    std::lock_guard lock(mutex);
    return count(what);
  }
};
}  // namespace

TEST(stream_the_loader_keeps_the_channels_connected_and_hears_the_adapter_from_any_thread) {
  World w;
  FakeHttp http;
  auto adapter = std::make_shared<Threaded>();
  HistoryLoader::Options options;
  options.pause = Millis(0);
  HistoryLoader loader(w.store, std::make_unique<FakeHttp>(), options, [] {});
  loader.followStreams(adapter);
  const auto eventually = [](auto && done) {
    for (int i = 0; i < 1000 && !done(); i++) std::this_thread::sleep_for(Millis(5));
    return done();
  };
  CHECK(eventually([&] { return adapter->connected("connect WORLD") == 1 && adapter->connected("connect OIL") == 1; }));
  // A channel that drops is connected again after its back-off, and what the adapter says from its own thread wakes the loader to see it.
  std::thread([&] { loader.streamEvents().dropped("WORLD"); }).join();
  CHECK(eventually([&] { return adapter->connected("connect WORLD") == 2; }));
}
