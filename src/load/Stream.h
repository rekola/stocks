#pragma once

#include "load/Coordinator.h"

#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

// Streams (plans/load-coordinator.md, "Realtime, and streams"): an adapter that is pushed to is not polled for what its stream carries while the stream is
// healthy. Only one adapter has one (Nordnet's, a server-sent-events connection for each of its lists), so the poll path carries the program and a stream is
// an optimisation for that adapter: the coordinator works without it, and what a message writes is what a poll writes (`setQuote`, the day's bar), so nothing
// that reads the store knows which was used.
//
// A stream is made of CHANNELS: a connection that carries the prices of a set of edges the adapter knows (a list: WORLDMAP, COMMODITIES, ...). There is no
// subscription of edges: the channels are the ones the adapter declares, all followed while the session runs, and a channel carries what it carries.
//
// `Streams` is the decisions, as a state machine with no thread, no socket and no clock but the one it is given: for each channel whether it is healthy (a
// message or a heartbeat within `silence` of the last), when to connect again after a break (a back-off that doubles for each break and starts over when the
// channel says something), the edges to read by polling at once when a channel breaks, and the edges whose gap is to be closed when it is back: a stream is
// never trusted to have lost nothing. `StreamSession` is it joined to an adapter.
namespace load {

// What a stream adapter declares.
struct StreamOffer {
  std::vector<std::string> channels;               // the names of the connections it keeps ("WORLDMAP")
  std::chrono::milliseconds silence{30000};        // no message and no heartbeat on a channel for this long: it is broken
  std::chrono::milliseconds backoff_min{1000};     // before a new connection after a break, doubled for each break up to the next
  std::chrono::milliseconds backoff_max{300000};
  // Channels that come and go with what the person looks at (one instrument's own stream): at most this many at once, the most wanted first. None: zero.
  size_t max_extra = 0;
};

class StreamAdapter {
 public:
  virtual ~StreamAdapter() = default;
  virtual StreamOffer offer() const = 0;
  // Opens the connection of a channel; the adapter then says `opened()` (or `dropped()`) of the session, and `message()` for each price it brings.
  virtual void connect(const std::string & channel) = 0;
  virtual void disconnect(const std::string & channel) = 0;
  // The edges whose prices the channel brings, as far as it is known (the instruments on the list): asked when the channel breaks or is back.
  virtual std::vector<EdgeKey> carries(const std::string & channel) const = 0;
};

// What the adapter tells of its connections. Any thread, once a real adapter has threads: the session is then locked by its owner.
class StreamEvents {
 public:
  virtual ~StreamEvents() = default;
  virtual void opened(const std::string & channel) = 0;
  virtual void message(const std::string & channel, const EdgeKey &) = 0;
  virtual void heartbeat(const std::string & channel) = 0;  // the connection is alive and has nothing to say
  virtual void dropped(const std::string & channel) = 0;
};

// What to do now.
struct StreamStep {
  std::vector<std::string> connect, disconnect;  // channels
  std::vector<EdgeKey> poll_now;  // a channel broke: what it carried and no healthy channel carries is read by polling at once
  std::vector<EdgeKey> expire;    // a channel is back after a break: what it carried has a gap, to be closed by the history offers
  std::optional<int64_t> until;   // look again at this time (steady, ms)
};

class Streams {
 public:
  Streams(Clock, StreamOffer);

  // Whether the channels are to be kept (the program wants the stream); they are not before it is called with true.
  void follow(bool);
  // The extra channels wanted now, the most wanted first (their names are the adapter's: `carries()` says what each carries). Up to `max_extra` of them are
  // kept connected; one that is no longer wanted is closed and forgotten, and what it carried is polled again, with no gap to close (it was given up, it did not
  // break). The channels the offer names are not touched.
  void wantExtra(const std::vector<std::string> &);
  void opened(const std::string & channel);
  void message(const std::string & channel, const EdgeKey &);
  void heartbeat(const std::string & channel);
  void dropped(const std::string & channel);

  // `carries` is what the adapter says a channel carries, asked when a channel breaks and when it is back.
  StreamStep step(const std::function<std::vector<EdgeKey>(const std::string &)> & carries);
  // Whether an edge is read by polling now: unless a healthy channel carries it (it has been named by a message, or is on a healthy channel's list).
  bool shouldPoll(const EdgeKey &) const;
  bool healthy(const std::string & channel) const;

 private:
  enum class State : uint8_t { Disconnected, Connecting, Connected };
  struct Channel {
    State state = State::Disconnected;
    int64_t activity = 0;  // steady ms of the last message or heartbeat (or of the connection being made)
    int64_t retry_at = 0;
    std::chrono::milliseconds backoff{0};
    bool disconnect = false;  // to be closed by the adapter
    bool broke = false;       // broke since the last step: poll what it carried at once
    bool back = false;        // opened again after a break since the last step
    bool refresh = false;     // opened since the last step: ask what it carries
    std::vector<EdgeKey> lost_edges;    // what it carried when it broke, until it is back and the gap is closed
    std::unordered_set<EdgeKey> heard;  // named by a message on this connection
  };
  Channel * find(const std::string &);
  bool healthyAt(const Channel &, int64_t now) const;
  void break_(Channel &, bool disconnect);

  Clock clock_;
  StreamOffer offer_;
  bool following_ = false;
  std::map<std::string, Channel> channels_;
  std::unordered_set<std::string> extra_;   // the names in `channels_` that were wanted, not offered
  std::vector<std::string> closing_;        // extra channels given up, to be closed at the next step
  std::map<std::string, std::vector<EdgeKey>> carried_;  // what a healthy channel carries, as the adapter said when it opened
};

// A stream adapter and its decisions, on one thread: `tick()` makes what `Streams::step()` says; the adapter's events are `events()`.
class StreamSession {
 public:
  // `expire` is told of the edges whose gap is to be closed (the coordinator's `expire()`).
  StreamSession(std::shared_ptr<StreamAdapter>, Clock, std::function<void(const std::vector<EdgeKey> &)> expire);
  void follow(bool on) { streams_.follow(on); }
  void wantExtra(const std::vector<std::string> & channels) { streams_.wantExtra(channels); }
  StreamEvents & events() { return events_; }
  // Does what is due; the time to call again (steady, ms), if any.
  std::optional<int64_t> tick();
  const Streams & streams() const { return streams_; }
  // The edges to read by polling now, because a channel that carried them broke (each is told once).
  std::vector<EdgeKey> takePollNow() { return std::exchange(poll_now_, {}); }
  bool shouldPoll(const EdgeKey & edge) const { return streams_.shouldPoll(edge); }

 private:
  struct Events : StreamEvents {
    explicit Events(Streams & s) : streams(s) {}
    void opened(const std::string & c) override { streams.opened(c); }
    void message(const std::string & c, const EdgeKey & e) override { streams.message(c, e); }
    void heartbeat(const std::string & c) override { streams.heartbeat(c); }
    void dropped(const std::string & c) override { streams.dropped(c); }
    Streams & streams;
  };
  std::shared_ptr<StreamAdapter> adapter_;
  Streams streams_;
  Events events_;
  std::function<void(const std::vector<EdgeKey> &)> expire_;
  std::vector<EdgeKey> poll_now_;
};

}  // namespace load
