#pragma once

// The codes of the datasets the built-in sources write (NodeKey.h: one to eleven capitals, digits, hyphens, periods or hashes). A code is permanent: what is
// kept under it keeps its meaning, so it is never changed, and a dataset whose meaning changes gets a new code.
inline constexpr const char * kNordnetDataset = "NORDNET";
// Morningstar's prices, as Nordnet passes them on: the indicator lists (currency pairs, commodities, indices) name their price source in every row
// (`priceSource`), and what says MORNINGSTAR is written here, not under Nordnet's own code, so that Morningstar's history from anywhere else
// is one series with it.
inline constexpr const char * kMorningstarDataset = "MORNINGSTAR";
inline constexpr const char * kYahooDataset = "YAHOO";
inline constexpr const char * kSuomenPankkiDataset = "SPFB";  // the Bank of Finland's publication of the Euribor rates
inline constexpr const char * kEcbDataset = "ECB";  // the European Central Bank's data portal
// Not a source: the dataset of what the user typed in herself, the transactions of a portfolio whose `ledger` says no other
// (portfolio/Portfolio.h). A later import of a broker's export gets a dataset of its own.
inline constexpr const char * kUserDataset = "USER";
// Not a provider's: the estimate of what the physical metals (a gold bar by the gram, a gold coin by the ounce, a platinum bar) are worth, made from
// their spot prices and the factors in data/physical (PhysicalSource). A dealer's real list is a dataset of its own and wins where there is one.
inline constexpr const char * kPhysicalDataset = "PHYSICAL";
// gold-api.com (api.gold-api.com): the spot prices of metals (and a few coins) in dollars, GoldApiSource.
inline constexpr const char * kGoldApiDataset = "GOLD-API";
// goldprice.dev (api.goldprice.dev): the spot prices of gold, silver and copper in 31 currencies, and their daily bars, GoldPriceSource.
inline constexpr const char * kGoldPriceDataset = "GOLDPRICE";
// The NAVs of the Sifter Fund's share classes, SifterSource.
inline constexpr const char * kSifterDataset = "SIFTER";
// Not a source's: the bars of the fixed basket that the regime vectors are made from (server/market/regime/Basket.h), which the market-data server
// collects on purpose and keeps in its BarStore alone: no node, listing or row of the Store is of it. The daily bars are adjusted for splits and dividends, the
// intraday ones are as the provider gives them. The key of an hourly bar of an ETF is the hour the bar STARTS in (the bar from 14:30 to 15:30 is hour 14):
// right only because every ETF of the basket has that same half hour's shift, so these keys are not to be set beside the hours of another dataset.
inline constexpr const char * kBasketDataset = "BASKET";
