#pragma once

#include "history/HistoryProvider.h"
#include "load/Planner.h"
#include "model/Dates.h"

#include <optional>

// The moment the plans are made: noon UTC on 1 December 2026, a Tuesday, just after the newest bars of the fixtures.
constexpr Timestamp kPlanNow = (dayNumber(2026, 12, 1) - kUnixEpochDayNumber) * 86400 + 12 * 3600;

// What a provider's offers make of a need, as the history loader plans it: the request it would ask for, or none.
inline std::optional<int> requestFor(const HistoryProvider & provider, const Snapshot & snapshot, const EdgeKey & edge, Period period, const load::Record & record = {}) {
  const std::vector<load::Offer> offers = provider.offers();
  const auto tasks = load::plan({{edge, provider.needFor(snapshot, edge, period), load::Tier::Visible}}, snapshot, load::coverageOf(snapshot), record, offers, {},
                                load::newestFromQuotes(snapshot, kPlanNow), kPlanNow);
  if (tasks.empty()) return std::nullopt;
  return offers[tasks.front().offer].id;
}

// The record after an answer for every queue the edge has now, as the loader leaves it.
inline load::Record answeredRecord(const Snapshot & snapshot, const EdgeKey & edge) {
  load::Record record;
  for (Resolution r : snapshot.queues(edge)) {
    load::Answer a;
    a.edge = edge;
    a.resolution = r;
    a.after = snapshot.coverage(edge, r);
    a.now = kPlanNow;
    record.answered(a);
  }
  return record;
}
