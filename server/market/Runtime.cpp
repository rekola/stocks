#include "market/Runtime.h"

#include "market/Bars.h"
#include "source/Http.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <stdexcept>

namespace market {

namespace {

// One line: a message with a line break in it is one line still.
std::string oneLine(std::string text) {
  std::replace(text.begin(), text.end(), '\n', ' ');
  std::replace(text.begin(), text.end(), '\r', ' ');
  return text;
}

}  // namespace

Runtime::Runtime(StoreOptions store, std::vector<std::unique_ptr<Source>> sources, RuntimeOptions options) : options_(std::move(options)) {
  // As the application refuses them: two sources of one dataset would put their data under each other's, and the market-data server's client is a
  // whole supply, which runs alone.
  if (const std::string clash = datasetCodeClash(sources); !clash.empty()) throw std::invalid_argument(clash);
  if (const std::string alone = suppliesAllDataClash(sources); !alone.empty()) throw std::invalid_argument(alone);
  for (const auto & source : sources) initial_.push_back({source->name(), source->datasetCodes(), std::nullopt, {}});
  pending_ = std::move(sources);
  store.restore = StoreOptions::Restore::InBackground;
  if (!store.notice) store.notice = [this](const std::string & text) { if (options_.log) options_.log("store: " + oneLine(text)); };
  store_ = std::shared_ptr<Store>(makeMemoryStore(std::move(store)));
  // The API answers from the live store, once there is one to answer from.
  api_ = std::make_unique<ApiServer>([this]() -> std::shared_ptr<Store> { return ready_ ? store_ : nullptr; }, [this] { return health(); }, [this] { return sourcesStatus(); });
  starter_ = std::thread([this] { start(); });
}

Runtime::~Runtime() { stop(); }

void Runtime::start() {
  const auto cancelled = [this] { return stopping_.load(); };
  loadQueues(*store_, 3600, cancelled);  // waits for the restore too
  if (stopping_) return;
  if (options_.after_restore) options_.after_restore();
  if (stopping_) return;
  const auto say = [this](std::string text) {
    if (options_.log) options_.log(oneLine(std::move(text)));
  };
  std::lock_guard lock(mutex_);
  // The loader and the runner say what they have to say through the log; nothing here needs to be told that the store changed (the API reads it live).
  loader_ = std::make_unique<HistoryLoader>(store_, makeHttp(), options_.loader, [] {}, say);
  for (const auto & source : pending_) loader_->addProvider(source->historyProvider());  // before any source runs: each is asked once, here
  stream_ = sources::followStream(*loader_, pending_, *store_, say);  // before any source runs
  runner_ = std::make_unique<SourceRunner>(store_, std::move(pending_), [] {}, say, options_.realtime_period);
  pending_.clear();
  if (options_.drive_history) {
    HistoryDriver::Options driver = options_.driver;
    if (!driver.log) driver.log = say;
    driver_ = std::make_unique<HistoryDriver>(store_, *loader_, std::move(driver));
  }
  ready_ = true;
  say("sources started: " + std::to_string(initial_.size()));
}

bool Runtime::bind(std::string & error) { return api_->bind(options_.listen, options_.port, error); }
int Runtime::port() const { return api_->port(); }
void Runtime::serve() { api_->serve(); }
void Runtime::interrupt() { api_->stop(); }

void Runtime::flush() { store_->flush(); }

void Runtime::stop() {
  std::call_once(stopped_, [this] {
    stopping_ = true;
    api_->stop();  // a request in progress ends
    if (starter_.joinable()) starter_.join();
    // The thread that wants history first, then what it asks of (a request in progress ends), then the sources.
    std::unique_ptr<HistoryDriver> driver;
    std::unique_ptr<SourceRunner> runner;
    std::unique_ptr<HistoryLoader> loader;
    std::unique_ptr<sources::StreamHandle> stream;
    {
      std::lock_guard lock(mutex_);
      driver = std::move(driver_);
      runner = std::move(runner_);
      loader = std::move(loader_);
      stream = std::move(stream_);
    }
    driver.reset();
    runner.reset();
    stream.reset();  // the adapter's connections end before the loader they call into
    loader.reset();
    store_->flush();  // what the sources last said is in the database before the program ends
    if (options_.log) {
      if (const uint64_t failed = store_->failedWrites()) options_.log("store: " + std::to_string(failed) + " writes to the database failed");
      options_.log("stopped");
    }
  });
}

std::string Runtime::health() const {
  using nlohmann::json;
  std::vector<SourceRunner::Status> statuses;
  {
    std::lock_guard lock(mutex_);
    statuses = runner_ ? runner_->status() : initial_;
  }
  json sources = json::array();
  for (const SourceRunner::Status & s : statuses)
    sources.push_back({{"name", s.name},
                       {"datasets", s.datasets},
                       {"last_load", s.last_load ? json(*s.last_load) : json(nullptr)},
                       {"error", s.error.empty() ? json(nullptr) : json(s.error)}});
  return json{{"status", "ok"}, {"instruments", store_->snapshot()->quoteRowCount()}, {"restoring", !ready_.load()}, {"sources", std::move(sources)}}.dump();
}

std::string Runtime::sourcesStatus() const {
  using nlohmann::json;
  std::vector<SourceRunner::Status> statuses;
  {
    std::lock_guard lock(mutex_);
    statuses = runner_ ? runner_->status() : initial_;
  }
  const auto orNull = [](const std::string & text) { return text.empty() ? json(nullptr) : json(text); };
  const auto orNullTime = [](const std::optional<int64_t> & t) { return t ? json(*t) : json(nullptr); };
  json sources = json::array();
  for (const SourceRunner::Status & s : statuses)
    sources.push_back({{"name", s.name},
                       {"state", sourceState(s)},
                       {"datasets", s.datasets},
                       {"last_load", orNullTime(s.last_load)},
                       {"error", orNull(s.error)},
                       {"message", orNull(s.message)},
                       {"message_at", orNullTime(s.message_at)}});
  const int64_t now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
  return json{{"now", now}, {"restoring", !ready_.load()}, {"sources", std::move(sources)}}.dump();
}

}  // namespace market
