// The one list of the adapters (src/Sources.h), as the application and the market-data server both use it. No test here touches the network:
// a source is built and looked at, never loaded.
#include "TestFramework.h"
#include "Sources.h"
#include "source/NordnetHistory.h"
#include "source/SchemaFile.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <unistd.h>

namespace {

bool has(const std::vector<std::string> & names, const std::string & name) { return std::find(names.begin(), names.end(), name) != names.end(); }

sources::Environment environmentOf(sources::Mode mode) {
  sources::Environment e;
  e.mode = mode;
  return e;
}

}  // namespace

TEST(source_list_builds_every_name_in_both_modes) {
  // The data directories are the source tree's (data/lists, data/funds, data/metals, data/physical), found as the programs find them.
  for (sources::Mode mode : {sources::Mode::App, sources::Mode::Server}) {
    for (const std::string & name : sources::defaultNames()) {
      std::string error;
      const auto source = sources::makeSource(name, environmentOf(mode), error);
      CHECK(source != nullptr);
      CHECK(error.empty());
      if (source) CHECK(!source->name().empty());
    }
  }
  // The names are the ones the usage line says, and the funds and the metals are those the data directory has schemas of.
  const std::vector<std::string> names = sources::defaultNames();
  for (const char * name : {"nordnet", "yahoo", "spfb", "ecb", "goldprice", "gold-api", "physical", "sifter", "funds:op", "metals:tavex"}) CHECK(has(names, name));
  CHECK(!has(names, "market-server"));
}

TEST(source_list_makes_the_market_server_client_for_the_app_only) {
  std::string error;
  CHECK(sources::makeSource("market-server", environmentOf(sources::Mode::App), error) != nullptr);
  std::vector<std::unique_ptr<Source>> out;
  CHECK(!sources::makeSources({"market-server"}, environmentOf(sources::Mode::Server), out, error));
  CHECK(out.empty());
  CHECK(error.find("market-server") != std::string::npos && error.find("not for the server") != std::string::npos);
  CHECK(sources::makeSources({"market-server"}, environmentOf(sources::Mode::App), out, error));
}

TEST(source_list_refuses_a_name_that_does_not_exist) {
  std::vector<std::string> bad = {"nordnet", "nonesuch"};
  std::vector<std::unique_ptr<Source>> out;
  std::string error;
  CHECK(!sources::makeSources(bad, environmentOf(sources::Mode::Server), out, error));
  CHECK(out.empty());
  CHECK(error.find("unknown source nonesuch") != std::string::npos && error.find("nordnet") != std::string::npos);
  // A schema that is not there says so, and is no unknown name.
  CHECK(!sources::makeSources({"funds:nonesuch"}, environmentOf(sources::Mode::Server), out, error));
  CHECK(!error.empty() && error.find("unknown source") == std::string::npos);
  // The same name twice is two sources of one dataset.
  CHECK(!sources::makeSources({"ecb", "ecb"}, environmentOf(sources::Mode::Server), out, error));
  CHECK(error.find("twice") != std::string::npos);
}

TEST(source_list_server_set_is_the_default_set_without_what_is_not_for_it) {
  const std::vector<std::string> server = sources::serverNames();
  CHECK(!has(server, "market-server") && !has(server, "synthetic"));
  CHECK(sources::notForServer("market-server") && sources::notForServer("synthetic") && !sources::notForServer("nordnet"));
  // Everything that runs in the application runs on the server (the default set has nothing that is not for it).
  CHECK(server == sources::defaultNames());
  // And the set as a whole is accepted: no two of its sources write one dataset, and none supplies all data.
  std::vector<std::unique_ptr<Source>> out;
  std::string error;
  CHECK(sources::makeSources(server, environmentOf(sources::Mode::Server), out, error));
  CHECK(out.size() == server.size());
  for (const auto & source : out) CHECK(!source->suppliesAllData());
}

TEST(source_list_refuses_two_sources_that_write_one_dataset) {
  // A schema file of another name that says the dataset of funds:op.
  const std::filesystem::path file = std::filesystem::temp_directory_path() / ("source_list_clash_" + std::to_string(getpid()) + ".json");
  {
    std::string text;
    std::string path, error;
    CHECK(readSchemaFile("funds", "op", text, path, error));
    std::ofstream(file) << text;
  }
  std::vector<std::unique_ptr<Source>> out;
  std::string error;
  CHECK(!sources::makeSources({"funds:op", "funds:" + file.string()}, environmentOf(sources::Mode::Server), out, error));
  CHECK(out.empty());
  CHECK(error.find("both write the dataset OP") != std::string::npos);
  std::filesystem::remove(file);
}

TEST(source_list_builds_nordnets_history_by_the_program) {
  // Only where a source has something to say: Nordnet's history is the recent windows in the application (the day's request is good for a quarter
  // of an hour) and as much as there is on the server (a request that never expires: it is made once and the sweep keeps what was said).
  std::string error;
  const auto app = sources::makeSource("nordnet", environmentOf(sources::Mode::App), error);
  const auto server = sources::makeSource("nordnet", environmentOf(sources::Mode::Server), error);
  CHECK(app && server);
  if (!app || !server) return;
  const auto freshness = [](const HistoryProvider & p, int request) {
    for (const load::Offer & o : p.offers())
      if (o.id == request) return o.freshness;
    return load::Freshness::live();
  };
  CHECK(freshness(*app->historyProvider(), NordnetHistory::Day).kind == load::Freshness::Kind::Lasts);
  CHECK(freshness(*app->historyProvider(), NordnetHistory::Day).good == std::chrono::minutes(15));
  CHECK(freshness(*server->historyProvider(), NordnetHistory::Whole).kind == load::Freshness::Kind::Settled);
  // The others do not differ: the same datasets, the same refresh.
  for (const char * name : {"yahoo", "ecb", "goldprice", "spfb"}) {
    std::string e1, e2;
    const auto a = sources::makeSource(name, environmentOf(sources::Mode::App), e1);
    const auto s = sources::makeSource(name, environmentOf(sources::Mode::Server), e2);
    CHECK(a && s && a->datasetCodes() == s->datasetCodes() && a->refreshInterval() == s->refreshInterval());
  }
}

TEST(source_list_splits_a_comma_separated_list) {
  CHECK((sources::splitNames("nordnet,funds:op") == std::vector<std::string>{"nordnet", "funds:op"}));
  CHECK((sources::splitNames("a,,b,") == std::vector<std::string>{"a", "b"}));
  CHECK(sources::splitNames("").empty());
}
