#include "load/Stream.h"

#include <algorithm>
#include <utility>

namespace load {

Streams::Streams(Clock clock, StreamOffer offer) : clock_(std::move(clock)), offer_(std::move(offer)), backoff_(offer_.backoff_min) {}

void Streams::want(const std::vector<EdgeKey> & edges) {
  wanted_.clear();
  std::unordered_set<EdgeKey> seen;
  for (const EdgeKey & e : edges)
    if ((!offer_.serves || offer_.serves(e)) && seen.insert(e).second) wanted_.push_back(e);
}

void Streams::alive() {
  activity_ = clock_.steady_ms();
  backoff_ = offer_.backoff_min;  // a stream that says something is a stream that works
}

void Streams::opened() {
  if (state_ == State::Disconnected) return;  // a late word of a connection already given up
  state_ = State::Connected;
  activity_ = clock_.steady_ms();  // the silence is counted from here (the backoff only once it says something)
  if (!lost_.empty()) {
    expire_.insert(expire_.end(), lost_.begin(), lost_.end());
    lost_.clear();
  }
}

void Streams::message(const EdgeKey &) {
  if (state_ == State::Connected) alive();
}

void Streams::heartbeat() {
  if (state_ == State::Connected) alive();
}

void Streams::dropped() {
  if (state_ != State::Disconnected) broke(false);
}

void Streams::broke(bool disconnect) {
  // What was on the stream is read by polling at once, and has a gap from now on until a connection is made again.
  std::vector<EdgeKey> on;
  for (const EdgeKey & e : wanted_)
    if (subscribed_.count(e)) on.push_back(e);
  for (const EdgeKey & e : subscribed_)  // taken off what is wanted since, and not yet unsubscribed
    if (std::find(on.begin(), on.end(), e) == on.end()) on.push_back(e);
  for (const EdgeKey & e : on) {
    poll_now_.push_back(e);
    lost_.push_back(e);
  }
  subscribed_.clear();
  state_ = State::Disconnected;
  disconnect_ = disconnect;
  retry_at_ = clock_.steady_ms() + backoff_.count();
  backoff_ = std::min(backoff_ * 2, offer_.backoff_max);
}

bool Streams::healthy() const { return state_ == State::Connected && clock_.steady_ms() - activity_ < offer_.silence.count(); }

bool Streams::shouldPoll(const EdgeKey & edge) const { return !(healthy() && subscribed_.count(edge)); }

StreamStep Streams::step() {
  StreamStep out;
  const int64_t now = clock_.steady_ms();
  // A connection that says nothing is as good as none (and one that is not made in time is not made).
  if (state_ != State::Disconnected && now - activity_ >= offer_.silence.count()) broke(true);
  if (state_ == State::Disconnected) {
    out.disconnect = std::exchange(disconnect_, false);
    if (!wanted_.empty()) {
      if (now >= retry_at_) {
        out.connect = true;
        state_ = State::Connecting;
        activity_ = now;
        out.until = now + offer_.silence.count();
      } else {
        out.until = retry_at_;
      }
    }
  } else if (state_ == State::Connecting) {
    out.until = activity_ + offer_.silence.count();
  } else {
    // Connected: the subscription follows what is wanted, the most wanted first, up to the number the stream takes.
    std::unordered_set<EdgeKey> now_wanted;
    for (size_t i = 0; i < wanted_.size() && i < offer_.max_edges; i++) now_wanted.insert(wanted_[i]);
    for (const EdgeKey & e : subscribed_)
      if (!now_wanted.count(e)) out.unsubscribe.push_back(e);
    for (const EdgeKey & e : out.unsubscribe) subscribed_.erase(e);
    for (size_t i = 0; i < wanted_.size() && i < offer_.max_edges; i++)
      if (subscribed_.insert(wanted_[i]).second) out.subscribe.push_back(wanted_[i]);
    out.until = activity_ + offer_.silence.count();
  }
  out.poll_now = std::move(poll_now_);
  poll_now_.clear();
  out.expire = std::move(expire_);
  expire_.clear();
  return out;
}

StreamSession::StreamSession(std::shared_ptr<StreamAdapter> adapter, Clock clock, std::function<void(const std::vector<EdgeKey> &)> expire)
    : adapter_(std::move(adapter)), streams_(std::move(clock), adapter_->offer()), events_(streams_), expire_(std::move(expire)) {}

std::optional<int64_t> StreamSession::tick() {
  const StreamStep step = streams_.step();
  if (step.disconnect) adapter_->disconnect();
  if (step.connect) adapter_->connect();
  if (!step.unsubscribe.empty()) adapter_->unsubscribe(step.unsubscribe);
  if (!step.subscribe.empty()) adapter_->subscribe(step.subscribe);
  if (!step.expire.empty() && expire_) expire_(step.expire);
  return step.until;
}

}  // namespace load
