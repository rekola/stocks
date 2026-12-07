#pragma once

#include <cellui/CardView.h>
#include <cellui/Charts.h>
#include <cellui/Signal.h>
#include <cellui/Widget.h>

// The page of cards (cellui/CardView.h) as a widget the input dispatcher can give the focus and the pointer to: the keys, the wheel and the mouse go
// to the cards, and a click on a card or Enter says `activated` (section, index). The browser puts it where the table is when the Top context is shown.
class TopPage : public cellui::Widget {
 public:
  TopPage(cellui::Plane & parent, const cellui::Charts & charts);

  cellui::CardView & cards() { return cards_; }
  const cellui::CardView & cards() const { return cards_; }
  // Draws what changed since the last call (the view eases between frames); true while it is still moving, so another frame is due.
  bool render();
  // Draws the page again whole, as it has to be after the widget moved or the theme changed.
  void redraw();
  bool focused() const { return focused_; }
  // Shows the page or hides it, the cards' planes with it.
  void show(bool visible) {
    setVisible(visible);
    cards_.setVisible(visible);
  }

  cellui::Signal<int, int> activated;  // section, index of the card

 private:
  // Where the cards are on the plane the widget's own is the parent of, and a screen cell as the cards count it.
  void place();
  std::pair<int, int> toArea(int screen_row, int screen_col) const;

  cellui::CardView cards_;
  bool focused_ = false;
  bool pressing_ = false;  // the left button went down on the page and has not come up
  std::vector<cellui::Connection> connections_;
  cellui::Connection activated_;
};
