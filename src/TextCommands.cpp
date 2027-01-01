#include "TextCommands.h"
#include "About.h"

#include "AttributeView.h"
#include "InstrumentLookup.h"
#include "model/Dates.h"
#include "portfolio/Portfolio.h"

#include <cellui/FormModal.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <set>

namespace {

std::string lower(std::string s) {
  for (char & c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

const char * const kInstrumentHelp =
    "INSTRUMENT is an ISIN, a ticker, a market's symbol or the exact name; quote=CURRENCY or market=MIC picks one where a word names several";

}  // namespace

TextCommands::TextCommands(std::shared_ptr<Store> store, ChangeHistory & history, Environment environment)
    : store_(std::move(store)), history_(history), operations_(*store_, history_), env_(std::move(environment)) {}

std::optional<Period> TextCommands::periodNamed(const std::string & word) {
  const std::string w = lower(word);
  for (size_t i = 0; i < kPeriodCount; i++) {
    const PeriodInfo & p = info(static_cast<Period>(i));
    if (w == p.id || w == p.label || w == lower(p.trace)) return static_cast<Period>(i);
  }
  return std::nullopt;
}

std::string TextCommands::usage(const std::string & command) {
  const std::string instrument = kInstrumentHelp;
  if (command == "show-portfolios") return "show-portfolios\n  Lists the portfolios with their currency, positions, transactions and value.";
  if (command == "show-portfolio")
    return "show-portfolio [PORTFOLIO] [period=PERIOD]\n  What a portfolio holds. PORTFOLIO may be left out where there is only one.\n  PERIOD: day, week, month, quarter, year, year3, year10 or 1d 1w 1m 3m 1y 3y 10y (default: the period chosen with show-period-*).";
  if (command == "show-transactions")
    return "show-transactions [PORTFOLIO] [INSTRUMENT] [quote=CURRENCY] [market=MIC]\n  The transactions of a portfolio, a table to each position; with an INSTRUMENT only its.\n  " + instrument + ".";
  if (command == "show-info")
    return "show-info INSTRUMENT [quote=CURRENCY] [market=MIC]\n  Everything known of an instrument, section by section.\n  " + instrument + ".";
  if (command == "show-history")
    return "show-history INSTRUMENT [period=PERIOD] [rows=N] [quote=CURRENCY] [market=MIC]\n  The closing prices of the period with their times, at most N rows (default 30, 0 for all), and its change, high and low.\n  " + instrument + ".";
  if (command == "show-source-status") return "show-source-status\n  The data source adapters and whether each is working.";
  if (command == "new-portfolio")
    return "new-portfolio NAME CURRENCY\n  Makes a portfolio whose value is shown in CURRENCY (EUR, USD, ...). new-portfolio \"Retirement fund\" EUR";
  if (command == "rename-portfolio") return "rename-portfolio PORTFOLIO NEWNAME\n  Renames a portfolio. rename-portfolio Retirement \"Retirement fund\"";
  if (command == "delete-portfolio")
    return "delete-portfolio PORTFOLIO [confirm=PORTFOLIO]\n  Deletes a portfolio with everything said of it (undo brings it back). Without confirm= it says what would go and deletes nothing;\n  confirm= must repeat the portfolio's name exactly.";
  if (command == "buy" || command == "sell")
    return command + " PORTFOLIO INSTRUMENT QUANTITY PRICE date=DATE [fee=FEE] [note=TEXT] [quote=CURRENCY] [market=MIC]\n  Records a " + command +
           " in the portfolio's ledger (no order is placed anywhere). PRICE and FEE are in the instrument's quote currency. date=today or YYYY-MM-DD.\n  Every field may also be named: portfolio= instrument= quantity= price=.\n  " +
           instrument + ".\n  " + command + " Retirement FI0009000681 100 4.23 date=2026-12-01 fee=2.5 note=\"first lot\"";
  if (command.rfind("add-to-", 0) == 0 || command.rfind("remove-from-", 0) == 0)
    return command + " INSTRUMENT [quote=CURRENCY] [market=MIC]\n  " + (command.rfind("add-to-", 0) == 0 ? "Puts" : "Takes") + " an instrument " + (command.rfind("add-to-", 0) == 0 ? "on" : "off") +
           " the list (undo takes it back).\n  " + instrument + ".";
  if (command == "undo") return "undo\n  Takes back the last change to the portfolios and lists.";
  if (command == "redo") return "redo\n  Makes the change that was taken back again.";
  return {};
}

void TextCommands::fail(const std::string & why, const std::string & usage_text) {
  std::string text = why;
  if (!usage_text.empty()) text += "\nusage: " + usage_text;
  if (env_.say) env_.say(text);
}

void TextCommands::say(const WriteResult & outcome) {
  if (outcome.ok && env_.wrote) env_.wrote();
  if (env_.say) env_.say(outcome.text);
}

bool TextCommands::read(const std::string & text, CommandArguments & out, size_t max_words, const std::vector<std::string> & options, const std::string & usage_text) {
  out = CommandArguments::parse(text);
  if (!out.error.empty()) {
    fail(out.error, usage_text);
    return false;
  }
  if (const std::string why = out.checkOptions(options); !why.empty()) {
    fail(why, usage_text);
    return false;
  }
  if (out.words.size() > max_words) {
    fail("too many words: \"" + out.words[max_words] + "\" (quote a name that has blanks)", usage_text);
    return false;
  }
  return true;
}

std::optional<TextCommands::Target> TextCommands::resolve(const Snapshot & snapshot, const std::string & word, const CommandArguments & args, const std::string & usage_text,
                                                          const std::vector<GroupKey> & also) {
  LookupQuery query;
  query.text = word;
  query.quote = args.option("quote").value_or("");
  query.market = args.option("market").value_or("");
  query.also = also;
  if (word.empty()) {
    fail("No instrument named", usage_text);
    return std::nullopt;
  }
  const LookupResult found = lookupInstrument(snapshot, query);
  if (!found.one()) {
    fail(found.error, usage_text);
    return std::nullopt;
  }
  Target t;
  t.group = found.groups.front();
  t.label = snapshot.ticker(t.group.base);
  if (t.label.empty()) t.label = snapshot.name(NodeRef(t.group.base));
  return t;
}

std::optional<PortfolioId> TextCommands::portfolioOf(const Snapshot & snapshot, const std::string & word, const std::string & usage_text) {
  if (word.empty()) {
    const auto all = snapshot.portfolios();
    if (all.size() == 1) return all.front();
    fail(all.empty() ? "There is no portfolio yet (new-portfolio makes one)" : "Which portfolio? There are " + std::to_string(all.size()) + " (show-portfolios lists them)", usage_text);
    return std::nullopt;
  }
  std::string error;
  const auto id = findPortfolio(snapshot, word, error);
  if (!id) fail(error, usage_text);
  return id;
}

void TextCommands::showPortfolios(const std::string & text) {
  CommandArguments args;
  if (!read(text, args, 0, {}, usage("show-portfolios"))) return;
  if (env_.lines) env_.lines(reports::portfolioList(*store_->snapshot(), layout()));
}

void TextCommands::showPortfolio(const std::string & text) {
  CommandArguments args;
  const std::string u = usage("show-portfolio");
  if (!read(text, args, 1, {"period"}, u)) return;
  Period period = env_.period ? env_.period() : kDefaultPeriod;
  if (const auto given = args.option("period")) {
    const auto named = periodNamed(*given);
    if (!named) return fail("No period called " + *given, u);
    period = *named;
  }
  const auto snapshot = store_->snapshot();
  const auto id = portfolioOf(*snapshot, args.words.empty() ? "" : args.words[0], u);
  if (!id) return;
  if (env_.lines) env_.lines(reports::holdings(snapshot, *id, period, env_.clock, layout()));
}

void TextCommands::showTransactions(const std::string & text) {
  CommandArguments args;
  const std::string u = usage("show-transactions");
  if (!read(text, args, 2, {"portfolio", "instrument", "quote", "market"}, u)) return;
  const auto snapshot = store_->snapshot();
  std::string portfolio_word = args.option("portfolio").value_or(""), instrument_word = args.option("instrument").value_or("");
  size_t next = 0;
  if (portfolio_word.empty() && next < args.words.size()) portfolio_word = args.words[next++];
  if (instrument_word.empty() && next < args.words.size()) instrument_word = args.words[next++];
  if (next < args.words.size()) return fail("too many words: \"" + args.words[next] + "\"", u);
  const auto id = portfolioOf(*snapshot, portfolio_word, u);
  if (!id) return;
  std::optional<GroupKey> only;
  if (!instrument_word.empty()) {
    std::vector<GroupKey> held;
    for (const portfolio::Transaction & t : snapshot->transactions(LedgerKey{*id, portfolio::ledgerOf(*snapshot, *id)})) held.push_back({t.instrument, t.quote});
    const auto target = resolve(*snapshot, instrument_word, args, u, held);
    if (!target) return;
    only = target->group;
  }
  if (env_.lines) env_.lines(reports::transactions(*snapshot, *id, only, layout()));
}

void TextCommands::showInfo(const std::string & text) {
  CommandArguments args;
  const std::string u = usage("show-info");
  if (!read(text, args, 1, {"quote", "market"}, u)) return;
  const auto snapshot = store_->snapshot();
  const auto target = resolve(*snapshot, args.words.empty() ? "" : args.words[0], args, u);
  if (!target) return;
  if (env_.lines) env_.lines(reports::info(*snapshot, target->group, env_.clock, layout()));
}

void TextCommands::showHistory(const std::string & text) {
  CommandArguments args;
  const std::string u = usage("show-history");
  if (!read(text, args, 1, {"period", "rows", "quote", "market"}, u)) return;
  Period period = env_.period ? env_.period() : kDefaultPeriod;
  if (const auto given = args.option("period")) {
    const auto named = periodNamed(*given);
    if (!named) return fail("No period called " + *given, u);
    period = *named;
  }
  size_t rows = 30;
  if (const auto given = args.option("rows")) {
    const auto n = cellui::parseFormNumber(*given);
    if (!n || *n < 0 || *n != std::floor(*n) || *n > 100000) return fail("rows= is a whole number, 0 for all", u);
    rows = static_cast<size_t>(*n);
  }
  const auto snapshot = store_->snapshot();
  const auto target = resolve(*snapshot, args.words.empty() ? "" : args.words[0], args, u);
  if (!target) return;
  if (env_.lines) env_.lines(reports::history(*snapshot, target->group, period, env_.clock, rows, layout()));
}

void TextCommands::showAbout(const std::string & text) {
  CommandArguments args;
  if (!read(text, args, 0, {}, "about")) return;
  if (env_.say) env_.say(about::kText);
}

void TextCommands::showSourceStatus(const std::string & text) {
  CommandArguments args;
  if (!read(text, args, 0, {}, usage("show-source-status"))) return;
  if (!env_.source_status) {
    if (env_.say) env_.say("No data sources are running");
    return;
  }
  const int64_t now = env_.clock ? env_.clock() : systemNow();
  if (env_.lines) env_.lines(reports::sourceStatus(env_.source_status(), now, layout()));
}

void TextCommands::showNews(const std::string & title, const std::function<bool(const NewsItem &)> & keep, const std::string & text) {
  CommandArguments args;
  const std::string u = "<news command> [count=N]\n  The newest N items (default 20), with time, kind, source, what each is about, the headline and the URL.";
  if (!read(text, args, 0, {"count"}, u)) return;
  size_t count = 20;
  if (const auto given = args.option("count")) {
    const auto n = cellui::parseFormNumber(*given);
    if (!n || *n < 1 || *n != std::floor(*n) || *n > 5000) return fail("count= is a whole number from 1 to 5000", u);
    count = static_cast<size_t>(*n);
  }
  if (env_.lines) env_.lines(reports::news(*store_->snapshot(), title, keep, count, layout()));
}

void TextCommands::newPortfolio(const std::string & text) {
  CommandArguments args;
  const std::string u = usage("new-portfolio");
  if (!read(text, args, 2, {"name", "currency"}, u)) return;
  std::string name = args.option("name").value_or(""), currency = args.option("currency").value_or("");
  size_t next = 0;
  if (name.empty() && next < args.words.size()) name = args.words[next++];
  if (currency.empty() && next < args.words.size()) currency = args.words[next++];
  if (next < args.words.size()) return fail("too many words: \"" + args.words[next] + "\"", u);
  if (name.empty()) return fail("A portfolio needs a name", u);
  if (currency.empty()) return fail("A portfolio needs a currency", u);
  say(operations_.makePortfolio(name, currency));
}

void TextCommands::renamePortfolio(const std::string & text) {
  CommandArguments args;
  const std::string u = usage("rename-portfolio");
  if (!read(text, args, 2, {"portfolio", "name"}, u)) return;
  std::string from = args.option("portfolio").value_or(""), to = args.option("name").value_or("");
  size_t next = 0;
  if (from.empty() && next < args.words.size()) from = args.words[next++];
  if (to.empty() && next < args.words.size()) to = args.words[next++];
  if (next < args.words.size()) return fail("too many words: \"" + args.words[next] + "\"", u);
  if (from.empty() || to.empty()) return fail("Name the portfolio and its new name", u);
  const auto snapshot = store_->snapshot();
  std::string error;
  const auto id = findPortfolio(*snapshot, from, error);
  if (!id) return fail(error, u);
  say(operations_.renamePortfolio(*id, to));
}

void TextCommands::deletePortfolio(const std::string & text) {
  CommandArguments args;
  const std::string u = usage("delete-portfolio");
  if (!read(text, args, 1, {"portfolio", "confirm"}, u)) return;
  const std::string word = args.option("portfolio").value_or(args.words.empty() ? "" : args.words[0]);
  if (word.empty()) return fail("Name the portfolio to delete", u);
  const auto snapshot = store_->snapshot();
  std::string error;
  const auto id = findPortfolio(*snapshot, word, error);
  if (!id) return fail(error, u);
  const std::string name = snapshot->name(NodeRef(*id));
  const size_t count = transactionCount(*snapshot, *id);
  const std::string what = count == 0 ? "it has no transactions" : "its " + std::to_string(count) + (count == 1 ? " transaction goes" : " transactions go") + " with it";
  const auto confirm = args.option("confirm");
  if (!confirm) {
    if (env_.say) env_.say("Nothing deleted: " + name + " would go and " + what + ".\nTo delete it: delete-portfolio \"" + name + "\" confirm=\"" + name + "\"");
    return;
  }
  if (*confirm != name) return fail("Nothing deleted: confirm= says \"" + *confirm + "\", not \"" + name + "\"", u);
  say(operations_.deletePortfolio(*id));
}

void TextCommands::trade(portfolio::Side side, const std::string & text) {
  const bool buying = side == portfolio::Side::Buy;
  const std::string u = usage(buying ? "buy" : "sell");
  CommandArguments args;
  if (!read(text, args, 4, {"portfolio", "instrument", "quantity", "price", "date", "fee", "note", "quote", "market"}, u)) return;
  // The four fields the words stand for, in order, where they are not named.
  std::string fields[4] = {args.option("portfolio").value_or(""), args.option("instrument").value_or(""), args.option("quantity").value_or(""),
                           args.option("price").value_or("")};
  size_t next = 0;
  for (std::string & field : fields)
    if (field.empty() && next < args.words.size()) field = args.words[next++];
  if (next < args.words.size()) return fail("too many words: \"" + args.words[next] + "\"", u);
  static const char * const names[4] = {"portfolio", "instrument", "quantity", "price"};
  for (size_t i = 0; i < 4; i++)
    if (fields[i].empty()) return fail(std::string("Missing ") + names[i] + ": nothing was recorded", u);
  if (!args.has("date")) return fail("Missing date: say date=today or date=YYYY-MM-DD; nothing was recorded", u);

  const auto snapshot = store_->snapshot();
  std::string error;
  const auto id = findPortfolio(*snapshot, fields[0], error);
  if (!id) return fail(error + "; nothing was recorded", u);
  // A sale may be of what is held though no source lists it any more.
  std::vector<GroupKey> held;
  if (!buying)
    for (const portfolio::Position & p : portfolio::holdings(*snapshot, *id).positions) held.push_back({p.instrument, p.quote});
  const auto target = resolve(*snapshot, fields[1], args, u, held);
  if (!target) return;
  const auto quantity = cellui::parseFormNumber(fields[2]);
  if (!quantity || !std::isfinite(*quantity) || *quantity <= 0) return fail("Quantity must be a number above zero, not \"" + fields[2] + "\"", u);
  const auto price = cellui::parseFormNumber(fields[3]);
  if (!price || !std::isfinite(*price) || *price < 0) return fail("Price must be a number, not below zero, not \"" + fields[3] + "\"", u);
  double fee = 0;
  if (const auto given = args.option("fee")) {
    const auto f = cellui::parseFormNumber(*given);
    if (!f || !std::isfinite(*f) || *f < 0) return fail("Fee must be a number, not below zero, not \"" + *given + "\"", u);
    fee = *f;
  }
  int64_t day = 0;
  const std::string date = *args.option("date");
  if (lower(date) == "today") {
    day = env_.today ? env_.today() : 0;
  } else {
    const auto parsed = cellui::parseFormDate(date);
    if (!parsed) return fail("Date must be YYYY-MM-DD or today, not \"" + date + "\"", u);
    day = dayNumber(parsed->year, static_cast<unsigned>(parsed->month), static_cast<unsigned>(parsed->day));
  }
  TradeRequest request;
  request.portfolio = *id;
  request.instrument = target->group.base;
  request.quote = target->group.quote;
  request.side = side;
  request.quantity = *quantity;
  request.price = *price;
  request.fee = fee;
  request.day = day;
  request.note = args.option("note").value_or("");
  say(operations_.trade(request));
}

void TextCommands::changeList(const std::string & code, const std::string & list_name, bool add, const std::string & text) {
  const std::string u = usage(std::string(add ? "add-to-" : "remove-from-") + code);
  CommandArguments args;
  if (!read(text, args, 1, {"instrument", "quote", "market"}, u)) return;
  const std::string word = args.option("instrument").value_or(args.words.empty() ? "" : args.words[0]);
  const auto snapshot = store_->snapshot();
  // A list is of groups the user can see as rows, and of those already on it (to take one off that no source lists any more).
  std::vector<GroupKey> listed;
  if (!add) listed = snapshot->listMembers(code);
  const auto target = resolve(*snapshot, word, args, u, listed);
  if (!target) return;
  say(operations_.changeList(code, list_name, target->group, target->label, add));
}

void TextCommands::undo(const std::string & text) {
  CommandArguments args;
  if (!read(text, args, 0, {}, usage("undo"))) return;
  say(history_.undo(*store_));
}

void TextCommands::redo(const std::string & text) {
  CommandArguments args;
  if (!read(text, args, 0, {}, usage("redo"))) return;
  say(history_.redo(*store_));
}
