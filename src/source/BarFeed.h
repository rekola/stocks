#pragma once

#include "model/Types.h"
#include "source/Http.h"

#include <chrono>
#include <functional>
#include <optional>
#include <string>
#include <vector>

// The bars of one symbol at one resolution, straight from a provider: for what collects bars on purpose and keeps them in a BarStore, beside the
// Store and its history loader (HistoryProvider.h), which are for the rows of a table. Whoever asks names no provider; the adapter is made in src/Sources.cpp.
struct BarRequest {
  std::string symbol;         // the exchange's ticker ("XLK") of a US-listed instrument, or a currency pair as its two codes ("EURUSD")
  bool currencyPair = false;
  Resolution resolution = Resolution::Day;
  std::optional<Timestamp> from;  // the bars from this instant on; none: as far back as the provider has them
  Timestamp now = 0;              // the instant of asking: a bar that has not ended by it is not given
};

struct BarAnswer {
  // Ascending, one per key. A daily bar is adjusted for splits and dividends; an intraday one is as it was given. Null, unfinished and misplaced bars are left out.
  // The hourly bars of a US session start at half past and are keyed by the hour they start in.
  std::vector<Candle> bars;
  std::vector<int64_t> adjustments;  // the days (day numbers) of the splits and dividends the answer tells of: daily bars got before one are out of date
};

class BarFeed {
 public:
  enum class Outcome {
    Ok,       // an answer, which may hold no bar
    Missing,  // the provider does not have it
    Invalid,  // an answer that is not what was asked for: other bars than the resolution's, or not readable
    Refused,  // the provider turns requests away: ask nothing for a while
    Offline,  // no answer
    Stopped   // `wait` said so
  };
  // Waits; false if whoever asks is stopping.
  using Wait = std::function<bool(std::chrono::milliseconds)>;

  virtual ~BarFeed() = default;
  // Blocks. `error` says why for anything but Ok.
  virtual Outcome fetch(Http &, const BarRequest &, const Wait &, BarAnswer &, std::string & error) = 0;
};
