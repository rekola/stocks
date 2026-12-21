#include "source/NordnetSource.h"

#include "model/Dates.h"
#include "model/Isin.h"
#include "source/InstrumentLists.h"
#include "source/KnownMarkets.h"
#include "source/NordnetNews.h"
#include "source/KnownIsins.h"
#include "source/LeftOut.h"
#include "source/NordnetHeaders.h"
#include "source/NordnetPrice.h"
#include "source/NordnetStream.h"

#include <algorithm>
#include <cmath>
#include <nlohmann/json.hpp>
#include <iterator>
#include <set>

#include <optional>

using nlohmann::json;

namespace {

// An instrument's id, said of the instrument itself.
constexpr const char * kInstrumentIdPredicate = "nordnet-instrument";

std::string text(const json & o, const char * key) {
  auto it = o.find(key);
  return it != o.end() && it->is_string() ? it->get<std::string>() : std::string();
}

int64_t integer(const json & o, const char * key) {
  auto it = o.find(key);
  return it != o.end() && it->is_number_integer() ? it->get<int64_t>() : 0;
}


// What a row says of the instrument itself, as triples: a table of where each is in the row and what it is called. The
// table is the registry of Nordnet's predicates; a field the row does not have is not said.
enum class Kind { Text, Integer, Real, Boolean, Day };
struct FactField {
  const char * section;
  const char * key;
  const char * predicate;
  Kind kind;
};
const FactField kFactFields[] = {
    // every instrument
    {"instrument_info", "issuer_name", "issuer", Kind::Text},
    {"instrument_info", "issuer_id", "issuer-id", Kind::Integer},
    {"instrument_info", "instrument_icon_url", predicate::iconUrl, Kind::Text},
    {"instrument_info", "is_tradable", "tradable", Kind::Boolean},
    {"instrument_info", "is_shortable", "shortable", Kind::Boolean},
    {"instrument_info", "instrument_pawn_percentage", "collateral-percent", Kind::Integer},
    {"statistical_info", "number_of_owners", "owners", Kind::Integer},  // Nordnet accounts that hold it
    // a stock: the figures and the calendar
    {"company_info", "market_cap", "market-cap", Kind::Real},
    {"company_info", "report_date", "report-day", Kind::Day},
    {"company_info", "report_type", "report-type", Kind::Text},
    {"company_info", "report_description", "report-description", Kind::Text},
    {"company_info", "excluding_date", "dividend-ex-day", Kind::Day},
    {"company_info", "dividend_date", "dividend-pay-day", Kind::Day},
    {"company_info", "dividend_amount", "dividend-amount", Kind::Real},
    {"company_info", "dividend_currency", "dividend-currency", Kind::Text},
    {"company_info", "general_meeting_date", "meeting-day", Kind::Day},
    {"key_ratios_info", "eps", "eps", Kind::Real},
    {"key_ratios_info", "pe", "pe", Kind::Real},
    {"key_ratios_info", "pb", "pb", Kind::Real},
    {"key_ratios_info", "ps", "ps", Kind::Real},
    {"key_ratios_info", "dividend_per_share", "dividend-per-share", Kind::Real},
    {"key_ratios_info", "dividend_yield", "dividend-yield", Kind::Real},
    // a fund or an ETF
    {"fund_info", "fund_admin_company", "admin-company", Kind::Text},
    {"fund_info", "fund_branding_company", "brand", Kind::Text},
    {"fund_info", "fund_category", "category", Kind::Text},
    {"fund_info", "fund_type", "fund-type", Kind::Text},
    {"fund_info", "fund_dividend_strategy", "dividend-strategy", Kind::Text},
    {"fund_info", "fund_trading_frequency", "trading-frequency", Kind::Text},
    {"fund_info", "fund_sfdr_article", "sfdr-article", Kind::Text},
    {"fund_info", "fund_risk_group", "risk-group", Kind::Text},
    {"fund_info", "fund_universe_country", "universe-country", Kind::Text},
    {"fund_info", "fund_universe_currency", "universe-currency", Kind::Text},
    {"fund_info", "fund_esg_score", "esg-score", Kind::Integer},
    {"fund_info", "fund_ms_rating", "morningstar-rating", Kind::Integer},
    {"fund_info", "fund_raw_risk", "risk-class", Kind::Integer},
    {"fund_info", "fund_raw_sfdr", "sfdr-class", Kind::Integer},
    {"fund_info", "fund_low_carbon", "low-carbon", Kind::Boolean},
    {"fund_info", "fund_nordnet_selection", "nordnet-selection", Kind::Boolean},
    {"fund_info", "fund_start_date", predicate::startDay, Kind::Day},
    {"fund_info", "fund_total_fee", "total-fee", Kind::Real},
    {"fund_info", "fund_calculated_fee", "calculated-fee", Kind::Real},
    {"fund_info", "fund_yearly_fee", "yearly-fee", Kind::Real},
    {"fund_info", "fund_total_market_value", predicate::netAssets, Kind::Real},
    {"fund_info", "fund_min_investment", "min-investment", Kind::Real},
    // a certificate or other exchange-traded product
    {"certificate_info", "static_leverage", "leverage", Kind::Integer},
    {"certificate_info", "static_high_risk", "high-risk", Kind::Boolean},
    {"etp_info", "direction", "direction", Kind::Text},
    {"etp_info", "market_view", "market-view", Kind::Text},
    {"etp_info", "management_fee", "management-fee", Kind::Real},
    {"etp_info", "first_trading_date", predicate::startDay, Kind::Day},
    {"etp_info", "underlying_instrument_id", "underlying-id", Kind::Integer},
    {"etp_info", "underlying_name", "underlying-name", Kind::Text},
};

std::vector<Attribute> attributesOf(const json & row) {
  std::vector<Attribute> out;
  for (const FactField & f : kFactFields) {
    auto section = row.find(f.section);
    if (section == row.end() || !section->is_object()) continue;
    auto it = section->find(f.key);
    if (it == section->end()) continue;
    TripleValue v;
    switch (f.kind) {
      case Kind::Text:
        if (it->is_string()) v = it->get<std::string>();
        break;
      case Kind::Integer:
        if (it->is_number_integer()) v = it->get<int64_t>();
        break;
      case Kind::Real:
        if (it->is_number()) v = it->get<double>();
        break;
      case Kind::Boolean:
        if (it->is_boolean()) v = it->get<bool>();
        break;
      case Kind::Day:
        if (it->is_number_integer() && it->get<int64_t>() > 0) v = dayNumberOfInstant(it->get<int64_t>() / 1000);
        break;
    }
    if (!std::holds_alternative<std::monostate>(v)) out.push_back({f.predicate, v});
  }
  return out;
}

// A price in the price block: {"price": 65.03, "decimals": 2}. A price of 0 is no price: a suspended instrument (order book paused)
// is listed with zeros, and a 0 is not a quote to show or a bar to keep.
std::optional<double> price(const json & block, const char * key) {
  auto it = block.find(key);
  if (it == block.end() || !it->is_object()) return std::nullopt;
  auto p = it->find("price");
  if (p == it->end() || !p->is_number() || p->get<double>() == 0.0) return std::nullopt;
  return p->get<double>();
}



}  // namespace

namespace {

// The ISIN of a row of Nordnet's indicator lists that gives none: by its symbol, from the ones the program knows (source/KnownIsins.h). A name
// that is not in this table is not a thing the program knows: empty. Naming the constants is what makes a missing one a compile error.
std::string missingIsin(const std::string & symbol) {
  static const std::pair<const char *, const char *> table[] = {
      {"ZINC", known_isin::kZinc}, {"LEAD", known_isin::kLead}, {"BRIC50D", known_isin::kBricIndia}};
  for (const auto & [name, isin] : table)
    if (symbol == name) return isin;
  return {};
}

// The price block of a row, as the stream gives one of a message (what `writeIndicatorPrice` writes).
nordnet::IndicatorPrice priceOf(const NordnetIndicator & r) {
  nordnet::IndicatorPrice p;
  p.orderBookId = r.orderBookId;
  p.priceSource = r.priceSource;
  p.hasQuote = r.hasQuote;
  p.quote = r.quote;
  p.hasBar = r.hasBar;
  p.bar = r.bar;
  p.ranges = r.ranges;
  return p;
}

}  // namespace

std::vector<NordnetSource::List> NordnetSource::defaultLists() {
  using Shape = List::Shape;
  const std::string indicators = "https://api.prod.nntech.io/instrument-screening/v1/indicator/web/list/";
  const std::string base = "https://www.nordnet.fi/api/2/instrument_search/query/";
  const std::string sorted = "sort_order=asc&sort_attribute=symbol";  // a key that does not move between pages
  // The indicator lists first: each is one small answer, and what they hold (the gold spot price that the physical gold is estimated from, the
  // currency pairs that value it in euros) should not wait for the minutes the big lists take. Commodities before the pairs, the pairs
  // before the indices. The national currency lists (pairs of each country's own currency) come after the global one. None is asked with
  // a sparkline: its rows carry percentages of development with no times, which are not bars.
  return {{"commodities", indicators + "COMMODITIES", 0, std::chrono::milliseconds(0), Shape::Indicators, "Commodities"},
          {"currencies", indicators + "CURRENCY_GLOBAL", 0, std::chrono::milliseconds(0), Shape::Indicators, "Currencies"},
          {"currencies-no", indicators + "NO_CURRENCY", 0, std::chrono::milliseconds(0), Shape::Indicators, "Currencies"},
          {"currencies-se", indicators + "SE_CURRENCY", 0, std::chrono::milliseconds(0), Shape::Indicators, "Currencies"},
          {"currencies-fi", indicators + "FI_CURRENCY", 0, std::chrono::milliseconds(0), Shape::Indicators, "Currencies"},
          {"currencies-dk", indicators + "DK_CURRENCY", 0, std::chrono::milliseconds(0), Shape::Indicators, "Currencies"},
          {"currencies-de", indicators + "DE_CURRENCY", 0, std::chrono::milliseconds(0), Shape::Indicators, "Currencies"},
          {"indices", indicators + "WORLDMAP", 0, std::chrono::milliseconds(0), Shape::Indicators, "Indices"},
          // The national index lists: the headline indices of the world map and the others of each country. Each is a channel of the stream too
          // (NordnetBooks.h names the lists once, and a test checks that every one it streams is read here).
          {"indices-fi", indicators + "FI_INDEX", 0, std::chrono::milliseconds(0), Shape::Indicators, "Indices"},
          {"indices-se", indicators + "SE_INDEX", 0, std::chrono::milliseconds(0), Shape::Indicators, "Indices"},
          {"indices-no", indicators + "NO_INDEX", 0, std::chrono::milliseconds(0), Shape::Indicators, "Indices"},
          {"indices-dk", indicators + "DK_INDEX", 0, std::chrono::milliseconds(0), Shape::Indicators, "Indices"},
          {"indices-de", indicators + "DE_INDEX", 0, std::chrono::milliseconds(0), Shape::Indicators, "Indices"},
          {"etflist", base + "etflist?" + sorted, 500},
          {"certificatelist", base + "certificatelist?apply_filters=instrument_type%3DPTC&" + sorted, 1000},
          // Priced once a day (a NAV), at a time that differs by provider and is not known: so, hourly.
          {"fundlist", base + "fundlist?" + sorted, 1000, std::chrono::hours(1)},
          {"stocklist", base + "stocklist?" + sorted, 1000},  // about 12,000 rows: a dozen pages
          // The newswires Nordnet shows by default for the Nordic markets; 50 an answer, the newest first. Last: an item is about the
          // instruments the lists above have found.
          {"news", "https://api.prod.nntech.io/news/v1/news/preview/main?includeInstruments=true&limit=50&agencies=GLOBAL_NEWSWIRE%2CFINWIRE_FUNDS%2CINDERES",
           50, std::chrono::milliseconds(0), Shape::News, ""}};
}

const char * NordnetSource::knownMarketName(int id) {
  const KnownMarket * m = knownMarketByNordnetId(id);
  return m ? m->name : nullptr;
}

const char * NordnetSource::knownMarketMic(int id) {
  const KnownMarket * m = knownMarketByNordnetId(id);
  return m ? m->mic : nullptr;
}

bool NordnetSource::parsePage(const std::string & body, Page & page, std::string & error) {
  json doc = json::parse(body, nullptr, /*allow_exceptions=*/false);
  if (doc.is_discarded() || !doc.is_object() || !doc.contains("results") || !doc["results"].is_array()) {
    error = doc.is_object() && doc.contains("message") && doc["message"].is_string() ? doc["message"].get<std::string>()
                                                                                       : "not an instrument list";
    return false;
  }
  page.total = static_cast<int>(integer(doc, "total_hits"));
  page.rows = static_cast<int>(doc["results"].size());
  for (const json & row : doc["results"]) {
    NordnetListing l;
    if (row.is_object() && row.contains("instrument_info") && row["instrument_info"].is_object()) {
      const json & i = row["instrument_info"];
      l.instrumentId = integer(i, "instrument_id");
      l.symbol = text(i, "symbol");
      l.name = text(i, "long_name").empty() ? text(i, "name") : text(i, "long_name");
      l.isin = text(i, "isin");
      l.currency = text(i, "currency");
      l.type = text(i, "instrument_type");
      l.issuer = text(i, "issuer_name");
      l.clearingPlace = text(i, "clearing_place");
    }
    if (row.is_object() && row.contains("market_info") && row["market_info"].is_object()) {
      const json & m = row["market_info"];
      l.marketId = static_cast<int>(integer(m, "market_id"));
      l.marketSubId = static_cast<int>(integer(m, "market_sub_id"));
      l.identifier = text(m, "identifier");
    }
    if (row.is_object() && row.contains("nnx_info") && row["nnx_info"].is_object()) {
      l.slug = text(row["nnx_info"], "display_slug");
      l.bookId = text(row["nnx_info"], "market_data_order_book_id");
      l.nnxId = text(row["nnx_info"], "nnx_instrument_id");
    }
    if (row.is_object() && row.contains("price_info") && row["price_info"].is_object()) {
      const json & p = row["price_info"];
      auto open = price(p, "open"), high = price(p, "high"), low = price(p, "low"), last = price(p, "last");
      // A halted instrument has no last price today: its final price is the previous close, which Nordnet shows too (and no change
      // with it: with no open, high and low there is no bar for today).
      if (!last) last = price(p, "close");
      const int64_t tick = integer(p, "tick_timestamp") / 1000;  // the answer is in milliseconds; seconds from here on
      // A fund has only its NAV: the bar's close, which is also the last price while the slot is still in progress (the
      // NAV of the day is dated by its tick). Its open, high and low are undefined, and so is a volume the answer lacks.
      const bool fund = kindOfType(l.type) == InstrumentKind::Fund;
      if (fund && last) open = high = low = std::nullopt;
      if (last && tick > 0) {
        l.hasQuote = true;
        l.quote.last = *last;
        l.quote.bid = price(p, "bid").value_or(kUndefined);
        l.quote.ask = price(p, "ask").value_or(kUndefined);
        l.quote.time = tick;
      }
      if ((fund || (open && high && low)) && last && tick > 0) {
        auto volume = p.find("turnover_volume");  // written to the bar when the answer has it; volume weights the bars
        l.hasBar = true;
        // Keyed by the trading date, not by the instant: the date of the last tick in UTC (a market east of UTC+9 around
        // its open would need its own time zone).
        l.bar = {dayNumberOfInstant(tick), open.value_or(kUndefined), high.value_or(kUndefined), low.value_or(kUndefined), last.value_or(kUndefined),
                 volume != p.end() && volume->is_number() ? volume->get<double>() : kUndefined};
        // The high and the low of today's session are the day's (a fund has none: they were cleared above, so its bar is a close only).
        if (high && low) {
          l.ranges.high[static_cast<size_t>(Period::Day)] = *high;
          l.ranges.low[static_cast<size_t>(Period::Day)] = *low;
        }
      }
    }
    if (row.is_object() && row.contains("historical_returns_info") && row["historical_returns_info"].is_object()) {
      const json & h = row["historical_returns_info"];
      // In the order of `Period`, which has no year-to-date. `yield_max` is since the start, whatever its age, so it is not the ten years: a
      // listing younger than ten years has no `yield_10y`.
      static constexpr const char * keys[] = {"yield_1d", "yield_1w", "yield_1m", "yield_3m", "yield_1y", "yield_3y", "yield_10y"};
      static_assert(std::size(keys) == kChangeCount);
      for (size_t i = 0; i < kChangeCount; i++)
        if (auto it = h.find(keys[i]); it != h.end() && it->is_number()) l.changes.pct[i] = it->get<double>();
    }
    if (row.is_object() && row.contains("exchange_info") && row["exchange_info"].is_object())
      l.country = text(row["exchange_info"], "exchange_country");
    if (row.is_object()) l.attributes = attributesOf(row);
    // A fund says its net assets and not its number of units, but its row has its NAV too: the units are the net assets over that, kept, so that the net
    // assets can follow the NAV between the times the list says them again.
    if (l.hasQuote && l.quote.last > 0 && kindOfType(l.type) == InstrumentKind::Fund)
      for (const Attribute & a : l.attributes)
        if (a.predicate == predicate::netAssets)
          if (const auto assets = asReal(a.value); assets && *assets > 0) {
            l.attributes.push_back({predicate::sharesOutstanding, static_cast<int64_t>(std::llround(*assets / l.quote.last))});
            break;
          }
    if (l.instrumentId == 0 || l.symbol.empty() || l.isin.empty() || l.currency.empty() || l.marketId == 0) {
      page.skipped++;
      continue;
    }
    page.listings.push_back(std::move(l));
  }
  return true;
}

bool NordnetSource::parseIndicators(const std::string & body, std::vector<NordnetIndicator> & rows, std::string & error) {
  json doc = json::parse(body, nullptr, /*allow_exceptions=*/false);
  if (doc.is_discarded() || !doc.is_array()) {
    error = "not an indicator list";
    return false;
  }
  for (const json & row : doc) {
    if (!row.is_object()) continue;
    NordnetIndicator r;
    r.instrumentId = text(row, "instrumentId");
    r.isin = text(row, "isin");
    r.name = text(row, "name");
    r.orderBookId = text(row, "orderBookId");
    r.symbol = text(row, "symbol");
    r.type = text(row, "type");
    r.country = text(row, "countryCode");
    if (r.symbol.empty() || r.orderBookId.empty() || r.type.empty()) continue;
    if (auto p = row.find("price"); p != row.end()) {
      // The same block, read in the same way, as the stream of the list gives for a message (NordnetPrice.h).
      if (const auto price = nordnet::parseIndicatorPrice(*p)) {
        r.priceSource = price->priceSource;
        r.hasQuote = price->hasQuote;
        r.quote = price->quote;
        r.hasBar = price->hasBar;
        r.bar = price->bar;
        r.ranges = price->ranges;
      }
    }
    rows.push_back(std::move(r));
  }
  return true;
}

size_t NordnetSource::loadIndicators(const List & list, Store & store, Http & http, SourceListener & listener, bool & stop) {
  HttpResult r = http.get(list.url, nordnet::marketDataHeaders(list.url));
  if (!r.ok()) {
    const bool refused = r.status == 429 || r.status == 403;
    listener.message("nordnet: " + list.name + ": " +
                     (r.status == 0 ? (r.error.empty() ? std::string("no answer") : r.error) : "HTTP " + std::to_string(r.status)) +
                     (refused ? ", stopping" : ""));
    stop = refused;
    return 0;
  }
  std::vector<NordnetIndicator> rows;
  std::string error;
  if (!parseIndicators(r.body, rows, error)) {
    listener.message("nordnet: " + list.name + ": " + error);
    return 0;
  }
  // A currency pair is kept once: the lists of the countries repeat each other's pairs, and the one that came first has it.
  std::set<std::string> pairs;
  for (const NordnetIndicator & i : indicators_)
    if (i.type == "CURRENCY") pairs.insert(i.name);
  std::vector<NordnetIndicator> repeats;  // the pairs another list has: not kept, but on this list's channel of the stream all the same
  std::erase_if(rows, [&](const NordnetIndicator & row) {
    const bool repeat = row.type == "CURRENCY" && !pairs.insert(row.name).second;
    if (repeat) repeats.push_back(row);
    return repeat;
  });
  size_t written = 0;
  LeftOut leftOut;
  std::vector<size_t> refused;  // the rows left out, which the source does not keep
  // The whole list is one publication.
  store.batch([&](Batch & b) {
    b.addDataset(kNordnetDataset, "Nordnet");
    b.addDataset(kMorningstarDataset, "Morningstar");
    // Indices, currency pairs and commodity prices of these lists are on no
    // market.
    const MarketId market = b.addMarket(kNoMarket, marketNameOfMic(kNoMarket));
    for (size_t i = 0; i < rows.size(); i++) {
      NordnetIndicator & row = rows[i];
      row.list = list.name;
      InstrumentId base, quote;
      std::string label = row.name;  // what the listing shows: a commodity's is in English, with the unit of its price
      if (row.type == "CURRENCY") {
        // A pair is an edge between two currencies: the name is "EUR/USD".
        const size_t slash = row.name.find('/');
        if (slash == std::string::npos) continue;
        base = currencyNode(b, row.name.substr(0, slash));
        quote = currencyNode(b, row.name.substr(slash + 1));
      } else {
        // An index or a commodity is its ISIN; where Nordnet has none, one of the adapter's (Zinc, Lead, ...: source/KnownIsins.h), and a row
        // that has none there is left out and said.
        const std::string isin = row.isin.empty() ? missingIsin(row.symbol) : known_isin::canonical(row.isin.c_str());
        if (isin.empty()) {
          leftOut.add(row.symbol);
          refused.push_back(i);
          continue;
        }
        if (row.type == "COMMODITY") label = known_isin::label(isin.c_str(), row.name);
        std::vector<Attribute> identifying = {{predicate::isin, isin}};
        const InstrumentKind kind = row.type == "INDEX" ? InstrumentKind::Index
                                    : row.type == "COMMODITY" ? InstrumentKind::Commodity
                                                              : InstrumentKind::Other;
        std::vector<Attribute> rest = {{predicate::name, row.name}, {predicate::type, row.type},
                                       {kInstrumentIdPredicate, row.instrumentId}};
        if (kind != InstrumentKind::Other) rest.push_back({predicate::kind, kindName(kind)});
        base = b.resolveInstrument(identifying, rest);
        // An index is in points. The answer gives a commodity no currency; the owner's table has them all in dollars.
        quote = row.type == "INDEX" ? quoteNode(b, kPointsUnit) : currencyNode(b, "USD");
      }
      // An ISIN with a wrong check digit, or a code that does not fit, names nothing: the row is left out, not the list.
      if (!base.valid() || !quote.valid() || !market.valid()) {
        leftOut.add(!row.isin.empty() ? row.isin : !row.symbol.empty() ? row.symbol : row.name);
        refused.push_back(i);
        continue;
      }
      if (row.type != "CURRENCY") b.setAttribute(base, {predicate::country, row.country});  // of an index
      if (row.hasBar) {
        // Whose price it is and what it writes: one function for the poll and the stream (NordnetPrice.h), and the edge it made, which the stream of the list
        // writes the messages of this order book to.
        if (const auto edge = nordnet::writeIndicatorPrice(b, base, quote, market, priceOf(row))) {
          b.setListing({*edge, row.symbol, "", row.orderBookId, row.type, label});
          row.written = true;
          row.edge = *edge;
        }
      }
      written++;
    }
  });
  for (auto i = refused.rbegin(); i != refused.rend(); ++i) rows.erase(rows.begin() + static_cast<std::ptrdiff_t>(*i));
  leftOut.say(listener, "nordnet: " + list.name + ": ");
  // What the list's channel of the stream carries: the books of its rows, and of the pairs it repeats from another list (its edge is the one that list's row made).
  std::vector<nordnet::Books::Member> members;
  for (const NordnetIndicator & row : rows)
    if (row.written) members.push_back({row.orderBookId, row.edge});
  const auto edgeOfPair = [&](const std::string & name) -> std::optional<EdgeKey> {
    for (const std::vector<NordnetIndicator> * from : {&rows, &indicators_})
      for (const NordnetIndicator & i : *from)
        if (i.written && i.type == "CURRENCY" && i.name == name) return i.edge;
    return std::nullopt;
  };
  for (const NordnetIndicator & row : repeats)
    if (const auto edge = edgeOfPair(row.name)) members.push_back({row.orderBookId, *edge});
  books_->setList(nordnet::listNameOfUrl(list.url), members);
  indicators_.insert(indicators_.end(), rows.begin(), rows.end());
  if (written) listener.changed();
  return written;
}

std::shared_ptr<load::StreamAdapter> NordnetSource::streamAdapter(Store & store) { return std::make_shared<nordnet::NordnetStream>(store, books_); }

size_t NordnetSource::loadNews(const List & list, Store & store, Http & http, SourceListener & listener, bool & stop, bool first) {
  size_t stored = 0;
  const int pages = first ? 2 : 1;  // the first time a few hours back, then what is new since the last load
  const DatasetId dataset = store.addDataset(kNordnetDataset, "Nordnet");
  for (int page = 0; page < pages; page++) {
    if (listener.cancelled()) return stored;
    const std::string url = list.url + "&offset=" + std::to_string(page * list.pageSize);
    HttpResult r = http.get(url, nordnet::marketDataHeaders(url));
    if (!r.ok()) {
      const bool refused = r.status == 429 || r.status == 403;
      listener.message("nordnet: " + list.name + ": " +
                       (r.status == 0 ? (r.error.empty() ? std::string("no answer") : r.error) : "HTTP " + std::to_string(r.status)) +
                       (refused ? ", stopping" : ""));
      stop = refused;
      return stored;
    }
    std::vector<nordnet::NewsEntry> entries;
    std::string error;
    if (!nordnet::parseNews(r.body, entries, error)) {
      listener.message("nordnet: " + list.name + ": " + error);
      return stored;
    }
    auto snapshot = store.snapshot();
    std::vector<NewsItem> items;
    for (const nordnet::NewsEntry & e : entries) items.push_back(nordnet::toNews(e, *snapshot));
    const size_t before = store.snapshot()->newsCount();
    store.appendNews(dataset, items);
    stored += store.snapshot()->newsCount() - before;  // what was new: an item said before is left as it was
    if (entries.size() < static_cast<size_t>(list.pageSize)) break;  // the last page
    if (page + 1 < pages && pause_.count() > 0 && !listener.pause(pause_)) return stored;
  }
  if (stored) listener.changed();
  return stored;
}

NordnetSource::ListResult NordnetSource::loadList(const List & list, Store & store, Http & http, SourceListener & listener) {
  ListResult res;
  const bool firstLoad = loaded_.find(list.name) == loaded_.end();  // never loaded in this session
  loaded_[list.name] = std::chrono::steady_clock::now();
  std::erase_if(listings_, [&](const NordnetListing & l) { return l.list == list.name; });
  std::erase_if(indicators_, [&](const NordnetIndicator & i) { return i.list == list.name; });
  if (list.shape == List::Shape::News) {
    if (listener.cancelled()) return {0, 0, false, true};
    res.found = loadNews(list, store, http, listener, res.stop, firstLoad);
    return res;
  }
  if (list.shape == List::Shape::Indicators) {
    if (listener.cancelled()) return {0, 0, false, true};
    res.found = loadIndicators(list, store, http, listener, res.stop);
    return res;
  }
  size_t found = 0, offset = 0;
  LeftOut leftOut;  // said once, when the list is done
  for (int request = 0; request < 10000; request++) {  // a bound, in case total_hits is wrong
    if (listener.cancelled()) {
      res.found = found;
      res.cancelled = true;
      return res;
    }
    std::string url = list.url + "&limit=" + std::to_string(list.pageSize);
    if (offset) url += "&offset=" + std::to_string(offset);
    HttpResult r = http.get(url, nordnet::searchHeaders(url));
    if (!r.ok()) {
      const bool refused = r.status == 429 || r.status == 403;
      listener.message("nordnet: " + list.name + ": " +
                       (r.status == 0 ? (r.error.empty() ? std::string("no answer") : r.error) : "HTTP " + std::to_string(r.status)) +
                       (refused ? ", stopping" : ""));
      res.stop = refused;  // a refusal is for all the lists; another failure only ends this one
      break;
    }
    Page page;
    std::string error;
    if (!parsePage(r.body, page, error)) {
      listener.message("nordnet: " + list.name + ": " + error);
      break;
    }
    res.skipped += page.skipped;

    // To the store as each page arrives, not all at the end.
    std::set<int> ids; // the markets with no MIC; read before the rows go, as
                       // what remove_if leaves at the end is unspecified
    for (const NordnetListing &l : page.listings)
      if (!knownMarketMic(l.marketId))
        ids.insert(l.marketId);
    if (!ids.empty()) {
      std::string text;
      for (int id : ids)
        text += (text.empty() ? "" : ", ") + std::to_string(id);
      const size_t before = page.listings.size();
      std::erase_if(page.listings, [](const NordnetListing &l) {
        return !knownMarketMic(l.marketId);
      });
      res.skipped += static_cast<int>(before - page.listings.size());
      listener.message(
          "nordnet: " + list.name +
          ": rows on markets with no known MIC left out (Nordnet market " +
          text + ")");
    }
    // One page is one publication.
    std::vector<size_t> refused;  // the rows left out, which the source does not keep
    store.batch([&](Batch & b) {
      const DatasetId dataset = b.addDataset(kNordnetDataset, "Nordnet");
      for (size_t i = 0; i < page.listings.size(); i++) {
        NordnetListing & l = page.listings[i];
        l.list = list.name;
        // A market is its MIC; a listing on one Nordnet's id of which is not
        // known is left out, as data with no market is refused.
        const char *mic = knownMarketMic(l.marketId);
        const char *marketName = knownMarketName(l.marketId);
        const MarketId market =
            b.addMarket(mic, marketName ? marketName : "");
        // Nothing of an instrument, a quote or a market that cannot be named is written, and the row is left out: an edge with
        // a part that is none would discard the whole page.
        const InstrumentId quote = market.valid() ? currencyNode(b, l.currency) : InstrumentId{};
        if (!quote.valid()) {
          leftOut.add(!l.isin.empty() ? l.isin : !l.symbol.empty() ? l.symbol : l.name);
          refused.push_back(i);
          continue;
        }
        b.setAttribute(market, {predicate::country, l.country});
        // Nordnet says the name and type of an instrument from its home listing (the market of the ISIN's country); a
      // listing elsewhere says them only where none are said yet, so two listings do not take turns at it.
      const std::string country = b.view().said(NodeRef(market), predicate::country);
      const bool home = !country.empty() && l.isin.compare(0, 2, country) == 0;
      const InstrumentId base = home ? b.addInstrument("", l.name, kindOfType(l.type), l.isin, l.type)
                                     : addInstrumentUnlessSaid(b, "", l.name, kindOfType(l.type), l.isin, l.type);
        if (!base.valid()) {
          leftOut.add(!l.isin.empty() ? l.isin : !l.symbol.empty() ? l.symbol : l.name);
          refused.push_back(i);
          continue;
        }
        // What Nordnet says of the instrument itself: thin edges, of the types it has.
        b.setAttributes(base, l.attributes);
        if (!l.nnxId.empty()) b.setAttribute(base, {nordnet::kInstrumentId, l.nnxId});  // what the news refers to it by
        // Today's quote makes the edge; a listing with none stays a node nothing selects.
        if (l.hasBar) {
          const EdgeKey edge{base, quote, market, dataset};
          if (l.hasQuote) b.setQuote(edge, l.quote);  // the realtime price is a quote and no bar: the bars are the history's
          b.setChanges(edge, l.changes);
          b.setRanges(edge, l.ranges);
          // What the market says of it: what it calls it, its own id for it and the order book its history is asked for by.
          b.setListing({edge, l.symbol, l.identifier, l.bookId, l.type, l.name});
        }
      }
    });
    for (auto i = refused.rbegin(); i != refused.rend(); ++i) page.listings.erase(page.listings.begin() + static_cast<std::ptrdiff_t>(*i));
    found += page.listings.size();
    listings_.insert(listings_.end(), page.listings.begin(), page.listings.end());
    if (!page.listings.empty()) listener.changed();

    offset += static_cast<size_t>(page.rows);
    if (page.rows == 0 || offset >= static_cast<size_t>(page.total)) break;
    if (pause_.count() > 0 && !listener.pause(pause_)) {
      res.found = found;
      res.cancelled = true;
      return res;
    }
  }
  leftOut.say(listener, "nordnet: " + list.name + ": ");
  res.found = found;
  return res;
}

void NordnetSource::load(Store & store, Http & http, SourceListener & listener) {
  std::string counts;  // "etflist 2304, certificatelist 1097": the lists loaded now
  int skipped = 0;
  for (const List & list : lists_) {
    const auto last = loaded_.find(list.name);
    if (last != loaded_.end() && std::chrono::steady_clock::now() - last->second < list.interval) continue;  // not due: what it gave stays
    const ListResult res = loadList(list, store, http, listener);
    if (res.cancelled) return;
    skipped += res.skipped;
    if (res.found) counts += (counts.empty() ? "" : ", ") + list.name + " " + std::to_string(res.found);
    if (res.stop) break;  // a refusal is for all the lists; another failure only ends one
    if (pause_.count() > 0 && !listener.pause(pause_)) return;
  }
  if (!counts.empty())
    listener.message("nordnet: " + std::to_string(listings_.size() + indicators_.size()) + " listings (" + counts + ")" +
                     (skipped ? ", " + std::to_string(skipped) + " rows left out" : std::string()));
}

std::vector<SourcePoll> NordnetSource::polls() const {
  std::vector<SourcePoll> out;
  for (const List & list : lists_) out.push_back({list.name, list.interval.count() > 0 ? list.interval : refresh_});
  return out;
}

PollResult NordnetSource::poll(const std::string & name, Store & store, Http & http, SourceListener & listener) {
  const auto list = std::find_if(lists_.begin(), lists_.end(), [&](const List & l) { return l.name == name; });
  if (list == lists_.end()) return PollResult::Done;
  const ListResult res = loadList(*list, store, http, listener);
  if (res.cancelled) return PollResult::Done;
  if (res.found || res.skipped)
    listener.message("nordnet: " + list->name + " " + std::to_string(res.found) + (res.skipped ? " (" + std::to_string(res.skipped) + " rows left out)" : std::string()));
  return res.stop ? PollResult::Refused : PollResult::Done;
}

InstrumentKind NordnetSource::kindOfType(const std::string & type) {
  if (type == "UETF" || type == "KETF") return InstrumentKind::Etf;
  if (type == "PTC") return InstrumentKind::Certificate;
  // Shares: ordinary, preference, multilateral-facility and over-the-counter listings.
  if (type == "ESH" || type == "PESH" || type == "ESHMTF" || type == "ESHOTC") return InstrumentKind::Company;
  if (type == "FUCITS" || type == "FOTH") return InstrumentKind::Fund;
  return InstrumentKind::Other;
}
