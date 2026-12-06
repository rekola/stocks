#pragma once

#include "load/Offer.h"
#include "model/Period.h"
#include "model/Store.h"
#include "source/Http.h"

#include <functional>
#include <optional>
#include <string>
#include <vector>

// What the coordinator (Coordinator.h) knows of an adapter: what it offers, and one call that asks for some edges of one offer. The adapter does not
// queue, pace, retry, expire or remember (plans/load-coordinator.md): it says how to ask and how to read the answer.
namespace load {

enum class Outcome {
  Ok,       // bars were written (or there are none to write): the request is done
  Missing,  // the adapter has nothing for this edge: it is not asked again this session
  Refused,  // the adapter has refused (403, 429): it is not asked again this session, for any edge
  Offline,  // no answer from the adapter: the edge is asked for again after a pause. Where every edge of a batch is Offline the adapter is not
            // answering, and every request waits (offline_pause); an Offline edge among others that were answered is only asked for again, after the
            // same pause, and nothing else waits for it
  Later,    // the adapter answered, and this edge's data is not ready (on its disk, not in its memory yet): the edge goes to the back of the queue, after
            // the edges wanted before it, and is not asked for again before `later_pause`. Nothing else is delayed. An adapter that returns it gives the
            // edge up itself after a few tries (it is asked for again for ever otherwise)
};

// The days a request is for, when its offer takes a range (`Offer::byRange`): both ends, as day numbers. {0, 0}: no range, the offer's whole window.
struct Range {
  int64_t from_day = 0, to_day = 0;
};

// Waits the pause between two requests of one fetch; false if the coordinator is stopping and the fetch is to return.
using Wait = std::function<bool()>;

class Adapter {
 public:
  virtual ~Adapter() = default;
  // The code of the dataset whose edges it loads.
  virtual std::string dataset() const = 0;
  // The codes of every dataset whose edges it loads: the one above, unless it serves more.
  virtual std::vector<std::string> datasets() const { return {dataset()}; }
  // What it can give, one offer for each kind of request. Asked again whenever the coordinator plans, so an adapter whose datasets or edges change may
  // answer differently.
  virtual std::vector<Offer> offers() const { return {}; }
  // The period a need for `period` is, for an edge of this adapter: where a period's own queues are not what it gives. The period itself by default.
  virtual Period needFor(const Snapshot &, const EdgeKey &, Period period) const { return period; }
  // How long a window of bars the summary keeps of each queue of `resolution` for this dataset, measured back from the queue's last bar. None: no queue
  // of that resolution is kept.
  virtual std::optional<std::chrono::seconds> keep(Resolution resolution) const { return defaultKeep(resolution); }
  // Asks for the edges (at most the offer's `edgesPerRequest`) with the offer: writes what it gets to the store, and says what happened to each, in the
  // order of `edges`. `ranges` is in step with `edges`: the days each is wanted for, where the offer takes a range (else {0, 0}).
  virtual std::vector<Outcome> fetch(Store &, Http &, const Offer &, const std::vector<EdgeKey> & edges, const std::vector<Range> & ranges, const Wait &) = 0;
  // What went wrong with parts of the last answers, in words, taken (and forgotten) after each fetch.
  virtual std::vector<std::string> takeNotices() { return {}; }
};

}  // namespace load
