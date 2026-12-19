#include "InstrumentLookup.h"

#include "model/Group.h"

#include <algorithm>
#include <cctype>
#include <set>

namespace {

std::string lower(std::string s) {
  for (char & c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

std::string upperCode(std::string s) {
  for (char & c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return s;
}

}  // namespace

std::string unitCode(const Snapshot & snapshot, InstrumentId unit) {
  std::string code = snapshot.symbol(unit);
  return code.empty() ? snapshot.name(NodeRef(unit)) : code;
}

std::string describeGroup(const Snapshot & snapshot, const GroupKey & group) {
  std::string out = snapshot.isin(group.base);
  const std::string ticker = snapshot.ticker(group.base);
  if (!ticker.empty() && ticker != out) out += (out.empty() ? "" : " ") + ticker;
  const std::string name = snapshot.name(NodeRef(group.base));
  if (!name.empty()) out += (out.empty() ? "" : " ") + name;
  return out + ", in " + unitCode(snapshot, group.quote);
}

LookupResult lookupInstrument(const Snapshot & snapshot, const LookupQuery & query) {
  LookupResult result;
  const std::string wanted = lower(query.text);
  if (wanted.empty()) {
    result.error = "no instrument named";
    return result;
  }
  const std::string quote = lower(query.quote);
  std::optional<MarketId> market;
  if (!query.market.empty()) {
    market = snapshot.findMarket(query.market);
    if (!market) {
      result.error = "no market " + query.market + " is known";
      return result;
    }
  }
  if (!quote.empty() && !snapshot.findInstrument(upperCode(query.quote)).has_value()) {
    result.error = "no currency " + query.quote + " is known";
    return result;
  }
  // The lowest tier that matched wins: 0 an ISIN, 1 a ticker or a market's symbol, 2 a name.
  std::set<GroupKey> found[3];
  auto consider = [&](const GroupKey & group, const std::string & market_symbol) {
    if (!quote.empty() && lower(unitCode(snapshot, group.quote)) != quote) return;
    if (lower(snapshot.isin(group.base)) == wanted) found[0].insert(group);
    else if (lower(snapshot.ticker(group.base)) == wanted || (!market_symbol.empty() && lower(market_symbol) == wanted)) found[1].insert(group);
    else if (lower(snapshot.name(NodeRef(group.base))) == wanted) found[2].insert(group);
  };
  for (const EdgeKey & edge : snapshot.quoteRowsSince(0)) {
    if (market && edge.market != *market) continue;
    consider(groupOf(edge), snapshot.symbol(edge));
  }
  if (!market)
    for (const GroupKey & group : query.also) consider(group, {});
  for (const auto & tier : found) {
    if (tier.empty()) continue;
    result.groups.assign(tier.begin(), tier.end());
    break;
  }
  if (result.groups.empty()) {
    result.error = "no instrument matches \"" + query.text + "\" (an ISIN, a ticker, a market's symbol or the full name)";
  } else if (result.groups.size() > 1) {
    result.error = "\"" + query.text + "\" is ambiguous; give quote= or market= or the ISIN. It could be:";
    for (size_t i = 0; i < result.groups.size() && i < 8; i++) result.error += "\n  " + describeGroup(snapshot, result.groups[i]);
    if (result.groups.size() > 8) result.error += "\n  and " + std::to_string(result.groups.size() - 8) + " more";
  }
  return result;
}
