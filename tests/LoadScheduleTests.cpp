#include "TestFramework.h"
#include "load/Schedule.h"

// When the sources are loaded (load/Schedule.h): a clock the test moves, and no thread, sleep or source.
using namespace load;
using Millis = std::chrono::milliseconds;

namespace {

struct Time {
  int64_t steady = 5000;
  int64_t wall = 1'000'000'000'000;  // a multiple of 20 s
  Clock clock() {
    return {[this] { return steady; }, [this] { return wall; }};
  }
  void move(int64_t ms) {
    steady += ms;
    wall += ms;
  }
};

}  // namespace

TEST(schedule_loads_a_new_source_at_once_and_a_source_with_no_interval_once) {
  Time t;
  Schedule s(t.clock());
  const size_t a = s.add();
  CHECK(s.next(a) && s.next(a)->work == Work::Poll && s.next(a)->at == t.steady);
  s.polled(a, {});
  // What the poll found is filled in, and nothing else is scheduled.
  CHECK(s.next(a) && s.next(a)->work == Work::Backfill && s.next(a)->at == t.steady);
  s.backfilled(a, false, Millis(30000));
  CHECK(!s.next(a));
}

TEST(schedule_polls_again_after_the_interval_from_the_end_of_the_last) {
  Time t;
  Schedule s(t.clock());
  const size_t a = s.add();
  t.move(700);  // the load took this long
  s.polled(a, {Millis(10000), false, Millis(0)});
  s.backfilled(a, false, Millis(0));
  CHECK(s.next(a) && s.next(a)->work == Work::Poll && s.next(a)->at == t.steady + 10000);
}

TEST(schedule_fills_in_in_batches_until_there_is_no_more_and_a_poll_starts_it_again) {
  Time t;
  Schedule s(t.clock());
  const size_t a = s.add();
  s.polled(a, {Millis(600000), false, Millis(0)});
  for (int batch = 0; batch < 3; batch++) {
    const auto due = s.next(a);
    CHECK(due && due->work == Work::Backfill && due->at == t.steady);
    t.move(100);
    s.backfilled(a, batch < 2, Millis(30000));
    if (batch < 2) {
      CHECK(s.next(a) && s.next(a)->work == Work::Backfill && s.next(a)->at == t.steady + 30000);
      t.move(30000);
    }
  }
  CHECK(s.next(a) && s.next(a)->work == Work::Poll);  // done: only the next poll is left
  t.move(600000);
  s.polled(a, {Millis(600000), false, Millis(0)});
  CHECK(s.next(a) && s.next(a)->work == Work::Backfill && s.next(a)->at == t.steady);
}

TEST(schedule_puts_the_realtime_sources_on_the_grid_together) {
  Time t;
  Schedule s(t.clock(), Millis(20000));
  const size_t a = s.add(), b = s.add();
  t.move(3000);
  s.polled(a, {Millis(0), true, Millis(0)});
  t.move(4500);  // the second took longer
  s.polled(b, {Millis(0), true, Millis(0)});
  s.backfilled(a, false, Millis(0));
  s.backfilled(b, false, Millis(0));
  CHECK(s.next(a) && s.next(b));
  if (s.next(a) && s.next(b)) {
    CHECK(s.next(a)->work == Work::Poll && s.next(b)->work == Work::Poll);
    CHECK(t.wall + (s.next(a)->at - t.steady) - 0 == 1'000'000'000'000 + 20000);  // the multiple of the grid after both
    CHECK(s.next(a)->at - t.steady == 20000 - 7500);
    CHECK(s.next(b)->at - t.steady == 20000 - 7500);
  }
}

TEST(schedule_checks_every_interval_after_the_first_poll_and_apart_from_the_polls) {
  Time t;
  Schedule s(t.clock());
  const size_t a = s.add();
  CHECK(s.next(a)->work == Work::Poll);  // no check before the first poll
  s.polled(a, {Millis(600000), false, Millis(5000)});
  s.backfilled(a, false, Millis(0));
  auto due = s.next(a);
  CHECK(due && due->work == Work::Check && due->at == t.steady);
  s.checked(a, Millis(5000));
  due = s.next(a);
  CHECK(due && due->work == Work::Check && due->at == t.steady + 5000);
  t.move(5000);
  s.checked(a, Millis(5000));
  CHECK(s.next(a)->at == t.steady + 5000);
  // A later poll does not start the check over.
  t.move(1000);
  s.polled(a, {Millis(600000), false, Millis(5000)});
  s.backfilled(a, false, Millis(0));
  CHECK(s.next(a)->work == Work::Check && s.next(a)->at == t.steady - 1000 + 5000);
}

TEST(schedule_does_a_poll_before_a_backfill_when_both_are_due) {
  Time t;
  Schedule s(t.clock());
  const size_t a = s.add();
  s.polled(a, {Millis(1000), false, Millis(0)});
  s.backfilled(a, true, Millis(1000));
  t.move(1000);
  CHECK(s.next(a)->work == Work::Poll);
}

TEST(schedule_gives_each_poll_of_a_source_a_timer_of_its_own) {
  Time t;
  Schedule s(t.clock());
  const size_t a = s.add(3);  // three lists: every five minutes, every five minutes, once an hour
  // All due at the start, the first first.
  CHECK(s.next(a) && s.next(a)->work == Work::Poll && s.next(a)->poll == 0);
  s.polled(a, 0, {Millis(300000), false, Millis(0)});
  CHECK(s.next(a) && s.next(a)->poll == 1 && s.next(a)->at == t.steady - 0);
  s.polled(a, 1, {Millis(300000), false, Millis(0)});
  CHECK(s.next(a)->poll == 2);
  s.polled(a, 2, {Millis(3600000), false, Millis(0)});
  s.backfilled(a, false, Millis(0));
  // Then each by its own time: the two short ones, then after them the long one.
  CHECK(s.next(a)->poll == 0 && s.next(a)->at == t.steady + 300000);
  t.move(300000);
  s.polled(a, 0, {Millis(300000), false, Millis(0)});
  CHECK(s.next(a)->poll == 1 && s.next(a)->at == t.steady - 0);
  s.polled(a, 1, {Millis(300000), false, Millis(0)});
  s.backfilled(a, false, Millis(0));
  CHECK(s.next(a)->poll == 0 && s.next(a)->at == t.steady + 300000);
  t.move(3600000 - 300000);  // the hour is up for the third
  CHECK(s.next(a)->at <= t.steady);
}

TEST(schedule_a_refusal_holds_back_every_poll_of_the_source_and_not_the_others) {
  Time t;
  Schedule s(t.clock());
  const size_t a = s.add(2), b = s.add(1);
  s.polled(a, 0, {Millis(300000), false, Millis(0)});
  s.polled(a, 1, {Millis(300000), false, Millis(0)});
  s.polled(b, 0, {Millis(300000), false, Millis(0)});
  s.backfilled(a, false, Millis(0));
  s.backfilled(b, false, Millis(0));
  s.refused(a, Millis(900000));
  CHECK(s.next(a)->at == t.steady + 900000);
  CHECK(s.next(b)->at == t.steady + 300000);
  // A poll that is not read again stays so.
  const size_t c = s.add(1);
  s.polled(c, 0, {Millis(0), false, Millis(0)});
  s.backfilled(c, false, Millis(0));
  s.refused(c, Millis(900000));
  CHECK(!s.next(c));
}
