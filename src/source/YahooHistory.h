#pragma once

#include "history/HistoryProvider.h"
#include "model/Period.h"
#include "source/YahooSession.h"

#include <chrono>
#include <memory>
#include <string>
#include <vector>

// Yahoo Finance's history for the edges that are wanted (the screen and its margin), from the same chart endpoint as YahooSource: the one place that
// knows how to ask it for them, through the session the adapter's fill shares, so that the two keep one pace (YahooSession.h). Two requests:
//  - the DAILY one (request 1): a year of daily bars with dividends and splits, for an edge that has no daily queue (or one older than its lifetime), whatever the
//    period. A placeholder quote is not a queue: an edge that has only that has none. It is also the first answer for the edge of an entry that has no edge.
//  - the WEEKLY one (request 0), `range=10y&interval=1wk` (about 520 weekly bars, 20-30 KB), for the 3 and 10 years, once the edge has its daily queue.
// The ticker is the listing's symbol. A 404 (any other 4xx) is Missing, a refusal (403, 429) Refused, and no answer or a 5xx Offline.
class YahooHistory : public HistoryProvider {
 public:
  static constexpr int kWeekly = 0, kDaily = 1;
  explicit YahooHistory(std::shared_ptr<YahooSession> session = std::make_shared<YahooSession>()) : session_(std::move(session)) {}

  std::string dataset() const override;
  std::vector<load::Offer> offers() const override;
  // The daily queue first, whatever the period: the row's price, change and trace are made of it (Yahoo has no intraday bars, so the day and the week
  // are its too). Only a queue counts as having it; the placeholder quote that an entry starts with is not data.
  Period needFor(const Snapshot &, const EdgeKey &, Period) const override;
  Outcome load(Store &, Http &, const EdgeKey &, int request, const Wait &) override;
  // No pause of its own: the session paces every request, and the loader's own pause comes on top.

  // The weekly bars of one chart response, oldest first, each keyed by the first day of its week. False, with `error` set, when the
  // body is not a chart with candles.
  static bool parse(const std::string & json, std::vector<Candle> & bars, std::string & error);

 private:
  std::shared_ptr<YahooSession> session_;
};
