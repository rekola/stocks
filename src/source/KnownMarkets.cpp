#include "source/KnownMarkets.h"

namespace {

// The markets met so far on the stock and ETF lists, and those the instrument lists add; the codes are what the providers' own pages say.
constexpr KnownMarket kMarkets[] = {
    {4, "Xetra", "XETR"},
    {11, "Nasdaq Stockholm", "XSTO"},
    {13, "Nordic Growth Market", "XNGM"},
    {14, "Nasdaq Copenhagen", "XCSE"},
    {15, "Oslo Børs", "XOSL"},
    {17, "New York Stock Exchange", "XNYS"},
    {18, "NYSE American", "XASE"},
    {19, "Nasdaq", "XNAS"},
    {21, "OTC Markets", "XOTC"},
    {24, "Nasdaq Helsinki", "XHEL"},
    {25, "Toronto Stock Exchange", "XTSE"},
    {26, "TSX Venture Exchange", "XTSX"},
    {49, "Euronext Growth Oslo", "MERK"},
    {52, "Spotlight Stock Market", "XSAT"},
    {53, "First North Sweden", "FNSE"},
    {54, "First North Finland", "FNFI"},
    {55, "First North Denmark", "FNDK"},
    {61, "Nordic MTF", "NMTF"},
    {67, "Spotlight Stock Market DK", "SPDK"},
    {68, "Spotlight Stock Market NO", "SPNO"},
    {70, "London Stock Exchange", "XLON"},
    {72, "Euronext Paris", "XPAR"},
    {73, "Euronext Lisbon", "XLIS"},
    {74, "Euronext Amsterdam", "XAMS"},
    {75, "Euronext Brussels", "XBRU"},
    {76, "Euronext Dublin", "XDUB"},
    {77, "Euronext Milan", "XMIL"},
    {81, "Vienna Stock Exchange", "XWBO"},
    {82, "Madrid Stock Exchange", "XMAD"},
    {83, "SIX Swiss Exchange", "XSWX"},
    // The markets of the Yahoo adapter's list (data/lists/instruments.csv) that the other providers do not name: the main exchange of each country.
    {0, "Nasdaq Iceland", "XICE"},
    {0, "Athens Exchange", "XATH"},
    {0, "Warsaw Stock Exchange", "XWAR"},
    {0, "Budapest Stock Exchange", "XBUD"},
    {0, "Prague Stock Exchange", "XPRA"},
    {0, "Tel Aviv Stock Exchange", "XTAE"},
    {0, "Borsa Istanbul", "XIST"},
    {0, "Tokyo Stock Exchange", "XTKS"},
    {0, "Hong Kong Stock Exchange", "XHKG"},
    {0, "Australian Securities Exchange", "XASX"},
    {0, "New Zealand Exchange", "XNZE"},
    {0, "Singapore Exchange", "XSES"},
    {0, "Korea Exchange", "XKRX"},
    {0, "Korea Exchange (KOSDAQ)", "XKOS"},
    {0, "Taiwan Stock Exchange", "XTAI"},
    {0, "Taipei Exchange", "ROCO"},
    {0, "Shanghai Stock Exchange", "XSHG"},
    {0, "Shenzhen Stock Exchange", "XSHE"},
    {0, "National Stock Exchange of India", "XNSE"},
    {0, "BSE (Bombay)", "XBOM"},
    {0, "B3 (Sao Paulo)", "BVMF"},
    {0, "Mexican Stock Exchange", "XMEX"},
    {0, "Buenos Aires Stock Exchange", "XBUE"},
    {0, "Johannesburg Stock Exchange", "XJSE"},
    {0, "Saudi Exchange", "XSAU"},
    {0, "Bursa Malaysia", "XKLS"},
    {0, "Indonesia Stock Exchange", "XIDX"},
    {0, "Stock Exchange of Thailand", "XBKK"},
    {0, "NYSE Arca", "ARCX"},
    // From the ISO 10383 database, for the venues a listing is found on beyond the main exchange of a country. The German regional floors, the
    // multilateral venues and the over-the-counter tiers each report a price of their own for a share another market lists.
    {0, "Boerse Stuttgart", "XSTU"},
    {0, "Frankfurt Stock Exchange", "XFRA"},
    {0, "Boerse Muenchen", "XMUN"},
    {0, "Boerse Duesseldorf", "XDUS"},
    {0, "Hanseatische Wertpapierboerse Hamburg", "XHAM"},
    {0, "Boerse Hannover", "XHAN"},
    {0, "Luxembourg Stock Exchange", "XLUX"},
    {0, "Texas Stock Exchange", "TXSE"},
    {0, "Cboe Europe CXE", "CHIX"},
    {0, "Cboe BZX", "BATS"},
    {0, "Cboe Canada NEO", "NEOE"},
    {0, "Canadian Securities Exchange", "XCNQ"},
    {0, "Aquis Exchange", "AQXE"},
    {0, "Bolsa de Valores de Colombia", "XBOG"},
    {0, "OTCQX", "OTCQ"},
    {0, "OTCQB", "OTCB"},
    {0, "OTC Link (Pink)", "OTCM"},
    {0, "London Bullion Market", "XLBM"},  // the over-the-counter market of gold, silver, platinum and palladium, whose fixings are the daily prices
    {0, "No market", "XXXX"}, // indices, spot prices and currency pairs: what
                              // is quoted on no venue
    {78, "Off exchange",
     "XOFF"}, // what is priced by its provider and traded on no venue: funds (Nordnet's fund list says them all on its market 78)
};

}  // namespace

const KnownMarket * knownMarketByNordnetId(int id) {
  if (id == 0) return nullptr;
  for (const KnownMarket & m : kMarkets)
    if (m.nordnetId == id) return &m;
  return nullptr;
}

const char * marketNameOfMic(const std::string & mic) {
  for (const KnownMarket & m : kMarkets)
    if (m.mic && mic == m.mic) return m.name;
  return nullptr;
}
