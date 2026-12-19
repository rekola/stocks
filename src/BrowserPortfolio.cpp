// What the user does to her portfolios from the screen: buy and sell (a form over a row), new, rename and delete a portfolio, and
// undo and redo of each. Browser's own file has the screen; this has the commands that write.
#include "AttributeView.h"
#include "Browser.h"
#include "InstrumentLookup.h"
#include "Quotes.h"
#include "model/Dates.h"

#include <cellui/ChoiceModal.h>
#include <cellui/FormModal.h>

#include <algorithm>
#include <chrono>

using namespace cellui;

namespace {

std::string lower(std::string s) {
  for (char & c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}
std::string upper(std::string s) {
  for (char & c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return s;
}
std::string trimmed(const std::string & s) {
  size_t a = 0, b = s.size();
  while (a < b && s[a] == ' ') a++;
  while (b > a && s[b - 1] == ' ') b--;
  return s.substr(a, b - a);
}

int64_t systemToday() {
  const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
  return dayNumberOfInstant(seconds);
}

// What a form field says, as the form reads it: a comma is a decimal point.
std::optional<double> num(const std::string & t) { return parseFormNumber(t); }

struct Names {
  std::vector<std::pair<std::string, PortfolioId>> list;
  std::optional<PortfolioId> find(const std::string & name) const {
    const std::string wanted = lower(trimmed(name));
    for (const auto & [n, id] : list)
      if (lower(n) == wanted) return id;
    return std::nullopt;
  }
};
Names namesIn(const Snapshot & snapshot) {
  Names out;
  for (PortfolioId id : snapshot.portfolios()) out.list.emplace_back(snapshot.name(NodeRef(id)), id);
  return out;
}

}  // namespace

PortfolioId Browser::currentPortfolio() const {
  const PortfolioId shown = context_ == Context::Portfolio ? portfolio_ : views_[static_cast<size_t>(Context::Portfolio)].portfolio;
  if (!shown.valid()) return {};
  const auto all = store_->snapshot()->portfolios();
  return std::find(all.begin(), all.end(), shown) != all.end() ? shown : PortfolioId{};
}

void Browser::wrote() {
  last_refresh_ = std::chrono::steady_clock::now();
  pending_ = false;
  refresh();
  app_.requestFrame();
}

void Browser::report(const WriteResult & outcome) {
  if (outcome.ok) wrote();
  say(outcome.text);
}

// A name and a currency, and the portfolio is made. The key is minted; nothing is written until the form is accepted.
std::optional<PortfolioId> Browser::makePortfolio(const std::string & title) {
  auto snapshot = store_->snapshot();
  const Names names = namesIn(*snapshot);
  std::string currency;
  if (const auto eur = snapshot->findInstrument("EUR"); eur && snapshot->kind(*eur) == InstrumentKind::Currency) currency = "EUR";
  FormField name{"Name", FieldKind::TEXT, "", "", true};
  name.check = [snapshot](const std::string & t) { return checkPortfolioName(*snapshot, t); };
  FormField code{"Currency", FieldKind::TEXT, currency, "EUR", true};
  code.check = [snapshot](const std::string & t) {
    const auto id = snapshot->findInstrument(upper(trimmed(t)));
    return id && snapshot->kind(*id) == InstrumentKind::Currency ? std::string() : "No currency " + upper(trimmed(t)) + " is known";
  };
  FormModal form(app_.widgets(), app_.root(), app_.backend().eventLoop(), title, {name, code});
  app_.requestFrame();
  const int result = form.showModal();
  app_.requestFrame();
  if (result != 0) {
    say("No portfolio made");
    return std::nullopt;
  }
  PortfolioId id;
  const WriteResult outcome = operations_.makePortfolio(form.text(0), form.text(1), &id);
  if (!outcome.ok) {
    say(outcome.text);
    return std::nullopt;
  }
  portfolio_ = id;  // it is the one shown, when the Portfolio context is
  views_[static_cast<size_t>(Context::Portfolio)].portfolio = id;
  report(outcome);
  return id;
}

void Browser::renamePortfolio() {
  const PortfolioId id = currentPortfolio();
  if (!id.valid()) {
    say("No portfolio to rename: make one with new-portfolio");
    return;
  }
  auto snapshot = store_->snapshot();
  const std::string old = snapshot->name(NodeRef(id));
  FormField name{"Name", FieldKind::TEXT, old, "", true};
  name.check = [snapshot, id](const std::string & t) { return checkPortfolioName(*snapshot, t, id); };
  FormModal form(app_.widgets(), app_.root(), app_.backend().eventLoop(), "Rename portfolio " + old, {name});
  app_.requestFrame();
  const int result = form.showModal();
  app_.requestFrame();
  if (result != 0) {
    say("Not renamed");
    return;
  }
  report(operations_.renamePortfolio(id, form.text(0)));
}

void Browser::deletePortfolio() {
  const PortfolioId id = currentPortfolio();
  if (!id.valid()) {
    say("No portfolio to delete");
    return;
  }
  auto snapshot = store_->snapshot();
  const std::string name = snapshot->name(NodeRef(id));
  const size_t count = transactionCount(*snapshot, id);
  const std::string what = count == 0 ? "Delete it" : "Delete it and its " + std::to_string(count) + (count == 1 ? " transaction" : " transactions");
  ChoiceModal ask(app_.widgets(), app_.root(), app_.backend().eventLoop(), "Delete portfolio " + name + "?", {what, "Keep it"}, 1);
  app_.requestFrame();
  const int answer = ask.showModal();
  app_.requestFrame();
  if (answer != 0) {
    say("Kept " + name);
    return;
  }
  report(operations_.deletePortfolio(id));
}

// Buys or sells what a row shows, in a portfolio.
void Browser::trade(portfolio::Side side) {
  const bool buying = side == portfolio::Side::Buy;
  auto snapshot = store_->snapshot();
  const int row = actionRow();
  auto quotes = std::dynamic_pointer_cast<Quotes>(table_.model());
  auto positions = std::dynamic_pointer_cast<Positions>(table_.model());
  if ((!quotes && !positions) || row < 0 || row >= table_.model()->rowCount()) {
    say("No row selected");
    return;
  }
  InstrumentId instrument, quote;
  std::string label, offered;
  bool buyable = true;
  if (quotes) {
    const EdgeKey & edge = quotes->edge(row);
    instrument = edge.base;
    quote = edge.quote;
    label = snapshot->ticker(edge.base);
    if (label.empty()) label = snapshot->name(NodeRef(edge.base));
    buyable = portfolio::tradable(*snapshot, quotes->group(row));
    const double last = quotes->mix(row).price;
    if (isDefined(last)) offered = realText(last);  // the last price: the datasets' together
  } else {
    const portfolio::PositionValue & v = positions->row(row);
    instrument = v.position.instrument;
    quote = v.position.quote;
    label = positions->text(row, Positions::SYMBOL);
    if (label.empty()) label = snapshot->name(NodeRef(instrument));
    offered = realText(v.price ? v.price->close : v.position.average_cost);
  }
  // The same function the buttons ask: a command run from the palette does not look at the row.
  if (!buyable) {
    say(label + " cannot be " + (buying ? "bought" : "sold") + ": it is priced here, not traded");
    return;
  }
  if (snapshot->portfolios().empty()) {
    // The first buy offers to make a portfolio.
    if (!makePortfolio("Make a portfolio first")) return;
    snapshot = store_->snapshot();
  }
  const Names names = namesIn(*snapshot);
  PortfolioId target = currentPortfolio();
  if (!target.valid() && last_traded_.valid() && names.find(snapshot->name(NodeRef(last_traded_)))) target = last_traded_;
  if (!target.valid()) target = names.list.front().second;
  const std::string quote_code = unitCode(*snapshot, quote);
  const int64_t today = today_ ? today_() : systemToday();

  FormField portfolio_field{"Portfolio", FieldKind::TEXT, snapshot->name(NodeRef(target)), "", true};
  portfolio_field.check = [names](const std::string & t) {
    return names.find(t) ? std::string() : "No portfolio called " + trimmed(t) + " (new-portfolio makes one)";
  };
  FormField quantity{"Quantity", FieldKind::NUMBER, "", "", true};
  quantity.check = [](const std::string & t) { return num(t) && *num(t) <= 0 ? std::string("Quantity must be above zero") : std::string(); };
  FormField price{"Price " + quote_code, FieldKind::NUMBER, offered, "", true};
  price.check = [](const std::string & t) { return num(t) && *num(t) < 0 ? std::string("Price cannot be negative") : std::string(); };
  FormField date{"Date", FieldKind::DATE, dateText(today), "YYYY-MM-DD", true};
  FormField fee{"Fee " + quote_code, FieldKind::NUMBER, "", "0", false};
  fee.check = [](const std::string & t) { return num(t) && *num(t) < 0 ? std::string("Fee cannot be negative") : std::string(); };
  FormField note{"Note", FieldKind::TEXT, "", "", false};

  // The trade the texts of the form make, none while they do not make one.
  auto make = [=](const std::vector<std::string> & t) -> std::optional<TradeRequest> {
    const auto who = names.find(t[0]);
    const auto q = num(t[1]), p = num(t[2]);
    const auto day = dayNumberOfIsoDate(trimmed(t[3]));
    const std::string fee_text = trimmed(t[4]);
    const auto f = fee_text.empty() ? std::optional<double>(0) : num(fee_text);
    if (!who || !q || !p || !day || !f) return std::nullopt;
    TradeRequest x;
    x.portfolio = *who;
    x.instrument = instrument;
    x.quote = quote;
    x.side = side;
    x.quantity = *q;
    x.price = *p;
    x.fee = *f;
    x.day = *day;
    x.note = t[5];
    return x;
  };

  FormModal form(app_.widgets(), app_.root(), app_.backend().eventLoop(), std::string(buying ? "Buy " : "Sell ") + label,
                 {portfolio_field, quantity, price, date, fee, note});
  // The live total: what it costs with the fee, or what it brings in less the fee.
  form.setSummary([=](const std::vector<std::string> & t) {
    const auto q = num(t[1]), p = num(t[2]);
    if (!q || !p) return std::string("Total -");
    const auto f = trimmed(t[4]).empty() ? std::optional<double>(0) : num(t[4]);
    const double fee_amount = f ? *f : 0;
    return "Total " + fixed(*q * *p + (buying ? fee_amount : -fee_amount), 2) + " " + quote_code + (fee_amount > 0 ? (buying ? " with the fee" : " less the fee") : "");
  });
  // What the shared check refuses (a sale of more than is held, above all) is said here, as the quantity is typed.
  form.setCheck([=](const std::vector<std::string> & t) -> std::string {
    const auto request = make(t);
    return request ? checkTrade(*snapshot, *request) : std::string();
  });
  app_.requestFrame();
  const int result = form.showModal();
  app_.requestFrame();
  if (result != 0) {
    say(buying ? "Nothing bought" : "Nothing sold");
    return;
  }
  const auto request = make(form.texts());
  if (!request) return;  // not possible: the form accepts only what makes one
  const WriteResult outcome = operations_.trade(*request);
  if (outcome.ok) last_traded_ = request->portfolio;
  report(outcome);
}
