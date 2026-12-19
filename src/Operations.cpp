#include "Operations.h"

#include "AttributeView.h"
#include "InstrumentLookup.h"
#include "portfolio/Portfolio.h"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace {

std::string lower(std::string s) {
  for (char & c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}
std::string trimmed(const std::string & s) {
  size_t a = 0, b = s.size();
  while (a < b && s[a] == ' ') a++;
  while (b > a && s[b - 1] == ' ') b--;
  return s.substr(a, b - a);
}
std::string labelOf(const Snapshot & snapshot, InstrumentId instrument) {
  std::string label = snapshot.ticker(instrument);
  return label.empty() ? snapshot.name(NodeRef(instrument)) : label;
}

}  // namespace

void ChangeHistory::record(Change change) {
  undo_.push_back(std::move(change));
  redo_.clear();
}

WriteResult ChangeHistory::undo(Store & store) {
  if (undo_.empty()) return {false, "Nothing to undo"};
  try {
    undo_.back().undo(store);
  } catch (const std::exception & e) {
    return {false, std::string("Cannot undo: ") + e.what()};
  }
  const std::string what = undo_.back().what;
  redo_.push_back(std::move(undo_.back()));
  undo_.pop_back();
  return {true, "Undid: " + what};
}

WriteResult ChangeHistory::redo(Store & store) {
  if (redo_.empty()) return {false, "Nothing to redo"};
  try {
    redo_.back().redo(store);
  } catch (const std::exception & e) {
    return {false, std::string("Cannot redo: ") + e.what()};
  }
  const std::string what = redo_.back().what;
  undo_.push_back(std::move(redo_.back()));
  redo_.pop_back();
  return {true, "Redid: " + what};
}

std::optional<PortfolioId> findPortfolio(const Snapshot & snapshot, const std::string & name, std::string & error) {
  const std::string wanted = lower(trimmed(name));
  std::vector<PortfolioId> found;
  for (PortfolioId id : snapshot.portfolios())
    if (lower(snapshot.name(NodeRef(id))) == wanted) found.push_back(id);
  if (found.size() == 1) return found.front();
  if (found.empty()) {
    error = "No portfolio called " + trimmed(name) + " (show-portfolios lists them)";
    const auto all = snapshot.portfolios();
    if (all.empty()) error = "No portfolio called " + trimmed(name) + ": there are none yet (new-portfolio makes one)";
  } else {
    error = std::to_string(found.size()) + " portfolios are called " + trimmed(name) + ": rename one of them first";
  }
  return std::nullopt;
}

std::string checkPortfolioName(const Snapshot & snapshot, const std::string & name, std::optional<PortfolioId> self) {
  const std::string wanted = lower(trimmed(name));
  if (wanted.empty()) return "A portfolio needs a name";
  for (PortfolioId id : snapshot.portfolios())
    if (lower(snapshot.name(NodeRef(id))) == wanted && (!self || id != *self)) return "A portfolio called " + trimmed(name) + " exists";
  return {};
}

size_t transactionCount(const Snapshot & snapshot, PortfolioId id) {
  size_t count = 0;
  for (DatasetId d : snapshot.ledgers(id)) count += snapshot.transactions(LedgerKey{id, d}).size();
  return count;
}

std::string checkTrade(const Snapshot & snapshot, const TradeRequest & r) {
  const bool buying = r.side == portfolio::Side::Buy;
  const auto all = snapshot.portfolios();
  if (!r.portfolio.valid() || std::find(all.begin(), all.end(), r.portfolio) == all.end()) return "No such portfolio (new-portfolio makes one)";
  if (!snapshot.known(NodeRef(r.instrument)) || !snapshot.known(NodeRef(r.quote))) return "The instrument or its currency is not known";
  const std::string label = labelOf(snapshot, r.instrument);
  if (!portfolio::tradable(snapshot, GroupKey{r.instrument, r.quote}))
    return label + " cannot be " + (buying ? "bought" : "sold") + ": it is priced here, not traded";
  if (!std::isfinite(r.quantity) || r.quantity <= 0) return "Quantity must be above zero";
  if (!std::isfinite(r.price) || r.price < 0) return "Price cannot be negative";
  if (!std::isfinite(r.fee) || r.fee < 0) return "Fee cannot be negative";
  if (buying) return {};
  const LedgerKey ledger{r.portfolio, portfolio::ledgerOf(snapshot, r.portfolio)};
  const auto existing = snapshot.transactions(ledger);
  portfolio::Transaction x;
  x.id = portfolio::mintId();  // newer than every id there is, as the one recorded will be
  x.day = r.day;
  x.side = r.side;
  x.instrument = r.instrument;
  x.quote = r.quote;
  x.quantity = r.quantity;
  x.price = r.price;
  x.fee = r.fee;
  std::vector<portfolio::Transaction> with(existing.begin(), existing.end());
  with.push_back(x);
  // Refused now and not before: what this one would spoil, which is not always itself (an earlier sell of the same day may be put out).
  std::vector<uint64_t> spoiled_before;
  for (const portfolio::Refusal & refusal : portfolio::derivePositions(std::vector<portfolio::Transaction>(existing.begin(), existing.end())).refused)
    spoiled_before.push_back(refusal.id);
  const portfolio::Derived derived = portfolio::derivePositions(with);
  const bool refused = std::any_of(derived.refused.begin(), derived.refused.end(), [&](const portfolio::Refusal & refusal) {
    return std::find(spoiled_before.begin(), spoiled_before.end(), refusal.id) == spoiled_before.end();
  });
  if (!refused) return {};
  double held = 0;
  for (const portfolio::Position & p : portfolio::holdings(snapshot, r.portfolio).positions)
    if (p.instrument == r.instrument && p.quote == r.quote) held = p.quantity;
  return std::string("Sells more than is held: you hold ") + (held > 0 ? quantityText(held) : std::string("none")) + " in " + snapshot.name(NodeRef(r.portfolio));
}

WriteResult PortfolioOperations::makePortfolio(const std::string & name, const std::string & currency, PortfolioId * made) {
  const auto snapshot = store_.snapshot();
  if (const std::string why = checkPortfolioName(*snapshot, name); !why.empty()) return {false, why};
  std::string code = trimmed(currency);
  for (char & c : code) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  const auto unit = snapshot->findInstrument(code);
  if (!unit || snapshot->kind(*unit) != InstrumentKind::Currency) return {false, "No currency " + code + " is known"};
  const std::string given = trimmed(name);
  const PortfolioId id{mintPortfolioKey().value};
  const std::vector<Attribute> facts = {{predicate::name, given}, {predicate::currency, NodeKey{unit->value}}};
  try {
    store_.setAttributes(NodeRef(id), facts);
  } catch (const std::exception & e) {
    return {false, std::string("Cannot make portfolio: ") + e.what()};
  }
  history_.record({"make portfolio " + given, [id](Store & s) { s.removePortfolio(id); }, [id, facts](Store & s) { s.setAttributes(NodeRef(id), facts); }});
  if (made) *made = id;
  return {true, "Made portfolio " + given + " in " + code};
}

WriteResult PortfolioOperations::renamePortfolio(PortfolioId id, const std::string & name) {
  const auto snapshot = store_.snapshot();
  const auto all = snapshot->portfolios();
  if (!id.valid() || std::find(all.begin(), all.end(), id) == all.end()) return {false, "No portfolio to rename: make one with new-portfolio"};
  if (const std::string why = checkPortfolioName(*snapshot, name, id); !why.empty()) return {false, why};
  const std::string old = snapshot->name(NodeRef(id)), now = trimmed(name);
  if (now == old) return {false, "The name is the same: " + old};
  const bool had_name = snapshot->fact(NodeRef(id), predicate::name).has_value();
  try {
    store_.setAttribute(NodeRef(id), {predicate::name, now});
  } catch (const std::exception & e) {
    return {false, std::string("Cannot rename portfolio: ") + e.what()};
  }
  history_.record({"rename " + old + " to " + now,
                   [id, old, had_name](Store & s) {
                     if (had_name) s.setAttribute(NodeRef(id), {predicate::name, old});
                     else s.removeAttribute(NodeRef(id), predicate::name);
                   },
                   [id, now](Store & s) { s.setAttribute(NodeRef(id), {predicate::name, now}); }});
  return {true, "Renamed " + old + " to " + now};
}

WriteResult PortfolioOperations::deletePortfolio(PortfolioId id) {
  const auto snapshot = store_.snapshot();
  const auto all = snapshot->portfolios();
  if (!id.valid() || std::find(all.begin(), all.end(), id) == all.end()) return {false, "No portfolio to delete"};
  const std::string name = snapshot->name(NodeRef(id));
  // What is said of it, kept so that undo can say it again: its facts and every transaction in every dataset.
  const std::vector<Attribute> facts = snapshot->attributes(NodeRef(id));
  std::vector<std::pair<LedgerKey, std::vector<portfolio::Transaction>>> ledgers;
  for (DatasetId d : snapshot->ledgers(id)) {
    const LedgerKey key{id, d};
    const auto list = snapshot->transactions(key);
    ledgers.push_back({key, std::vector<portfolio::Transaction>(list.begin(), list.end())});
  }
  try {
    store_.removePortfolio(id);
  } catch (const std::exception & e) {
    return {false, std::string("Cannot delete portfolio: ") + e.what()};
  }
  history_.record({"delete portfolio " + name,
                   [id, facts, ledgers](Store & s) {
                     s.batch([&](Batch & b) {
                       if (!facts.empty()) b.setAttributes(NodeRef(id), facts);
                       for (const auto & [key, list] : ledgers) b.restoreTransactions(key, list);
                     });
                   },
                   [id](Store & s) { s.removePortfolio(id); }});
  return {true, "Deleted portfolio " + name + " (undo brings it back)"};
}

WriteResult PortfolioOperations::trade(const TradeRequest & request) {
  const bool buying = request.side == portfolio::Side::Buy;
  const auto snapshot = store_.snapshot();
  if (const std::string why = checkTrade(*snapshot, request); !why.empty()) return {false, why};
  const LedgerKey ledger{request.portfolio, portfolio::ledgerOf(*snapshot, request.portfolio)};
  portfolio::Transaction transaction;
  transaction.id = portfolio::mintId();
  transaction.day = request.day;
  transaction.side = request.side;
  transaction.instrument = request.instrument;
  transaction.quote = request.quote;
  transaction.quantity = request.quantity;
  transaction.price = request.price;
  transaction.fee = request.fee;
  transaction.note = trimmed(request.note);
  try {
    store_.appendTransactions(ledger, {transaction});
  } catch (const std::exception & e) {
    return {false, std::string("Not ") + (buying ? "bought" : "sold") + ": " + e.what()};
  }
  const uint64_t id = transaction.id;
  const std::string text = std::string(buying ? "Bought " : "Sold ") + quantityText(transaction.quantity) + " " + labelOf(*snapshot, request.instrument) + " at " +
                           realText(transaction.price) + " " + unitCode(*snapshot, request.quote) + " in " + snapshot->name(NodeRef(request.portfolio));
  history_.record({lower(text.substr(0, 1)) + text.substr(1), [ledger, id](Store & s) { s.removeTransactions(ledger, {id}); },
                   [ledger, transaction](Store & s) { s.batch([&](Batch & b) { b.restoreTransactions(ledger, {transaction}); }); }});
  return {true, text};
}

WriteResult PortfolioOperations::changeList(const std::string & code, const std::string & list_name, const GroupKey & group, const std::string & label, bool add) {
  const bool on = store_.snapshot()->onList(code, group);
  if (add == on) return {false, label + (on ? " is on the " : " is not on the ") + list_name + (on ? " already" : "")};
  const std::function<void(Store &)> put = [code, group](Store & s) { s.addToList(code, {group}); };
  const std::function<void(Store &)> take = [code, group](Store & s) { s.removeFromList(code, {group}); };
  try {
    (add ? put : take)(store_);
  } catch (const std::exception & e) {
    return {false, std::string("Not changed: ") + e.what()};
  }
  const std::string what = add ? "put " + label + " on the " + list_name : "took " + label + " off the " + list_name;
  history_.record({what, add ? take : put, add ? put : take});
  return {true, std::string(add ? "Put " : "Took ") + label + (add ? " on the " : " off the ") + list_name + " (undo takes it back)"};
}
