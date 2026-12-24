#pragma once

#include "source/BarFeed.h"
#include "source/InstrumentLists.h"
#include "source/Source.h"

#include <functional>
#include <memory>
#include <utility>
#include <string>
#include <vector>

// THE LIST OF THE ADAPTERS: the one place that names them (the application's main.cpp and the market-data server's market_server_main.cpp
// both build their sources here, so the server is not a second list that drifts from the first). A name is what the user picks a source
// with (`--source`, `"sources"` in market.json); `funds:NAME` and `metals:NAME` are the fund and metal adapters with the schema NAME (the
// data directory's data/funds/NAME.json, or a schema file by its path).
class HistoryLoader;

namespace sources {

// Which program a source is built for. Only where a source has something to say it differs: Nordnet's history is the recent windows of the
// periods in the application (Depth::Recent) and as much as there is on the server (Depth::Full), which is the server's job; the others
// are the same in both.
enum class Mode { App, Server };

struct Environment {
  Mode mode = Mode::App;
  ListSpec lists;                // where the instrument lists are (empty directory: the data directory's `lists`), and the markets to load
  std::string market_server_url;  // the market-data server the "market-server" source reads (empty: its default)
};

// The names there are, as text for a usage line.
extern const char * const kSourceNames;

// What runs when no source is named: every loader but the whole supply on its own (market-server). The funds and the metals are those the
// data directory has schemas of.
std::vector<std::string> defaultNames();
// The sources that are not for the server: the one that is the whole supply and reads another server, and the made-up one of the tests.
bool notForServer(const std::string & name);
// The server's set: the default set without what is not for it.
std::vector<std::string> serverNames();

// The names of a comma-separated list ("nordnet,funds:op"); empty items are skipped.
std::vector<std::string> splitNames(const std::string & list);

// One source, built for `environment.mode`; null where there is none of that name (`error` empty) or it cannot be made (`error` says why: a
// schema that is not there or is wrong).
std::unique_ptr<Source> makeSource(const std::string & name, const Environment & environment, std::string & error);

// The sources of `names`, each built by makeSource, and checked as a set: an unknown name, a name twice, a source that is not for the server
// (in Mode::Server), two sources that write one dataset (`datasetCodeClash`) and a source that supplies all data beside another
// (`suppliesAllDataClash`) are refused. False, with `error` as a sentence for the person who typed the names, and `out` empty.
bool makeSources(const std::vector<std::string> & names, const Environment & environment, std::vector<std::unique_ptr<Source>> & out, std::string & error);

// What the market-data server gets the bars of its basket from (server/market/regime/BasketCollector.h): one adapter, whichever sources run.
std::shared_ptr<BarFeed> makeBarFeed();

// The stream adapter of the sources that run, made for the store they write to, or null where none of them pushes (today only Nordnet's does:
// `Source::streamAdapter`).
std::shared_ptr<load::StreamAdapter> makeStreamAdapter(const std::vector<std::unique_ptr<Source>> & sources, Store & store);

// THE ONE PLACE THE STREAM IS WIRED (the application's main.cpp and the server's Runtime both call it, before any source runs): makes the adapter, has the
// loader follow it (`HistoryLoader::followStreams`) and gives the adapter the loader's `streamEvents()`; `say` is what its connections tell a person, `changed` what it calls (any thread) after it wrote prices to the store: the program tells its display (the stream writes
// to the store itself, so nothing else would). Null
// where no source pushes. The handle ends the adapter's connections when it goes, and must go BEFORE the loader does (the adapter's threads call into it):
// declare it after the loader, or reset it first.
class StreamHandle {
 public:
  using ChannelsFor = std::function<std::vector<std::string>(const std::vector<EdgeKey> &)>;
  explicit StreamHandle(std::function<void()> close, ChannelsFor channels_for = {}) : close_(std::move(close)), channels_for_(std::move(channels_for)) {}
  ~StreamHandle() { close(); }
  StreamHandle(const StreamHandle &) = delete;
  StreamHandle & operator=(const StreamHandle &) = delete;
  void close() {
    if (auto close = std::exchange(close_, nullptr)) close();
  }
  // The single-instrument channels for the edges looked at, most wanted first (what `HistoryLoader::wantExtraChannels` takes): the adapter's choice, and
  // none where it has no such channels.
  std::vector<std::string> extraChannelsFor(const std::vector<EdgeKey> & looked_at) const { return channels_for_ ? channels_for_(looked_at) : std::vector<std::string>(); }

 private:
  std::function<void()> close_;
  ChannelsFor channels_for_;
};
std::unique_ptr<StreamHandle> followStream(HistoryLoader & loader, const std::vector<std::unique_ptr<Source>> & sources, Store & store,
                                           std::function<void(const std::string &)> say, std::function<void()> changed = {});

}  // namespace sources
