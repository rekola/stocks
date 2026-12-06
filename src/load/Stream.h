#pragma once

#include "load/Coordinator.h"

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <unordered_set>
#include <vector>

// Streams (plans/load-coordinator.md, "Realtime, and streams"): an adapter that is pushed to (a socket that sends quotes and the day's bar as they
// change) is not polled while its stream is healthy. Only one adapter will have one, so the poll path carries the program and a stream is an
// optimisation for that adapter: the coordinator works without it, and what a message writes is what a poll writes (`setQuote`, the day's bar), so
// nothing that reads the store knows which was used.
//
// `Streams` is the decisions, as a state machine with no thread, no socket and no clock but the one it is given: the subscription set (the edges wanted
// in order, up to the number the stream takes), whether the stream is healthy (a message or a heartbeat within `silence`), the edges to poll in its
// place, the reconnection with a back-off, and the edges whose gap is to be closed on a new connection: a stream is never trusted to have lost
// nothing. `StreamSession` is it joined to an adapter.
namespace load {

// What a stream adapter declares.
struct StreamOffer {
  size_t max_edges = 100;                          // how many edges it can be subscribed to at once
  std::chrono::milliseconds silence{30000};        // no message and no heartbeat for this long: the stream is broken
  std::chrono::milliseconds backoff_min{1000};     // before the first new connection after a break, doubled for each break up to the next
  std::chrono::milliseconds backoff_max{300000};
  std::function<bool(const EdgeKey &)> serves;     // which edges it can subscribe to (none: all)
};

class StreamAdapter {
 public:
  virtual ~StreamAdapter() = default;
  virtual StreamOffer offer() const = 0;
  // Opens the connection; the adapter says `opened()` (or `dropped()`) of the session when it knows. Messages are said with `message()`.
  virtual void connect() = 0;
  virtual void disconnect() = 0;
  virtual void subscribe(const std::vector<EdgeKey> &) = 0;
  virtual void unsubscribe(const std::vector<EdgeKey> &) = 0;
};

// What the adapter tells of its connection.
class StreamEvents {
 public:
  virtual ~StreamEvents() = default;
  virtual void opened() = 0;
  virtual void message(const EdgeKey &) = 0;
  virtual void heartbeat() = 0;
  virtual void dropped() = 0;
};

// What to do now.
struct StreamStep {
  bool connect = false;
  bool disconnect = false;
  std::vector<EdgeKey> subscribe, unsubscribe;
  std::vector<EdgeKey> poll_now;  // the stream broke: these were on it, and are read at once
  std::vector<EdgeKey> expire;    // a new connection after a break: what was on the stream before it has a gap, to be closed by the history offers
  std::optional<int64_t> until;   // look again at this time (steady, ms)
};

class Streams {
 public:
  Streams(Clock, StreamOffer);

  // The edges wanted, the most wanted first (visible, then watched): the first `max_edges` of those the stream serves are subscribed.
  void want(const std::vector<EdgeKey> &);
  // What the adapter says.
  void opened();
  void message(const EdgeKey &);
  void heartbeat();
  void dropped();

  StreamStep step();
  // Whether an edge is read by polling now: unless it is subscribed on a stream that is healthy.
  bool shouldPoll(const EdgeKey &) const;
  bool healthy() const;

 private:
  enum class State : uint8_t { Disconnected, Connecting, Connected };
  void broke(bool disconnect);
  void alive();

  Clock clock_;
  StreamOffer offer_;
  State state_ = State::Disconnected;
  std::vector<EdgeKey> wanted_;
  std::unordered_set<EdgeKey> subscribed_;
  std::vector<EdgeKey> lost_, poll_now_, expire_;
  bool disconnect_ = false;
  int64_t activity_ = 0;   // steady ms of the last message or heartbeat (or of the connection being made)
  int64_t retry_at_ = 0;
  std::chrono::milliseconds backoff_;
};

// A stream adapter and its decisions, on one thread: `tick()` makes what `Streams::step()` says; the adapter's events (from any thread, once a real one
// has threads: the session is then locked by its owner) are `events()`.
class StreamSession {
 public:
  // `expire` is told of the edges whose gap is to be closed (the coordinator's `expire()`).
  StreamSession(std::shared_ptr<StreamAdapter>, Clock, std::function<void(const std::vector<EdgeKey> &)> expire);
  void want(const std::vector<EdgeKey> & edges) { streams_.want(edges); }
  StreamEvents & events() { return events_; }
  // Does what is due; the time to call again (steady, ms), if any.
  std::optional<int64_t> tick();
  const Streams & streams() const { return streams_; }
  // Whether the edge is read by polling now.
  bool shouldPoll(const EdgeKey & edge) const { return streams_.shouldPoll(edge); }

 private:
  struct Events : StreamEvents {
    explicit Events(Streams & s) : streams(s) {}
    void opened() override { streams.opened(); }
    void message(const EdgeKey & e) override { streams.message(e); }
    void heartbeat() override { streams.heartbeat(); }
    void dropped() override { streams.dropped(); }
    Streams & streams;
  };
  std::shared_ptr<StreamAdapter> adapter_;
  Streams streams_;
  Events events_;
  std::function<void(const std::vector<EdgeKey> &)> expire_;
};

}  // namespace load
