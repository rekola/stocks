#include "PricePopup.h"

#include "AttributeView.h"
#include "model/Dates.h"

#include <cellui/Utf8.h>

#include <algorithm>

namespace {

std::string twoDigits(int n) { return (n < 10 ? "0" : "") + std::to_string(n); }

// The time of day of an instant, and its date too where it is not today's: a price a day old is not read as one of this morning's.
std::string timeText(Timestamp t, Timestamp now) {
  if (t == 0) return "";
  const int64_t day = dayNumberOfInstant(t);
  const int64_t second = t - (day - kUnixEpochDayNumber) * 86400;
  std::string clock = twoDigits(static_cast<int>(second / 3600)) + ":" + twoDigits(static_cast<int>(second % 3600 / 60)) + ":" + twoDigits(static_cast<int>(second % 60));
  return day == dayNumberOfInstant(now) ? clock : dateText(day) + " " + clock;
}

const char * kindText(Timeliness t) {
  switch (t) {
    case Timeliness::Realtime: return "realtime";
    case Timeliness::Delayed: return "delayed";
    case Timeliness::Daily: return "daily";
    case Timeliness::Unknown: break;
  }
  return "";
}

const char * statusText(MemberState s) {
  switch (s) {
    case MemberState::Used: return "used";
    case MemberState::Stale: return "stale";
    case MemberState::Behind: return "behind";
    case MemberState::Off: return "off";
    case MemberState::NoPrice: break;
  }
  return "no price";
}

}  // namespace

std::vector<PriceLine> priceLines(const Snapshot & snapshot, const Mix & mix, const std::function<std::string(double)> & text, Timestamp now) {
  std::vector<PriceLine> lines;
  for (const Member & m : mix.members) {
    const std::string market = snapshot.name(NodeRef(m.edge.market));
    lines.push_back({(market.empty() ? marketCode(m.edge.market) : market) + " · " + snapshot.name(m.edge.dataset), kindText(m.timeliness),
                     isDefined(m.price) ? text(m.price) : "", timeText(m.time, now), statusText(m.state)});
  }
  return lines;
}

std::vector<std::string> priceTable(const std::vector<PriceLine> & lines) {
  std::vector<std::vector<std::string>> cells = {{"Dataset", "Kind", "Price", "Time (UTC)", "Status"}};
  for (const PriceLine & l : lines) cells.push_back({l.dataset, l.kind, l.price, l.time, l.status});
  std::vector<int> widths(cells[0].size(), 0);
  for (const auto & r : cells)
    for (size_t c = 0; c < r.size(); c++) widths[c] = std::max(widths[c], cellui::utf8::displayWidth(r[c]));
  std::vector<std::string> out;
  for (const auto & r : cells) {
    std::string line;
    for (size_t c = 0; c < r.size(); c++) {
      const size_t pad = static_cast<size_t>(widths[c] - cellui::utf8::displayWidth(r[c]));
      if (c) line += "  ";
      line += c == 2 ? std::string(pad, ' ') + r[c] : r[c] + std::string(pad, ' ');
    }
    out.push_back(std::move(line));
  }
  return out;
}
