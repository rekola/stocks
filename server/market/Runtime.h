#pragma once

#include "market/Api.h"
#include "market/HistoryDriver.h"
#include "market/regime/BasketCollector.h"
#include "Sources.h"
#include "history/HistoryLoader.h"
#include "model/Store.h"
#include "source/Source.h"
#include "source/SourceRunner.h"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// What market-server is, as a class that main only starts (so that the tests run it on a scratch database with dummy sources): the Store, the
// sources that write into it, the loader and the driver that fetch the history of its edges, and the API that answers from it as it is.
//
//   STORE    made from the options the caller gives (market::storeOptionsOf: facts, summaries and bars in the database), restored in the background
//            (StoreOptions::Restore::InBackground). The API is up at once, so that a service manager can look at /health, which says
//            "restoring": true; /instruments and /summary are a 503 until the store is restored and its queues are in memory, since the API must not
//            answer from a half-restored store (a client would take an instrument that is not there yet for one that is gone). The sources and the
//            driver start then, and not before: what they say goes into the store that is served, and is served at once, with no restart.
//   SOURCES  a SourceRunner on the store: each source on a thread of its own, as in the application, and a source that throws is said and goes on
//            with its next load, and does not stop the others. A HistoryLoader with each source's history provider (HistoryProvider, addProvider),
//            driven by a HistoryDriver (one thread that wants the history of the edges, the largest first, for ever).
//   BASKET   a BasketCollector, where there is a basket and a feed: it writes the bars of the basket to the database beside the Store, not through it.
//   SAYS     one line each, through `log`, of what the sources and the loader say.
//   STOP     stop(): the API, the collector, the driver, the runner and the loader (a request in progress ends), then store->flush(), so that what the sources last
//            said is in the database. A server that is killed instead comes back with what was flushed before, which is everything the stores
//            wrote on their own threads up to then (the database is not corrupted by a kill: SQLite and MariaDB keep their transactions).
namespace market {

struct RuntimeOptions {
  std::string listen = "127.0.0.1";
  int port = 8080;
  std::function<void(const std::string &)> log;  // a line, without the newline
  HistoryLoader::Options loader;
  HistoryDriver::Options driver;
  Basket basket;                                   // whose bars are collected (into the store's `bars`); empty: none
  std::shared_ptr<BarFeed> basket_feed;            // where from; null: nothing is collected
  BasketCollector::Options collector;
  bool drive_history = true;                       // false: the loader is there and nothing wants history (the sources only)
  std::chrono::milliseconds realtime_period = std::chrono::seconds(20);
  // Called on the thread that starts the sources, once the store is restored and its queues are in memory, before they start (a test holds the
  // start here to look at a server that is restoring).
  std::function<void()> after_restore;
};

class Runtime {
 public:
  // Throws std::invalid_argument for a set of sources that cannot run together (two that write one dataset, one that supplies all data beside
  // another) and whatever the store's options throw. `store` is used as it is, apart from its restore, which is made InBackground.
  Runtime(StoreOptions store, std::vector<std::unique_ptr<Source>> sources, RuntimeOptions options);
  ~Runtime();  // stop(), if it was not called; a program calls stop() itself, which is where the result of the flush is said
  Runtime(const Runtime &) = delete;
  Runtime & operator=(const Runtime &) = delete;

  // Binds the API's address (a port of 0 takes a free one: port()). False, with `error`, where it cannot.
  bool bind(std::string & error);
  int port() const;
  // Serves the API on this thread until interrupt() or stop().
  void serve();
  // Ends serve() and nothing else: fit for a signal handler.
  void interrupt();
  // Stops everything, in the order above, and flushes. Idempotent.
  void stop();
  // Waits until what is written is on its way to the database (Store::flush); the server's kill-safety is "everything that was flushed".
  void flush();

  std::shared_ptr<Store> store() const { return store_; }
  // Restored, its queues in memory, and the sources started.
  bool ready() const { return ready_; }
  // The body of /health.
  std::string health() const;

 private:
  void start();  // the thread that waits for the restore and starts the sources

  RuntimeOptions options_;
  std::shared_ptr<BarStore> bars_;  // the store's, which the collector writes too
  std::shared_ptr<Store> store_;
  std::vector<SourceRunner::Status> initial_;  // what /health says of each source before the runner is there
  std::vector<std::unique_ptr<Source>> pending_;
  std::unique_ptr<ApiServer> api_;
  mutable std::mutex mutex_;  // the five below
  std::unique_ptr<HistoryLoader> loader_;
  std::unique_ptr<sources::StreamHandle> stream_;  // the loader's stream adapter's connections: ended before the loader goes
  std::unique_ptr<SourceRunner> runner_;
  std::unique_ptr<HistoryDriver> driver_;
  std::unique_ptr<BasketCollector> collector_;
  std::atomic<bool> ready_{false}, stopping_{false};
  std::once_flag stopped_;
  std::thread starter_;  // last: it starts in the constructor
};

}  // namespace market
