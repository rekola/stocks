#include "TestFramework.h"

#include "model/Dates.h"
#include "model/Isin.h"

#include "source/InstrumentLists.h"

#include <atomic>
#include <clocale>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <tuple>

namespace {

namespace fs = std::filesystem;

// A directory of files that goes away with it.
struct TempDirectory {
  fs::path path;
  TempDirectory() {
    static std::atomic<int> counter{0};
    path = fs::temp_directory_path() / ("stocks_list_test_" + std::to_string(counter++) + "_" +
                                         std::to_string(reinterpret_cast<uintptr_t>(this)));
    fs::create_directories(path);
  }
  ~TempDirectory() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
  void write(const std::string & name, const std::string & text) const { std::ofstream(path / name, std::ios::binary) << text; }
};

}  // namespace

namespace {
Timestamp instantOf(int y, unsigned m, unsigned d) { return (dayNumber(y, m, d) - kUnixEpochDayNumber) * 86400 + 12 * 3600; }
const char * kHeader = "kind,base,quote,name,yahoo,isin,mic,cap,price,time\n";
}

TEST(a_list_is_rows_of_ten_fields_in_every_file_of_the_directory_in_name_order) {
  TempDirectory dir;
  dir.write("b.csv", std::string("# a comment\n\n") + kHeader + "commodity,XAU,USD,Gold,GC=F,XC0009655157,XXXX,0,2650.5,2026-11-20T12:00:00Z\n");
  dir.write("a.csv",
            std::string("# a comment\r\n") + kHeader +
            "company,NOKIA,EUR,\"Nokia, Oyj\",NOKIA.HE,FI0009000681,XHEL,41479998087,7.252,2026-12-04T12:00:00Z\r\n"
            "currency , EUR , USD , \"The \"\"euro\"\"\" , EURUSD=X,,XXXX,0,1.16,2026-12-03T12:00:00Z\n"
            "index,OMXH,pts,OMX Helsinki,^OMXH25,FI0008900006,XXXX,0,2100.25,2026-12-04T12:00:00Z\n");
  std::string error;
  InstrumentList u = loadInstrumentLists(dir.path, error);
  CHECK(error.empty() && u.size() == 4);
  CHECK(u[0].mic == "XHEL" && u[0].market == "Nasdaq Helsinki" && u[0].kind == InstrumentKind::Company && u[0].base == "NOKIA" && u[0].quote == "EUR");
  CHECK(u[0].name == "Nokia, Oyj" && u[0].yahoo == "NOKIA.HE" && u[0].isin == "FI0009000681");  // a quoted field keeps its comma
  CHECK(u[0].cap == 41479998087.0 && u[0].price == 7.252 && u[0].time == instantOf(2026, 12, 4));
  CHECK(u[1].kind == InstrumentKind::Currency && u[1].name == "The \"euro\"" && u[1].isin.empty() && u[1].mic == "XXXX" && u[1].time == instantOf(2026, 12, 3));
  CHECK(u[2].kind == InstrumentKind::Index && u[2].yahoo == "^OMXH25");
  CHECK(u[3].kind == InstrumentKind::Commodity && u[3].price == 2650.5);  // files in name order
}

TEST(one_isin_on_two_markets_is_two_rows_and_the_order_of_the_file_is_kept) {
  TempDirectory dir;
  dir.write("x.csv", std::string(kHeader) +
                         "company,NOKIA,EUR,Nokia,NOKIA.HE,FI0009000681,XHEL,41479998087,7.25,2026-12-04T12:00:00Z\n"
                         "company,NOKIA,SEK,Nokia,NOKIA-SEK.ST,FI0009000681,XSTO,465791342521,81.4,2026-12-04T12:00:00Z\n"
                         "company,SAP,EUR,SAP,SAP.DE,DE0007164600,XETR,0,190,2026-12-04T12:00:00Z\n");
  std::string error;
  InstrumentList u = loadInstrumentLists(dir.path, error);
  CHECK(error.empty() && u.size() == 3 && u[0].isin == u[1].isin && u[0].mic == "XHEL" && u[1].mic == "XSTO");
  CHECK(u[2].cap == 0);  // not known
}

TEST(the_venues_beyond_the_main_exchanges_are_markets_and_the_same_share_is_a_row_on_each) {
  // The German regional floors, the multilateral venues and the over-the-counter tiers: each a market of its own (ISO 10383 codes).
  TempDirectory dir;
  std::string text = kHeader;
  const char * mics[] = {"XETR", "XSTU", "XFRA", "XMUN", "XDUS", "XHAM", "XHAN", "XLUX", "TXSE", "CHIX", "BATS", "NEOE", "XCNQ", "AQXE", "XBOG", "OTCQ", "OTCB", "OTCM"};
  int n = 0;
  for (const char * mic : mics) text += "company,SAP,EUR,SAP,SAP." + std::to_string(n++) + ",DE0007164600," + mic + ",1,190,2026-12-04T12:00:00Z\n";
  dir.write("x.csv", text);
  std::string error;
  const InstrumentList u = loadInstrumentLists(dir.path, error);
  CHECK(error.empty() && u.size() == sizeof mics / sizeof *mics);
  for (const ListEntry & e : u) CHECK(!e.market.empty());
  CHECK(u.size() > 1 && u[1].market == "Boerse Stuttgart");
}

TEST(the_numbers_are_read_whatever_the_locale_says) {
  // A window toolkit sets the locale, and in one with a decimal comma strtod reads "347.53" as 347 and refuses the rest.
  const char * previous = std::setlocale(LC_NUMERIC, nullptr);
  const std::string saved = previous ? previous : "C";
  bool set = false;
  for (const char * name : {"de_DE.UTF-8", "de_DE.utf8", "fi_FI.UTF-8", "fi_FI.utf8", "fr_FR.UTF-8", "fr_FR.utf8"})
    if (std::setlocale(LC_NUMERIC, name)) {
      set = true;
      break;
    }
  TempDirectory dir;
  dir.write("x.csv", std::string(kHeader) + "company,NOKIA,EUR,Nokia,NOKIA.HE,FI0009000681,XHEL,41479998087,347.53,2026-12-04T12:00:00Z\n");
  std::string error;
  const InstrumentList u = loadInstrumentLists(dir.path, error);
  std::setlocale(LC_NUMERIC, saved.c_str());
  CHECK(error.empty() && u.size() == 1 && u[0].price == 347.53 && u[0].cap == 41479998087.0);
  (void)set;  // where no such locale is installed the test still runs, in the C one
}

TEST(a_wrong_list_is_refused_with_where_it_is_wrong) {
  auto refused = [](const std::string & text, const std::string & message_part) {
    TempDirectory dir;
    dir.write("x.csv", text);
    std::string error;
    InstrumentList u = loadInstrumentLists(dir.path, error);
    CHECK(u.empty());
    CHECK(error.find(message_part) != std::string::npos);
    if (error.find(message_part) == std::string::npos) std::fprintf(stderr, "  error was: %s\n", error.c_str());
  };
  const std::string nokia = "company,NOKIA,EUR,Nokia,NOKIA.HE,FI0009000681,XHEL,1,7.25,2026-12-04T12:00:00Z\n";
  const std::string h = kHeader;
  refused(h + "company,NOKIA,EUR,Nokia,NOKIA.HE,FI0009000681,XZZZ,1,7.25,2026-12-04T12:00:00Z\n", "x.csv:2: unknown market code 'XZZZ'");
  refused(h + "company,NOKIA,EUR,Nokia,NOKIA.HE,FI0009000681,XHEL\n", "x.csv:2: expected 10 fields");
  refused(h + "company,NOKIA,EUR,Nokia,NOKIA.HE,FI0009000681,,1,7.25,2026-12-04T12:00:00Z\n", "unknown market code ''");  // the mic is on every row
  refused(h + "share,NOKIA,EUR,Nokia,NOKIA.HE,FI0009000681,XHEL,1,7.25,2026-12-04T12:00:00Z\n", "unknown kind 'share'");
  refused(h + "company,,EUR,Nokia,NOKIA.HE,FI0009000681,XHEL,1,7.25,2026-12-04T12:00:00Z\n", "cannot be empty");
  refused(h + "company,NOKIA,EUR,Nokia,NOKIA.HE,,XHEL,1,7.25,2026-12-04T12:00:00Z\n", "has no ISIN");  // only a currency is without
  refused(h + "company,NOKIA,EUR,Nokia,NOKIA.HE,FI0009000680,XHEL,1,7.25,2026-12-04T12:00:00Z\n", "not a valid ISIN");  // a wrong check digit
  refused(h + nokia + "company,NOKIA2,EUR,Nokia,NOKIA.HE,DE0007164600,XETR,1,7.25,2026-12-04T12:00:00Z\n", "x.csv:3: ticker 'NOKIA.HE' is on an earlier row");
  refused(h + nokia + "company,NOKIA3,EUR,Nokia,NOKIA3.HE,FI0009000681,XHEL,1,7.25,2026-12-04T12:00:00Z\n", "x.csv:3: FI0009000681 is on market XHEL");
  refused(h + "company,NOKIA,EUR,Nokia,NOKIA.HE,FI0009000681,XHEL,1,0,2026-12-04T12:00:00Z\n", "price '0' is not a positive number");
  refused(h + "company,NOKIA,EUR,Nokia,NOKIA.HE,FI0009000681,XHEL,1,-3,2026-12-04T12:00:00Z\n", "price '-3'");
  refused(h + "company,NOKIA,EUR,Nokia,NOKIA.HE,FI0009000681,XHEL,1,abc,2026-12-04T12:00:00Z\n", "price 'abc'");
  refused(h + "company,NOKIA,EUR,Nokia,NOKIA.HE,FI0009000681,XHEL,1,7.2x,2026-12-04T12:00:00Z\n", "price '7.2x'");
  refused(h + "company,NOKIA,EUR,Nokia,NOKIA.HE,FI0009000681,XHEL,1,7.25,\n", "time '' is not a time");
  refused(h + "company,NOKIA,EUR,Nokia,NOKIA.HE,FI0009000681,XHEL,1,7.25,2026-02-31T12:00:00Z\n", "time '2026-02-31T12:00:00Z' is not a time");
  refused(h + "company,NOKIA,EUR,Nokia,NOKIA.HE,FI0009000681,XHEL,1,7.25,2026-12-04\n", "is not a time");  // a day is not a time
  refused(h + "company,NOKIA,EUR,Nokia,NOKIA.HE,FI0009000681,XHEL,1,7.25,2026-12-04T25:00:00Z\n", "is not a time");
  refused(h + "company,NOKIA,EUR,Nokia,NOKIA.HE,FI0009000681,XHEL,1,7.25,2026-12-04T12:00:00+02:00\n", "is not a time");  // UTC, written Z
  refused(h + "company,NOKIA,EUR,Nokia,NOKIA.HE,FI0009000681,XHEL,1,7.25,2026-12-04T12:00:00.5Z\n", "is not a time");
  refused(h + "company,NOKIA,EUR,Nokia,NOKIA.HE,FI0009000681,XHEL,1,7.25,1970-01-01T00:00:00Z\n", "is not a time");  // time 0 is none
  refused(h + "company,NOKIA,EUR,Nokia,NOKIA.HE,FI0009000681,XHEL,-1,7.25,2026-12-04T12:00:00Z\n", "cap '-1'");
  refused(h + "company,NOKIA,EUR,Nokia,NOKIA.HE,FI0009000681,XHEL,big,7.25,2026-12-04T12:00:00Z\n", "cap 'big'");
  refused(h, "no instruments");
  refused("# market: M\n", "");  // a comment is a comment: nothing in the file
  // The ticker and the (ISIN, market) are one for all of the files.
  TempDirectory two;
  two.write("a.csv", h + nokia);
  two.write("b.csv", h + "company,NOKIA,EUR,Nokia,NOKIA.HE,FI0009000681,XETR,1,7.25,2026-12-04T12:00:00Z\n");
  std::string error;
  CHECK(loadInstrumentLists(two.path, error).empty() && error.find("b.csv:2: ticker 'NOKIA.HE'") != std::string::npos);

  CHECK(loadInstrumentLists(fs::temp_directory_path() / "stocks_no_such_directory", error).empty() && !error.empty());
}

TEST(the_time_is_the_rows_own_and_the_files_time_is_never_read) {
  TempDirectory dir;
  dir.write("x.csv", std::string(kHeader) + "company,NOKIA,EUR,Nokia,NOKIA.HE,FI0009000681,XHEL,1,7.25,2026-12-04T12:00:00Z\n");
  std::string error;
  const InstrumentList before = loadInstrumentLists(dir.path, error);
  fs::last_write_time(dir.path / "x.csv", fs::file_time_type::clock::now() + std::chrono::hours(24 * 400));  // the file is touched: the data is not
  const InstrumentList touched = loadInstrumentLists(dir.path, error);
  CHECK(before.size() == 1 && touched.size() == 1 && before[0].time == touched[0].time && before[0].time == instantOf(2026, 12, 4));
}

TEST(onlyMarkets_keeps_the_entries_of_the_named_markets_in_order) {
  InstrumentList u = {
      {"A", "1", "X", "one", "1", InstrumentKind::Other, "", "A"},
      {"B", "2", "X", "two", "2", InstrumentKind::Other, "", "B"},
      {"A", "3", "X", "three", "3", InstrumentKind::Other, "", "A"},
      {"C", "4", "X", "four", "4", InstrumentKind::Other, "", "C"}};
  CHECK(onlyMarkets(u, {}).size() == 4);
  InstrumentList a = onlyMarkets(u, {"A"});
  CHECK(a.size() == 2 && a[0].base == "1" && a[1].base == "3");
  CHECK(onlyMarkets(u, {"C", "B"}).size() == 2);
  CHECK(onlyMarkets(u, {"nope"}).empty());
  u[1].market = "Bee Exchange";  // a market is given by its name as well as by its code
  CHECK(onlyMarkets(u, {"Bee Exchange"}).size() == 1 && onlyMarkets(u, {"Bee Exchange"})[0].base == "2");
}

TEST(the_list_directory_is_the_one_given_else_the_default_ones) {
  CHECK(findListsDirectory("elsewhere") == fs::path("elsewhere"));
  fs::path found = findListsDirectory("");
  CHECK(!found.empty() && fs::is_directory(found));
}

// The lists that ship: the checks that keep a hand-edited or regenerated file usable.
TEST(a_spec_names_the_lists_to_load_and_the_markets_to_keep) {
  TempDirectory dir;
  dir.write("a.csv", std::string(kHeader) +
                         "company,A,EUR,A,A.HE,FI0009000681,XHEL,1,7.25,2026-12-04T12:00:00Z\ncompany,B,EUR,B,B.HE,FI0009007132,XHEL,1,7.25,2026-12-04T12:00:00Z\n");
  dir.write("b.csv", "commodity,XAU,USD,Gold,GC=F,XC0009655157,XXXX,0,2650,2026-12-04T12:00:00Z\n");
  std::string error;
  InstrumentList all = resolveList({dir.path.string(), {}}, error);
  CHECK(error.empty() && all.size() == 3);
  InstrumentList second = resolveList({dir.path.string(), {"XXXX"}}, error);
  CHECK(second.size() == 1 && second[0].base == "XAU");
  CHECK(resolveList({dir.path.string(), {"XNYS"}}, error).empty() &&
        error == "no instruments in the markets asked for");
  CHECK(resolveList({(fs::temp_directory_path() / "stocks_no_such_directory").string(), {}}, error).empty() && !error.empty());
  CHECK(!resolveList({"", {}}, error).empty());  // the default lists, the ones that ship
}

TEST(the_list_on_disk_is_consistent) {
  std::string error;
  InstrumentList u = loadInstrumentLists(findListsDirectory(""), error);  // the loader has refused a wrong row, a ticker or an (ISIN, market) twice
  CHECK(error.empty() && u.size() > 100);

  std::map<std::string, std::tuple<InstrumentKind, std::string, std::string>> byIsin;  // an ISIN is one instrument, wherever it is listed
  double previous = -1;
  for (const ListEntry & e : u) {
    CHECK(!e.name.empty() && !e.base.empty() && !e.quote.empty() && !e.yahoo.empty());
    CHECK(e.price > 0 && e.time > instantOf(2020, 1, 1) && e.cap >= 0);
    if (!e.isin.empty()) {
      auto [it, inserted] = byIsin.insert({e.isin, {e.kind, e.name, e.base}});
      CHECK(inserted || it->second == std::make_tuple(e.kind, e.name, e.base));
    }
    if (e.kind == InstrumentKind::Currency) CHECK(e.yahoo == e.base + e.quote + "=X" && e.isin.empty() && e.mic == kNoMarket);
    if (e.kind == InstrumentKind::Index) CHECK(e.quote == "pts" && e.mic == kNoMarket);
    if (e.mic == kNoMarket) CHECK(e.kind == InstrumentKind::Currency || e.kind == InstrumentKind::Index);
    // Sorted by market value, the largest first; the ones with none (the pairs, the indices, the ETFs of unknown size) are last.
    if (previous >= 0) CHECK(e.cap <= previous);
    previous = e.cap;
  }
  // The currency pairs and the indices are in it, as they were.
  size_t pairs = 0, indices = 0;
  for (const ListEntry & e : u) {
    pairs += e.kind == InstrumentKind::Currency;
    indices += e.kind == InstrumentKind::Index;
    // Every currency that is a quote has a name, shown beside the pair.
    CHECK(std::string(currencyName(e.quote)) != "" || e.kind != InstrumentKind::Currency);
  }
  CHECK(pairs >= 85 && indices == 5);
}
