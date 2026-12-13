#include "TestFramework.h"

#include "ChangeThrottle.h"

#include <atomic>
#include <thread>
#include <vector>

// ChangeThrottle (ChangeThrottle.h): the first change is told at once, a burst after it is one more tell when the interval is over, and nothing is lost.
using namespace std::chrono_literals;

namespace {

bool waitFor(const std::function<bool()> & ok, std::chrono::milliseconds limit = 5000ms) {
  const auto end = std::chrono::steady_clock::now() + limit;
  while (std::chrono::steady_clock::now() < end) {
    if (ok()) return true;
    std::this_thread::sleep_for(1ms);
  }
  return ok();
}

}  // namespace

TEST(a_throttle_tells_the_first_change_at_once_and_a_burst_after_it_once_when_the_interval_is_over) {
  std::atomic<int> told{0};
  const auto start = std::chrono::steady_clock::now();
  std::vector<std::chrono::steady_clock::time_point> times;
  std::mutex m;
  ChangeThrottle throttle(200ms, [&] {
    {
      std::lock_guard<std::mutex> l(m);
      times.push_back(std::chrono::steady_clock::now());
    }
    told++;
  });
  throttle.changed();
  CHECK(waitFor([&] { return told == 1; }));
  CHECK(std::chrono::steady_clock::now() - start < 150ms);  // not after the interval
  for (int i = 0; i < 1000; i++) throttle.changed();       // a burst, inside the interval
  CHECK(waitFor([&] { return told == 2; }));
  std::this_thread::sleep_for(400ms);
  CHECK(told == 2);  // the burst is one tell, not a thousand, and the last of it was told
  std::lock_guard<std::mutex> l(m);
  CHECK(times.size() == 2 && times[1] - times[0] >= 190ms);
}

TEST(a_throttle_tells_nothing_when_nothing_changed_and_nothing_after_it_is_gone) {
  std::atomic<int> told{0};
  {
    ChangeThrottle throttle(50ms, [&] { told++; });
    std::this_thread::sleep_for(150ms);
    CHECK(told == 0);
    throttle.changed();
    CHECK(waitFor([&] { return told == 1; }));
    throttle.changed();  // inside the interval, and the throttle goes before it is told
  }
  const int at_end = told;
  std::this_thread::sleep_for(150ms);
  CHECK(told == at_end);
}

TEST(a_throttle_takes_changes_from_many_threads) {
  std::atomic<int> told{0};
  {
    ChangeThrottle throttle(20ms, [&] { told++; });
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; t++)
      threads.emplace_back([&] {
        for (int i = 0; i < 200; i++) throttle.changed();
      });
    for (auto & t : threads) t.join();
    CHECK(waitFor([&] { return told >= 1; }));
  }  // the throttle's thread has ended: nothing is told after this, whatever the machine's speed
  const int after = told;
  CHECK(after >= 1 && after < 100);  // sixteen hundred changes are told as a few: the throttle puts them together
  CHECK(told == after);
}
