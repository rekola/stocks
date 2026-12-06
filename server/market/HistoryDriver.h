#pragma once

#include "history/HistoryLoader.h"
#include "model/Period.h"
#include "model/Store.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// What wants the history on the server, which has no screen to say which rows are on it (the application's loader is told by the browser,
// HistoryLoader::want). A thread that goes through the edges of the Store in batches and, for each period, says to the loader what it wants:
// the loader and the providers decide what is stored and what is asked (the providers' offers and the planner, load/Planner.h), so an edge that is full costs no
// request, one that the provider has no more of (Missing) is not asked again, and one that went stale is asked for again once its provider's
// lifetime says it has. This class knows no provider and holds no rule about when an edge is due: it only offers every edge, again and again,
// until it is stopped. (The load coordinator of plans/load-coordinator.md will replace it with the server's goal, "everything, then gapless".)
//
//   ORDER   the edges whose base instrument has the `market-cap` fact, the largest first, then the rest in the order the store lists them, so
//           that the important instruments have their history first. Taken again at the start of every sweep, so that an instrument a source
//           has found since is in it.
//   PACE    at most `batch` edges at a time: for each period the loader is given the batch (want() replaces what it was wanted before, so the
//           driver waits until the loader has done with a period's batch before it names the next), and the loader makes its requests one at a
//           time with its own pause between them. After a sweep over every edge it waits `sweep_pause` and starts another, for ever.
//   STOP    stop() ends it within `slice` (the wait for the loader is in slices of that), whatever the loader is doing.
class HistoryDriver {
 public:
  struct Options {
    size_t batch = 300;                               // edges wanted at once ("a few hundred")
    std::chrono::milliseconds sweep_pause{5 * 60 * 1000};  // between the end of a sweep over all the edges and the next
    std::chrono::milliseconds empty_pause{5000};      // the same after a sweep over no edge at all (the sources have not found any yet)
    std::chrono::milliseconds slice{50};              // how often it looks at its stop while the loader works
    std::vector<Period> periods = {Period::Day, Period::Week, Period::Month, Period::Quarter, Period::Year, Period::Year3, Period::Year10};
    std::function<void(const std::string &)> log;     // one line for each sweep
  };
  HistoryDriver(std::shared_ptr<Store> store, HistoryLoader & loader, Options options);
  ~HistoryDriver();
  HistoryDriver(const HistoryDriver &) = delete;
  HistoryDriver & operator=(const HistoryDriver &) = delete;

  // Ends the thread (and waits for it). Idempotent.
  void stop();
  // How many sweeps over every edge there have been (for the tests and the log).
  uint64_t sweeps() const { return sweeps_; }

  // The edges of the snapshot in the order they are wanted: by the `market-cap` of the base instrument, the largest first (a tie, and the
  // edges that have none, in the order the store lists them).
  static std::vector<EdgeKey> order(const Snapshot &);

 private:
  void run();
  bool sleep(std::chrono::milliseconds);  // false if stopped

  std::shared_ptr<Store> store_;
  HistoryLoader & loader_;
  Options options_;
  std::atomic<uint64_t> sweeps_{0};
  std::mutex mutex_;
  std::condition_variable wake_;
  bool stop_ = false;
  std::thread thread_;  // last: it starts in the constructor
};
