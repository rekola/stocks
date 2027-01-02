#pragma once

#include "history/HistoryProvider.h"
#include "load/Coordinator.h"
#include "load/Stream.h"
#include "model/Period.h"
#include "model/Store.h"
#include "source/Http.h"

#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// Loads price history on a thread of its own, for the edges that are wanted: a caller says which (want(): the rows on screen and a margin, most
// wanted first) and the load coordinator (load/Coordinator.h) decides what to ask for, paces, retries and remembers; this thread waits for its turns and
// asks the provider, the bars written to the store as they arrive. It is the object the Browser calls, a thin wrapper: the queue, the pacing and the
// record of what was asked are the coordinator's, and where the history is, how much of it a period needs and what an answer looks like are the
// provider's (HistoryProvider.h). Neither names a provider.
//
// What is asked of an edge is what the planner says (load/Planner.h) from the providers' offers, the coverage of the queues the store has (on the
// disk or in memory) and the record of what was asked: a queue that does not reach back over the period, that ends before the newest bar there
// should be, that has a hole inside, or whose last answer is older than the offer says it stays good. Only want() plans, so only the rows on screen
// and the margin are asked for, never in the background, and a row scrolled away is not. An answer that did not close its gap is not asked for
// again this session (and is counted towards the offer's EmptyAfter, in the record).
//
//   A batch is the first queued edge and, behind it in the queue, the next ones of the same provider and request, up to the offer's edgesPerRequest;
//   never two providers or two requests. Each edge has an outcome of its own, and what is remembered, retried, expired or refused is per edge.
//
//   Failures: Missing (a 404, any other 4xx) is remembered for the session for that edge. A refusal (403, 429) stops that provider for the
//   session, and not the others. No answer or a 5xx pauses the adapter for a minute, and the edge is asked for again afterwards.
class HistoryLoader {
 public:
  struct Options {
    std::chrono::milliseconds pause{500};            // between two requests
    std::chrono::milliseconds offline_pause{60000};  // after no answer
    // Before an edge that was answered "not ready" (Outcome::Later) is asked for again. Per edge: only that edge waits, and the others go on.
    // Long enough for a server to read a queue from its disk, short enough that the edge on the screen is not kept waiting.
    std::chrono::milliseconds later_pause{5000};
    // How long a provider that refused (403, 429) stays stopped; zero (the default): for the session, as the application has it. A program that runs
    // for weeks (the market-data server) lets it try again after this.
    std::chrono::milliseconds refusal_pause{0};
    // The time a queue's `fetched` is measured against, and the record's: the wall clock by default.
    std::function<TimestampMs()> clock;
    // Where the record of what was asked is kept between runs (none: only for the run). Written when the loader is idle and at least `record_interval`
    // after the last write, and when it ends.
    std::shared_ptr<load::RecordStore> record;
    std::chrono::milliseconds record_interval{10000};
  };
  // `changed` runs on the loader's thread after bars were written; a program hands it to the UI thread. `message` says
  // what went wrong (a refusal).
  HistoryLoader(std::shared_ptr<Store> store, std::unique_ptr<Http> http, Options options, std::function<void()> changed,
                std::function<void(std::string)> message = {});
  ~HistoryLoader();
  // Tells the thread to stop and cancels its request, without waiting (the destructor waits).
  void requestStop();
  HistoryLoader(const HistoryLoader &) = delete;
  HistoryLoader & operator=(const HistoryLoader &) = delete;

  // What is wanted now for `period`, most wanted first. It replaces what was wanted before: edges scrolled past are not
  // loaded. An edge with no provider, that its provider cannot load, has what the period needs in the store already, or asked
  // for it and failed or was answered, is left out.
  // The first `visible` of the edges are on the screen and the rest are the margin around it (a lower tier, which a busy provider serves after them).
  void want(const std::vector<EdgeKey> & edges, Period period = kDefaultPeriod, size_t visible = SIZE_MAX);
  // The same for a page that shows several periods at once: each edge for its own period (an edge may be in two).
  void wantEach(const std::vector<std::pair<EdgeKey, Period>> & edges, size_t visible = SIZE_MAX);
  // What is kept current whether or not it is shown (load/Watched.h): the holdings and the lists. After the rows, under their budget.
  void wantWatched(const std::vector<EdgeKey> & edges, Period period = kDefaultPeriod);
  // The server's goal: the whole history of every edge, in the order given (the coordinator's Goal::Everything, planned a slice at a time).
  void wantEverything(const std::vector<EdgeKey> & edges);

  // What is kept current by reading its price (the adapters' `Live` offers: Coordinator::wantLive); the first `visible` are on the screen. Nothing happens for an
  // edge whose adapter offers no such read.
  void wantLive(const std::vector<EdgeKey> & edges, size_t visible = SIZE_MAX);
  // An adapter that pushes prices (Source::streamAdapter): its channels are kept connected, and an edge a healthy channel carries is not read by polling
  // (a broken channel's edges are read at once, and their history's gap closed when it is back). Call once, before the adapter runs.
  void followStreams(std::shared_ptr<load::StreamAdapter>);
  // Channels that come and go with what is looked at (StreamOffer::max_extra), the most wanted first.
  void wantExtraChannels(const std::vector<std::string> &);
  // Where the stream adapter says what its connections do: any thread (it takes the loader's lock and wakes it). Valid after followStreams.
  load::StreamEvents & streamEvents();

  // What loads the history of one dataset's edges (a source hands one over: Source::historyProvider). A refusal stops that provider and
  // not the others.
  void addProvider(std::shared_ptr<HistoryProvider>);

  // Whether a provider's refusal has stopped it for this session.
  bool refused() const;
  // Whether something is queued or being loaded: what a chart that has too little history says it is waiting for.
  bool busy() const;
  // Blocks until nothing is queued or being loaded (for tests).
  void waitIdle();
  // The same, for at most `timeout`: whether it is idle. A program that must stop in time (the market-data server's history driver) waits in
  // slices of this and looks at its own stop between them.
  bool waitIdleFor(std::chrono::milliseconds timeout);

 private:
  void run();
  void keepRecord(bool force);  // the record to its store, if it changed and it is time (not under the lock)

  std::shared_ptr<Store> store_;
  std::unique_ptr<Http> http_;
  Options options_;
  std::function<void()> changed_;
  std::function<void(std::string)> message_;
  mutable std::mutex mutex_;
  std::condition_variable wake_, idle_;
  load::Coordinator coordinator_;  // under the lock, except what it fetches
  class LockedEvents;
  std::unique_ptr<load::StreamSession> streams_;        // under the lock
  std::unique_ptr<load::StreamEvents> stream_events_;   // what the adapter's threads call: takes the lock
  uint64_t wants_ = 0;             // how many times something was wanted or added: what a waiting thread wakes for
  bool stop_ = false;
  std::thread thread_;  // last: it starts in the constructor
};
