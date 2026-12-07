#pragma once

#include "source/InstrumentLists.h"
#include "source/Source.h"

#include <memory>
#include <string>
#include <vector>

// THE LIST OF THE ADAPTERS: the one place that names them (the application's main.cpp and the market-data server's market_server_main.cpp
// both build their sources here, so the server is not a second list that drifts from the first). A name is what the user picks a source
// with (`--source`, `"sources"` in market.json); `funds:NAME` and `metals:NAME` are the fund and metal adapters with the schema NAME (the
// data directory's data/funds/NAME.json, or a schema file by its path).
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

// THE ONE PLACE THE STREAM IS WIRED (nothing calls it yet): the stream adapter of the sources that run, made for the store they write to, or null where none of
// them pushes (today only Nordnet's does: `Source::streamAdapter`). What the program does with it, when the poll path that reads `shouldPoll()` is there:
//   auto adapter = sources::makeStreamAdapter(sources, store);
//   load::StreamSession session(adapter, clock, expire);      // `expire`: the coordinator's `expire()`
//   adapter->attach(session.events(), {&sessionLock, wake, say});  // before the first tick; every call on `session` under `sessionLock`
//   session.follow(true);  then  session.tick()  now and when the time it returns, or `wake`, comes
// and, before the session goes, `adapter->closeAll()` (see NordnetStream.h). What it needs of the app is in the report that came with this.
std::shared_ptr<load::StreamAdapter> makeStreamAdapter(const std::vector<std::unique_ptr<Source>> & sources, Store & store);

}  // namespace sources
