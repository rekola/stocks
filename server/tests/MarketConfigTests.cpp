#include "TestFramework.h"
#include "MarketTestSupport.h"
#include "market/Config.h"

#include <fstream>

using namespace market;

namespace {

// The result of reading a config file with this text: the error, empty where it was read.
std::string errorOf(const std::string & json, Config * out = nullptr) {
  TempDir dir;
  const auto file = dir.path / "market.json";
  std::ofstream(file) << json;
  Config config;
  std::string error;
  const bool ok = loadConfig(file.string(), config, error);
  if (out) *out = config;
  return ok ? std::string() : (error.empty() ? "failed" : error);
}

}  // namespace

TEST(market_config_defaults_to_sqlite_which_every_build_has) {
  const Config config;
  CHECK(config.database.type == "sqlite");
  CHECK(hasBackend(config.database.type));
  Config read;
  CHECK(errorOf("{}", &read).empty() && read.database.type == "sqlite");
  CHECK(errorOf(R"({"database": {"type": "oracle"}})").find("database.type") != std::string::npos);
  CHECK(errorOf(R"({"database": {"type": "mariadb"}})").empty());  // asking for it is allowed; a build without it says so when it opens it
}

TEST(market_config_refuses_ports_that_are_none) {
  CHECK(errorOf(R"({"server": {"port": 65536}})").find("server.port") != std::string::npos);
  CHECK(errorOf(R"({"server": {"port": -1}})").find("server.port") != std::string::npos);
  CHECK(errorOf(R"({"server": {"port": 0}})").empty());  // any free one
  CHECK(errorOf(R"({"server": {"port": 65535}})").empty());
  CHECK(errorOf(R"({"database": {"port": 70000}})").find("database.port") != std::string::npos);
  CHECK(errorOf(R"({"server": {"port": "80"}})").find("server.port") != std::string::npos);  // a number, not text
}

TEST(market_config_reads_the_sources_and_the_queue_budget) {
  Config read;
  CHECK(errorOf("{}", &read).empty() && !read.sources && read.queueBudgetMb == 2048);  // absent: the whole server set
  CHECK(errorOf(R"({"sources": ["nordnet", "funds:op"], "server": {"queue_budget_mb": 512}})", &read).empty());
  CHECK(read.sources && *read.sources == (std::vector<std::string>{"nordnet", "funds:op"}) && read.queueBudgetMb == 512);
  CHECK(errorOf(R"({"sources": []})", &read).empty() && read.sources && read.sources->empty());  // none
  CHECK(errorOf(R"({"sources": "nordnet"})").find("sources") != std::string::npos);
  CHECK(errorOf(R"({"sources": ["nordnet", 3]})").find("sources") != std::string::npos);
  CHECK(errorOf(R"({"sources": [""]})").find("sources") != std::string::npos);
  CHECK(errorOf(R"({"server": {"queue_budget_mb": 0}})").find("queue_budget_mb") != std::string::npos);
  CHECK(errorOf(R"({"server": {"queue_budget_mb": "big"}})").find("queue_budget_mb") != std::string::npos);
}

TEST(market_config_collects_the_basket_unless_told_not_to) {
  Config read;
  CHECK(errorOf("{}", &read).empty() && read.collectBasket);
  CHECK(errorOf(R"({"server": {"collect_basket": false}})", &read).empty() && !read.collectBasket);
  CHECK(errorOf(R"({"server": {"collect_basket": "no"}})").find("collect_basket") != std::string::npos);
}
