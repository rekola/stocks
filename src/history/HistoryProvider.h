#pragma once

#include "load/Offer.h"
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
// that are wanted, the ones on the screen first, paces, retries and remembers, and asks the provider for each, one at a time, on its own
// thread. The loader names no provider.
//
// What the loader asks of an edge is a request: an id the provider defines (its offer's). What a provider can give is declared as data, its
// offers (load/Offer.h); the planner (load/Planner.h) decides from them, the coverage of the store and the record of what was asked which
// requests to make, so a provider never decides what to ask for or when.
class HistoryProvider {
 public:
  enum class Outcome {
    Ok,       // bars were written (or there are none to write): the request is done
    Missing,  // the provider has nothing for this edge: it is not asked again this session
    Refused,  // the provider has refused (403, 429): it is not asked again this session, for any edge
    Offline,  // no answer from the provider: the edge is asked for again after a pause. Where every edge of a batch is Offline the provider is not
              // answering, and the loader pauses all its requests (offline_pause); an Offline edge among others that were answered is only
              // asked for again, after the same pause, and nothing else waits for it
    Later,    // the provider answered, and this edge's data is not ready (on the provider's disk, not in its memory yet): the edge goes to the back of
              // the queue, after the edges wanted before it, and is not asked for again before `later_pause`. Nothing else is delayed. A
              // provider that returns it gives the edge up itself after a few tries (it is asked for again for ever otherwise)
  };
  // Waits the loader's pause between two requests of one load; false if the loader is stopping and the load is to return.
  using Wait = std::function<bool()>;

  virtual ~HistoryProvider() = default;
  // The code of the dataset whose edges it loads.
  virtual std::string dataset() const = 0;
  // The codes of every dataset whose edges it loads: the one above, unless it serves more (a provider that loads by an id that several
  // datasets share).
  virtual std::vector<std::string> datasets() const { return {dataset()}; }
  // What it can give, one offer for each kind of request (load/Offer.h): `id` is the request `load` is called with. Asked again whenever the loader
  // plans, so a provider whose datasets or edges change may answer differently. None (the default): nothing is loaded.
  virtual std::vector<load::Offer> offers() const { return {}; }
  // The period a need for `period` is, for an edge of this provider: where a period's own queues are not what the provider gives (a fund's NAV is
  // daily, so its day and week are the quarter's bars). The period itself by default.
  virtual Period needFor(const Snapshot &, const EdgeKey &, Period period) const { return period; }
  // How long a window of bars the summary keeps of each queue of `resolution` for this dataset, measured back from the queue's last bar (not from
  // the clock): the provider knows what its requests give and the periods that use them. None: no queue of that resolution is kept. Unless it
  // says otherwise it is the longest period that Period.cpp lists for the resolution.
  virtual std::optional<std::chrono::seconds> keep(Resolution resolution) const { return defaultKeep(resolution); }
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
  // What went wrong with parts of the last answers, in words, taken (and forgotten) by the loader after each batch and said through its
  // message: an edge whose part of an answer could not be read, which the provider counted as missing and went on. Empty by default.
  virtual std::vector<std::string> takeNotices() { return {}; }
};
