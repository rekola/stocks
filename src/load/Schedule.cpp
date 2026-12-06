#include "load/Schedule.h"

namespace load {

size_t Schedule::add() {
  timers_.push_back({clock_.steady_ms(), kNone, kNone, false});
  return timers_.size() - 1;
}

std::optional<Due> Schedule::next(size_t source) const {
  const Timers & t = timers_.at(source);
  // On a tie the poll comes first, then the backfill: a poll may have found what the backfill is to fill in.
  std::optional<Due> best;
  const auto consider = [&](Work work, int64_t at) {
    if (at != kNone && (!best || at < best->at)) best = Due{work, at};
  };
  consider(Work::Poll, t.poll);
  consider(Work::Backfill, t.backfill);
  consider(Work::Check, t.check);
  return best;
}

void Schedule::polled(size_t source, const Pace & pace) {
  Timers & t = timers_.at(source);
  const int64_t now = clock_.steady_ms();
  if (pace.grid && grid_.count() > 0) {
    // The next multiple of the period on the clock: the realtime sources start together, whatever each poll took.
    t.poll = now + (grid_.count() - clock_.wall_ms() % grid_.count());
  } else {
    t.poll = pace.interval.count() > 0 ? now + pace.interval.count() : kNone;
  }
  if (t.backfill == kNone) t.backfill = now;  // a poll may have found instruments to fill in
  if (!t.checking && pace.check.count() > 0) {
    t.checking = true;
    t.check = now;
  }
}

void Schedule::backfilled(size_t source, bool more, std::chrono::milliseconds again) {
  timers_.at(source).backfill = more ? clock_.steady_ms() + again.count() : kNone;
}

void Schedule::checked(size_t source, std::chrono::milliseconds again) {
  timers_.at(source).check = again.count() > 0 ? clock_.steady_ms() + again.count() : kNone;
}

}  // namespace load
