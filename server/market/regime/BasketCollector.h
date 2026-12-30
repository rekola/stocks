#pragma once

#include "market/regime/Basket.h"
#include "model/BarStore.h"
#include "source/BarFeed.h"

#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// Collects the bars of the basket (Basket.h) into the BarStore, once after every session of the US exchanges, on a thread of its own: the finer the bars, the
// sooner the provider forgets them. It writes the BarStore and nothing else.
//
//   WHAT     each instrument at each of its resolutions is a series. A series is due when the last ended session is later than the one it was last asked after.
//   FROM     the open of the last day the store has bars of, so that day is written again whole; where the store has none of the last weeks, as far back as the feed goes.
//            All available history is also asked for on startup and weekly, to repair gaps behind the latest stored bar.
//   DAYS     The daily bars are adjusted for splits and dividends, which changes the old ones: they are got whole at the first round of a run, every seven days, and
//            when an answer tells of a split or a dividend later than the last whole answer. The intraday bars are stored as they came: a dividend
//            is a jump over the night in them, and so is a split between the bars stored before it and after.
//   SESSION  Intraday bars outside 09:30 to 16:00 in New York are not kept, a currency pair's either.
//   FAILS    No answer: the series stays due and is asked again after `retry`; three in a row end the round; the next round starts after the last attempted series. A refusal ends it for `refusal_pause`. An answer that is not
//            what was asked for, or none to be had, is said, nothing of it is kept, and the series is asked for again after the next session.
namespace market {

class BasketCollector {
 public:
  struct Options {
    std::chrono::seconds settle{30 * 60};  // from the end of a session until its bars are asked for: the prices are delayed, and the last ones corrected
    std::chrono::seconds poll{10 * 60};    // how often it looks whether a session has ended
    std::chrono::seconds retry{10 * 60};
    std::chrono::seconds refusal_pause{60 * 60};
    std::function<Timestamp()> clock;                 // UTC seconds; empty: the machine's
    std::function<void(const std::string &)> log;     // one line
  };
  struct Status {
    std::optional<Timestamp> last_round;  // when the last round that wrote bars ended
    size_t series = 0, due = 0;           // how many there are, and how many are waiting to be asked for
    std::string error;                    // what the last round could not do, empty where it did it all
  };

  // Starts nothing: start() does. A test calls collect() itself.
  BasketCollector(Basket, std::shared_ptr<BarStore>, std::shared_ptr<BarFeed>, std::unique_ptr<Http>, Options);
  ~BasketCollector();
  BasketCollector(const BasketCollector &) = delete;
  BasketCollector & operator=(const BasketCollector &) = delete;

  void start();
  // Ends the thread, and the request in progress. Idempotent.
  void stop();
  // One round over the series that are due; how long to wait before the next.
  std::chrono::seconds collect();
  Status status() const;

  // The last trading day whose session ended at least `settle` before `now` (a holiday counts as one: it is not known).
  static int64_t lastSession(Timestamp now, std::chrono::seconds settle);

 private:
  struct Series {
    size_t instrument = 0;
    Resolution resolution = Resolution::Day;
    int64_t asked = 0;  // the session it was last asked after; 0: not in this run
    int64_t whole = 0;  // the same for the last answer of all available bars
  };
  struct Round;
  Timestamp now() const;
  bool stopped() const;
  bool wait(std::chrono::milliseconds);  // false if stopped
  std::optional<Timestamp> resumeFrom(const EdgeKey &, Resolution, Timestamp now) const;
  BarFeed::Outcome fetch(Series &, int64_t session, Round &);

  Basket basket_;
  std::shared_ptr<BarStore> bars_;
  std::shared_ptr<BarFeed> feed_;
  std::unique_ptr<Http> http_;
  Options options_;
  std::vector<Series> series_;  // the thread's that collects
  size_t next_ = 0;             // next series after an interrupted round
  mutable std::mutex mutex_;    // the three below
  std::condition_variable wake_;
  bool stop_ = false;
  Status status_;
  std::thread thread_;
};

}  // namespace market
