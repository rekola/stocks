#pragma once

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
// What the loader asks of an edge is a request: an id the provider defines (a period's, or one for all of them), the same
// id for the periods that share one. An edge and a request are asked for once per session, again only once the request has expired.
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
  // What an edge needs for the period on the screen.
  struct Need {
    int request = 0;      // which request gives it
    bool stored = false;  // the store has that already (in memory, or the summary has it on the disk: loaded before, or from elsewhere): not asked for until it has expired
    TimestampMs fetched = 0;  // when what it has was fetched (milliseconds UTC; 0: not known), so that the loader can tell it has expired
  };
  // Waits the loader's pause between two requests of one load; false if the loader is stopping and the load is to return.
  using Wait = std::function<bool()>;

  virtual ~HistoryProvider() = default;
  // The code of the dataset whose edges it loads.
  virtual std::string dataset() const = 0;
  // The codes of every dataset whose edges it loads: the one above, unless it serves more (a provider that loads by an id that several
  // datasets share).
  virtual std::vector<std::string> datasets() const { return {dataset()}; }
  // What the edge needs for `period`; none if it cannot load the edge (it has not what it needs of it).
  virtual std::optional<Need> need(const Snapshot &, const EdgeKey &, Period) const { return Need{}; }
  // How long a loaded request stays good before a wanted edge is asked for again; zero (the default): once per session.
  virtual std::chrono::milliseconds lifetime(int /*request*/) const { return std::chrono::milliseconds(0); }
  // How long a window of bars the summary keeps of each queue of `resolution` for this dataset, measured back from the queue's last bar (not from
  // the clock): the provider knows what its requests give and the periods that use them. None: no queue of that resolution is kept. Unless it
  // says otherwise it is the longest period that Period.cpp lists for the resolution.
  virtual std::optional<std::chrono::seconds> keep(Resolution resolution) const { return defaultKeep(resolution); }
  // Loads the request: writes its bars to the store, and what else it learns of the instrument.
  virtual Outcome load(Store &, Http &, const EdgeKey &, int request, const Wait &) = 0;
  // How many edges of one request `loadBatch` takes at most. 1 (the default): the provider loads one edge at a time.
  virtual size_t batchSize() const { return 1; }
  // Loads the request for several edges of this provider (at most `batchSize()`, all of the same request), and gives each an outcome, in the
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
  // The wait after a request of its own, if longer than the loader's.
  virtual std::chrono::milliseconds pause() const { return std::chrono::milliseconds(0); }
};
