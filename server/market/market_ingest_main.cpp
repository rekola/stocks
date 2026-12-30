// market-ingest: loads an external dataset into the market-data database, through the application's own Store.
//
//   market-ingest histdata [codes...|all] [--level 5m|1h|1d|1w|all] [--refresh] [--config FILE]
//   market-ingest --basket-audit [--config FILE]    the basket of the regime vectors and the bars the server has collected of it; asks and writes nothing
//
// One run does everything for the dataset: finds its instruments, makes the instrument records that are missing, gets the files
// (from the raw cache when they are there), reads them, builds the levels and replaces what the database holds of each. Run it
// again whenever: nothing it does is not safe to repeat. The datasets there are, are listed here and nowhere else.
#include "market/Config.h"
#include "model/Store.h"
#include "market/Ingest.h"
#include "market/Backends.h"
#include "market/offline/HistData.h"
#include "market/regime/Basket.h"
#include "model/Dates.h"
#include "source/Http.h"

#include <cstdio>
#include <cstdlib>
#include <limits>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

constexpr const char * kUsage =
    "usage: market-ingest DATASET [CODE...|all] [--level 5m|1h|1d|1w|all] [--refresh] [--config FILE]\n"
    "       market-ingest --basket-audit [--config FILE]\n"
    "  datasets: histdata\n"
    "  --level    the one resolution of bars to build (default all: 5m for a day, 1h for 7 days, 1d for a year, 1w for 10 years)\n"
    "  --refresh  ask again for the months of the current year and for the list of pairs (past years' files are never fetched again)\n"
    "  --config   the settings file (default: $MARKET_CONFIG, else ./market.json; without one the built-in defaults)\n";

// The datasets, by the name the command line gives them.
std::unique_ptr<market::Dataset> makeDataset(const std::string & name, const market::Config & config, Http & http) {
  if (name == "histdata") return std::make_unique<histdata::HistData>(http, market::RawCache(config.histdataCacheDir));
  return nullptr;
}

// The basket by grid, class and block, then the bars there are of each instrument at each resolution: how many, and the first and the last day.
int auditBasket(const market::Config & config) {
  std::string error;
  const std::filesystem::path file = market::findBasketFile();
  const market::Basket basket = market::loadBasket(file, error);
  if (!error.empty()) {
    std::fprintf(stderr, "market-ingest: %s\n", error.c_str());
    return 1;
  }
  std::printf("%s\n%s\n", file.string().c_str(), market::describe(basket).c_str());
  const std::shared_ptr<BarStore> bars = market::storeOptionsOf(config.database, [](const std::string & line) { std::fprintf(stderr, "%s\n", line.c_str()); }).bars;
  for (const market::BasketInstrument & i : basket)
    for (const Resolution r : i.resolutions()) {
      size_t count = 0;
      int64_t first = 0, last = 0;
      bars->read(i.edge(), r, 0, std::numeric_limits<int64_t>::max(), [&](const Candle & c) {
        if (count++ == 0) first = c.time;
        last = c.time;
      });
      const auto day = [r](int64_t key) { return dateOfDayNumber(isDateResolution(r) ? key : dayNumberOfInstant(instantOfSlot(r, key))); };
      std::printf("%-7s %-3s %7zu", i.ticker.c_str(), name(r), count);
      if (count > 0) std::printf("  %04d-%02u-%02u  %04d-%02u-%02u", day(first).year, day(first).month, day(first).day, day(last).year, day(last).month, day(last).day);
      std::printf("\n");
    }
  return 0;
}

}  // namespace

int main(int argc, char ** argv) {
  std::string datasetName, configPath;
  market::IngestOptions options;
  bool levelGiven = false, explicitConfig = false, basketAudit = false;
  std::vector<std::string> codes;
  for (int i = 1; i < argc; i++) {
    const std::string arg = argv[i];
    auto value = [&](const char * flag, std::string & out) {
      const std::string prefix = std::string(flag) + "=";
      if (arg == flag && i + 1 < argc) {
        out = argv[++i];
        return true;
      }
      if (arg.rfind(prefix, 0) == 0) {
        out = arg.substr(prefix.size());
        return true;
      }
      return false;
    };
    std::string v;
    if (arg == "--help" || arg == "-h") {
      std::fputs(kUsage, stdout);
      return 0;
    } else if (arg == "--basket-audit") {
      basketAudit = true;
    } else if (arg == "--refresh") {
      options.refresh = true;
    } else if (value("--level", v)) {
      if (levelGiven) {
        std::fprintf(stderr, "market-ingest: --level is given once\n%s", kUsage);
        return 2;
      }
      levelGiven = true;
      if (v == "all") continue;
      const auto level = market::parseResolution(v);
      if (!level) {
        std::fprintf(stderr, "market-ingest: unknown level \"%s\" (5m, 1h, 1d, 1w or all)\n", v.c_str());
        return 2;
      }
      options.resolutions = {*level};
    } else if (value("--config", v)) {
      configPath = v;
      explicitConfig = true;
    } else if (arg.rfind("--", 0) == 0) {
      std::fprintf(stderr, "market-ingest: unknown option %s\n%s", arg.c_str(), kUsage);
      return 2;
    } else if (datasetName.empty()) {
      datasetName = arg;
    } else {
      codes.push_back(arg);
    }
  }
  if (datasetName.empty() != basketAudit) {  // one or the other
    std::fputs(kUsage, stderr);
    return 2;
  }
  for (const std::string & code : codes) {
    if (code == "all") {
      options.codes.clear();
      codes.clear();
      break;
    }
  }
  options.codes = codes;

  if (configPath.empty()) {
    const char * env = std::getenv("MARKET_CONFIG");
    configPath = env ? env : "market.json";
    explicitConfig = env != nullptr;
  }
  market::Config config;
  std::string error;
  if (explicitConfig || std::filesystem::exists(configPath)) {
    if (!market::loadConfig(configPath, config, error)) {
      std::fprintf(stderr, "market-ingest: %s\n", error.c_str());
      return 2;
    }
  }

  if (basketAudit) {
    try {
      return auditBasket(config);
    } catch (const std::exception & e) {
      std::fprintf(stderr, "market-ingest: %s\n", e.what());
      return 1;
    }
  }

  auto http = makeHttp();
  auto dataset = makeDataset(datasetName, config, *http);
  if (!dataset) {
    std::fprintf(stderr, "market-ingest: unknown dataset \"%s\"\n%s", datasetName.c_str(), kUsage);
    return 2;
  }
  const market::Log log = [](const std::string & line) { std::fprintf(stderr, "%s\n", line.c_str()); };

  try {
    StoreOptions storeOptions = market::storeOptionsOf(config.database, log);
    auto store = makeMemoryStore(std::move(storeOptions));  // the application's own store, with its facts, summaries and bars kept in the database
    const market::IngestReport report = market::runIngest(*dataset, *store, options, log);
    std::fputs("\n", stdout);
    std::fputs(market::formatReport(report).c_str(), stdout);
    return report.complete() ? 0 : 1;
  } catch (const std::exception & e) {
    std::fprintf(stderr, "market-ingest: %s\n", e.what());
    return 1;
  }
}
