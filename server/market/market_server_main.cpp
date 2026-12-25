// market-server: the market-data server. It runs the sources itself (src/Sources.h: Nordnet, Yahoo, the central banks, the gold and metal prices, the
// funds and the metals by schema), writes what they say into its own Store, which is kept in its database, loads the history of every instrument
// it finds (market/HistoryDriver.h), and serves what the Store holds over a read-only HTTP API, from the live Store: no restart is needed for what the
// sources say to be served. No authentication: it listens on the loopback address unless the config says otherwise. On SIGINT and SIGTERM it stops
// the API and the sources, flushes the database and exits.
//
// The offline ingest (market-ingest) is a separate program that is run while this one is stopped.
//
//   market-server [--config FILE] [--port N] [--listen ADDRESS] [--sources a,b,c]
//
//   GET /health   GET /instruments   GET /summary[?edge=ID,..&dataset=CODE&resolution=R,..]        (see market/Api.h, market/Runtime.h)
#include "Sources.h"
#include "market/Backends.h"
#include "market/Config.h"
#include "market/Runtime.h"
#include "source/DataDirectory.h"

#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace {

market::Runtime * g_runtime = nullptr;
volatile std::sig_atomic_t g_interrupted = 0;
void onSignal(int) {
  g_interrupted = 1;
  if (g_runtime) g_runtime->interrupt();
}

// A line of the server's, with the time (UTC) it was said.
void say(const std::string & line) {
  const std::time_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
  std::tm utc{};
  gmtime_r(&now, &utc);
  char time[32];
  std::strftime(time, sizeof time, "%Y-%m-%d %H:%M:%SZ", &utc);
  std::fprintf(stderr, "market-server: %s %s\n", time, line.c_str());
}

constexpr const char * kUsage = "usage: market-server [--config FILE] [--port N] [--listen ADDRESS] [--sources a,b,c]\n";

}  // namespace

int main(int argc, char ** argv) {
  std::string configPath;
  bool explicitConfig = false;
  int port = -1;
  std::string listen;
  std::optional<std::string> sourceList;
  for (int i = 1; i < argc; i++) {
    const std::string arg = argv[i];
    if (arg == "--config" && i + 1 < argc) configPath = argv[++i], explicitConfig = true;
    else if (arg == "--port" && i + 1 < argc) {
      // The whole of the text is the number, and it is a port: atoi would take "80x" for 80 and "x" for 0.
      const std::string text = argv[++i];
      int value = -1;
      const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
      if (text.empty() || parsed.ec != std::errc() || parsed.ptr != text.data() + text.size() || value < 0 || value > 65535) {
        std::fprintf(stderr, "market-server: --port is a number from 0 to 65535, not \"%s\"\n", text.c_str());
        return 2;
      }
      port = value;
    }
    else if (arg == "--listen" && i + 1 < argc) listen = argv[++i];
    else if (arg == "--sources" && i + 1 < argc) sourceList = argv[++i];
    else if (arg.rfind("--sources=", 0) == 0) sourceList = arg.substr(10);
    else {
      std::fprintf(stderr, "%s", kUsage);
      return arg == "--help" || arg == "-h" ? 0 : 2;
    }
  }
  if (configPath.empty()) {
    const char * env = std::getenv("MARKET_CONFIG");
    configPath = env ? env : "market.json";
    explicitConfig = env != nullptr;
  }
  market::Config config;
  std::string error;
  if ((explicitConfig || std::filesystem::exists(configPath)) && !market::loadConfig(configPath, config, error)) {
    std::fprintf(stderr, "market-server: %s\n", error.c_str());
    return 2;
  }
  if (port >= 0) config.port = port;
  if (!listen.empty()) config.listen = listen;

  // The sources: --sources, else the config's, else the whole server set. A name that does not exist, a source that is not for the server, two
  // that write one dataset and one that supplies all data are refused here, as the application refuses them.
  const std::vector<std::string> names = sourceList ? sources::splitNames(*sourceList) : config.sources ? *config.sources : sources::serverNames();
  sources::Environment environment;
  environment.mode = sources::Mode::Server;
  std::vector<std::unique_ptr<Source>> chosen;
  if (!sources::makeSources(names, environment, chosen, error)) {
    std::fprintf(stderr, "market-server: %s\n", error.c_str());
    return 2;
  }

  // The bars of the basket are collected whichever sources run. A file that is wrong is refused; a data directory without it is only said.
  market::RuntimeOptions options;
  if (config.collectBasket) {
    if (const std::filesystem::path file = market::findBasketFile(); !file.empty()) {
      options.basket = market::loadBasket(file, error);
      options.basket_feed = sources::makeBarFeed();
      if (!error.empty()) {
        std::fprintf(stderr, "market-server: %s\n", error.c_str());
        return 2;
      }
    }
  }

  try {
    StoreOptions store = market::storeOptionsOf(config.database, say);
    store.queue_budget = static_cast<size_t>(config.queueBudgetMb) << 20;
    options.listen = config.listen;
    options.port = config.port;
    options.log = say;
    options.loader.record = market::recordStoreOf(config.database, say);  // what was asked, kept beside the data: a restart plans from it
    options.loader.refusal_pause = std::chrono::hours(1);  // a provider that refused tries again after an hour, not at the next start
    market::Runtime runtime(std::move(store), std::move(chosen), options);
    if (!runtime.bind(error)) {
      std::fprintf(stderr, "market-server: %s\n", error.c_str());
      return 1;
    }
    std::string list;
    for (const std::string & name : names) list += (list.empty() ? "" : ",") + name;
    say("listening on " + config.listen + ":" + std::to_string(runtime.port()) + ", sources: " + (list.empty() ? "none" : list));
    for (const char * directory : {"lists", "funds", "metals", "regimes"}) {
      const std::filesystem::path found = findDataDirectory(directory);
      say(std::string("data: ") + directory + " " + (found.empty() ? "not found" : found.string()));
    }
    if (!config.collectBasket) say("basket: not collected (server.collect_basket is false)");
    else if (options.basket.empty()) say("basket: NOT COLLECTED, the data directory has no regimes/basket.csv: bars are being lost");
    g_runtime = &runtime;
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
    if (!g_interrupted) runtime.serve();
    g_runtime = nullptr;
    say("stopping");
    runtime.stop();  // the sources and the loader, then the flush
    return 0;
  } catch (const std::exception & e) {
    std::fprintf(stderr, "market-server: %s\n", e.what());
    return 1;
  }
}
