#pragma once

#include "Top.h"

#include <cellui/StyledText.h>

#include <vector>

// What a preset says where there is no screen to select it on: its best instruments over one period as a table, a row to an instrument, which the program
// prints (Application::printLines()). A title line names the list and the period, a header row the columns (symbol, price, the change over the period, name),
// and the change is in the colour of a rise or a fall. The best come first. A period nothing has a number for yet says so, and a store that has loaded
// nothing says "loading" (the caller does not wait for it).
struct PresetListScope {
  Period period = kDefaultPeriod;
  size_t count = 10;       // how many of the best
  std::string title;       // what the list is, "ETFs: top performers"
  TopScope top;
};
std::vector<cellui::StyledLine> presetLines(const Snapshot &, const std::vector<EdgeKey> & edges, const PresetListScope &, int width,
                                            const std::string & ellipsis = "\xE2\x80\xA6");
