#include "source/YahooSession.h"

#include "source/YahooChart.h"
#include "source/YahooHeaders.h"

#include <algorithm>
#include <thread>

YahooSession::YahooSession(YahooPace pace) : pace_(std::move(pace)) {}

int64_t YahooSession::steady() const {
  if (pace_.clock) return pace_.clock();
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

TimestampMs YahooSession::now() const {
  if (pace_.wall) return pace_.wall();
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

bool YahooSession::sleepFor(std::chrono::milliseconds d) {
  std::this_thread::sleep_for(d);
  return true;
}

bool YahooSession::acquire(bool onDemand, const Sleep & sleep) {
  if (onDemand) {
    std::lock_guard lock(mutex_);
    demandWaiting_++;
  }
  bool granted = false;
  while (true) {
    int64_t wait = 0;
    {
      std::lock_guard lock(mutex_);
      if (refused_) break;
      const int64_t now = steady();
      wait = nextTurn_ - now;
      if (!onDemand) {
        // The screen first: while one waits for its turn, and for a while after one was served (the loader pauses between its requests).
        if (demandWaiting_ > 0) wait = std::max<int64_t>(wait, pace_.interval.count());
        else if (lastDemand_ >= 0) wait = std::max<int64_t>(wait, lastDemand_ + pace_.demandHold.count() - now);
      }
      if (wait <= 0) {
        nextTurn_ = now + pace_.interval.count();
        if (onDemand) lastDemand_ = now;
        granted = true;
        break;
      }
    }
    if (!sleep(std::chrono::milliseconds(wait))) break;
  }
  if (onDemand) {
    std::lock_guard lock(mutex_);
    demandWaiting_--;
  }
  return granted;
}

void YahooSession::refuse() {
  std::lock_guard lock(mutex_);
  refused_ = true;
}

bool YahooSession::refused() const {
  std::lock_guard lock(mutex_);
  return refused_;
}

void YahooSession::missing(const std::string & ticker) {
  std::lock_guard lock(mutex_);
  missing_.insert(ticker);
}

bool YahooSession::isMissing(const std::string & ticker) const {
  std::lock_guard lock(mutex_);
  return missing_.count(ticker) > 0;
}

YahooSession::Answer YahooSession::chart(Http & http, const std::string & ticker, const std::string & query, bool onDemand, const Sleep & sleep,
                                         std::string & body, std::string & error) {
  for (const char * host : yahoo::kHosts) {  // the second host answers when the first does not
    if (!acquire(onDemand, sleep)) return refused() ? Answer::Refused : Answer::Stopped;
    const std::string url = yahoo::chartUrl(host, ticker, query);
    HttpResult r = http.get(url, yahoo::headers(url));
    if (r.status == 429 || r.status == 403) {
      refuse();
      error = r.status == 429 ? "rate limited" : "refused";
      return Answer::Refused;
    }
    if (r.ok()) {
      body = std::move(r.body);
      return Answer::Ok;
    }
    if (r.status >= 400 && r.status < 500) {
      error = "HTTP " + std::to_string(r.status);
      return Answer::Missing;
    }
    error = r.status == 0 ? (r.error.empty() ? "no answer" : r.error) : "HTTP " + std::to_string(r.status);
  }
  return Answer::Offline;
}
