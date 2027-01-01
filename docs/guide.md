# User guide

How to use `stocks`: the screens, the keys, the data sources, the options and where data is kept. Building and a
short start are in the [README](../README.md); the terms are in the [glossary](glossary.md).

- [The screen](#the-screen)
- [Keys and commands](#keys-and-commands)
- [Markets](#markets)
- [The period and charts](#the-period-and-charts)
- [The row menu](#the-row-menu)
- [Portfolios](#portfolios)
- [Lists and the Watchlist](#lists-and-the-watchlist)
- [News](#news)
- [Top performers](#top-performers)
- [Data sources](#data-sources)
- [Command-line options](#command-line-options)
- [Where data is kept](#where-data-is-kept)
- [Tests](#tests)

## The screen

There are four **contexts**: **Markets**, **Portfolio**, **News** and **Top**. `Tab` goes to the next and `Shift+Tab` to the
previous. Each context has a row of **tags** at the top (presets that choose what the table shows) over a sortable,
scrollable **table**. When the tags do not fit on one line they wrap. Each context keeps its own tag, sort and scroll
position while the program runs.

The table fills the screen and follows it when it is resized. Click a heading to sort, a tag or row to choose it;
the wheel scrolls.

## Keys and commands

Every command is in the command palette (`M-x`, or `Ctrl+Shift+P` in the desktop keymap) with its description and
key. There are two keymaps: the terminal one (Emacs-like) and the desktop one.

| command | what it does | terminal keymap | desktop keymap |
|---|---|---|---|
| — | move | arrows, PgUp/PgDn, Home/End | arrows, PgUp/PgDn, Home/End |
| `next-context`, `previous-context` | Markets, Portfolio, News, Top | `Tab`, `Shift+Tab` | `Tab`, `Shift+Tab` |
| `show-info` | everything known about the row (`Esc` closes it) | `i`, `C-x =` | `i` |
| `show-chart` | a large chart of the row | `c` | `c` |
| `next-period`, `previous-period` | step through the periods | `]`, `[` | `]`, `[` |
| `show-period-day` … `-year10` | choose a period | `C-c d w m q y 3 t` | `Alt+1` … `Alt+7` |
| `row-menu` | the menu of the selected row | | |
| `buy`, `sell` | the trade form for the row | | |
| `new-portfolio` | make a portfolio: a name and a currency | | |
| `rename-portfolio`, `delete-portfolio` | the portfolio shown; delete asks first | | |
| `show-transactions` | the transactions of the selected position | | |
| `add-to-watchlist`, `remove-from-watchlist` | put the row on the Watchlist, or take it off | | |
| `undo` | take back your last change: a trade, a new, renamed or deleted portfolio | `C-x u`, `C-/` | `Ctrl+Z` |
| `redo` | make it again | `C-M-_` | `Ctrl+Y` |
| `toggle-fullscreen` | the window fills the screen, or goes back (not in a terminal) | | `F11` |
| `about` | what the program is and where its licences are (`Esc` closes it) | | |
| `quit` | leave | `C-x C-c` | `Ctrl+Q` |

## Markets

The tags of Markets are presets: Commodities, Nasdaq Helsinki, Currencies (including the crypto coins), Indices, Funds, ETFs, Certificates, Physical, All and
the Watchlist. Each row is one instrument in one unit (a share in euro, gold in dollars), whatever markets and datasets price it (see the
[data model](../plans/data-model.md)): the price, the change, the low and high and the trace are the median of their values (the mean where
there are two), so a share listed on two markets and given by three sources is one row, and one wrong source does not move it. Datasets differ in how timely they are (the `timeliness` fact of a dataset, which its source states when the program starts: `realtime`, `delayed`, `daily`; none said is unknown, which is never left out for being slower than another kind nor makes another be;
today gold-api is realtime, goldprice and the physical estimate are delayed, and the ECB, Bank of Finland, Kar, Sifter and the funds are daily), and the
fastest kind that has a price makes the row: realtime prices, else delayed, else daily, never mixed (a delayed price is older than it looks, a daily one has no
exact second). Realtime sources are read every 20 seconds, all at once, at the same multiples of the clock, so what they say is of one moment. Among realtime prices, one more than a minute behind the newest is left out while the newest is live; among delayed ones an hour. Where none is live
(a weekend, a night), they all count, the median of the last prices, and only one that stopped days before the others is left out. A share in euro on one market and in kronor on another is two rows: prices are not converted. The price is the one of the fastest kind, but the change, the low and high and the trace of a period are made of the datasets that have that period: a realtime price with no history (gold-api) gives the price, and the longer the period, the fewer datasets reach it, so the ten years are the ones of the slower datasets that do. An instrument that began later than a period reaches back (its start day, `start-day`: a share's first trade from Yahoo, a fund's inception or a certificate's first trading day from Nordnet) has no change for that period, whatever a source says for it, and a trace of it is gray. The table shows no market: **Show info**
has a Sources section with what each market and dataset says, when, and whether it counts, and the chart over the table says how many make the line and how
much they disagree at the cursor. The presets of kinds (Commodities, Currencies, Indices, Funds, ETFs, Certificates) and All take every market (Commodities not what is only held in hand, which is Physical's); **Nasdaq Helsinki** and **Physical**
are the exception, a preset of one market, and show what that market says: its own prices, and only its own.
On a wide display (140 columns or more) five presets have more columns before the trace: **Turnover**, what the datasets that count traded over the chosen period, in the row's currency (volume times close, added up over the period's bars, as the
high and the low are; empty for a row not priced in a currency or whose bars do not reach back over the period) (Commodities, Nasdaq Helsinki, All and the Watchlist), and the size of the issue: **Mkt cap**, a company's market value (Nasdaq Helsinki, All and the
Watchlist), and **Net assets**, a fund's (Funds). Both are the number of shares (units, for a fund) kept for the instrument times the row's price now, so
they rise and fall with the price between the times a provider says anything. The number of shares comes from the provider's page of the company (asked for
300 at a time); a fund does not say its units, so they are its net assets over its NAV at the time its list says them. Short numbers (1.23M, 4.56B, 45.6k), empty
where a row has no number of shares. The presets of currency pairs, indices and physical metals have neither, and a narrower display hides them. A sort by
one of them stays where the next preset has it and is dropped where it has not. Funds of the providers' own lists (not Nordnet's) have no units yet.

The sources fill the table on a thread of their own. The table follows as the data arrives, a few times a second at
most, and reads only the rows it draws, so it stays quick with tens of thousands of rows.

`i` (or **Show info** in the row menu) shows everything known about the row, including the latest news of its
instrument, its markets and their countries.

## The period and charts

The **Change** column and the trace beside it always show the same period, and the headings say which
(`Change 3m`, `3 months`). The periods are `1d 1w 1m 3m 1y 3y 10y`; they are shown at the right end of the top row
(where there is room) and a click chooses one. The period is the same for every row and both contexts, is kept while
the program runs, and starts at three months.

- The change is the last price against the period's first (for the day, the previous close).
- Beside the change are the period's **low** and **high** (`10y low`, `10y high`), in the row's price unit (a rate in per cent), sortable and
  blank where not known. They come from the bars of the period where there are some (with the last price, so the price is always inside them), and
  before that from what a provider says (the day's range, Yahoo's 52 weeks for the year). On a display narrower than 110 cells the two columns
  are hidden, and the other columns are narrower; from 140 cells the trace is wider.
- For a rate (a row quoted in per cent, such as Euribor or €STR), the change is the difference in basis points.
- The colour is the sign of the change.
- A row with no bars for the period shows no number and no trace.
- The rows on screen load what the period needs, and load it again once it is old.

**Charts.** Click a row's trace, press `Enter` with the cursor on it, or press `c` to show the trace of the period as
a large chart over the dimmed screen. The line has the colour of the period's change (brighter where more was traded,
as in the table), the values are on the left and the first and last dates under it. A cursor reads the date and the
value under it: `Left` and `Right` move it, `Page Up`/`Page Down` by a tenth, `Home`/`End` to the ends, and so does
the pointer. `Esc`, `Enter`, `q` or a click outside the chart close it. (The chart is cellui's `ChartModal`, the
same line chart as the table's traces.)

The chart is drawn on a time axis: each bar's close is at the end of its bar, and the current price is the last point, at the time the
source gave it (the end of the last bar where it gave none), so a price a minute after a bar is a minute long and a gap in the data is as wide as
the time it spans. A price in the bar that is still forming replaces that bar's close. A stretch up to three bars long is joined with a solid line;
a longer one is solid only where the series shows it is how it goes (a night, a weekend or a holiday: the weekend is taken out first, unless the
series trades it, and the same closure must happen elsewhere in the series). Any other is **missing data** and is drawn dashed and dim, with a dot
at the price where it is the last one, and the reading says "no data for 6 h before". A history shorter than the period is that part of the
chart at its right end, as in the table, and while the history is on its way the chart says "Loading history..." and is built again when bars arrive.
Because it judges from the series alone, a closure that happens once in it (a lunch break in a single day of bars, or the one night between two
sessions) is shown as missing.

## The row menu

At the end of each row is the **≡** button. Click it, or move the cursor onto it with `Right` and press `Enter`
(`row-menu` does the same from the palette). It lists:

- **Show info**
- **Buy** and **Sell**: only on a row that can be bought, that is one with a price on a real market or a fund priced by its company.
  A row whose prices are all on no market (an index, a spot price, a currency pair, an interest rate) cannot be bought, and `buy` and `sell` from the
  palette say so. Gold, which the London Bullion Market prices as well, can be. You buy the row, not a market: what you bought on two markets is one position.
- **Put on the Watchlist**, or **Take off** it if the row is on it.

A row of the Portfolio context always has Buy and Sell, and **Show transactions** instead of the list entries.

## Portfolios

A portfolio is what you hold: positions in instruments you bought, valued at the prices the program has.

**The Portfolio context** has one tag per portfolio (one is shown at a time; there is no "All"). Its table has a
row per position: symbol, name, quantity, average cost, price, value, weight, P&L, P&L %, and the change and trace of
the period. The value is in the portfolio's currency. Where a position has no price or exchange rate, it is shown in
its own currency, left out of the total, and the heading gets a star.

**Buying and selling.** Buy and Sell (from the row menu or the palette) open a form: portfolio, quantity, price (the
last price is offered), date (today), fee, note, and a live total. `Tab` moves between fields, `Enter` accepts and
`Esc` cancels. A sell of more than is held is refused as you type. Your first buy, with no portfolio yet, offers to
make one.

**Show transactions** (a row of the Portfolio context) lists what was done with that position: date, buy or sell,
quantity, price, fee, total, how many were held after it, and the note, in the order they are applied (by day, the
buys of a day first). A transaction that cannot be applied (a sell of more than was held) is red and says why. The
list is read-only for now.

**Undo and redo** cover trades and new, renamed and deleted portfolios, for the current session.

The portfolios are kept in `portfolios.sqlite` (see [Where data is kept](#where-data-is-kept)). Remaining work is in
[plans/portfolios.md](../plans/portfolios.md).

## Lists and the Watchlist

The **Watchlist** preset shows the rows you put on it. A list member is one row, an instrument in a unit, whichever markets and datasets
say it. Lists are kept in `portfolios.sqlite`, and `undo` takes a change back.

To add another list, add a line to `kLists` and a preset in `src/Browser.cpp`; the menu entries and the
`add-to-<list>` and `remove-from-<list>` commands follow.

## News

The News context lists news, newest first: a time (UTC), a kind, the headline, what it is about (an instrument, a
market, a country, or nothing) and the dataset it came from. Its tags are presets: all, press releases, analyses,
news and general (about nothing in particular). `i` shows an item with its link and what it is about.

An item is identified by its dataset and the dataset's own id: two datasets with the same story show it twice.

## Top performers

The Top context is a page of **cards** where the table is: for every period (1 day, 1 week, 1 month, 3 months, 1 year,
3 years, 10 years) a heading, an empty row, and then the cards of the groups that rose most over it, best first, as many as
fill a row of the width (so a wider screen shows more), and under them a row of the ones that fell most, worst first. A heading's note says what the cards are the best of ("of 1204":
the groups that have a number for that period). The tags are the same presets as in Markets; each has a command (`show-top-all`, `show-top-etfs`, ...). A rate is never ranked with prices.

A card has the instrument's name, its ticker and where, the line of the period, the price and the change, in the colour
the table uses. **Where** is how the numbers were made: a card of a preset that is every market's is the group's, what
the markets and datasets say together (the median of three or more, as a row of Markets), and says "3 markets" when
there are several; a preset of one market (Nasdaq Helsinki) is that market's own and names it.

The arrows move between cards (Up and Down by row, on to the next period from the last row), `PgUp`/`PgDn` by a page,
`Home`/`End` to the first and the last card, the wheel scrolls without moving the cursor. `Enter` or a click opens the
large chart of the card's line (Up and Down there go to the next card of the period), `i` shows its info. There are no
period tags in this context: every period is on the page, and `next-period` says so.

The history of the cards' datasets is loaded for the periods they are shown in, so a longer period fills in as the
bars arrive; until then it is ranked by what the sources have said of it.

## Data sources

Each source runs on a thread of its own. With no `--source`, these run: `nordnet`, `yahoo`, `spfb`, `ecb`, `goldprice`,
`gold-api`, `physical`, `sifter`, a `funds:NAME` for every schema in `data/funds` and a `metals:NAME` for every schema in `data/metals`. `--source` chooses instead: one
name, or several separated by commas.

| source | what it gives |
|---|---|
| `nordnet` | the market data: shares, ETFs, funds, certificates, indices, currencies and more, with their own discovery |
| `yahoo` | daily candles, dividends and splits for the [instrument list](#instrument-lists). It runs beside the others as a dataset of its own (not a fallback): its rows appear at once on the first start, and it loads the data of the rows on the screen first and the rest slowly |
| `spfb` | daily Euribor rates from the Bank of Finland |
| `ecb` | the euro short-term rate (€STR) from the ECB |
| `goldprice` | [spot prices](#spot-prices-of-metals) of gold, silver and copper |
| `gold-api` | [spot prices](#spot-prices-of-metals) of metals and two coins |
| `physical` | estimated prices of [physical metals](#physical-metals) |
| `sifter` | NAV history of the Sifter Fund's PA, PB and PI share classes, no key |
| `funds:NAME` | a fund company described by `data/funds/NAME.json` (shown under All) |
| `metals:NAME` | the daily prices of metals from a provider described by `data/metals/NAME.json` (the schemas that come with the program are `kar` and `tavex`) |
| `market-server` | the [market-data server](market-server.md#in-the-app): every instrument and bar it has, and nothing from the providers. It runs alone |

### Instrument lists

The Yahoo source has no discovery, so its instruments are one list on disk, `data/lists/instruments.csv`: the ordinary shares and ETFs of
the stock list the program was built from (certificates, funds, preferred and over-the-counter shares are left out), the currency pairs and a
few indices. There is one row for each (ISIN, market): an instrument that trades on several exchanges has a row, and an edge, on each. The
list is sorted by market value, the largest first, and is only as long as its last build got (see below).

Each row has ten fields:

1. `kind`
2. `base`
3. `quote`: what one unit of `base` costs in `quote`
4. `name`
5. the ticker Yahoo uses
6. the ISIN (only a currency may lack one)
7. the market's code (ISO 10383, such as `XLON`), on every row; `XXXX` (no market) for an index or a currency pair
8. `cap`: the market value in US dollars, only an order (0: not known; for an ETF the fund's assets)
9. `price`: the last price in `quote` when the list was made
10. `time`: the instant that price is of, in UTC, `YYYY-MM-DDTHH:MM:SSZ` (what Yahoo gave as the time of the last price)

The price and its time are the row's own and say how old the price is; nothing reads the file's time. A list the loader finds wrong is
refused with the file and the line: an unknown market, a wrong ISIN, a ticker or an (ISIN, market) twice, a price that is not a positive
number, a time that is not a time (a day alone, or a time with an offset, is one).

**How the Yahoo source uses it.** On the first start (the store has no Yahoo edge once its summary files have been read) every row
becomes an edge at once, with its old price as the price and its own time as the time: a row with an old price, and no request. After
that the store has them, and the other sources' prices win over an old one. The rows on the screen (and the screen after and before) are
loaded first, one request each, and then the whole list slowly, the currency pairs and indices first and then the largest, about four requests a second in all and at most 2,000 a
pass, a pass every six hours; a row is loaded again a day after it was. A refusal (403, 429) stops it for the session, and a ticker Yahoo has
nothing for is not asked again that session. `--market MIC|NAME` (repeatable) keeps only that market's rows and `--lists DIR` reads
another directory.

`tools/lists/build_instruments.py` makes the file. It takes the instruments from a stock list that has ISINs and market values, finds each
ISIN's Yahoo listings by Yahoo's search, maps each exchange to its code (a table in the script; an exchange not in it is left out and
counted in the report), checks the ticker against the chart (one with no price in the last two weeks is left out) and takes the price and its time
from that answer. The run takes hours and can be stopped and started again with the same command: it keeps its work in
`~/.cache/stocks/instruments.jsonl` (`--checkpoint FILE`) and writes the list every 200 instruments and at the end.
A run asks again for an instrument that had a listing left out for an exchange the table has by now. `--check-mics FILE` checks the table's market
codes against the ISO 10383 database (a CSV) and against the markets the program knows.

### ISINs

An instrument whose source gives no ISIN (zinc, lead, some indices, the coins, the physical metals) gets one from
`src/source/KnownIsins.h`: the real ISIN where there is one, otherwise one of ours (`ZZ…`, numbered). The file's head
says how to add one, and it does not compile with an invalid or repeated ISIN. A row with no ISIN is not kept, and
the status line says so.

The first column of a row (the **Base**) is never a market's or a dataset's symbol: a thing listed on several markets or given by
several sources has one symbol for each, every adapter takes its own for universal, and none can know. It is the instrument's
**universal ticker** (`XAU`, `BTC`, `SPX`) where the program knows one, else the instrument's key: the ISIN, or a currency's code. The
tickers are one table of ISINs in `src/model/Tickers.h`, kept by hand; no adapter says one. A share has no universal ticker, so it shows
its ISIN; the listing's symbols are in **Show info**, member by member.

### Spot prices of metals

Two sources give them, each as its own dataset with its own row for the same instrument. The rows are never merged;
what reads a spot price picks one (see [Physical metals](#physical-metals)).

- **`goldprice`** ([goldprice.dev](https://goldprice.dev), no key) asks for gold, silver and copper in one request,
  in euros and dollars. It also has daily bars: the last 30 days of gold, silver and copper in dollars (the free plan has no
  more, and none in other currencies), which the month and quarter periods show as a trace. The 1, 3 and 10 years read weekly
  bars, which the API has none of: they are made of the daily bars the store keeps, so the history grows with every load
  (load at least once a month, or a gap is left), and a longer history from another source or a paid plan joins it. Its prices
  are 15 minutes late.
- **`metals:NAME`** (no key) reads the daily prices of metals from the provider that `data/metals/NAME.json` describes: where to ask, what for, and how the days are
  told apart. The first load asks for ten years, one price a day (or an open, high, low and close), and writes the daily bars, the weekly bars made of them (the 3 and 10 years read
  weeks) and the last price; the loads after it ask only from before the last day the store has (two weeks, or what the schema's `overlapDays` says), so that the data used stays small. An answer whose bars are not daily
  is not written, and the message says what they were. The schemas that come with the program:
  - `kar`: gold, silver, platinum and palladium in dollars on the LBM, whose price the fix is (the metal is one row with the other prices of it, and a daily fix is left out while a faster price is live), and rhodium, which has no fix, on no market; one request has every metal, from
    November 2019 (rhodium from 2021, gold in dollars from December 2020), one price a day. The same page gives euros, kroner and kronor, but those are the dollar's price converted
    with an exchange rate, and are left out.
  - `tavex`: gold, silver, platinum and palladium in dollars on no market, one request for each metal. The provider has hourly bars for the last month only and daily bars
    for ten years, so the first load asks for the daily history and then for the last 28 days in hours, and a load after it asks for the hours alone (one request, from the day before the current week began: the days since the last load and the current week are all that has changed): the days and the weeks are made of the hours, and the hourly bars themselves are written (the store keeps a week of them). A provider's day runs from 15:00 to 15:00 UTC
    (`dayBoundaryHour`), so a bar is of the day it ends on (the one that starts on a Sunday evening is Monday's), and the few hours of a Friday evening are Friday's. A day made of
    hours is the provider's own daily bar, to the cent. Where the hours do not reach back to the store's last day (a long time since the last load), the daily history is asked for
    from that day too.
- **`gold-api`** ([gold-api.com](https://gold-api.com), no key) lists its symbols (gold, silver, platinum, palladium,
  copper, Bitcoin and Ethereum) and asks the price of each in euros and dollars. The metals are in the Commodities
  preset and the coins in Currencies, beside the currency pairs (on a terminal without pictures their icon is ₿ or ⟠); all are in All. Its prices
  are quotes only: it has no history, so it writes no bars. The API takes prices from several providers and
  cross-checks them but does not guarantee them: verify a price before a financial decision.

These are spot prices and cannot be bought. A price is for the unit in the row's name: metals per troy ounce
(`Gold, per troy oz`), copper per metric tonne (`Copper, per tonne`; gold-api quotes it per pound and it is
converted), a coin per coin.

### Physical metals

`physical` estimates the price of metal held in hand, off exchange (market `Off exchange`, XOFF; dataset
`Estimate`), so it can be bought and sold like any other row:

- **Gold bar (1 g fine)**, held by the gram
- **Gold coin (1 oz fine)**, held by the troy ounce
- **Platinum bar (1 g fine)**, a sample

The price in each currency is the metal's spot price (per troy ounce) × the fine weight of a unit × a bid factor,
and a holding is valued at that, so the premium paid shows as a loss at first. The spot price used is the newest
quote; among those of the same day, the first source that `data/physical/items.csv` names (goldprice.dev before
gold-api.com), so when one stops answering the other is used.

**The bid factors in `data/physical/items.csv` are guesses, not any dealer's**: edit them to match your dealer. Add a
row there for other items (silver, scrap gold). The rows are in the Physical preset and in All. The price in the buy
form is yours to change. A dealer's real bid and ask list is planned ([plans/quotes.md](../plans/quotes.md)).

## Commands without a screen

`--ui line` reads one command per line. On a terminal the line is edited where it stands (history, Tab completion); from the keyboard
of a teleprinter or from a pipe it is plain. A terminal that cannot be addressed (`TERM=dumb`) starts it without being asked.
The output is plain text, wrapped to `COLUMNS`. `help` lists the commands, `help NAME` gives a command's arguments and an example.
End with `quit` or end of input. `--ui headless` has no input.

Every command that works on the screen is the same command here. A command given arguments never opens a form: it checks them
and says what is missing or wrong, and writes nothing until they are right. Words are separated by spaces, a name with spaces
is quoted (`"Retirement fund"`), and an option is `name=value`.

| command | |
|---|---|
| `show-portfolios`, `show-portfolio [NAME] [period=P]`, `show-transactions [NAME] [INSTRUMENT]` | the portfolios, one portfolio's holdings and value, its transactions |
| `show-info INSTRUMENT`, `show-history INSTRUMENT [period=P] [rows=N]`, `show-source-status` | an instrument's details, its closes over a period (in place of the chart), the data sources |
| a preset such as `show-nasdaq-helsinki [period=P]`, `show-top-nasdaq-helsinki [count=N]`, `show-all-news [count=N]` | the preset's table as text, its top performers, the news with source, date, title and URL |
| `new-portfolio NAME CURRENCY`, `rename-portfolio OLD NEW` | |
| `delete-portfolio NAME [confirm=NAME]` | without `confirm=` it says what would go and deletes nothing |
| `buy`/`sell PORTFOLIO INSTRUMENT QUANTITY PRICE date=DATE [fee=] [note=] [quote=] [market=]` | records a transaction in the ledger (no order is placed anywhere); the date is `YYYY-MM-DD` or `today` and is never assumed |
| `add-to-watchlist INSTRUMENT`, `remove-from-watchlist INSTRUMENT` | |
| `undo`, `redo` | take back or make again the last change |
| `about` | what the program is and where its licences are |

An INSTRUMENT is an ISIN, a ticker, a market's symbol or the exact name. A word that names several instruments is refused with the
candidates listed; `quote=CURRENCY` or `market=MIC` picks one. Nothing is chosen by order.

    buy "Retirement fund" FI0009000681 100 4.23 date=2026-12-01 fee=2.5 note="first lot"
    show-portfolio "Retirement fund" period=1y

Commands that only make sense on a screen (focus, full screen, the row menu, the chart) say so and, for the chart, point to `show-history`.

## Command-line options

    build/stocks [--ui auto|terminal|window|vulkan|line|headless] [--theme original|dark|light] [--source NAME[,NAME...]]
                 [--market MIC]... [--lists DIR] [--market-server URL]
                 [--facts FILE | --no-facts] [--portfolios FILE | --no-portfolios] [--summaries DIR | --no-summaries]

| option | |
|---|---|
| `--ui` | the terminal or a window; `auto` tries `vulkan`, `window`, then the terminal (the window needs cellui built with GTK; `vulkan` is a window on a Vulkan device, in builds with SDL3; `dumb`, `line` and `headless` have no screen, see [Commands without a screen](#commands-without-a-screen)) |
| `--theme` | the colour theme |
| `--source` | the data sources (see [Data sources](#data-sources)) |
| `--market MIC\|NAME` | load only this market from the instrument list, by its code or its name; repeatable |
| `--lists DIR` | read the instrument lists from another directory |
| `--market-server URL` | where the `market-server` source finds the server (default `http://127.0.0.1:8080`; else the environment variable `STOCKS_MARKET_SERVER`) |
| `--facts FILE`, `--no-facts` | another facts file, or none |
| `--portfolios FILE`, `--no-portfolios` | another portfolio file, or keep portfolios for the session only |
| `--summaries DIR`, `--no-summaries` | another summaries directory, or none |

## Where data is kept

All in the user's data directory unless an option says otherwise:

| file | holds |
|---|---|
| `facts.sqlite` | what the sources say about instruments, markets and datasets (names, icons, a market's country). A cache: the sources rebuild it. |
| `summaries/<dataset>.sqlite` | per dataset, what the tables and portfolios need of each price: the last price, bid and ask, and the bars behind each trace. A summary, not the full history, which stays in memory. |
| `portfolios.sqlite` | your portfolios and lists. Your own data: never written to the cache, and a source cannot write to it. |

Because of these, the program opens at once and shows every price as the last run left it, even with no network. The
facts and prices are read on a thread of their own (what your portfolios hold first), and each trace appears when its
data has been read.

There are no migrations. A file of another schema is moved aside (`.old-<time>`) and a damaged one to
`.bad-<time>`, never emptied in place; the status line says so. If an instrument's ISIN changes under transactions
you typed in (as the gold bar and coin did when `src/source/KnownIsins.h` replaced their hashed ISINs),
`tools/rekey_isin.py` moves them.

The data the program ships with (`data/lists`, `data/funds`, `data/metals`, `data/physical`) is looked for in the current
directory's `data`, beside the program (the build directory has a copy), in `share/stocks` beside the program's
directory (`cmake --install build --prefix PREFIX` puts it there) and in the source tree.

See [plans/data-model.md](../plans/data-model.md) ("The summary") for the design.

## Tests

    cmake --build build -j
    ctest --test-dir build --output-on-failure

- `stocks_tests` drives the browser on a test display (no terminal or window): keys in, what it shows out. A test
  fails for a command without a description: define every command with one
  (`app.commands().define(name, description, fn)`).
- `market_tests` (only when configured with `-DSTOCKS_BUILD_SERVER=ON`; the server is not part of the application's build) tests the market-data server on SQLite files, and on MariaDB where `MARKET_TEST_DB_USER` (and
  `MARKET_TEST_DB_PASSWORD`, `MARKET_TEST_DB_HOST`, `_PORT`, `_SOCKET`) name a user that may make and drop schemas
  `market_test_*` and `stocks_test_*`. They say SKIPPED where it is not set.

CI builds on Linux (x86-64 and ARM64, with the GTK window; x86-64 on Ubuntu 26.04, with the Vulkan window), macOS and Windows, and runs `ctest`.

On macOS (native, Apple clang, Homebrew) the job builds the server too and runs `stocks_tests` (the browser on the test display), `stocks_commands_without_screen`, `market_tests` on SQLite only (no MariaDB there, so those parts say SKIPPED), the benchmark smoke tests and the command-line checks. No window or terminal is opened.

On Windows (native MSYS2 UCRT64 with MinGW-w64 GCC, not MSVC or cross-compiled) the job builds the application, without the server, and runs `stocks_tests` (the browser on the test display), the benchmark smoke tests and the command-line checks. `stocks_commands_without_screen` is not run there (it needs a POSIX system). The Win32 window is compiled, but no window is opened: the hosted runner has no desktop.
