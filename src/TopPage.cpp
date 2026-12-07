#include "TopPage.h"

using namespace cellui;

TopPage::TopPage(Plane & parent, const Charts & charts) : Widget(parent), cards_(getPlane(), charts) {
  setFocusable(true);
  activated_ = cards_.activated.connect([this](int section, int index) { activated.emit(section, index); });
  connections_.push_back(on<MouseDown>([this](const MouseDown & e, EventContext &) {
    if (e.button != 1) return Handled::no;
    const auto [row, col] = toArea(e.row, e.col);
    pressing_ = true;
    if (cards_.press(row, col)) return Handled::yes;  // the scrollbar
    cards_.setPressed(cards_.cardAt(row, col));
    return Handled::yes;
  }));
  // The pointer is grabbed from the press to the release: the pressed look follows it, and over another card it is that card's.
  connections_.push_back(on<MouseMove>([this](const MouseMove & e, EventContext &) {
    if (!pressing_ || !(e.buttons & 1u)) return Handled::no;
    const auto [row, col] = toArea(e.row, e.col);
    if (cards_.drag(row, col)) return Handled::yes;
    cards_.setPressed(cards_.cardAt(row, col));
    return Handled::yes;
  }));
  connections_.push_back(on<MouseUp>([this](const MouseUp & e, EventContext &) {
    if (e.button != 1 || !pressing_) return Handled::no;
    pressing_ = false;
    const auto [row, col] = toArea(e.row, e.col);
    if (cards_.release(row, col)) return Handled::yes;
    // A click is a press and a release on the same card.
    const std::optional<CardPos> down = cards_.pressed(), up = cards_.cardAt(row, col);
    cards_.setPressed(std::nullopt);
    if (down && up && *down == *up) cards_.click(*up);
    return Handled::yes;
  }));
  connections_.push_back(on<Wheel>([this](const Wheel & e, EventContext &) { return e.dy != 0 && cards_.wheel(e) ? Handled::yes : Handled::no; }));
  connections_.push_back(on<KeyDown>([this](const KeyDown & e, EventContext &) { return cards_.keyDown(e) ? Handled::yes : Handled::no; }));
  connections_.push_back(on<FocusIn>([this](const FocusIn &, EventContext &) {
    focused_ = true;
    cards_.invalidate();
    return Handled::no;
  }));
  connections_.push_back(on<FocusOut>([this](const FocusOut &, EventContext &) {
    focused_ = false;
    cards_.invalidate();
    return Handled::no;
  }));
}

// The page's own plane is the background; the cards have planes of their own over it, placed as the table's rows are (Plane::childOrigin()).
void TopPage::place() {
  const auto [rows, cols] = getDim();
  const auto [origin_row, origin_col] = getPlane().childOrigin();
  cards_.setArea(origin_row, origin_col, rows, cols);
}

// A screen cell in the cards' terms: they are placed by `place()`, which may be the screen or the page's own plane.
std::pair<int, int> TopPage::toArea(int screen_row, int screen_col) const {
  const auto [top, left] = getPosition();
  const auto [origin_row, origin_col] = getPlane().childOrigin();
  return {screen_row - top + origin_row, screen_col - left + origin_col};
}

void TopPage::redraw() {
  if (!hasPlane()) return;
  const StyleProvider & styles = getPlane().getStyles();
  getPlane().erase();
  setFgColor(styles.window_fg_color);
  setBgColor(styles.window_bg_color);
  fill();
  place();
  cards_.invalidate();
  cards_.render(styles, focused_);
}

bool TopPage::render() {
  if (!hasPlane()) return false;
  place();
  cards_.render(getPlane().getStyles(), focused_);
  return cards_.animating();
}
