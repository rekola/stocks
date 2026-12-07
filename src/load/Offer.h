#pragma once

#include "model/Period.h"
#include "model/Store.h"

#include <chrono>
#include <functional>
#include <string>
#include <vector>

// What an adapter can give, declared as data (plans/load-coordinator.md): the planner (Planner.h) reads offers and decides what to ask for,
// when and in what batches; an adapter only says how to ask and how to read the answer. Nothing here names a provider.
namespace load {

// How long what an offer gives stays good.
struct Freshness {
  enum class Kind { Lasts, Settled, Live };
  Kind kind = Kind::Settled;
  std::chrono::seconds good{0};  // Lasts: how long after an answer it is asked for again
  static Freshness settled() { return {Kind::Settled, std::chrono::seconds(0)}; }  // history that does not change: never asked for again for staleness
  static Freshness live() { return {Kind::Live, std::chrono::seconds(0)}; }        // read by polling (Coordinator::wantLive), never planned as history
  static Freshness lasts(std::chrono::seconds s) { return {Kind::Lasts, s}; }
};

// Freshness from the lifetime an adapter's options give: zero is settled (asked for again only when a gap says so).
inline Freshness freshnessOf(std::chrono::milliseconds lifetime) {
  return lifetime.count() <= 0 ? Freshness::settled() : Freshness::lasts(std::chrono::duration_cast<std::chrono::seconds>(lifetime + std::chrono::milliseconds(999)));
}
inline std::chrono::seconds days(int64_t n) { return std::chrono::seconds(n * 86400); }

// When an answer with nothing for a span counts as "there is nothing there" (a delisting, a market shut for a reason no one told us of).
struct EmptyAfter {
  int answers = 3;                  // how many answers that had nothing for the span
  std::chrono::seconds cutoff{0};   // an answer counts only once the missing session has been over this long (a provider that publishes late)
};

struct Offer {
  int id = 0;                                   // the adapter's own number for the request
  std::vector<std::string> datasets;            // the codes of the datasets whose edges it can load
  // Whether it can load this edge (it has the id it asks by: an order book, a symbol, an identifier; the kind of instrument it is for).
  // None: every edge of the datasets.
  std::function<bool(const Snapshot &, const EdgeKey &)> serves;
  std::vector<Resolution> gives;                // the resolutions an answer holds (a request may give several, and a coarser one than asked)
  std::vector<Period> fills;                    // the periods whose needs it may be used for; empty: any period that reads what it gives
  std::chrono::seconds span{0};                 // how far back from the newest bar an answer reaches (zero: one bar, today's)
  bool byRange = false;                         // a date range can be asked for; otherwise the answer is always the whole window of `span`
  size_t edgesPerRequest = 1;                   // how many edges one request takes
  std::chrono::milliseconds pause{0};           // the wait after a request of this offer, if longer than the coordinator's
  int perMinute = 0;                            // the rate the provider publishes, in requests a minute (zero: none is published, the pause is the rate)
  int cost = 1;                                 // a relative cost of one request: the planner takes the cheapest offer that does the job
  Freshness freshness;                          // how long what it gives stays good
  // A `Live` offer (what is read by asking, an edge's price): the least time between two reads of one edge, and whether the reads of all its edges fall on the grid
  // of the clock (the multiples of `interval` since the epoch, so that the prices of the realtime sources are of one moment) and not `interval` after the last.
  // Such an offer gives no bars (`gives` is empty): it is never planned as history, and it writes what a poll writes (the quote, the day's bar).
  std::chrono::milliseconds interval{0};
  bool onGrid = false;
  EmptyAfter empty;                             // when nothing for a span is "there is nothing"
  int adapter = 0;                              // which adapter declared it (the coordinator's number; ids are only unique within one adapter)
};

// Whether the offer is for the dataset of `edge`.
bool servesDataset(const Offer &, const EdgeKey &);
// Whether the offer may load the edge for the period: its dataset, `serves`, `fills`.
bool usable(const Offer &, const Snapshot &, const EdgeKey &, Period);

}  // namespace load
