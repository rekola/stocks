#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <string>

// How fast data is coming in, from readings of a running byte count: the rate over the last `window` seconds, and the total. Pure (the
// caller gives the time), so it is tested without a clock.
class DownloadMeter {
 public:
  explicit DownloadMeter(double window = 3.0) : window_(window) {}

  // A reading: `total` bytes received in all, `seconds` on any steady clock.
  void sample(uint64_t total, double seconds) {
    total_ = total;
    if (readings_.empty() || seconds > readings_.back().seconds) readings_.push_back({seconds, total});
    else readings_.back().total = total;
    while (readings_.size() > 2 && readings_[1].seconds <= seconds - window_) readings_.pop_front();
  }
  // Bytes per second over the window (0 with fewer than two readings, or when nothing came).
  double rate() const {
    if (readings_.size() < 2) return 0;
    const Reading & a = readings_.front();
    const Reading & b = readings_.back();
    return b.seconds > a.seconds ? static_cast<double>(b.total - a.total) / (b.seconds - a.seconds) : 0;
  }
  uint64_t total() const { return total_; }

 private:
  struct Reading {
    double seconds;
    uint64_t total;
  };
  double window_;
  uint64_t total_ = 0;
  std::deque<Reading> readings_;
};

// "1.2 MB" and so on, decimal units, three significant figures where there is room.
inline std::string byteCountText(double bytes) {
  static const char * const units[] = {"B", "kB", "MB", "GB", "TB"};
  int u = 0;
  while (bytes >= 999.5 && u < 4) {
    bytes /= 1000;
    u++;
  }
  char buf[32];
  const int decimals = u == 0 ? 0 : bytes < 9.995 ? 2 : bytes < 99.95 ? 1 : 0;
  std::snprintf(buf, sizeof buf, "%.*f %s", decimals, bytes, units[u]);
  return buf;
}

// "Down: 1.20 MB/s, 340 MB in all".
inline std::string downloadText(const DownloadMeter & meter) {
  return "Down: " + byteCountText(meter.rate()) + "/s, " + byteCountText(static_cast<double>(meter.total())) + " in all";
}
