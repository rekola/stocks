#include "source/NordnetStream.h"

#include "model/Group.h"
#include "source/DatasetCodes.h"
#include "source/NordnetHeaders.h"
#include "source/NordnetPrice.h"

#include <algorithm>
#include <cctype>
#include <iterator>
#include <nlohmann/json.hpp>

using nlohmann::json;

namespace nordnet {

namespace {

// An order book id is what the stream's URL is made of: a uuid, and nothing that could change the URL.
bool plainId(const std::string & id) {
  return !id.empty() && id.size() <= 64 && std::all_of(id.begin(), id.end(), [](unsigned char c) { return std::isalnum(c) || c == '-' || c == '_'; });
}

}  // namespace

// What one event of a chunk said, read before anything is written.
struct NordnetStream::Told {
  enum class Kind { Alive, Price, Returns, Disconnect } kind = Kind::Alive;
  IndicatorPrice price;
  ReturnsBlock returns;
};

NordnetStream::NordnetStream(Store & store, std::shared_ptr<Books> books)
    : NordnetStream(store, std::move(books), [] { return makeHttp(); }, Options()) {}

NordnetStream::NordnetStream(Store & store, std::shared_ptr<Books> books, HttpFactory make_http, Options options)
    : store_(store), books_(std::move(books)), make_http_(std::move(make_http)), options_(std::move(options)) {}

NordnetStream::~NordnetStream() { closeAll(); }

void NordnetStream::attach(load::StreamEvents & events, Hooks hooks) {
  std::lock_guard<std::mutex> lock(mutex_);
  events_ = &events;
  hooks_ = std::move(hooks);
  work_.notify_all();
}

load::StreamOffer NordnetStream::offer() const {
  load::StreamOffer offer;
  for (const char * name : kListChannels) offer.channels.push_back(name);
  offer.silence = options_.silence;
  offer.backoff_min = options_.backoff_min;
  offer.backoff_max = options_.backoff_max;
  offer.max_extra = options_.max_instrument_channels;
  return offer;
}

std::vector<EdgeKey> NordnetStream::carries(const std::string & channel) const {
  if (isInstrumentChannel(channel)) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = instruments_.find(channel);
    return it == instruments_.end() ? std::vector<EdgeKey>() : std::vector<EdgeKey>{it->second};
  }
  return books_->edgesOf(channel);
}

std::vector<std::string> NordnetStream::instrumentChannelsFor(const std::vector<EdgeKey> & looked_at) {
  std::map<std::string, EdgeKey> chosen;
  std::vector<std::string> names;
  const auto snapshot = store_.snapshot();
  const auto nordnetDataset = snapshot->findDataset(kNordnetDataset);
  for (const EdgeKey & edge : looked_at) {
    if (names.size() >= options_.max_instrument_channels) break;
    if (!nordnetDataset || edge.dataset != *nordnetDataset || books_->onAnyList(edge)) continue;  // Nordnet's own listings, and what a list does not carry
    const auto listing = snapshot->listing(edge);
    if (!listing || !plainId(listing->orderBook)) continue;
    const std::string channel = kReturnsPrefix + listing->orderBook;
    if (chosen.emplace(channel, edge).second) names.push_back(channel);
  }
  std::lock_guard<std::mutex> lock(mutex_);
  instruments_ = std::move(chosen);
  return names;
}

size_t NordnetStream::connections() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return static_cast<size_t>(std::count_if(live_.begin(), live_.end(), [](const auto & c) { return c.second->http && !c.second->stopped; }));
}

void NordnetStream::say(const std::string & text) const {
  std::function<void(const std::string &)> say;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    say = hooks_.say;
  }
  if (say) say(text);
}

std::string NordnetStream::urlOf(const std::string & channel, const Connection * c) const {
  if (!isInstrumentChannel(channel)) return options_.lists_url + channel;
  return c && plainId(c->order_book) ? options_.returns_url + c->order_book : std::string();
}

void NordnetStream::connect(const std::string & channel) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (closing_) return;
  auto c = std::make_shared<Connection>();
  c->channel = channel;
  const bool instrument = isInstrumentChannel(channel);
  if (instrument) {
    if (const auto chosen = instruments_.find(channel); chosen != instruments_.end()) {
      c->instrument_edge = chosen->second;
      if (const auto listing = store_.snapshot()->listing(chosen->second)) c->order_book = listing->orderBook;
    }
  }
  auto & slot = live_[channel];
  if (slot) slot->stop();
  slot = std::move(c);

  // Grow only to the number wanted at once. A worker cancelling an old stream still counts.
  auto & workers = instrument ? instrument_workers_ : list_workers_;
  const size_t limit = instrument ? options_.max_instrument_channels : std::size(kListChannels);
  const auto wanted = std::count_if(live_.begin(), live_.end(), [instrument](const auto & entry) {
    return isInstrumentChannel(entry.first) == instrument && !entry.second->stopped;
  });
  if (workers.size() < std::min(limit, static_cast<size_t>(wanted)))
    workers.emplace_back([this, instrument] { serve(instrument); });
  work_.notify_all();
}

void NordnetStream::disconnect(const std::string & channel) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (const auto it = live_.find(channel); it != live_.end()) {
    it->second->stop();
    live_.erase(it);
  }
}

void NordnetStream::serve(bool instrument) {
  for (;;) {
    std::shared_ptr<Connection> c;
    {
      std::unique_lock<std::mutex> lock(mutex_);
      work_.wait(lock, [&] {
        if (closing_) return true;
        if (!events_) return false;
        // The current subscriptions are the queue. A row scrolled away while waiting has already disappeared.
        for (const auto & [name, candidate] : live_) {
          if (isInstrumentChannel(name) == instrument && !candidate->stopped && !candidate->http) {
            c = candidate;
            return true;
          }
        }
        return false;
      });
      if (closing_) return;
      c->http = make_http_();
    }
    run(c);
    // Release the client outside the session lock, before claiming another channel.
    std::unique_ptr<Http> finished;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      finished = std::move(c->http);
    }
  }
}

void NordnetStream::closeAll() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (closing_) return;
    closing_ = true;
    events_ = nullptr;
    for (auto & entry : live_) entry.second->stop();
    live_.clear();
    work_.notify_all();
  }
  for (auto & worker : list_workers_) worker.join();
  for (auto & worker : instrument_workers_) worker.join();
  {  // every connection is gone: what they said is written, and the flusher ends
    std::lock_guard<std::mutex> lock(queue_mutex_);
    flush_stop_ = true;
  }
  queue_cv_.notify_all();
  if (flusher_.joinable()) flusher_.join();
}

void NordnetStream::tell(Connection & c, const std::function<void(load::StreamEvents &)> & f) {
  load::StreamEvents * events = nullptr;
  std::mutex * lock = nullptr;
  {
    std::lock_guard<std::mutex> guard(mutex_);
    events = events_;
    lock = hooks_.lock;
  }
  if (!events || c.stopped) return;
  std::unique_lock<std::mutex> held;
  if (lock) held = std::unique_lock<std::mutex>(*lock);
  if (c.stopped) return;  // closed while it waited for the lock
  f(*events);
}

void NordnetStream::run(const std::shared_ptr<Connection> & c) {
  if (c->stopped) return;
  const std::string url = urlOf(c->channel, c.get());
  HttpResult result;
  if (url.empty()) {
    result.error = "no order book";
  } else {
    const int quiet = static_cast<int>(options_.silence.count() / 500);  // twice the silence the session waits, in seconds: its own is the first to end it
    result = c->http->stream(
        url, streamHeaders(url),
        [&](int status) {
          if (status >= 200 && status < 300) tell(*c, [&](load::StreamEvents & e) { e.opened(c->channel); });
        },
        [&](std::string_view chunk) { return !c->stopped && take(*c, chunk); }, quiet);
  }
  if (!c->stopped) {
    // It ended, or failed, or was refused, or said disconnectNow: told once, and then it is over (the session connects again, after its back-off).
    const bool unfinished = c->parser.finish();
    say("nordnet stream: " + c->channel + ": " +
        (result.status == 0 ? (result.error.empty() ? std::string("ended") : result.error) : result.status >= 200 && result.status < 300 ? std::string("ended") : "HTTP " + std::to_string(result.status)) +
        (unfinished ? " (in the middle of an event)" : ""));
    tell(*c, [&](load::StreamEvents & e) { e.dropped(c->channel); });
    c->stopped = true;
  }
  const std::function<void()> wake = [&] {
    std::lock_guard<std::mutex> guard(mutex_);
    return hooks_.wake;
  }();
  if (wake) wake();
}

std::optional<EdgeKey> NordnetStream::accepted(const Snapshot & snapshot, const Connection & c, const Told & t) const {
  if (t.kind == Told::Kind::Price) {
    // A message for an order book discovery did not find is ignored: there is no edge for it. It is written to the edge discovery made of this book (a price
    // that names another source would make another edge, which has no listing), and a delayed price is never written to a dataset that says it is realtime.
    const auto known = books_->find(t.price.orderBookId);
    if (!known || !t.price.hasBar) return std::nullopt;
    const auto dataset = snapshot.findDataset(t.price.priceSource == "MORNINGSTAR" ? kMorningstarDataset : kNordnetDataset);
    if (!dataset || *dataset != known->dataset) return std::nullopt;
    if (timelinessOf(snapshot, known->dataset) == Timeliness::Realtime && t.price.accessType != "REALTIME") return std::nullopt;
    return known;
  }
  if (t.returns.orderBookId != c.order_book || (!t.returns.changes.says() && !t.returns.ranges.says())) return std::nullopt;
  return c.instrument_edge;
}

void NordnetStream::enqueue(std::vector<Queued> && items) {
  if (items.empty()) return;
  {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    if (flush_stop_) return;
    if (!flusher_.joinable()) flusher_ = std::thread([this] { flushLoop(); });
    for (Queued & q : items) queue_.push_back(std::move(q));
  }
  queue_cv_.notify_all();
}

void NordnetStream::tellChanged() const {
  std::function<void()> changed;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    changed = hooks_.changed;
  }
  if (changed) changed();
}

void NordnetStream::writeQueued(std::vector<Queued> & items) {
  if (items.empty()) return;
  try {
    store_.batch([&](Batch & b) {
      for (const Queued & q : items) {
        if (q.returns)
          writeReturns(b, q.edge, q.block);
        else
          writeIndicatorPrice(b, q.edge.base, q.edge.quote, q.edge.market, q.price);
      }
    });
  } catch (const std::exception &) {
    // nothing of a batch that threw is applied
  }
  tellChanged();
}

void NordnetStream::flushLoop() {
  std::unique_lock<std::mutex> lock(queue_mutex_);
  for (;;) {
    queue_cv_.wait(lock, [&] { return flush_stop_ || !queue_.empty(); });
    if (!flush_stop_) {  // the interval: what more comes in it is written with this
      queue_cv_.wait_for(lock, options_.coalesce, [&] { return flush_stop_; });
    }
    std::vector<Queued> items;
    items.swap(queue_);
    const bool last = flush_stop_;
    lock.unlock();
    writeQueued(items);
    lock.lock();
    if (last && queue_.empty()) return;
  }
}

bool NordnetStream::take(Connection & c, std::string_view chunk) {
  const std::vector<sse::Item> items = c.parser.feed(chunk);
  if (c.parser.failed()) return false;
  const bool instrument = isInstrumentChannel(c.channel);

  // What the events say, first, with no store involved.
  std::vector<Told> told;
  told.reserve(items.size());
  for (const sse::Item & item : items) {
    Told t;  // a comment, or an event of a kind not known, is a sign of life and no more
    if (item.kind == sse::Item::Kind::Event) {
      const std::string & type = item.event.type;
      if (type == "price" || type == "returns" || type == "heartbeat") {
        const json data = json::parse(item.event.data, nullptr, /*allow_exceptions=*/false);
        if (type == "price" && !instrument) {
          if (auto price = parseIndicatorPrice(data)) {
            t.kind = Told::Kind::Price;
            t.price = std::move(*price);
          }
        } else if (type == "returns" && instrument) {
          if (auto block = parseReturns(data)) {
            t.kind = Told::Kind::Returns;
            t.returns = std::move(*block);
          }
        } else if (type == "heartbeat" && data.is_object()) {
          const auto it = data.find("disconnectNow");  // the server asks the client to go away and come back
          if (it != data.end() && !it->is_null() && !(it->is_boolean() && !it->get<bool>())) t.kind = Told::Kind::Disconnect;
        }
      }
    }
    told.push_back(std::move(t));
  }

  std::vector<std::optional<EdgeKey>> wrote(told.size());
  if (options_.coalesce.count() > 0) {
    // Told to the session as written, and written at the next flush with every connection's.
    std::vector<Queued> queued;
    std::shared_ptr<const Snapshot> snapshot;
    for (size_t i = 0; i < told.size(); i++) {
      const Told & t = told[i];
      if (t.kind != Told::Kind::Price && t.kind != Told::Kind::Returns) continue;
      if (!snapshot) snapshot = store_.snapshot();
      const auto edge = accepted(*snapshot, c, t);
      if (!edge) continue;
      wrote[i] = edge;
      Queued q;
      q.returns = t.kind == Told::Kind::Returns;
      q.edge = *edge;
      if (q.returns)
        q.block = t.returns;
      else
        q.price = t.price;
      queued.push_back(std::move(q));
    }
    enqueue(std::move(queued));
  }

  // One publication for the chunk, however many prices it holds.
  const bool writes = options_.coalesce.count() <= 0 && std::any_of(told.begin(), told.end(), [](const Told & t) { return t.kind == Told::Kind::Price || t.kind == Told::Kind::Returns; });
  if (writes) {
    try {
      store_.batch([&](Batch & b) {
        for (size_t i = 0; i < told.size(); i++) {
          const Told & t = told[i];
          if (t.kind == Told::Kind::Price) {
            // A message for an order book discovery did not find is ignored: there is no edge for it.
            const auto known = books_->find(t.price.orderBookId);
            if (!known) continue;
            // It is written to the edge discovery made of this book: a price that names another source would make another edge, which has no listing.
            const DatasetId dataset = datasetOfPriceSource(b, t.price.priceSource);
            if (dataset != known->dataset) continue;
            // A delayed price is never written to a dataset that says it is realtime (the dataset's `timeliness` fact, which its source states: none says it
            // today, so none is kept out, and the day Nordnet's says realtime, the delayed indices are).
            if (timelinessOf(b.view(), dataset) == Timeliness::Realtime && t.price.accessType != "REALTIME") continue;
            wrote[i] = writeIndicatorPrice(b, known->base, known->quote, known->market, t.price);
          } else if (t.kind == Told::Kind::Returns) {
            if (t.returns.orderBookId != c.order_book) continue;  // another instrument's: not this channel's
            if (writeReturns(b, c.instrument_edge, t.returns)) wrote[i] = c.instrument_edge;
          }
        }
      });
    } catch (const std::exception &) {
      std::fill(wrote.begin(), wrote.end(), std::nullopt);  // nothing of a batch that threw is applied
    }
    if (std::any_of(wrote.begin(), wrote.end(), [](const auto & w) { return w.has_value(); })) tellChanged();
  }

  for (size_t i = 0; i < told.size(); i++) {
    if (c.stopped) return false;
    if (told[i].kind == Told::Kind::Disconnect) return false;  // no heartbeat for it: a server that asks to be left must not look healthy
    if (wrote[i])
      tell(c, [&](load::StreamEvents & e) { e.message(c.channel, *wrote[i]); });
    else
      tell(c, [&](load::StreamEvents & e) { e.heartbeat(c.channel); });
  }
  return !c.stopped;
}

}  // namespace nordnet
