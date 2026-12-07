#pragma once

#include "model/Group.h"
#include "model/Store.h"
#include "history/HistoryProvider.h"
#include "load/Stream.h"
#include "source/Http.h"

#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <vector>

// What a source tells whoever runs it. Called on the source's thread.
class SourceListener {
 public:
  virtual ~SourceListener() = default;
  virtual void changed() {}                  // the store has new data
  virtual void message(const std::string &) {}  // something to show: a failure, a note
  virtual bool cancelled() const { return false; }  // true: stop soon
  // Waits `d` between two requests; false if the source was cancelled, before or during the wait, and is to return now.
  // The default sleeps; a runner wakes it when it stops.
  virtual bool pause(std::chrono::milliseconds d) {
    if (cancelled()) return false;
    std::this_thread::sleep_for(d);
    return !cancelled();
  }
};

// One part of what a source reads, on a timer of its own: a discovery list that is priced once a day beside one that is read every few minutes.
struct SourcePoll {
  std::string name;
  std::chrono::milliseconds interval{0};  // read again this long after the end of the last read; zero: once
};
enum class PollResult { Done, Refused };  // Refused: the provider refused (403, 429): the source's other polls wait too

// A data adapter: reads one provider and writes what it finds into the store, as its own dataset. Blocking; the
// SourceRunner gives it a thread. The user picks which adapters run.
class Source {
 public:
  virtual ~Source() = default;
  virtual std::string name() const = 0;  // what the user types to pick it
  virtual std::string description() const = 0;
  // The codes of the datasets this source writes (a code is permanent, and no two sources write the same one: a source that did
  // would be putting its data under another's). Empty for a source that writes none, such as a test's.
  virtual std::vector<std::string> datasetCodes() const { return {}; }
  // Whether it is the application's whole supply of market data, so that no other source runs beside it (the market-data server's client:
  // see `suppliesAllDataClash`).
  virtual bool suppliesAllData() const { return false; }
  virtual void load(Store &, Http &, SourceListener &) = 0;
  // The parts it reads, each on a timer of its own (load::Schedule): `poll()` reads one of them, and `load()` and `refreshInterval()` are not used by a
  // runner then (`load()` stays what reads them all in a row, for a caller that has no schedule). Empty (the default): the whole source is one poll, `load()`
  // every `refreshInterval()`.
  virtual std::vector<SourcePoll> polls() const { return {}; }
  virtual PollResult poll(const std::string & /*name*/, Store &, Http &, SourceListener &) { return PollResult::Done; }
  // The wait after a poll, before the next (the source's pause between its requests, kept between its polls).
  virtual std::chrono::milliseconds pollPause() const { return std::chrono::milliseconds(0); }
  // How timely what this source writes is (Group.h): the runner says it as a fact of each of the datasets above, and a row follows the fastest kind it has a
  // price of. A realtime source is loaded often, and together with the other realtime sources, on a grid of the clock (SourceRunner), so that their prices are
  // of the same moment; its own `refreshInterval` is not asked. Unknown (it says nothing) unless the source says otherwise.
  virtual Timeliness timeliness() const { return Timeliness::Unknown; }
  // How often to load again, measured from when the last load ended; zero (the default) is once.
  virtual std::chrono::milliseconds refreshInterval() const { return std::chrono::milliseconds(0); }
  // What loads the history of this source's edges when they are wanted, if it does not load it with the rest (null: it does).
  virtual std::shared_ptr<HistoryProvider> historyProvider() { return nullptr; }
  // What carries this source's prices to the store as they change, if the provider pushes them (null: none, and the source is polled; the one that has a
  // stream is Nordnet's, plans/load-coordinator.md "Realtime, and streams"). Made for the store it is to write to. Nothing calls it until the program
  // runs a `load::StreamSession` (`sources::makeStreamAdapter`, src/Sources.h, is where it will be asked).
  virtual std::shared_ptr<load::StreamAdapter> streamAdapter(Store &) { return nullptr; }
  // What a provider says of each instrument beyond its lists (a description, the number of shares, ratings and fees), asked
  // for one instrument at a time. Few sources have any. It fills in one batch, so that the lists are not kept waiting, and
  // says whether more remain; the runner calls it again after `detailsInterval()`, and after every load, which may have
  // found new instruments.
  virtual bool loadDetails(Store &, Http &, SourceListener &) { return false; }
  virtual std::chrono::milliseconds detailsInterval() const { return std::chrono::seconds(30); }
  // A cheap look that is made every `checkInterval()` from the end of the last, once the first load is over (zero: never): whether the list is out of
  // date, say, which `load()` is then asked for sooner than its own interval. Not details, and no timer made of them.
  virtual void check(Store &, Http &, SourceListener &) {}
  virtual std::chrono::milliseconds checkInterval() const { return std::chrono::milliseconds(0); }
};

// Posted to the UI thread when a source has changed the store, and when it has something to say.
struct StoreChanged {};
struct SourceMessage {
  std::string text;
};

// What is wrong with the sources that are to run together: two of them that write the same dataset. Empty if nothing.
std::string datasetCodeClash(const std::vector<std::unique_ptr<Source>> & sources);

// THE "SERVER SUPPLIES ALL DATA" RULE, in this one place: when a source says it supplies all data (the market-data server's client), it runs
// alone, and every other source in the set is refused, whatever it writes: no provider supplies a row or a bar beside the server, for what it
// has not got either. Empty if the set is fine. Every source there is writes market data (a dataset: datasetCodes() names it), so none may run
// beside it; a source that writes none does not exist yet, and when one does it is allowed by saying so here. A later mode in which the clients
// fetch for the server relaxes this function and nothing else.
std::string suppliesAllDataClash(const std::vector<std::unique_ptr<Source>> & sources);
