#include "HistoryWorld.h"
#include "load/Coordinator.h"
#include "load/Watched.h"
#include "portfolio/Portfolio.h"

#include <map>

// The load coordinator (plans/load-coordinator.md) with dummy adapters, a clock that only moves when the test says, and no thread, sleep or wait: a
// test runs it to the end in microseconds. The threaded loader around it has its own tests (HistoryTests.cpp).
using namespace history_test;
using namespace load;
using Millis = std::chrono::milliseconds;

namespace {

// The tests never read the machine's clock: the wall clock starts at noon UTC on Wednesday 2 December 2026, and what is "today" is that day.
constexpr int64_t kWall0 = 1'796'212'800'000;
int64_t today() { return dayNumberOfInstant(kWall0 / 1000); }

struct FakeClock {
  int64_t ms = 1'000'000;
  const int64_t wall0 = kWall0;
  Clock clock() {
    return {[this] { return ms; }, [this] { return wall0 + ms; }};
  }
};

// An adapter that does what the test says and keeps what it was asked.
struct Dummy : Adapter {
  struct Call {
    int offer = 0;
    std::vector<EdgeKey> edges;
    int64_t at = 0;
    std::vector<Range> ranges;
  };
  FakeClock * clock = nullptr;
  std::string code = "other";
  std::vector<Offer> offered;
  std::function<Outcome(const EdgeKey &, int asked)> answerOf = [](const EdgeKey &, int) { return Outcome::Ok; };
  bool asks = true;      // the fetch makes a request, which is what is paced
  bool writes = false;   // an Ok answer writes bars, so that the gap it was for is closed
  bool throws = false;
  // A history to answer ranges from: the weekdays it has bars for. With it, an Ok answer writes the bars of the range asked for (or the offer's window).
  std::function<bool(int64_t day)> has;
  std::vector<Call> calls;
  std::map<EdgeKey, int> askedOf;
  std::vector<std::string> notes;

  Dummy() { offered = {offer(0, 1)}; }
  Offer offer(int id, size_t perRequest) const {
    Offer o;
    o.id = id;
    o.datasets = {code};
    o.gives = {Resolution::Day};
    o.span = days(100000);
    o.edgesPerRequest = perRequest;
    return o;
  }
  std::string dataset() const override { return code; }
  std::vector<Offer> offers() const override { return offered; }
  // A queue as deep as a test makes it (the summary cuts a queue to what its adapter says to keep).
  std::optional<std::chrono::seconds> keep(Resolution) const override { return days(40000); }
  std::vector<std::string> takeNotices() override { return std::exchange(notes, {}); }
  std::vector<Outcome> fetch(Store & store, Http & http, const Offer & o, const std::vector<EdgeKey> & edges, const std::vector<Range> & ranges, const Wait &) override {
    calls.push_back({o.id, edges, clock ? clock->ms : 0, ranges});
    if (throws) throw std::runtime_error("the answer was no summary");
    if (asks) http.get("fake://" + code);
    std::vector<Outcome> out;
    for (const EdgeKey & e : edges) {
      const Outcome r = answerOf(e, askedOf[e]++);
      if (r == Outcome::Ok && has) {
        const size_t at = static_cast<size_t>(&e - &edges[0]);
        const Range range = ranges.size() <= at || ranges[at].to_day == 0 ? Range{today() - 364, today()} : ranges[at];
        std::vector<Candle> bars;
        for (int64_t d = range.from_day; d <= range.to_day; d++)
          if (weekday(d) < 5 && has(d - today())) bars.push_back({d, 1, 1, 1, 1, kUndefined});
        if (!bars.empty()) store.appendCandles(e, Resolution::Day, bars);
      } else if (r == Outcome::Ok && writes) {
        std::vector<Candle> bars;
        for (int64_t d = today() - 399; d <= today(); d++) bars.push_back({d, 1, 1, 1, 1, kUndefined});
        store.appendCandles(e, Resolution::Day, bars);
      }
      out.push_back(r);
    }
    return out;
  }
  size_t asked(const EdgeKey & e) const {
    const auto it = askedOf.find(e);
    return it == askedOf.end() ? 0 : static_cast<size_t>(it->second);
  }
};

struct Rig {
  World w;
  FakeClock clock;
  FakeHttp http;
  CoordinatorOptions options;
  std::vector<std::string> messages;
  Rig() {
    http.answer = [](const std::string &) { return ok(""); };
    options.pause = Millis(500);
    options.offline_pause = Millis(60000);
    options.later_pause = Millis(5000);
  }
  std::unique_ptr<Coordinator> make() { return std::make_unique<Coordinator>(w.store, options, clock.clock()); }
  EdgeKey edge() { return w.edge(InstrumentKind::Fund, "", false); }
  // The pause between two requests of one fetch: the clock moves by it, as a thread that waited would have it.
  Wait wait() {
    return [this] {
      clock.ms += options.pause.count();
      return true;
    };
  }
  // Runs the coordinator to the end: asks what is ready, moves the clock to the time of what waits, until nothing is queued. `limit` of the time moved.
  void runUntilIdle(Coordinator & c, int64_t limit = 10 * 60 * 1000) {
    const int64_t end = clock.ms + limit;
    for (int guard = 0; guard < 10000 && clock.ms <= end; guard++) {
      Next n = c.next();
      if (n.batch) {
        Report r = c.finished(*n.batch, c.fetch(*n.batch, http, wait()));
        for (std::string & m : r.messages) messages.push_back(std::move(m));
      } else if (n.until) {
        clock.ms = std::max(clock.ms, *n.until);
      } else {
        return;
      }
    }
  }
};

}  // namespace

TEST(coordinator_asks_the_edges_of_one_offer_together_in_the_order_they_are_wanted) {
  Rig r;
  const auto edges = std::vector<EdgeKey>{r.edge(), r.edge(), r.edge(), r.edge(), r.edge()};
  auto dummy = std::make_shared<Dummy>();
  dummy->clock = &r.clock;
  dummy->offered = {dummy->offer(0, 2)};
  auto c = r.make();
  c->addAdapter(dummy);
  c->want(edges, Period::Quarter);
  r.runUntilIdle(*c);
  CHECK(dummy->calls.size() == 3);
  if (dummy->calls.size() == 3) {
    CHECK((dummy->calls[0].edges == std::vector<EdgeKey>{edges[0], edges[1]}));
    CHECK((dummy->calls[1].edges == std::vector<EdgeKey>{edges[2], edges[3]}));
    CHECK((dummy->calls[2].edges == std::vector<EdgeKey>{edges[4]}));
  }
  CHECK(c->idle());
}

TEST(coordinator_wants_each_edge_for_the_period_it_is_shown_in_and_an_edge_in_two_periods_is_asked_once) {
  Rig r;
  const EdgeKey a = r.edge(), b = r.edge();
  auto dummy = std::make_shared<Dummy>();
  dummy->clock = &r.clock;
  dummy->offered = {dummy->offer(0, 1)};
  auto c = r.make();
  c->addAdapter(dummy);
  c->wantEach({{a, Period::Quarter}, {b, Period::Month}, {a, Period::Month}});
  r.runUntilIdle(*c);
  size_t of_a = 0, of_b = 0;
  for (const auto & call : dummy->calls)
    for (const EdgeKey & e : call.edges) (e == a ? of_a : of_b)++;
  CHECK(of_a == 1);
  CHECK(of_b == 1);
  CHECK(c->idle());
}

TEST(coordinator_never_mixes_two_offers_or_two_adapters_in_a_batch) {
  Rig r;
  auto a = std::make_shared<Dummy>();
  a->clock = &r.clock;
  Offer even = a->offer(0, 4), odd = a->offer(1, 4);
  even.serves = [](const Snapshot &, const EdgeKey & e) { return e.base.value % 2 == 0; };
  odd.serves = [](const Snapshot &, const EdgeKey & e) { return e.base.value % 2 == 1; };
  a->offered = {even, odd};
  auto b = std::make_shared<Dummy>();  // another adapter of another dataset
  b->clock = &r.clock;
  b->code = "third";
  b->offered = {b->offer(0, 4)};
  std::vector<EdgeKey> edges;
  for (int i = 0; i < 12; i++) {
    EdgeKey e = r.edge();
    if (i % 3 == 0) {
      e.dataset = r.w.store->addDataset("third");
      r.w.store->setListing({e, "SYM", "", "", "ESH", "Instrument"});
    }
    edges.push_back(e);
  }
  auto c = r.make();
  c->addAdapter(a);
  c->addAdapter(b);
  c->want(edges, Period::Quarter);
  r.runUntilIdle(*c);
  size_t seen = 0;
  for (const auto & dummy : {a, b})
    for (const auto & call : dummy->calls) {
      CHECK(!call.edges.empty() && call.edges.size() <= 4);
      for (const EdgeKey & e : call.edges) {
        CHECK(datasetCode(e.dataset) == (dummy == a ? "OTHER" : "THIRD"));
        if (dummy == a) CHECK(static_cast<int>(e.base.value % 2) == call.offer);
        seen++;
      }
    }
  CHECK(seen == 12);
}

TEST(coordinator_pauses_after_a_request_and_only_then) {
  for (const bool request : {true, false}) {
    Rig r;
    auto dummy = std::make_shared<Dummy>();
    dummy->clock = &r.clock;
    dummy->asks = request;
    auto c = r.make();
    c->addAdapter(dummy);
    c->want({r.edge(), r.edge()}, Period::Quarter);
    r.runUntilIdle(*c);
    CHECK(dummy->calls.size() == 2);
    if (dummy->calls.size() == 2) {
      const int64_t gap = dummy->calls[1].at - dummy->calls[0].at;
      if (request) CHECK(gap == r.options.pause.count());
      else CHECK(gap == 0);
    }
  }
}

TEST(coordinator_uses_the_pause_of_an_offer_that_is_longer_than_its_own) {
  Rig r;
  auto slow = std::make_shared<Dummy>();
  slow->clock = &r.clock;
  slow->offered[0].pause = Millis(2000);
  auto c = r.make();
  c->addAdapter(slow);
  c->want({r.edge(), r.edge()}, Period::Quarter);
  r.runUntilIdle(*c);
  CHECK(slow->calls.size() == 2 && slow->calls[1].at - slow->calls[0].at == 2000);
}

TEST(coordinator_does_not_ask_again_for_what_is_missing_and_a_refusal_stops_that_adapter_only) {
  Rig r;
  const EdgeKey gone = r.edge(), fine = r.edge();
  auto a = std::make_shared<Dummy>();
  a->clock = &r.clock;
  a->answerOf = [&](const EdgeKey & e, int) { return e == gone ? Outcome::Missing : Outcome::Ok; };
  auto c = r.make();
  c->addAdapter(a);
  c->want({gone, fine}, Period::Quarter);
  r.runUntilIdle(*c);
  c->want({gone, fine}, Period::Quarter);
  r.runUntilIdle(*c);
  CHECK(a->asked(gone) == 1 && a->asked(fine) == 1);  // gone: nothing to be had; fine: asked once, and what it answered did not close the gap (it wrote nothing)

  Rig two;
  auto refusing = std::make_shared<Dummy>();
  refusing->clock = &two.clock;
  refusing->answerOf = [](const EdgeKey &, int) { return Outcome::Refused; };
  auto other = std::make_shared<Dummy>();
  other->clock = &two.clock;
  other->code = "third";
  other->offered = {other->offer(0, 1)};
  EdgeKey r1 = two.edge(), r2 = two.edge(), o1 = two.edge();
  o1.dataset = two.w.store->addDataset("third");
  two.w.store->setListing({o1, "SYM", "", "", "ESH", "Instrument"});
  auto d = two.make();
  d->addAdapter(refusing);
  d->addAdapter(other);
  d->want({r1, r2, o1}, Period::Quarter);
  two.runUntilIdle(*d);
  CHECK(refusing->calls.size() == 1);  // the second edge was queued behind it and is not asked
  CHECK(other->calls.size() == 1);
  CHECK(d->refused());
  CHECK(two.messages.size() == 1 && two.messages[0].find("refused the request") != std::string::npos);
  d->want({r1, r2}, Period::Quarter);  // stopped for the session
  two.runUntilIdle(*d);
  CHECK(refusing->calls.size() == 1);
}

TEST(coordinator_lets_a_refused_adapter_try_again_after_the_refusal_pause) {
  Rig r;
  r.options.refusal_pause = Millis(60000);
  auto a = std::make_shared<Dummy>();
  a->clock = &r.clock;
  a->answerOf = [](const EdgeKey &, int n) { return n == 0 ? Outcome::Refused : Outcome::Ok; };
  const EdgeKey k = r.edge();
  auto c = r.make();
  c->addAdapter(a);
  c->want({k}, Period::Quarter);
  r.runUntilIdle(*c);
  CHECK(a->calls.size() == 1 && c->refused());
  r.clock.ms += 61000;
  CHECK(!c->refused());
  c->want({k}, Period::Quarter);
  r.runUntilIdle(*c);
  CHECK(a->calls.size() == 2);
}

TEST(coordinator_waits_the_offline_pause_when_nothing_answers_and_then_goes_on) {
  Rig r;
  auto a = std::make_shared<Dummy>();
  a->clock = &r.clock;
  const EdgeKey k1 = r.edge(), k2 = r.edge();
  a->answerOf = [&](const EdgeKey & e, int n) { return e == k1 && n == 0 ? Outcome::Offline : Outcome::Ok; };
  auto c = r.make();
  c->addAdapter(a);
  c->want({k1, k2}, Period::Quarter);
  r.runUntilIdle(*c);
  // k1 had no answer, and went first in the queue again after the pause; k2 came after it.
  CHECK(a->calls.size() == 3);
  if (a->calls.size() == 3) {
    CHECK(a->calls[0].edges == std::vector<EdgeKey>{k1} && a->calls[1].edges == std::vector<EdgeKey>{k1} && a->calls[2].edges == std::vector<EdgeKey>{k2});
    CHECK(a->calls[1].at - a->calls[0].at >= r.options.offline_pause.count());
  }
}

TEST(coordinator_keeps_a_healthy_adapter_running_when_another_is_offline) {
  Rig r;
  auto offline = std::make_shared<Dummy>();
  offline->clock = &r.clock;
  offline->answerOf = [](const EdgeKey &, int) { return Outcome::Offline; };
  auto healthy = std::make_shared<Dummy>();
  healthy->clock = &r.clock;
  healthy->code = "third";
  healthy->offered = {healthy->offer(0, 1)};
  const EdgeKey down = r.edge();
  EdgeKey up = r.edge();
  up.dataset = r.w.store->addDataset("third");
  r.w.store->setListing({up, "SYM", "", "", "ESH", "Instrument"});
  auto c = r.make();
  c->addAdapter(offline);
  c->addAdapter(healthy);
  c->want({down, up}, Period::Quarter);
  r.runUntilIdle(*c, r.options.offline_pause.count() * 2);
  CHECK(offline->calls.size() >= 2 && healthy->calls.size() == 1);
  if (!offline->calls.empty() && !healthy->calls.empty())
    CHECK(healthy->calls.front().at - offline->calls.front().at < r.options.offline_pause.count());
}

TEST(coordinator_makes_an_edge_that_was_not_answered_among_others_wait_alone) {
  Rig r;
  const EdgeKey slow = r.edge(), k2 = r.edge(), k3 = r.edge();
  auto a = std::make_shared<Dummy>();
  a->clock = &r.clock;
  a->offered = {a->offer(0, 3)};
  a->answerOf = [&](const EdgeKey & e, int n) { return e == slow && n == 0 ? Outcome::Offline : Outcome::Ok; };
  auto c = r.make();
  c->addAdapter(a);
  c->want({slow, k2, k3}, Period::Quarter);
  r.runUntilIdle(*c);
  CHECK(a->calls.size() == 2);
  if (a->calls.size() == 2) {
    CHECK(a->calls[0].edges.size() == 3 && a->calls[1].edges == std::vector<EdgeKey>{slow});
    CHECK(a->calls[1].at - a->calls[0].at >= r.options.offline_pause.count());
  }
  CHECK(a->asked(k2) == 1 && a->asked(k3) == 1);
}

TEST(coordinator_waits_for_an_edge_that_is_not_ready_and_nothing_else_does) {
  Rig r;
  const EdgeKey later = r.edge(), k2 = r.edge();
  auto a = std::make_shared<Dummy>();
  a->clock = &r.clock;
  a->answerOf = [&](const EdgeKey & e, int n) { return e == later && n == 0 ? Outcome::Later : Outcome::Ok; };
  auto c = r.make();
  c->addAdapter(a);
  c->want({later, k2}, Period::Quarter);
  r.runUntilIdle(*c);
  CHECK(a->calls.size() == 3);
  if (a->calls.size() == 3) {
    CHECK(a->calls[0].edges == std::vector<EdgeKey>{later} && a->calls[1].edges == std::vector<EdgeKey>{k2} && a->calls[2].edges == std::vector<EdgeKey>{later});
    CHECK(a->calls[1].at - a->calls[0].at < r.options.later_pause.count());  // the other edge did not wait for it
    CHECK(a->calls[2].at - a->calls[0].at >= r.options.later_pause.count());
  }
}

TEST(coordinator_ends_what_an_adapter_throws_as_missing_and_says_so) {
  Rig r;
  const EdgeKey k = r.edge();
  auto a = std::make_shared<Dummy>();
  a->clock = &r.clock;
  a->throws = true;
  auto c = r.make();
  c->addAdapter(a);
  c->want({k}, Period::Quarter);
  r.runUntilIdle(*c);
  c->want({k}, Period::Quarter);
  r.runUntilIdle(*c);
  CHECK(a->calls.size() == 1);
  CHECK(r.messages.size() == 1 && r.messages[0].find("the answer was no summary") != std::string::npos);
}

TEST(coordinator_tells_what_the_adapter_noticed) {
  Rig r;
  auto a = std::make_shared<Dummy>();
  a->clock = &r.clock;
  a->notes = {"an edge had no candles"};
  auto c = r.make();
  c->addAdapter(a);
  c->want({r.edge()}, Period::Quarter);
  r.runUntilIdle(*c);
  CHECK(r.messages == std::vector<std::string>{"history: an edge had no candles"});
}

TEST(coordinator_asks_again_when_what_an_answer_wrote_has_gone_stale_and_not_before) {
  Rig r;
  const EdgeKey k = r.edge();
  auto a = std::make_shared<Dummy>();
  a->clock = &r.clock;
  a->writes = true;
  a->offered[0].freshness = Freshness::lasts(std::chrono::minutes(15));
  auto c = r.make();
  c->addAdapter(a);
  c->want({k}, Period::Quarter);
  r.runUntilIdle(*c);
  CHECK(a->calls.size() == 1);
  r.clock.ms += 10 * 60 * 1000;
  c->want({k}, Period::Quarter);
  r.runUntilIdle(*c);
  CHECK(a->calls.size() == 1);  // young
  r.clock.ms += 10 * 60 * 1000;
  c->want({k}, Period::Quarter);
  r.runUntilIdle(*c);
  CHECK(a->calls.size() == 2);
}

TEST(coordinator_after_a_restart_plans_from_the_store_and_the_record_and_asks_for_nothing_it_was_told) {
  Rig r;
  r.options.record = makeMemoryRecordStore();
  const EdgeKey held = r.edge(), found = r.edge();
  auto first = std::make_shared<Dummy>();
  first->clock = &r.clock;
  first->writes = true;
  first->offered[0].freshness = Freshness::lasts(std::chrono::hours(1));
  {
    auto c = r.make();
    c->addAdapter(first);
    c->want({held}, Period::Quarter);
    r.runUntilIdle(*c);
    CHECK(first->calls.size() == 1);
    const auto data = c->recordToKeep(true);
    CHECK(data.has_value());
    if (data) r.options.record->write(*data);
  }
  // A new coordinator on the same store and record: `held` is held and young, `found` was never asked.
  auto second = std::make_shared<Dummy>();
  second->clock = &r.clock;
  second->writes = true;
  second->offered = first->offered;
  auto c = r.make();
  c->addAdapter(second);
  r.clock.ms += 60 * 1000;
  c->want({held, found}, Period::Quarter);
  r.runUntilIdle(*c);
  CHECK(second->calls.size() == 1 && second->calls[0].edges == std::vector<EdgeKey>{found});
}

TEST(coordinator_has_no_record_to_keep_until_an_answer_changed_it) {
  Rig r;
  r.options.record = makeMemoryRecordStore();
  auto a = std::make_shared<Dummy>();
  a->clock = &r.clock;
  a->writes = true;
  auto c = r.make();
  c->addAdapter(a);
  CHECK(!c->recordToKeep(true));
  c->want({r.edge()}, Period::Quarter);
  r.runUntilIdle(*c);
  CHECK(c->recordToKeep(false).has_value());  // the first time is due at once
  CHECK(!c->recordToKeep(true));              // and nothing changed since
}

TEST(coordinator_leaves_out_edges_of_a_dataset_nobody_serves_and_replaces_what_it_queued) {
  Rig r;
  const EdgeKey nobody = r.w.edge(InstrumentKind::Company, "book");  // the dataset NORDNET: no adapter
  const EdgeKey a = r.edge(), b = r.edge();
  auto d = std::make_shared<Dummy>();
  d->clock = &r.clock;
  auto c = r.make();
  c->addAdapter(d);
  c->want({nobody, a}, Period::Quarter);
  c->want({b}, Period::Quarter);  // replaces: a was scrolled away
  r.runUntilIdle(*c);
  CHECK(d->calls.size() == 1 && d->calls[0].edges == std::vector<EdgeKey>{b});
}

namespace {
// A history of daily bars by days from today (negative): what a dummy that takes ranges answers from.
Offer walking(Dummy & d) {
  Offer o = d.offer(0, 1);
  o.byRange = true;
  o.span = days(365);
  o.empty.answers = 1;
  return o;
}
}  // namespace

TEST(coordinator_everything_walks_back_over_a_hole_to_the_start_of_the_history_and_ends) {
  Rig r;
  const EdgeKey k = r.edge();
  auto a = std::make_shared<Dummy>();
  a->clock = &r.clock;
  a->offered = {walking(*a)};
  a->has = [](int64_t back) { return (back >= -3000 && back <= -1500) || (back >= -1000 && back <= 0); };  // a hole of 500 days
  auto c = r.make();
  c->addAdapter(a);
  c->wantEverything({k});
  r.runUntilIdle(*c);
  const auto cov = r.w.store->snapshot()->coverage(k, Resolution::Day);
  CHECK(cov.has_value());
  if (cov) {
    CHECK(cov->first_key >= today() - 3000 && cov->first_key <= today() - 2997);  // the first weekday on or after the start
    CHECK(cov->last_key >= today() - 10);  // the day of the quote the fixture has
  }
  // The first request is the newest year, then one range below the oldest bar at a time, each below the one before, never twice.
  CHECK(a->calls.size() > 8);
  for (size_t i = 1; i < a->calls.size(); i++) CHECK(a->calls[i].ranges[0].to_day < a->calls[i - 1].ranges[0].to_day);
  CHECK(c->idle());
  // The walk ended on what was found empty: 6 ranges of a year below the first bar, and no more.
  const size_t asked = a->calls.size();
  c->wantEverything({k});
  r.runUntilIdle(*c);
  CHECK(a->calls.size() == asked);
}

TEST(coordinator_everything_does_not_walk_for_ever_below_a_young_history) {
  Rig r;
  const EdgeKey k = r.edge();
  auto a = std::make_shared<Dummy>();
  a->clock = &r.clock;
  a->offered = {walking(*a)};
  a->has = [](int64_t back) { return back >= -500; };
  auto c = r.make();
  c->addAdapter(a);
  c->wantEverything({k});
  r.runUntilIdle(*c);
  CHECK(a->calls.size() == 1 + 1 + 6);  // the newest year, the year below it (which brings bars down to 500 days), then 6 empty ranges: 6 x 365 >= 1826
  const auto cov = r.w.store->snapshot()->coverage(k, Resolution::Day);
  CHECK(cov && cov->first_key >= today() - 500 && cov->first_key <= today() - 497);
}

TEST(coordinator_everything_is_planned_a_slice_of_edges_at_a_time_and_every_edge_is_asked) {
  Rig r;
  r.options.everything_slice = 2;
  std::vector<EdgeKey> edges;
  for (int i = 0; i < 7; i++) edges.push_back(r.edge());
  auto a = std::make_shared<Dummy>();
  a->clock = &r.clock;
  a->offered = {walking(*a)};
  a->has = [](int64_t back) { return back >= -400; };
  auto c = r.make();
  c->addAdapter(a);
  c->wantEverything(edges);
  r.runUntilIdle(*c);
  for (const EdgeKey & k : edges) CHECK(r.w.store->snapshot()->coverage(k, Resolution::Day).has_value());
  CHECK(c->idle());
  // The first edges first: the largest are asked before the rest.
  CHECK(!a->calls.empty() && a->calls[0].edges == std::vector<EdgeKey>{edges[0]});
  // Nothing is asked again by a second sweep.
  const size_t asked = a->calls.size();
  c->wantEverything(edges);
  r.runUntilIdle(*c);
  CHECK(a->calls.size() == asked);
}

// ---- live reads (the second half of step 5)

namespace {
Offer liveOffer(Dummy & d, int id, int64_t interval_ms, bool grid = false) {
  Offer o = d.offer(id, 1);
  o.gives.clear();
  o.freshness = Freshness::live();
  o.interval = Millis(interval_ms);
  o.onGrid = grid;
  return o;
}
// Asks what is ready now; false if nothing was.
bool poll(Rig & r, Coordinator & c) {
  Next n = c.next();
  if (!n.batch) return false;
  c.finished(*n.batch, c.fetch(*n.batch, r.http, r.wait()));
  return true;
}
}  // namespace

TEST(coordinator_reads_a_live_edge_again_an_interval_after_the_last_and_not_before) {
  Rig r;
  const EdgeKey k = r.edge();
  auto a = std::make_shared<Dummy>();
  a->clock = &r.clock;
  a->offered = {liveOffer(*a, 7, 20000)};
  auto c = r.make();
  c->addAdapter(a);
  c->wantLive({k});
  CHECK(poll(r, *c));
  CHECK(a->calls.size() == 1 && a->calls[0].offer == 7);
  CHECK(!poll(r, *c));
  const Next later = c->next();
  CHECK(!later.batch && later.until.has_value());
  // Not before the interval has passed since the answer (the pause of the request itself moved the clock by half a second).
  r.clock.ms += 19000;
  CHECK(!poll(r, *c));
  r.clock.ms += 2000;
  CHECK(poll(r, *c));
  CHECK(a->calls.size() == 2);
  // A read of a price is not a history answer: the record has nothing of it.
  CHECK(c->record().entries().empty());
}

TEST(coordinator_reads_the_live_edges_together_on_the_grid_of_the_clock) {
  Rig r;
  const EdgeKey k = r.edge();
  auto a = std::make_shared<Dummy>();
  a->clock = &r.clock;
  a->offered = {liveOffer(*a, 7, 20000, true)};
  auto c = r.make();
  c->addAdapter(a);
  c->wantLive({k});
  CHECK(poll(r, *c));
  // The next is at the next multiple of 20 s of the wall clock, whenever the last was.
  const TimestampMs last = r.clock.wall0 + r.clock.ms;
  const TimestampMs due = (last / 20000 + 1) * 20000;
  r.clock.ms += due - last - 1;
  CHECK(!poll(r, *c));
  r.clock.ms += 2;
  CHECK(poll(r, *c));
}

TEST(coordinator_does_not_read_a_live_edge_a_healthy_stream_carries_and_reads_it_at_once_when_it_breaks) {
  Rig r;
  const EdgeKey carried = r.edge(), other = r.edge();
  auto a = std::make_shared<Dummy>();
  a->clock = &r.clock;
  a->offered = {liveOffer(*a, 7, 20000)};
  auto c = r.make();
  c->addAdapter(a);
  bool healthy = true;
  c->setPollFilter([&](const EdgeKey & e) { return !(healthy && e == carried); });
  c->wantLive({carried, other});
  while (poll(r, *c)) {}
  CHECK(a->asked(other) == 1 && a->asked(carried) == 0);
  r.clock.ms += 30000;
  while (poll(r, *c)) {}
  CHECK(a->asked(carried) == 0 && a->asked(other) == 2);
  // The channel breaks: the edge is read now, not an interval after something that never was.
  healthy = false;
  c->pollNow({carried});
  r.clock.ms += 1000;  // the pause after the last request
  CHECK(poll(r, *c));
  CHECK(a->asked(carried) == 1);
  // Read, and then again when its interval is up, though its other reads were long ago.
  c->pollNow({other});
  r.clock.ms += 1000;
  CHECK(poll(r, *c));
  CHECK(a->asked(other) == 3);
}

TEST(coordinator_reads_the_prices_of_the_rows_before_the_history_is_asked_for) {
  Rig r;
  const EdgeKey k = r.edge(), l = r.edge();
  auto a = std::make_shared<Dummy>();
  a->clock = &r.clock;
  a->writes = true;
  a->offered = {a->offer(0, 1), liveOffer(*a, 7, 20000)};
  auto c = r.make();
  c->addAdapter(a);
  c->wantEverything({k});
  c->wantLive({l});
  CHECK(poll(r, *c));
  CHECK(!a->calls.empty() && a->calls[0].offer == 7 && a->calls[0].edges == std::vector<EdgeKey>{l});
  // And the history goes on meanwhile.
  r.runUntilIdle(*c, 5000);
  CHECK(a->asked(k) >= 1);
}

TEST(coordinator_wanting_the_rows_does_not_drop_what_is_wanted_to_the_full) {
  Rig r;
  const EdgeKey deep = r.edge(), row = r.edge();
  auto a = std::make_shared<Dummy>();
  a->clock = &r.clock;
  a->offered = {walking(*a)};
  a->has = [](int64_t back) { return back >= -800; };
  auto c = r.make();
  c->addAdapter(a);
  c->wantEverything({deep});
  c->want({row}, Period::Quarter);
  r.runUntilIdle(*c);
  CHECK(a->asked(row) >= 1 && a->asked(deep) >= 3);
  // The row is first: it is on the screen.
  CHECK(!a->calls.empty() && a->calls[0].edges == std::vector<EdgeKey>{row});
  CHECK(r.w.store->snapshot()->coverage(deep, Resolution::Day).has_value());
}

// ---- tiers, the watched set and the budgets (step 4)

TEST(coordinator_asks_what_is_on_screen_then_the_margin_then_what_is_watched) {
  Rig r;
  const EdgeKey v = r.edge(), m = r.edge(), w1 = r.edge(), w2 = r.edge();
  auto a = std::make_shared<Dummy>();
  a->clock = &r.clock;
  auto c = r.make();
  c->addAdapter(a);
  c->wantWatched({w1, w2, v}, Period::Quarter);       // the screen's edge is also watched: it is asked as the screen's
  c->want({v, m}, Period::Quarter, 1);                // v is on the screen, m is the margin
  r.runUntilIdle(*c);
  CHECK(a->calls.size() == 4);
  if (a->calls.size() == 4) {
    CHECK(a->calls[0].edges == std::vector<EdgeKey>{v});
    CHECK(a->calls[1].edges == std::vector<EdgeKey>{m});
    CHECK(a->calls[2].edges == std::vector<EdgeKey>{w1});
    CHECK(a->calls[3].edges == std::vector<EdgeKey>{w2});
  }
}

TEST(coordinator_wanting_the_rows_leaves_what_is_watched_in_the_queue) {
  Rig r;
  const EdgeKey row = r.edge(), held = r.edge();
  auto a = std::make_shared<Dummy>();
  a->clock = &r.clock;
  auto c = r.make();
  c->addAdapter(a);
  c->wantWatched({held}, Period::Quarter);
  c->want({row}, Period::Quarter);
  r.runUntilIdle(*c);
  CHECK(a->asked(row) == 1 && a->asked(held) == 1);
}

TEST(coordinator_holds_a_lower_tier_to_its_share_while_a_higher_one_waits_and_gives_it_the_whole_rate_otherwise) {
  const auto watchedAsked = [](bool visibleWaiting) {
    Rig r;
    r.options.pause = Millis(5000);       // 12 requests a minute
    r.options.later_pause = Millis(3600 * 1000);
    std::vector<EdgeKey> held;
    for (int i = 0; i < 30; i++) held.push_back(r.edge());
    const EdgeKey row = r.edge();
    auto a = std::make_shared<Dummy>();
    a->clock = &r.clock;
    a->answerOf = [&](const EdgeKey & e, int) { return e == row ? Outcome::Later : Outcome::Ok; };  // on screen, and not ready for an hour
    auto c = r.make();
    c->addAdapter(a);
    c->wantWatched(held, Period::Quarter);
    if (visibleWaiting) c->want({row}, Period::Quarter);
    r.runUntilIdle(*c, 59000);
    size_t n = 0;
    for (const EdgeKey & e : held) n += a->asked(e);
    return n;
  };
  CHECK(watchedAsked(true) <= 6);   // half of 12 (and the screen's own request took a place of the minute)
  CHECK(watchedAsked(true) >= 5);
  CHECK(watchedAsked(false) >= 11); // nothing above it: the whole rate
}

TEST(coordinator_paces_by_the_rate_an_offer_publishes) {
  Rig r;
  auto a = std::make_shared<Dummy>();
  a->clock = &r.clock;
  a->offered[0].perMinute = 30;  // every two seconds, where the pause is half a second
  auto c = r.make();
  c->addAdapter(a);
  c->want({r.edge(), r.edge(), r.edge()}, Period::Quarter);
  r.runUntilIdle(*c);
  CHECK(a->calls.size() == 3 && a->calls[1].at - a->calls[0].at == 2000 && a->calls[2].at - a->calls[1].at == 2000);
}

TEST(watched_edges_are_what_the_portfolios_hold_then_what_the_lists_name_each_once) {
  Rig r;
  const EdgeKey held = r.edge(), listed = r.edge(), both = r.edge(), neither = r.edge();
  (void)neither;
  const DatasetId user = r.w.store->addDataset(kUserDataset);
  const PortfolioId mine{portfolioKey(1)->value};
  portfolio::Transaction t;
  t.id = 1;
  t.day = dayNumber(2026, 11, 1);
  t.market = r.w.market;
  t.quote = r.w.usd;
  t.quantity = 1;
  t.price = 1;
  std::vector<portfolio::Transaction> transactions;
  for (const EdgeKey & e : {held, both}) {
    t.instrument = e.base;
    transactions.push_back(t);
    t.id++;
  }
  r.w.store->setAttributes(NodeRef(mine), {{predicate::name, "Mine"}, {predicate::currency, NodeKey{r.w.usd.value}}});
  r.w.store->appendTransactions({mine, user}, transactions);
  r.w.store->addToList("watchlist", {groupOf(listed), groupOf(both)});
  const auto edges = load::watchedEdges(*r.w.store->snapshot(), {"watchlist"});
  CHECK((edges == std::vector<EdgeKey>{held, both, listed}));
}

TEST(coordinator_asks_again_for_what_a_stream_may_have_lost_and_not_for_the_rest) {
  Rig r;
  const EdgeKey k = r.edge(), other = r.edge();
  auto a = std::make_shared<Dummy>();
  a->clock = &r.clock;
  a->writes = true;
  a->offered[0].freshness = Freshness::lasts(std::chrono::hours(1));
  auto c = r.make();
  c->addAdapter(a);
  c->want({k, other}, Period::Quarter);
  r.runUntilIdle(*c);
  CHECK(a->calls.size() == 2);
  r.clock.ms += 60 * 1000;
  c->want({k, other}, Period::Quarter);
  r.runUntilIdle(*c);
  CHECK(a->calls.size() == 2);  // young
  c->expire({k});
  r.runUntilIdle(*c);
  CHECK(a->calls.size() == 3 && a->calls[2].edges == std::vector<EdgeKey>{k});
}
