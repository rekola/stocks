#pragma once

#include "model/Store.h"

#include <string>
#include <vector>

// Which group (an instrument priced in one unit, Group.h) a word names. The word is tried against, in this order, and the first
// kind of match that has any decides: the ISIN, the universal ticker or a market's own symbol for it, the exact name (case is
// ignored, nothing is matched in part). `quote` (a currency's code) and `market` (a MIC) narrow what is considered first. The
// answer is never chosen by order: a word that names none, or several, is an error that lists what it could mean.
struct LookupQuery {
  std::string text;
  std::string quote;   // empty: any unit
  std::string market;  // empty: any market
  // Groups to consider besides the listed rows (what a portfolio holds that no source lists any more), matched by their base instrument alone.
  std::vector<GroupKey> also;
};

struct LookupResult {
  std::vector<GroupKey> groups;  // what matched, sorted, in the first kind that matched
  std::string error;             // empty exactly when one group matched
  bool one() const { return error.empty() && groups.size() == 1; }
};

LookupResult lookupInstrument(const Snapshot &, const LookupQuery &);

// "FI0009000681 NOKIA Nokia Oyj, in EUR": what a person needs to tell two matches apart.
std::string describeGroup(const Snapshot &, const GroupKey &);
// The code of a currency (or unit): its symbol, else its name.
std::string unitCode(const Snapshot &, InstrumentId);
