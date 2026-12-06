#pragma once

#include "load/Coordinator.h"

#include <chrono>
#include <cstdint>
#include <optional>
#include <vector>

// When the sources that are read as a whole are loaded (plans/load-coordinator.md, "Polls and backfills"): the timing that used to be in each thread of
// the source runner, as a state machine with no thread, no sleep and no clock but the two it is given, so that it is tested with a clock the test moves. A
// source does three things on its own times:
//
//   a poll      its list is read, again `interval` after the end of the last read (the realtime sources: at the next multiple of the grid on the clock,
//               together, so that what they say is of one moment); no interval: once
//   a backfill  what a poll left to fill in (the details of the instruments it found), a batch at a time, again after the backfill's interval for as
//               long as the batch said there is more; set going by every poll, so that a poll that found instruments gets them filled in
//   a check     a cheap look, every `check` from the end of the last, after the first poll (whether a list is out of date, say)
//
// The runner does the work on a thread for each source (a read blocks, and one that is slow must not hold up the others) and tells the schedule how it went.
// What a poll writes to a queue (today's bar) is not a history answer, and none of this writes the record.
namespace load {

// What a source says of its timing after a poll.
struct Pace {
  std::chrono::milliseconds interval{0};  // the next poll, from the end of this one; zero: not again
  bool grid = false;                      // on the grid of the clock with the other realtime sources, and not by `interval`
  std::chrono::milliseconds check{0};     // how often to look, once the first poll is over; zero: never
};

enum class Work : uint8_t { Poll, Backfill, Check };

struct Due {
  Work work = Work::Poll;
  int64_t at = 0;  // steady ms: not before
};

class Schedule {
 public:
  explicit Schedule(Clock clock, std::chrono::milliseconds grid = std::chrono::seconds(20)) : clock_(std::move(clock)), grid_(grid) {}

  // A source, in the order they are given: its first poll is due now. Returns its number.
  size_t add();
  // What the source does next, and not before when; none when nothing is scheduled (a source that polls once and has nothing to fill in).
  std::optional<Due> next(size_t source) const;
  // A poll ended (however it went): when the next is, and a backfill is due now if none is scheduled; the check starts with the first.
  void polled(size_t source, const Pace &);
  // A batch of the backfill ended: another after `again` if there is more, else it waits for the next poll.
  void backfilled(size_t source, bool more, std::chrono::milliseconds again);
  // A check ended: the next after `again`.
  void checked(size_t source, std::chrono::milliseconds again);

 private:
  static constexpr int64_t kNone = INT64_MAX;
  struct Timers {
    int64_t poll = 0, backfill = kNone, check = kNone;
    bool checking = false;
  };
  Clock clock_;
  std::chrono::milliseconds grid_;
  std::vector<Timers> timers_;
};

}  // namespace load
