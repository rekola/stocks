#pragma once

#include "model/Group.h"
#include "model/Period.h"
#include "model/Store.h"

#include <cellui/Card.h>

#include <optional>

// What a card says of a group (cellui/Card.h: the box is cellui's, the numbers and the words are ours), for whoever shows a card: the top performers
// (Top.h), and the other places that will.
//
//   Nokia Oyj                    the instrument's name
//   NOKIA · Nasdaq Helsinki      its ticker and where: the market, or how many markets the card is made from
//   (the period's closes)        the line, the colour of the change
//   4.23 EUR          +2.31%     the price, and the change over the period
//
// A card is the group's, as a row of Markets is: what the datasets that count say together, a median where there are several (Group.h), so the card of
// an instrument that is listed on three markets says "3 markets" and the number is what the three say. With `market` the card is that market's: only its
// members count and the subtitle names it, as a preset of one market does. The price, the change and the line are the table's own, the same text and
// the same colour (Quotes.h), so a card and a row never disagree.
struct CardScope {
  std::optional<MarketId> market;  // only this market's members count; none: every market's
  DatasetFilter filter;            // which datasets count; empty: all
  TimeFn clock;                    // what tells the time to what is live (Group.h); empty: the machine's
};

// The card of the group `edge` is a member of, over `period`. `mix` is the group's, where the caller has it already.
cellui::CardContent cardOf(const Snapshot &, const EdgeKey & edge, Period, const CardScope & = {}, const Mix * mix = nullptr);
