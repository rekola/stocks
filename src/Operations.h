#pragma once

#include "model/Store.h"
#include "portfolio/Transaction.h"

#include <functional>
#include <optional>
#include <string>
#include <vector>

// The user's writes to her portfolios and lists, with no screen in them. Each takes values that are already read and says in `text` what
// happened or why not: the forms of the screen and the commands of a line prompt both end here, so what is checked and what is
// written is one thing. Each successful write is one entry of the ChangeHistory, which undo takes back.
struct WriteResult {
  bool ok = false;
  std::string text;
};

// The user's changes, each a pair of store writes (the inverse and the write again), kept while the program runs: undo takes back the last
// whatever it was, redo makes it again; a new change ends what was taken back.
class ChangeHistory {
 public:
  struct Change {
    std::string what;
    std::function<void(Store &)> undo, redo;
  };
  void record(Change);
  // Take back and make again. A write that fails leaves the change where it was, to be tried again.
  WriteResult undo(Store &);
  WriteResult redo(Store &);
  size_t undoDepth() const { return undo_.size(); }
  size_t redoDepth() const { return redo_.size(); }

 private:
  std::vector<Change> undo_, redo_;
};

// The portfolio called `name` (case and the blanks round it ignored); an error says there is none, or that several are.
std::optional<PortfolioId> findPortfolio(const Snapshot &, const std::string & name, std::string & error);

// Why `name` cannot be the name of a portfolio (empty, or another has it), empty where it can; `self` is the portfolio being renamed.
std::string checkPortfolioName(const Snapshot &, const std::string & name, std::optional<PortfolioId> self = std::nullopt);

struct TradeRequest {
  PortfolioId portfolio;
  InstrumentId instrument, quote;
  portfolio::Side side = portfolio::Side::Buy;
  double quantity = 0, price = 0, fee = 0;
  int64_t day = 0;  // a day number
  std::string note;
};
// Why the trade cannot be recorded against this snapshot, empty where it can: the portfolio is there, the group is one that is traded, the
// numbers are finite and the quantity above zero, the price and the fee not below it, and a sale does not take more than is held (the ledger's
// own arithmetic, with its tolerance for fractions, decides).
std::string checkTrade(const Snapshot &, const TradeRequest &);

class PortfolioOperations {
 public:
  PortfolioOperations(Store & store, ChangeHistory & history) : store_(store), history_(history) {}

  // A new portfolio in a currency (its code), `made` its key.
  WriteResult makePortfolio(const std::string & name, const std::string & currency, PortfolioId * made = nullptr);
  WriteResult renamePortfolio(PortfolioId, const std::string & name);
  // Removes the portfolio with every transaction of it; undo brings them all back.
  WriteResult deletePortfolio(PortfolioId);
  // Checks again against the store as it is now and appends the transaction to the portfolio's ledger.
  WriteResult trade(const TradeRequest &);
  // Puts a group on a list or takes it off; `label` is what messages call it.
  WriteResult changeList(const std::string & code, const std::string & list_name, const GroupKey &, const std::string & label, bool add);

 private:
  Store & store_;
  ChangeHistory & history_;
};

// The number of transactions a portfolio has, in every ledger.
size_t transactionCount(const Snapshot &, PortfolioId);
