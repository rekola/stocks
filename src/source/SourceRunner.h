#pragma once

#include "load/Schedule.h"
#include "source/Source.h"

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <functional>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

// Runs sources, each on a thread of its own, and again whenever one of them asks to be refreshed (its refreshInterval, from the end of its last load).
// When is decided by load::Schedule (load/Schedule.h), which is tested alone; the threads are only what waits and does the work. Its callbacks run on that thread: a program hands them to the UI
// thread (cellui's ThreadInbox). The runner says each source's `timeliness()` as a fact of its datasets. The sources that are realtime are loaded again
// all at once, every `realtimePeriod` on the clock (at the multiples of it since the epoch, so that what they say is of the same moment and they
// can be compared), and not by their own intervals. Stops, even in the middle of a load or a request, and joins when destroyed.
class SourceRunner {
 public:
  SourceRunner(std::shared_ptr<Store> store, std::vector<std::unique_ptr<Source>> sources, std::function<void()> onChanged,
               std::function<void(std::string)> onMessage, std::chrono::milliseconds realtimePeriod = std::chrono::seconds(20));
  ~SourceRunner();
  SourceRunner(const SourceRunner &) = delete;
  SourceRunner & operator=(const SourceRunner &) = delete;

  // Blocks until every source has finished: which is never while one of them refreshes, so then only the destructor
  // ends it.
  void wait();

  // What the runner knows of each source, in the order they were given: for a program that says how its sources are doing (the market-data
  // server's /health).
  struct Status {
    std::string name;
    std::vector<std::string> datasets;  // the codes it writes
    std::optional<int64_t> last_load;   // UTC seconds when its last load that did not throw came back; none until there is one
    std::string error;                  // what the last load threw ("" if it did not: a later load that does not throw clears it)
    std::string message;                // the last thing the source said through its listener (a failure it handled itself, a note); "" until it says one
    std::optional<int64_t> message_at;  // UTC seconds when it said it
  };
  std::vector<Status> status() const;

 private:
  class Listener;
  std::atomic<bool> stop_{false};
  load::Schedule schedule_;  // when each source loads, fills in its details and checks: under `mutex_`
  std::vector<std::unique_ptr<Http>> https_;  // one a source, cancelled by the destructor
  std::mutex mutex_;
  std::condition_variable wake_;
  std::vector<std::thread> threads_;
  mutable std::mutex status_mutex_;
  std::vector<Status> status_;
};

// "working" (its last load came back without an error and it has said nothing since), "trouble" (its last load threw, or it said something after
// its last good load) or "waiting" (it has not finished a load yet): the status page of the application and the server's /sources say the same.
const char * sourceState(const SourceRunner::Status & status);
