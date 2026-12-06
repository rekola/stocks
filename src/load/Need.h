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

// How deep the program wants an edge's history. `Window`: what the period shows (the app's rows, and its first run's fill). `Everything`: as much as the
// adapters can give, at every resolution they give (the server's first run for an edge): the offer with the longest span, and where an adapter takes a
// range, a walk back through ranges until what is found empty runs `kWalkEmptyDays` back from the oldest bar. Everything else, the gap rules at the end
// and inside the queue and its staleness, is the same for both: both stay gapless.
enum class Goal : uint8_t { Window, Everything };

struct Need {
  EdgeKey edge;
  Period period = kDefaultPeriod;  // Window: the period; Everything: not read
  Tier tier = Tier::Visible;
  Goal goal = Goal::Window;
  Resolution feed = Resolution::Day;  // Everything: the queue it is for (one need for each resolution an offer gives)
};

}  // namespace load
