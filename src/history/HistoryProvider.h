#pragma once

#include "load/Adapter.h"
#include "model/Period.h"
#include "model/Store.h"
#include "source/Http.h"

#include <chrono>
#include <functional>
#include <optional>
#include <string>
#include <vector>

// What loads the history of the edges of one dataset: the one place that knows where that history is (its endpoints, headers, formats
// and how much of it a period needs). A source hands its own to the program (Source::historyProvider); the history loader queues the edges
// that are wanted, the ones on the screen first, paces, retries and remembers (the coordinator, load/Coordinator.h), and asks the provider for
// them on a thread of its own. Nothing there names a provider.
//
// What the loader asks of an edge is a request: an id the provider defines (its offer's). What a provider can give is declared as data, its
// offers (load/Offer.h); the planner (load/Planner.h) decides from them, the coverage of the store and the record of what was asked which
// requests to make, so a provider never decides what to ask for or when.
class HistoryProvider : public load::Adapter {
 public:
  // What happened to an edge (load/Adapter.h).
  using Outcome = load::Outcome;
  using Wait = load::Wait;

  virtual ~HistoryProvider() = default;
  // `id` of an offer is the request `load` is called with. What the planner reads of the rest is in load/Adapter.h; a provider whose datasets or edges
  // change may answer `offers()` differently from one plan to the next. `needFor`: a fund's NAV is daily, so its day and week are the quarter's bars.
  // `keep`: unless it says otherwise it is the longest period that Period.cpp lists for the resolution.
  // Loads the request: writes its bars to the store, and what else it learns of the instrument.
  virtual Outcome load(Store &, Http &, const EdgeKey &, int request, const Wait &) = 0;
  // Loads the request for several edges of this provider (at most the offer's `edgesPerRequest`, all of the same request), and gives each an outcome, in the
  // order of `edges`: what `load` does for one, and each edge is then retried, remembered, expired or refused on its own. The default loads them
  // one by one with `load`, waiting between two, so a provider that does not batch needs nothing of this. A batch has one pause after it,
  // as a load has.
  virtual std::vector<Outcome> loadBatch(Store & store, Http & http, const std::vector<EdgeKey> & edges, int request, const Wait & wait) {
    std::vector<Outcome> outcomes;
    for (const EdgeKey & edge : edges) {
      if (!outcomes.empty() && outcomes.back() == Outcome::Refused) {  // a refusal stops the provider: the rest are not asked
        outcomes.push_back(Outcome::Refused);
        continue;
      }
      if (!outcomes.empty() && !wait()) {  // the loader is stopping
        outcomes.push_back(Outcome::Offline);
        continue;
      }
      outcomes.push_back(load(store, http, edge, request, wait));
    }
    return outcomes;
  }
  // The offer's request, for the edges: what the coordinator calls (load/Adapter.h).
  std::vector<Outcome> fetch(Store & store, Http & http, const load::Offer & offer, const std::vector<EdgeKey> & edges, const std::vector<load::Range> &, const Wait & wait) final {
    return loadBatch(store, http, edges, offer.id, wait);
  }
};
