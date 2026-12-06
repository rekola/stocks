#pragma once

#include "load/Need.h"
#include "load/Offer.h"
#include "load/Record.h"

#include <functional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// The planner (plans/load-coordinator.md): a pure function from what is wanted, what is held, what was asked and what the adapters offer to the
// requests to make. No threads, no clock but the one it is given, no store but the coverage it is shown.
namespace load {

// What is held: the coverage of a queue, on the disk or in memory alike.
using CoverageView = std::function<std::optional<QueueCoverage>(const EdgeKey &, Resolution)>;
// The day number of the newest bar there should be for an edge. Until a market calendar exists (plans/calendars.md) it is the day of the edge's quote
// where it has one, and today only where it has none; a calendar replaces it for good.
using NewestBar = std::function<int64_t(const EdgeKey &)>;
NewestBar newestFromQuotes(const Snapshot &, Timestamp now);
CoverageView coverageOf(const Snapshot &);

// A queue is behind the newest bar when more than this many calendar days are missing, so a weekend or one holiday is not a gap.
inline constexpr int64_t kEndTolerance = 3;
// How many weekdays more than the mark's a daily queue may lack before it has a hole inside (Easter's Friday and Monday and any single holiday
// go through); a weekly queue's is one week.
inline constexpr uint32_t kDailyHoleTolerance = 2;
inline constexpr uint32_t kWeeklyHoleTolerance = 1;
// A walk back through ranges (`Goal::Everything`, an offer that takes a range) ends when this many days below the oldest bar were asked for and found empty,
// so a hole in an old history is recorded and passed, and the start of one is not looked for for ever.
inline constexpr int64_t kWalkEmptyDays = 1826;
// How many days an offer's span must reach past a gap.
inline constexpr int64_t kSpanMargin = 3;

// One edge asked for one request and one offer: what the session remembers by (the edge and the adapter's own number).
struct Ask {
  EdgeKey edge;
  int adapter = 0;
  int offer = 0;
  friend bool operator==(const Ask &, const Ask &) = default;
};
struct AskHash {
  size_t operator()(const Ask & a) const { return hashCombine(hashCombine(std::hash<EdgeKey>()(a.edge), static_cast<size_t>(a.adapter)), static_cast<size_t>(a.offer)); }
};
struct NeedKey {
  EdgeKey edge;
  Period period = kDefaultPeriod;
  friend bool operator==(const NeedKey &, const NeedKey &) = default;
};
struct NeedKeyHash {
  size_t operator()(const NeedKey & k) const { return hashCombine(std::hash<EdgeKey>()(k.edge), static_cast<size_t>(k.period)); }
};

// What the session remembers that is not in the record (the coordinator keeps it; the planner only reads it).
struct Memory {
  std::unordered_set<Ask, AskHash> in_flight;      // being asked now
  std::unordered_set<Ask, AskHash> missing;        // the adapter said it has nothing: not asked again this session
  std::unordered_set<NeedKey, NeedKeyHash> unmet;  // no offer could meet it: not planned again this session
  std::unordered_set<int> stopped;                 // adapters that refused: nothing is planned for them
  std::unordered_map<EdgeKey, Timestamp> not_before;  // edges answered "not ready": they wait a time of their own and nothing else does
  Timestamp offline_until = 0;                     // no answer lately: every task waits
};

// How deep a queue is wanted: `days` back from the newest bar, with `slack` days that the first bar may be later (a Reach is not seen within it); `walk`
// (the span of the offers that take a range, in days) is non-zero where the history is walked back by ranges, and then there is no depth to reach but
// the empty run below the first bar.
struct Depth {
  int64_t days = 0;
  int64_t slack = 0;
  int64_t walk = 0;
};
// What is missing for a need, by the rules in order: reach, the end, a hole inside, staleness. `feed` is the queue it was found in.
struct Gap {
  GapKind kind = GapKind::None;
  Resolution feed = Resolution::Day;
  int64_t from_day = 0, to_day = 0;  // the days missing
  bool ranged = false;               // a walk back: only an offer that takes a range can be asked, for exactly these days
  Depth depth;                       // how deep the queue was wanted, for judging the answer against the same
};

struct Task {
  size_t offer = 0;               // the index into the offers the planner was given
  std::vector<EdgeKey> edges;     // at most the offer's edgesPerRequest, the most wanted first
  Tier tier = Tier::Visible;      // the highest tier among them
  Timestamp not_before = 0;       // the earliest time to ask (0: now)
  std::vector<Gap> gaps;   // what each edge's request is for, in step with `edges` (an answer is judged against it)
  std::vector<Tier> tiers; // the tier each edge is wanted in, in step with `edges`
};

// Where a need's queue stands: the gap of one feed of its period (`None`: that feed meets the need). Staleness is judged against `fresh`.
Gap gapOf(const EdgeKey &, Period, Resolution feed, const CoverageView &, const Record &, const NewestBar &, const Freshness & fresh, Timestamp now);

Gap gapBetween(const EdgeKey &, Resolution feed, Depth, const CoverageView &, const Record &, const NewestBar &, const Freshness & fresh, Timestamp now);

// Whether the offer may load the edge, for any period: its dataset and `serves`.
bool usableFor(const Offer &, const Snapshot &, const EdgeKey &);

std::vector<Task> plan(const std::vector<Need> &, const Snapshot &, const CoverageView &, const Record &, const std::vector<Offer> &, const Memory &,
                       const NewestBar &, Timestamp now);

}  // namespace load
