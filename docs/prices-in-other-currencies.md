# Prices in other currencies: take them in only when they are prices of their own

## Intent

A price in a second currency is stored as a row of its own only when it is **a price of its own**: quoted by another market (or
made by another dataset's own trading), so that it carries information the first price does not.

A price that is **the first price times a rate** is not a second opinion. It is a derived value, and we do not take it in as data:
we keep the original (the currency the source quotes in) and convert ourselves, with one rate that we choose and can show.
A rate is never mixed with a price (see [instrument-rows](../plans/instrument-rows.md)); a conversion at the source would hide a
rate of the source's choosing inside a price, and give the same fact twice, which a row that combines its members (`mixOf`) would
then count as two.

The quote currency is part of a row's key, so a price in another currency is a separate row. That is why the question has to be
asked once for each source and each currency: what is taken in stays in the store with its own history.

## How to tell

For the same instrument in two currencies, sampled together over some minutes:

1. **Same time.** The two prices carry the same timestamp (`updatedAt`) every time. Own prices from two markets do not tick together.
2. **Constant ratio.** `price_b / price_a` is the same number every time, and the same for every instrument. A market's prices
   move against each other (spread, order flow, different hours).
3. **A rate in the answer.** A field such as `exchangeRate` that is equal to the ratio, to the last digit, is the source saying so.

All three means a conversion: keep the original currency only. If the two move independently, or at different times, they are
two markets' prices; keep both, and note the market in the key.

A reference rate tells whether the source's rate is a good one; it does not change whether the price is a conversion. The reference is a
realtime one: Nordnet's `CURRENCY_GLOBAL` pairs, which the application already loads. The ECB's reference rate is a daily fixing, as old as
24 hours, and says nothing of a rate that moves by hundredths of a percent a minute (a day's range of EUR/USD is about 0.5%).

## The example of a conversion: gold-api.com

Measured on 2026-12-07, 13:22 to 13:28 UTC, 294 plain GETs (no key, at most 2 requests a second, all 200): XAU, XAG, XPT, XPD, HG,
BTC and ETH in USD and EUR every 30 s, and XAU also in GBP, SEK, JPY and CHF.

| Check | Result |
|---|---|
| `updatedAt`, USD vs EUR of the same symbol | identical every time, for all 7 symbols (12 updates each); a 30 s cadence, seconds :19 to :23 and :49 to :54 |
| `price_eur / price_usd` against `exchangeRate`, 112 pairs of the same symbol and `updatedAt` | worst relative difference 1.7e-16 (rounding); `price_eur - price_usd * exchangeRate` was exactly 0 |
| `exchangeRate`, EUR | 0.9241 in all 133 answers, over 6 minutes and for every symbol |
| GBP, SEK, JPY, CHF (XAU) | all answer; constant `exchangeRate` 0.7703, 10.3776, 160.7147, 0.8529; same `updatedAt` as USD |
| unknown code (`XXX`), lower case (`eur`) | 404 `{"error": "Currency not found"}` |

| updatedAt | XAU USD | XAU EUR | EUR / USD | `exchangeRate` |
|---|---|---|---|---|
| 13:22:50 | 3762.7200 | 3477.1295 | 0.9241 | 0.9241 |
| 13:24:50 | 3761.4299 | 3475.9374 | 0.9241 | 0.9241 |
| 13:28:20 | 3758.2400 | 3472.9896 | 0.9241 | 0.9241 |

No symbol is priced on its own in another currency (BTC and ETH too). So gold-api's EUR rows are the dollar rows times 0.9241,
a rate with four decimals that did not move in six minutes, and that is stale (see "The rates against Nordnet's" below). **Keep USD, convert ourselves.**
The rate limit: no `X-RateLimit-*` or `Retry-After` header and no 429 at 2 requests a second. `Cache-Control: max-age` counts down
to the next update (28, 17, 16 ... seconds), it is not a fixed 3. The home page of the API says 6 requests a second, its FAQ and
terms are stricter about several a second to one endpoint (this is from a search result's summary: the pages themselves are not
reachable from where this was measured, and nothing here was checked against them).


The change made with it: `GoldApiSource` asks for dollars only (its `currencies` default is `{"USD"}`; the argument stays, a test asks for
EUR and USD to keep the path covered), which halves the requests (one a symbol); the comment that called the euro price "the API's own"
is corrected. `PhysicalSource` is unchanged: it makes an edge for each currency a spot has in the store, so gold-api.com's gold now gives the
dollar estimate only (a euro one comes from a spot another source has in euros, such as goldprice.dev's, and from nowhere else), and a
euro price of a physical item is the portfolio's conversion of the dollar one. goldprice.dev is below.

## A second example: goldprice.dev (a conversion at a live rate; the change is not made)

Measured 2026-12-07, 13:51 to 13:57 UTC (the prices are 15 minutes late: `delayed_minutes` 15, and the first answer, at 14:06, had
`computed_at` 13:51:00), one plain GET of `/v1/prices` every 10 s, 35 requests, all 200, no rate-limit header (only
`Cache-Control: max-age=5`, and a notice about a free key). One request answers every symbol in every currency.

- **Only gold has other currencies.** XAU is in 31 currencies (AUD, BGN, BRL, CAD, CHF, CNY, CZK, DKK, EUR, GBP, HKD, HUF, IDR, ILS, INR,
  ISK, JPY, KRW, MXN, MYR, NOK, NZD, PHP, PLN, RON, SEK, SGD, THB, TRY, USD, ZAR); XAG, XPT, XPD and copper (HG) are in USD only. So
  a euro price exists for gold alone, and `GoldPriceSource`'s `{"EUR", "USD"}` gives silver and copper in dollars regardless.
- **One time for all.** All 31 rows of XAU have the same `computed_at` (to the microsecond), one every minute, none stale.
- **A pegged currency is exactly the peg.** BGN is fixed to the euro at 1.95583; `price_bgn / price_eur` was 1.955826 to 1.955839 in the
  7 snapshots, which is the peg to the rounding of two-decimal prices (a hundredth of 3 458 is 3e-6). Two markets would not agree to that.
- **The ratio is a rate that moves.** Not constant as at gold-api (where it was 0.9241 for 6 minutes), but it moves like exchange rates do,
  a few hundredths of a percent a minute, for each currency by its own amount:

| computed_at | XAU USD | XAU EUR | EUR / USD | GBP / USD | CHF / USD | SEK / USD |
|---|---|---|---|---|---|---|
| 13:51:00 | 3769.57 | 3467.10 | 0.91976 | 0.76951 | 0.85224 | 10.30842 |
| 13:53:00 | 3759.13 | 3458.40 | 0.92000 | 0.76952 | 0.85227 | 10.30902 |
| 13:55:00 | 3760.71 | 3459.89 | 0.92001 | 0.76962 | 0.85256 | 10.31074 |
| 13:57:00 | 3758.64 | 3457.61 | 0.91991 | 0.76966 | 0.85261 | 10.31079 |

What the data say: the other currencies of gold are the dollar's price at the same instant times a live rate, not prices of their own
(one time for all, no other metal has them, a peg holds to the rounding). **The provider says so itself**, in two places:

- its methodology page (saved by the owner on 2026-12-07; the page itself is not reachable from where this was measured): "Non-USD prices ... are
  USD gold spot multiplied by live FX from exchangerate.dev"; and
- the answer, with `include=sources`: the USD row has one source line, `oracle.xau_usd` ("Live spot"), and every other currency of gold has
  `fx.exchangerate.<code>`, "USD spot × live FX (exchangerate.dev)" (`XAU-EUR-SPOT` at 15:19: 3478.25 for USD 3777.22, a rate of 0.92085).

So the case is as clear as gold-api's, and a row's own source line tells a conversion from a price: **the proposed change** (not made) is
that `GoldPriceSource`'s `currencies` becomes `{"USD"}`, as gold-api's did; the bars are in dollars only without a key anyway (`GoldPriceHistory`).
The rate is, besides, the market's (below).

What is under the dollar price is not available to extract. The USD price of gold and silver is "the median of seven corrected venues" (the old
main feed and six exchanges' contracts, each corrected by its hourly gap to the market), copper is one feed, and "we do not name the venues or the
backup provider"; `include=sources` "does not list the seven venues", it has the one line of the served price. So the composite is the only price there
is to store as the dataset's, and no source of its own is left to keep beside it. (A time to note: that line's `source_timestamp` is the time of the
price, 15:18:00 for a `computed_at` of 15:19:00, a minute earlier than the time the adapter stores.) The page says the live futures of
each delivery month are read every second: those are prices of their own (a contract is a market's instrument), but live only on the paid plans; not looked at.

## The rates against Nordnet's

One look at 15:29 UTC, the three taken within a few seconds. Nordnet's `CURRENCY_GLOBAL` list (`EUR/USD` is USD per euro, `accessType` REALTIME,
last tick 15:29:13), inverted to units of the currency per dollar:

| Per USD | Nordnet (realtime) | goldprice.dev, implied by XAU (15 minutes late) | gold-api |
|---|---|---|---|
| EUR | 0.92030 (day range 0.91929 to 0.92473) | 0.92097 | 0.9241 (its `exchangeRate`, as at 13:23 and 14:12) |
| GBP | 0.76929 | 0.77014 | |
| JPY | 160.361 | 160.340 | |

goldprice.dev's rates follow the market: within 0.1% of Nordnet's, which a 15-minute delay accounts for. gold-api's 0.9241 is a rate that has
not moved in hours, 0.4% off, about €15 an ounce of gold: it is inside the day's range, near its high, so it may have been right once, and is not now.
Neither is a reason to take a euro price from the source. The rate to convert with is the one we already have, realtime, from Nordnet.


## The other case: prices from different markets

We have no example of it measured. Where it should be found is the listings of one share on several markets, which the model
already keeps apart: an edge's key is `(base, quote, market, dataset)`, and a row of one instrument in one currency combines its
markets ([instrument-rows](../plans/instrument-rows.md): "a share on XHEL in EUR and on XSTO in SEK are two rows until prices are
converted to one currency, and converting is not done here").

Nordnet's lists have the shape. In `tests/fixtures/nordnet/etflist-2.json` one ISIN, IE00BGV5VN51 (an Xtrackers ETF), is listed on
Nordnet's market 4 in EUR (symbol `XAIX`, last 184.42) and on market 11 in SEK (last 2080.5); `tests/NordnetTests.cpp` and
`tests/BrowserTests.cpp` use the pair as `onStockholm`. Those prices are fixtures, from no known moment, and a fixture cannot say
whether the two prices move on their own: nothing is concluded from their ratio.

What to measure before we say that these listings are prices of their own (and so are kept in both currencies):

- sample a few shares listed on several markets (a Finnish share on XHEL in EUR and on XSTO in SEK, an ETF as above) together, for
  some minutes in the hours when both markets are open, and for a while when only one is;
- against the quote times: do the two tick at different times, and is `price_sek / price_eur` different from the `EUR/SEK` pair of
  `CURRENCY_GLOBAL` by more than rounding, and by a different amount each time (spread, depth)?
- a listing that does not trade (a last price from the day before, bid and ask of 0 as in the fixture's SEK listing) is no second
  price at all; it is a stale one and `mixOf` already marks that by its time.

If they hold, that is the case where a price in another currency is worth keeping. If a market only mirrors another's price in its
own currency with a rate, it is a conversion and falls under the first case.

## Where it applies

A source that gives the same price "in" several currencies (gold-api.com is one; a crypto or FX price API may be another) is
checked with the three tests above before more than one currency is configured for it, and the result is written here with its
numbers and date.
