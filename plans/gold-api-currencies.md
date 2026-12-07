# gold-api.com: which currencies to keep

Measured 2026-12-07, 13:22 to 13:28 UTC, plain GETs without a key, at most 2 requests a second.
Raw samples are not committed; the method is in "How" below.

## Conclusion

**Every non-USD price from gold-api.com is the USD price multiplied by a constant `exchangeRate`. Keep USD only; drop EUR.**
The EUR edges are not a second opinion. Converting ourselves loses nothing, and the API's rate is a 4-decimal constant that did
not move in 6 minutes, so our own rate (ECB / Nordnet `CURRENCY_GLOBAL`) is better.

## What was measured

294 requests, all HTTP 200 (no 429, no rate-limit header). 7 symbols (XAU, XAG, XPT, XPD, HG, BTC, ETH) in USD and EUR, 12 rounds
about 30 s apart (a round is 14 requests, 0.5 s apart); XAU also in GBP, SEK, JPY, CHF on 7 of the rounds.

| Check | Result |
|---|---|
| `updatedAt` of USD vs EUR, same symbol | identical sets for all 7 symbols (12 updates each); never differs |
| `updatedAt` cadence | every 30 s, seconds :19 to :23 and :49 to :54 (the :20 / :50 you measured) |
| `price_eur / price_usd` vs `exchangeRate`, 112 pairs sharing symbol and `updatedAt` | worst relative difference 1.7e-16 (floating-point rounding) |
| `price_eur - price_usd * exchangeRate` | exactly 0 in every pair |
| `exchangeRate` EUR over the 6 minutes, all symbols | 0.9241 every time (133 answers) |
| `exchangeRate` GBP / SEK / JPY / CHF | 0.7703 / 10.3776 / 160.7147 / 0.8529, constant (7 answers each) |

Sample (XAU, same `updatedAt`):

| updatedAt | USD | EUR | EUR/USD | exchangeRate |
|---|---|---|---|---|
| 13:22:50 | 3762.7200 | 3477.1295 | 0.9241 | 0.9241 |
| 13:23:20 | 3760.3301 | 3474.9210 | 0.9241 | 0.9241 |
| 13:24:50 | 3761.4299 | 3475.9374 | 0.9241 | 0.9241 |
| 13:27:20 | 3759.2900 | 3473.9599 | 0.9241 | 0.9241 |
| 13:28:20 | 3758.2400 | 3472.9896 | 0.9241 | 0.9241 |

BTC (same `updatedAt`): 13:22:51 USD 46565.1992 / EUR 43030.9006; 13:24:20 USD 46515.9297 / EUR 42985.3706; both ratios 0.9241.

1. **EUR is a conversion.** Same `updatedAt`, ratio equal to `exchangeRate` to the last digit.
2. **No symbol differs.** XAU, XAG, XPT, XPD, HG, BTC and ETH all behave the same; no coin or metal is priced on its own in EUR.
3. **Currencies accepted:** EUR, GBP, SEK, JPY, CHF all answer 200 and are all conversions at their own constant `exchangeRate`.
   An unknown code (`XXX`) and lower case (`eur`) give 404 `{"error": "Currency not found"}`. Only these were tried; the full list is not known.
4. **Rate limit:** no `X-RateLimit-*` or `Retry-After` header, no 429 at 2 requests a second (I did not push to find the limit).
   `Cache-Control: public, max-age=N` carries the seconds left until the next update (28, 17, 16 ... counting down), not a fixed 3.
   A search result for the docs says "no rate limits" on real-time prices, the home page says 6 requests a second, the FAQ says
   several requests a second to the same endpoint is treated as spam, and the terms warn of a ban. I could not read those pages
   (see below), so this is the search engine's summary, not a quote.

## Not done

- **Reference rate.** The ECB source in this repo loads only the euro short-term rate (€STR), not EUR/USD. The ECB, frankfurter, er-api and
  exchangerate-api hosts are blocked from this session, and Nordnet was not tried. So the API's 0.9241 is not compared with a reference.
  It does not change the conclusion (the EUR price is USD times that constant), only whether 0.9241 is a good rate.
- **Docs and FAQ.** gold-api.com (not api.gold-api.com) is blocked by the proxy; not worked around.

## Proposed change (not made: separate PR)

- `GoldApiSource`: `currencies` default `{"USD"}`. Halves the requests (one per symbol), and the dataset has one row per symbol.
  Fix the header comment in `GoldApiSource.h` ("a price in euros is the API's own and not a conversion of ours"), which is wrong.
- `PhysicalSource.cpp` (it builds one edge per quote currency of each metal's spot, around line 116 to 164) and `tests/GoldApiTests.cpp`:
  the estimate "made in euros and in dollars from gold-api.com" would be in dollars only, and the euro estimate converted with the
  EUR/USD rate from the currency source. If the rate is not at hand, show the USD row only.
- `Group.cpp` `mixOf` mixes gold-api and Nordnet gold: with the EUR edge gone, the gold-api part joins the mix through the existing
  currency conversion; check that test (`tests/GoldApiTests.cpp` around line 323 expects 14 edges, and the EUR/USD fixtures change).
- Tests that fake EUR at 0.9 (`GoldApiTests.cpp:46`) should model the fixed rate rather than an independent price.

## How

A Python sampler (`urllib`, 0.5 s between requests, 8 s between rounds) saved each answer; pairs were joined on (symbol, `updatedAt`).
