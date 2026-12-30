#include "TestFramework.h"
#include "FakeHttp.h"
#include "MarketTestSupport.h"
#include "market/regime/BasketCollector.h"

#include <algorithm>
#include <limits>

using namespace market;
using Outcome = BarFeed::Outcome;

namespace {

const int64_t kWednesday = dayNumber(2026, 12, 9);
Timestamp evening(int64_t day) { return usSession(day).close + 3600; }

// A provider with a bar for every slot of every session up to now, whose closes are the day number; what it answers can be told.
class FakeFeed : public BarFeed {
 public:
  std::vector<BarRequest> requests;
  std::function<Outcome(const BarRequest &)> outcome = [](const BarRequest &) { return Outcome::Ok; };
  std::vector<int64_t> adjustments;
  std::optional<int64_t> skip_day;  // a provider can return success with an incomplete history
  bool extended = false;  // bars before the open too

  Outcome fetch(Http &, const BarRequest & request, const Wait &, BarAnswer & answer, std::string & error) override {
    requests.push_back(request);
    answer = {};
    if (const Outcome o = outcome(request); o != Outcome::Ok) {
      error = "told to";
      return o;
    }
    const Timestamp from = request.from.value_or(request.now - 20 * 86400);
    for (int64_t day = dayNumberOfInstant(from); day <= dayNumberOfInstant(request.now); day++) {
      const SessionBounds session = usSession(day);
      if (isWeekend(day) || session.close > request.now || skip_day == day) continue;
      if (isDateResolution(request.resolution)) answer.bars.push_back(bar(day, day));
      else
        for (Timestamp t = session.open - (extended ? 3600 : 0); t < session.close; t += seconds(request.resolution))
          answer.bars.push_back(bar(slotOfInstant(request.resolution, t), day));
    }
    for (const int64_t day : adjustments)
      if (day >= dayNumberOfInstant(from)) answer.adjustments.push_back(day);
    return Outcome::Ok;
  }

 private:
  static Candle bar(int64_t key, int64_t day) {
    const double p = static_cast<double>(day);
    return {key, p, p, p, p, 1};
  }
};

const BasketInstrument kFund{"XLK", "US81369Y8030", AssetClass::Equity, "growth", {RegimeGrid::MonthOfDays}};

struct World {
  explicit World(const DbConfig & config) : bars(storeOptionsOf(config, [](const std::string &) {}).bars) {}
  std::shared_ptr<BarStore> bars;
  std::shared_ptr<FakeFeed> feed = std::make_shared<FakeFeed>();
  Timestamp now = evening(kWednesday);
  std::vector<std::string> lines;

  std::unique_ptr<BasketCollector> collector(Basket basket = {kFund}) {
    BasketCollector::Options options;
    options.clock = [this] { return now; };
    options.log = [this](const std::string & line) { lines.push_back(line); };
    return std::make_unique<BasketCollector>(std::move(basket), bars, feed, std::make_unique<FakeHttp>(), options);
  }
  std::vector<int64_t> keys(Resolution r) const {
    std::vector<int64_t> out;
    bars->read(kFund.edge(), r, 0, std::numeric_limits<int64_t>::max(), [&](const Candle & c) { out.push_back(c.time); });
    return out;
  }
  // The requests for a resolution since the last call.
  std::vector<BarRequest> asked(Resolution r) {
    std::vector<BarRequest> out;
    std::copy_if(feed->requests.begin(), feed->requests.end(), std::back_inserter(out), [&](const BarRequest & q) { return q.resolution == r; });
    std::erase_if(feed->requests, [&](const BarRequest & q) { return q.resolution == r; });
    return out;
  }
};

}  // namespace

TEST(basket_collector_a_session_counts_once_it_has_settled) {
  const std::chrono::seconds settle(1800);
  const Timestamp close = usSession(kWednesday).close;
  CHECK(BasketCollector::lastSession(close + 1799, settle) == kWednesday - 1);
  CHECK(BasketCollector::lastSession(close + 1800, settle) == kWednesday);
  CHECK(BasketCollector::lastSession(evening(kWednesday + 4), settle) == kWednesday + 2);  // on a Sunday: Friday's
}

TEST(basket_collector_collects_after_each_session_and_not_between) {
  forEachDatabase([](const DbConfig & config, const std::string &) {
    World w(config);
    auto c = w.collector();
    c->collect();
    CHECK(w.feed->requests.size() == 4);  // 1m, 5m, 1h, 1d
    CHECK(std::all_of(w.feed->requests.begin(), w.feed->requests.end(), [](const BarRequest & r) { return !r.from && r.symbol == "XLK" && !r.currencyPair; }));
    CHECK(w.feed->requests.front().resolution == Resolution::Min1);  // what is lost first
    CHECK(w.keys(Resolution::Day).back() == kWednesday);
    w.feed->requests.clear();
    w.now += 3600;
    c->collect();
    CHECK(w.feed->requests.empty() && c->status().due == 0 && c->status().last_round);
    // The next session is asked for from the open of the last day there is.
    w.now = evening(kWednesday + 1);
    const size_t minutes = w.keys(Resolution::Min1).size();
    c->collect();
    CHECK(w.feed->requests.size() == 4);
    CHECK(std::all_of(w.feed->requests.begin(), w.feed->requests.end(), [](const BarRequest & r) { return r.from == usSession(kWednesday).open; }));
    CHECK(w.keys(Resolution::Min1).size() == minutes + 390);
  });
}

TEST(basket_collector_goes_on_after_a_restart_without_a_gap) {
  forEachDatabase([](const DbConfig & config, const std::string &) {
    World w(config);
    w.collector()->collect();
    w.feed->requests.clear();
    w.now = evening(kWednesday + 9);  // a week and two days later, a Friday
    w.collector()->collect();
    for (const Resolution r : {Resolution::Min1, Resolution::Min5, Resolution::Hour1}) {
      const auto asked = w.asked(r);
      CHECK(asked.size() == 1 && !asked[0].from);  // repair all available gaps on restart
    }
    const std::vector<int64_t> days = w.keys(Resolution::Day);
    for (int64_t day = kWednesday; day <= kWednesday + 9; day++) CHECK(isWeekend(day) || std::find(days.begin(), days.end(), day) != days.end());
    // 7 bars an hour of session from 14:30, 7 sessions since Wednesday.
    const auto hours = w.keys(Resolution::Hour1);
    CHECK(std::count_if(hours.begin(), hours.end(), [](int64_t key) { return dayNumberOfInstant(instantOfSlot(Resolution::Hour1, key)) > kWednesday; }) == 7 * 7);
  });
}

TEST(basket_collector_asks_for_all_the_days_again_after_a_dividend_and_each_week) {
  ScratchDb db("sqlite");
  World w(db.config);
  auto c = w.collector();
  c->collect();
  w.asked(Resolution::Day);
  // A dividend the last whole answer was too early for: the short answer tells of it, and everything is asked for.
  w.feed->adjustments = {kWednesday + 1};
  w.now = evening(kWednesday + 1);
  c->collect();
  auto days = w.asked(Resolution::Day);
  CHECK(days.size() == 2 && days[0].from && !days[1].from);
  // The same dividend is in the whole answer now: it is not a reason twice.
  w.now = evening(kWednesday + 2);
  c->collect();
  days = w.asked(Resolution::Day);
  CHECK(days.size() == 1 && days[0].from);
  // A week after the last whole one.
  w.now = evening(kWednesday + 8);
  c->collect();
  days = w.asked(Resolution::Day);
  CHECK(days.size() == 1 && !days[0].from);
}

TEST(basket_collector_writes_nothing_of_the_days_until_the_whole_answer_is_there) {
  ScratchDb db("sqlite");
  World w(db.config);
  auto c = w.collector();
  c->collect();
  w.feed->adjustments = {kWednesday + 1};
  w.feed->outcome = [](const BarRequest & r) { return r.resolution == Resolution::Day && !r.from ? Outcome::Offline : Outcome::Ok; };
  w.now = evening(kWednesday + 1);
  c->collect();
  CHECK(w.keys(Resolution::Day).back() == kWednesday && c->status().due == 1);
  w.feed->outcome = [](const BarRequest &) { return Outcome::Ok; };
  c->collect();
  CHECK(w.keys(Resolution::Day).back() == kWednesday + 1 && c->status().due == 0);
}

TEST(basket_collector_tries_again_when_the_provider_is_down) {
  ScratchDb db("sqlite");
  World w(db.config);
  auto c = w.collector();
  const BasketCollector::Options defaults;
  w.feed->outcome = [](const BarRequest &) { return Outcome::Offline; };
  CHECK(c->collect() == defaults.retry);
  CHECK(w.feed->requests.size() == 3 && c->status().due == 4 && !c->status().error.empty() && !c->status().last_round);
  // A refusal ends the round at once, and for longer.
  w.feed->requests.clear();
  w.feed->outcome = [](const BarRequest &) { return Outcome::Refused; };
  CHECK(c->collect() == defaults.refusal_pause && w.feed->requests.size() == 1);
  w.feed->outcome = [](const BarRequest &) { return Outcome::Ok; };
  CHECK(c->collect() == defaults.poll && c->status().due == 0 && c->status().error.empty());
  CHECK(!w.keys(Resolution::Min1).empty());
}

TEST(basket_collector_leaves_a_wrong_answer_until_the_next_session) {
  ScratchDb db("sqlite");
  World w(db.config);
  auto c = w.collector();
  w.feed->outcome = [](const BarRequest & r) { return r.resolution == Resolution::Hour1 ? Outcome::Invalid : Outcome::Ok; };
  c->collect();
  CHECK(w.keys(Resolution::Hour1).empty() && !w.keys(Resolution::Day).empty() && c->status().due == 0);
  CHECK(c->status().error.find("XLK 1h") != std::string::npos);
  w.feed->requests.clear();
  w.now = evening(kWednesday + 1);
  c->collect();
  CHECK(w.asked(Resolution::Hour1).size() == 1);
}

TEST(basket_collector_keeps_the_session_only) {
  ScratchDb db("sqlite");
  World w(db.config);
  w.feed->extended = true;
  w.collector()->collect();
  const auto minutes = w.keys(Resolution::Min1);
  CHECK(!minutes.empty() && minutes.size() % 390 == 0);
  const auto hours = w.keys(Resolution::Hour1);
  CHECK(!hours.empty() && instantOfSlot(Resolution::Hour1, hours.back()) == usSession(kWednesday).open - 1800 + 6 * 3600);
}

TEST(basket_collector_offline_series_do_not_starve_later_series) {
  ScratchDb db("sqlite");
  World w(db.config);
  auto c = w.collector();
  w.feed->outcome = [](const BarRequest & r) { return r.resolution == Resolution::Day ? Outcome::Ok : Outcome::Offline; };
  c->collect();
  CHECK(w.keys(Resolution::Day).empty());
  CHECK(c->status().due == 4);
  c->collect();
  CHECK(!w.keys(Resolution::Day).empty());
  CHECK(c->status().due == 3);
}

TEST(basket_collector_periodic_full_fetch_repairs_missing_intraday_history) {
  ScratchDb db("sqlite");
  World w(db.config);
  auto c = w.collector();
  w.feed->skip_day = kWednesday - 1;
  c->collect();
  const auto missing = slotOfInstant(Resolution::Min5, usSession(kWednesday - 1).open);
  auto has = [&] {
    const auto keys = w.keys(Resolution::Min5);
    return std::find(keys.begin(), keys.end(), missing) != keys.end();
  };
  CHECK(!has());
  w.feed->skip_day.reset();
  w.now = evening(kWednesday + 1);
  c->collect();
  CHECK(!has());  // normal tail update
  w.now = evening(kWednesday + 7);
  c->collect();
  CHECK(has());  // periodic repair, even though newer bars already existed
}
