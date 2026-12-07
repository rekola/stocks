#include "load/Schedule.h"

#include <algorithm>

namespace load {

size_t Schedule::add(size_t polls) {
  timers_.push_back({std::vector<int64_t>(std::max<size_t>(1, polls), clock_.steady_ms()), kNone, kNone, false});
  return timers_.size() - 1;
}

std::optional<Due> Schedule::next(size_t source) const {
  const Timers & t = timers_.at(source);
  // On a tie the poll comes first, then the backfill: a poll may have found what the backfill is to fill in.
  std::optional<Due> best;
  const auto consider = [&](Work work, int64_t at, size_t poll = 0) {
    if (at != kNone && (!best || at < best->at)) best = Due{work, at, poll};
  };
  for (size_t i = 0; i < t.polls.size(); i++) consider(Work::Poll, t.polls[i], i);
  consider(Work::Backfill, t.backfill);
  consider(Work::Check, t.check);
  return best;
}

void Schedule::refused(size_t source, std::chrono::milliseconds back_off) {
  Timers & t = timers_.at(source);
  const int64_t until = clock_.steady_ms() + back_off.count();
  for (int64_t & at : t.polls)
    if (at != kNone) at = std::max(at, until);
}

void Schedule::polled(size_t source, size_t poll, const Pace & pace) {
  Timers & t = timers_.at(source);
  const int64_t now = clock_.steady_ms();
  int64_t & at = t.polls.at(poll);
  if (pace.grid && grid_.count() > 0) {
    // The next multiple of the period on the clock: the realtime sources start together, whatever each poll took.
    at = now + (grid_.count() - clock_.wall_ms() % grid_.count());
  } else {
    at = pace.interval.count() > 0 ? now + pace.interval.count() : kNone;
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
