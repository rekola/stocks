#pragma once

#include "source/BarFeed.h"
#include "source/YahooSession.h"

#include <memory>

// Yahoo Finance's bars of 1 and 5 minutes, an hour and a day, from the chart endpoint (YahooChart.h). How far back it goes, as measured in December
// 2026: 1-minute bars 30 days, in requests of at most 8 days each; 5-minute bars 60 days and hourly ones 730, where a `range` counts trading
// days and dates (period1) calendar days, so a range reaches further; daily bars all there are, but only when asked for by dates: `range=max`
// gives months. An answer says the size of its bars (`dataGranularity`), and one of another size than asked for is refused.
//
// It keeps a session of its own (its own pace, and a refusal that it forgets when told to ask again) and not the one of YahooSource: that one's refusal
// lasts as long as the program, and bars that are not collected in time are lost.
class YahooBars : public BarFeed {
 public:
  explicit YahooBars(YahooPace pace = defaultPace());
  static YahooPace defaultPace();

  Outcome fetch(Http &, const BarRequest &, const Wait &, BarAnswer &, std::string & error) override;

  // One chart response, its bars added to `answer` (a key that is there already is replaced by the later one). Ok, Missing or Invalid.
  static Outcome parse(const std::string & body, const BarRequest &, BarAnswer & answer, std::string & error);
  // What is asked for a request, in order: what follows the `?` of each chart.
  static std::vector<std::string> queries(const BarRequest &);

 private:
  YahooPace pace_;
  std::unique_ptr<YahooSession> session_;
};
