// The commands that take their arguments as text, over a store and with no screen: what they say, what they write and what they refuse.
#include "TestFramework.h"

#include "CommandArguments.h"
#include "InstrumentLookup.h"
#include "Operations.h"
#include "TextCommands.h"
#include "portfolio/Portfolio.h"
#include "model/Dates.h"
#include "source/DatasetCodes.h"

#include <cellui/StyledText.h>

using portfolio::Side;

namespace {

constexpr int64_t kToday = dayNumber(2026, 12, 1);
constexpr const char * kNokia = "FI0009000681";

struct World {
  std::shared_ptr<Store> store = makeMemoryStore();
  InstrumentId eur, usd, nokia, apple, omx;
  EdgeKey nokia_eur, nokia_usd, apple_usd, index;
  World() {
    eur = store->addInstrument("EUR", "Euro", InstrumentKind::Currency);
    usd = store->addInstrument("USD", "US dollar", InstrumentKind::Currency);
    nokia = store->addInstrument("", "Nokia Oyj", InstrumentKind::Company, kNokia);
    apple = store->addInstrument("", "Apple Inc", InstrumentKind::Company, "US0378331005");
    omx = store->addInstrument("OMXH25", "OMX Helsinki 25", InstrumentKind::Index, "FI0008900212");
    InstrumentId points = store->addInstrument("pts", "Points", InstrumentKind::Unit);
    MarketId hel = store->addMarket("XHEL", "Nasdaq Helsinki"), nas = store->addMarket("XNAS", "Nasdaq"), none = store->addMarket(kNoMarket, "No market");
    DatasetId data = store->addDataset(kNordnetDataset);
    nokia_eur = {nokia, eur, hel, data};
    nokia_usd = {nokia, usd, nas, data};
    apple_usd = {apple, usd, nas, data};
    index = {omx, points, none, data};
    for (const EdgeKey & key : {nokia_eur, nokia_usd, apple_usd, index}) {
      std::vector<Candle> days;
      for (int d = 100; d >= 0; d--) days.push_back({kToday - d, 1, 1, 1, 4.0 + (100 - d) / 100.0, 1});
      store->appendCandles(key, Resolution::Day, days);
    }
    store->setListing({nokia_eur, "NOKIA", "", "", "STOCK", "Nokia"});
    store->setListing({nokia_usd, "NOK", "", "", "STOCK", "Nokia"});
    store->setListing({apple_usd, "AAPL", "", "", "STOCK", "Apple"});
    store->setListing({index, "OMXH25", "", "", "INDEX", "OMX Helsinki 25"});
  }
};

// A line prompt over the store: what the commands say, and the history their writes go to.
struct Prompt {
  World world;
  ChangeHistory history;
  std::vector<std::string> said;
  std::unique_ptr<TextCommands> commands;
  int writes = 0;
  Prompt() {
    TextCommands::Environment e;
    e.say = [this](const std::string & text) { said.push_back(text); };
    e.lines = [this](const reports::Lines & lines) {
      for (const cellui::StyledLine & line : lines) said.push_back(line.plain());
    };
    e.today = [] { return kToday; };
    e.clock = [] { return (kToday - kUnixEpochDayNumber) * 86400 + 12 * 3600; };
    e.layout = [] { return reports::Layout{100, "~"}; };
    e.period = [] { return Period::Quarter; };
    e.wrote = [this] { writes++; };
    commands = std::make_unique<TextCommands>(world.store, history, e);
  }
  // What was said since the last call, as one text.
  std::string out() {
    std::string all;
    for (const std::string & line : said) all += line + "\n";
    said.clear();
    return all;
  }
  size_t transactions(const char * portfolio) {
    std::string error;
    const auto snapshot = world.store->snapshot();
    const auto id = findPortfolio(*snapshot, portfolio, error);
    return id ? transactionCount(*snapshot, *id) : 0;
  }
  uint64_t version() { return world.store->snapshot()->version(); }
  bool has(const std::string & text, const std::string & needle) { return text.find(needle) != std::string::npos; }
};

}  // namespace

TEST(arguments_are_words_and_named_options_and_a_quote_keeps_its_blanks) {
  const CommandArguments a = CommandArguments::parse("buy \"Retirement fund\" FI0009000681 10,5 4.2 date=2026-12-01 note=\"first lot\" Fee=2");
  CHECK(a.error.empty());
  CHECK(a.words == (std::vector<std::string>{"buy", "Retirement fund", "FI0009000681", "10,5", "4.2"}));
  CHECK(a.option("date") == "2026-12-01" && a.option("note") == "first lot" && a.option("fee") == "2");
  CHECK(!a.has("price"));
  CHECK(CommandArguments::parse("\"a=b\" c").words == (std::vector<std::string>{"a=b", "c"}));  // a quoted word is never a name
  CHECK(CommandArguments::parse("say \"a \\\"b\\\" c\"").words[1] == "a \"b\" c");
  CHECK(!CommandArguments::parse("open \"quote").error.empty());
  CHECK(!CommandArguments::parse("x a=1 a=2").checkOptions({"a"}).empty());
  CHECK(!CommandArguments::parse("x b=1").checkOptions({"a"}).empty());
  CHECK(CommandArguments::parse("x a=1").checkOptions({"a"}).empty());
}

TEST(an_instrument_is_found_by_isin_ticker_symbol_or_name_and_never_by_the_first_of_several) {
  World w;
  const auto snapshot = w.store->snapshot();
  auto find = [&](const std::string & text, const std::string & quote = {}, const std::string & market = {}) { return lookupInstrument(*snapshot, {text, quote, market, {}}); };
  CHECK(find("AAPL").one() && find("aapl").groups.front().base == w.apple);
  CHECK(find("Apple Inc").one() && find("US0378331005").one());
  CHECK(find("OMXH25").one());
  // One ISIN priced in two currencies is two groups: it is said, not guessed.
  const LookupResult both = find(kNokia);
  CHECK(!both.one() && both.groups.size() == 2 && both.error.find("ambiguous") != std::string::npos);
  CHECK(both.error.find("EUR") != std::string::npos && both.error.find("USD") != std::string::npos);
  CHECK(find(kNokia, "USD").one() && find(kNokia, "USD").groups.front().quote == w.usd);
  CHECK(find(kNokia, "eur").groups.front().quote == w.eur);
  CHECK(find(kNokia, "", "XNAS").groups.front().quote == w.usd);
  CHECK(find("Nokia Oyj", "", "XHEL").one());
  CHECK(!find("NOK").groups.empty() && find("NOK").one());  // a market's own symbol
  CHECK(find("Nok").one());                                   // case is ignored; a part of a name is not matched below
  CHECK(find("Appl").groups.empty() && !find("Appl").error.empty());
  CHECK(find("nothing").groups.empty());
  CHECK(!find("AAPL", "GBP").error.empty() && !find("AAPL", "", "XXXX9").error.empty());
  CHECK(!find("").error.empty());
}

TEST(a_portfolio_is_made_with_a_quoted_name_and_a_currency_and_bad_arguments_make_none) {
  Prompt p;
  const uint64_t before = p.version();
  for (const char * bad : {"", "OnlyName", "\"Open", "Name XXX", "Name EUR extra", "Name USD x=1", "\"  \" EUR"}) {
    p.commands->newPortfolio(bad);
    const std::string out = p.out();
    CHECK(!out.empty() && out.find("Made") == std::string::npos);
  }
  CHECK(p.version() == before && p.history.undoDepth() == 0 && p.writes == 0);
  p.commands->newPortfolio("\"Retirement fund\" EUR");
  CHECK(p.has(p.out(), "Made portfolio Retirement fund in EUR"));
  CHECK(p.writes == 1 && p.history.undoDepth() == 1);
  p.commands->newPortfolio("\"retirement FUND\" USD");  // the same name, whatever the case
  CHECK(p.has(p.out(), "exists") && p.history.undoDepth() == 1);
  p.commands->newPortfolio("name=Trading currency=usd");
  CHECK(p.has(p.out(), "Made portfolio Trading in USD"));
  p.commands->showPortfolios("");
  const std::string list = p.out();
  CHECK(p.has(list, "Retirement fund") && p.has(list, "Trading") && p.has(list, "EUR") && p.has(list, "USD"));
}

TEST(a_buy_is_recorded_with_every_field_and_the_same_arithmetic_as_the_form) {
  Prompt p;
  p.commands->newPortfolio("Retirement EUR");
  p.out();
  p.commands->trade(Side::Buy, "Retirement FI0009000681 100 4,25 quote=EUR date=2026-11-20 fee=2.5 note=\"first lot\"");
  const std::string out = p.out();
  CHECK(p.has(out, "Bought 100") && p.has(out, "at 4.25 EUR in Retirement"));
  CHECK(p.transactions("Retirement") == 1);
  const auto snapshot = p.world.store->snapshot();
  std::string error;
  const PortfolioId id = *findPortfolio(*snapshot, "Retirement", error);
  const auto list = snapshot->transactions({id, portfolio::ledgerOf(*snapshot, id)});
  CHECK(list.size() == 1);
  const portfolio::Transaction & t = list[0];
  CHECK(t.side == Side::Buy && t.instrument == p.world.nokia && t.quote == p.world.eur);
  CHECK(t.quantity == 100 && t.price == 4.25 && t.fee == 2.5 && t.note == "first lot" && t.day == dayNumber(2026, 11, 20));
  p.commands->showTransactions("Retirement");
  const std::string shown = p.out();
  CHECK(p.has(shown, "2026-11-20") && p.has(shown, "first lot") && p.has(shown, "Buy"));
  p.commands->showPortfolio("Retirement");
  CHECK(p.has(p.out(), "100"));
  // Named fields do the same as the words, and `today` is today.
  p.commands->trade(Side::Buy, "portfolio=Retirement instrument=AAPL quantity=1 price=150 date=today");
  CHECK(p.has(p.out(), "Bought 1 US0378331005 at 150 USD"));
  CHECK(p.transactions("Retirement") == 2);
}

TEST(a_buy_or_sell_with_anything_missing_unknown_ambiguous_or_invalid_records_nothing) {
  Prompt p;
  p.commands->newPortfolio("Retirement EUR");
  p.commands->newPortfolio("Trading EUR");
  p.out();
  const uint64_t before = p.version();
  const std::vector<std::string> bad = {
      "",                                                                     // everything missing
      "Retirement AAPL 1 150",                                                // no date
      "Retirement AAPL 1 150 date=2026-02-30",                                // not a day
      "Retirement AAPL 1 150 date=tomorrow",
      "Retirement AAPL 0 150 date=today",                                     // nothing
      "Retirement AAPL -1 150 date=today",
      "Retirement AAPL abc 150 date=today",
      "Retirement AAPL 1 -1 date=today",                                      // a negative price
      "Retirement AAPL 1 x date=today",
      "Retirement AAPL 1 150 date=today fee=-1",
      "Retirement AAPL 1 150 date=today fee=x",
      "Retirement FI0009000681 1 4 date=today",                               // two currencies: ambiguous
      "Retirement NOSUCH 1 4 date=today",
      "Nowhere AAPL 1 150 date=today",
      "Retirement OMXH25 1 10 date=today",                                    // priced, not traded
      "Retirement AAPL 1 150 date=today color=red",
      "Retirement AAPL 1 150 date=today date=today",
      "Retirement AAPL 1 150 5 date=today",
      "Retirement AAPL 1 150 date=today quote=GBP",
  };
  for (const std::string & line : bad) {
    p.commands->trade(Side::Buy, line);
    const std::string out = p.out();
    if (out.empty() || out.find("Bought") != std::string::npos) std::fprintf(stderr, "  buy line: %s -> [%s]\n", line.c_str(), out.c_str());
    CHECK(!out.empty() && out.find("Bought") == std::string::npos);
    p.commands->trade(Side::Sell, line);
    const std::string sold = p.out();
    if (sold.find("Sold") != std::string::npos) std::fprintf(stderr, "  sell line: %s -> [%s]\n", line.c_str(), sold.c_str());
    CHECK(sold.find("Sold") == std::string::npos);
  }
  CHECK(p.version() == before && p.history.undoDepth() == 1 + 1 /* the two portfolios */ && p.transactions("Retirement") == 0 && p.transactions("Trading") == 0);
  p.commands->trade(Side::Buy, "Retirement FI0009000681 1 4 date=today");  // the answer says what to choose between
  const std::string out = p.out();
  CHECK(p.has(out, "ambiguous") && p.has(out, "EUR") && p.has(out, "USD") && p.has(out, "usage:"));
}

TEST(a_sale_of_more_than_is_held_is_refused_and_one_of_all_of_it_is_not_fractions_included) {
  Prompt p;
  p.commands->newPortfolio("Retirement EUR");
  p.commands->trade(Side::Buy, "Retirement AAPL 3 150 date=2026-11-01");
  p.out();
  p.commands->trade(Side::Sell, "Retirement AAPL 4 160 date=2026-11-02");
  CHECK(p.has(p.out(), "Sells more than is held") && p.transactions("Retirement") == 1);
  p.commands->trade(Side::Sell, "Retirement AAPL 1 160 date=2026-10-31");  // before it was bought
  CHECK(p.has(p.out(), "Sells more than is held") && p.transactions("Retirement") == 1);
  p.commands->trade(Side::Sell, "Retirement AAPL 2 160 date=2026-11-02");
  CHECK(p.has(p.out(), "Sold 2 US0378331005"));
  p.commands->trade(Side::Sell, "Retirement AAPL 1.0000001 160 date=2026-11-03");
  CHECK(p.has(p.out(), "Sells more than is held"));
  p.commands->trade(Side::Sell, "Retirement AAPL 1 160 date=2026-11-03");
  CHECK(p.has(p.out(), "Sold 1 US0378331005") && p.transactions("Retirement") == 3);
  p.commands->trade(Side::Sell, "Retirement AAPL 0.1 160 date=2026-11-04");  // nothing is held
  CHECK(p.has(p.out(), "you hold none"));
  // A hundred fractional buys are sold in full, as a hundred of the form's would be.
  for (int i = 0; i < 100; i++) p.commands->trade(Side::Buy, "Retirement AAPL 0.1 150 date=2026-11-10");
  p.out();
  p.commands->trade(Side::Sell, "Retirement AAPL 10 160 date=2026-11-11");
  CHECK(p.has(p.out(), "Sold 10 US0378331005"));
  // What is held but no source lists any more can still be sold, by the name it was bought under.
  p.commands->trade(Side::Buy, "Retirement AAPL 5 150 date=2026-11-12");
  p.out();
  p.commands->trade(Side::Sell, "Retirement \"Apple Inc\" 5 150 date=2026-11-13");
  CHECK(p.has(p.out(), "Sold 5 US0378331005"));
}

TEST(undo_and_redo_take_back_and_make_again_every_kind_of_change_from_the_line) {
  Prompt p;
  p.commands->undo("");
  CHECK(p.has(p.out(), "Nothing to undo"));
  p.commands->redo("");
  CHECK(p.has(p.out(), "Nothing to redo"));
  p.commands->newPortfolio("Retirement EUR");
  p.commands->trade(Side::Buy, "Retirement AAPL 3 150 date=2026-11-01");
  p.commands->renamePortfolio("Retirement \"Pension fund\"");
  CHECK(p.has(p.out(), "Renamed Retirement to Pension fund"));
  p.commands->changeList("watchlist", "Watchlist", true, "AAPL");
  CHECK(p.has(p.out(), "Put US0378331005 on the Watchlist"));
  CHECK(p.world.store->snapshot()->onList("watchlist", GroupKey{p.world.apple, p.world.usd}));
  p.commands->changeList("watchlist", "Watchlist", true, "AAPL");
  CHECK(p.has(p.out(), "is on the Watchlist already") && p.history.undoDepth() == 4);
  p.commands->undo("now");
  CHECK(p.has(p.out(), "usage:") && p.history.undoDepth() == 4);
  p.commands->undo("");
  CHECK(p.has(p.out(), "Undid: put US0378331005 on the Watchlist") && !p.world.store->snapshot()->onList("watchlist", GroupKey{p.world.apple, p.world.usd}));
  p.commands->undo("");
  CHECK(p.has(p.out(), "Undid: rename Retirement to Pension fund") && p.transactions("Retirement") == 1);
  p.commands->undo("");
  CHECK(p.has(p.out(), "Undid: bought 3 US0378331005") && p.transactions("Retirement") == 0);
  p.commands->redo("");
  CHECK(p.has(p.out(), "Redid: bought 3 US0378331005") && p.transactions("Retirement") == 1);
  p.commands->trade(Side::Buy, "Retirement AAPL 1 150 date=2026-11-02");  // a new change ends what was taken back
  p.out();
  p.commands->redo("");
  CHECK(p.has(p.out(), "Nothing to redo"));
}

TEST(a_portfolio_is_deleted_only_with_its_own_name_confirmed_and_undo_brings_it_back_whole) {
  Prompt p;
  p.commands->newPortfolio("Retirement EUR");
  p.commands->newPortfolio("Trading EUR");
  p.commands->trade(Side::Buy, "Retirement AAPL 3 150 date=2026-11-01");
  p.commands->trade(Side::Buy, "Retirement FI0009000681 5 4 quote=EUR date=2026-11-02");
  p.out();
  const uint64_t before = p.version();
  p.commands->deletePortfolio("Retirement");
  const std::string asked = p.out();
  CHECK(p.has(asked, "Nothing deleted") && p.has(asked, "2 transactions") && p.has(asked, "confirm=\"Retirement\""));
  p.commands->deletePortfolio("Retirement confirm=Trading");  // the wrong target
  CHECK(p.has(p.out(), "Nothing deleted"));
  p.commands->deletePortfolio("Retirement confirm=retirement");
  CHECK(p.has(p.out(), "Nothing deleted"));
  p.commands->deletePortfolio("Nowhere confirm=Nowhere");
  CHECK(p.has(p.out(), "No portfolio called Nowhere"));
  CHECK(p.version() == before);
  p.commands->deletePortfolio("Retirement confirm=Retirement");
  CHECK(p.has(p.out(), "Deleted portfolio Retirement") && p.transactions("Retirement") == 0 && p.world.store->snapshot()->portfolios().size() == 1);
  p.commands->undo("");
  CHECK(p.has(p.out(), "Undid: delete portfolio Retirement") && p.transactions("Retirement") == 2);
  p.commands->redo("");
  CHECK(p.has(p.out(), "Redid") && p.world.store->snapshot()->portfolios().size() == 1);
}

TEST(reports_say_what_the_screen_shows_and_say_so_when_there_is_nothing) {
  Prompt p;
  p.commands->showPortfolios("");
  CHECK(p.has(p.out(), "none yet"));
  p.commands->showPortfolio("");
  CHECK(p.has(p.out(), "no portfolio yet"));
  p.commands->newPortfolio("Retirement EUR");
  p.commands->newPortfolio("Trading EUR");
  p.out();
  p.commands->showPortfolio("");  // two: which?
  CHECK(p.has(p.out(), "Which portfolio"));
  p.commands->showPortfolio("Retirement period=nonsense");
  CHECK(p.has(p.out(), "No period called nonsense"));
  p.commands->showPortfolio("Retirement period=1y");
  const std::string empty = p.out();
  CHECK(p.has(empty, "Retirement") && p.has(empty, "no positions"));
  p.commands->showTransactions("Retirement");
  CHECK(p.has(p.out(), "none yet"));
  p.commands->showInfo("US0378331005");
  const std::string info = p.out();
  CHECK(p.has(info, "Info: US0378331005") && p.has(info, "Apple Inc"));
  p.commands->showInfo(kNokia);
  CHECK(p.has(p.out(), "ambiguous"));
  p.commands->showInfo(std::string(kNokia) + " quote=EUR");
  CHECK(p.has(p.out(), "Info:"));
  p.commands->showInfo("");
  CHECK(p.has(p.out(), "usage: show-info"));
  p.commands->showInfo("AAPL extra");
  CHECK(p.has(p.out(), "too many words"));
  p.commands->showHistory("AAPL period=1m rows=5");
  const std::string history = p.out();
  CHECK(p.has(history, "US0378331005 in USD") && p.has(history, "1 month") && p.has(history, "change") && p.has(history, "showing 5 of"));
  p.commands->showHistory("AAPL rows=x");
  CHECK(p.has(p.out(), "rows="));
  p.commands->showHistory("AAPL period=1w rows=0");
  CHECK(!p.has(p.out(), "showing"));
  p.commands->showSourceStatus("");
  CHECK(p.has(p.out(), "No data sources are running"));
  p.commands->showSourceStatus("now");
  CHECK(p.has(p.out(), "usage"));
}

TEST(the_news_is_printed_newest_first_with_its_source_date_headline_and_url_and_a_kind_selects) {
  Prompt p;
  DatasetId data = *p.world.store->snapshot()->findDataset(kNordnetDataset);
  auto item = [&](const char * id, Timestamp time, const char * headline, const char * kind, const char * url) {
    NewsItem n;
    n.id = id;
    n.time = time;
    n.headline = headline;
    n.url = url;
    n.about = {NodeRef(p.world.nokia)};
    n.attributes.push_back({predicate::kind, kind});
    return n;
  };
  p.commands->showNews("All news", {}, "");
  CHECK(p.has(p.out(), "no news yet"));
  p.world.store->appendNews(data, {item("1", 1795214400, "Nokia buys back shares", kPressRelease, "https://example.org/1"), item("2", 1795225200, "Nokia in the papers", kNewsStory, ""),
                                   item("3", 1795100000, "An analyst's view", kAnalysis, "https://example.org/3")});
  p.commands->showNews("All news", {}, "");
  const std::string all = p.out();
  CHECK(p.has(all, "Nokia in the papers") && p.has(all, "https://example.org/1") && p.has(all, "Nokia Oyj") && p.has(all, "2026-"));
  CHECK(all.find("Nokia in the papers") < all.find("Nokia buys back shares") && all.find("Nokia buys back shares") < all.find("An analyst's view"));
  p.commands->showNews("Press releases", [](const NewsItem & n) { return newsText(n, predicate::kind) == kPressRelease; }, "");
  const std::string press = p.out();
  CHECK(p.has(press, "Nokia buys back shares") && !p.has(press, "Nokia in the papers"));
  p.commands->showNews("All news", {}, "count=1");
  CHECK(!p.has(p.out(), "An analyst's view"));
  p.commands->showNews("All news", {}, "count=0");
  CHECK(p.has(p.out(), "usage"));
}
