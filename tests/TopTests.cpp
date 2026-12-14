#include "TestFramework.h"

#include "Cards.h"
#include "Quotes.h"
#include "PresetList.h"
#include "Top.h"
#include "TestIsin.h"
#include "model/Dates.h"

#include <string>

namespace {

constexpr int64_t kToday = dayNumber(2026, 12, 1);

// Six companies on one market that rose by a straight line for 100 days, at slopes that say which is best: 100 + slope * day, so the one with the larger slope has
// the larger change over any period the 100 days cover (the month and the three months), and none over a year, which they do not reach back to.
struct World {
  std::shared_ptr<Store> store = makeMemoryStore();
  MarketId hel = store->addMarket("XHEL", "Nasdaq Helsinki");
  MarketId sto = store->addMarket("XSTO", "Nasdaq Stockholm");
  DatasetId a = store->addDataset("DSA"), b = store->addDataset("DSB");
  InstrumentId eur = store->addInstrument("EUR", "Euro", InstrumentKind::Currency);
  std::vector<InstrumentId> stocks;
  std::vector<EdgeKey> edges;

  void line(const EdgeKey & edge, double slope) {
    std::vector<Candle> days;
    for (int d = 0; d < 100; d++) {
      const double close = 100 + slope * d;
      days.push_back({kToday - 99 + d, close, close, close, close, 1000});
    }
    store->appendCandles(edge, Resolution::Day, days);
  }
  World() {
    const double slopes[] = {0.1, 0.5, -0.2, 0.3, 0.2, 0.4};
    for (int i = 0; i < 6; i++) {
      stocks.push_back(store->addInstrument("", "Stock " + std::to_string(i), InstrumentKind::Company, testIsin(200000 + i)));
      edges.push_back({stocks.back(), eur, hel, a});
      line(edges.back(), slopes[i]);
    }
  }
  std::shared_ptr<const Snapshot> snap() const { return store->snapshot(); }
};

}  // namespace

TEST(the_top_performers_of_a_period_are_the_groups_that_rose_most_best_first_and_no_more_than_asked_for) {
  World w;
  const TopLists top = topPerformers(*w.snap(), w.edges, 4);
  const auto & month = top.best[static_cast<size_t>(Period::Month)];
  CHECK(month.size() == 4);
  if (month.size() == 4) {
    CHECK(month[0].edge.base == w.stocks[1]);  // slope 0.5
    CHECK(month[1].edge.base == w.stocks[5]);  // 0.4
    CHECK(month[2].edge.base == w.stocks[3]);  // 0.3
    CHECK(month[3].edge.base == w.stocks[4]);  // 0.2
    CHECK(month[0].change > month[1].change && month[1].change > month[2].change);
  }
  CHECK(top.ranked[static_cast<size_t>(Period::Month)] == 6);  // what the four are the best of
  CHECK(top.best[static_cast<size_t>(Period::Quarter)].size() == 4);
}

TEST(the_worst_performers_are_the_other_end_of_the_order_worst_first_and_never_among_the_best) {
  World w;
  const TopLists top = topPerformers(*w.snap(), w.edges, 4);
  const size_t month = static_cast<size_t>(Period::Month);
  // Six groups: the four best, and the two that are left, the worst first.
  CHECK(top.worst[month].size() == 2);
  if (top.worst[month].size() == 2) {
    CHECK(top.worst[month][0].change <= top.worst[month][1].change);
    CHECK(top.worst[month][1].change <= top.best[month].back().change);
    for (const Performer & l : top.worst[month])
      for (const Performer & b : top.best[month]) CHECK(l.edge.base != b.edge.base);
  }
  const TopLists two = topPerformers(*w.snap(), w.edges, 2);
  CHECK(two.best[month].size() == 2 && two.worst[month].size() == 2);
  CHECK(two.worst[month][0].change < two.worst[month][1].change);
}

TEST(a_source_s_number_for_a_period_older_than_the_instrument_is_no_change_and_the_group_is_not_ranked_for_it) {
  World w;
  // A source says a rise of millions of per cent over ten years for the worst stock; it has weekly bars that start only a few weeks back (a young listing), which is what the card's line is made of.
  const EdgeKey young = w.edges[2];
  std::vector<Candle> weeks;
  for (int i = 0; i < 12; i++) weeks.push_back({weekStart(kToday - 77 + i * 7), 100, 100, 100, 100.0 - i, 1000});
  w.store->appendCandles(young, Resolution::Week, weeks);
  Changes said;
  said.pct[static_cast<size_t>(Period::Year10)] = 3895100;
  w.store->setChanges(young, said);
  const auto snapshot = w.snap();
  const Mix mix = mixOf(*snapshot, groupOf(young), {}, std::nullopt, 0);
  CHECK(!isDefined(groupChange(*snapshot, mix, Period::Year10)));
  const TopLists top = topPerformers(*snapshot, w.edges, 4);
  for (const Performer & p : top.best[static_cast<size_t>(Period::Year10)]) CHECK(p.edge.base != w.stocks[2]);
  for (const Performer & p : top.worst[static_cast<size_t>(Period::Year10)]) CHECK(p.edge.base != w.stocks[2]);
  CHECK(top.best[static_cast<size_t>(Period::Month)].size() == 4);  // the periods the bars do cover are as before
  // With no bars of the year at all (nothing loaded yet) the source's number is all there is.
  const EdgeKey old = w.edges[3];
  w.store->setChanges(old, said);
  const auto later = w.snap();
  CHECK(groupChange(*later, mixOf(*later, groupOf(old), {}, std::nullopt, 0), Period::Year10) == 3895100);
}

TEST(an_instrument_s_start_day_says_which_periods_it_is_too_young_for_whatever_a_source_says) {
  World w;
  for (const EdgeKey & e : w.edges) w.store->setQuote(e, {150, 149, 151, (kToday - kUnixEpochDayNumber) * 86400 + 50000});
  const EdgeKey young = w.edges[3], old = w.edges[4];
  Changes said;
  said.pct[static_cast<size_t>(Period::Year)] = 40;
  said.pct[static_cast<size_t>(Period::Year10)] = 3895100;
  w.store->setChanges(young, said);
  w.store->setChanges(old, said);
  w.store->setAttribute(young.base, {predicate::startDay, int64_t{kToday - 400}});  // 13 months old
  w.store->setAttribute(old.base, {predicate::startDay, int64_t{dayNumber(2000, 1, 3)}});
  const auto s = w.snap();
  CHECK(startDayOf(*s, young.base) == kToday - 400 && startDayOf(*s, w.stocks[0]) == std::nullopt);
  const auto change = [&](const EdgeKey & e, Period p) { return groupChange(*s, mixOf(*s, groupOf(e), {}, std::nullopt, 0), p); };
  CHECK(change(young, Period::Year) == 40);              // it has lived the year
  CHECK(!isDefined(change(young, Period::Year10)));      // and not ten
  CHECK(!isDefined(change(young, Period::Year3)));
  CHECK(change(old, Period::Year10) == 3895100);         // an old one keeps what is said
  CHECK(isDefined(change(young, Period::Month)));        // the bars do the short ones
}

TEST(a_period_the_bars_do_not_cover_has_no_performers_and_is_ranked_of_none) {
  World w;
  const TopLists top = topPerformers(*w.snap(), w.edges, 4);
  for (Period p : {Period::Year, Period::Year3, Period::Year10}) {
    CHECK(top.best[static_cast<size_t>(p)].empty());
    CHECK(top.ranked[static_cast<size_t>(p)] == 0);
  }
}

TEST(the_one_that_fell_is_last_not_left_out_and_a_count_of_nothing_ranks_nothing) {
  World w;
  const TopLists all = topPerformers(*w.snap(), w.edges, 10);
  const auto & month = all.best[static_cast<size_t>(Period::Month)];
  CHECK(month.size() == 6);
  if (month.size() == 6) {
    CHECK(month.back().edge.base == w.stocks[2]);
    CHECK(month.back().change < 0);
  }
  const TopLists none = topPerformers(*w.snap(), w.edges, 0);
  CHECK(none.best[static_cast<size_t>(Period::Month)].empty());
}

TEST(a_rate_is_never_ranked_with_prices) {
  World w;
  InstrumentId percent = w.store->addInstrument(kPercentUnit, "Per cent", InstrumentKind::Unit);
  InstrumentId yield = w.store->addInstrument("", "Yield", InstrumentKind::Company, testIsin(300000));
  const EdgeKey rate{yield, percent, w.hel, w.a};
  w.line(rate, 5.0);  // rises faster than any price
  std::vector<EdgeKey> edges = w.edges;
  edges.push_back(rate);
  const TopLists top = topPerformers(*w.snap(), edges, 10);
  for (const Performer & p : top.best[static_cast<size_t>(Period::Month)]) CHECK(p.edge.base != yield);
  CHECK(top.best[static_cast<size_t>(Period::Month)].size() == 6);
}

TEST(a_group_on_two_markets_is_one_performer_whose_change_is_what_they_say_together_and_a_market_ranks_only_its_own) {
  World w;
  // The best stock is also on Stockholm, where the dataset says it rose less: two members, so the mean of the two.
  const EdgeKey stockholm{w.stocks[1], w.eur, w.sto, w.b};
  w.line(stockholm, 0.1);
  std::vector<EdgeKey> edges = w.edges;
  const TopLists together = topPerformers(*w.snap(), edges, 10);
  size_t seen = 0;
  for (const Performer & p : together.best[static_cast<size_t>(Period::Month)]) seen += p.edge.base == w.stocks[1];
  CHECK(seen == 1);  // one group, once
  const double both = groupChange(*w.snap(), groupOf(w.edges[1]), Period::Month);
  const double hel_only = groupChange(*w.snap(), mixOf(*w.snap(), groupOf(w.edges[1]), {}, w.hel), Period::Month);
  CHECK(both < hel_only);  // Stockholm pulls it down
  TopScope hel;
  hel.market = w.hel;
  const TopLists own = topPerformers(*w.snap(), edges, 10, hel);
  const auto & month = own.best[static_cast<size_t>(Period::Month)];
  CHECK(!month.empty() && month.front().edge.base == w.stocks[1]);
  CHECK(!month.empty() && std::abs(month.front().change - hel_only) < 1e-9);
}

TEST(a_card_says_the_name_the_ticker_and_where_the_price_the_change_in_its_colour_and_the_line) {
  World w;
  const auto snapshot = w.snap();
  const cellui::CardContent card = cardOf(*snapshot, w.edges[1], Period::Month);
  CHECK(card.title == "Stock 1");
  CHECK(card.subtitle == snapshot->ticker(w.stocks[1]) + " · Nasdaq Helsinki");
  CHECK(card.value == priceText(*snapshot, w.edges[1], 100 + 0.5 * 99) + " EUR");
  const double change = groupChange(*snapshot, groupOf(w.edges[1]), Period::Month);
  CHECK(card.change == changeText(change, false));
  CHECK(card.change.front() == '+' && card.change.back() == '%');
  CHECK(card.accent == trendColor(change));
  CHECK(card.accent.has_value());
  CHECK(card.trace.size() >= 2);
  CHECK(card.trace.size() == card.light.size());
  // One that fell is red, not green, and its change has a minus.
  const cellui::CardContent fell = cardOf(*snapshot, w.edges[2], Period::Month);
  CHECK(fell.change.front() == '-');
  CHECK(fell.accent && card.accent && !(*fell.accent == *card.accent));
}

TEST(a_card_of_a_group_on_several_markets_says_how_many_and_a_markets_own_card_names_it) {
  World w;
  w.line({w.stocks[1], w.eur, w.sto, w.b}, 0.1);
  const auto snapshot = w.snap();
  CHECK(cardOf(*snapshot, w.edges[1], Period::Month).subtitle == snapshot->ticker(w.stocks[1]) + " · 2 markets");
  CardScope own;
  own.market = w.sto;
  CHECK(cardOf(*snapshot, w.edges[1], Period::Month, own).subtitle == snapshot->ticker(w.stocks[1]) + " · Nasdaq Stockholm");
}

TEST(a_card_with_no_history_has_a_price_and_no_line_and_no_number_for_a_period_it_does_not_cover) {
  World w;
  const cellui::CardContent card = cardOf(*w.snap(), w.edges[1], Period::Year10);
  CHECK(!card.value.empty());
  CHECK(card.change.empty());
  CHECK(!card.accent.has_value());
}

TEST(a_preset_on_a_display_with_no_screen_is_a_table_a_row_to_an_instrument_with_a_header_and_the_change_coloured) {
  World w;
  PresetListScope scope;
  scope.period = Period::Month;
  scope.count = 4;
  scope.title = "Stocks: top performers";
  const std::vector<cellui::StyledLine> lines = presetLines(*w.snap(), w.edges, scope, 72);
  // A title naming the list and the period, the header row, and a row for each of the four best, best first.
  CHECK(lines.size() == 6);
  if (lines.size() == 6) {
    CHECK(lines[0].plain().find("Stocks: top performers") == 0 && lines[0].plain().find(info(Period::Month).trace) != std::string::npos);
    CHECK(lines[1].plain().find("Symbol") == 0 && lines[1].plain().find("Price") != std::string::npos && lines[1].plain().find("Name") != std::string::npos);
    CHECK(lines[2].plain().find("Stock 1") != std::string::npos);  // the best first
    CHECK(lines[3].plain().find("Stock 5") != std::string::npos);
    // The columns are aligned: the name starts at the same place in every row.
    CHECK(lines[2].plain().find("Stock 1") == lines[1].plain().find("Name"));
    bool coloured = false;
    for (const cellui::StyledSpan & s : lines[2].spans) coloured = coloured || (s.color && s.text.find('%') != std::string::npos);
    CHECK(coloured);
    for (const cellui::StyledLine & line : lines) CHECK(line.width() <= 72);
  }
  scope.period = Period::Year;  // the lines do not reach back a year
  const std::vector<cellui::StyledLine> none = presetLines(*w.snap(), w.edges, scope, 72);
  CHECK(none.size() == 2 && none[1].plain().find("no numbers for this period yet") != std::string::npos);
  CHECK(presetLines(*w.snap(), {}, scope, 72).size() == 2);  // nothing loaded yet: "loading"
}
