#pragma once

#include "CommandArguments.h"
#include "Operations.h"
#include "Reports.h"
#include "source/SourceRunner.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

// What the commands that take their arguments as text do, with no screen in sight: read the arguments (CommandArguments.h), resolve what they name
// (InstrumentLookup.h, findPortfolio), and then either print a report (Reports.h) or make one write through PortfolioOperations. A missing,
// unknown or ambiguous argument is said with the command's usage and changes nothing. Nothing here opens a dialog; the program says the result to
// whoever is there (the status line, the line prompt, a log).
//
// The arguments, for every command: words and `name=value` options; a quoted word keeps its blanks ("Retirement fund"); numbers have a point or a
// comma for the decimals; a date is YYYY-MM-DD or `today`. An instrument is an ISIN, a ticker, a market's symbol or its exact name, narrowed by
// quote=CURRENCY and market=MIC where one word names several.
class TextCommands {
 public:
  struct Environment {
    std::function<void(const std::string &)> say;     // a line or a few of plain text
    std::function<void(const reports::Lines &)> lines;  // a report
    std::function<int64_t()> today;                  // as a day number
    TimeFn clock;                                    // empty: the machine's
    std::function<reports::Layout()> layout;
    std::function<Period()> period;                  // the period the change and the history are shown over
    std::function<std::vector<SourceRunner::Status>()> source_status;  // empty: no data sources
    std::function<void()> wrote;                     // after a write that took: the screen shows what changed
  };

  TextCommands(std::shared_ptr<Store> store, ChangeHistory & history, Environment environment);

  void showPortfolios(const std::string & args);
  void showPortfolio(const std::string & args);
  void showTransactions(const std::string & args);
  void showInfo(const std::string & args);
  void showHistory(const std::string & args);
  void showSourceStatus(const std::string & args);
  void showAbout(const std::string & args);
  void showNews(const std::string & title, const std::function<bool(const NewsItem &)> & keep, const std::string & args);
  void newPortfolio(const std::string & args);
  void renamePortfolio(const std::string & args);
  void deletePortfolio(const std::string & args);
  void trade(portfolio::Side side, const std::string & args);
  void changeList(const std::string & code, const std::string & list_name, bool add, const std::string & args);
  void undo(const std::string & args);
  void redo(const std::string & args);

  // The period a word names: an id ("month"), a label ("1m") or a trace name ("1 month"), else none.
  static std::optional<Period> periodNamed(const std::string &);
  // The usage of a command, for `help NAME`; empty for one that takes nothing.
  static std::string usage(const std::string & command);

 private:
  struct Target {
    GroupKey group;
    std::string label;
  };
  // The instrument the arguments name, or says why not.
  std::optional<Target> resolve(const Snapshot &, const std::string & word, const CommandArguments &, const std::string & usage, const std::vector<GroupKey> & also = {});
  void fail(const std::string & why, const std::string & usage);
  void say(const WriteResult &);
  // The portfolio `word` names; with no word, the only one there is.
  std::optional<PortfolioId> portfolioOf(const Snapshot &, const std::string & word, const std::string & usage);
  // False (and said) where the arguments are not readable or have a word or option beyond `words` and `options`.
  bool read(const std::string & text, CommandArguments & out, size_t max_words, const std::vector<std::string> & options, const std::string & usage);
  reports::Layout layout() const { return env_.layout ? env_.layout() : reports::Layout{}; }

  std::shared_ptr<Store> store_;
  ChangeHistory & history_;
  PortfolioOperations operations_;
  Environment env_;
};
