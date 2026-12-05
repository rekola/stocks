#pragma once

#include "history/HistoryProvider.h"
#include "load/Planner.h"
#include "load/Record.h"
#include "load/RecordStore.h"
#include "model/Period.h"
#include "model/Store.h"
#include "source/Http.h"

#include <chrono>
#include <condition_variable>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class CountedHttp;

// One request of one edge: the edge and which of its provider's requests (an id the provider defines).
struct HistoryAsk {
  EdgeKey edge;
  int request = 0;
  friend bool operator==(const HistoryAsk &, const HistoryAsk &) = default;
};
template <>
struct std::hash<HistoryAsk> {
  size_t operator()(const HistoryAsk & a) const { return hashCombine(std::hash<EdgeKey>()(a.edge), static_cast<size_t>(a.request)); }
};

// Loads price history on a thread of its own, for the edges that are wanted: a caller says which (want(): the rows on screen and a
// margin, most wanted first) and the loader has the dataset's HistoryProvider load them, one request at a time with a pause between
// them, the bars written to the store as they arrive. A provider that loads several edges in one request (the offer's edgesPerRequest) is
// given the next wanted edges of the same request together, in the order they are wanted, so the edges on the screen are in the first batch. The loader only queues, paces, retries and remembers; where the history is, how
// much of it a period needs and what an answer looks like are the provider's (HistoryProvider.h), and it names none.
//
// What is asked of an edge is what the planner says (load/Planner.h) from the providers' offers, the coverage of the queues the store has (on the
// disk or in memory) and the record of what was asked: a queue that does not reach back over the period, that ends before the newest bar there
// should be, that has a hole inside, or whose last answer is older than the offer says it stays good. Only want() plans, so only the rows on screen
// and the margin are asked for, never in the background, and a row scrolled away is not. An answer that did not close its gap is not asked for
// again this session (and is counted towards the offer's EmptyAfter, in the record).
//
//   A batch is the first queued edge and, behind it in the queue, the next ones of the same provider and request, up to the provider's batch size;
//   never two providers or two requests. Each edge has an outcome of its own, and what is remembered, retried, expired or refused is per edge.
//
//   Failures: Missing (a 404, any other 4xx) is remembered for the session for that edge. A refusal (403, 429) stops that provider for the
//   session, and not the others. No answer or a 5xx pauses requests for a minute, and the edge is asked for again afterwards.
class HistoryLoader {
 public:
  using Ask = HistoryAsk;
  struct Options {
    std::chrono::milliseconds pause{500};            // between two requests
    std::chrono::milliseconds offline_pause{60000};  // after no answer
    // Before an edge that was answered "not ready" (Outcome::Later) is asked for again. Per edge: only that edge waits, and the others go on.
    // Long enough for a server to read a queue from its disk, short enough that the edge on the screen is not kept waiting.
    std::chrono::milliseconds later_pause{5000};
    // How long a provider that refused (403, 429) stays stopped; zero (the default): for the session, as the application has it. A program that runs
    // for weeks (the market-data server) lets it try again after this.
    std::chrono::milliseconds refusal_pause{0};
    // The time a queue's `fetched` is measured against; the wall clock by default.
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
  HistoryLoader(const HistoryLoader &) = delete;
  HistoryLoader & operator=(const HistoryLoader &) = delete;

  // What is wanted now for `period`, most wanted first. It replaces what was wanted before: edges scrolled past are not
  // loaded. An edge with no provider, that its provider cannot load, has what the period needs in the store already, or asked
  // for it and failed or was answered, is left out.
  void want(const std::vector<EdgeKey> & edges, Period period = kDefaultPeriod);

  // What loads the history of one dataset's edges (a source hands one over: Source::historyProvider). A refusal stops that provider and
  // not the others.
  void addProvider(std::shared_ptr<HistoryProvider>);

  // Whether a provider's refusal has stopped it for this session.
  bool refused() const;
  // Blocks until nothing is queued or being loaded (for tests).
  void waitIdle();
  // The same, for at most `timeout`: whether it is idle. A program that must stop in time (the market-data server's history driver) waits in
  // slices of this and looks at its own stop between them.
  bool waitIdleFor(std::chrono::milliseconds timeout);

 private:
  void run();
  // Loads one request of several edges of one provider (one edge for a provider that does not batch); returns whether bars were written.
  // `network` is set if a request was made (by the count of the requests that went through `counted_`, not by what the provider says);
  // `retries` are the asks that had no answer, in order.
  // `later` are the asks to be asked for again after `later_pause` (Outcome::Later, and an Offline edge among answered ones).
  bool loadBatch(const std::vector<Ask> & asks, bool & network, std::vector<Ask> & retries, std::vector<Ask> & later);
  // Whether the ask failed, or was answered without closing its gap: not asked again (under the lock).
  bool settled(const Ask &) const;
  // What an answer is told of: what the planner found missing for the ask, and the offer that was chosen for it (under the lock).
  struct Planned {
    load::Gap gap;
    Period period = kDefaultPeriod;
    std::shared_ptr<const load::Offer> offer;
  };
  // What the planner is told of the session (under the lock).
  load::Memory memory() const;
  // The adapter number the planner knows a provider by: its place in the list (under the lock); -1 for no provider.
  int adapterOf(const std::string & dataset) const;
  // The record, told of an answer that was Ok, and whether it closed its gap (under the lock).
  void answered(const Ask &, const Snapshot & before, const Snapshot & after, std::chrono::steady_clock::time_point now);
  Timestamp nowSeconds() const;
  std::shared_ptr<HistoryProvider> providerOf(const std::string & dataset) const;  // under the lock

  std::shared_ptr<Store> store_;
  std::unique_ptr<Http> http_;
  std::unique_ptr<CountedHttp> counted_;  // what the providers get: http_, counting the requests
  Options options_;
  std::function<void()> changed_;
  std::function<void(std::string)> message_;
  mutable std::mutex mutex_;
  std::condition_variable wake_, idle_;
  std::list<Ask> queue_;
  void saveRecord(bool force);  // the record to its store, if it changed (not under the lock)
  load::Record record_;
  bool record_dirty_ = false;
  std::chrono::steady_clock::time_point record_saved_{};  // what was asked and when, per edge and resolution (load/Record.h)
  std::unordered_map<Ask, Planned> planned_;  // what the planner said of the asks it queued
  std::unordered_set<Ask> failed_;  // the asks the provider has nothing for, or whose answer did not close their gap: not asked again this session
  std::unordered_set<Ask> loading_;  // the asks being loaded now: not yet done or failed, so want() must not queue them again
  std::vector<std::shared_ptr<HistoryProvider>> providers_;
  std::unordered_map<Ask, std::chrono::steady_clock::time_point> not_before_;  // the asks that wait for a time before they are asked again
  std::unordered_map<std::string, std::chrono::steady_clock::time_point> blocked_;  // the datasets whose provider has refused, and until when
  bool blocked(const std::string & dataset) const;  // under the lock: refused, and not yet let go (Options::refusal_pause)
  std::chrono::milliseconds extra_pause_{0};  // a provider's own, after its request (the loader's thread only)
  bool busy_ = false, stop_ = false;
  std::chrono::steady_clock::time_point offline_until_{};
  std::thread thread_;  // last: it starts in the constructor
};
