#pragma once

#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>

// Tells the UI that the store changed, however many threads say so: `changed()` from any thread, and `post` is called on a thread of this object's at once for the
// first, then at most once every `interval` for as long as more comes (the last of a burst is told when the interval is over, so nothing is lost and a burst of
// writers - a stream's flushes, a poll's end, a batch of history - is one wake-up of the UI thread and not many). Gone when destroyed: `post` is not called after.
class ChangeThrottle {
 public:
  ChangeThrottle(std::chrono::milliseconds interval, std::function<void()> post) : interval_(interval), post_(std::move(post)), thread_([this] { run(); }) {}
  ~ChangeThrottle() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stop_ = true;
    }
    wake_.notify_all();
    thread_.join();
  }
  ChangeThrottle(const ChangeThrottle &) = delete;
  ChangeThrottle & operator=(const ChangeThrottle &) = delete;

  void changed() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      dirty_ = true;
    }
    wake_.notify_all();
  }

 private:
  void run() {
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
      wake_.wait(lock, [&] { return stop_ || dirty_; });
      if (stop_) return;
      dirty_ = false;
      lock.unlock();
      post_();
      lock.lock();
      wake_.wait_for(lock, interval_, [&] { return stop_; });  // what comes meanwhile is told after
    }
  }

  const std::chrono::milliseconds interval_;
  const std::function<void()> post_;
  std::mutex mutex_;
  std::condition_variable wake_;
  bool dirty_ = false, stop_ = false;
  std::thread thread_;  // last: it starts in the constructor
};
