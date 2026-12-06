#pragma once

#include "history/HistoryProvider.h"
#include "load/Planner.h"

#include <chrono>
#include <optional>

// What a provider's offers make of a need, as the history loader plans it: the request it would ask for, or none.
inline std::optional<int> requestFor(const HistoryProvider & provider, const Snapshot & snapshot, const EdgeKey & edge, Period period, const load::Record & record = {}) {
  const std::vector<load::Offer> offers = provider.offers();
  const Timestamp now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
  const auto tasks = load::plan({{edge, provider.needFor(snapshot, edge, period), load::Tier::Visible}}, snapshot, load::coverageOf(snapshot), record, offers, {},
                                load::newestFromQuotes(snapshot, now), now);
  if (tasks.empty()) return std::nullopt;
  return offers[tasks.front().offer].id;
}

// The record after an answer for every queue the edge has now, as the loader leaves it.
inline load::Record answeredRecord(const Snapshot & snapshot, const EdgeKey & edge) {
  load::Record record;
  const Timestamp now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
  for (Resolution r : snapshot.queues(edge)) {
    load::Answer a;
    a.edge = edge;
    a.resolution = r;
    a.after = snapshot.coverage(edge, r);
    a.now = now;
    record.answered(a);
  }
  return record;
}
