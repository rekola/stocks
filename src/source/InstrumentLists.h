#pragma once

#include "model/Store.h"

#include <filesystem>
#include <string>
#include <vector>

// One instrument of the list: what one unit of `base` costs in `quote`, on `market`, with the ticker the Yahoo adapter asks for it by. The list
// (data/lists/instruments.csv) is the instruments of the Yahoo adapter (Yahoo has no discovery): a file, not code. One row for each
// (ISIN, market): an instrument that trades on several markets has a row on each.
struct ListEntry {
  std::string market, base, quote, name, yahoo;
  InstrumentKind kind = InstrumentKind::Other;  // of the base
  std::string isin;  // of the base: what the instrument is (empty only for a currency, which is its code)
  std::string mic = kNoMarket;  // the market's ISO 10383 code (XXXX where the row has none: an index, a currency pair)
  double cap = 0;     // the market value, one number in one unit (the file says which): only an order; 0 where not known
  double price = 0;   // the last price in `quote`, and the instant it is the price of (UTC seconds): an old price, to start from
  Timestamp time = 0;  // (0 only in an entry made by hand, which has none)
};
using InstrumentList = std::vector<ListEntry>;

// Reads every *.csv in `directory`, in file name order, as one list. A line starting with # is a comment.
//   kind,base,quote,name,yahoo,isin,mic,cap,price,time     the header (optional)
//   company,NOKIA,EUR,Nokia Oyj,NOKIA.HE,FI0009000681,XHEL,41479998087,7.252,2026-12-04T15:29:58Z
// `mic` is on every row: the market's code (KnownMarkets names it; one that is not known is refused), XXXX for a currency pair or an index.
// A currency has no ISIN and is its code; anything else must have a valid one. An index is quoted in `pts`, index points. `kind` is company,
// currency, commodity, index, etf, certificate, fund, crypto or other; a field with a comma is in double quotes. `cap` is a number that is
// not negative (0: not known); `price` a number above zero; `time` the instant of the price, in UTC, written YYYY-MM-DDTHH:MM:SSZ (exactly that), after 1970-01-01. Refused, with the file and the
// line: a row with another number of fields, an unknown kind or market, a wrong ISIN, a ticker that is on an earlier row, the same
// (ISIN, market) twice (the same ISIN on two markets is right), a price that is not a positive number, a time that is not a time. Returns
// nothing, with `error` set, if the directory or a file is wrong. Nothing reads a file's time: the time is each row's own.
InstrumentList loadInstrumentLists(const std::filesystem::path & directory, std::string & error);

// The entries of `list` whose market is one of `markets`, each given by its code or its name (all of them if `markets` is empty), in the same order.
InstrumentList onlyMarkets(const InstrumentList & list, const std::vector<std::string> & markets);

// Where the lists are: `given` if it is not empty, else the data/lists of findDataDirectory. Empty if none is.
std::filesystem::path findListsDirectory(const std::string & given);

// The name of a currency that only appears as a quote ("" if unknown).
const char * currencyName(const std::string & symbol);

// The node for a currency's symbol: the one already in the store, whoever made it, else a new currency named as it is
// usually called. A provider that has a currency gets the node this way and does not describe it.
// Inside a batch it looks up what the batch has written, and outside one it is a batch of its own.
InstrumentId currencyNode(Batch &, const std::string & symbol);
InstrumentId currencyNode(Store &, const std::string & symbol);
// The instrument by its ISIN, saying its name and type only where none is said yet: for a source that is not the
// instrument's own, whose word must not replace another's each time it loads. (Without an ISIN the name is what the
// instrument is found by, so it is said as it is.)
InstrumentId addInstrumentUnlessSaid(Batch &, const std::string & symbol, const std::string & name, InstrumentKind, const std::string & isin,
                                     const std::string & type = {});
// What a price is in: a currency's node, or the unit node for `pts`, index points.
InstrumentId quoteNode(Batch &, const std::string & code);
InstrumentId quoteNode(Store &, const std::string & code);

// Which lists a source loads: a directory (empty for the default) and the markets to keep (empty for all of them).
struct ListSpec {
  std::string directory;
  std::vector<std::string> markets;
};

// The list `spec` names, read from disk. Empty, with `error` set, if there is none.
InstrumentList resolveList(const ListSpec & spec, std::string & error);
