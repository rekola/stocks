# Data model

Status: built as an immutable persistent store (`src/model/`: `Types.h`, `Store.h`, `MemoryStore.cpp`, tests in
`tests/ModelTests.cpp`). The table shows what the store holds, filled by a data source (or made-up data) on a thread of its own.
The order book and a universal scraper are not built yet.

## Goals

- One in-memory model that the table, later the charts and the prediction
  models all read, filled by any number of data sources.
- Facts from different sources about the same thing live side by side, with
  their origin, and are never silently merged or overwritten.
- Prices belong to no currency: a price is the exchange rate between two
  instruments, so stocks, commodities, currencies and indices need no special
  cases.
- In memory first. A server (`market-server`, [server.md](server.md)) now runs the same
  sources on the same `Store` and keeps it in its database, and the application can read
  it over the API instead of loading anything itself, so the model sits behind an
  interface (`Store`) that a server-backed store can implement.

## The graph

**Nodes are instruments**: a company's share, a currency, a commodity, an
index. An instrument has an id, a symbol, a name and a kind. A currency is an
instrument like any other, which is what lets Forex be currency to currency.

**Edges are between two instruments.** An edge `base -> quote` says "one unit
of `base` costs this much `quote`" (NOKIA -> EUR, EUR -> USD).

**The key of an edge** is `(base, quote, market, dataset)`:

- **market**: the same instrument can be listed on several markets with
  different prices. A market is its own small record (id, name; later its
  currency, calendar and time zone).
- **dataset**: where a fact came from (a provider, a file, a prediction model).
  Because it is in the key, two sources that disagree about the same pair on
  the same market both stay; nothing is merged on write.

## What hangs on the keys

**Decided: one series per key**, never one object per bar.

On an edge key (a price of something):

- **Candles**: time-ordered series of OHLCV bars, one bar per start time. **The
  resolution is not part of the key**: an edge has a series for each resolution it has
  data in (5 minutes, 15 minutes, an hour, a day, ...), the same edge with its data in
  different forms, each as the provider gave it and none derived from another. A bar
  at a time already in the series replaces it, so corrections, and today's bar kept up
  to date, need no special path.
  **Time.** An instant is whole Unix seconds, UTC (never milliseconds; where whole
  seconds are not enough, as for order books, floating-point seconds). A resolution is
  a code (`Resolution`: `Min1` to `Hour4`, `Day`, `Week`, `Month`, `Quarter`), not a
  length: days, weeks and months are not fixed lengths. The key of a bar is a number, as
  in the legacy platform. **Intraday bars are keyed by their slot number**: the UTC
  seconds of the start divided by the length of the resolution, rounded down (the hour
  number is the UTC seconds divided by 3600). The **date resolutions are keyed by a
  date, as a day number** (the absolute day number of the proleptic Gregorian calendar,
  1 = 1 January of the year 1, as in Date::Calc's `Date_to_Days`; `Dates.h`): a daily bar
  by its trading date, a week, month or quarter bar by its first day (a Monday for a
  week; absolute week numbers are to come from the day numbers, and months and quarters
  have no numbering yet). A daily bar is not an instant, and providers' midnight stamps
  on them are only markers of the date. A bar that does not start on a slot boundary
  (hourly bars on US exchanges start at :30 at some providers) cannot be keyed by its slot without
  losing its offset: an open question, see server.md.
- **Order book snapshots**: the bids and asks standing at a moment (price and
  size per level), time-ordered. Kept apart from candles because they are a
  different kind of fact, but under the same key. Quotes carry information even
  when nothing traded. The best bid and ask alone, for the many edges with no depth, and bars of them
  that join the candles by time, are planned in [quotes.md](quotes.md).

**News** is one more kind of fact, kept per dataset and about any nodes. An item is its dataset
and the dataset's own id for it (what it is, so saying it again changes nothing and the store never
replaces one by another: a dataset that gives duplicates under different ids cleans them up itself, and
two datasets with one story have two items). It has a time, a headline, a body (the preview) and a url, a list of
the nodes it is about (instruments, markets, countries, any node: none for the news of the world, which
needs no node of its own) and attributes: its `kind` in the common vocabulary (`press-release`,
`analysis`, `news`, as an instrument has its kind), the dataset's own `type`, `agency`, `language`. A selection of
the news is made as one of the instruments is, by what it says under a predicate (a preset), and the
newest first is the order. A country is a node (key kind four, its ISO alpha-2 code).

On an event key `(instrument, dataset)` (something said about the company itself, so it has no market
or quote currency):

- **Corporate actions**: the ex-date, a kind (`Split`, `Dividend`, `Other`), a
  value (new shares per old for a split, amount per share for a dividend), the
  currency instrument of a dividend and a note. Same time and kind replaces.

Both are facts for the prediction models as much as for the screen, so they sit
in the store as data, not as annotations on the table.

Later: predictions from the machine learning models, as their own datasets on
the same keys.

## What the application shows

**A preset is a selection of rows**, a row being a group `(base, quote)` (`GroupKey`) and its *members* every edge of it, whatever market
and dataset: the row's price, change, high and low and trace are made of them by `combine` (median of three or more, mean of two, the one), a member
of the fastest kind that has a price (`Timeliness`: realtime, delayed, daily, a fact of the dataset; never mixed), and in the kind one that is behind the newest by more than its window (a minute realtime, an hour delayed) left out while the newest is live; where none is live (every market closed) they all count, within `kClosedWindow` (four days) of the newest. What a period says (change, low, high, trace) is made of the members that count and have it, and where none has, of the fastest kind of the others that does (a realtime price has no history). A dataset that says nothing of its timeliness is *unknown*: never left out for being of another kind. A preset of kinds (or none) takes the groups (Commodities not those only on XOFF); a preset that
names a market takes the groups with a member there and only that market's members count. The quote currency is in the key: prices are not
converted, so a share in euro and in kronor is two rows. Built (plans/instrument-rows.md).

Today a preset is one market by name (or All), the simplest selection, and it will not stay the only one. The ones to expect:

- **A set of markets.** "Commodities" is the commodity markets together (the futures market of each exchange, and the spot-like
  ones), a regional preset the markets of several countries, All every market.
- **A filter** on the edges of those markets: by the base instrument's kind or type (every commodity, wherever it trades), by the
  country of the market, by the dataset.
- **The user's own preset: the edges she follows.** Built as **lists**: a list is a code (`watchlist`; the application's `kLists`
  names them) and the groups she put on it, kept as `(list, base, quote, market)` rows in the user's own file
  (`portfolios.sqlite`, table `list_members`), beside the portfolios and never in the cache. The membership is of the **group** (`GroupKey`: market, base,
  quote, whichever datasets say it), the row she sees, and not of the instrument: NOKIA on the watchlist puts every dataset's NOKIA
  on that market there, and does not put NOKIA on another market; a group can be on any number of lists; and no source, which says what a dataset says of a listing, can write over it. (An
  `is-on-list` fact on the instrument would show every market and dataset of it, take a predicate per list because a node has one
  value per predicate, and live in the cache, which starts over with the schema; a list on the `Listing` would be a dataset's
  word for what is hers.) A row is put on a list, or taken off, from the menu button at the end of the row (`add-to-<code>`,
  `remove-from-<code>` as commands), undo takes either back, and a preset with a `list` shows the members that are rows. A new list
  is a line in `kLists` and a preset that names it. Not built: one instrument on a list whatever the market (a derived view of the
  edges whose base is on it, if wanted), and the lists on a server.
- **A combination**, such as what she follows together with everything in a preset.

A preset is then data and not code: a name and a selection (markets, filters, a list of edges), read from a file; the built-in ones
are a file that comes with the program, and hers is another. `Snapshot::edges(market)` becomes a selection that gives the edges
of several markets (`edgeMarkets()` is where it starts), and the table is told what it shows by `Quotes::follow` as now.
Open: how a selection names "these markets", by a list of names or by a fact on the market ("group: commodities"). A fact keeps
the preset file short, but then whose fact it is (which dataset says that a market is a commodity market) is the statements
question in `server.md`.

A row needs the instrument's symbol and name, the dataset, the latest price (the edge's quote) and
the change over the period shown and the trace of recent closes (both from the edge's queue: see "The summary"). An edge is
a row once it has a last price or a daily queue, and one restored from disk with none of its data in memory is a row. A row is a **group**: the edges that differ only in their dataset (`GroupKey`, `model/Group.h`), with the price, the change and the
trace made from the members that count (the median of three or more, the mean of two; a member that has said nothing for four days, or whose dataset is switched off, does not count). The store keeps the edges apart; only the readers combine. The row's identity is the group key.

## Store and snapshots

**Decided: the store is an immutable, persistent value** (`immer` vectors and
maps). `Snapshot` (`src/model/Store.h`) is one version of everything: it never
changes, copying it is cheap, and a write makes a new snapshot that shares almost
all of its storage with the one before. A reader takes `store.snapshot()` once
and reads it as long as it likes, with no locks, and sees one consistent world.
`Store` is the write side and the source of snapshots; `makeMemoryStore()` is
the in-memory one, and a server-backed store would hand out snapshots too.

- Writes: `addInstrument`/`addMarket`/`addDataset` (by symbol or name: the
  record already there is returned), `appendCandles`, `appendBooks`,
  `appendNews`, `appendActions`. Writers take a lock one at a time and
  publish the new snapshot with one pointer swap; `snapshot()` never waits. A
  write that changes nothing publishes nothing, and each one that does makes the
  next `version()`.
- Reads on a snapshot: lookups by id and name, `edges(market)` (keys with
  a quote, a queue, candles or a book in a market), `candles(key, resolution, range)`,
  `lastCandles(key, resolution, n)`, `resolutions(key)` (the resolutions an edge has; these read the data),
  `quote(key)`, `queue(key, resolution)`, `coverage(key, resolution)`, `queues(key)` (these read the summary),
  `books(key, range)`, `bookAt(key, time)`, `news(query)` (a time range, a node, a selection, newest first), `actions`, and
  `events(instrument)` for the datasets that have actions for an instrument.
- Series come back as `Seq<T>` (an immer `flex_vector`): slices share storage
  with the snapshot, and a reference into one is valid as long as it is held.
  Time ranges are half-open `[from, to)`, in seconds or in day numbers as the series is keyed.
- Appending at the end of a series is effectively constant time; a correction or
  late item in the middle is logarithmic. Tested with readers and writers on
  several threads, and clean under ThreadSanitizer.
- The UI takes a snapshot per refresh. The writer tells it that a new version
  exists through cellui's `ThreadInbox`; the UI never waits on the store.

## What is kept between runs

The node attributes (what the sources said of instruments, markets and datasets: names, icons, share counts, a market's
country) are kept in a local SQLite file, so a restart shows what an earlier run was told. Only these: the edges, the bars and
everything else on them are not kept, and there is no server in this step.

- **A fact** is `(node, predicate, value, updated)`. `updated` is when a source last *said* it, whether or not the value
  was the same as before, taken by the store where the write happens (UTC, milliseconds), and only to within the recheck
  interval (`StoreOptions::recheck_interval`, an hour by default): a value said again that was last said less than the
  interval ago changes nothing at all, so a refresh that repeats thousands of facts every few minutes writes none of them;
  an older one gets the time of the write. A changed value is written at once. It is not when the value last
  changed: the data is loaded too seldom to know that, so no such claim is made. `Snapshot::attributes()` and
  `Snapshot::fact()` return it (`Attribute::updated`); `Attribute` equality ignores it. A write of an unchanged value that is
  older than the interval moves `updated` and makes **no new version**, so nothing that watches the version (the table) wakes; a changed value makes one.
- **A node is named by its key** (`src/model/NodeKey.h`, see "Node keys"), the same number in every run, so the file
  needs no matching up: a fact is kept under the key of its node. A node is what is said of it, and a node that has no
  edge is simply not shown by anything.
- **Restoring** reads the file into the store before the sources run: the facts are the node's facts, found by what they say
  (`findByAttribute`, `findInstrumentByIsin`, `findMarket`), and no version is made and no edge. A source that loads some
  predicates leaves the others as an earlier run left them, and a value said again with the same value changes nothing but
  its `updated`. A source that looks a node up before it says it (a currency by its symbol) finds the restored one and does
  not say it again, so its `updated` stands.
- **No two markets share a MIC or an id at a source** (`isUnique()` in `NodeIdentity.cpp`). The store keeps the first and
  refuses the second, and nothing changes (no version). Each refusal is told once through `StoreOptions::notice`, which the
  program shows on the status line. A resolve that gives the MIC of one market and the id of another finds the first and
  does not take the id from the second: that is two records of one market, which only merging them would settle, and it is
  not attempted. A file that already says the same of two markets is told of when it is read, and the lowest key is the
  market. Not enforced in the file itself: a unique index there would fail a whole batch for one conflict, and would put the
  predicates into every backend.
- **Layers** (`src/model/`): `Facts.h` has the plain `StoredFact`/`FactBatch` and the `FactStore` interface (`loadAll()`,
  `apply(batch)`), which a server-backed store can implement instead. `FactWriter` takes batches from the store's writers
  and gives them to the `FactStore` on a thread of its own, so a write never waits for the disk: facts that changed go
  after a short delay, facts only said again wait up to ten seconds and go with other batches, one fact per key, so a source
  that says ten thousand known things again costs one transaction. The destructor flushes. `SqliteFactStore` (SQLiteCpp,
  behind `openSqliteFactStore()`, in no header) is the SQLite one.
- **The file**: one table `facts(node_key INTEGER, predicate, value, tag, updated)` keyed by `(node_key, predicate)`, WAL
  mode, a transaction per batch, the schema version in `PRAGMA user_version` (one schema, `kSchemaVersion`). A file of any other version, older or newer, has its tables dropped and is started over in place, in one transaction, and says so once; nothing is migrated.
  `value` has no declared type, so SQLite's own null, integer, real and text are kept as given (a real that is whole stays a
  real), a truth value is an integer with `tag` 1 and a link to a node the integer of its key with `tag` 2 (schema 5). An undefined number is not said, so it is not kept. A file that
  is not a database or is damaged is moved aside (`.bad-<time>`, with its WAL files) and
  an empty one started; where no file can be made the store keeps nothing and says so. Nothing throws out of `SqliteFactStore`.
- **The user's own file** is another `FactStore`, `portfolios.sqlite` (`--portfolios FILE`, `--no-portfolios`): the facts of the portfolio
  nodes and their transactions, routed by the kind of node, never in `facts.sqlite` and with a schema version of its own; see
  [portfolios.md](portfolios.md), "Persistence".
- **Where**: `--facts FILE`, else `facts.sqlite` in the user's data directory (`XDG_DATA_HOME` or `~/.local/share/stocks`;
  `%LOCALAPPDATA%\stocks` on Windows); `--no-facts` runs without. `makeMemoryStore()` with no argument keeps nothing, which
  is what the tests use.
- **Links.** A value may be a node: `NodeKey` is one more alternative of `Value` (`asNode()`), said and replaced like any
  value (a link to no key says nothing), and found by the same index as a text (`Snapshot::findLinked(type, predicate,
  target)`: who has this node as their `ceo`). In the file it is the integer of the key with `tag` 2 (`tag` 1 is a truth
  value), and the attribute viewer shows it as the name of the node it names, drawn as a link. No validity period, and no reverse
  index across predicates.
- **Not done**: any loader that writes new facts (they will be ordinary attributes through the same writes), and a rule for which source stands when two disagree beyond the one below.
- **Whose name and type stand**: an instrument's `name` and `type` are last said, so two sources or two listings with different
  words would take turns on every pass. The sources decide what they say, not the store: Nordnet says them from the home
  listing (the market whose `country` is the ISIN's first two letters) and from another listing only where none are said yet;
  Yahoo and the fund sources say them only where none are said yet. `kind` and `isin` are the same wherever they come from.

## The summary

**The summary is not the data.** The data is the series of bars a source writes (`Candle`, `appendCandles`, `Snapshot::candles()`): it
stays in memory only, exactly as written, and nothing persists or changes it; it is what charting and the prediction models will read,
with a store of their own. The summary is a separate record that the store keeps of each edge, for the tables, the sparklines and the
portfolios, and it is the only thing kept on disk about prices. No reader of the data reads a summary, or the opposite.

An edge's summary is its **quote**, its **changes**, its **highs and lows** and, for each resolution, a **queue**:

- The **quote** is the last price, the bid and the ask, and the one time (seconds, UTC) they are for. A provider that gives only a last
  price, or none, leaves the rest undefined.
- The **changes** are one number for each period (day, week, month, 3 months, year, 3 years, 10 years): per cent, basis points for a rate,
  undefined where not known. A source that lists returns (`setChanges`) gives them with its first list, so a table sorts by any period
  before a bar is loaded; a period whose queue is in memory and covers it is worked out from the bars instead, and kept in step as the
  bars, the quote or the close before the session change. They are kept on the disk with the edge.
- The **highs and lows** (`Ranges`) are parallel to the changes: for each period the highest and the lowest price, in the edge's price
  unit (per cent for a rate, points for an index; not a change), undefined where not known. A source that says its own (`setRanges`: Nordnet's
  day high and low from `price_info` and the indicator lists' price block, Yahoo's `regularMarketDayHigh/Low` for the day and
  `fiftyTwoWeekHigh/Low` for the year; no other field of any source is a range, and none is stretched to a period it does not cover) writes
  them, and only the defined numbers overwrite. A period the queues cover is worked out from the bars, with exactly the window and the feeds
  `periodView` reads for the change (`Period.h`), and overrides what a source said: the highest `high` and the lowest `low` of a candle
  queue's bars, the highest and lowest value of a value queue, **and the period's last price (the quote's) with them**, so the Price column is never
  outside the range beside it; a bar with no high or no low counts at its close (high = max(its high, its close), low = min(its low, its close); a bar with
  nothing defined says nothing); the day with no intraday bars is the daily bar of its day; a period with no bars and nothing said is undefined (the
  price alone makes no range). **The day is of one session**: intraday bars older than the day of the quote are not the day's, and give neither its range nor
  its change nor its trace, so a source's day range and `yield_1d` (a list says a newer price than the history has) stand until bars of the same session
  arrive; the change had the same fault (stale bars' previous close against a newer price) and has the same fix. They are recomputed whenever the bars, the quote or the queue change, as the changes are, and kept on
  the disk with the edge (`high_day … high_year10`, `low_day … low_year10`), so a table shows them before any history is loaded.
  **What was traded** (`Ranges::traded`) is kept beside them (`traded_day … traded_year10`): the sum over the same bars of each bar's volume at its
  close, in the quote currency, worked out from the bars only (no source says it), and undefined for a quote that is not a currency (points, per
  cent), for bars with no volume, and where the bars do not cover the period. A group's is the `combine` of its used members', not their sum, so
  two datasets that say the same trading are not counted twice.
- A **queue** is the bars that the periods using a resolution show: time-ordered, a bar at a time already there replaces it, a new time is
  pushed, and bars older than the window are popped from the old end. There is no downsampling and no base bar. The window is measured back
  from the *last bar* of that resolution, not from the clock, so the day's sparkline on a Sunday is Friday's session. How long it is is the
  provider's knowledge (`HistoryProvider::keep(Resolution)`).

Two packed forms are kept, little-endian, chosen by the kind the WRITER gives the queue (`QueueKind`, the last argument of
`appendCandles`, default `Candle`): a source that writes bars with an open, a high and a low (an index's too) writes `Candle`; one that gives one
value per bar says `Scalar` (Euribor, the €STR and its compounded index, a fund's NAV). Nothing infers it from the instrument's kind or from bars
that happen to have open = high = low = close. A queue that exists and is written with the other kind starts over with the new one, in memory
and in what the file has of it, and the two are never mixed (`schema 5` of the SQLite summaries, 2 of MariaDB's, started the queues of the old
rule over).

| record | for | bytes | fields |
|---|---|---|---|
| candle | bars with an open, a high and a low | 28 | `uint32 slot`, `double open`, `float high, low, close` (each the difference from the open), `uint32 volume` |
| value | one value per bar (a NAV, a fixing) | 12 | `uint32 slot`, `double value` |

`slot` is the bar's key as the model has it (a slot number for an intraday resolution, a day number for a date resolution). A volume of 0
is no volume, a larger one saturates at 4294967295 and a fraction is rounded; a bar with no open takes its close as its base, its high and low
are the differences from the close and its close delta is NaN, which says the open is undefined; an undefined delta is NaN. A value record is read back as a bar whose open, high, low and close are the value and whose
volume is undefined. A bar is read back as a `Candle` with the sum in a double, and `summary::normalized()` is what any bar reads back as, so
"the same bar again" is decided on the stored form: a refresh that brings the same bars makes no version and no disk write. A bar whose key
does not fit 32 bits, or with no close, is not in a queue (it stays in the data).

- **Layers** (`src/model/`): `Summary.h` has the plain records (`Quote`, `StoredEdge`, `StoredQueue`, `SummaryBatch`) and the interfaces,
  `SummaryStore` (one dataset: `loadEdges()` is every edge with its listing, quote, close before the session and the coverage of each queue
  — when it was fetched, the keys of its first and last bar, the count — in one query and no bars; `readQueue(edge, resolution)`; `apply(batch)`
  as one transaction) and `SummaryStores` (the store for a dataset's code, and which exist), which a server-backed store can implement
  instead. None throws: one that cannot read or write says so through its log and carries on. `SummaryRecords.h` has the two records and
  the rules for a queue's bars (`put`, `trim`, `fold`). `SummaryWriter` takes batches from the store and gives them to the stores on a thread
  of its own, so a write never waits for the disk: what is waiting is one row per edge and one blob per (edge, resolution), the last said, and
  the edges go after `delay` (200 ms: a quote is small) and the queues after `queue_delay` (a minute: a list that says every daily queue again every few
  minutes would write tens of megabytes each time, so what is said meanwhile is one write); the destructor and `flush()` write everything waiting. `SqliteSummaryStore` (SQLiteCpp, behind
  `openSqliteSummaryStore()`, in no header) is the SQLite one.
- **A queue put or merged.** A queue the store holds in memory is *put*, replacing the one in the file. One it does not hold (it is on the
  disk only, not read yet) cannot be replaced without reading it, so a source's bars for it are *merged*: the writer folds them into what is
  waiting for the same queue, and the SQLite store merges them into the blob on its own thread (the bars put in, the window cut from the last
  bar). The store therefore never reads the disk to say a bar.
- **The files**: one per dataset, `summaries/<dataset code>.sqlite` in the user data directory beside `facts.sqlite` (`--summaries DIR`
  chooses another directory, `--no-summaries` runs without). Tables `edges` (one row per edge: its base, quote and market as node keys; symbol,
  identifier, order book, type and name of the listing; last, bid, ask and quote time, NULL where not said; the close before the session and the
  day it was said for) and `queues` (one row per edge and resolution: kind, when it was fetched, count, keys of the first and last bar, a digest of the last bar's record, and
  the blob: a version byte, a kind byte and the records). WAL mode, the schema in `PRAGMA user_version` (2); a file of another schema is emptied
  and started over, a damaged one moved aside (`.bad-<time>`), with the same messages as the facts store. Writes use one connection and reads
  another, so a read never waits for a batch to be written.
- **Writes derive it.** `appendCandles` writes the bars to the data, as given, and updates the queue of their resolution: a bar at a
  time already there replaces it, a new time is pushed and bars older than the window are popped, the window being what the provider
  keeps for the resolution (`HistoryProvider::keep()`, handed to the store by `Store::setRetention()` when the loader is given the
  provider; for a source with none, the longest period `Period.cpp` lists for the resolution: a day for the intraday ones, a week for
  the hourly, a year for the daily and the weekly; an adapter that knows its requests says its own: the market-data adapter keeps a day of 5-minute
  bars, a week of hourly, three months of daily and a year of weekly). A resolution no period reads has no queue. The adapters write no summary: a source that has a price says it with
  `setQuote()` (an adapter whose lists give a price block says its last price, bid and ask and the tick time); a source that gives only bars still gives a price, since a bar
  newer than the quote sets the quote's last price to its close and its time to the bar's, and a bar older does not overwrite it. A
  bar's time is the start of its slot, or midnight UTC of its day; a quote's time is the tick's, so a list's quote of today stands over
  the bars of today. The newest quote says: one said with an earlier time than the quote there is left out.
- **What is read.** `Snapshot::quote(edge)` and `queue(edge, resolution)` (the decoded bars, oldest first), and `coverage()`, which
  says what the file has of a queue that is not in memory (when it was fetched, the keys of its first and last bar, the count). The table's
  price is the quote's last price; the change over a period is the last price against the first bar of the period's queue (there is no
  base bar, so it moves a little as bars are popped); the sparkline is the queue's closes and then the last price. What `Period.cpp` keeps
  of its rules is in "Periods" below. A row whose queue is not in memory shows its price and no trace until it is read.
- **On demand.** At start only `loadEdges()` is read, and a portfolio is valued from the quotes with no network. `Store::want(series)`
  (called by `HistoryLoader::want`, so by the path the Browser uses for the rows on screen and a margin) says which queues are wanted;
  those not in memory are read by a thread of the store's own, in batches, and published into the store as one write: a new version
  (the table redraws on a version, and a trace appears), nothing written back, and a snapshot already held keeps what it had. Reading
  a cell never waits for the disk. A bar a source writes for a queue that is only on the disk is kept beside it and *merged* on the
  disk by the writer, and when the queue is read what was said wins. The loader asks the summary before the network: a queue that is
  in the file, whose `fetched` is inside the provider's `lifetime` and which covers the period costs no request (`periodCovered()`, which reads
  coverage); the answer, which is data, feeds the queue as `appendCandles` derives it.
- **When it was fetched.** `fetched` is when a fetch last went through for the queue: it moves when bars change it and, to within the recheck interval
  (an hour), when a fetch brings the same bars, with no version and a write of that time alone, as a fact said again is. A queue is therefore not
  asked for again at every start on a day nothing moves.
- **The first refresh after a start.** The edges' queues are on the disk only, so bars said for them cannot be compared with what is there; the file keeps
  a digest of each queue's last bar (`QueueCoverage::last_hash`), and the last bar said again unchanged (what a list says every few minutes) is
  recognised by its key and digest and writes nothing. A fetch of many bars is merged; one for a queue in memory is compared with it.
- **Eviction.** Above `StoreOptions::queue_budget` (32 MiB by default: 48 bytes a bar, some 700,000 bars, where a screen of rows with a
  margin is a few thousand), the queues in memory that were wanted the longest ago are dropped, down to nine tenths of the budget; the
  quote of an edge always stays, the file has the queue, and what is wanted now (the rows on screen and the margin, which are the rows
  of a portfolio shown too) is not dropped from under the reader. A queue wanted again is read again. A store with no summary files drops nothing.

- **Periods** (`Period.cpp`, on the queues). A period reads the queues of the resolutions that feed it (`readsOf()`); where the rules
  are the same as before they work on the queue's bars, decoded to `Candle`s, and what changed is here:
  - *The last price* was the latest daily bar's close where that bar was as new as the series; it is now the quote's last price, which the
    store keeps at least as new as every bar it was given, and with no quote the last bar's close. The trace is the bars' closes alone: the quote is not a point of it, so a tick moves the price and the change and not the line. A daily
    bar is dated by its day, which is no time of it, so the newest word of a day is the source's quote (the list's, with its tick time) or a
    bar later in the day, not the daily bar.
  - *The base* is the first bar of the period's window of the queue: the month and the quarter are cut from the same daily queue (30 and
    90 days back from its last bar; the queue keeps 92), the week from the hourly one, the year from the weekly one. A period is shown only
    from bars that reach back within a third of it, as before. There is no base bar, so the change moves a little as bars are popped.
  - *The day* is the last session in the queue of the finest resolution that has one, whose bars are those of that session's UTC date
    (the queue's window of a day reaches into the one before), with the close before the session (`previousClose`, only for the day it
    was said for, kept on disk with the quote) as the base, else the last daily bar before the session. A session older than the
    daily queue's last bar is not shown. With no intraday queue the base is the last daily bar before the day of the price, where it
    was the previous one only when there were exactly two daily bars.
  - *A fund's NAV* is a bar of one value; its day and week are the quarter's queue as before.
  - *What the loader asks* (`periodCovered()`): whether the queues cover the period is read from their coverage (the key of the first and
    the last bar, which a queue on the disk has), not from the bars, so the first bar of the window is the queue's first.
- **Start-up.** `StoreOptions::Restore::InBackground` (the program's): the store is made at once, with the user's own portfolios (a small
  file of their own), and a thread of its own reads the rest in chunks, each published as it is read: first what the portfolios hold (the
  facts of their instruments, markets and currencies, the listings and quotes of their edges and of the edges from the currencies they are valued
  through), then every other edge in chunks of 2,000, the facts of the nodes it ends in before the edge itself, so a row never shows before
  its name. After each chunk the UI is told (`StoreOptions::changed`), and redraws at the rate it always has. `Store::restoring()` and
  `waitRestored()` say when it ends; with `Restore::Now` (the default: the tests) the same code runs before the constructor returns.
  - A source that writes meanwhile does not wait for it and is not lost: what it said is newer than what the disk has and stands (a fact
    said is kept and the disk adds the facts it did not say; a quote with a later time stands; a bar said for a queue that is on the disk
    is merged into it when it is read). A queue a source writes before the file's own is known is held as pending, and the queues the files
    turn out to have none of are settled when the last chunk is in.
  - An instrument that gets its first edge from a source has the facts the disk kept of it read then, on the reader's thread, and what the source has
    said stands (`Store::restoring()` is true until they are in, and the details loader waits for it, so that what an earlier run fetched is not fetched again).
  - Restoring makes no node that has no edge: the facts read are those of the nodes that an edge ends in (its instrument, quote, market and
    dataset) and of what the portfolios hold, found by key (`FactStore::loadNodes`); an instrument with facts and no edge is left on
    the disk, nothing selects it and a source says it again. Where no summaries are kept there are no edges, and all the facts are read. A
    fact keeps the `updated` the disk had, and what is read is not written back.
  - `Snapshot::load` is a bulk build: the attributes of all the nodes of a chunk are put in on a transient, and the lookup index of each
    text and link is added to once for all the nodes that say it, where one fact at a time made a new path of the map for each.

## Node keys

A node has no record of its own: it is its **key** (`src/model/NodeKey.h`), the same number in every run, and what is said of it
is facts. A table shows listing edges only, so what nodes the store holds does not matter. `InstrumentId`, `MarketId` and
`DatasetId` hold a key, so a market cannot be given where an instrument is wanted; zero is no key. The calls that make or find a
node return its id (`addInstrument()`, `resolveInstrument()`, `addMarket()`, `resolveMarket()`, `addDataset()`) and what is
said of it is read with `Snapshot::name()`, `symbol()`, `kind()`, `isin()`, `said()` and `attribute()`; `nodeCount()` and
`edgeMarkets()` take the place of sequences of nodes.

A key is one 64-bit number below 2^63 (a positive `int64` in SQLite), with the kind of node in bits 62-60 and its identity in the
low sixty (country 4 and attribute 6 are planned, 5 is the portfolio, and 7 is an escape: see "Kinds and bits" below):

| kind | node | low 60 bits |
|---|---|---|
| 0 | instrument | its ISIN: 26 x 26 country letters and nine letters or digits make 56 bits, plus one so that AA0000000000 is not zero; the check digit is not stored, since `isinCheckDigit()` gives it back |
| 1 | currency or unit | its code: up to eleven characters of `0-9A-Z`, `-`, `.` and `#`, the digits of a number of base 43 (0 is the end, 1 to 39 are the characters, 40 to 42 are kept for others; 43^11 is under 2^60 and 44^11 is not), the case not kept (`pts` is `PTS`) |
| 2 | market | its MIC, the ISO 10383 market code: four characters of `A-Z0-9`, packed in the same way as a currency's |
| 3 | dataset | its code, packed in the same way as a currency's |
| 5 | portfolio | sixty random bits, minted when the user makes one; in text a `P` and fifteen hex digits (`mintPortfolioKey()`, `portfolioKey()`) |

- **An instrument is an ISIN**, or a currency or a unit. An index, a fund or a commodity is an instrument like a share, with an
  ISIN: no kind of its own. One given no ISIN that is not a currency or a unit gets it from its adapter: the ISINs an
  adapter supplies (what its source gives none for, and the physical items) are named constants in `src/source/KnownIsins.h`, the real ones where
  there is one (zinc `XC0005705584`, lead `XC0005705527`, the BRIC 50 India index `US26075E1047`) and else ours, `ZZ` (the user-assigned code element
  of ISO 3166, in which no numbering agency issues ISINs), nine digits numbered on from 1 and the check digit. An adapter names the constant, so a
  missing one does not compile; `static_assert`s make an invalid ISIN, a repeated ISIN and a gap in the numbering fail to compile too, and the head of
  the file says how to add one. Nothing is made up from a text: the program's store refuses an instrument that comes with none
  (`StoreOptions::invent_isins` off) and the status line says so; a store left to invent (the tests) numbers them as they come, from `ZZ999999999` down. One that cannot be keyed, or whose ISIN is not valid, is refused and told of
  (`StoreOptions::notice`), and what is said of an edge with a part that was refused is said of nothing.
- **A market is its MIC**, which never changes, so nothing is minted and nothing is looked up by a name or a provider's id: a source
  that has only an id for a market maps it to a MIC (Nordnet: `KnownMarkets`) and leaves out what it cannot map, saying so. A code
  that is no MIC makes no market (told of), and what is said of an edge with no market **throws** (`std::invalid_argument`); the
  source runner says so and goes on. Three codes stand for what has no venue: **XXXX** for an index, a spot price or a currency
  pair (the quoted price of no exchange), **XOFF** for a fund priced by its company; a real venue, a futures market or a currency
  market, has its own MIC. The name and the country are facts of the market (the name is the MIC until something says otherwise).
  A preset that shows currency pairs or commodities is therefore a selection: market XXXX and the kind of the base. Files of the
  second schema lose their markets on opening (the sources say them again).
- **A dataset** is its **code**, one to eleven capitals, digits, hyphens, periods or hashes that its adapter defines and never changes (`source/DatasetCodes.h`; a
  fund schema names its own); two sources may not write the same one. Its name is a fact that is the code until something says
  otherwise. A name can change, so a dataset is looked up by its code.
- **Order** of rows: by the keys (an instrument's ISIN, then the quote and the dataset). A key's order means nothing of its own, so
  nothing relies on it, and a heading sorts by what a person looks for. Listing by symbol was tried and costs the symbol lookup of
  every edge on every refresh (about 60 ms of 100 on a market of 50,000 rows).
- **Size.** An `EdgeKey` is four keys of eight bytes. On 50,000 edges of 60 daily bars (`stocks_period_bench`, Release) the store
  takes 310 MB against 317 with the earlier ids, and the edge list, a refresh, a period, a sort and a frame cost the same within
  the noise: the bars are nearly all of the memory.
- The server adopts these keys (`server.md`, "Keys").

### Kinds and bits

A key is a positive `int64`: bit 63 is the sign and is never set, which leaves **63 bits**. Sixty of them are the identity (bits 59-0). The
other three, **bits 62-60, are the kind**: eight kinds, of which four are built and three are planned, so that **one is left over**
and is an escape that cannot run out. `NodeKey::kind()` is already `value >> 60`, which gives 0 to 7 with bit 63 clear, so adding a
kind changes the enum and the table, and no key that exists.

| kind | bits 62-60 | node | state |
|---|---|---|---|
| 0 | 000 | instrument | built |
| 1 | 001 | currency or unit | built |
| 2 | 010 | market | built |
| 3 | 011 | dataset | built |
| 4 | 100 | country | planned (below) |
| 5 | 101 | portfolio | built (below) |
| 6 | 110 | attribute | planned (below) |
| 7 | 111 | **escape**: the identity's top eight bits (59-52) are a second-level kind, and the other 52 bits its identity | reserved |

The escape gives 256 more kinds with 52 bits each, so a new kind never needs a new bit. Nothing is put in it until a kind is needed that
the first seven do not fit. Identities that are a packed code (currency, market, dataset, country, attribute) use at most the low
sixty bits and none depends on the kind bits.

### Countries (planned)

A country is a node of its own kind: kind 4 (bit 62), so every key above stays what it is and keys stay
below 2^63. Its key is its ISO 3166-1 alpha-2 code, packed as a code is (`FI`, `SE`; `XK` for Kosovo, which the standard leaves to
its users). Countries that no longer exist (`SU`, `YU`) are kept: markets and ISINs of them do.

- **What is said of one**: its name, its alpha-3 and numeric codes, its currency and its region, said once and not for every
  market of it.
- **Where it is used.** A market's `country` fact is the country's two letters, so it already names the node: the key is
  `countryKey(text)`, and nothing needs a link before one exists. A preset by country ("every market in Finland") selects on
  it. The first two letters of an ISIN are the country of the issuer or of the numbering agency, which a preset by the country of
  an instrument can use (some are no country: `XS` is international, `EU` the European union). Later the node-valued links
  below make a company's country of domicile and a currency's country links like any other.
- **Open**: whether the `country` fact of a market becomes a node-valued link when there are such links, and the names of a
  country in several languages.

### Attributes (planned)

An attribute (a predicate such as `name`, `isin`, `shares`, `pe`) is a node of its own kind: kind 6. A fact is then `(node, attribute
node, value, updated)` and not `(node, string, value, updated)`, so an attribute has facts of its own: its label ("P/E"), the type of
value it takes (number, text, truth, node), its unit and how it is shown. A new attribute needs no change to the program.

- **Its key is its code**, packed as a currency's (up to eleven characters of `0-9A-Z-.#`, so `PE`, `MCAP`, `DIVYIELD`), and its label is a
  fact, as a currency's name is: a long or odd name is what the label is for. Open: whether eleven characters are enough, or an
  attribute needs a numbered table instead.
- **The facts file** keeps the attribute's key and not its text, so the `predicate` column becomes an integer.
- Not built; it changes `Facts.h`, `Store.h` and every source that says a fact, so it is its own change, before the facts below grow.

### Portfolios

A portfolio is a node of its own kind: kind 5, with a minted key (sixty random bits, as it has no natural identity). It has no
record: **it exists when something is said of it**, a fact or a transaction, and is not listed (`Snapshot::portfolios()`, by name
then key; an unnamed one under its key shortened) when nothing is. What is said of it:

- facts: `name`, `currency` (a link to a currency node) and `ledger` (a link to a dataset node: whose transactions its holdings
  are derived from; the user's own, `kUserDataset`, if none is said);
- **transactions** as events on `(portfolio, dataset)` (`LedgerKey`, `Snapshot::transactions()`, `appendTransactions()`, `removeTransactions()`), each with a
  minted id, replaced by it and kept by day then id. A transaction on a market that is no place to buy (`portfolio::tradable`:
  XXXX) is refused with `std::invalid_argument` and nothing of the call is written;
- **position edges** `portfolio -> instrument` (market, the ledger's dataset), derived and not stored twice:
  `portfolio::holdings(snapshot, portfolio)` is the positions of the one dataset the portfolio names, each with its quantity series
  (`Position::history`). Nothing in a file can disagree with the transactions.

`removeAttribute()` and `removePortfolio()` take back what was said (only a portfolio's: a source's facts are not the user's to
remove). It is the user's own data, so it is kept in a file of its own (`StoreOptions::portfolios`, step 4 of the plan). See
[portfolios.md](portfolios.md).

### Not done

- Any loader that writes new facts (they will be ordinary attributes through the same writes).
- **Links between nodes**, beyond what is built (a value may be a node: see "Links" above): a validity period on a link, and the
  reverse links of a node across all predicates ("is the CEO of"), which are not indexed. See `server.md`.
- A rule for which source stands when two disagree, beyond whose name and type stand (above); otherwise the last said stands.

## Steps

1. The simple order-book view for the prediction models, once the questions below are settled.

## Sources

A **source** (`src/source/Source.h`) is an adapter for one provider: a blocking
`load(store, http, listener)` that reads the provider and writes what it finds
into the store as its own dataset. The app has several, and the user picks which
run (`--source NAME`, repeatable; later a setting). `SourceRunner` runs them one
after another on a thread of its own; its callbacks are posted to the UI thread
through cellui's `ThreadInbox` (`StoreChanged`, `SourceMessage`), where the
browser takes a new snapshot, keeping the sort and the selected row, and asks
for a frame. The UI never waits on a source.

- **HTTP** goes through [httpclient](https://github.com/rekola/httpclient)
  (`src/source/Http.h`): WinHTTP on Windows, libcurl elsewhere. Sources see only
  the small `Http` interface, so tests give them canned responses. httpclient has
  no build system of its own, so `CMakeLists.txt` compiles the two backend
  sources it needs.
- **Instrument list** (`src/source/InstrumentLists.cpp`, `data/lists/instruments.csv`): the candle source (Yahoo) has no
  discovery, so it has one list of its own with every instrument the other sources know. Format
  `kind,base,quote,name,yahoo,isin,mic,cap,price,time`, header line, `#` comments: one row for each (ISIN, market), the market
  by its ISO 10383 code on every row (`XXXX`: a currency pair, an index), `cap` the market value in one unit (US dollars) that is
  only an order (0: not known), and `price` and `time` the last price and the instant it is the price of (UTC, `YYYY-MM-DDTHH:MM:SSZ`), the row's own (nothing
  reads the file's modification time). The loader refuses, with file and line, an unknown market, a wrong ISIN, a ticker twice,
  the same (ISIN, market) twice, a price that is not a positive number and a time that is not a time; the same ISIN on two
  markets is right. `ListEntry` has the cap, the price and the time (UTC seconds). `tools/lists/build_instruments.py` makes
  it: from a stock list with ISINs and market values, each ISIN's listings by the provider's search, each exchange mapped to a
  MIC by a table in the script, each ticker checked against the chart (which gives the price and its time); resumable
  (a checkpoint outside the repository) and polite. No other part of the program knows the list; the synthetic source
  follows it meanwhile.
- **Candle source** (its own dataset, `src/source/Yahoo*`): runs beside the others, not as a fallback, and does three things.
  (1) **The first start.** `load()` waits for the restore of the store to end (it is on the source's thread; the screen waits for
  nothing) and asks whether the store has any edge of its dataset. None (the first start, or the summary files were deleted
  or started over by a new schema, or the program runs with no summaries): in one batch, with no request and no bar, it writes for
  every row of the list the base instrument (by ISIN; kind and name said only where none is said), the quote currency, the market
  by its MIC, the listing and a **placeholder quote**: the row's price, at the row's own time (an instant, so no market's time zone can put a real quote of the same session before it; never zero: a quote with no time is not subject to the store's "newest says" rule). That is the edge ("an edge exists when it has a listing and a quote") and a row with an old price. Some edges: nothing
  of the kind is written, so a restart makes none, and a row added to the list since is made by the fill's first answer. The
  model is unchanged: the store already leaves out a quote older than the one it has, so a placeholder never replaces a later
  quote, whatever order the writes come in, and the first real quote replaces it (the chart's own last price at its own time is
  written as a quote, so one of the same day does too). A placeholder is not data: no queue, so `need()` does not take it for the
  period. (2) **On demand** (`YahooHistory`, through the history loader): an edge on the screen or in its margin that has no daily
  queue, or one older than its lifetime (24 hours, from the summary's `fetched`), is one request, a year of daily bars with
  dividends and splits (request 1); the 3 and 10 years' weekly bars (request 0) are asked for once the daily ones are there. The
  Browser asks the loader for every member of the visible rows (`Quotes::members`: those that count, left out for being behind
  or stale included, and not the ones switched off), so a primed Yahoo edge is among them whatever other sources run. (3) **The
  fill**, `load()`: goes through the list, the rows with no market (`XXXX`: the currency pairs, the indices, the spot prices) first and then in decreasing market value, and loads each row with no daily queue or an old one, at most
  `kYahooPassLimit` requests a pass, a pass after `refreshInterval()` (`YahooSession.h` has the numbers). All the requests of
  (2) and (3) share one pace, four a second in all, and one refusal (403, 429) stops both for the session; the screen's go
  first (the fill holds off for a second after one). A ticker with no data (404, an answer with no data) is not asked again that
  session. It is not kept on disk: that would take a fact or a column on the listing, which the summary files have no place for
  yet. Unofficial, no key, for personal use. Days without a price are skipped; dividends and splits become corporate actions
  (a split is new shares per old). Its history is already adjusted for splits retroactively, so the series does not show a
  split's jump; the action is stored beside it. Handling that adjustment is a necessary feature (see server.md).
- **Discovery source** (no key, no login): discovery from an unofficial instrument
  search. It loads every list it knows in the same way, with no category of its own for
  each: ETFs, certificates, funds, stocks and the indicator lists, a page at a time into
  the store, and again every few minutes (`Source::refreshInterval`, run by `SourceRunner`). Each listing is an
  instrument (a node, with its ISIN and the provider's own type) and, from the price block
  of the listing, today's daily bar under the source's dataset, replaced at each
  reload and added at a new day. **An edge exists only when it has data**: a node with
  no edge is not seen, and a listing that has not traded has no bar. An instrument
  listed on two markets is one instrument and two edges (an instrument with an ISIN is
  found by it, and by nothing else). Edges can be selected by the base instrument's
  type or kind (`Snapshot::edges(market, filter)`). The history step loads the earlier
  bars. Its endpoints are described in [server.md](server.md).
- **Synthetic**: made-up prices, for runs without a network.

Not done:

- A universal scraper: one adapter driven by a description of a page (where the
  rows, symbols, dates and numbers are) instead of a hand-written adapter per
  site, so new targets are data, not code. Needs a design of that description;
  JSON endpoints and HTML tables are the two shapes to cover.
- A disk cache of raw responses, so the app starts without a network and does
  not ask the provider for the same history on every launch (and asks only for
  what is new).
- A way to pick sources and filter them by use case at run time, and a refresh
  (`--source` and `--market` pick them at start-up).
- Announcements (a source for company news) and a real order-book source (crypto
  exchanges are the free ones).

## Decided

- **One vocabulary of instrument types.** `InstrumentKind` (company, currency,
  commodity, index, ETF, certificate, other) is the combined vocabulary: each adapter
  maps its provider's types onto it (`src/source/InstrumentTypes.cpp`: UETF
  and KETF are ETFs and PTC are certificates; EQUITY, ETF, INDEX, FUTURE and
  CURRENCY), and keeps the provider's own type beside it (the `type` fact) as what
  the mapping came from. A certificate is a certificate whoever lists it. Selecting
  edges by type is not used yet (see server.md for what is hard about it).

- Prices are `double`. Nothing here settles trades.
- The model has a slot for corporate actions and news, kept as their
  own series (above). Prices are stored as reported; adjusting for splits and
  dividends is computed from the corporate actions when a model asks, never
  written back over the bars.

## Open questions

### The order book in a simple form for the prediction models

The prediction models want something simpler than the full book: *if I want to
buy 1000 shares, what price would I have paid, given the book?* For a buy of
quantity Q, take the asks from the best price up, level by level, until Q is
filled; the effective price is the volume-weighted average of the fills (the
sell side is the same over the bids). The limit as Q goes to zero is the best
ask (or bid), and the difference from the mid price is the cost of the size.

That much is arithmetic. What is not settled:

- **Stored or computed?** Compute from the snapshot when asked
  (`fillPrice(book, side, quantity)`), or also store a derived series at fixed
  quantities as its own dataset on the same edge, so models read a plain time
  series.
- **Which quantities?** A fixed set (100, 1000, 10000 shares), a size relative
  to typical volume, or a notional amount in the quote currency, which compares
  across instruments better than shares do.
- **A book too thin for Q.** No price, the price of what could be filled plus a
  flag for the unfilled part, or a penalty price. A model needs to tell "thin"
  from "missing".
- **Time alignment.** Snapshots do not arrive at candle boundaries. Take the
  last snapshot before the bar's close (`bookAt` does this), an average over the
  bar, or keep them separate and let the model resample.
- **Fees, tick size and hidden liquidity** are ignored in the plain walk;
  whether any belongs in the data layer or in the model.

### The entries the instrument list left out

To visit at the end of the Yahoo work: they may turn out to be useful. The list as built (the whole stock list asked, 13,409
instruments; 12,276 have a listing that answered) has 13,343 rows: 11,413 companies, 1,838 ETFs, 87 currency pairs and 5 indices.
`tools/lists/build_instruments.py` prints the counts when it writes the list. What it left out:

- **Preferred shares** (806 of the stock list) and **over-the-counter shares** (15): left out as shares of a second class; a
  preferred share is a real instrument with its own price and its own ISIN.
- **Listings with no recent price** (35): the chart had no price in the last two weeks.
- **Listings on exchanges with no market** (1,302 in the first run, 18 in the last). Taken from the ISO 10383 database, the German
  regional floors (`STU`, `FRA`, `MUN`, `DUS`, `HAM`, `HAN`), `LUX`, the multilateral venues (`CXE`, `AQS`, `BTS`, `NEO`, `CNQ`,
  `TEX` = the Texas Stock Exchange), the over-the-counter tiers (`PNK`, `OQB`, `OQX`) and `BVC` have a market and a line in
  `EXCHANGE_MIC`, and so do the main exchanges that Yahoo sometimes spells by MIC or by a longer name (`NYSE`, `XSWX`, `XBRU`, `XAMS`,
  `XPAR`, `XMAD`, `TSX`, `TSXV`, `OSTO`, `OHEL`, `OTCM`, `TXSE`, `AMEX`). Still without one, because the database has no code that is theirs: `IOB` (the London international order book, 11
  listings), `XTER` (6) and `LTS` (1). `build_instruments.py --check-mics FILE` checks every code of the table against the database,
  and a run asks again for the instruments that had a listing left out for an exchange that is in the table by now. Each of these is a
  row of its own (the same ISIN on another market), taken by the fill in decreasing cap like the rest.
- **Funds and certificates**: not in the list at all, except the ETFs.

The generator's checkpoint is not kept in the repository; `~/.cache/stocks/instruments.jsonl` (`--checkpoint FILE`) is what a run
resumes from, and a new run can start from none.

### Smaller ones

- **Time**: sessions, holidays and time zones are probably on the market.
- **Identity across sources**: one provider calls it `NOKIA.HE`, another
  `NOK1V`. Today a symbol is one instrument; a symbol alias table per dataset,
  or a canonical id assigned when a source is added, is needed once a second
  provider arrives.
- **Gaps in a series**: the store does not fill or mark missing bars; whether it
  should is decided when a source shows what its gaps look like.

## Concurrency options

Decided: C, with immer (built). The others are kept for the reasoning. The need: the UI reads the store while sources fill it from other
threads, and prediction models will read long histories without freezing the
screen or seeing half an update. Today a store belongs to one thread.

**A. One owner, changes posted to it.** Sources send batches to the thread that
owns the store (cellui's `ThreadInbox`); only that thread touches the store.
Simplest and needs nothing new. Cost: a model on another thread cannot read,
only get copies, and a big append blocks the UI thread while it is applied.

**B. A lock around the store** (`std::shared_mutex`). Reads already return
values, so a read is a copy made under the lock. Easy to retrofit. Cost: a long
range read blocks the writer and the reverse; a model sees a different world on
each call unless it holds the lock across many calls.

**C. Immutable, persistent store (Clojure style).** The whole store is an
immutable value. A write builds a new version that shares almost all of its
structure with the old one (persistent maps and vectors, as in the `immer`
library: header-only, Boost licence, with a persistent vector and map, and
`flex_vector` that slices and concatenates cheaply). One writer publishes each
new version by swapping one pointer (`std::atomic<std::shared_ptr>`); a reader
takes the current version once and reads it for as long as it likes, with no
locks and no waiting.
- A model gets a consistent as-of view of everything (candles, books,
  announcements, actions) for free, and a backtest can hold the exact version
  it ran on.
- Old versions are cheap, so undo, comparing versions, and "what did we know at
  version N" cost almost nothing; reads can return slices that share storage
  instead of copying.
- Appending to the end of a series, the common case, is effectively constant
  time; a correction in the middle is logarithmic (base 32), not a copy of the
  series.
- Costs: a dependency (or our own structure), somewhat more memory and slower
  scans than a flat `std::vector`, and the interface splits in two: an
  immutable `Snapshot` with all the read methods, and a `Store` that takes
  writes and hands out snapshots. The current `Store` already separates reads
  from writes, so that split is mechanical. The UI would take a snapshot per
  refresh and the writer would tell it "version N exists" through the inbox.

**D. Copy-on-write chunks.** The dependency-free version of C. A series is a
list of immutable chunks (say 1024 bars) held by `shared_ptr`; an append copies
the last chunk and the list of chunks, not the series. Readers keep the chunks
they took. Same snapshot interface as C, less machinery, worse for corrections
far back and for sharing between versions of a whole store.

**E. Append-only series with lock-free readers.** Chunked storage that is
never moved, plus an atomic length: readers see the bars up to the length they
loaded. Very fast for pure appends, but corrections (the replace rule) and
announcements arriving out of order break it, so it would need to be combined
with one of the above.

**F. A database as the store** (SQLite in WAL mode, or a columnar format).
Snapshot reads and durability for free, and it points at the server later.
Costs: a heavy dependency, an impedance mismatch for series of bars, and the
model's types become a schema.

Chosen: C behind a `Snapshot`/`Store` split, because the prediction models are
the readers that most need a stable view, and the UI gets lock-free reads. A is
still the way to tell the UI that something changed.


## Combined bars (not built; how they are made when they are)

A row's trace is already made when it is read, from its members' bars (`groupPeriodView`); the continuous series across markets that machine
learning wants is the same made over longer spans, and is **never stored** (no series is derived from another in the store). For a group `(base, quote)`
and a resolution:

- the slots are the union of the times of the members' bars at that resolution (a member at another resolution is not mixed in);
- in a slot the **close** is `combine` of the members' closes (median of three or more, mean of two, the value of one). A member that has no bar in the
  slot counts with its last close only while that is live (within an hour, or four of its own bars, four days at least for daily bars, apart) and not at all
  before its first bar, so a market that has closed does not stay in the median while another trades on;
- the **volume** is the sum of the volumes of the bars the members have *in* that slot, never combined (a median of volumes is no volume), and none where none says one;
- open, high and low are left to that step (each combined as `groupRange` does, or the first and the extremes of the closes).
