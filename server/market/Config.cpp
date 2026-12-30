#include "market/Config.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>

namespace market {

namespace {

// Reads a member of the given type into `out`, if it is there; false where it is there and of another type.
template <class T>
bool take(const nlohmann::json & object, const char * name, T & out, std::string & error, const std::string & where) {
  const auto it = object.find(name);
  if (it == object.end()) return true;
  try {
    out = it->get<T>();
  } catch (const nlohmann::json::exception &) {
    error = where + name + " has the wrong type";
    return false;
  }
  return true;
}

}  // namespace

bool loadConfig(const std::string & path, Config & config, std::string & error) {
  std::ifstream in(path);
  if (!in) {
    error = "cannot read " + path;
    return false;
  }
  nlohmann::json root = nlohmann::json::parse(in, nullptr, false);
  if (!root.is_object()) {
    error = path + ": not a JSON object";
    return false;
  }
  const auto section = [&](const char * name) -> const nlohmann::json * {
    const auto it = root.find(name);
    return it != root.end() && it->is_object() ? &*it : nullptr;
  };
  if (const auto * db = section("database")) {
    DbConfig & d = config.database;
    if (!take(*db, "type", d.type, error, "database.") || !take(*db, "path", d.path, error, "database.") ||
        !take(*db, "host", d.host, error, "database.") || !take(*db, "port", d.port, error, "database.") ||
        !take(*db, "socket", d.socket, error, "database.") || !take(*db, "user", d.user, error, "database.") ||
        !take(*db, "password", d.password, error, "database.") || !take(*db, "name", d.name, error, "database."))
      return false;
  }
  if (const auto * datasets = section("datasets"))
    if (auto it = datasets->find("histdata"); it != datasets->end() && it->is_object())
      if (!take(*it, "cache_dir", config.histdataCacheDir, error, "datasets.histdata.")) return false;
  if (const auto * server = section("server"))
    if (!take(*server, "listen", config.listen, error, "server.") || !take(*server, "port", config.port, error, "server.") ||
        !take(*server, "queue_budget_mb", config.queueBudgetMb, error, "server.") || !take(*server, "collect_basket", config.collectBasket, error, "server."))
      return false;
  if (const auto it = root.find("sources"); it != root.end()) {
    std::vector<std::string> names;
    if (!it->is_array() || !std::all_of(it->begin(), it->end(), [](const nlohmann::json & n) { return n.is_string() && !n.get<std::string>().empty(); })) {
      error = "sources is a list of source names";
      return false;
    }
    for (const auto & name : *it) names.push_back(name.get<std::string>());
    config.sources = std::move(names);
  }
  if (const char * password = std::getenv("MARKET_DB_PASSWORD")) config.database.password = password;

  if (config.queueBudgetMb < 1 || config.queueBudgetMb > 1 << 20) {
    error = "server.queue_budget_mb is 1 to 1048576, not " + std::to_string(config.queueBudgetMb);
    return false;
  }
  if (config.database.port < 0 || config.database.port > 65535) {
    error = "database.port is 0 to 65535, not " + std::to_string(config.database.port);
    return false;
  }
  if (config.port < 0 || config.port > 65535) {
    error = "server.port is 0 to 65535, not " + std::to_string(config.port);
    return false;
  }
  if (config.database.type != "mariadb" && config.database.type != "sqlite") {
    error = "database.type is \"mariadb\" or \"sqlite\", not \"" + config.database.type + "\"";
    return false;
  }
  const std::filesystem::path base = std::filesystem::path(path).parent_path();
  if (config.database.type == "sqlite") {
    std::filesystem::path file = config.database.path;
    if (file.is_relative()) file = base / file;
    config.database.path = file.lexically_normal().string();
  }
  std::filesystem::path cache = config.histdataCacheDir;
  if (cache.is_relative()) cache = base / cache;
  config.histdataCacheDir = cache.lexically_normal().string();
  return true;
}

}  // namespace market
