# Prompt: build the market regime view

You are implementing a feature in `rekola/stocks`, a C++20 stock browser with an optional
market-data server. This document is the whole brief: what to build, what is already decided and
why, and the steps in order.

**Status:** steps 1 and 2 are built (the grids, the basket, the collecting); steps 3 to 8 are not. What
building them showed is under "Found in steps 1 and 2", and one decision there waits for the owner.

## The task

Every time slot gets a **regime vector** that says which instruments moved together in it.
Slots with similar vectors had similar co-movement. Show a UMAP map of the vectors beside a table of
the slots, for each period of the application's period selector. Clicking a point selects its slot and
shows its row. Vectors are comparable only within a period.

Out of scope, but keep the stored vectors and the code usable for them: clustering the slots, and
finding similar past slots.

## Before you start

- Read `CLAUDE.md`, `plans/server.md`, `plans/calendars.md`, `src/model/BarStore.h`, `src/model/Period.h`,
  `src/model/Dates.h`, `server/market/Runtime.h`, `server/market/Api.h`, `src/Browser.h`, `src/TopPage.h`, and in cellui
  `Graph.h`, `GraphModel.h` and `GraphLayout.h`.
- Build with the server: `cmake -B build -DSTOCKS_BUILD_SERVER=ON && cmake --build build -j`, then
  `ctest --test-dir build --output-on-failure`. Have it pass before you change anything.
- The code was read at `e21f9cf` (stocks) and `5c132aa` (cellui). Where it has moved on, trust the
  code and say what differs.

## How to work

- Do the steps in order, one or more commits each. End each with a build, `ctest` and the check given,
  and report what the check showed. Do not start a step on a failing one.
- **Pause after step 2** and tell the owner it is ready to merge and run. Bars start to accumulate only
  when the owner's server runs it, and 1-minute bars expire after 8 days. Go on with step 3 meanwhile.
- Tests use saved answers and a fixed clock, never the network or the machine's date.
- Ask the owner only if a decision below proves impossible. If a measurement contradicts one, report
  the numbers and propose a change; do not change it silently.
- Say plainly what you did not run, such as a display or a database you do not have.

## Decided

1. **There is no slot table yet**, in this repository or elsewhere. You build it (step 8).
2. **Slots** are as in the table under "Slots". A slot must have enough sub-bars: C = ZᵀZ cannot have
   a higher rank than the slot has rows, so a slot of 5 rows says little about 20 factors.
3. **The view needs `market-server`.** Only the server has a `BarStore`. Without a server the
   view says so and shows nothing.
4. **The basket is fixed** and does not include the owner's holdings, which would change the vectors at
   every trade.
5. **US trading hours stand for the market.** Another basket would be a new version. This replaces the
   earlier idea of one UTC grid over all markets with masks of what is open: with one session
   there is nothing to mask.

"Measured" below means measured on 24 December 2026: requests to the providers, and a throwaway
Python prototype on real bars of the basket. The prototype is not in the repository. "Read" means
read in the code and not run.

## Part 1: bar data

### What exists

| Period | Bars that feed it (`Period.cpp`) | Kept in the summary queue |
|---|---|---|
| 1d | 5m (else 1m, 2m, 15m, 30m) | 1 day |
| 1w | 1h (else 1d) | 7 days |
| 1m, 3m | 1d | 365 days |
| 1y | 1w (else 1d) | 10 years for 1w |
| 3y, 10y | 1w | 10 years |

- **Storage is ready.** `BarStore` (`src/model/BarStore.h`, with SQLite and MariaDB versions)
  keeps every bar said and reads a range. Only a server has one. The queues above are cut to
  their windows and cannot serve this feature.
- **The API has no bars endpoint** (`server/market/Api.h`), and none is needed: the vectors
  are computed where the bars are.
- What is in the owner's own database is not known.

What the sources can give, against what is collected:

| Source | Collected now (read) | Available (measured) |
|---|---|---|
| Yahoo, 11,413 companies, 1,838 ETFs, 87 currency rows, 5 indices | 1d for 1 year, 1w for 10 years | 1m for 8 days, 5m for 60 days, 1h for 730 trading days, 1d back to 1980 for AAPL and 2000 for Nokia |
| Nordnet, app | 5m for a day, 1h for a week, 1d for 3 months, 1w | see next row |
| Nordnet, server | **1d and 1w only** | 1m for a day, 5m for a week, 1h for 3 months, and for a year on NVIDIA and EUR/USD |
| HistData, 66 pairs, metals, oil, indices | 5m, 1h, 1d, 1w cut to the queue windows | 1m files for years; run by hand, weeks behind |
| ECB, Bank of Finland, funds, metals | mostly one value a day | no finer bars that help here |

### What is wrong

1. **No intraday history is accumulated.** The server never asks for it, though
   `docs/market-server.md` says it stores every resolution Nordnet answers with. Yahoo's 1m
   and 5m bars disappear after 8 and 60 days, so **each day not collected is lost**.
2. **Silently coarser answers.** Yahoo's `interval=1d&range=max` gives monthly or quarterly
   bars; `period1=0` gives real days. Nordnet's `ALL/DAY` gave weeks for NVIDIA, and
   `YEAR_1/HOUR_1` gave days for one Helsinki share. `NordnetHistory` already checks this. The new
   Yahoo code must check `dataGranularity`.
3. **Misaligned hours.** Yahoo's US hourly bars start at :30, Helsinki's and the currencies' on
   the hour. `NordnetHistory::parse` drops bars off the slot boundary. Mixing the two in one row would
   compare different half hours.
4. **Missing bars.** Yahoo returns null rows: about 21% of hourly gold and oil futures. The
   last bar of an intraday answer is unfinished and off the grid.
5. **Adjustments.** Yahoo adjusts old prices for later splits, so stored bars go stale.
   Dividends of bond ETFs look like price falls unless added back.
6. **No sector data in general.** Sector and industry come only from Nordnet's page for one
   instrument (`NordnetDetails.cpp`), once somebody has opened it.

### The fix: one basket, collected on purpose

Do not deepen all 13,000 instruments. Collect a fixed basket of 32 US-listed ETFs that
between them cover the asset classes:

| Class | Blocks |
|---|---|
| Equity (13) | growth XLK XLY; cyclical XLI XLF XLB XLE; defensive XLP XLU XLV; foreign EWJ EWG EWU EEM |
| Bonds (7) | short SHY; long IEF TLT; credit LQD HYG; inflation and emerging TIP EMB |
| Commodities (6) | precious GLD SLV; energy USO UNG; metals DBB; agriculture DBA |
| Currencies (6) | euro and franc FXE FXF; pound FXB; yen FXY; commodity currencies FXA FXC |

Why this and not the instruments in the lists:

- They share **one session and one time grid**, so problem 3 and most calendar questions go away.
- The blocks are the class and sector metadata the application lacks, written down once.
- It is about 130 requests a day.
- All 32 have daily bars from December 2007. Hourly bars were 99.9% complete after the
  missing-bar rule below.

Cost: the view describes the market as seen in US hours. European and Asian hours show only
as opening gaps. XLRE and XLC are left out because they began in 2015 and 2018.

**Exception for 1d and 1w.** The currency ETFs hardly trade within the hour (FXB had 10% of
its 5m bars and 3% of its 1m bars). These two periods use currency pairs instead: EURUSD,
USDCHF, GBPUSD, USDJPY, AUDUSD, USDCAD, with those quoted per dollar inverted. DBB had 44% of its 1m
bars, so the 1d period has no metals block. Depth of 1m and 5m bars was
measured only for EURUSD: check the other pairs in step 2.

**Storage.** The basket is written to `BarStore` under a dataset of its own, `BASKET`. It
does not go through the live `Store`, so it adds no rows to the application's tables. Daily bars
are stored adjusted for splits and dividends, and are fetched whole again each week and after
any split or dividend. Hourly keys are the hour the bar starts in (14:30 becomes 14). That is right
only because every ETF in the basket shares the shift; the dataset's description says so.

**Missing bars:**

- Null, unfinished and off-session bars are missing, never zero.
- A missing price is carried for at most 3 sub-bars, so the next real price holds the
  whole return. After that the return is undefined, and so is the first one after the gap.
- Block and class averages are over the instruments present. An empty block is 0 in that row.
- A slot needs 80% of its expected instrument returns and at least one instrument in every
  block. Otherwise it is stored with a reason and no vector. Holidays and half days end here.

### Found in steps 1 and 2

Measured on 24 December 2026.

- **1-minute bars go back 30 days, not 8**: 8 days is the limit of one request. The collector asks for four windows,
  so the 1d period starts with about 20 sessions instead of 8.
- **`range` counts trading days and `period1` calendar days**: `range=60d` gives 60 sessions of 5m bars, dates only 60 days.
- **The currency pairs are complete in US hours**: every 5m bar of 60 sessions for all six, and every 1m bar but for AUDUSD,
  which has one every second minute. A price carried over one missing bar covers that.
- **To decide before step 3: the 1m period has the same problem as 1d and 1w.** Its sub-bars are 5m too, and there the currency
  ETFs have few: FXB 10%, FXA 15%, FXC 23%, FXF 41%, FXE 54%, FXY 78%. FXB is the whole pound block, so with a
  carry of 3 sub-bars and the rule of a present instrument in every block hardly any day would get a vector. Proposal: the pairs
  on this grid too, as on 1d and 1w. Nothing is lost by waiting: the 5m bars of both are collected. It is a change of `basket.csv` alone.
- **Step 3 needs the dividends themselves**, to add them back to the overnight row of intraday slots, and they are not stored. What is stored gives
  them only roughly: the adjusted daily return less the return between the last hourly closes was off by 2 bp in the median and up to
  154 bp for XLK, whose dividends are about 15 bp. Nothing is lost: Yahoo's daily answer has every dividend and split since the beginning, and the collector already reads
  their days (`BarAnswer::adjustments`), so step 3 can keep the amounts too. Intraday bars stored before a split are not asked for again after it, so
  the split's ratio has to be applied to them as well.
- On a half day the closing print can stand as one bar at the close, with no volume (seen in Yahoo's old 1m and 5m bars). Such a slot lacks its
  80% anyway.
- The ISINs were checked by their check digits and by looking each one up at Yahoo, which gave the right fund for all 32, and not on the
  issuers' pages, except FXY's.

### Slots

| Period | Slot | Sub-bar | Rows | Slots available now |
|---|---|---|---|---|
| 1d | 30 minutes | 1m | 30 | about 65 (8 sessions, less warm-up) |
| 1w | hour | 5m | 12 | about 300 (60 sessions, less warm-up) |
| 1m | day | 5m | 78 | 50 after warm-up |
| 3m | day | 1h | 7 | 709 |
| 1y | week | 1h | 35 | 139 |
| 3y, 10y | month | 1d | 21 | 223, from 2008 |

The map shows **all** stored slots of the period's grid, not only those in the look-back
window: a 1m window would hold about 21 points. Slots inside the window are in full colour,
older ones dimmed. 3y and 10y share a grid and therefore their vectors. The first two rows'
slot counts are arithmetic, the others come from the prototype.

**The number of rows matters more than anything else.** The prototype split each slot's rows
into odd and even, made a vector from each half, and ranked how well a half finds its own
other half among all slots: the score is the mean share of the other slots whose second half is
more similar (by cosine) to this slot's first half than its own is. 0 is perfect and 0.5 is chance; shuffled rows gave 0.49 to 0.53.

| Grid | Rows | Score |
|---|---|---|
| month / 1d | 21 | 0.11 |
| day / 5m (no currencies) | 78 | 0.14 |
| week / 1h | 35 | 0.16 |
| day / 1h | 7 | 0.32 |
| week / 1d | 5 | 0.36 |
| half hour / 5m (no currencies) | 6 | 0.37 |

- With 5 to 7 rows a vector is mostly noise. That is why 1d has 30-minute slots and not its own
  5-minute bars. **Expect a weak map for 3m**, and a middling one for 1w.
  The 1d grid was not measured. 3m can move to 5m sub-bars once enough have been collected.
- Weekly slots for 3y and 10y would have only 5 rows. That is why they are months.
- Each half has only half the rows, so whole vectors are better than these scores suggest.

## Part 2: the regime vector

1. **X**: log returns, sub-bars by instruments. In day slots and longer, the first row of a
   session holds the overnight move, with dividends added back. In the 1d and 1w grids that
   row belongs to no slot and is dropped.
2. **Volatility**: an exponentially weighted variance for each instrument from earlier slots only
   (half-life 20 slots for days, 13 for weeks, 6 for months; 10 sessions for hours and 3 for half
   hours, since only 8 days of 1m bars exist at first). Within a
   session it is kept by the time since the open (not UTC, where the US open moves with daylight saving), with the overnight row separate, since the opening is
   always wilder. No vector until one half-life has passed. Normalised returns are clipped at ±6.
3. **Common move: keep it as a factor of its own** instead of only removing it.
   - Subtracting the class mean, as in the task, deletes every link between classes. "Equities
     fell while bonds rose" would be invisible, and that is much of what a regime is.
   - So each class gets one factor for its mean and one for each block's deviation from that mean.
     The market move can then no longer drown the rest, and the links survive.
   - It is just as easy: one more column a class. A weight of 0 on it gives the task's default.
   - It scored better on every grid compared: 0.11 against 0.14 (month), 0.16 against 0.18 (week),
     0.32 against 0.35 (day / 1h), 0.14 against 0.20 (day / 5m).
4. **F: block averages, k = 20.** Four classes, each with one mean and four blocks. The 1d
   grid has no metals block, so there k = 19.
   - Every class has the same number of factors, so equities do not dominate.
   - Nothing is fitted, so F has no lookahead, cannot flip sign and can be read by a person.
   - PCA with 5 factors a class scored about the same: 0.32 on day / 1h, 0.16 on week / 1h, 0.34 on
     week / 1d. That gain does not pay for its lookahead.
   - k = 24 (PCA, 6 a class) scored slightly better still, at 300 numbers a vector. k = 20 gives 210.
     Fewer factors scored worse.
   - The deviations of a class nearly cancel, so the rank is about 16. This is harmless in C.
   - Each column is divided by its long-run standard deviation, computed once per grid and then
     **frozen** with F. This is the only number that sees later data. It scales and does not rotate.
5. **C = ZᵀZ**, then the upper triangle with off-diagonals times √2, scaled to unit length. An
   all-zero C has no vector and is stored as such, never as NaN.

A change of basket, blocks, scales or formula is a new `version`. Each vector also records a hash of the
bars it was made from, so that adjusted or corrected bars can be told to have changed it. Vectors of different
versions or grids are never compared.

## Where things run and are kept

| What | Where | Kept |
|---|---|---|
| Collecting the basket | server, a thread of `market::Runtime` | `BarStore`, dataset `BASKET` |
| Vectors | server, when a slot closes | `RegimeStore`, by (grid, version, slot) |
| 2D coordinates | server | `RegimeStore`, a table of their own, by (grid, version, layout, slot) |
| Map and table | client | memory; asked for again when the period is chosen |

**UMAP runs on the server.** The vectors are there, one layout serves every client, and the
application gets no new dependency. The library is `libscran/umappp` (C++, BSD-2). Measured:

- 980 slots took 0.9 s optimised and 3 s unoptimised, neighbours included; 4,900 took 8.6 s.
- The result was bit-identical between runs and between `-O0` and `-O2` on one machine. Across
  platforms it was not tried.
- It takes a ready list of neighbours, so we give it exact cosine distances, `1 - a·b`.
  Settings: 15 neighbours, minimum distance 0.1, fixed seeds, one thread.
- It needs six more header libraries (aarand, subpar, sanisizer, knncolle, irlba, Eigen). Its own CMake
  follows `master` for five, so `server/CMakeLists.txt` pins each. These commits built together:

  | Library | Commit |
  |---|---|
  | libscran/umappp | `f4e32fa83d46e161c8d605f9a80841e203a22247` |
  | LTLA/aarand | `255d3040e5bbf64af215e9f55fd5b32edb0b989f` |
  | LTLA/subpar | `9dea49e4b2ee11f02944c0e770d05b2660a2ff76` |
  | LTLA/sanisizer | `0ac7d1b74a7762dc2625e3846eeefdbacf3384cb` |
  | knncolle/knncolle | `732f0ccf6a31e8b659e0c2acbe24c42fa9b5d630` |
  | libscran/irlba | `9e3677f8eeb0997936481940c68e4c9b1e6c1b05` |
  | libeigen/eigen (GitLab), 5.0.0 | `549bf8c75b6aae071cde2f28aa48f16ee3ae60b0` |

**When a slot closes:**

1. Compute its vector and append it. Older vectors never change, since they use only earlier data.
2. Place it on the map at the similarity-weighted mean of its 15 nearest slots. In the
   prototype this landed about a quarter of the map's spread from where UMAP had put the slot.
3. When placed slots pass 5% of the map, run UMAP again **starting from the old coordinates**, so
   that the map moves little. This is a new `layout`; the old one is dropped once it is complete.
4. A new `version` starts cold: all vectors, then a fresh map.

An open slot has no vector. Corrected bars recompute the slots they touch and those within
the volatility memory after them.

**Endpoint:** `GET /regimes?period=1y` returns the grid, version, layout, and columns for slot key, start and end,
status, coverage, x and y. Vectors are not sent in this version.

**Not blocked for the next phase:** `RegimeStore::read()` gives whole vectors in slot order. Neighbours
must be searched in the vectors, never on the map: only 25% to 51% of a slot's 15 nearest
vectors were also among its 15 nearest points.

## The view

- A new context, `Context::Regimes`, beside Markets, Portfolio, News and Top.
- `RegimePage` holds a `cellui::Table` of slots and a `cellui::Graph`, side by side on a wide
  display and stacked on a narrow one. The period tags (`periods_`) choose the grid.
- Table columns: slot, status, coverage, and the basket's equity, bond, commodity and currency
  moves, so that a row says something about the slot. Newest first.
- **The graph viewer is reused as it is.** `PointSetModel` is a `GraphModel` whose topology has no
  edges, whose `nodeKey()` is the slot and whose labels are dates. `StoredPositionLayout` is a
  `GraphLayout` that writes the stored coordinates and is done at the first step.
- Point to row: `Graph::selection_changed` selects the row and scrolls to it. Row to point:
  `Table::selection_changed` calls `Graph::setCursor()`. A guard stops the echo.
- Colour by date is trivial: `nodeColors()` indexes a palette, here a ramp from old to new.
- Slots without a vector are in the table, not on the map.

`Graph` is documented as right for some hundreds of nodes, and the largest grid here starts at 709 and grows.
Every redraw draws two discs a node, and labels are tried by degree, which means nothing without edges.
Step 7 measures this before any change to cellui.

## Steps

Each step ends with a build, `ctest`, and the check given.

### 1. Grids and basket
- Add `src/model/RegimeGrid.{h,cpp}` (period to slot, sub-bar, half-life; slot keys and bounds, from
  `Dates.h`), `data/regimes/basket.csv` (ticker, ISIN, class, block, grids) and its reader
  `server/market/regime/Basket.{h,cpp}`. ISINs come from the issuers' pages.
- Tests: every period has a grid; month, year and daylight-saving edges; each grid's blocks are
  filled; bad ISINs and duplicates are refused.
- Check: read the parsed basket, printed by class and block.

### 2. Collect the bars. Do this early: the data expires
- Add `src/source/YahooBars.{h,cpp}` (1m, 5m, 1h, and 1d through `period1=0`; refuses a wrong
  `dataGranularity`; drops null and unfinished bars) and `server/market/regime/BasketCollector.{h,cpp}`.
- Change `Runtime.{h,cpp}`, `market_server_main.cpp`, `Config.{h,cpp}` (on or off),
  `docs/market-server.md` (and correct its claim about Nordnet).
- Tests with saved answers: coarser answer refused, nulls, last bar, :30 keys, dividend and split
  cause a full daily refetch, a restart continues without a gap, provider down.
- Check: run a day, then count bars by instrument and resolution. Compare a few with Yahoo's page.

### 3. Bars to X
- Add `server/market/regime/Returns.{h,cpp}`: sessions, carried prices, overnight rows, coverage.
- Tests: carry limit, first return after a gap, half day, one-row slot, inverted pairs, dividend.
- Check: `market-ingest --regime-audit` prints slots, coverage and reasons for each grid. Holidays
  should be the incomplete ones.

### 4. The vector
- Add `server/market/regime/RegimeVector.{h,cpp}`: pure functions, no store, no clock.
- Tests:
  - cosine equals `tr(Ca·Cb) / (‖Ca‖·‖Cb‖)` on random data;
  - flipping the sign of all returns of a slot leaves the vector unchanged;
  - changing later bars changes no earlier volatility;
  - F is the same for all slots of a grid, and each class has the same number of factors;
  - one row works, an all-zero slot has no vector, the length is `k(k+1)/2`.
- Check: the audit also prints the split-half score. It should be near the table above.

### 5. Store and update
- Add `server/market/regime/RegimeStore.h`, `SqliteRegimeStore.{h,cpp}`, `MariaDbRegimeStore.{h,cpp}`,
  `RegimeUpdater.{h,cpp}`. Change `Backends.{h,cpp}`.
- Tests on both databases: round trip, versions apart, updating slot by slot equals computing all at
  once, corrected bars recompute what they should, a stop halfway leaves nothing half written.
- Check, on the month grid, by the vectors and not the map:
  - known regimes: October 2008, March 2020 and the 2022 rates shock differ from calm months and
    from each other, and their nearest slots look sensible;
  - persistence: neighbouring months are more alike than random ones (prototype: median cosine 0.65
    against 0.48).

### 6. UMAP and the endpoint
- Add `server/market/regime/RegimeLayout.{h,cpp}`, the only file that knows umappp. Change
  `server/CMakeLists.txt` (pins), `THIRD_PARTY_LICENSES.md`, `Api.{h,cpp}`.
- Tests: same seed gives the same map; three made-up clusters stay apart; a placed slot lands in its
  cluster; a refit from old coordinates moves less than a cold one; fewer than 16 slots works;
  `/regimes` for every period, a bad period, and an empty store.
- Check: `curl` each period and plot x and y in any tool. Colour the plot in turn by volatility, dispersion
  (the spread of returns across the basket) and coverage. If one of them explains the whole map, the
  vectors say little about co-movement: report it.

### 7. The graph as a scatter plot (cellui, only if needed)
- Add `src/RegimeGraph.{h,cpp}` (`PointSetModel`, `StoredPositionLayout`). Time `Charts::drawGraph()` with 700, 2,000 and
  5,000 nodes in `tools/FrameBench.cpp`.
- If a pan takes over 16 ms a frame, or points merge, give cellui's `GraphLook` a point size and a plain
  one-disc mark, as its own change with its own tests, in the
  `rekola/cellui` repository. If you cannot write there, report the timings and go on with what `Graph` does.
- Tests: coordinates are kept as given; the cursor stays on its slot when points are added.
- Check: the map in the window, a kitty terminal and a plain terminal (braille).

### 8. The page
- Add `src/RegimePage.{h,cpp}`, `src/SlotTableModel.{h,cpp}` (a `TableModel`, `rowKey()` the slot),
  `src/source/MarketServerRegimes.{h,cpp}` (asks off the UI thread, posts through `UiPoster`).
- Change `Browser.{h,cpp}` (`Context`, `kContextCount`, `showContext`, `layout`, `saveView`,
  `restoreView`, a `show-regimes` command), `CMakeLists.txt`, `docs/guide.md`, `docs/glossary.md`.
- Tests with cellui's driver: selecting a graph node selects its row and the reverse; an answer for an old
  period is ignored; no server, empty and loading states; a new slot keeps the selection.
- Check: open each period, click points, sort the table, resize, switch contexts and back.


## Known risks

- **Weak vectors on short grids**, as measured. The audit's score makes it visible.
- **UMAP shows islands even in noise.** The map is for looking; decisions belong to the vectors.
- **Yahoo's endpoint is unofficial** and can change or refuse. Bars already stored are safe.
- **The basket is a choice.** Changing it recomputes everything, which is cheap, but a new instrument
  has no old 1m or 5m bars.
- **1d and 1w may sort by time of day** instead of regime. The volatility by time of day removes part of it.
  Check with the date ramp swapped for the hour.
- **Prototype limits:** dividends were not added back to intraday bars, coverage was not enforced, and the grids
  within a day left out currencies and metals.

## Done when

- Every period shows its map and table from a running `market-server`, and selecting in one selects in the other.
- Both formula tests of step 4 pass, and the audit's split-half scores are near the ones above.
- A new slot appears on the map without the others moving, until the next refit.
- `ctest` passes with and without `STOCKS_BUILD_SERVER`, and the documents named in the steps are up to date.
- Your last report lists what you could not check.

## Later, and not part of this work

Kept from the earlier plan, so that nothing built now rules it out. Do not build any of it.

### Other descriptions of a regime

Co-movement is one. Others, as separate features with their own time scales: volatility and its term structure;
skew and large moves; dispersion; breadth; trend against mean reversion; where in the day the range is made;
the share of variance in the first principal component; turnover against normal and its concentration;
the turnover of long against short leveraged certificates; safe havens against risk assets; spread,
depth and imbalance once there are order books; the density of announcements; known calendar effects.
Volatility, dispersion and correlation all rise in a sell-off, so several may collapse onto one axis.

Learned embeddings (autoencoders, contrastive learning, models over sets with masks) and hidden Markov
models are things to compare with this formula, not replacements to assume. A useful test for any of them:
does the regime predict later volatility or drawdowns better than trailing volatility does? Split by
time, with a gap.

### A sketch of the present

An open slot has no vector here. For a cursor that shows "now" on the map:

- the bars of the basket so far in the slot give a partial C, which is noisy early on, so the cursor
  should show how uncertain it is and not jump about;
- the five-minute reloads of the discovery lists give a cross-section (breadth, dispersion) of about 3,400
  instruments, but no co-movement unless each reload is kept as a series of samples;
- history must be described by the same features as the sketch, or the two are not comparable.

### If the basket grows to the instruments of the lists

- **Leverage and direction.** Leave out leveraged, inverse and knock-out products: they count their
  underlying again, with the wrong sign or a fat tail. Select by the provider's facts (`static_leverage`,
  `etp_info.direction`), never by words in the name: "Gold Bullion Securities" contains "bull". Do not put a
  tracker and what it tracks in one block.
- **Survivorship.** The providers list what exists today. A history built from today's lists leaves out
  what was delisted or went bankrupt, and must say so. The fixed basket has a mild form of this.
- **Cross-listings.** One ETF on two markets is one instrument; count it once.
- **Thin trading.** Stale prices and bars with no volume must not look like calm.
- **Currency.** Local or common currency for returns is a choice to make and record. The basket is all in dollars.
- **Other sessions.** Markets with different day windows need a map each at the day level, or a common UTC grid
  with a mask of what is open (calendars.md).

### History before 2008, other views, research

- Daily history back to 1987 exists for few instruments, so it needs another, smaller basket and a version of its own.
- A timeline strip of regimes over the years, with a chosen feature beneath it.
- Known events (crises, rate shocks) marked on the map.
- An export of X, its masks and the vectors for a range of slots (Parquet or Arrow, server.md), for work in Python.
