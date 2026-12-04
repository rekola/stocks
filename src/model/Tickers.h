#pragma once

#include <cstddef>
#include <cstring>
#include <string>

// The universal ticker of an instrument: the one symbol it goes by on every market and in every dataset, as the metals and the coins have worldwide
// and the big indices have by custom. It is the program's own knowledge, kept here by ISIN (the key of the instrument), and no adapter says it: each
// adapter thinks its own symbol is universal (Yahoo's ^GSPC, Nordnet's GOLD, a market's NOKIA), and none can know. A thing with none (a share, zinc,
// a physical bar) is called by its key, the ISIN, or for a currency its code. Add one only where a ticker is the same everywhere; the ISIN must be a
// real one of source/KnownIsins.h (`kReal`), which the compiler checks there, as it does that no ticker or ISIN is here twice.
namespace known_ticker {

struct Entry {
  const char * isin;
  const char * ticker;
};

inline constexpr Entry kTickers[] = {
    {"XC0009655157", "XAU"},  {"XC0009653103", "XAG"},  {"XC0009665545", "XPT"},   {"XC0009665529", "XPD"},  {"XC0005705501", "XCU"},
    {"XTV15WLZJMF0", "BTC"},  {"XTD5RG2FHH04", "ETH"},  {"US12573F1084", "WTI"},   {"XC0009677409", "BRENT"},
    {"US78378X1072", "SPX"},  {"US6311011026", "NDX"},  {"DE0008469008", "DAX"},   {"FR0003500008", "CAC"},  {"EU0009658145", "SX5E"},
    {"GB0001383545", "UKX"},  {"JP9010C00002", "N225"}, {"HK0000004322", "HSI"},   {"XC0006013624", "AS51"}, {"XD0009982303", "DXY"}};

// The ticker of the instrument whose key is `key`, or "" where it has none.
inline std::string of(const std::string & key) {
  for (const Entry & e : kTickers)
    if (key == e.isin) return e.ticker;
  return {};
}

}  // namespace known_ticker
