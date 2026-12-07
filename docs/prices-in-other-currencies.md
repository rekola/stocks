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

A reference rate (the ECB's, or Nordnet's `CURRENCY_GLOBAL` pairs) tells whether the source's rate is a good one; it does not change
whether the price is a conversion.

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
a rate with four decimals that did not move in six minutes, worse than the ECB's. **Keep USD, convert ourselves.**
The rate limit: no `X-RateLimit-*` or `Retry-After` header and no 429 at 2 requests a second. `Cache-Control: max-age` counts down
to the next update (28, 17, 16 ... seconds), it is not a fixed 3. The home page of the API says 6 requests a second, its FAQ and
terms are stricter about several a second to one endpoint (this is from a search result's summary: the pages themselves are not
reachable from where this was measured, and nothing here was checked against them).

What was not measured: the API's rate against a reference EUR/USD rate (the ECB hosts were not reachable from there, and the ECB
source in this repo loads only the €STR).

The change made with it: `GoldApiSource` asks for dollars only (its `currencies` default is `{"USD"}`; the argument stays, a test asks for
EUR and USD to keep the path covered), which halves the requests (one a symbol); the comment that called the euro price "the API's own"
is corrected. `PhysicalSource` is unchanged: it makes an edge for each currency a spot has in the store, so gold-api.com's gold now gives the
dollar estimate only (a euro one comes from a spot another source has in euros, such as goldprice.dev's, and from nowhere else), and a
euro price of a physical item is the portfolio's conversion of the dollar one. Not checked yet: goldprice.dev's other currencies (it asks
for EUR and USD), by the same tests.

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
