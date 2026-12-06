#pragma once

#include "model/Store.h"

#include <string>
#include <vector>

// The watched set (plans/load-coordinator.md): what the program wants kept current whether or not it is on the screen, so that a holding is current when
// the person looks. Read from the store: what every portfolio holds, then what the lists name, each as the edges its group has (every dataset's bars make a
// row's numbers). No edge twice, the holdings first.
namespace load {

std::vector<EdgeKey> watchedEdges(const Snapshot &, const std::vector<std::string> & lists);

}  // namespace load
