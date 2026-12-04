#pragma once

#include "model/Types.h"
#include "source/Http.h"

#include <chrono>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_set>

// What the Yahoo adapter's two ways of asking share for the session: the one pace, the refusal and the tickers Yahoo has none of. Whoever asks
// for a chart (the history loader, for the edges on the screen; the adapter's own slow fill) asks through this, so that neither keeps a pace of
// its own and a refusal stops both. All the numbers are here, in one place.
inline constexpr int kYahooRequestsPerSecond = 4;       // the requests of both together: the on-demand ones and the fill
inline constexpr size_t kYahooPassLimit = 2000;         // the requests of one pass of the fill (about eight minutes); an application left open all week asks for at most this every refresh
inline constexpr std::chrono::hours kYahooRefresh{6};   // from the end of a pass to the next
inline constexpr std::chrono::hours kYahooLifetime{24}; // a daily dataset is stale a day after it was fetched

struct YahooPace {
  std::chrono::milliseconds interval{1000 / kYahooRequestsPerSecond};  // between any two requests
  // After a request for the screen the fill waits this long, so that the next one of the loader (which pauses between its requests) goes first.
  std::chrono::milliseconds demandHold{1000};
  size_t passLimit = kYahooPassLimit;
  std::chrono::milliseconds refresh = kYahooRefresh;
  std::chrono::milliseconds lifetime = kYahooLifetime;
  std::string range = "1y";                  // how far back the daily chart asks
  std::function<int64_t()> clock;            // milliseconds, steady: what the pace is measured by (a test's own); empty: the machine's
  std::function<TimestampMs()> wall;         // milliseconds UTC: what a queue's `fetched` is measured against; empty: the machine's
};

class YahooSession {
 public:
  // Waits `d`; false if whoever waits is stopping.
  using Sleep = std::function<bool(std::chrono::milliseconds)>;
  explicit YahooSession(YahooPace pace = {});

  const YahooPace & pace() const { return pace_; }
  TimestampMs now() const;                 // the wall clock
  static bool sleepFor(std::chrono::milliseconds);  // the default Sleep: the machine's

  // Waits for the turn of a request and takes it. One for the screen (`onDemand`) takes the next turn; the fill waits for its turn and for the
  // screen's to be over. False: stopped (`sleep` said so) or refused.
  bool acquire(bool onDemand, const Sleep & sleep);

  // A refusal (403, 429) stops both for the session.
  void refuse();
  bool refused() const;
  // A ticker Yahoo has none of (404, no data): not asked again this session.
  void missing(const std::string & ticker);
  bool isMissing(const std::string & ticker) const;

  enum class Answer { Ok, Missing, Refused, Offline, Stopped };
  // One chart: `query` is what follows the `?`. Tries the second host when the first does not answer; each try takes a turn. `body` is the
  // answer on Ok, `error` the reason on Offline.
  Answer chart(Http &, const std::string & ticker, const std::string & query, bool onDemand, const Sleep &, std::string & body, std::string & error);

 private:
  int64_t steady() const;

  YahooPace pace_;
  mutable std::mutex mutex_;
  int64_t nextTurn_ = 0;
  int64_t lastDemand_ = -1;
  int demandWaiting_ = 0;
  bool refused_ = false;
  std::unordered_set<std::string> missing_;
};
