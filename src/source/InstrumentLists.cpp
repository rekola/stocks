#include "source/InstrumentLists.h"

#include "model/Dates.h"
#include "model/Isin.h"
#include "source/DataDirectory.h"
#include "source/KnownMarkets.h"

#include <cellui/NumberParse.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <map>
#include <optional>

namespace {

// The fields of one CSV line: split at commas, a field may be in double quotes ("" is a quote inside one).
std::vector<std::string> fields(const std::string & line) {
  std::vector<std::string> out(1);
  bool quoted = false;
  for (size_t i = 0; i < line.size(); i++) {
    char c = line[i];
    if (quoted) {
      if (c == '"' && i + 1 < line.size() && line[i + 1] == '"') {
        out.back() += '"';
        i++;
      } else if (c == '"') {
        quoted = false;
      } else {
        out.back() += c;
      }
    } else if (c == '"') {
      quoted = true;
    } else if (c == ',') {
      out.emplace_back();
    } else {
      out.back() += c;
    }
  }
  return out;
}

std::string trimmed(std::string s) {
  auto space = [](char c) { return c == ' ' || c == '\t' || c == '\r'; };
  while (!s.empty() && space(s.back())) s.pop_back();
  size_t i = 0;
  while (i < s.size() && space(s[i])) i++;
  return s.substr(i);
}

bool parseKind(const std::string & s, InstrumentKind & kind) {
  static const std::pair<const char *, InstrumentKind> kinds[] = {
    {"company", InstrumentKind::Company}, {"currency", InstrumentKind::Currency},
    {"commodity", InstrumentKind::Commodity}, {"index", InstrumentKind::Index}, {"etf", InstrumentKind::Etf},
    {"certificate", InstrumentKind::Certificate}, {"fund", InstrumentKind::Fund}, {"crypto", InstrumentKind::Crypto}, {"other", InstrumentKind::Other}};
  for (const auto & [name, k] : kinds)
    if (s == name) {
      kind = k;
      return true;
    }
  return false;
}

// What the rows of all the files have said so far: a ticker is on one row, and an (ISIN, market) is.
struct Seen {
  std::map<std::string, std::string> tickers, listings;  // to where they were said
};

// A number written whole ("12.5", "1e9"), else none.
// An instant as the file writes it: 2026-12-04T15:29:58Z.
std::string isoTimestampOf(Timestamp t) {
  const int64_t days = t >= 0 ? t / 86400 : -((-t + 86399) / 86400);
  const int64_t rest = t - days * 86400;
  const Date d = civilFromUnixDays(days);
  char text[40];
  std::snprintf(text, sizeof text, "%04d-%02u-%02uT%02d:%02d:%02dZ", d.year, d.month, d.day, static_cast<int>(rest / 3600), static_cast<int>(rest % 3600 / 60),
                static_cast<int>(rest % 60));
  return text;
}

std::optional<double> parseNumber(const std::string & text) {
  if (text.empty()) return std::nullopt;
  // cellui::parseFloat, not strtod: the window toolkit sets the locale, and strtod would stop at the point in one with a decimal comma.
  double v = 0;
  const auto parsed = cellui::parseFloat(text.data(), text.data() + text.size(), v);
  if (parsed.ec != std::errc() || parsed.ptr != text.data() + text.size() || !std::isfinite(v)) return std::nullopt;
  return v;
}

bool loadFile(const std::filesystem::path & path, InstrumentList & out, Seen & seen, std::string & error) {
  std::ifstream in(path);
  if (!in) {
    error = path.string() + ": cannot be read";
    return false;
  }
  std::string line;
  int number = 0;
  while (std::getline(in, line)) {
    number++;
    line = trimmed(line);
    if (line.empty() || line[0] == '#') continue;
    const std::string where = path.string() + ":" + std::to_string(number) + ": ";
    std::vector<std::string> f = fields(line);
    if (f.size() == 10 && f[0] == "kind" && f[1] == "base") continue;  // the header
    if (f.size() != 10) {
      error = where + "expected 10 fields (kind,base,quote,name,yahoo,isin,mic,cap,price,time), found " + std::to_string(f.size());
      return false;
    }
    ListEntry e;
    for (std::string & s : f) s = trimmed(s);
    if (!parseKind(f[0], e.kind)) {
      error = where + "unknown kind '" + f[0] + "'";
      return false;
    }
    if (f[1].empty() || f[2].empty() || f[4].empty()) {
      error = where + "base, quote and yahoo cannot be empty";
      return false;
    }
    const char * market = marketNameOfMic(f[6]);
    if (!market) {
      error = where + "unknown market code '" + f[6] + "'";
      return false;
    }
    e.mic = f[6];
    e.market = market;
    e.base = f[1];
    e.quote = f[2];
    e.name = f[3];
    e.yahoo = f[4];
    e.isin = f[5];
    if (e.isin.empty() && e.kind != InstrumentKind::Currency) {
      error = where + "'" + e.base + "' has no ISIN (only a currency is without)";
      return false;
    }
    if (!e.isin.empty() && !isValidIsin(e.isin)) {
      error = where + "'" + e.isin + "' is not a valid ISIN";
      return false;
    }
    const auto cap = parseNumber(f[7]);
    if (!cap || *cap < 0) {
      error = where + "cap '" + f[7] + "' is not a number (0 or more)";
      return false;
    }
    e.cap = *cap;
    const auto price = parseNumber(f[8]);
    if (!price || *price <= 0) {
      error = where + "price '" + f[8] + "' is not a positive number";
      return false;
    }
    e.price = *price;
    // A real instant (2026-02-31 is not one), in UTC and written in full, after the first moment of 1970: a time that is not zero.
    const auto time = f[9].size() == 20 && f[9].back() == 'Z' ? instantOfIsoTimestamp(f[9]) : std::nullopt;
    if (!time || *time <= 0 || isoTimestampOf(*time) != f[9]) {
      error = where + "time '" + f[9] + "' is not a time (YYYY-MM-DDTHH:MM:SSZ, UTC)";
      return false;
    }
    e.time = *time;
    if (auto [it, inserted] = seen.tickers.emplace(e.yahoo, where); !inserted) {
      error = where + "ticker '" + e.yahoo + "' is on an earlier row too (" + it->second + ")";
      return false;
    }
    if (!e.isin.empty())
      if (auto [it, inserted] = seen.listings.emplace(e.isin + "|" + e.mic, where); !inserted) {
        error = where + e.isin + " is on market " + e.mic + " on an earlier row too (" + it->second + ")";
        return false;
      }
    out.push_back(std::move(e));
  }
  return true;
}

}  // namespace

InstrumentList loadInstrumentLists(const std::filesystem::path & directory, std::string & error) {
  std::error_code ec;
  if (!std::filesystem::is_directory(directory, ec)) {
    error = directory.string() + ": not a directory";
    return {};
  }
  std::vector<std::filesystem::path> files;
  for (const auto & entry : std::filesystem::directory_iterator(directory, ec))
    if (entry.is_regular_file() && entry.path().extension() == ".csv") files.push_back(entry.path());
  std::sort(files.begin(), files.end());
  InstrumentList all;
  Seen seen;
  for (const auto & file : files) {
    if (!loadFile(file, all, seen, error)) return {};
  }
  if (all.empty()) error = directory.string() + ": no instruments (*.csv)";
  return all;
}

InstrumentList onlyMarkets(const InstrumentList & list, const std::vector<std::string> & markets) {
  if (markets.empty()) return list;
  InstrumentList out;
  for (const ListEntry & e : list)
    if (std::find(markets.begin(), markets.end(), e.mic) != markets.end() || std::find(markets.begin(), markets.end(), e.market) != markets.end())
      out.push_back(e);
  return out;
}

std::filesystem::path findListsDirectory(const std::string & given) {
  if (!given.empty()) return given;
  return findDataDirectory("lists");
}

InstrumentList resolveList(const ListSpec & spec, std::string & error) {
  std::filesystem::path directory = findListsDirectory(spec.directory);
  if (directory.empty()) {
    error = "no instrument lists (data/lists); the lists option names a directory";
    return {};
  }
  InstrumentList list = loadInstrumentLists(directory, error);
  if (list.empty()) return {};
  list = onlyMarkets(list, spec.markets);
  if (list.empty()) error = "no instruments in the markets asked for";
  return list;
}

const char * currencyName(const std::string & symbol) {
  static const std::pair<const char *, const char *> names[] = {
    {"USD", "US dollar"}, {"EUR", "Euro"}, {"GBP", "British pound"}, {"JPY", "Japanese yen"}, {"CHF", "Swiss franc"},
    {"AUD", "Australian dollar"}, {"NZD", "New Zealand dollar"}, {"CAD", "Canadian dollar"},
    {"SEK", "Swedish krona"}, {"NOK", "Norwegian krone"}, {"DKK", "Danish krone"}, {"PLN", "Polish zloty"},
    {"CZK", "Czech koruna"}, {"HUF", "Hungarian forint"}, {"RON", "Romanian leu"}, {"TRY", "Turkish lira"},
    {"ZAR", "South African rand"}, {"MXN", "Mexican peso"}, {"BRL", "Brazilian real"}, {"INR", "Indian rupee"},
    {"CNY", "Chinese yuan"}, {"HKD", "Hong Kong dollar"}, {"SGD", "Singapore dollar"}, {"KRW", "South Korean won"},
    {"THB", "Thai baht"}, {"ILS", "Israeli shekel"}, {"AED", "UAE dirham"}, {"SAR", "Saudi riyal"},
    {"IDR", "Indonesian rupiah"}, {"PHP", "Philippine peso"}, {"MYR", "Malaysian ringgit"},
    {"TWD", "New Taiwan dollar"}, {"CLP", "Chilean peso"}, {"COP", "Colombian peso"}, {"ARS", "Argentine peso"},
    {"ISK", "Icelandic krona"}, {"BGN", "Bulgarian lev"}};
  for (const auto & [s, n] : names)
    if (symbol == s) return n;
  return "";
}

InstrumentId currencyNode(Batch & store, const std::string & symbol) {
  if (auto known = store.view().findInstrument(symbol)) return *known;
  const char * label = currencyName(symbol);
  return store.addInstrument(symbol, *label ? label : symbol, InstrumentKind::Currency);
}

InstrumentId addInstrumentUnlessSaid(Batch & store, const std::string & symbol, const std::string & name, InstrumentKind kind,
                                     const std::string & isin, const std::string & type) {
  std::string sayName = name, sayType = type;
  if (!isin.empty())
    if (auto known = store.view().findInstrumentByIsin(isin)) {
      if (!store.view().said(NodeRef(*known), predicate::name).empty()) sayName.clear();
      if (!store.view().said(NodeRef(*known), predicate::type).empty()) sayType.clear();
    }
  return store.addInstrument(symbol, sayName, kind, isin, sayType);
}

InstrumentId quoteNode(Batch & store, const std::string & code) {
  if (code != kPointsUnit && code != kPercentUnit) return currencyNode(store, code);
  if (auto known = store.view().findInstrument(code)) return *known;
  return store.addInstrument(code, code == kPointsUnit ? "Index points" : "Per cent", InstrumentKind::Unit);
}

InstrumentId currencyNode(Store & store, const std::string & symbol) {
  InstrumentId id;
  store.batch([&](Batch & b) { id = currencyNode(b, symbol); });
  return id;
}

InstrumentId quoteNode(Store & store, const std::string & code) {
  InstrumentId id;
  store.batch([&](Batch & b) { id = quoteNode(b, code); });
  return id;
}
