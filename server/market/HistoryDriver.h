#pragma once

#include "history/HistoryLoader.h"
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
// HistoryLoader::want). The server's use of the load coordinator (load/Coordinator.h): one thread that says, sweep after sweep, that the goal
// is Everything, the whole history of every edge of the Store. The coordinator plans it (a slice of edges at a time, so a store of many thousands of
// edges costs no long plan), paces, retries and remembers (its record is in the database, so a restart does not ask again for what was
// answered); this class knows no provider and holds no rule about when an edge is due.
//
//   ORDER   the edges whose base instrument has the `market-cap` fact, the largest first, then the rest in the order the store lists them, so
//           that the important instruments have their history first. Taken again at the start of every sweep, so that an instrument a source
//           has found since is in it.
//   SWEEP   wantEverything() with that order; when the coordinator has nothing left to ask, `sweep_pause` and again (what went stale, or a
//           hole a source made, is due by then). After a sweep over no edge the pause is `empty_pause`.
//   STOP    stop() ends it within `slice` (the wait for the loader is in slices of that), whatever the loader is doing.
class HistoryDriver {
 public:
  struct Options {
    std::chrono::milliseconds sweep_pause{5 * 60 * 1000};  // between the end of a sweep over all the edges and the next
    std::chrono::milliseconds empty_pause{5000};      // the same after a sweep over no edge at all (the sources have not found any yet)
    std::chrono::milliseconds slice{50};              // how often it looks at its stop while the loader works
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
