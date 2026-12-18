#pragma once

#include "load/Adapter.h"
#include "load/Planner.h"
#include "load/Record.h"
#include "load/RecordStore.h"

#include <array>
#include <chrono>
#include <deque>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

// The load coordinator (plans/load-coordinator.md): what the program loads, and when, decided in one place. It holds the queue of what the planner
// said, the pacing between requests, the retries, and what the session remembers (what is in flight, what an adapter said it has nothing for, who has
// refused, who is offline, which edges are "not ready"); it writes the record of what was asked as answers come.
//
// It is a state machine with no threads, no sleeps and no clock but the two it is given, so it is tested with dummy adapters and a clock the test moves:
//
//     want(edges, period)     what is wanted now: plans, and replaces the queue
//     next()                  the next batch to ask for, or the time at which to look again, or neither (nothing is queued)
//     fetch(batch, ...)       asks the adapter (touches nothing of the coordinator, so a caller may do it outside its lock)
//     finished(batch, ...)    what came of it: retries, waits, refusals, the record; says what to tell the user
//
// `run()` is those in a row, for a test or a program with no thread of its own to wait on. Not thread-safe: a caller that has threads holds a lock
// around everything but `fetch`.
namespace load {

struct Clock {
  std::function<int64_t()> steady_ms;       // milliseconds on a clock that only goes forward: what pacing is measured by
  std::function<TimestampMs()> wall_ms;     // milliseconds UTC: what the record and the plan are measured by
};
Clock systemClock();

struct CoordinatorOptions {
  std::chrono::milliseconds pause{500};            // between two requests
  std::chrono::milliseconds offline_pause{60000};  // after no answer
  // Before an edge that was answered "not ready" (Outcome::Later) is asked for again. Per edge: only that edge waits, and the others go on.
  std::chrono::milliseconds later_pause{5000};
  // How long an adapter that refused (403, 429) stays stopped; zero: for the session.
  std::chrono::milliseconds refusal_pause{0};
  std::shared_ptr<RecordStore> record;             // where the record is kept between runs (none: for the run only); read when the coordinator is made
  std::chrono::milliseconds record_interval{10000};
  size_t everything_slice = 300;                   // how many edges of what is wanted to the full are planned at a time
  // What share of an adapter's rate (requests a minute: the longer of the pauses, or what the offer publishes) each tier may use while a tier above it has
  // something queued for the same adapter. With nothing above it a tier takes the whole rate. At least one request a minute whatever the share.
  std::array<double, 4> share{1.0, 1.0, 0.5, 0.25};  // Visible, Margin, Watched, Background
};

// A request to make: the asks of one offer of one adapter, the most wanted first, at most the offer's `edgesPerRequest`.
struct Batch {
  int adapter = 0;
  std::shared_ptr<const Offer> offer;
  std::vector<Ask> asks;
  std::vector<Range> ranges;  // in step with `asks`: the days each is for, where the offer takes a range
  std::vector<EdgeKey> edges() const {
    std::vector<EdgeKey> out;
    for (const Ask & a : asks) out.push_back(a.edge);
    return out;
  }
};

// What `next()` says.
struct Next {
  std::optional<Batch> batch;      // ask for this now
  std::optional<int64_t> until;    // else: nothing can be asked before this time (steady, ms); none: nothing is queued
};

// What came of `fetch()`.
struct Fetched {
  std::vector<Outcome> outcomes;   // one for each ask: an adapter that said too few, or threw, has the rest missing
  bool network = false;            // a request was made (counted at the Http, not by what the adapter says)
  std::vector<std::string> notices;
  std::string failure;             // what an adapter that threw said
  std::shared_ptr<const Snapshot> before, after;  // the store as it was before the request and after it
};

// What `finished()` says to tell the user.
struct Report {
  bool wrote = false;              // bars were written: what shows them is drawn again
  std::vector<std::string> messages;
};

class Coordinator {
 public:
  Coordinator(std::shared_ptr<Store>, CoordinatorOptions, Clock = systemClock());

  // An adapter, and with it what the summary keeps of each queue of its datasets. The order they are added is the order a dataset's adapter is looked
  // for in (the first that serves it).
  void addAdapter(std::shared_ptr<Adapter>);

  // What is wanted now for `period`, most wanted first. It replaces what was wanted before: edges scrolled past are not loaded. The queues the rows need
  // are read from the disk, if they are not in memory (`Store::want`).
  // The first `visible` of the edges are on the screen, the rest are the margin around it (all of them visible by default).
  void want(const std::vector<EdgeKey> & edges, Period period, size_t visible = SIZE_MAX);
  // The same for a page that shows several periods at once (the top performers of a day, a month, a year): each edge for the period it is shown in, an
  // edge that is in two periods for both (what each reads is asked for). The first `visible` are on the screen. Replaces what was wanted before.
  void wantEach(const std::vector<std::pair<EdgeKey, Period>> & edges, size_t visible = SIZE_MAX);
  // What is kept current whether or not it is shown (`watchedEdges()`, Watched.h): planned after the rows, and under their budget. Replaces what was
  // watched before.
  void wantWatched(const std::vector<EdgeKey> & edges, Period period);
  // What is wanted to the full (`Goal::Everything`): every resolution the adapters give for these edges, as far back as they can give it, kept gapless.
  // Replaces what was wanted that way before, and does not touch what `want()` said. Planned again as answers come, so a walk back through ranges goes on
  // by itself until it is done. Nothing in the app calls it: the server's ingest does (plans/load-coordinator.md, step 7).
  void wantEverything(const std::vector<EdgeKey> & edges);

  // What was asked of these edges is no longer good (their stream broke and may have lost what it was to say): what the history offers say stays good for a
  // time is asked for again, the gap closed, after what is wanted now.
  void expire(const std::vector<EdgeKey> & edges);

  // What is kept current by reading its price (the offers with `Live` freshness): the first `visible` edges are Visible, the rest Margin, each read `interval`
  // after the last (or on the grid of the clock), at its adapter's rate and behind nothing: a price comes before the history. An edge the poll filter says no
  // to (a stream carries it) is not read. Replaces what was live before; a Live read writes what a poll writes and does not touch the record.
  void wantLive(const std::vector<EdgeKey> & edges, size_t visible = SIZE_MAX);
  // Whether an edge is to be read now: false while a healthy stream carries it (`Streams::shouldPoll`). Asked each time the live reads are planned.
  void setPollFilter(std::function<bool(const EdgeKey &)>);
  // These are to be read at once, whatever their interval (a stream that carried them broke: `StreamSession::takePollNow`).
  void pollNow(const std::vector<EdgeKey> &);

  Next next();
  Fetched fetch(const Batch &, Http &, const Wait &) const;
  Report finished(const Batch &, Fetched);
  // Everything in a row, for what has no thread to wait on: false when nothing was ready to ask (see `next()`).
  bool run(Http &, const Wait &, Report * report = nullptr);

  bool idle() const { return queue_.empty() && in_flight_.empty(); }  // nothing queued, nothing being asked
  bool refused() const;                                               // an adapter has refused and is stopped
  // The record, if it changed and it is time to keep it (`force`: whenever it changed).
  std::optional<RecordData> recordToKeep(bool force);
  const Record & record() const { return record_; }
  int64_t now() const { return clock_.steady_ms(); }

 private:
  struct Planned {
    Gap gap;
    Tier tier = Tier::Visible;
    std::shared_ptr<const Offer> offer;
    int adapter = 0;
  };
  int adapterOf(const std::string & dataset) const;
  int64_t readyAt(const Ask &) const;
  bool stopped(int adapter, int64_t now) const;
  Memory memory(int64_t now) const;
  void answered(const Ask &, const Planned &, const Snapshot & before, const Snapshot & after);
  // Plans what is wanted (the window and everything) and queues it: replacing the queue, or only adding what is not queued or being asked.
  void replan(bool replace);
  // Whether a tier may be asked for now: below the ceiling of its share of the adapter's rate, or with nothing above it queued for the adapter. If not,
  // `release` is when the oldest request that counts leaves the minute.
  bool allowed(const Ask &, Tier, int64_t now, int64_t & release) const;
  Tier tierOf(const Ask &) const;
  // Queues the live reads that are due, and says when the next one is (steady, ms; kForever: none).
  int64_t planLive(int64_t now);

  std::shared_ptr<Store> store_;
  CoordinatorOptions options_;
  Clock clock_;
  std::vector<std::shared_ptr<Adapter>> adapters_;
  Record record_;
  bool record_dirty_ = false;
  int64_t record_kept_ = INT64_MIN;
  std::vector<EdgeKey> window_edges_;                      // the last `want()`
  std::vector<Period> window_periods_;                     // the period of each of those, where `wantEach()` said (empty: all of `window_period_`)
  Period window_period_ = kDefaultPeriod;
  std::vector<EdgeKey> watched_;                           // the last `wantWatched()`
  Period watched_period_ = kDefaultPeriod;
  size_t window_visible_ = SIZE_MAX;
  std::unordered_map<int, std::deque<std::pair<int64_t, Tier>>> sent_;  // the requests of the last minute, by adapter (steady, ms)
  size_t everything_cursor_ = 0;                           // the first edge of the slice of `everything_` that is planned (Coordinator.cpp)
  std::vector<EdgeKey> everything_;                        // the last `wantEverything()`
  std::vector<EdgeKey> live_edges_;                        // the last `wantLive()`
  size_t live_visible_ = SIZE_MAX;
  std::function<bool(const EdgeKey &)> poll_filter_;
  std::unordered_map<Ask, TimestampMs, AskHash> live_last_;  // when each live read was last answered (wall, ms)
  std::list<Ask> queue_;
  std::unordered_map<Ask, Planned, AskHash> planned_;      // what the planner said of the asks it queued
  std::unordered_set<Ask, AskHash> in_flight_;
  std::unordered_set<Ask, AskHash> missing_;               // nothing to be had, or an answer that did not close its gap: not asked again this session
  std::unordered_map<Ask, int64_t, AskHash> not_before_;   // the asks that wait for a time (steady, ms)
  std::unordered_map<int, int64_t> stopped_until_;         // adapters that refused, and until when (INT64_MAX: for the session)
  std::unordered_map<int, int64_t> offline_until_;        // adapters waiting after a batch without an answer (steady, ms)
  int64_t next_at_ = INT64_MIN;                            // the pause after the last request
};

}  // namespace load
