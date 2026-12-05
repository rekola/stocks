#pragma once

#include "model/Period.h"
#include "model/Types.h"

// What the program wants (plans/load-coordinator.md): derived by the coordinator from the rows shown, the holdings and the periods, never by an
// adapter. The planner turns needs into tasks.
namespace load {

enum class Tier : uint8_t {
  Visible,     // the rows on screen
  Margin,      // the rows around them
  Watched,     // what the portfolios hold and a watchlist names, even when not in view
  Background,  // anything else a policy wants kept
};

struct Need {
  EdgeKey edge;
  Period period = kDefaultPeriod;
  Tier tier = Tier::Visible;
};

}  // namespace load
