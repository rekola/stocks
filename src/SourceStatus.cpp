#include "SourceStatus.h"

#include <cellui/DialogPanel.h>
#include <cellui/Input.h>
#include <cellui/Utf8.h>

#include <algorithm>

using namespace cellui;

namespace {

constexpr int kGap = 2;
constexpr int kMinDetail = 12;
constexpr const char * kTitle = "Data sources";
constexpr const char * kHint = "Esc: close  Up/Down, PgUp/PgDn, Home/End: scroll";
const Color kWorkingColor(0x3f, 0xb9, 0x50);
const Color kTroubleColor(0xf8, 0x51, 0x49);  // the red of a loss in the Portfolio context

std::string ago(int64_t now, int64_t then) {
  const int64_t s = std::max<int64_t>(0, now - then);
  if (s < 60) return std::to_string(s) + " s ago";
  if (s < 3600) return std::to_string(s / 60) + " min ago";
  if (s < 86400) return std::to_string(s / 3600) + " h ago";
  return std::to_string(s / 86400) + " d ago";
}

}  // namespace

const char * SourceStatusTable::heading(Column c) {
  switch (c) {
    case SOURCE: return "Source";
    case STATE: return "State";
    case LOADED: return "Loaded";
    case DATASETS: return "Datasets";
    case DETAIL: return "Error or last message";
    case COLUMN_COUNT: break;
  }
  return "";
}

const char * sourceState(const SourceRunner::Status & s) {
  if (!s.error.empty()) return "trouble";
  if (!s.last_load) return s.message.empty() ? "waiting" : "trouble";
  // Something said after the last good load is a failure it handled itself, or a note: trouble until a load that says nothing.
  if (s.message_at && *s.message_at >= *s.last_load) return "trouble";
  return "working";
}

SourceStatusTable buildSourceStatusTable(const std::vector<SourceRunner::Status> & statuses, int64_t now) {
  SourceStatusTable table;
  for (const SourceRunner::Status & s : statuses) {
    SourceStatusTable::Row row;
    row.state = sourceState(s);
    row.cells[SourceStatusTable::SOURCE] = s.name;
    row.cells[SourceStatusTable::STATE] = row.state;
    row.cells[SourceStatusTable::LOADED] = s.last_load ? ago(now, *s.last_load) : "never";
    for (size_t i = 0; i < s.datasets.size(); i++) row.cells[SourceStatusTable::DATASETS] += (i ? ", " : "") + s.datasets[i];
    if (!s.error.empty()) row.cells[SourceStatusTable::DETAIL] = s.error;
    else if (!s.message.empty()) row.cells[SourceStatusTable::DETAIL] = (s.message_at ? ago(now, *s.message_at) + ": " : std::string()) + s.message;
    table.rows.push_back(std::move(row));
  }
  return table;
}

SourceStatusModal::SourceStatusModal(Widget & root, Plane & screen, EventLoop & loop, SourceStatusTable table)
    : ModalDialog(root, screen, loop), table_(std::move(table)) {
  fitColumns(1000);
}

void SourceStatusModal::fitColumns(int inner) {
  using T = SourceStatusTable;
  int fixed_width = 0;
  for (int c = 0; c < T::COLUMN_COUNT; c++) {
    int w = utf8::displayWidth(T::heading(static_cast<T::Column>(c)));
    for (const T::Row & row : table_.rows) w = std::max(w, utf8::displayWidth(row.cells[c]));
    widths_[c] = w;
    if (c != T::DETAIL) fixed_width += w + kGap;
  }
  widths_[T::DETAIL] = std::clamp(inner - fixed_width, std::min(kMinDetail, widths_[T::DETAIL]), widths_[T::DETAIL]);
}

std::vector<std::string> SourceStatusModal::lines() const {
  using T = SourceStatusTable;
  auto line = [&](auto cell) {
    std::string s;
    for (int c = 0; c < T::COLUMN_COUNT; c++) {
      const std::string text = utf8::truncateToWidth(cell(c), widths_[c]);
      if (c > 0) s += std::string(kGap, ' ');
      s += text + std::string(static_cast<size_t>(std::max(0, widths_[c] - utf8::displayWidth(text))), ' ');
    }
    while (!s.empty() && s.back() == ' ') s.pop_back();
    return s;
  };
  std::vector<std::string> out{line([](int c) { return std::string(T::heading(static_cast<T::Column>(c))); })};
  for (const T::Row & row : table_.rows) out.push_back(line([&](int c) { return row.cells[c]; }));
  return out;
}

void SourceStatusModal::layout(Plane & screen, int rows, int cols) {
  using T = SourceStatusTable;
  int wanted = 0;
  fitColumns(1000);
  for (int w : widths_) wanted += w + kGap;
  wanted = std::max({wanted - kGap, utf8::displayWidth(kTitle), utf8::displayWidth(kHint)});
  // A cell of padding on the left, and the scrollbar's column and one of padding on the right.
  const int width = std::min(wanted + 3, std::max(20, cols - 4));
  const int inner = width - 3;
  fitColumns(inner);
  // Padding, title, a gap, the heading, the rows, a gap, the hint, padding.
  constexpr int kChrome = 7;
  const int count = std::max(1, static_cast<int>(table_.rows.size()));
  const int height = std::min(count + kChrome, std::max(kChrome + 1, rows - 2));
  body_rows_ = std::max(1, height - kChrome);
  body_.setCount(static_cast<int>(table_.rows.size()));

  if (!plane_) plane_ = cellui::dialog::create(screen, screen.getStyles().theme.elevation.modal);
  plane_->resize(height, width);
  cellui::dialog::style(*plane_);
  const StyleProvider & styles = plane_->getStyles();
  const Color bg = styles.picker_bg_color, fg = styles.window_fg_color, strong = styles.window_accent_fg_color, quiet = styles.theme.text_secondary;
  auto paint = [&](const Color & foreground) { cellui::dialog::ink(*plane_, foreground); };
  paint(fg);
  for (int y = 0; y < height; y++) plane_->putstr(y, 0, std::string(static_cast<size_t>(width), ' '));
  paint(strong);
  plane_->putstr(1, 1, utf8::truncateToWidth(kTitle, width - 2), kBoldFace);

  // The cells of one line, each in its column; `ink` says the colour of a cell (null: what the plane has).
  auto drawCells = [&](Plane & p, int y, auto cell, auto ink, const TextFace & face) {
    int x = 1;
    for (int c = 0; c < T::COLUMN_COUNT && x <= inner; c++) {
      const int w = std::min(widths_[c], inner + 1 - x);
      if (const Color * color = ink(c)) p.setFgColor(*color);
      p.putText(y, x, w, cell(c), TextStyle{TextFont::PROPORTIONAL, TextOverflow::ELLIPSIS, face, TextAlign::LEFT});
      x += widths_[c] + kGap;
    }
  };
  paint(quiet);
  drawCells(*plane_, 3, [](int c) { return std::string(T::heading(static_cast<T::Column>(c))); }, [](int) -> const Color * { return nullptr; }, kBoldFace);
  plane_->putstr(height - 2, 1, utf8::truncateToWidth(kHint, width - 2));

  const int top = (rows - height) / 2, left = (cols - width) / 2;
  plane_->move(top, left);
  body_.layout(screen, *plane_, top, left, 4, body_rows_, width - 1, bg, fg, quiet, strong);
  Plane & body = body_.plane();
  if (table_.rows.empty()) {
    body.setFgColor(quiet);
    body.putText(0, 1, inner, "No data source is running", TextStyle{TextFont::PROPORTIONAL, TextOverflow::ELLIPSIS, kPlainFace, TextAlign::LEFT});
  }
  for (int i = 0; i < body_.drawnRows(); i++) {
    const size_t at = static_cast<size_t>(body_.firstLine() + i);
    if (at >= table_.rows.size()) break;
    const T::Row & row = table_.rows[at];
    const std::string state = row.state;
    const Color * state_color = state == "working" ? &kWorkingColor : state == "trouble" ? &kTroubleColor : &quiet;
    drawCells(body, i, [&](int c) { return row.cells[c]; },
              [&](int c) -> const Color * { return c == T::STATE ? state_color : c == T::DETAIL ? &quiet : &fg; }, kPlainFace);
  }
  plane_->moveToTop();
  body.moveToTop();
}

void SourceStatusModal::scrollBy(int delta) {
  body_.scrollBy(delta);
  relayout();
}

void SourceStatusModal::keyDown(const KeyDown & e) {
  const int page = std::max(1, body_rows_ - 1);
  if (e.key == Key::Escape || e.key == 'q' || e.key == Key::Enter || (e.mods.ctrl && e.key == 'g')) done(0);
  else if (e.key == Key::Down || (e.mods.ctrl && e.key == 'n')) scrollBy(1);
  else if (e.key == Key::Up || (e.mods.ctrl && e.key == 'p')) scrollBy(-1);
  else if (e.key == Key::PageDown || (e.mods.ctrl && e.key == 'v')) scrollBy(page);
  else if (e.key == Key::PageUp || (e.mods.alt && e.key == 'v')) scrollBy(-page);
  else if (e.key == Key::Home) body_.home(), relayout();
  else if (e.key == Key::End) body_.end(), relayout();
}

void SourceStatusModal::wheel(const Wheel & e) {
  if (e.dy != 0) scrollBy(-e.dy * 3);
}

void SourceStatusModal::mouseDown(const MouseDown & e) {
  if (e.button == 1 && body_.press(e.row, e.col)) relayout();
}

void SourceStatusModal::mouseMove(const MouseMove & e) {
  if ((e.buttons & 1u) && body_.drag(e.row, e.col)) relayout();
}

void SourceStatusModal::mouseUp(const MouseUp & e) {
  if (e.button == 1 && body_.release(e.row, e.col)) relayout();
}
