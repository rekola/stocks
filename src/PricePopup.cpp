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

void PricePopup::hide() {
  plane_.reset();
  rows_.clear();
  place_ = {};
}

void PricePopup::show(int row, int col, const std::vector<PriceLine> & lines) {
  if (lines.empty()) return hide();
  const std::vector<std::string> heading = {"Dataset", "Kind", "Price", "Time (UTC)", "Status"};
  std::vector<std::vector<std::string>> cells = {heading};
  for (const PriceLine & l : lines) cells.push_back({l.dataset, l.kind, l.price, l.time, l.status});
  // The columns are as wide as their widest cell; the price is set against its right edge.
  std::vector<int> widths(heading.size(), 0);
  for (const auto & r : cells)
    for (size_t c = 0; c < r.size(); c++) widths[c] = std::max(widths[c], cellui::utf8::displayWidth(r[c]));
  constexpr int kGap = 2;
  std::vector<std::string> previous;
  previous.swap(rows_);
  for (const auto & r : cells) {
    std::string line;
    for (size_t c = 0; c < r.size(); c++) {
      const int pad = widths[c] - cellui::utf8::displayWidth(r[c]);
      if (c) line += std::string(kGap, ' ');
      line += c == 2 ? std::string(static_cast<size_t>(pad), ' ') + r[c] : r[c] + std::string(static_cast<size_t>(pad), ' ');
    }
    rows_.push_back(std::move(line));
  }
  const auto [screen_rows, screen_cols] = screen_.getDim();
  const int height = std::min(static_cast<int>(rows_.size()), std::max(1, screen_rows));
  int content = 0;
  for (const std::string & line : rows_) content = std::max(content, cellui::utf8::displayWidth(line));
  const int width = std::min(content + 4, screen_cols);  // a cell of margin and a cell of breathing room either side, as a menu has
  const int y = row + 1 + height <= screen_rows ? row + 1 : std::max(0, row - height);
  const int x = std::clamp(col, 0, std::max(0, screen_cols - width));
  if (plane_ && rows_ == previous && place_.row == y && place_.col == x && place_.height == height && place_.width == width) return;  // as it is
  if (!plane_) {
    plane_ = screen_.createChild();
    plane_->setMouseCursor(cellui::MouseCursor::DEFAULT);
    plane_->setElevation(plane_->getStyles().theme.elevation.overlay);
    plane_->setCornerRadius(plane_->getStyles().theme.dialog_radius_px / 2);
  }
  plane_->resize(height, width);
  plane_->setPanelBorder();
  const cellui::StyleProvider & styles = plane_->getStyles();
  for (int i = 0; i < height; i++) {
    // Glass where the display blurs, else the opaque picker colour.
    if (!plane_->setFrosted(styles.picker_bg_color)) {
      plane_->clearFrosted();
      plane_->setBgColor(styles.picker_bg_color);
    }
    plane_->setFgColor(i == 0 ? styles.theme.text_secondary : styles.window_fg_color);
    plane_->putstr(i, 0, std::string(static_cast<size_t>(width), ' '));
    plane_->putstr(i, 2, rows_[static_cast<size_t>(i)]);
  }
  const auto [origin_row, origin_col] = screen_.childOrigin();
  plane_->move(origin_row + y, origin_col + x);
  plane_->moveToTop();
  place_ = {y, x, height, width};
}
