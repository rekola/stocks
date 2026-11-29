#pragma once

#include "model/Group.h"
#include "model/Store.h"

#include <functional>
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

// The lines of the popup as text: a heading and a line for each dataset, the columns as wide as their widest cell, the price against its right edge.
std::vector<std::string> priceTable(const std::vector<PriceLine> &);
