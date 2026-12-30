# Quotes: bid and ask, and physical gold

Status: the [physical estimator](../docs/guide.md) uses spot prices and bid factors. Dealer quotes and bid/ask series remain open.

Candles say what traded. For an instrument that trades seldom, or not at all in a period, they say nothing, while the order book or a
dealer's price list says what someone would pay and what someone would take. This plan adds that as data of its own, and uses it for
the one holding that has no exchange: physical gold.

## The quote series

**Decided direction: quotes are a series beside the candles, never fields of `Candle`.** The key is the edge key, as for candles and
order books (`data-model.md`: one series per key, a series for each kind of fact, none derived from another in the store).

Why not extend `Candle` (bid and ask equal when something traded, apart when nothing did):

- The spread exists whether or not anything traded, and it is the liquidity signal. A bar with trades usually still had a gap between
  the best bid and the best ask at its close. Collapsing the two to the trade price keeps the spread only where it matters least.
- "Was there a trade" already has an answer, `volume`. Encoding it as bid equal to ask makes a locked or briefly crossed market look
  like a trade.
- Cost. Bars are nearly all of the store's memory (310 MB for 50,000 edges); most edges will never have quotes, and a candle with
  nine numbers instead of five would be paid for by all of them.

Two series, as for candles (raw, and bars as the provider or the recorder gives them):

- **Quotes**: the best bid and best ask standing at a moment, with their sizes where known: `{time, bid, bid_size, ask, ask_size}`,
  time-ordered, a quote at a time already in the series replaces it, an undefined number (`kUndefined`) where a side was empty or
  not given. This is the top of what `BookSnapshot` holds, kept cheaply for the many edges that have no depth. An order book
  source that has depth still writes books; its top is a quote, so both are not needed for one edge.
- **Quote bars**: one bar per time slot at a resolution, keyed exactly as the candles of that resolution (a slot number, or a
  day number), so the two join on time: `{time, bid_open, bid_close, ask_open, ask_close, mean_spread}`, the spread time-weighted over
  the slot. A slot with no trades has a quote bar and no candle; a slot with trades has both, and its spread is still there. A
  source that gives only trades fills none. The best bid reached and the best ask reached (`bid_high`, `ask_low`) are the extremes that
  say something; the lowest bid and the highest ask are mostly stale quotes. They are added if a model asks for them (open).

Models are free to predict mid and spread (a spread is never negative) rather than bid and ask: both are derived from what is stored.

**Which instruments.** Stocks (the spread is a real cost for the small ones), currency pairs where a source quotes two sides, crypto
and certificates. Not indices and rates (calculated or fixed: Euribor, the €STR) and not a fund priced once a day by its company.

**Sources.** Nordnet's price block already carries `bid`, `ask`, `bid_volume` and `ask_volume` in the lists the Nordnet source loads
(seen in `tests/fixtures/nordnet`; how current and how complete it is in the live answer is not yet checked). That is a snapshot at
each reload, so a history exists only from when it is recorded: the first writer of quotes is that source, on each reload. Yahoo's
quote endpoint is said to carry them and is not checked. Crypto exchanges' public order books are free and keyless (`data-model.md`,
"Not done"). Each adapter alone knows its endpoint and fields (CLAUDE.md, "Providers"): nothing here names one.

**Not here: the period's high and low.** The same price block (and Yahoo's meta) also says the session's high and low, and Yahoo the 52 weeks'.
They are not quotes and not bars: they are the summary's per-period highs and lows (`data-model.md`, `Ranges`, written with `setRanges`),
which the bars override where they cover a period. A series of quotes does not feed them. And the summary's queues are of the kind their writer
says (`QueueKind`): a source that gives one value per bar (Euribor, the €STR, a NAV) writes `Scalar`; the quote series here is another series,
and takes no part in that.

**Valuation.** A holding is marked at the **bid**, what could be realised, and a purchase is offered at the **ask**; a mid price
overstates what a holder has, most for what is sold at a premium. Where there is no quote, the last close, as now, shown as such.
`portfolio::latestPrice` gets a rule for it; the Positions table gets a column for what the price is (bid, last).

## Physical gold

Specific products (an American Eagle, a Krugerrand, a named bar) come later, and only where a dealer dataset prices them; a product is
then one more instrument with its own edge, held beside the generic ones in one portfolio. Neither is valued at more than melt value
plus what a dealer pays: collector value is not modelled.

**Valuation** marks a holding at the bid (above), so a gold holding at the estimate shows what the dealer's discount costs, and the
cost is what was paid, premium included.

## Steps

1. Verify bid and ask fields in current Nordnet and Yahoo responses.
2. The store: `Quote` and `QuoteBar`, their series and `Snapshot` reads (`quotes(key, range)`, `quoteBars(key, resolution, range)`),
   `appendQuotes`, `appendQuoteBars`, a facts-file question none (not kept between runs, like bars).
3. Nordnet records its top of book on each reload.
5. Extend the estimator in PhysicalSource with ask factors and quote writes. Keep estimates separate from dealer datasets and prefer actual dealer quotes.
5. Gold: a spot source if no source has one, the two generic instruments and the estimating adapter with `data/gold.csv`.
6. The dealer source, and the products it prices.

## Open

- The bid and ask factors of the estimate, and where they are found from (a dealer's list, once one is scraped).
- Whether the estimate writes a daily bar as well as a quote, or a quote only (a row of the table needs a daily bar today).
- Whether a holding is marked at the best bid among dealers or at one chosen dealer's.
- Whether `bid_high` and `ask_low` are kept, and whether the sizes are.
- Raw quotes kept for how long, and whether bars are made by the store or by the recorder.
- Purity: 999.9 is taken as fine gold; whether a lower purity (22k) is a separate item or typed as the fine weight.
- Check new metal feeds for currency conversions using the [price provenance criteria](../docs/prices-in-other-currencies.md).
