#pragma once

#include "load/Stream.h"
#include "model/Store.h"
#include "source/Http.h"
#include "source/NordnetBooks.h"
#include "source/NordnetPrice.h"
#include "source/Sse.h"

#include <atomic>
#include <condition_variable>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// Nordnet's stream (plans/load-coordinator.md, "Realtime, and streams"): the prices of its indicator lists as they change, and the returns of a few
// single instruments. Only this file and its .cpp know the endpoints and the messages of it; what a message writes is `NordnetPrice.h`'s, the same
// function a poll of the lists writes through.
//
// CHANNELS. One connection each, a server-sent-events stream, kept by its own thread and its own `Http` (so that it can be cancelled alone):
//   - the lists, the names in `kListChannels` (WORLDMAP, COMMODITIES, the five countries' indices and the global and five countries' currencies): 13
//     connections, declared by `offer()` and followed all the time the program wants the stream;
//   - a single instrument, "returns:<orderBookId>": at most `kMaxInstrumentChannels`, for the few the person looks at that no list carries. Not in
//     `offer()` (its channels are fixed): `instrumentChannelsFor()` chooses and names them, and `connect()`/`disconnect()`/`carries()` serve them like
//     any other, so the day `Streams` can add and remove a channel nothing here changes. See the report that came with this file for what that needs.
//
// WHAT THE SERVER SENDS (read from the live endpoints): `id:N`, `event:`, `data:` and a blank line, ids from 1 on each connection, no comments, no
// `retry:`. On connecting, one `price` event for every order book of the list (the snapshot: so a reconnect closes its own gap), then a `price` event
// for each change (the currency lists, about a message a second a list; the indices and commodities only when something moves, nothing at all at night
// and at weekends) and a `heartbeat` event every 10 seconds, whatever the market does: `{"timeStampUTC":"2026-12-06 23:52:12","disconnectNow":null}`.
// `disconnectNow` is the server asking the client to go and come back: it is taken as the end of the connection. So a quiet list is not a silent
// one, and `offer().silence` is 35 seconds, three missed heartbeats and a little.
//
// THE CONNECTION'S EVENTS go to the `StreamEvents` given to `attach()` (a StreamSession's `events()`), from the connection's thread, under the lock
// `attach()` was given (the session's owner's): `opened` when the answer begins (a 2xx and its first bytes), `message(channel, edge)` for each price
// written, `heartbeat` for a heartbeat, for a message of an order book discovery has not found or that is not written (a delayed price for a
// realtime dataset), and for any other event or comment (it is alive), `dropped` when the answer ends, fails or is refused. A connection that
// `disconnect()` closed says nothing more, whatever its thread was doing. `connect()` and `disconnect()` never wait for a thread (a thread may
// be waiting for the lock their caller holds): the closed one winds down by itself and is joined later.
//
// DATA ARRIVES FROM THE PROVIDER and is treated as such: an event that is not JSON, not an object, or that names no known order book is ignored.
namespace nordnet {

class NordnetStream : public load::StreamAdapter {
 public:
  using HttpFactory = std::function<std::unique_ptr<Http>()>;

  // The ceiling of the single-instrument channels: each is a connection of its own (a thread, a socket and a TLS session), so only for the rows that are
  // looked at, never for a tier's worth. The one place it is set.
  static constexpr size_t kMaxInstrumentChannels = 6;
  static constexpr const char * kReturnsPrefix = "returns:";

  struct Options {
    std::string lists_url = "https://api.prod.nntech.io/market-data/v1/indicator/streaming/sse/list/";
    std::string returns_url = "https://api.prod.nntech.io/market-data/v1/streaming/returns/";
    // Three heartbeats (every 10 s) missed, and a little more.
    std::chrono::milliseconds silence{35000};
    std::chrono::milliseconds backoff_min{1000};
    std::chrono::milliseconds backoff_max{300000};
    size_t max_instrument_channels = kMaxInstrumentChannels;
    // The prices of every connection are written together, at most this often: a message is told to the session at once (the edge is carried), and its write
    // waits for the next flush, one store publication for all the connections' messages of the interval (13 lists at a message a second each would
    // otherwise publish 17 times a second). Zero: each chunk is written as it arrives.
    std::chrono::milliseconds coalesce{250};
  };

  // `books` is what discovery found (`NordnetSource::books()`), `makeHttp` gives each connection its own client.
  NordnetStream(Store &, std::shared_ptr<Books> books);
  NordnetStream(Store &, std::shared_ptr<Books> books, HttpFactory, Options);
  // Closes every connection and waits for its thread (`closeAll()`).
  ~NordnetStream() override;
  NordnetStream(const NordnetStream &) = delete;
  NordnetStream & operator=(const NordnetStream &) = delete;

  struct Hooks {
    // Held while an event is told (and by the session's owner while it ticks): the session is not thread safe.
    std::mutex * lock = nullptr;
    // Called, with no lock, after a connection has dropped: the owner ticks its session soon (a drop is a thing to be answered, not waited for).
    std::function<void()> wake;
    // What to show a person: "nordnet stream: WORLDMAP: HTTP 403".
    std::function<void(const std::string &)> say;
    // Called, with no lock, after prices were written to the store (a flush, or a chunk when `coalesce` is zero): the program tells its display. Any thread.
    std::function<void()> changed;
  };
  // Where the events go. A connection made before this waits for it (its thread does, `connect()` never does), so the owner may start following the stream
  // (`HistoryLoader::followStreams()`, which connects at once) and hand over its `streamEvents()` after.
  void attach(load::StreamEvents & events) { attach(events, Hooks()); }
  void attach(load::StreamEvents &, Hooks);

  // load::StreamAdapter
  load::StreamOffer offer() const override;
  void connect(const std::string & channel) override;
  void disconnect(const std::string & channel) override;
  std::vector<EdgeKey> carries(const std::string & channel) const override;

  // The single-instrument channels for the edges the person looks at, in the order they are given: the first `max_instrument_channels` of them
  // that have an order book (their listing says it) and that no list carries, named. Replaces what was chosen before.
  std::vector<std::string> instrumentChannelsFor(const std::vector<EdgeKey> & looked_at);
  static bool isInstrumentChannel(const std::string & channel) { return channel.rfind(kReturnsPrefix, 0) == 0; }

  // Closes every connection, waits for the threads, and says nothing more to the events: for the program's end, BEFORE the session whose events
  // these are goes (`StreamSession` keeps its adapter longer than its own state, so its destruction alone would leave a thread talking to a session that
  // is gone). Not with the lock `attach()` was given held: a thread may be waiting for it. Said again, it does nothing.
  void closeAll();

  // How many connections are open or opening (threads running that have not been told to stop): for a test, and for the person who asks what it costs.
  size_t connections() const;

 private:
  struct Connection {
    std::string channel;
    std::unique_ptr<Http> http;
    std::thread thread;
    std::atomic<bool> stopped{false};  // told to stop (disconnect()), or ended on its own: nothing more is said of it
    std::atomic<bool> done{false};     // the thread has finished (it may be joined without waiting)
    // The thread's own:
    sse::Parser parser;
    EdgeKey instrument_edge{};  // of a single-instrument channel
    std::string order_book;     // its book
  };
  struct Told;  // what a chunk said, before it is written

  void run(const std::shared_ptr<Connection> &);
  bool take(Connection &, std::string_view chunk);
  void tell(Connection &, const std::function<void(load::StreamEvents &)> &);
  std::string urlOf(const std::string & channel, const Connection * = nullptr) const;
  void reap();  // joins the threads that have finished (mutex_ held)
  void say(const std::string &) const;

  // What is to be written at the next flush, in the order it was said (a range or a change a message leaves undefined keeps what is there, so each message is
  // applied as it came and the result is what writing them one by one gives).
  struct Queued {
    bool returns = false;
    EdgeKey edge{};
    IndicatorPrice price;
    ReturnsBlock block;
  };
  std::optional<EdgeKey> accepted(const Snapshot &, const Connection &, const Told &) const;  // the edge a message would be written to, none: it is not written
  void enqueue(std::vector<Queued> &&);
  void flushLoop();
  void writeQueued(std::vector<Queued> &);
  void tellChanged() const;

  Store & store_;
  std::shared_ptr<Books> books_;
  HttpFactory make_http_;
  Options options_;

  mutable std::mutex mutex_;
  std::condition_variable attached_;  // events_ was set, or a connection was stopped (mutex_)
  load::StreamEvents * events_ = nullptr;
  Hooks hooks_;
  std::map<std::string, std::shared_ptr<Connection>> live_;  // by channel
  std::vector<std::shared_ptr<Connection>> retired_;        // told to stop, their threads not yet joined
  std::map<std::string, EdgeKey> instruments_;               // the single-instrument channels chosen, by name

  std::mutex queue_mutex_;  // never held with mutex_, or while writing
  std::condition_variable queue_cv_;
  std::vector<Queued> queue_;
  bool flush_stop_ = false;
  std::thread flusher_;  // started by the first message, joined by closeAll()
};

}  // namespace nordnet
