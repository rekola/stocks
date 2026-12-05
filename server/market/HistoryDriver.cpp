#include "market/HistoryDriver.h"

#include <algorithm>
#include <cmath>

HistoryDriver::HistoryDriver(std::shared_ptr<Store> store, HistoryLoader & loader, Options options)
    : store_(std::move(store)), loader_(loader), options_(std::move(options)) {
  if (options_.batch == 0) options_.batch = 1;
  thread_ = std::thread([this] { run(); });
}

HistoryDriver::~HistoryDriver() { stop(); }

void HistoryDriver::stop() {
  {
    std::lock_guard lock(mutex_);
    stop_ = true;
  }
  wake_.notify_all();
  if (thread_.joinable()) thread_.join();
}

bool HistoryDriver::sleep(std::chrono::milliseconds d) {
  std::unique_lock lock(mutex_);
  wake_.wait_for(lock, d, [this] { return stop_; });
  return !stop_;
}

std::vector<EdgeKey> HistoryDriver::order(const Snapshot & snapshot) {
  struct Ranked {
    EdgeKey edge;
    double cap;
  };
  std::vector<Ranked> ranked;
  for (const EdgeKey & edge : snapshot.quoteRowsSince(0)) {
    double cap = -1;  // the edges that have none come after every one that has
    if (const auto value = snapshot.attribute(NodeRef(edge.base), "market-cap"))
      if (const auto number = asReal(*value); number && std::isfinite(*number) && *number >= 0) cap = *number;
    ranked.push_back({edge, cap});
  }
  std::stable_sort(ranked.begin(), ranked.end(), [](const Ranked & a, const Ranked & b) { return a.cap > b.cap; });
  std::vector<EdgeKey> edges;
  edges.reserve(ranked.size());
  for (const Ranked & r : ranked) edges.push_back(r.edge);
  return edges;
}

void HistoryDriver::run() {
  const auto stopped = [this] {
    std::lock_guard lock(mutex_);
    return stop_;
  };
  while (!stopped()) {
    const std::vector<EdgeKey> edges = order(*store_->snapshot());
    for (size_t from = 0; from < edges.size() && !stopped(); from += options_.batch) {
      const std::vector<EdgeKey> batch(edges.begin() + static_cast<std::ptrdiff_t>(from),
                                       edges.begin() + static_cast<std::ptrdiff_t>(std::min(edges.size(), from + options_.batch)));
      for (Period period : options_.periods) {
        if (stopped()) return;
        loader_.want(batch, period);
        // want() replaces what was wanted: the next period is named when the loader has done with this one.
        while (!loader_.waitIdleFor(options_.slice))
          if (stopped()) return;
      }
    }
    if (stopped()) return;
    sweeps_++;
    if (options_.log) options_.log("history: sweep " + std::to_string(sweeps_.load()) + " over " + std::to_string(edges.size()) + " edges done");
    if (!sleep(edges.empty() ? options_.empty_pause : options_.sweep_pause)) return;
  }
}
