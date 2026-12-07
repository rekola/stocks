#pragma once

#include "load/Offer.h"
#include "model/Dates.h"
#include "model/Summary.h"

#include <optional>
#include <unordered_map>
#include <vector>

// The record of what was asked (plans/load-coordinator.md). A queue's `fetched` says when the queue last changed, not when a history request was
// answered (a list writing today's bar changes it every few minutes), so the coordinator keeps its own record, per edge and resolution, written when
// a history answer comes. It holds plain data so that it can be kept where the data is (the summary file in the app, the catalog on the server) and
// read back at the start; a restart plans from it as from the coverage.
namespace load {

// What was found missing, and of which kind.
enum class GapKind : uint8_t { None, Reach, End, Hole, Stale };

// The weekdays between a daily queue's first and last bar that have no bar (the weeks, for a weekly queue); 0 for any other resolution, whose
// holes are not looked for. Read from the coverage alone, so a queue that is only on the disk is checked without being read.
uint32_t queueDeficit(Resolution, const QueueCoverage &);
// The day number of a key of the resolution (the day of a slot).
int64_t dayOfKey(Resolution, int64_t key);

// What the last answer of a history offer left for a queue.
struct Mark {
  Timestamp answered = 0;     // when it came (UTC seconds): the record's time, never the queue's `fetched`
  bool has_bars = false;      // the queue had bars after it
  int64_t first_key = 0;      // the keys of the first and last bar then
  int64_t last_key = 0;
  uint32_t deficit = 0;       // the queue's deficit then, accepted as it is: what the market's holidays and the provider's own holes come to
};

// A span in days that was asked for and found empty: nothing there to be had. Open at one end where the edge of the span moves (nothing newer than
// the last bar, nothing older than the first), so the same fact is not asked for again as the days go.
struct EmptySpan {
  EdgeKey edge;
  Resolution resolution = Resolution::Day;
  int64_t from_day = 0, to_day = 0;
  friend bool operator==(const EmptySpan &, const EmptySpan &) = default;
};

// An answer, as the record is told of it.
struct Answer {
  EdgeKey edge;
  Resolution resolution = Resolution::Day;
  std::optional<QueueCoverage> before, after;  // the queue's coverage when the request was planned, and after the answer
  GapKind gap = GapKind::None;                 // what the request was for
  int64_t gap_from_day = 0, gap_to_day = 0;    // the days it was for (End and Reach: the days missing at the end, or before the first bar)
  EmptyAfter empty;                            // the offer's rule for nothing
  Timestamp now = 0;
  int64_t newest_day = 0;                      // the newest day there should be a bar for
  bool walk = false;                           // a Reach that asked for the range gap_from_day..gap_to_day below the oldest bar: found empty, only that range is
  bool reached = false;                        // the offer's span covered the whole gap: what it gave is all there is, so a Reach that brought some bars but not the days asked for found nothing older
};

class Record {
 public:
  std::optional<Mark> mark(const EdgeKey &, Resolution) const;
  // A history answer for a queue: the mark moves to the queue as it is after it (and with it the accepted deficit, so the same hole is not seen
  // again). An answer that did not bring what the gap was for counts towards `EmptyAfter`; the span then goes to the empty spans. Returns whether
  // it did.
  bool answered(const Answer &);
  // The queue's deficit has fallen (the window moved past an old holiday): the mark's falls with it, so that a later hole is measured from what is
  // there now. Never raised.
  void observe(const EdgeKey &, Resolution, const QueueCoverage &);
  // What was asked of an edge is not to be trusted (a stream that broke may have lost what it was to say): every mark of it is as old as can be, so that
  // what a history offer says stays good for a time is asked for again. What was found empty stays so.
  void expire(const EdgeKey &);
  // Whether the days `from`..`to` of the queue are found empty (no bars to be had).
  bool empty(const EdgeKey &, Resolution, int64_t from_day, int64_t to_day) const;
  // The oldest day of the run of days found empty that ends at `day` (closed spans that join, or one open to the past: the numeric minimum); `day` + 1 if
  // `day` itself is not found empty. How far a walk back has gone without finding a bar.
  int64_t emptyRunBelow(const EdgeKey &, Resolution, int64_t day) const;

  // What is kept (to be written where the data is), and the way back.
  struct Entry {
    EdgeKey edge;
    Resolution resolution = Resolution::Day;
    Mark mark;
  };
  struct Tally {  // answers so far that had nothing for a kind of gap, at the queue's last (or first) key
    EdgeKey edge;
    Resolution resolution = Resolution::Day;
    GapKind gap = GapKind::None;
    int64_t at_key = 0;
    int count = 0;
  };
  std::vector<Entry> entries() const;
  const std::vector<EmptySpan> & spans() const { return spans_; }
  const std::vector<Tally> & tallies() const { return tallies_; }
  void restore(std::vector<Entry>, std::vector<EmptySpan>, std::vector<Tally>);

 private:
  struct Key {
    EdgeKey edge;
    Resolution resolution;
    friend bool operator==(const Key &, const Key &) = default;
  };
  struct KeyHash {
    size_t operator()(const Key & k) const { return hashCombine(std::hash<EdgeKey>()(k.edge), static_cast<size_t>(k.resolution)); }
  };
  std::unordered_map<Key, Mark, KeyHash> marks_;
  std::vector<EmptySpan> spans_;
  std::vector<Tally> tallies_;
};

}  // namespace load
