#include "Sources.h"

#include "history/HistoryLoader.h"
#include "source/EcbSource.h"
#include "source/DataDirectory.h"
#include "source/FundSource.h"
#include "source/GoldApiSource.h"
#include "source/GoldPriceSource.h"
#include "source/MarketServerSource.h"
#include "source/MetalSource.h"
#include "source/NordnetSource.h"
#include "source/NordnetStream.h"
#include "source/PhysicalSource.h"
#include "source/SchemaFile.h"
#include "source/SifterSource.h"
#include "source/SuomenPankkiSource.h"
#include "source/YahooBars.h"
#include "source/YahooSource.h"

#include <algorithm>
#include <set>

namespace sources {

const char * const kSourceNames = "nordnet, yahoo, spfb, ecb, goldprice, gold-api, physical, sifter, market-server, funds:SCHEMA, metals:SCHEMA";

std::vector<std::string> defaultNames() {
  // physical estimates the metals held in hand from the spot prices the others give
  std::vector<std::string> names = {"nordnet", "yahoo", "spfb", "ecb", "goldprice", "gold-api", "physical", "sifter"};
  for (const std::string & name : schemaNames("funds")) names.push_back("funds:" + name);
  for (const std::string & name : schemaNames("metals")) names.push_back("metals:" + name);
  return names;
}

bool notForServer(const std::string & name) { return name == "market-server" || name == "synthetic"; }

std::vector<std::string> serverNames() {
  std::vector<std::string> names = defaultNames();
  std::erase_if(names, notForServer);
  return names;
}

std::vector<std::string> splitNames(const std::string & list) {
  std::vector<std::string> names;
  for (size_t from = 0; from <= list.size();) {
    size_t comma = list.find(',', from);
    if (comma == std::string::npos) comma = list.size();
    if (comma > from) names.push_back(list.substr(from, comma - from));
    from = comma + 1;
  }
  return names;
}

std::unique_ptr<Source> makeSource(const std::string & name, const Environment & environment, std::string & error) {
  error.clear();
  if (name.rfind("funds:", 0) == 0) {
    FundSchema schema;
    if (!FundSchema::load(name.substr(6), schema, error)) return nullptr;
    return std::make_unique<FundSource>(std::move(schema));
  }
  if (name == "yahoo") {
    // It reads its lists when it loads; a server says at once that there are none, rather than every load.
    if (environment.mode == Mode::Server && environment.lists.directory.empty() && findDataDirectory("lists").empty()) {
      error = "yahoo: the data directory has no lists (see \"Where the server finds its data\" in docs/market-server.md)";
      return nullptr;
    }
    return std::make_unique<YahooSource>(environment.lists);
  }
  if (name == "nordnet") {
    // The application loads the windows its periods show, as the rows come on the screen; the server has no screen and loads as much as there is.
    NordnetHistory::Options history;
    history.depth = environment.mode == Mode::Server ? NordnetHistory::Depth::Full : NordnetHistory::Depth::Recent;
    return std::make_unique<NordnetSource>(NordnetSource::defaultLists(), std::chrono::milliseconds(500), std::chrono::minutes(5), history);
  }
  if (name.rfind("metals:", 0) == 0) {
    MetalSchema schema;
    if (!MetalSchema::load(name.substr(7), schema, error)) return nullptr;
    return std::make_unique<MetalSource>(std::move(schema));
  }
  if (name == "ecb") return std::make_unique<EcbSource>();
  if (name == "gold-api") return std::make_unique<GoldApiSource>();
  if (name == "goldprice") return std::make_unique<GoldPriceSource>();
  if (name == "physical") {
    PhysicalTable table;
    if (!loadPhysicalTable(table, error)) {
      error = "physical: " + error;
      return nullptr;
    }
    return std::make_unique<PhysicalSource>(std::move(table));
  }
  if (name == "market-server") {
    MarketServerSource::Options options;
    options.url = environment.market_server_url.empty() ? MarketServerSource::kDefaultUrl : environment.market_server_url;
    return std::make_unique<MarketServerSource>(std::move(options));
  }
  if (name == "sifter") return std::make_unique<SifterSource>();
  if (name == "spfb") return std::make_unique<SuomenPankkiSource>();
  return nullptr;
}

std::shared_ptr<BarFeed> makeBarFeed() { return std::make_shared<YahooBars>(); }

std::shared_ptr<load::StreamAdapter> makeStreamAdapter(const std::vector<std::unique_ptr<Source>> & sources, Store & store) {
  for (const std::unique_ptr<Source> & source : sources)
    if (auto adapter = source->streamAdapter(store)) return adapter;  // one adapter streams: the session has one
  return nullptr;
}

std::unique_ptr<StreamHandle> followStream(HistoryLoader & loader, const std::vector<std::unique_ptr<Source>> & sources, Store & store,
                                           std::function<void(const std::string &)> say, std::function<void()> changed) {
  const auto adapter = std::dynamic_pointer_cast<nordnet::NordnetStream>(makeStreamAdapter(sources, store));  // the adapters are listed here, and only here
  if (!adapter) return nullptr;
  // The loader connects as soon as it follows, and an adapter waits for its events: so the order of the two does not matter.
  loader.followStreams(adapter);
  nordnet::NordnetStream::Hooks hooks;  // no lock: the loader's events take its own, and wake its loop
  hooks.say = std::move(say);
  hooks.changed = std::move(changed);
  adapter->attach(loader.streamEvents(), std::move(hooks));
  return std::make_unique<StreamHandle>([adapter] { adapter->closeAll(); }, [adapter](const std::vector<EdgeKey> & edges) { return adapter->instrumentChannelsFor(edges); });
}

bool makeSources(const std::vector<std::string> & names, const Environment & environment, std::vector<std::unique_ptr<Source>> & out, std::string & error) {
  out.clear();
  error.clear();
  const auto refuse = [&](std::string text) {
    out.clear();
    error = std::move(text);
    return false;
  };
  std::set<std::string> seen;
  for (const std::string & name : names) {
    if (!seen.insert(name).second) return refuse("the source " + name + " is named twice");
    if (environment.mode == Mode::Server && notForServer(name)) return refuse("the source " + name + " is not for the server (it is the application's)");
    std::string why;
    std::unique_ptr<Source> source = makeSource(name, environment, why);
    if (!source) return refuse(why.empty() ? "unknown source " + name + " (there are " + kSourceNames + ")" : why);
    out.push_back(std::move(source));
  }
  if (const std::string clash = datasetCodeClash(out); !clash.empty()) return refuse(clash);
  // The market-data server's client supplies all data: where it is one of the sources it is the only one.
  if (const std::string alone = suppliesAllDataClash(out); !alone.empty()) return refuse(alone);
  return true;
}

}  // namespace sources
