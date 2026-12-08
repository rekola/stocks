#include "source/SourceRunner.h"

#include <algorithm>
#include <exception>

class SourceRunner::Listener : public SourceListener {
 public:
  Listener(const std::atomic<bool> & stop, std::mutex & mutex, std::condition_variable & wake, std::function<void()> changed,
           std::function<void(std::string)> message)
      : stop_(stop), mutex_(mutex), wake_(wake), changed_(std::move(changed)), message_(std::move(message)) {}
  void changed() override {
    if (changed_) changed_();
  }
  void message(const std::string & text) override {
    if (message_) message_(text);
  }
  bool cancelled() const override { return stop_; }
  // A wait on the runner's condition variable, which the destructor wakes.
  bool pause(std::chrono::milliseconds d) override {
    std::unique_lock lock(mutex_);
    wake_.wait_for(lock, d, [this] { return stop_.load(); });
    return !stop_;
  }

 private:
  const std::atomic<bool> & stop_;
  std::mutex & mutex_;
  std::condition_variable & wake_;
  std::function<void()> changed_;
  std::function<void(std::string)> message_;
};

SourceRunner::SourceRunner(std::shared_ptr<Store> store, std::vector<std::unique_ptr<Source>> sources,
                           std::function<void()> onChanged, std::function<void(std::string)> onMessage,
                           std::chrono::milliseconds realtimePeriod)
    : schedule_(load::systemClock(), realtimePeriod) {
  // What each source says of its datasets' timeliness: a row follows the fastest kind it has (Group.h).
  for (const std::unique_ptr<Source> & source : sources) {
    const Timeliness how = source->timeliness();
    const char * text = how == Timeliness::Realtime ? "realtime" : how == Timeliness::Daily ? "daily" : how == Timeliness::Delayed ? "delayed" : "unknown";  // unknown is said too: it takes back what an earlier run said
    for (const std::string & code : source->datasetCodes()) {
      try {
        store->setAttribute(NodeRef(store->addDataset(code)), {predicate::timeliness, text});
      } catch (const std::exception &) {  // a code that is no dataset's: the source says so when it loads
      }
    }
  }
  for (const std::unique_ptr<Source> & source : sources) {
    status_.push_back({source->name(), source->datasetCodes(), std::nullopt, {}, {}, std::nullopt});
    schedule_.add(source->polls().size());  // all of them before any thread runs: the schedule is shared
  }
  // A source of its own thread each, with an Http of its own: one that is slow or waits between requests does not hold up the others.
  size_t index = 0;
  for (std::unique_ptr<Source> & owned : sources) {
    https_.push_back(makeHttp());
    threads_.emplace_back([this, index = index++, store, source = std::move(owned), http = https_.back().get(), onChanged, onMessage]() {
      const load::Clock clock = load::systemClock();
      const std::vector<SourcePoll> polls = source->polls();  // none: the whole source is one poll
      // What the source says is kept as its status as well as passed on: many sources handle a failed request themselves and say so, and do not throw.
      auto say = [this, index, onMessage](std::string text) {
        {
          std::lock_guard status_lock(status_mutex_);
          status_[index].message = text;
          status_[index].message_at = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        }
        if (onMessage) onMessage(std::move(text));
      };
      Listener listener(stop_, mutex_, wake_, onChanged, say);
      std::unique_lock lock(mutex_);
      while (!stop_) {
        const std::optional<load::Due> due = schedule_.next(index);
        if (!due) return;  // nothing is refreshed: done
        const int64_t wait = due->at - clock.steady_ms();
        if (wait > 0) {
          wake_.wait_for(lock, std::chrono::milliseconds(wait), [this] { return stop_.load(); });
          if (stop_) return;
          if (clock.steady_ms() < due->at) continue;
        }
        lock.unlock();
        switch (due->work) {
          case load::Work::Poll: {
            // A load that throws (a write the store refuses: data with no market) is said, and the schedule goes on: the next load, the details.
            std::string thrown;
            PollResult result = PollResult::Done;
            try {
              if (polls.empty()) source->load(*store, *http, listener);
              else result = source->poll(polls.at(due->poll).name, *store, *http, listener);
            } catch (const std::exception & e) {
              thrown = e.what();
            } catch (...) {
              thrown = "failed";
            }
            if (!thrown.empty()) listener.message(source->name() + ": " + thrown);
            if (!stop_) {  // a load that a stop cut short says nothing of the source
              std::lock_guard status_lock(status_mutex_);
              if (thrown.empty()) status_[index].last_load = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
              status_[index].error = thrown;
            }
            // Between two polls the source's own pause, as between its requests (cut short when the runner stops).
            if (!stop_ && !polls.empty() && source->pollPause().count() > 0) listener.pause(source->pollPause());
            lock.lock();
            schedule_.polled(index, due->poll,
                             {polls.empty() ? source->refreshInterval() : polls.at(due->poll).interval, source->timeliness() == Timeliness::Realtime, source->checkInterval()});
            // A refusal is for the whole provider: nothing of it is read again before its refresh interval, or its longest poll if it has none.
            if (result == PollResult::Refused) {
              std::chrono::milliseconds back_off = source->refreshInterval();
              for (const SourcePoll & p : polls) back_off = std::max(back_off, p.interval);
              schedule_.refused(index, std::max(back_off, std::chrono::milliseconds(60000)));
            }
            break;
          }
          case load::Work::Backfill: {
            bool more = false;  // after a throw, the details are asked for again after the next load
            try {
              more = source->loadDetails(*store, *http, listener);
            } catch (const std::exception & e) {
              listener.message(source->name() + ": " + e.what());
            } catch (...) {
              listener.message(source->name() + ": failed");
            }
            lock.lock();
            schedule_.backfilled(index, more, source->detailsInterval());
            break;
          }
          case load::Work::Check: {
            try {
              source->check(*store, *http, listener);
            } catch (const std::exception & e) {
              listener.message(source->name() + ": " + e.what());
            } catch (...) {
              listener.message(source->name() + ": failed");
            }
            lock.lock();
            schedule_.checked(index, source->checkInterval());
            break;
          }
        }
      }
    });
  }
}

std::vector<SourceRunner::Status> SourceRunner::status() const {
  std::lock_guard lock(status_mutex_);
  return status_;
}

void SourceRunner::wait() {
  for (std::thread & t : threads_)
    if (t.joinable()) t.join();
}

SourceRunner::~SourceRunner() {
  {
    std::lock_guard lock(mutex_);
    stop_ = true;
  }
  for (auto & http : https_) http->cancel();  // a request in progress ends too
  wake_.notify_all();
  wait();
}

const char * sourceState(const SourceRunner::Status & s) {
  if (!s.error.empty()) return "trouble";
  if (!s.last_load) return s.message.empty() ? "waiting" : "trouble";
  // Something said after the last good load is a failure it handled itself, or a note: trouble until a load that says nothing.
  if (s.message_at && *s.message_at >= *s.last_load) return "trouble";
  return "working";
}
