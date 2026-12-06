#include "load/Watched.h"

#include "model/Group.h"
#include "portfolio/Portfolio.h"

#include <algorithm>
#include <set>

namespace load {

std::vector<EdgeKey> watchedEdges(const Snapshot & snapshot, const std::vector<std::string> & lists) {
  std::vector<EdgeKey> out;
  std::set<GroupKey> seen;
  const auto add = [&](const GroupKey & group) {
    if (!seen.insert(group).second) return;
    for (const EdgeKey & e : membersOf(snapshot, group)) out.push_back(e);
  };
  for (const PortfolioId p : snapshot.portfolios())
    for (const portfolio::Position & position : portfolio::holdings(snapshot, p).positions) add({position.instrument, position.quote});
  for (const std::string & list : lists)
    for (const GroupKey & group : snapshot.listMembers(list)) add(group);
  return out;
}

}  // namespace load
