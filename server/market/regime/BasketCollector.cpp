#include "market/regime/BasketCollector.h"

#include <algorithm>
#include <exception>
#include <map>

namespace market {

namespace {

constexpr int kFailuresInARow = 3;
constexpr int64_t kWholeEvery = 7;      // days
constexpr int64_t kResumeWithin = 35;  // days: further back than the feed has 1-minute bars; a longer gap is filled by asking for everything

int64_t keyOfInstant(Resolution r, Timestamp t) { return isDateResolution(r) ? dayNumberOfInstant(t) : slotOfInstant(r, t); }
int64_t dayOfKey(Resolution r, int64_t key) { return isDateResolution(r) ? key : dayNumberOfInstant(instantOfSlot(r, key)); }

bool inSession(Resolution r, int64_t key) {
  const int64_t day = dayOfKey(r, key);
  if (isWeekend(day)) return false;
  if (isDateResolution(r)) return true;
  const Timestamp start = instantOfSlot(r, key);
  const SessionBounds session = usSession(day);
  return start + seconds(r) > session.open && start < session.close;  // the hour 14 is of the bar from 14:30
}

std::string isoDay(int64_t day) {
  const Date d = dateOfDayNumber(day);
  char text[40];
  std::snprintf(text, sizeof text, "%04d-%02u-%02u", d.year, d.month, d.day);
  return text;
}

}  // namespace

// What a round did, for its line in the log.
struct BasketCollector::Round {
  std::map<Resolution, size_t> written;  // bars, new and written again
  size_t answered = 0;
  std::string error;  // the last one
};

BasketCollector::BasketCollector(Basket basket, std::shared_ptr<BarStore> bars, std::shared_ptr<BarFeed> feed, std::unique_ptr<Http> http, Options options)
    : basket_(std::move(basket)), bars_(std::move(bars)), feed_(std::move(feed)), http_(std::move(http)), options_(std::move(options)) {
  // The bars that are lost first are asked for first.
  for (const Resolution r : {Resolution::Min1, Resolution::Min5, Resolution::Hour1, Resolution::Day})
    for (size_t i = 0; i < basket_.size(); i++)
      if (const auto wanted = basket_[i].resolutions(); std::find(wanted.begin(), wanted.end(), r) != wanted.end()) series_.push_back({i, r});
  status_.series = status_.due = series_.size();
}

BasketCollector::~BasketCollector() { stop(); }

void BasketCollector::start() {
  thread_ = std::thread([this] {
    while (wait(collect())) {}
  });
}

void BasketCollector::stop() {
  {
    std::lock_guard lock(mutex_);
    stop_ = true;
  }
  wake_.notify_all();
  http_->cancel();
  if (thread_.joinable()) thread_.join();
}

Timestamp BasketCollector::now() const {
  if (options_.clock) return options_.clock();
  return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

bool BasketCollector::stopped() const {
  std::lock_guard lock(mutex_);
  return stop_;
}

bool BasketCollector::wait(std::chrono::milliseconds d) {
  std::unique_lock lock(mutex_);
  wake_.wait_for(lock, d, [this] { return stop_; });
  return !stop_;
}

BasketCollector::Status BasketCollector::status() const {
  std::lock_guard lock(mutex_);
  return status_;
}

int64_t BasketCollector::lastSession(Timestamp now, std::chrono::seconds settle) {
  int64_t day = dayNumberOfInstant(now);
  while (isWeekend(day) || now < usSession(day).close + settle.count()) day--;
  return day;
}

std::optional<Timestamp> BasketCollector::resumeFrom(const EdgeKey & edge, Resolution r, Timestamp now) const {
  std::optional<int64_t> last;
  bars_->read(edge, r, keyOfInstant(r, now - kResumeWithin * 86400), keyOfInstant(r, now), [&](const Candle & c) { last = c.time; });
  if (!last) return std::nullopt;
  return usSession(dayOfKey(r, *last)).open;
}

BarFeed::Outcome BasketCollector::fetch(Series & series, int64_t session, Round & round) {
  const BasketInstrument & instrument = basket_[series.instrument];
  const EdgeKey edge = instrument.edge();
  const bool daily = series.resolution == Resolution::Day;
  BarRequest request{instrument.ticker, instrument.isPair(), series.resolution, std::nullopt, now()};
  // Refresh all still-available history periodically, not just the tail:
  // a successful but incomplete response can leave a hole behind later bars.
  bool whole = series.whole == 0 || session - series.whole >= kWholeEvery;
  if (!whole) request.from = resumeFrom(edge, series.resolution, request.now);

  const auto waits = [this](std::chrono::milliseconds d) { return wait(d); };
  BarAnswer answer;
  BarFeed::Outcome outcome = feed_->fetch(*http_, request, waits, answer, round.error);
  if (outcome == BarFeed::Outcome::Ok && daily && !whole &&
      std::any_of(answer.adjustments.begin(), answer.adjustments.end(), [&](int64_t day) { return day > series.whole; })) {
    whole = true;  // nothing of the short answer is written: its bars would not go with the ones before them
    request.from.reset();
    outcome = feed_->fetch(*http_, request, waits, answer, round.error);
  }
  if (outcome != BarFeed::Outcome::Ok) return outcome;

  std::erase_if(answer.bars, [&](const Candle & c) { return !inSession(series.resolution, c.time); });
  const size_t count = answer.bars.size();
  if (count > 0) bars_->apply({{{edge, series.resolution, std::move(answer.bars)}}});
  round.written[series.resolution] += count;
  round.answered++;
  if (whole) series.whole = session;
  return outcome;
}

std::chrono::seconds BasketCollector::collect() {
  const int64_t session = lastSession(now(), options_.settle);
  const auto isDue = [&](const Series & s) { return s.asked < session; };
  const auto due = [&] { return static_cast<size_t>(std::count_if(series_.begin(), series_.end(), isDue)); };
  if (due() == 0) return options_.poll;

  const auto say = [&](const std::string & line) {
    if (options_.log) options_.log("basket: " + line);
  };
  Round round;
  std::string failure;
  int failures = 0;
  bool refused = false;
  const size_t start = next_;
  for (size_t i = 0; i < series_.size(); ++i) {
    if (stopped() || refused || failures == kFailuresInARow) break;
    const size_t index = (start + i) % series_.size();
    Series & series = series_[index];
    if (!isDue(series)) continue;
    // Resume after the last attempt even if it failed. A few permanently
    // broken series must not starve the rest of the basket.
    next_ = (index + 1) % series_.size();
    round.error.clear();
    BarFeed::Outcome outcome;
    try {
      outcome = fetch(series, session, round);
    } catch (const std::exception & e) {  // the database: as no answer, it is tried again
      outcome = BarFeed::Outcome::Offline;
      round.error = e.what();
    }
    if (outcome == BarFeed::Outcome::Stopped) break;
    const bool again = outcome == BarFeed::Outcome::Offline || outcome == BarFeed::Outcome::Refused;
    if (!again) series.asked = session;
    failures = again ? failures + 1 : 0;
    refused = outcome == BarFeed::Outcome::Refused;
    if (outcome != BarFeed::Outcome::Ok) {
      failure = basket_[series.instrument].ticker + " " + name(series.resolution) + ": " + round.error;
      say(failure);
    }
  }

  const size_t left = due();
  if (left == 0) next_ = 0;
  std::string line = std::to_string(round.answered) + " of " + std::to_string(series_.size()) + " series through " + isoDay(session);
  for (const auto & [r, count] : round.written) line += ", " + std::to_string(count) + " bars of " + name(r);
  if (left > 0) line += "; " + std::to_string(left) + " still to be asked for";
  say(line);
  {
    std::lock_guard lock(mutex_);
    if (round.answered > 0) status_.last_round = now();
    status_.due = left;
    status_.error = failure;
  }
  return refused ? options_.refusal_pause : left > 0 ? options_.retry : options_.poll;
}

}  // namespace market
