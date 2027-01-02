#include "history/HistoryLoader.h"

#include <algorithm>

namespace {

load::CoordinatorOptions coordinatorOptionsOf(const HistoryLoader::Options & o) {
  load::CoordinatorOptions c;
  c.pause = o.pause;
  c.offline_pause = o.offline_pause;
  c.later_pause = o.later_pause;
  c.refusal_pause = o.refusal_pause;
  c.record = o.record;
  c.record_interval = o.record_interval;
  return c;
}

load::Clock clockOf(const HistoryLoader::Options & o) {
  load::Clock c = load::systemClock();
  if (o.clock) c.wall_ms = o.clock;
  return c;
}

}  // namespace

HistoryLoader::HistoryLoader(std::shared_ptr<Store> store, std::unique_ptr<Http> http, Options options, std::function<void()> changed,
                             std::function<void(std::string)> message)
    : store_(std::move(store)),
      http_(std::move(http)),
      options_(std::move(options)),
      changed_(std::move(changed)),
      message_(std::move(message)),
      coordinator_(store_, coordinatorOptionsOf(options_), clockOf(options_)) {
  thread_ = std::thread([this] { run(); });
}

HistoryLoader::~HistoryLoader() {
  requestStop();
  if (thread_.joinable()) thread_.join();
  keepRecord(true);
}
void HistoryLoader::requestStop() {
  {
    std::lock_guard lock(mutex_);
    stop_ = true;
  }
  if (http_) http_->cancel();  // a request in progress ends too
  wake_.notify_all();
}

void HistoryLoader::keepRecord(bool force) {
  std::optional<load::RecordData> data;
  {
    std::lock_guard lock(mutex_);
    data = coordinator_.recordToKeep(force);
  }
  if (data && options_.record) options_.record->write(*data);
}

bool HistoryLoader::refused() const {
  std::lock_guard lock(mutex_);
  return coordinator_.refused();
}

bool HistoryLoader::busy() const {
  std::lock_guard lock(mutex_);
  return !coordinator_.idle();
}

void HistoryLoader::waitIdle() {
  std::unique_lock lock(mutex_);
  idle_.wait(lock, [&] { return coordinator_.idle(); });
}

bool HistoryLoader::waitIdleFor(std::chrono::milliseconds timeout) {
  std::unique_lock lock(mutex_);
  return idle_.wait_for(lock, timeout, [&] { return stop_ || coordinator_.idle(); });
}

void HistoryLoader::addProvider(std::shared_ptr<HistoryProvider> provider) {
  if (!provider) return;
  std::lock_guard lock(mutex_);
  coordinator_.addAdapter(std::move(provider));
}

void HistoryLoader::want(const std::vector<EdgeKey> & edges, Period period, size_t visible) {
  {
    std::lock_guard lock(mutex_);
    coordinator_.want(edges, period, visible);
    wants_++;
  }
  wake_.notify_all();
}

void HistoryLoader::wantEach(const std::vector<std::pair<EdgeKey, Period>> & edges, size_t visible) {
  {
    std::lock_guard lock(mutex_);
    coordinator_.wantEach(edges, visible);
    wants_++;
  }
  wake_.notify_all();
}

void HistoryLoader::wantWatched(const std::vector<EdgeKey> & edges, Period period) {
  {
    std::lock_guard lock(mutex_);
    coordinator_.wantWatched(edges, period);
    wants_++;
  }
  wake_.notify_all();
}

void HistoryLoader::wantEverything(const std::vector<EdgeKey> & edges) {
  {
    std::lock_guard lock(mutex_);
    coordinator_.wantEverything(edges);
    wants_++;
  }
  wake_.notify_all();
}

void HistoryLoader::wantLive(const std::vector<EdgeKey> & edges, size_t visible) {
  {
    std::lock_guard lock(mutex_);
    coordinator_.wantLive(edges, visible);
    wants_++;
  }
  wake_.notify_all();
}

// The adapter's events under the loader's lock, and the loop woken to look at what they mean.
class HistoryLoader::LockedEvents : public load::StreamEvents {
 public:
  explicit LockedEvents(HistoryLoader & loader) : loader_(loader) {}
  void opened(const std::string & c) override { forward([&] { loader_.streams_->events().opened(c); }); }
  void message(const std::string & c, const EdgeKey & e) override { forward([&] { loader_.streams_->events().message(c, e); }); }
  void heartbeat(const std::string & c) override { forward([&] { loader_.streams_->events().heartbeat(c); }); }
  void dropped(const std::string & c) override { forward([&] { loader_.streams_->events().dropped(c); }); }

 private:
  template <class F>
  void forward(F && f) {
    {
      std::lock_guard lock(loader_.mutex_);
      f();
      loader_.wants_++;
    }
    loader_.wake_.notify_all();
  }
  HistoryLoader & loader_;
};

void HistoryLoader::followStreams(std::shared_ptr<load::StreamAdapter> adapter) {
  if (!adapter) return;
  {
    std::lock_guard lock(mutex_);
    streams_ = std::make_unique<load::StreamSession>(std::move(adapter), load::systemClock(), [this](const std::vector<EdgeKey> & edges) { coordinator_.expire(edges); });
    stream_events_ = std::make_unique<LockedEvents>(*this);
    load::StreamSession * session = streams_.get();
    coordinator_.setPollFilter([session](const EdgeKey & edge) { return session->shouldPoll(edge); });
    streams_->follow(true);
    wants_++;
  }
  wake_.notify_all();
}

void HistoryLoader::wantExtraChannels(const std::vector<std::string> & channels) {
  {
    std::lock_guard lock(mutex_);
    if (!streams_) return;
    streams_->wantExtra(channels);
    wants_++;
  }
  wake_.notify_all();
}

load::StreamEvents & HistoryLoader::streamEvents() { return *stream_events_; }

void HistoryLoader::run() {
  std::unique_lock lock(mutex_);
  // Between two requests of one fetch: the loader's pause, cut short when it stops.
  const load::Wait wait = [this] {
    std::unique_lock inner(mutex_);
    if (options_.pause.count() > 0) wake_.wait_for(inner, options_.pause, [&] { return stop_; });
    return !stop_;
  };
  while (!stop_) {
    // What the stream decided: connections to make or close, and the edges a broken channel carried, read by polling at once.
    std::optional<int64_t> stream_until;
    if (streams_) {
      stream_until = streams_->tick();
      coordinator_.pollNow(streams_->takePollNow());
    }
    load::Next next = coordinator_.next();
    if (!next.batch) {
      if (coordinator_.idle()) idle_.notify_all();
      if (stream_until && (!next.until || *stream_until < *next.until)) next.until = stream_until;
      const uint64_t seen = wants_;
      const auto woken = [&] { return stop_ || wants_ != seen; };
      if (next.until) wake_.wait_until(lock, std::chrono::steady_clock::time_point(std::chrono::milliseconds(*next.until)), woken);
      else wake_.wait(lock, woken);
      continue;
    }
    lock.unlock();
    load::Fetched fetched = coordinator_.fetch(*next.batch, *http_, wait);
    lock.lock();
    const load::Report report = coordinator_.finished(*next.batch, std::move(fetched));
    const bool idle = coordinator_.idle();
    lock.unlock();
    if (message_)
      for (const std::string & text : report.messages) message_(text);
    if (report.wrote && changed_) changed_();
    if (idle) keepRecord(false);
    lock.lock();
    if (coordinator_.idle()) idle_.notify_all();
  }
}
