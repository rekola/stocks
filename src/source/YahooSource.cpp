#include "source/YahooSource.h"

#include "model/Dates.h"
#include "source/LeftOut.h"
#include "source/YahooChart.h"

#include <algorithm>

namespace {

// The instrument an entry is about: its ISIN is in the data (Yahoo gives none); a currency is its code.
InstrumentId baseOf(Batch & store, const ListEntry & e) {
  if (e.kind == InstrumentKind::Currency) return currencyNode(store, e.base);
  return addInstrumentUnlessSaid(store, "", e.name, e.kind, e.isin);
}

// What a row shows of the entry: a pair is named by its two currencies, not by the base's name, which every pair of that base would share.
Listing listingOf(const EdgeKey & edge, const ListEntry & e) {
  return Listing{edge, e.yahoo, "", "", "", e.kind == InstrumentKind::Currency ? e.base + "/" + e.quote : e.name};
}

// The edge of an entry, if the store has every part of it.
std::optional<EdgeKey> edgeOf(const Snapshot & s, const ListEntry & e) {
  const auto base = e.kind == InstrumentKind::Currency ? s.findInstrument(e.base) : s.findInstrumentByIsin(e.isin);
  const auto quote = s.findInstrument(e.quote);
  const auto market = s.findMarket(e.mic);
  const auto dataset = datasetKey(kYahooDataset);  // by its key: the facts of the dataset may be gone while its summary file is not
  if (!base || !quote || !market || !dataset) return std::nullopt;
  return EdgeKey{*base, *quote, *market, DatasetId{dataset->value}};
}

// The start of a day, in UTC seconds: the time of a placeholder quote. Never zero (a quote with no time is not subject to the store's "newest says" rule),
// and never the end of the day, which would beat a real quote earlier that day.
Timestamp startOfDay(int64_t day) { return (day - kUnixEpochDayNumber) * 86400; }

}  // namespace

bool YahooSource::parse(const std::string & body, const ListEntry & e, Store & store, std::string & error) {
  const Parsed parsed = parseEntry(body, e, store, error);
  if (parsed == Parsed::LeftOut) error = "left out: an instrument or a quote that cannot be named";
  return parsed == Parsed::Ok;
}

YahooSource::Parsed YahooSource::parseEntry(const std::string & body, const ListEntry & e, Store & store, std::string & error) {
  yahoo::DailyChart chart;
  if (!yahoo::parseDaily(body, chart, error)) return Parsed::Failed;
  // One entry is one publication: the bars, the listing and what is said of the instrument together. The edge is made here if the store has none
  // (an entry added to the list after the first start): the chart gives the instrument, the quote currency and the market.
  bool leftOut = false;
  store.batch([&](Batch & b) {
    const DatasetId dataset = b.addDataset(kYahooDataset, "Yahoo");
    const MarketId market = b.addMarket(e.mic, e.market);
    const InstrumentId base = baseOf(b, e);
    const InstrumentId quote = quoteNode(b, e.quote);
    // A part that cannot be named leaves the entry out: an edge with it would be refused, and the batch with it.
    if (!market.valid() || !base.valid() || !quote.valid()) {
      leftOut = true;
      return;
    }
    const EdgeKey edge{base, quote, market, dataset};
    yahoo::storeDaily(b, edge, listingOf(edge, e), chart);
  });
  return leftOut ? Parsed::LeftOut : Parsed::Ok;
}

bool YahooSource::hasEdges(const Snapshot & s) {
  const auto dataset = datasetKey(kYahooDataset);  // by its key, not by a fact: what the summary file kept is what counts
  if (!dataset) return false;
  for (const EdgeKey & k : s.quoteRowsSince(0))
    if (k.dataset == DatasetId{dataset->value}) return true;
  return false;
}

void YahooSource::prime(Store & store, const InstrumentList & list, SourceListener & listener) {
  LeftOut leftOut;
  // One batch, no bar and no request: every entry's base instrument (by ISIN, its kind and name said only where none is said), its quote currency,
  // its market, its listing and a placeholder quote of its old price. The store leaves out a quote older than the one it has, so a placeholder never
  // replaces a newer quote, whatever order the writes come in.
  store.batch([&](Batch & b) {
    const DatasetId dataset = b.addDataset(kYahooDataset, "Yahoo");
    for (const ListEntry & e : list) {
      const MarketId market = b.addMarket(e.mic, e.market);
      const InstrumentId base = baseOf(b, e);
      const InstrumentId quote = quoteNode(b, e.quote);
      if (!market.valid() || !base.valid() || !quote.valid() || !dataset.valid() || !(e.price > 0) || e.day <= kUnixEpochDayNumber) {
        leftOut.add(!e.isin.empty() ? e.isin : e.yahoo);
        session_->missing(e.yahoo);
        continue;
      }
      const EdgeKey edge{base, quote, market, dataset};
      b.setListing(listingOf(edge, e));
      b.setQuote(edge, Quote{e.price, kUndefined, kUndefined, startOfDay(e.day)});
    }
  });
  leftOut.say(listener, "yahoo: ", "entry", "entries");
  listener.changed();
}

void YahooSource::load(Store & store, Http & http, SourceListener & listener) {
  InstrumentList list = list_;
  if (fromFiles_) {
    std::string error;
    list = resolveList(spec_, error);
    if (list.empty()) {
      listener.message("yahoo: " + error);
      return;
    }
  }
  // What the store kept is read on a thread of its own: wait for it (this is the source's thread; nothing waits for it on the screen), and then
  // decide on what it found. No edge of the dataset: this is the first start (or the summary files were deleted or started over, or the program
  // runs with none). Some: they are what the last runs made, and nothing is written.
  store.waitRestored();
  if (listener.cancelled()) return;
  if (!hasEdges(*store.snapshot())) prime(store, list, listener);
  fill(list, store, http, listener);
}

void YahooSource::fill(const InstrumentList & list, Store & store, Http & http, SourceListener & listener) {
  if (session_->refused()) return;
  // The largest first (the list is sorted so already: a stable sort keeps the order of ties).
  std::vector<const ListEntry *> order;
  order.reserve(list.size());
  for (const ListEntry & e : list) order.push_back(&e);
  std::stable_sort(order.begin(), order.end(), [](const ListEntry * a, const ListEntry * b) { return a->cap > b->cap; });
  const YahooPace & pace = session_->pace();
  const YahooSession::Sleep sleep = [&](std::chrono::milliseconds d) { return listener.pause(d); };
  const std::string query = yahoo::dailyQuery(pace.range);
  LeftOut leftOut;  // said once, when the pass is done
  size_t asked = 0, none = 0;
  for (const ListEntry * entry : order) {
    const ListEntry & e = *entry;
    if (listener.cancelled()) return;
    if (session_->isMissing(e.yahoo)) continue;
    // What it has: a daily queue that was fetched less than a lifetime ago is good (a placeholder quote is no queue); the clock is the summary's `fetched`.
    const auto snapshot = store.snapshot();
    if (const auto edge = edgeOf(*snapshot, e))
      if (const auto day = snapshot->coverage(*edge, Resolution::Day); day && session_->now() - day->fetched < pace.lifetime.count()) continue;
    if (asked >= pace.passLimit) break;  // the next pass is after refreshInterval()
    asked++;
    std::string body, error;
    switch (session_->chart(http, e.yahoo, query, /*onDemand=*/false, sleep, body, error)) {
      case YahooSession::Answer::Stopped: return;
      case YahooSession::Answer::Refused:
        listener.message(error == "rate limited" ? "yahoo: rate limited, stopping" : "yahoo: refused, stopping");
        return;
      case YahooSession::Answer::Missing:
        session_->missing(e.yahoo);
        none++;
        continue;
      case YahooSession::Answer::Offline:
        listener.message("yahoo: " + e.yahoo + ": " + error);
        continue;
      case YahooSession::Answer::Ok: break;
    }
    switch (parseEntry(body, e, store, error)) {
      case Parsed::Ok: listener.changed(); break;
      case Parsed::LeftOut:  // it cannot be named, and will not be by asking again
        leftOut.add(!e.isin.empty() ? e.isin : e.yahoo);
        session_->missing(e.yahoo);
        break;
      case Parsed::Failed:  // an answer with no data: not asked again
        session_->missing(e.yahoo);
        none++;
        break;
    }
  }
  leftOut.say(listener, "yahoo: ", "entry", "entries");
  if (none > 0) listener.message("yahoo: " + std::to_string(none) + (none == 1 ? " ticker" : " tickers") + " it has no data for, not asked again");
}

InstrumentKind YahooSource::kindOfType(const std::string & type) {
  if (type == "EQUITY") return InstrumentKind::Company;
  if (type == "ETF") return InstrumentKind::Etf;
  if (type == "INDEX") return InstrumentKind::Index;
  if (type == "FUTURE") return InstrumentKind::Commodity;
  if (type == "CURRENCY") return InstrumentKind::Currency;
  return InstrumentKind::Other;
}
