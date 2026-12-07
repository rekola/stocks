#include "load/Record.h"

#include <algorithm>
#include <limits>

namespace load {

namespace {
constexpr int64_t kForever = std::numeric_limits<int64_t>::max();
constexpr int64_t kNever = std::numeric_limits<int64_t>::min();

// The weekdays (Monday to Friday) among the days `a`..`b`, both counted.
int64_t weekdaysBetween(int64_t a, int64_t b) {
  if (b < a) return 0;
  const int64_t weeks = (b - a + 1) / 7;
  int64_t n = weeks * 5;
  for (int64_t d = a + weeks * 7; d <= b; d++)
    if (weekday(d) < 5) n++;
  return n;
}
}  // namespace

int64_t dayOfKey(Resolution r, int64_t key) { return isDateResolution(r) ? key : dayNumberOfInstant(instantOfSlot(r, key)); }

uint32_t queueDeficit(Resolution r, const QueueCoverage & c) {
  if (c.count == 0 || c.last_key < c.first_key) return 0;
  int64_t expected = 0;
  if (r == Resolution::Day) expected = weekdaysBetween(c.first_key, c.last_key);
  else if (r == Resolution::Week)
    expected = (c.last_key - c.first_key) / 7 + 1;
  else
    return 0;
  return expected > static_cast<int64_t>(c.count) ? static_cast<uint32_t>(expected - static_cast<int64_t>(c.count)) : 0;
}

std::optional<Mark> Record::mark(const EdgeKey & edge, Resolution r) const {
  const auto it = marks_.find({edge, r});
  if (it == marks_.end()) return std::nullopt;
  return it->second;
}

bool Record::empty(const EdgeKey & edge, Resolution r, int64_t from_day, int64_t to_day) const {
  return std::any_of(spans_.begin(), spans_.end(), [&](const EmptySpan & s) {
    if (s.edge != edge || s.resolution != r) return false;
    // A span that is open at one end is about the queue's end as it was: nothing newer than that last bar, nothing older than that first one. A bar
    // that has come since moves the end, and what lies past it was not asked for.
    if (s.to_day == kForever) return s.from_day == from_day;
    if (s.from_day == kNever) return s.to_day == to_day;
    return s.from_day <= from_day && s.to_day >= to_day;
  });
}

int64_t Record::emptyRunBelow(const EdgeKey & edge, Resolution r, int64_t day) const {
  int64_t low = day + 1;
  for (bool moved = true; moved;) {
    moved = false;
    for (const EmptySpan & s : spans_) {
      if (s.edge != edge || s.resolution != r || s.to_day == kForever || s.to_day < low - 1) continue;
      if (s.from_day == kNever) return kNever;
      if (s.from_day < low) {
        low = s.from_day;
        moved = true;
      }
    }
  }
  return low;
}

bool Record::answered(const Answer & a) {
  Mark m;
  m.answered = a.now;
  if (a.after && a.after->count > 0) {
    m.has_bars = true;
    m.first_key = a.after->first_key;
    m.last_key = a.after->last_key;
    m.deficit = queueDeficit(a.resolution, *a.after);
  }
  marks_[{a.edge, a.resolution}] = m;

  // Did it bring what it was for? Only End and Reach can come back with nothing: a Hole moves the mark, and a Stale window is replaced whole.
  if (a.gap != GapKind::End && a.gap != GapKind::Reach) return false;
  const bool end = a.gap == GapKind::End;
  const bool had = a.before && a.before->count > 0, has = m.has_bars;
  const bool progress = has && (!had || (end ? m.last_key > a.before->last_key : m.first_key < a.before->first_key));
  const bool walk = a.walk && !end;
  const int64_t at = walk ? a.gap_from_day : !had ? 0 : end ? a.before->last_key : a.before->first_key;
  // The newest session there should be a bar for is the one that has been over for the provider's hours; a day not yet over is not missing.
  if (end) {
    const bool over = a.now >= (a.newest_day - kUnixEpochDayNumber + 1) * 86400 + a.empty.cutoff.count();
    if ((over ? a.newest_day : a.newest_day - 1) <= (had ? dayOfKey(a.resolution, a.before->last_key) : kNever)) return false;
  }
  auto tally = std::find_if(tallies_.begin(), tallies_.end(), [&](const Tally & t) { return t.edge == a.edge && t.resolution == a.resolution && t.gap == a.gap; });
  if (progress) {
    if (tally != tallies_.end()) tallies_.erase(tally);
    if (!a.reached || end || walk) return false;
    // A request that reached the whole gap and brought only part of it: the provider has no more, and nothing is older than what it gave.
    spans_.push_back({a.edge, a.resolution, kNever, dayOfKey(a.resolution, m.first_key) - 1});
    return true;
  }
  if (tally == tallies_.end() || tally->at_key != at) {
    if (tally != tallies_.end()) tallies_.erase(tally);
    tallies_.push_back({a.edge, a.resolution, a.gap, at, 0});
    tally = tallies_.end() - 1;
  }
  if (++tally->count < std::max(1, a.empty.answers)) return false;
  tallies_.erase(tally);
  // Nothing newer than the last bar; nothing older than the first.
  EmptySpan span{a.edge, a.resolution, 0, 0};
  if (walk) {  // a range asked for, and nothing in it: only that range
    span.from_day = a.gap_from_day;
    span.to_day = a.gap_to_day;
  } else if (end) {
    span.from_day = had ? dayOfKey(a.resolution, a.before->last_key) + 1 : a.gap_from_day;
    span.to_day = kForever;
  } else {
    span.from_day = kNever;
    span.to_day = had ? dayOfKey(a.resolution, a.before->first_key) - 1 : a.gap_to_day;
  }
  spans_.push_back(span);
  return true;
}

void Record::expire(const EdgeKey & edge) {
  for (auto & [key, mark] : marks_)
    if (key.edge == edge) mark.answered = 0;
}

void Record::observe(const EdgeKey & edge, Resolution r, const QueueCoverage & c) {
  const auto it = marks_.find({edge, r});
  if (it == marks_.end()) return;
  it->second.deficit = std::min(it->second.deficit, queueDeficit(r, c));
}

std::vector<Record::Entry> Record::entries() const {
  std::vector<Entry> out;
  out.reserve(marks_.size());
  for (const auto & [k, m] : marks_) out.push_back({k.edge, k.resolution, m});
  return out;
}

void Record::restore(std::vector<Entry> entries, std::vector<EmptySpan> spans, std::vector<Tally> tallies) {
  marks_.clear();
  for (Entry & e : entries) marks_[{e.edge, e.resolution}] = e.mark;
  spans_ = std::move(spans);
  tallies_ = std::move(tallies);
}

}  // namespace load
