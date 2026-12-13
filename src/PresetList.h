#pragma once

#include "Top.h"

#include <cellui/StyledText.h>

#include <vector>

// What a preset says where there is no screen to select it on: its instruments as lines of text, which the program prints (Application::printLines()).
// A cell is the ticker (strong), the name and the change over the period, in the colour of a rise or a fall; the cells are set in columns across `width`.
// Each period asked for has a heading naming it; the best come first. A period nothing has a number for yet says so, and a store that has loaded
// nothing says "loading" (the caller does not wait for it).
struct PresetListScope {
  std::vector<Period> periods;  // the ones to list, in this order
  size_t count = 10;             // how many of each period's best
  TopScope top;
};
std::vector<cellui::StyledLine> presetLines(const Snapshot &, const std::vector<EdgeKey> & edges, const PresetListScope &, int width, int columns = 2,
                                            const std::string & ellipsis = "\xE2\x80\xA6");
