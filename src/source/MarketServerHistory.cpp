#include "source/MarketServerHistory.h"

#include <nlohmann/json.hpp>

#include "model/Dates.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <set>
#include <stdexcept>
#include <unordered_map>

using json = nlohmann::json;
using Outcome = HistoryProvider::Outcome;

// The instant (UTC seconds) a bar starts at: a slot's, or a date's.
static Timestamp startOf(Resolution resolution, int64_t key) {
  return isDateResolution(resolution) ? (key - kUnixEpochDayNumber) * 86400 : instantOfSlot(resolution, key);
}

std::string marketServerEdgeId(const EdgeKey & e) {
  return text(NodeKey{e.base.value}) + "/" + text(NodeKey{e.quote.value}) + "/" + text(NodeKey{e.market.value}) + "/" + text(NodeKey{e.dataset.value});
}

namespace {

// A query value with everything but the unreserved characters as %XX: an id has "/" and its dataset may have "#".
std::string encoded(const std::string & s) {
  static const char hex[] = "0123456789ABCDEF";
  std::string out;
  for (char ch : s) {
    const unsigned c = static_cast<unsigned char>(ch);
    if (std::isalnum(static_cast<int>(c)) || ch == '-' || ch == '.' || ch == '_' || ch == '~') {
      out.push_back(ch);
    } else {
      out.push_back('%');
      out.push_back(hex[c >> 4]);
      out.push_back(hex[c & 15]);
    }
  }
  return out;
}

// What the server says of a failure: its "error", else the status.
std::string errorOf(const HttpResult & r) {
  const json doc = json::parse(r.body, nullptr, /*allow_exceptions=*/false);
  if (doc.is_object() && doc.contains("error") && doc["error"].is_string()) return doc["error"].get<std::string>();
  return r.body.empty() ? "no message" : r.body.substr(0, 200);
}

[[noreturn]] void malformed(const std::string & what) { throw std::runtime_error(what); }

// One column of an answer: `count` numbers, each null where undefined.
std::vector<double> column(const json & queue, const char * key, size_t count) {
  const auto it = queue.find(key);
  if (it == queue.end() || !it->is_array() || it->size() != count) malformed(std::string("the column ") + key);
  std::vector<double> out;
  out.reserve(count);
  for (const json & v : *it) {
    if (v.is_null()) out.push_back(kUndefined);
    else if (v.is_number() && std::isfinite(v.get<double>())) out.push_back(v.get<double>());
    else malformed(std::string("a value in ") + key);
  }
  return out;
}

struct Queue {
  Resolution resolution = Resolution::Day;
  QueueKind kind = QueueKind::Candle;
  std::vector<Candle> bars;
};

Queue queueOf(Resolution resolution, const json & queue) {
  if (!queue.is_object()) malformed("a queue");
  Queue out;
  out.resolution = resolution;
  const auto kind = queue.find("kind");
  if (kind == queue.end() || !kind->is_string()) malformed("a queue with no kind");
  const std::string k = kind->get<std::string>();
  if (k == "scalar") out.kind = QueueKind::Scalar;
  else if (k != "candle") malformed("the queue kind " + k);
  const auto keys = queue.find("keys");
  if (keys == queue.end() || !keys->is_array()) malformed("the column keys");
  const size_t count = keys->size();
  const std::vector<double> open = column(queue, "open", count), high = column(queue, "high", count), low = column(queue, "low", count),
                            close = column(queue, "close", count), volume = column(queue, "volume", count);
  for (size_t i = 0; i < count; i++) {
    const json & key = (*keys)[i];
    if (!key.is_number_integer()) malformed("a key");
    // As the server says it, null for null: nothing is made up (an open, a high or a low a source did not give stays undefined).
    out.bars.push_back({key.get<int64_t>(), open[i], high[i], low[i], close[i], volume[i]});
  }
  return out;
}

}  // namespace

MarketServerHistory::MarketServerHistory(std::string baseUrl, std::chrono::milliseconds lifetime) : url_(std::move(baseUrl)), lifetime_(lifetime) {
  while (!url_.empty() && url_.back() == '/') url_.pop_back();
}

void MarketServerHistory::setInstruments(std::vector<std::string> datasets, std::map<std::string, Timestamp> lastBars) {
  std::lock_guard lock(mutex_);
  datasets_ = std::move(datasets);
  lastBars_ = std::move(lastBars);
}

bool MarketServerHistory::takeListOutOfDate() { return listOutOfDate_.exchange(false); }

std::vector<std::string> MarketServerHistory::takeNotices() {
  std::lock_guard lock(mutex_);
  return std::exchange(notices_, {});
}

std::string MarketServerHistory::dataset() const {
  std::lock_guard lock(mutex_);
  return datasets_.empty() ? std::string() : datasets_.front();
}

std::vector<std::string> MarketServerHistory::datasets() const {
  std::lock_guard lock(mutex_);
  return datasets_;
}

MarketServerHistory::Request MarketServerHistory::requestOf(Period period) {
  switch (period) {
    case Period::Day: return Intraday;
    case Period::Week: return Hourly;
    case Period::Month:
    case Period::Quarter: return Daily;
    case Period::Year:
    case Period::Year3:
    case Period::Year10: return Weekly;
  }
  return Daily;
}

std::vector<Resolution> MarketServerHistory::resolutionsOf(int request) {
  switch (request) {
    case Intraday: return {Resolution::Min5, Resolution::Day};
    case Hourly: return {Resolution::Hour1, Resolution::Day};
    case Weekly: return {Resolution::Week};
    default: return {Resolution::Day};
  }
}

// A request for each queue the server keeps, as many edges at once as it takes; each is good for a few minutes, since the server changes only when it
// ingests.
std::vector<load::Offer> MarketServerHistory::offers() const {
  const auto offer = [&](Request id, std::vector<Period> fills) {
    load::Offer o;
    o.id = id;
    o.datasets = datasets();
    o.serves = [](const Snapshot & s, const EdgeKey & e) { return s.listing(e).has_value(); };
    o.gives = resolutionsOf(id);
    o.fills = std::move(fills);
    o.span = defaultKeep(o.gives.front()).value_or(std::chrono::seconds(0));
    o.edgesPerRequest = kBatch;
    o.freshness = load::freshnessOf(lifetime_);
    return o;
  };
  return {offer(Intraday, {Period::Day}), offer(Hourly, {Period::Week}), offer(Daily, {Period::Month, Period::Quarter}),
          offer(Weekly, {Period::Year, Period::Year3, Period::Year10})};
}

std::optional<std::chrono::seconds> MarketServerHistory::keep(Resolution resolution) const {
  switch (resolution) {
    case Resolution::Min5:
    case Resolution::Hour1:
    case Resolution::Day:
    case Resolution::Week: return defaultKeep(resolution);
    default: return std::nullopt;  // the server keeps no queue of any other
  }
}

HistoryProvider::Outcome MarketServerHistory::load(Store & store, Http & http, const EdgeKey & edge, int request, const Wait & wait) {
  return loadBatch(store, http, {edge}, request, wait).front();
}

std::vector<HistoryProvider::Outcome> MarketServerHistory::loadBatch(Store & store, Http & http, const std::vector<EdgeKey> & edges, int request,
                                                                     const Wait &) {
  if (edges.empty()) return {};
  const std::vector<Resolution> resolutions = resolutionsOf(request);
  std::vector<std::string> ids;
  std::string url = url_ + "/summary?edge=";
  for (const EdgeKey & e : edges) {
    ids.push_back(marketServerEdgeId(e));
    if (ids.size() > 1) url += ',';
    url += encoded(ids.back());
  }
  url += "&resolution=";
  for (size_t i = 0; i < resolutions.size(); i++) url += std::string(i ? "," : "") + name(resolutions[i]);

  const HttpResult r = http.get(url);
  if (r.status == 403 || r.status == 429) return std::vector<Outcome>(edges.size(), Outcome::Refused);
  if (r.status == 0 || r.status >= 500) return std::vector<Outcome>(edges.size(), Outcome::Offline);  // no answer, or the server is failing: again after the loader's pause
  if (r.status == 400) throw std::runtime_error("market-server: the request was refused as wrong (a bug of the application): " + errorOf(r));
  if (!r.ok()) throw std::runtime_error("market-server: HTTP " + std::to_string(r.status) + " from " + url_ + " (is it a market server?)");

  // An answer that is no summary at all (not JSON, no "instruments" and "missing") is a failure of the batch, and not of the edges: it may be a page
  // of a proxy or a server that is starting. It is not counted against any edge's tries (those are for a server that answered and has not loaded the
  // edge's queue). The first kBadAnswers in a row are Later (something did answer; the edges wait their own time and nothing else is held up); after
  // them every edge is Offline, so that the loader's pause applies to all its requests (one a minute) for as long as the answers stay bad. The first
  // proper answer ends it, and the edges are loaded with no restart.
  const json doc = json::parse(r.body, nullptr, /*allow_exceptions=*/false);
  const auto instruments = doc.is_object() ? doc.find("instruments") : doc.end(), missing = doc.is_object() ? doc.find("missing") : doc.end();
  if (!doc.is_object() || instruments == doc.end() || !instruments->is_array() || missing == doc.end() || !missing->is_array()) {
    int bad = 0;
    {
      std::lock_guard lock(mutex_);
      bad = ++badAnswers_;
    }
    notice("the answer is not a summary (" + std::string(doc.is_discarded() ? "not JSON" : "no \"instruments\" and \"missing\"") + "), asking again later");
    return std::vector<Outcome>(edges.size(), bad <= kBadAnswers ? Outcome::Later : Outcome::Offline);
  }
  {
    std::lock_guard lock(mutex_);
    badAnswers_ = 0;
    lastNotice_.clear();  // said again if it happens again
  }
  std::set<std::string> gone;
  for (const json & id : *missing)
    if (id.is_string()) gone.insert(id.get<std::string>());
  std::unordered_map<std::string, const json *> present;
  for (const json & instrument : *instruments) {
    const auto id = instrument.is_object() ? instrument.find("id") : instrument.end();
    if (instrument.is_object() && id != instrument.end() && id->is_string()) present[id->get<std::string>()] = &instrument;
  }

  // Each edge is read on its own: a part of the answer that cannot be read loses that edge, and the others are written as usual.
  struct Found {
    size_t edge;
    std::vector<Queue> queues;
  };
  std::vector<Outcome> outcomes(edges.size(), Outcome::Missing);
  std::vector<bool> written(edges.size(), false);
  std::vector<int> limits(edges.size(), kTries);  // how many times an edge may be answered Later
  bool listOutOfDate = false;
  std::vector<Found> writes;
  std::map<std::string, Timestamp> lastBars;
  {
    std::lock_guard lock(mutex_);
    lastBars = lastBars_;
  }
  for (size_t i = 0; i < edges.size(); i++) {
    if (gone.count(ids[i])) continue;  // Missing: the server has no such edge
    const auto at = present.find(ids[i]);
    if (at == present.end()) continue;  // in neither list: nothing is said of it, and it is not asked for again
    Found found{i, {}};
    try {
      const auto queues = at->second->find("queues");
      if (queues != at->second->end() && queues->is_object())
        for (Resolution resolution : resolutions) {
          const auto queue = queues->find(name(resolution));
          if (queue != queues->end()) found.queues.push_back(queueOf(resolution, *queue));
        }
    } catch (const std::runtime_error & e) {
      notice(ids[i] + ": " + e.what() + ", so it is left out");
      continue;  // Missing
    }
    written[i] = !found.queues.empty();
    // Everything the request asks for that the server has is written when no queue is missing, or each one that is missing is one the server cannot
    // have: /instruments says the latest bar the server holds of the edge in any queue, and a queue of a finer resolution than every one received
    // has a last bar that starts later than the daily one's (or the same instant, for a bar at midnight UTC, which is then not asked for again
    // either: the next look at the edge is in the request's lifetime). A queue that is missing and could be there is not loaded yet: Later.
    Timestamp latest = 0;
    Resolution finest = Resolution::Quarter;
    for (const Queue & q : found.queues) {
      if (!q.bars.empty()) latest = std::max(latest, startOf(q.resolution, q.bars.back().time));
      finest = std::min(finest, q.resolution);
    }
    const auto known = lastBars.find(ids[i]);
    // A bar received that starts later than the latest bar /instruments said of the edge proves that the list was read before an ingest: what it says is
    // no proof that a queue does not exist. The edge is Later, as where nothing is known, and the list is asked to be read again (listIsOutOfDate()).
    const bool outOfDate = known != lastBars.end() && latest > known->second;
    if (outOfDate) {
      listOutOfDate = true;
      limits[i] = kListTries;
    }
    bool complete = true;
    for (Resolution resolution : resolutions) {
      const bool got = std::any_of(found.queues.begin(), found.queues.end(), [&](const Queue & q) { return q.resolution == resolution; });
      if (got) continue;
      const bool cannotBe = !found.queues.empty() && resolution < finest && known != lastBars.end() && !outOfDate && known->second <= latest;
      if (!cannotBe) complete = false;
    }
    outcomes[i] = complete ? Outcome::Ok : Outcome::Later;
    if (!found.queues.empty()) writes.push_back(std::move(found));
  }
  if (!writes.empty())
    store.batch([&](Batch & b) {
      for (const Found & f : writes)
        for (const Queue & q : f.queues) b.appendCandles(edges[f.edge], q.resolution, q.bars, q.kind);
    });
  if (listOutOfDate) listOutOfDate_ = true;
  countTries(ids, request, outcomes, written, limits);
  return outcomes;
}

void MarketServerHistory::notice(const std::string & text) {
  std::lock_guard lock(mutex_);
  if (text != lastNotice_) notices_.push_back("market-server: " + text);
  lastNotice_ = text;
}

void MarketServerHistory::countTries(const std::vector<std::string> & ids, int request, std::vector<Outcome> & outcomes, const std::vector<bool> & written,
                                     const std::vector<int> & limits) {
  std::lock_guard lock(mutex_);
  for (size_t i = 0; i < ids.size(); i++) {
    const std::string counted = ids[i] + " " + std::to_string(request);
    if (outcomes[i] == Outcome::Later && ++later_[counted] >= limits[i]) {
      later_.erase(counted);
      // Given up. An edge whose bars were written has what the server has of it, and is done; one with nothing is not asked for again.
      outcomes[i] = written[i] ? Outcome::Ok : Outcome::Missing;
    } else if (outcomes[i] != Outcome::Later) {
      later_.erase(counted);
    }
  }
}
