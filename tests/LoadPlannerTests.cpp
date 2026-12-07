#include "HistoryWorld.h"
#include "load/Planner.h"
#include "load/RecordStore.h"

#include <filesystem>
#include <map>

// The planner and the record of plans/load-coordinator.md: pure, with a coverage that the test writes, a newest bar that it chooses and a time that only
// it moves. No store of bars, no thread, no sleep.
using namespace history_test;
using namespace load;

namespace {

constexpr int64_t kToday = 739953;  // a Thursday: dayNumber(2026, 12, 3)
constexpr Timestamp kNow = (kToday - kUnixEpochDayNumber) * 86400 + 12 * 3600;

struct Held {
  std::map<std::pair<EdgeKey, Resolution>, QueueCoverage> queues;
  CoverageView view() const {
    return [this](const EdgeKey & e, Resolution r) -> std::optional<QueueCoverage> {
      const auto it = queues.find({e, r});
      if (it == queues.end()) return std::nullopt;
      return it->second;
    };
  }
  // A daily queue from `first` to `last` with a bar on every weekday except those in `missing`.
  void daily(const EdgeKey & e, int64_t first, int64_t last, std::vector<int64_t> missing = {}) {
    QueueCoverage c;
    c.first_key = first;
    c.last_key = last;
    for (int64_t d = first; d <= last; d++)
      if (weekday(d) < 5 && std::find(missing.begin(), missing.end(), d) == missing.end()) c.count++;
    queues[{e, Resolution::Day}] = c;
  }
};

NewestBar today() {
  return [](const EdgeKey &) { return kToday; };
}

Offer daily(int id, int cost, int spanDays) {
  Offer o;
  o.id = id;
  o.datasets = {kNordnetDataset};
  o.gives = {Resolution::Day};
  o.span = std::chrono::seconds(int64_t{spanDays} * 86400);
  o.cost = cost;
  o.freshness = Freshness::settled();
  return o;
}

std::vector<Task> planFor(World & w, const std::vector<Need> & needs, const Held & held, const Record & record, const std::vector<Offer> & offers,
                          const Memory & memory = {}, NewestBar newest = today()) {
  const auto snapshot = w.store->snapshot();
  return plan(needs, *snapshot, held.view(), record, offers, memory, newest, kNow);
}

Need need(const EdgeKey & e, Period p = Period::Month, Tier t = Tier::Visible) { return Need{e, p, t}; }

}  // namespace

TEST(load_a_gap_under_todays_bar_is_asked_for) {
  World w;
  const EdgeKey e = w.edge(InstrumentKind::Company, "1");
  Held held;
  Record record;
  // Ten days off: a daily queue up to the Monday before last, with today's bar written on top of it by a list.
  const int64_t last = kToday - 11;
  held.daily(e, kToday - 89, last);
  record.answered({e, Resolution::Day, std::nullopt, held.queues[{e, Resolution::Day}], GapKind::Reach, 0, 0, {}, kNow - 10 * 86400, kToday - 10});
  held.queues[{e, Resolution::Day}].last_key = kToday;
  held.queues[{e, Resolution::Day}].count += 1;
  const auto tasks = planFor(w, {need(e)}, held, record, {daily(1, 1, 100)});
  CHECK(tasks.size() == 1);
  CHECK(tasks.size() == 1 && tasks[0].gaps[0].kind == GapKind::Hole);
  // The last bar is current, so only the deficit gives it away: with the deficit accepted (a mark that says so), nothing is missing.
  held.queues[{e, Resolution::Day}].count = 2;
  Record none;
  CHECK(planFor(w, {need(e)}, held, none, {daily(1, 1, 100)}).size() == 1);
}

TEST(load_a_weekend_is_not_a_gap) {
  World w;
  const EdgeKey e = w.edge(InstrumentKind::Company, "1");
  Held held;
  held.daily(e, kToday - 89, kToday - 3);  // Monday's bar, on a Thursday: the newest bar there should be is three days on
  CHECK(planFor(w, {need(e)}, held, {}, {daily(1, 1, 100)}).empty());
  Held late;
  late.daily(e, kToday - 89, kToday - 4);  // a day more
  const auto tasks = planFor(w, {need(e)}, late, {}, {daily(1, 1, 100)});
  CHECK(tasks.size() == 1 && tasks[0].gaps[0].kind == GapKind::End);
}

TEST(load_easter_is_not_a_hole_and_three_weekdays_are_asked_for_once) {
  World w;
  const EdgeKey e = w.edge(InstrumentKind::Company, "1");
  const int64_t thursday = kToday - 28;  // a Thursday in the middle of the window
  Held held;
  held.daily(e, kToday - 89, kToday, {thursday + 1, thursday + 4});  // Good Friday and Easter Monday
  CHECK(planFor(w, {need(e)}, held, {}, {daily(1, 1, 100)}).empty());
  Held hole;
  hole.daily(e, kToday - 89, kToday, {thursday + 1, thursday + 4, thursday + 5});
  Record record;
  const auto tasks = planFor(w, {need(e)}, hole, record, {daily(1, 1, 100)});
  CHECK(tasks.size() == 1 && tasks[0].gaps[0].kind == GapKind::Hole);
  // Answered, and the hole is still there: the mark moves with the accepted deficit, so it is not seen again...
  record.answered({e, Resolution::Day, hole.queues[{e, Resolution::Day}], hole.queues[{e, Resolution::Day}], GapKind::Hole, 0, 0, {}, kNow, kToday});
  CHECK(planFor(w, {need(e)}, hole, record, {daily(1, 1, 100)}).empty());
  // ...nor after a restart: a new record from what the first kept.
  Record restarted;
  restarted.restore(record.entries(), record.spans(), record.tallies());
  CHECK(planFor(w, {need(e)}, hole, restarted, {daily(1, 1, 100)}).empty());
}

TEST(load_a_lists_bar_does_not_make_a_history_fresh) {
  World w;
  const EdgeKey e = w.edge(InstrumentKind::Company, "1");
  Offer intraday = daily(2, 1, 1);
  intraday.gives = {Resolution::Min5};
  intraday.freshness = Freshness::lasts(std::chrono::minutes(15));
  Held held;
  QueueCoverage c;
  c.first_key = slotOfInstant(Resolution::Min5, kNow - 6 * 3600);
  c.last_key = slotOfInstant(Resolution::Min5, kNow);
  c.count = 70;
  c.fetched = kNow * 1000;  // it changed just now: a list wrote a bar
  held.queues[{e, Resolution::Min5}] = c;
  Record record;
  // Asked an hour ago: stale, whatever `fetched` says.
  record.answered({e, Resolution::Min5, std::nullopt, c, GapKind::Reach, 0, 0, {}, kNow - 3600, kToday});
  CHECK(planFor(w, {need(e, Period::Day)}, held, record, {intraday}).size() == 1);
  // Asked five minutes ago: fresh.
  Record recent;
  recent.answered({e, Resolution::Min5, std::nullopt, c, GapKind::Reach, 0, 0, {}, kNow - 300, kToday});
  CHECK(planFor(w, {need(e, Period::Day)}, held, recent, {intraday}).empty());
}

TEST(load_an_offer_that_does_not_serve_the_edge_makes_no_task) {
  World w;
  const EdgeKey stock = w.edge(InstrumentKind::Company, "1");
  const EdgeKey fund = w.edge(InstrumentKind::Fund, "2");
  Offer stocks = daily(1, 1, 100), funds = daily(2, 1, 100);
  stocks.serves = [](const Snapshot & s, const EdgeKey & e) { return s.kind(e.base) != InstrumentKind::Fund; };
  funds.serves = [](const Snapshot & s, const EdgeKey & e) { return s.kind(e.base) == InstrumentKind::Fund; };
  const auto tasks = planFor(w, {need(stock), need(fund)}, {}, {}, {stocks, funds});
  CHECK(tasks.size() == 2);
  if (tasks.size() == 2) {
    CHECK(tasks[0].offer == 0 && tasks[0].edges == std::vector<EdgeKey>{stock});
    CHECK(tasks[1].offer == 1 && tasks[1].edges == std::vector<EdgeKey>{fund});
  }
  Offer none = daily(3, 1, 100);
  none.serves = [](const Snapshot &, const EdgeKey &) { return false; };
  CHECK(planFor(w, {need(stock)}, {}, {}, {none}).empty());
}

TEST(load_an_offer_whose_fills_leaves_out_the_period_is_not_used) {
  World w;
  const EdgeKey e = w.edge(InstrumentKind::Company, "1");
  Offer cheap = daily(1, 1, 400), dear = daily(2, 5, 400);
  cheap.fills = {Period::Year};  // not the month
  const auto tasks = planFor(w, {need(e, Period::Month)}, {}, {}, {cheap, dear});
  CHECK(tasks.size() == 1 && tasks[0].offer == 1);
}

TEST(load_the_deficit_falling_lowers_the_mark) {
  World w;
  const EdgeKey e = w.edge(InstrumentKind::Company, "1");
  Held held;
  held.daily(e, kToday - 89, kToday, {kToday - 20, kToday - 19, kToday - 18, kToday - 17, kToday - 14});
  Record record;
  const QueueCoverage before = held.queues[{e, Resolution::Day}];
  record.answered({e, Resolution::Day, std::nullopt, before, GapKind::Reach, 0, 0, {}, kNow - 86400, kToday});
  CHECK(record.mark(e, Resolution::Day)->deficit == queueDeficit(Resolution::Day, before));
  // The window moves past most of it: the queue's deficit falls to one...
  Held moved;
  moved.daily(e, kToday - 60, kToday, {kToday - 14});
  record.observe(e, Resolution::Day, moved.queues[{e, Resolution::Day}]);
  CHECK(record.mark(e, Resolution::Day)->deficit == 1);
  // ...so a hole of four weekdays after it is found, which the first mark's deficit would have let through.
  moved.daily(e, kToday - 60, kToday, {kToday - 14, kToday - 10, kToday - 9, kToday - 8});
  CHECK(planFor(w, {need(e)}, moved, record, {daily(1, 1, 100)}).size() == 1);
  // Never raised.
  record.observe(e, Resolution::Day, before);
  CHECK(record.mark(e, Resolution::Day)->deficit == 1);
}

TEST(load_an_end_found_empty_is_recorded_and_left) {
  World w;
  const EdgeKey e = w.edge(InstrumentKind::Company, "1");
  Held held;
  held.daily(e, kToday - 89, kToday - 20);  // delisted: the quote stopped, but the reference here is today's
  Record record;
  Offer o = daily(1, 1, 100);
  o.empty = {3, std::chrono::hours(2)};
  const QueueCoverage c = held.queues[{e, Resolution::Day}];
  for (int i = 0; i < 3; i++) {
    CHECK(planFor(w, {need(e)}, held, record, {o}).size() == 1);
    const bool recorded = record.answered({e, Resolution::Day, c, c, GapKind::End, kToday - 19, kToday, o.empty, kNow, kToday});
    CHECK(recorded == (i == 2));
  }
  CHECK(planFor(w, {need(e)}, held, record, {o}).empty());
  // A day later it is still not asked for: nothing newer than the last bar.
  const auto snapshot = w.store->snapshot();
  CHECK(plan({need(e)}, *snapshot, held.view(), record, {o}, {}, [](const EdgeKey &) { return kToday + 1; }, kNow + 86400).empty());
  // A bar that comes later moves the last bar, and the span no longer covers the gap after it.
  held.daily(e, kToday - 89, kToday - 10);
  CHECK(planFor(w, {need(e)}, held, record, {o}).size() == 1);
}

TEST(load_an_answer_before_the_cutoff_does_not_count) {
  World w;
  const EdgeKey e = w.edge(InstrumentKind::Company, "1");
  Held held;
  held.daily(e, kToday - 89, kToday - 10);
  const QueueCoverage c = held.queues[{e, Resolution::Day}];
  Record record;
  // The session of `kToday - 9` is over at its midnight, and the provider publishes two hours after it.
  const EmptyAfter rule{1, std::chrono::hours(2)};
  const Timestamp over = (kToday - 9 - kUnixEpochDayNumber + 1) * 86400;
  CHECK(!record.answered({e, Resolution::Day, c, c, GapKind::End, kToday - 9, kToday - 9, rule, over + 3600, kToday - 9}));
  CHECK(record.answered({e, Resolution::Day, c, c, GapKind::End, kToday - 9, kToday - 9, rule, over + 7200, kToday - 9}));
}

TEST(load_a_long_absence_asks_for_the_window_with_the_cheapest_offer_that_reaches) {
  World w;
  const EdgeKey e = w.edge(InstrumentKind::Company, "1");
  const Offer today1 = daily(1, 1, 0), week = daily(2, 2, 15), year = daily(3, 4, 400), year2 = daily(4, 3, 400);
  // No queue at all: the month, which none of the first two reaches over.
  auto tasks = planFor(w, {need(e)}, {}, {}, {today1, week, year, year2});
  CHECK(tasks.size() == 1 && tasks[0].offer == 3);
  // A queue ten days behind: the smallest offer that reaches back far enough, not the longest.
  Held behind;
  behind.daily(e, kToday - 89, kToday - 10);
  tasks = planFor(w, {need(e)}, behind, {}, {today1, week, year, year2});
  CHECK(tasks.size() == 1 && tasks[0].offer == 1);
  // None reaches: the longest there is.
  tasks = planFor(w, {need(e)}, behind, {}, {today1, daily(2, 1, 5)});
  CHECK(tasks.size() == 1 && tasks[0].offer == 1);
}

TEST(load_edges_of_one_offer_make_one_batch_with_the_screen_first) {
  World w;
  const EdgeKey a = w.edge(InstrumentKind::Company, "1"), b = w.edge(InstrumentKind::Company, "2"), c = w.edge(InstrumentKind::Company, "3");
  Offer o = daily(1, 1, 100);
  o.edgesPerRequest = 2;
  // Given with the margin first: the visible ones still lead.
  const auto tasks = planFor(w, {need(a, Period::Month, Tier::Margin), need(b, Period::Month, Tier::Visible), need(c, Period::Month, Tier::Visible)}, {}, {}, {o});
  CHECK(tasks.size() == 2);
  if (tasks.size() == 2) {
    CHECK(tasks[0].edges == std::vector<EdgeKey>({b, c}));
    CHECK(tasks[0].tier == Tier::Visible && tasks[1].tier == Tier::Margin);
    CHECK(tasks[1].edges == std::vector<EdgeKey>{a});
  }
}

TEST(load_a_watched_edge_is_planned_with_nothing_in_view) {
  World w;
  const EdgeKey e = w.edge(InstrumentKind::Company, "1");
  const auto tasks = planFor(w, {need(e, Period::Month, Tier::Watched)}, {}, {}, {daily(1, 1, 100)});
  CHECK(tasks.size() == 1 && tasks[0].tier == Tier::Watched);
}

TEST(load_a_settled_history_is_never_planned_again_and_a_stale_window_is) {
  World w;
  const EdgeKey e = w.edge(InstrumentKind::Company, "1");
  Held held;
  held.daily(e, kToday - 89, kToday);
  Record record;
  record.answered({e, Resolution::Day, std::nullopt, held.queues[{e, Resolution::Day}], GapKind::Reach, 0, 0, {}, kNow - 30 * 86400, kToday});
  CHECK(planFor(w, {need(e)}, held, record, {daily(1, 1, 100)}).empty());
  Offer lasting = daily(1, 1, 100);
  lasting.freshness = Freshness::lasts(std::chrono::hours(1));
  CHECK(planFor(w, {need(e)}, held, record, {lasting}).size() == 1);
}

TEST(load_a_coarser_answer_moves_its_own_mark_and_an_unmet_need_is_left) {
  World w;
  const EdgeKey e = w.edge(InstrumentKind::Company, "1");
  Record record;
  QueueCoverage weekly;
  weekly.first_key = kToday - 700;
  weekly.last_key = kToday - 3;
  weekly.count = 100;
  record.answered({e, Resolution::Week, std::nullopt, weekly, GapKind::Reach, 0, 0, {}, kNow, kToday});
  CHECK(record.mark(e, Resolution::Week).has_value());
  CHECK(!record.mark(e, Resolution::Day).has_value());
  // The need stays unmet: the planner tries the next offer, and with none left the coordinator remembers it.
  Memory memory;
  CHECK(planFor(w, {need(e)}, {}, record, {daily(1, 1, 100)}, memory).size() == 1);
  memory.unmet.insert({e, Period::Month});
  CHECK(planFor(w, {need(e)}, {}, record, {daily(1, 1, 100)}, memory).empty());
}

TEST(load_what_the_session_remembers_is_left_out) {
  World w;
  const EdgeKey a = w.edge(InstrumentKind::Company, "1"), b = w.edge(InstrumentKind::Company, "2"), c = w.edge(InstrumentKind::Company, "3"),
                d = w.edge(InstrumentKind::Company, "4");
  Offer o = daily(1, 1, 100);
  o.adapter = 7;
  Memory memory;
  memory.in_flight.insert({a, 7, 1});
  memory.missing.insert({b, 7, 1});
  memory.not_before[c] = kNow + 5;
  auto tasks = planFor(w, {need(a), need(b), need(c), need(d)}, {}, {}, {o}, memory);
  CHECK(tasks.size() == 1 && tasks[0].edges == std::vector<EdgeKey>{d});
  memory.stopped.insert(7);  // refused: nothing for that adapter
  CHECK(planFor(w, {need(d)}, {}, {}, {o}, memory).empty());
  memory.stopped.clear();
  memory.offline_until = kNow + 60;  // offline: the task waits
  tasks = planFor(w, {need(d)}, {}, {}, {o}, memory);
  CHECK(tasks.size() == 1 && tasks[0].not_before == kNow + 60);
}

TEST(load_a_deficit_is_read_from_the_coverage) {
  QueueCoverage c;
  c.first_key = kToday - 6;  // a Friday...
  c.last_key = kToday;       // ...to the Thursday after: Fri, Mon, Tue, Wed, Thu
  c.count = 5;
  CHECK(queueDeficit(Resolution::Day, c) == 0);
  c.count = 3;
  CHECK(queueDeficit(Resolution::Day, c) == 2);
  QueueCoverage weeks;
  weeks.first_key = kToday - 28 - 3;  // Monday, five weeks of them
  weeks.last_key = kToday - 3;
  weeks.count = 4;
  CHECK(queueDeficit(Resolution::Week, weeks) == 1);
  CHECK(queueDeficit(Resolution::Hour1, weeks) == 0);
}

TEST(load_a_weekly_queue_is_not_behind_for_the_days_of_its_last_week) {
  World w;
  const EdgeKey e = w.edge(InstrumentKind::Company, "1");
  Offer weekly = daily(1, 1, 3650);
  weekly.gives = {Resolution::Week};
  Held held;
  QueueCoverage c;
  c.first_key = weekStart(kToday) - 7 * 519;
  c.last_key = weekStart(kToday);  // this week's bar, keyed by its Monday
  c.count = 520;
  held.queues[{e, Resolution::Week}] = c;
  CHECK(planFor(w, {need(e, Period::Year10)}, held, {}, {weekly}).empty());
  held.queues[{e, Resolution::Week}].last_key = weekStart(kToday) - 14;  // two weeks behind
  held.queues[{e, Resolution::Week}].count = 518;
  CHECK(planFor(w, {need(e, Period::Year10)}, held, {}, {weekly}).size() == 1);
}

TEST(load_the_record_is_kept_in_a_file_and_read_back) {
  World w;
  const EdgeKey e = w.edge(InstrumentKind::Company, "1");
  const std::string file = std::filesystem::temp_directory_path().string() + "/asked-test.sqlite";
  std::remove(file.c_str());
  Record record;
  QueueCoverage c;
  c.first_key = kToday - 90;
  c.last_key = kToday - 10;
  c.count = 60;
  record.answered({e, Resolution::Day, c, c, GapKind::End, kToday - 3, kToday, {1, std::chrono::seconds(0)}, kNow, kToday});  // found empty: a span
  CHECK(record.spans().size() == 1);
  {
    const auto store = openSqliteRecordStore(file);
    store->write({record.entries(), record.spans(), record.tallies()});
  }
  const RecordData back = openSqliteRecordStore(file)->read();
  CHECK(back.entries.size() == 1 && back.spans.size() == 1);
  Record restored;
  restored.restore(back.entries, back.spans, back.tallies);
  CHECK(restored.mark(e, Resolution::Day) && restored.mark(e, Resolution::Day)->answered == kNow && restored.mark(e, Resolution::Day)->deficit == record.mark(e, Resolution::Day)->deficit);
  CHECK(restored.spans() == record.spans());
  std::remove(file.c_str());
}

// ---- Goal::Everything ----

namespace {
Need everything(const EdgeKey & e, Resolution feed = Resolution::Day) { return Need{e, kDefaultPeriod, Tier::Background, Goal::Everything, feed}; }
Offer ranged(int id, int spanDays) {
  Offer o = daily(id, 1, spanDays);
  o.byRange = true;
  return o;
}
}  // namespace

TEST(load_everything_takes_the_offer_with_the_longest_span_and_wants_its_depth) {
  World w;
  const EdgeKey e = w.edge(InstrumentKind::Company, "1");
  const Offer shortOffer = daily(1, 1, 400), longOffer = daily(2, 5, 7000);
  // Nothing held: the longest span, though it costs more.
  auto tasks = planFor(w, {everything(e)}, {}, {}, {shortOffer, longOffer});
  CHECK(tasks.size() == 1 && tasks[0].offer == 1 && tasks[0].gaps[0].kind == GapKind::Reach);
  // A queue as deep as the longest span reaches, to the day: nothing is missing.
  Held held;
  held.daily(e, kToday - 6999, kToday);
  CHECK(planFor(w, {everything(e)}, held, {}, {shortOffer, longOffer}).empty());
  // A queue of a year is not deep: the whole window is asked for again.
  Held year;
  year.daily(e, kToday - 400, kToday);
  tasks = planFor(w, {everything(e)}, year, {}, {shortOffer, longOffer});
  CHECK(tasks.size() == 1 && tasks[0].offer == 1 && tasks[0].gaps[0].kind == GapKind::Reach);
  // The window for the period is met by the same queue: the goal is the depth, not the period.
  CHECK(planFor(w, {need(e, Period::Year)}, year, {}, {shortOffer, longOffer}).empty());
}

TEST(load_an_answer_that_reached_the_whole_gap_and_brought_part_of_it_leaves_nothing_older_to_ask_for) {
  World w;
  const EdgeKey e = w.edge(InstrumentKind::Company, "1");
  Held before, after;
  before.daily(e, kToday - 100, kToday);
  after.daily(e, kToday - 900, kToday);  // asked for 7000 days, given 900: that is all it has
  Record record;
  Answer a;
  a.edge = e;
  a.resolution = Resolution::Day;
  a.before = before.queues[{e, Resolution::Day}];
  a.after = after.queues[{e, Resolution::Day}];
  a.gap = GapKind::Reach;
  a.gap_from_day = kToday - 6999;
  a.gap_to_day = kToday - 101;
  a.empty.answers = 3;
  a.now = kNow;
  a.newest_day = kToday;
  a.reached = false;  // an offer that could not reach: asked again, not final
  CHECK(!record.answered(a));
  a.reached = true;
  CHECK(record.answered(a));
  CHECK(planFor(w, {everything(e)}, after, record, {daily(1, 1, 7000)}).empty());
}

TEST(load_everything_stops_at_the_start_of_a_history_once_the_provider_said_nothing_older_is_there) {
  World w;
  const EdgeKey e = w.edge(InstrumentKind::Company, "1");
  Held young;
  young.daily(e, kToday - 900, kToday);  // listed two and a half years ago
  Record record;
  const Offer deep = daily(1, 1, 7000);
  CHECK(planFor(w, {everything(e)}, young, record, {deep}).size() == 1);
  Offer o = deep;
  o.empty.answers = 1;
  Answer a;
  a.edge = e;
  a.resolution = Resolution::Day;
  a.before = a.after = young.queues[{e, Resolution::Day}];
  a.gap = GapKind::Reach;
  a.gap_from_day = kToday - 6999;
  a.gap_to_day = kToday - 901;
  a.empty = o.empty;
  a.now = kNow;
  a.newest_day = kToday;
  CHECK(record.answered(a));
  CHECK(planFor(w, {everything(e)}, young, record, {deep}).empty());
}

TEST(load_everything_walks_back_by_ranges_over_a_hole_and_ends_after_the_empty_run) {
  World w;
  const EdgeKey e = w.edge(InstrumentKind::Company, "1");
  Held held;
  const int64_t first = kToday - 800;
  held.daily(e, first, kToday);
  Record record;
  const Offer o = ranged(1, 365);
  // A walk starts below the first bar, by exactly one span.
  auto tasks = planFor(w, {everything(e)}, held, record, {o});
  CHECK(tasks.size() == 1);
  if (tasks.size() == 1) {
    const Gap & g = tasks[0].gaps[0];
    CHECK(g.kind == GapKind::Reach && g.ranged && g.to_day == first - 1 && g.from_day == first - 365);
  }
  // An offer that takes no range cannot walk.
  CHECK(planFor(w, {everything(e)}, held, record, {daily(2, 1, 365)}).empty());  // its window is all it can give, and the queue is deeper already
  // Each range found empty is recorded and the walk goes on below it, until the run of the empty is long enough.
  int64_t to = first - 1;
  int steps = 0;
  for (; steps < 20; steps++) {
    tasks = planFor(w, {everything(e)}, held, record, {o});
    if (tasks.empty()) break;
    const Gap g = tasks[0].gaps[0];
    CHECK(g.ranged && g.to_day == to);
    Answer a;
    a.edge = e;
    a.resolution = Resolution::Day;
    a.before = a.after = held.queues[{e, Resolution::Day}];
    a.gap = GapKind::Reach;
    a.gap_from_day = g.from_day;
    a.gap_to_day = g.to_day;
    a.empty.answers = 1;
    a.now = kNow;
    a.newest_day = kToday;
    a.walk = true;
    CHECK(record.answered(a));
    to = g.from_day - 1;
  }
  CHECK(steps == 6);  // 5 x 365 days is short of kWalkEmptyDays (1826), 6 is not
  CHECK(record.emptyRunBelow(e, Resolution::Day, first - 1) <= first - kWalkEmptyDays);
}

TEST(load_everything_passes_a_hole_in_an_old_history_and_goes_on_to_the_bars_below_it) {
  World w;
  const EdgeKey e = w.edge(InstrumentKind::Company, "1");
  Held held;
  const int64_t first = kToday - 800;
  held.daily(e, first, kToday);
  Record record;
  const Offer o = ranged(1, 365);
  Answer hole;  // the first range below the first bar: nothing in it
  hole.edge = e;
  hole.resolution = Resolution::Day;
  hole.before = hole.after = held.queues[{e, Resolution::Day}];
  hole.gap = GapKind::Reach;
  hole.gap_from_day = first - 365;
  hole.gap_to_day = first - 1;
  hole.empty.answers = 1;
  hole.now = kNow;
  hole.newest_day = kToday;
  hole.walk = true;
  CHECK(record.answered(hole));
  // The next range is below it, not the same one again.
  auto tasks = planFor(w, {everything(e)}, held, record, {o});
  CHECK(tasks.size() == 1 && tasks[0].gaps[0].to_day == first - 366);
  // Bars were found there: the queue's first bar moves down, and the walk goes on from it.
  held.daily(e, first - 366 - 200, kToday);
  tasks = planFor(w, {everything(e)}, held, record, {o});
  CHECK(tasks.size() == 1 && tasks[0].gaps[0].ranged && tasks[0].gaps[0].to_day == first - 366 - 200 - 1);
}

TEST(load_everything_asks_for_each_resolution_an_offer_gives) {
  World w;
  const EdgeKey e = w.edge(InstrumentKind::Company, "1");
  Offer o = daily(1, 1, 400);
  o.gives = {Resolution::Day, Resolution::Week};
  const auto tasks = planFor(w, {everything(e, Resolution::Day), everything(e, Resolution::Week)}, {}, {}, {o});
  CHECK(tasks.size() == 1 && tasks[0].edges.size() == 1);  // one request gives both: the edge is in it once
  Held held;
  held.daily(e, kToday - 399, kToday);
  const auto weekOnly = planFor(w, {everything(e, Resolution::Day), everything(e, Resolution::Week)}, held, {}, {o});
  CHECK(weekOnly.size() == 1 && weekOnly[0].gaps[0].feed == Resolution::Week);
}
