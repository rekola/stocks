#pragma once

#include "history/HistoryProvider.h"
#include "model/Period.h"

#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <string>
#include <vector>

// The bars of the market-data server (server/market, docs/market-server.md): the one place of the application that knows its /summary, its
// parameters and its JSON. The server is read-only and has the bars of every dataset it ingested, under the dataset that wrote them, so this
// provider serves every dataset the server has (datasets(): what /instruments said, set by the source that read it), and answers for up to
// kBatch edges in one request: GET /summary?edge=ID,ID,...&resolution=R (Api.h: at most 100 edges a request).
//
// A request is the resolution a period's sparkline and change are drawn from (Period.h), so the periods that share one share a request:
//
//   day               5m and 1d    the day's 5-minute bars, and the daily bars its change is measured from (Period.h: readsOf)
//   week              1h and 1d    the hourly bars, and the daily ones the week falls back on where there are none
//   month, quarter    1d
//   year, 3y, 10y     1w
//
// What an answer says of an edge (Api.h), and what each case is:
//   its id is in "missing" (the server has no such edge)                    Missing
//   its part of the answer cannot be read (a column of the wrong length, an
//   unknown kind of queue): it is left out, said once through the loader      Missing; the other edges are written and answered as usual
//   in "instruments" with every queue the request asks for                    Ok
//   in "instruments" without a queue the request asks for                     Ok where the server cannot have it, else Later
//   the answer is no summary (not JSON, no "instruments" and "missing")       Later for every edge for the first kBadAnswers in a row, then Offline
//                                                                             (a proxy's page, a server starting); never counted against an edge
//   no answer, or a 5xx                                                       Offline for every edge: the loader stops its requests for a while
//   403, 429                                                                  Refused
//   400 (a bug of this client), any other 4xx (not a market server)           throws: said once, and the batch is Missing, since the same
//                                                                             request would be answered the same
//
// "Not loaded yet" and "the server has none" are told apart by /instruments, which says the latest bar the server holds of an edge in any queue
// (`last_bar_time`, memory or disk): a queue finer than every one received would have a last bar starting later than the latest received (the same
// instant only for a bar at midnight UTC), so where the server's latest bar is no later, the finer queue does not exist (a fund's NAV, a dataset ingested
// at 1d only) and what was written is all there is (Ok). Api.h has no coverage by resolution, which would say it of any queue; where it cannot be told, the edge is
// Later, and after kTries it is Ok if bars were written in the answer and Missing if not: an edge whose bars were written is never Missing.
// That list can be minutes old, and an ingest in between adds intraday bars: a received bar that starts later than the latest bar /instruments said
// of the edge proves the list is out of date, and then nothing is known of the missing queue: the edge is Later (up to kListTries) and the source is
// asked to read /instruments again (takeListOutOfDate(), which its details loop polls), so that the next answer is judged against a current list.
//
// A queue of the server keeps the windows the model's defaultKeep says (Period.h), so keep() is that; and the server changes only when it
// ingests, so a request is good for a few minutes (lifetime). Nothing here ever asks another provider.
class MarketServerHistory : public HistoryProvider {
 public:
  enum Request : int { Intraday = 0, Hourly = 1, Daily = 2, Weekly = 3 };
  static constexpr size_t kBatch = 50;  // under the server's cap of 100 edges a request
  static constexpr int kTries = 3;      // how many times an edge listed without its queue is asked for before it is given up
  static constexpr int kListTries = 8;  // the same where the list of instruments is out of date: it is read again meanwhile, and the edge waits for it
  static constexpr int kBadAnswers = 3; // answers that are no summary, in a row, that are answered Later; after them Offline

  explicit MarketServerHistory(std::string baseUrl, std::chrono::milliseconds lifetime = std::chrono::minutes(5));

  // What /instruments said: the datasets the server has (the codes), and the latest bar it holds of each edge in any queue (its `last_bar_time`,
  // UTC seconds, by the edge's id), replacing what was said before.
  void setInstruments(std::vector<std::string> datasets, std::map<std::string, Timestamp> lastBars);
  std::vector<std::string> takeNotices() override;
  // Whether an answer showed that the list /instruments gave is out of date (a bar later than its latest bar of an edge): the source reads it again.
  bool takeListOutOfDate();

  std::string dataset() const override;
  std::vector<std::string> datasets() const override;
  std::optional<Need> need(const Snapshot &, const EdgeKey &, Period) const override;
  std::chrono::milliseconds lifetime(int) const override { return lifetime_; }
  std::optional<std::chrono::seconds> keep(Resolution) const override;
  size_t batchSize() const override { return kBatch; }
  Outcome load(Store &, Http &, const EdgeKey &, int request, const Wait &) override;
  std::vector<Outcome> loadBatch(Store &, Http &, const std::vector<EdgeKey> &, int request, const Wait &) override;

  // The request that feeds a period, and the resolutions it asks for (the first is the one its edges must have).
  static Request requestOf(Period);
  static std::vector<Resolution> resolutionsOf(int request);

 private:
  std::string url_;
  std::chrono::milliseconds lifetime_;
  mutable std::mutex mutex_;
  std::vector<std::string> datasets_;
  std::map<std::string, Timestamp> lastBars_;
  std::map<std::string, int> later_;  // how many times an edge and request were answered "not loaded yet", by "id request"
  std::vector<std::string> notices_;
  int badAnswers_ = 0;  // answers that were no summary, in a row
  std::atomic<bool> listOutOfDate_{false};
  std::string lastNotice_;

  void notice(const std::string &);
  // Counts the answers "not loaded yet" and gives an edge up after kTries (Ok where its bars were written, else Missing).
  void countTries(const std::vector<std::string> & ids, int request, std::vector<Outcome> & outcomes, const std::vector<bool> & written,
                  const std::vector<int> & limits);
};

// The id the API calls an edge by: the texts of its four keys joined by "/" (Api.h).
std::string marketServerEdgeId(const EdgeKey &);
