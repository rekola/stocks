#include "PricePopup.h"

#include "model/Dates.h"

#include <cellui/Utf8.h>

#include <algorithm>

namespace {

// How long ago a price was said, in one unit and as short as it can be: now, 25s, 1m, 5m, 9h, 1d, 15mo, 5y. None where the time is not known; a time
// ahead of the clock (the machine's is a little behind a source's) is now.
std::string ageText(Timestamp t, Timestamp now) {
  if (t == 0) return "";
  const int64_t s = std::max<int64_t>(0, now - t);
  if (s < 5) return "now";
  if (s < 60) return std::to_string(s) + "s";
  if (s < 3600) return std::to_string(s / 60) + "m";
  if (s < 86400) return std::to_string(s / 3600) + "h";
  const int64_t days = s / 86400;
  if (days < 30) return std::to_string(days) + "d";
  if (days < 730) return std::to_string(days / 30) + "mo";  // months up to two years: 15mo
  return std::to_string(days / 365) + "y";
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
    lines.push_back({marketCode(m.edge.market) + " · " + snapshot.name(m.edge.dataset), kindText(m.timeliness), isDefined(m.price) ? text(m.price) : "",
                     ageText(m.time, now), statusText(m.state)});
  }
  return lines;
}

std::vector<std::string> priceTable(const std::vector<PriceLine> & lines) {
  std::vector<std::vector<std::string>> cells = {{"Dataset", "Kind", "Price", "Age", "Status"}};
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
      line += c == 2 || c == 3 ? std::string(pad, ' ') + r[c] : r[c] + std::string(pad, ' ');
    }
    out.push_back(std::move(line));
  }
  return out;
}
