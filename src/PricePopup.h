#pragma once

#include "model/Group.h"
#include "model/Store.h"

#include <cellui/Plane.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

// The table a row's price is made from: one line for each dataset that says a price for it, with its price, when it said it and whether it counts in the
// row's (the status: used, or why it is left out). What the Price column shows is these together (`Mix`); the popup that opens over a price when the
// pointer rests on it shows them apart.
struct PriceLine {
  std::string dataset;  // where and who says it: "Nasdaq Helsinki · nordnet"
  std::string kind;     // how timely the dataset is: realtime, delayed, daily, or nothing where it does not say
  std::string price;    // as the Price column writes a price; empty for none
  std::string time;     // UTC, the time of day for today's and the date and the time before; empty where not known
  std::string status;   // used, stale, behind, off, no price
};
// `text` writes a price as the row's Price column does. `now` is the time that decides whether a time is today's.
std::vector<PriceLine> priceLines(const Snapshot &, const Mix &, const std::function<std::string(double)> & text, Timestamp now);

// A small table on a raised panel, over the screen, where the pointer is: it takes no input, so the pointer is still the table's.
class PricePopup {
 public:
  explicit PricePopup(cellui::Plane & screen) : screen_(screen) {}
  // Shows `lines` under the cell (row, col) of the screen, or over it where there is no room under; again where it is shown already.
  void show(int row, int col, const std::vector<PriceLine> & lines);
  void hide();
  bool visible() const { return plane_ != nullptr; }
  // The popup as text, the rows of the table with its heading, for a test to read.
  const std::vector<std::string> & rows() const { return rows_; }
  // Where it is on the screen (row, column, height, width); zeros where it is hidden.
  struct Place {
    int row = 0, col = 0, height = 0, width = 0;
  };
  Place place() const { return place_; }

 private:
  cellui::Plane & screen_;
  std::unique_ptr<cellui::Plane> plane_;
  std::vector<std::string> rows_;
  Place place_;
};
