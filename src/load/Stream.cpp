#include "load/Stream.h"

#include <algorithm>
#include <utility>

namespace load {

Streams::Streams(Clock clock, StreamOffer offer) : clock_(std::move(clock)), offer_(std::move(offer)) {
  for (const std::string & name : offer_.channels) channels_[name].backoff = offer_.backoff_min;
}

Streams::Channel * Streams::find(const std::string & name) {
  const auto it = channels_.find(name);
  return it == channels_.end() ? nullptr : &it->second;
}

void Streams::follow(bool on) { following_ = on; }

bool Streams::healthyAt(const Channel & c, int64_t now) const { return c.state == State::Connected && now - c.activity < offer_.silence.count(); }

bool Streams::healthy(const std::string & channel) const {
  const auto it = channels_.find(channel);
  return it != channels_.end() && healthyAt(it->second, clock_.steady_ms());
}

void Streams::opened(const std::string & channel) {
  Channel * c = find(channel);
  if (!c || c->state == State::Disconnected) return;  // a late word of a connection already given up
  c->state = State::Connected;
  c->activity = clock_.steady_ms();  // the silence is counted from here (the back-off starts over only once it says something)
  c->refresh = true;
  if (!c->lost_edges.empty()) c->back = true;
}

void Streams::message(const std::string & channel, const EdgeKey & edge) {
  Channel * c = find(channel);
  if (!c || c->state != State::Connected) return;
  c->activity = clock_.steady_ms();
  c->backoff = offer_.backoff_min;  // a connection that says something is one that works
  c->heard.insert(edge);
}

void Streams::heartbeat(const std::string & channel) {
  Channel * c = find(channel);
  if (!c || c->state != State::Connected) return;
  c->activity = clock_.steady_ms();
  c->backoff = offer_.backoff_min;
}

void Streams::dropped(const std::string & channel) {
  Channel * c = find(channel);
  if (c && c->state != State::Disconnected) break_(*c, false);
}

void Streams::setExtraChannels(const std::vector<std::string> & names) {
  const auto fixed = [&](const std::string & n) { return std::find(offer_.channels.begin(), offer_.channels.end(), n) != offer_.channels.end(); };
  std::vector<std::string> wanted;
  for (const std::string & n : names)
    if (!fixed(n) && std::find(wanted.begin(), wanted.end(), n) == wanted.end()) wanted.push_back(n);
  for (const std::string & old : extra_) {
    if (std::find(wanted.begin(), wanted.end(), old) != wanted.end()) continue;
    const auto it = channels_.find(old);
    if (it == channels_.end()) continue;
    if (it->second.state != State::Disconnected || it->second.disconnect) to_close_.push_back(old);
    carried_.erase(old);
    channels_.erase(it);
  }
  for (const std::string & n : wanted)
    if (channels_.find(n) == channels_.end()) {
      Channel & c = channels_[n];
      c.backoff = offer_.backoff_min;
      // A name closed and wanted again before a step: the old connection goes first.
    }
  extra_ = std::move(wanted);
}

void Streams::break_(Channel & c, bool disconnect) {
  // What it carried is read by polling at once, and has a gap until the channel is back.
  std::vector<EdgeKey> edges;
  for (const auto & [name, channel] : channels_)
    if (&channel == &c) {
      if (const auto it = carried_.find(name); it != carried_.end()) edges = std::move(it->second);
      carried_.erase(name);
    }
  for (const EdgeKey & e : c.heard)
    if (std::find(edges.begin(), edges.end(), e) == edges.end()) edges.push_back(e);
  if (!c.lost_edges.empty()) {  // broke again before it was back: the gap goes on from the first break
    for (const EdgeKey & e : edges)
      if (std::find(c.lost_edges.begin(), c.lost_edges.end(), e) == c.lost_edges.end()) c.lost_edges.push_back(e);
  } else {
    c.lost_edges = std::move(edges);
  }
  c.heard.clear();
  c.state = State::Disconnected;
  c.disconnect = disconnect;
  c.broke = true;
  c.back = false;
  c.retry_at = clock_.steady_ms() + c.backoff.count();
  c.backoff = std::min(c.backoff * 2, offer_.backoff_max);
}

bool Streams::shouldPoll(const EdgeKey & edge) const {
  const int64_t now = clock_.steady_ms();
  for (const auto & [name, c] : channels_) {
    if (!healthyAt(c, now)) continue;
    if (c.heard.count(edge)) return false;
    const auto it = carried_.find(name);
    if (it != carried_.end() && std::find(it->second.begin(), it->second.end(), edge) != it->second.end()) return false;
  }
  return true;
}

StreamStep Streams::step(const std::function<std::vector<EdgeKey>(const std::string &)> & carries) {
  StreamStep out;
  const int64_t now = clock_.steady_ms();
  const auto want_again = [&](int64_t at) { out.until = out.until ? std::min(*out.until, at) : at; };
  for (const std::string & name : std::exchange(to_close_, {})) out.disconnect.push_back(name);
  for (auto & [name, c] : channels_) {
    if (!following_) {
      if (c.state != State::Disconnected) {
        c.state = State::Disconnected;
        carried_.erase(name);
        c.heard.clear();
        out.disconnect.push_back(name);
      }
      continue;
    }
    // A connection that says nothing is as good as none (and one that is not made in time is not made).
    if (c.state != State::Disconnected && now - c.activity >= offer_.silence.count()) break_(c, true);
    if (c.disconnect) {
      out.disconnect.push_back(name);
      c.disconnect = false;
    }
    if (c.state == State::Disconnected) {
      if (now >= c.retry_at) {
        out.connect.push_back(name);
        c.state = State::Connecting;
        c.activity = now;
        want_again(now + offer_.silence.count());
      } else {
        want_again(c.retry_at);
      }
    } else {
      want_again(c.activity + offer_.silence.count());
    }
    if (c.refresh) {
      carried_[name] = carries(name);
      c.refresh = false;
    }
    if (c.back) {
      out.expire.insert(out.expire.end(), c.lost_edges.begin(), c.lost_edges.end());
      c.lost_edges.clear();
      c.back = false;
    }
  }
  // What a broken channel carried and no healthy channel carries is read by polling now.
  for (auto & [name, c] : channels_)
    if (c.broke) {
      for (const EdgeKey & e : c.lost_edges)
        if (shouldPoll(e)) out.poll_now.push_back(e);
      c.broke = false;
    }
  return out;
}

StreamSession::StreamSession(std::shared_ptr<StreamAdapter> adapter, Clock clock, std::function<void(const std::vector<EdgeKey> &)> expire)
    : adapter_(std::move(adapter)), streams_(std::move(clock), adapter_->offer()), events_(streams_), expire_(std::move(expire)) {}

std::optional<int64_t> StreamSession::tick() {
  const StreamStep step = streams_.step([&](const std::string & channel) { return adapter_->carries(channel); });
  for (const std::string & c : step.disconnect) adapter_->disconnect(c);
  for (const std::string & c : step.connect) adapter_->connect(c);
  poll_now_.insert(poll_now_.end(), step.poll_now.begin(), step.poll_now.end());
  if (!step.expire.empty() && expire_) expire_(step.expire);
  return step.until;
}

}  // namespace load
