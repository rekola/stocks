# The load coordinator

Status: steps 1 to 6 are built, with the second half of 5 (the `Live` offer: reading the realtime sources by edge, by tier and by published rate) and the stream's first adapter built and wired (Nordnet, below; `sources::followStream` in `Sources.cpp` is the one place, called by `main.cpp` and the server's `Runtime`, which end its connections before the loader goes). Nordnet has no per-edge price read (its prices are whole-list reads), so it declares no `Live` offer: `load()` stays its poll and the stream carries the prices beside it. The Browser names the rows on screen to the adapter (`Browser::setExtraChannels`, `StreamHandle::extraChannelsFor`), which picks up to `max_extra` single-instrument `returns:<book>` channels for those no list carries (checked live: an index book sends about one `returns` message a second). The stream's writes are coalesced (`NordnetStream::Options::coalesce`, 250 ms): a message is told to the session at once and written at the next flush, one store publication for all the connections' messages of the interval, so the 13 lists publish at most 4 times a second and not about 17. The flusher tells the program (`Hooks::changed`, `followStream`'s `changed`), and the application sends every `StoreChanged` (the stream's, a poll's end, a history batch) through one `ChangeThrottle` (`src/ChangeThrottle.h`: the first at once, then at most one per 250 ms, the last of a burst told after it), so the UI thread is woken at most four times a second however many sources write. Step 6: `load/Stream.{h,cpp}` (`Streams`, `StreamSession`, `StreamAdapter`, `StreamOffer`: channels, health, a back-off per channel, the fall back to polling, the gap closed on a reconnect) and `Coordinator::expire()`/`Record::expire()`, tested with a scripted adapter in `LoadStreamTests.cpp`; nothing uses it yet. First adapter: `source/NordnetStream.{h,cpp}` (13 list channels by SSE, one thread and one `Http` each, `source/Sse.{h,cpp}` parser, messages written by `NordnetPrice.h`, the same function a poll writes through; single-instrument `returns:<book>` channels capped at `kMaxInstrumentChannels`), made by `Source::streamAdapter(Store&)` and `sources::makeStreamAdapter()`; the one place to wire it is marked in `Sources.cpp`. It needs `Streams::addChannel/removeChannel` to carry the instrument channels, a lock shared by `tick()` and the events, a tick on the adapter's `wake`, and `closeAll()` before the session goes. Step 5: Step 5: `load/Schedule.{h,cpp}`, the timing of the sources that are read as a whole as a pure state machine with an injected clock (a poll again an interval after the end of the last, the realtime sources together on the clock's grid; a backfill, a batch at a time while there is more, set going by every poll; a check on its own interval after the first poll), tested alone in `LoadScheduleTests.cpp`; `SourceRunner` is now threads that wait for it and do the work (a read blocks, so the executor stays a thread for each source); `Source::check()`/`checkInterval()` replace `MarketServerSource`'s use of `loadDetails()` as a timer. Not done: reading the realtime sources by edge by tier and by the rate they publish (the `Live` offer), and the streams (step 6), which need an adapter that is read edge by edge; no source is today. Steps 1 to 4: Step 4: `want(edges, period, visible)` (the first `visible` edges are Visible, the rest Margin), `wantWatched()` and `load/Watched.h` (`watchedEdges()`: what every portfolio holds, then what the lists name, each group once, as its members), the Browser calling both; every ask carries its tier and the queue is in tier order whatever the offer; per adapter a rolling minute of requests by tier, and a tier above Margin is held to `CoordinatorOptions::share` of the rate (Watched half, Background a quarter, at least one a minute) only while a tier above it has something queued for the same adapter, else it takes the whole rate; the rate is the longer of the pauses or `Offer::perMinute` where a provider publishes one. Steps 1 to 3: Step 3: `Need::goal` (`Goal::Window`, the app's, or `Goal::Everything` with the `feed` it is for), `Depth` and `gapBetween()` in the planner (the longest span of the offers that give the queue; for an offer that takes a range, a walk back one span at a time below the oldest bar until `kWalkEmptyDays` of what was found empty runs below it, each range recorded as a closed empty span so a hole in an old history is passed), `Record::emptyRunBelow()`, `Range` passed to `Adapter::fetch`, and `Coordinator::wantEverything()` (planned again after each answer, so a walk goes on by itself); nothing in the app calls it. Steps 1 and 2: Step 2: `src/load/Coordinator.{h,cpp}` (queue, pacing, retries, memory, the record, two injected clocks; a synchronous state machine with `want()`, `next()`, `fetch()`, `finished()`), `Adapter.h`, and `HistoryLoader` as a thin threaded wrapper (one worker thread, not one per adapter), tested with dummy adapters and a fake clock in `tests/LoadCoordinatorTests.cpp`. Step 1: `src/load/` has `Offer.h`, `Need.h`, `Record.{h,cpp}`, `RecordStore.h` (with `SqliteRecordStore.cpp`) and `Planner.{h,cpp}`: the offers as
data, the record with its marks, empty spans and tallies, and the pure planner with the four gap rules, tested alone in `tests/LoadPlannerTests.cpp`. The five
history adapters declare their offers (`HistoryProvider::offers()`, and `needFor()` where a period's queues are not what the provider gives), and
`HistoryLoader` plans from them in place of `need()`/`lifetime()`/`batchSize()`, writing the record as answers come: an answer that does not close its gap is
not asked for again in the session. The record is kept in `asked.sqlite` beside the summaries directory (a file of its own, not a table of the summary
files: those are per dataset, behind an interface the server's MariaDB stores and the tests implement too; a cache that starts over on another schema), and
the server's record is in its database (step 7).

What the program loads, and when, is decided in several places. This plan puts the decisions in one, a **load coordinator** that works with
every adapter through what the adapter *declares* (what it can give, at which resolutions, over which spans, for which edges, how often, in what
batches) and that knows what is *wanted*, what is *held* and what was *asked*. An adapter then only says how to ask and how to read the answer; it
is not a scheduler. The coordinator is a pure planner and a thin executor, so it can be tested with dummy adapters and a fake clock, without
threads, sleeps or HTTP.

## Where the scheduling is today

| Where | What it decides |
|---|---|
| `SourceRunner` (`source/SourceRunner.cpp`) | One thread per source: `load()` every `refreshInterval()`, the realtime sources together on a grid of the clock, `loadDetails()` in batches every `detailsInterval()` until the source says there are no more. |
| `HistoryLoader` (`history/HistoryLoader.cpp`) | The queue of the edges the Browser wants (the rows on screen and a margin), pacing between requests, retries, "missing", "refused", "offline", "later", batches of one provider and one request. |
| `HistoryProvider` (`history/HistoryProvider.h`) | Per adapter, in code: `need()` (whether it can load an edge at all, which request an edge needs for a period, and whether the store has it already), `lifetime()` (how long a request stays good), `keep()` (the window the summary keeps), `batchSize()`, `pause()`. |
| `Store::want()` | Reads the summary queues of the rows on screen from the disk into memory, on a thread of the store's own, under the memory budget of the queues. |
| `periodCovered()` (`model/Period.cpp`) | Whether the queues the edge has cover a period: how far back they reach, and when they were fetched. |
| Several adapters | Their own refresh intervals, retries after a failure and pauses between requests, and one that uses `loadDetails()` as a poll to see whether its list of instruments is out of date. |

## What goes wrong

- **A gap is not noticed.** `periodCovered()` measures a period back from the later of the queue's last bar and the day of the edge's quote
  (`lastDayOf`), and accepts a first bar up to a third of the period late; it never looks between the first bar and the last. A request with no
  lifetime is never repeated while it counts as covered. A program that was closed for ten days has its list source append today's bar to a daily
  queue that ends ten days ago, and the month and the quarter draw a straight line over the hole: the queue's *last* bar is today's, so it looks
  current, and the hole is inside it. (In an adapter whose daily request has no lifetime; the week, the day and the year have one and are asked
  for again, so they cannot keep a gap.)
- **`fetched` says when a queue changed, not when a request was answered.** The store sets it whenever any source writes a bar to the queue or
  says its last bar again (`MemoryStore`): the list source does that to the daily queue every few minutes. A rule that reads it as "when the
  history was last asked for" is wrong for every queue a list also writes to.
- **Every adapter re-derives the same decisions**: the request a period needs, how long it stays good, what to do about a gap, how to pace. The
  next adapter will do it again, and differently.
- **Only what is on the screen is kept current.** A holding that is not in view is stale until it is.
- **The decisions cannot be tested alone.** `tests/HistoryTests.cpp` needs a loader thread, a fake `Http`, a fake provider and waits to see
  whether an edge was asked for; a rule such as "after ten days off, ask for the daily bars again" has no unit of its own to test.

## The design

Five things are kept apart.

- **Offers**: what an adapter *can give*, and for which edges, declared as data.
- **Needs**: what the program *wants*, derived from the rows shown, the holdings and the periods, by the coordinator, never by an adapter.
- **Coverage**: what is *held*, from the summary (`Snapshot::coverage()`: the keys of the first and last bar, the count, when the queue last
  changed), on the disk or in memory alike.
- **The record of what was asked**: per edge and resolution, what the last history answer covered and what was found empty (below). It is kept
  where the data is, so a restart plans from it as from the coverage.
- **Time**: an injected clock, so that "now" is never read from the system inside a decision.

Residency (which queues are in memory to be drawn) is not a load: the coverage counts a queue on the disk as held, so nothing is fetched for it,
and `Store::want()` stays the mechanism that reads the queues of the rows on screen into memory under the memory budget. The coordinator calls it
with the queues of the visible and margin needs, as the Browser does today; it is not an offer, and the planner does not plan it.

### Offers (declared by an adapter)

An adapter lists its offers, one per kind of request it can make. An offer is a plain struct:

```cpp
struct Offer {
  int id;                              // the adapter's own number for the request
  std::vector<std::string> datasets;   // the datasets whose edges it can load
  std::function<bool(const Snapshot &, const EdgeKey &)> serves;  // whether it can load this edge (it has the id it asks by: an order book,
                                       // a symbol, an identifier; the kind of instrument it is for); none: every edge of the datasets
  std::vector<Resolution> gives;       // the resolutions an answer holds (a request may give several, and may give a coarser one than asked)
  std::vector<Period> fills;           // the periods whose needs it may be used for; empty: any period that reads what it gives
  std::chrono::seconds span;           // how far back from the newest bar an answer reaches (zero: one bar, today's)
  bool byRange = false;                // a date range can be asked for; otherwise the answer is always the whole window of `span`
  size_t edgesPerRequest = 1;          // how many edges one request takes
  std::chrono::milliseconds pause{0};  // the wait after a request of this offer, if longer than the coordinator's
  int cost = 1;                        // a relative cost of one request: the planner takes the cheapest offer that does the job
  Freshness freshness;                 // how long what it gives stays good: a duration, `Settled` (history that does not change), or `Live`
  EmptyAfter empty;                    // when an answer with nothing for a span counts as "there is nothing": a number of answers and a
                                       // cut-off after the session (hours, for a provider that publishes late)
};
```

What an adapter's `need()` decides about an edge today becomes data in two places. **Which edges** is `serves`: an offer for an edge the adapter
cannot ask for is never planned (Nordnet's need an order book, Yahoo's a symbol, the funds' an identifier, every adapter's a listing). Where the
kind of instrument changes the request (a fund's day and week are its daily bars at Nordnet), the adapter declares two offers whose `serves`
split the kinds, not one offer that decides inside. **Which needs** is `fills`: an adapter whose bars are only wanted for some periods (Yahoo's
daily bars for 3 and 10 years, since the list's daily bars serve the shorter ones) says so, and the planner does not take it for a hole in a
month however cheap it is. Nordnet's full depth (one request for every resolution) is one offer whose `gives` are all of them.

What the summary keeps of each resolution (`keep()` today) stays a declaration of its own per adapter, a number per resolution, and is not
derived from the offers' spans: an offer added later that reaches further back must not lengthen a queue without anyone saying so.

### Needs (derived by the coordinator)

A need is: an edge, the period it is wanted for, the queues the period reads (`Period.h`: `readsOf`, `info().days`, `feeds`, `primary`; the table
of periods is the one place that knows which resolution feeds which period), and a **tier**:

1. **Visible**: the rows on screen.
2. **Margin**: the rows around them.
3. **Watched**: what the portfolios hold and what a watchlist names, even when not in view, so that a holding is current when the user looks.
4. **Background**: anything else a policy wants kept (none to begin with).

A need is met by any of the period's **primary** feeds (`PeriodInfo::primary`); a stand-in feed draws a trace but does not meet it. The Browser says
the first two tiers as it does now (`want(edges, period)`); the watched set is read from the store.

**Budgets.** Each adapter has a rate (requests per minute, declared where it publishes one, a constant otherwise). The visible tier may use all of
it. Each lower tier has a ceiling, a share of the rate, and uses only what the tiers above leave in that minute, so a long fill of the watched set
or the background cannot keep a visible row waiting and takes the whole rate when nothing is on the screen that needs loading.

### The record of what was asked

The store's `fetched` cannot say when a history was asked for (see above), so the coordinator keeps its own record, per edge and resolution,
written when a history answer comes:

- **The mark**: when the last answer of a history offer came for the queue (`answered`), the span it reached back to, and the queue's **deficit**
  then: the weekdays between its first and last bar that have no bar (for a weekly queue, the weeks), read from the coverage
  (`first_key`, `last_key`, `count`) and nothing else. The deficit is what the market's holidays and the provider's own holes come to, and is
  accepted as it is when the answer comes.
- **Empty spans**: an edge, a resolution and a span that a provider was asked for `EmptyAfter` times after the cut-off and had nothing for (a
  delisting, a market shut for a reason no one told us of). It is not asked for again, and a restart does not ask again either.

It is kept where the data is: in the app beside the summary's queues (a table of the summary file, which is a cache: its schema version is
bumped and an old file starts over), on the server in the catalog's adapter state (`plans/server.md`: "what was loaded, when, how far"), which
this is the shape of. In the coordinator's memory it is read once, then kept up to date as answers come.

### The planner (a pure function)

```cpp
std::vector<Task> plan(const std::vector<Need> &, const CoverageView &, const AskedRecord &, const std::vector<Offer> &, const Memory &,
                       NewestBar newest, Timestamp now);
```

For each need it finds what is missing, in this order:

1. **Reach**: no primary queue reaches back over the period (the rule of `periodCovered()`), or the queue does not exist.
2. **The end**: the queue's last bar is older than the newest bar there should be. `newest` is a function the planner is given: until a market
   calendar exists (`plans/calendars.md`) it is the day of the edge's quote where the edge has one, and today only where it has none; a queue is
   behind it when more than three calendar days are missing, so a weekend or one holiday is not a gap. An edge whose quote stops (a delisting) has
   a reference that stops with it, so it is not asked for again day after day.
3. **A hole inside**: the queue's deficit has grown by more than its tolerance since the mark (two weekdays for a daily queue, which lets Easter's
   Friday and Monday and any single holiday through; one week for a weekly queue). It is read from the coverage alone, so a queue that is only on
   the disk is checked without being read. Where the deficit falls (the window has moved past an old holiday) the coordinator lowers the mark's
   deficit with it, so a later hole is measured from what is there now. An intraday window is not checked inside: it is replaced whole when it
   goes stale.
4. **Staleness**: the mark's `answered` is older than the offer's freshness (the day's intraday window after a quarter of an hour, a settled
   history never). It is the record's time, never the queue's `fetched`, so a list writing today's bar does not make a history look fresh.

A gap is asked for until an answer comes, and not for ever. Inside, an answer that did not fill the hole moves the mark and with it the accepted
deficit, so the same hole is not seen again (rule 3 measures from the mark). At the end, an answer that brought nothing newer counts towards
`EmptyAfter` (only answers after the offer's cut-off for the missing session count), and the span then goes to the empty spans. A span in the
empty spans is never a gap.

Then it picks the **cheapest offer** that `serves` the edge, whose `fills` allows the need's period, whose `gives` includes a primary feed of
it, and whose `span` reaches back past the gap plus a margin: from the mark's last bar for a hole found by the deficit (where the queue is in memory
the planner may read the keys of its bars and reach back only past the hole itself), from the last bar for the end. A gap of ten days takes the
smallest offer that reaches back far enough, not the longest; where `byRange`, only the missing range is asked for. Needs for different edges that
choose the same offer are grouped into one task of at most `edgesPerRequest`, in the order of their tier and then of the order they were wanted, so
the rows on the screen come first. `Memory` (below) leaves out what is in flight, what failed for the session, and what waits for a time.

A provider that answers with a coarser resolution than a need's primary feeds moves the mark of the resolutions it gave only. The need stays
unmet; the planner tries the next offer that gives a primary feed, and where none is left the need is remembered as unmet for the session (in
`Memory`, beside `Missing`), so it is not planned again until the next start. The stand-in it gave draws the trace meanwhile.

A `Task` is an offer, its edges, a tier and a not-before time. The planner has no threads and reads no clock but the one it is given.

### The executor

The coordinator keeps the **memory** of the session that is not in the record: what is in flight, what an adapter said is missing (not asked
again this session), who has refused (that adapter stops for the session), who is offline (all its tasks wait a time), which edges were answered
"not ready" (they wait a time of their own and nothing else does), and the needs no offer could meet. These are the outcomes
`HistoryProvider::Outcome` has today (`Ok`, `Missing`, `Refused`, `Offline`, `Later`), with the same meaning; what moves is who acts on them. What
is *held* is never in the memory: it is the summary, and what was *asked* is the record, so after a restart the coordinator plans again from the
disk.

An adapter implements one call, which the coordinator makes from a worker of its own (one per adapter, as the history loader has one thread
for all today, and the source runner one per source):

```cpp
virtual std::vector<Outcome> fetch(Store &, Http &, const Offer &, const std::vector<EdgeKey> &, const Wait &);
```

It writes what it gets to the store and says what happened to each edge, and which resolutions it gave. It does not queue, pace, retry, expire or
remember. The coordinator writes the mark for each edge and resolution that was answered.

### Polls and backfills (later)

A source that is *loaded* (a list read every few minutes, the realtime sources together on a grid of the clock) is a different shape of the
same idea: an offer with `Live` freshness for many edges at once and no need to name them. The coordinator can run those as **polls** (an interval,
a grid, a retry after a failure) and the details of the instruments as **backfills** (a batch size, until done), so that the source runner's
timers and `loadDetails()` go too, and a source that has no list to read no longer uses `loadDetails()` as a timer. That is the second half of
the work, and the history comes first. A poll does not write the record: what it writes to a queue (today's bar) is not a history answer.

### Realtime, and streams

The realtime sources are to be read **as often as they allow**, and a source that can push is not to be polled at all. Only one adapter will push
(the one with a stream); every other realtime source is **polled**, so the poll path is the one that carries the program and the stream is an
optimisation for that one adapter, and the coordinator must work without it.

- **Polls.** An adapter that is read by asking declares a `Live` offer with the least interval it allows (and the edges one request takes). The
  coordinator reads it at that rate, the realtime sources together on the grid of the clock as the source runner does today (so that their
  prices are of one moment), and spends a request on the edges that matter first (visible, then watched, then the rest) where one request names
  one edge. The adapter's rate (above, under Budgets) is the limit, not a guess of the right interval: a source with a published limit (a price API
  with a quota per minute, say) declares it, and the coordinator spends it, and no more, by tier as the history's requests are.
- **Streams** (for the one adapter that has them: Nordnet's, a server-sent-events connection for each of its lists). A stream is made of **channels**: a
  connection that carries the prices of a set of edges the adapter knows (WORLDMAP, COMMODITIES, FI_INDEX, SE_INDEX, NO_INDEX, DK_INDEX, DE_INDEX). There
  is no subscription of edges and no limit: the adapter declares its channels (`StreamOffer`), the coordinator keeps all of them connected while the stream
  is followed, and a channel carries what it carries (`StreamAdapter::carries(channel)`, asked when the channel opens, plus every edge a message names). The
  coordinator **stops polling an edge while a healthy channel carries it** (a message or a heartbeat within `silence`). When a channel breaks (it says
  so, or it is silent) the edges only it carried are polled at once, it is connected again with a back-off per channel (doubling for each break, starting
  over when the channel says something), and when it is back the edges it carried have their **gap closed** by the history offers
  (`Coordinator::expire()`: what was asked of them is no longer good): a stream is never trusted to have lost nothing. What a message writes is what a
  poll writes (`setQuote`, the day's bar), so nothing that reads the store knows which was used.
- **A channel for one instrument** (Nordnet has one: `market-data/v1/streaming/returns/<orderBookId>?period=...`). It fits the same model, a channel
  that carries one edge, but each is a connection, so it is only for a handful of edges, never a tier's worth: the ones on screen that no list channel
  carries, or an instrument the person has opened. The adapter names them (`Streams::wantExtra()`: channels that come and go with what is looked at, most wanted first, up to
  `StreamOffer::max_extra`; one given up is closed and its edges polled again with no gap to close, since it did not break); everything else is a list channel or the poll path.
- `Streams` (`load/Stream.h`) is the decisions, a state machine with an injected clock; `StreamSession` joins it to a `StreamAdapter` (`connect(channel)`,
  `disconnect(channel)`, `carries(channel)`) and takes its events (`opened`, `message`, `heartbeat`, `dropped`, each of a channel, from any thread once a
  real adapter has threads, under its owner's lock). The test adapter scripts connects, messages, silences and drops. The poll path that reads
  `shouldPoll()` and `takePollNow()` is the `Live` offer of step 5's second half, which does not exist yet: the first user is Nordnet's adapter, which
  also decides how a message becomes a quote and a bar.

## Where the scheduling is today

| Where | What it decides |
|---|---|
| `SourceRunner` (`source/SourceRunner.cpp`) | One thread per source: `load()` every `refreshInterval()`, the realtime sources together on a grid of the clock, `loadDetails()` in batches every `detailsInterval()` until the source says there are no more. |
| `HistoryLoader` (`history/HistoryLoader.cpp`) | The queue of the edges the Browser wants (the rows on screen and a margin), pacing between requests, retries, "missing", "refused", "offline", "later", batches of one provider and one request. |
| `HistoryProvider` (`history/HistoryProvider.h`) | Per adapter, in code: `need()` (whether it can load an edge at all, which request an edge needs for a period, and whether the store has it already), `lifetime()` (how long a request stays good), `keep()` (the window the summary keeps), `batchSize()`, `pause()`. |
| `Store::want()` | Reads the summary queues of the rows on screen from the disk into memory, on a thread of the store's own, under the memory budget of the queues. |
| `periodCovered()` (`model/Period.cpp`) | Whether the queues the edge has cover a period: how far back they reach, and when they were fetched. |
| Several adapters | Their own refresh intervals, retries after a failure and pauses between requests, and one that uses `loadDetails()` as a poll to see whether its list of instruments is out of date. |

## What goes wrong

- **A gap is not noticed.** `periodCovered()` measures a period back from the later of the queue's last bar and the day of the edge's quote
  (`lastDayOf`), and accepts a first bar up to a third of the period late; it never looks between the first bar and the last. A request with no
  lifetime is never repeated while it counts as covered. A program that was closed for ten days has its list source append today's bar to a daily
  queue that ends ten days ago, and the month and the quarter draw a straight line over the hole: the queue's *last* bar is today's, so it looks
  current, and the hole is inside it. (In an adapter whose daily request has no lifetime; the week, the day and the year have one and are asked
  for again, so they cannot keep a gap.)
- **`fetched` says when a queue changed, not when a request was answered.** The store sets it whenever any source writes a bar to the queue or
  says its last bar again (`MemoryStore`): the list source does that to the daily queue every few minutes. A rule that reads it as "when the
  history was last asked for" is wrong for every queue a list also writes to.
- **Every adapter re-derives the same decisions**: the request a period needs, how long it stays good, what to do about a gap, how to pace. The
  next adapter will do it again, and differently.
- **Only what is on the screen is kept current.** A holding that is not in view is stale until it is.
- **The decisions cannot be tested alone.** `tests/HistoryTests.cpp` needs a loader thread, a fake `Http`, a fake provider and waits to see
  whether an edge was asked for; a rule such as "after ten days off, ask for the daily bars again" has no unit of its own to test.

## The design

Five things are kept apart.

- **Offers**: what an adapter *can give*, and for which edges, declared as data.
- **Needs**: what the program *wants*, derived from the rows shown, the holdings and the periods, by the coordinator, never by an adapter.
- **Coverage**: what is *held*, from the summary (`Snapshot::coverage()`: the keys of the first and last bar, the count, when the queue last
  changed), on the disk or in memory alike.
- **The record of what was asked**: per edge and resolution, what the last history answer covered and what was found empty (below). It is kept
  where the data is, so a restart plans from it as from the coverage.
- **Time**: an injected clock, so that "now" is never read from the system inside a decision.

Residency (which queues are in memory to be drawn) is not a load: the coverage counts a queue on the disk as held, so nothing is fetched for it,
and `Store::want()` stays the mechanism that reads the queues of the rows on screen into memory under the memory budget. The coordinator calls it
with the queues of the visible and margin needs, as the Browser does today; it is not an offer, and the planner does not plan it.

### Offers (declared by an adapter)

An adapter lists its offers, one per kind of request it can make. An offer is a plain struct:

```cpp
struct Offer {
  int id;                              // the adapter's own number for the request
  std::vector<std::string> datasets;   // the datasets whose edges it can load
  std::function<bool(const Snapshot &, const EdgeKey &)> serves;  // whether it can load this edge (it has the id it asks by: an order book,
                                       // a symbol, an identifier; the kind of instrument it is for); none: every edge of the datasets
  std::vector<Resolution> gives;       // the resolutions an answer holds (a request may give several, and may give a coarser one than asked)
  std::vector<Period> fills;           // the periods whose needs it may be used for; empty: any period that reads what it gives
  std::chrono::seconds span;           // how far back from the newest bar an answer reaches (zero: one bar, today's)
  bool byRange = false;                // a date range can be asked for; otherwise the answer is always the whole window of `span`
  size_t edgesPerRequest = 1;          // how many edges one request takes
  std::chrono::milliseconds pause{0};  // the wait after a request of this offer, if longer than the coordinator's
  int cost = 1;                        // a relative cost of one request: the planner takes the cheapest offer that does the job
  Freshness freshness;                 // how long what it gives stays good: a duration, `Settled` (history that does not change), or `Live`
  EmptyAfter empty;                    // when an answer with nothing for a span counts as "there is nothing": a number of answers and a
                                       // cut-off after the session (hours, for a provider that publishes late)
};
```

What an adapter's `need()` decides about an edge today becomes data in two places. **Which edges** is `serves`: an offer for an edge the adapter
cannot ask for is never planned (Nordnet's need an order book, Yahoo's a symbol, the funds' an identifier, every adapter's a listing). Where the
kind of instrument changes the request (a fund's day and week are its daily bars at Nordnet), the adapter declares two offers whose `serves`
split the kinds, not one offer that decides inside. **Which needs** is `fills`: an adapter whose bars are only wanted for some periods (Yahoo's
daily bars for 3 and 10 years, since the list's daily bars serve the shorter ones) says so, and the planner does not take it for a hole in a
month however cheap it is. Nordnet's full depth (one request for every resolution) is one offer whose `gives` are all of them.

What the summary keeps of each resolution (`keep()` today) stays a declaration of its own per adapter, a number per resolution, and is not
derived from the offers' spans: an offer added later that reaches further back must not lengthen a queue without anyone saying so.

### Needs (derived by the coordinator)

A need is: an edge, the period it is wanted for, the queues the period reads (`Period.h`: `readsOf`, `info().days`, `feeds`, `primary`; the table
of periods is the one place that knows which resolution feeds which period), and a **tier**:

1. **Visible**: the rows on screen.
2. **Margin**: the rows around them.
3. **Watched**: what the portfolios hold and what a watchlist names, even when not in view, so that a holding is current when the user looks.
4. **Background**: anything else a policy wants kept (none to begin with).

A need is met by any of the period's **primary** feeds (`PeriodInfo::primary`); a stand-in feed draws a trace but does not meet it. The Browser says
the first two tiers as it does now (`want(edges, period)`); the watched set is read from the store.

**Budgets.** Each adapter has a rate (requests per minute, declared where it publishes one, a constant otherwise). The visible tier may use all of
it. Each lower tier has a ceiling, a share of the rate, and uses only what the tiers above leave in that minute, so a long fill of the watched set
or the background cannot keep a visible row waiting and takes the whole rate when nothing is on the screen that needs loading.

### The record of what was asked

The store's `fetched` cannot say when a history was asked for (see above), so the coordinator keeps its own record, per edge and resolution,
written when a history answer comes:

- **The mark**: when the last answer of a history offer came for the queue (`answered`), the span it reached back to, and the queue's **deficit**
  then: the weekdays between its first and last bar that have no bar (for a weekly queue, the weeks), read from the coverage
  (`first_key`, `last_key`, `count`) and nothing else. The deficit is what the market's holidays and the provider's own holes come to, and is
  accepted as it is when the answer comes.
- **Empty spans**: an edge, a resolution and a span that a provider was asked for `EmptyAfter` times after the cut-off and had nothing for (a
  delisting, a market shut for a reason no one told us of). It is not asked for again, and a restart does not ask again either.

It is kept where the data is: in the app beside the summary's queues (a table of the summary file, which is a cache: its schema version is
bumped and an old file starts over), on the server in the catalog's adapter state (`plans/server.md`: "what was loaded, when, how far"), which
this is the shape of. In the coordinator's memory it is read once, then kept up to date as answers come.

### The planner (a pure function)

```cpp
std::vector<Task> plan(const std::vector<Need> &, const CoverageView &, const AskedRecord &, const std::vector<Offer> &, const Memory &,
                       NewestBar newest, Timestamp now);
```

For each need it finds what is missing, in this order:

1. **Reach**: no primary queue reaches back over the period (the rule of `periodCovered()`), or the queue does not exist.
2. **The end**: the queue's last bar is older than the newest bar there should be. `newest` is a function the planner is given: until a market
   calendar exists (`plans/calendars.md`) it is the day of the edge's quote where the edge has one, and today only where it has none; a queue is
   behind it when more than three calendar days are missing, so a weekend or one holiday is not a gap. An edge whose quote stops (a delisting) has
   a reference that stops with it, so it is not asked for again day after day.
3. **A hole inside**: the queue's deficit has grown by more than its tolerance since the mark (two weekdays for a daily queue, which lets Easter's
   Friday and Monday and any single holiday through; one week for a weekly queue). It is read from the coverage alone, so a queue that is only on
   the disk is checked without being read. Where the deficit falls (the window has moved past an old holiday) the coordinator lowers the mark's
   deficit with it, so a later hole is measured from what is there now. An intraday window is not checked inside: it is replaced whole when it
   goes stale.
4. **Staleness**: the mark's `answered` is older than the offer's freshness (the day's intraday window after a quarter of an hour, a settled
   history never). It is the record's time, never the queue's `fetched`, so a list writing today's bar does not make a history look fresh.

A gap is asked for until an answer comes, and not for ever. Inside, an answer that did not fill the hole moves the mark and with it the accepted
deficit, so the same hole is not seen again (rule 3 measures from the mark). At the end, an answer that brought nothing newer counts towards
`EmptyAfter` (only answers after the offer's cut-off for the missing session count), and the span then goes to the empty spans. A span in the
empty spans is never a gap.

Then it picks the **cheapest offer** that `serves` the edge, whose `fills` allows the need's period, whose `gives` includes a primary feed of
it, and whose `span` reaches back past the gap plus a margin: from the mark's last bar for a hole found by the deficit (where the queue is in memory
the planner may read the keys of its bars and reach back only past the hole itself), from the last bar for the end. A gap of ten days takes the
smallest offer that reaches back far enough, not the longest; where `byRange`, only the missing range is asked for. Needs for different edges that
choose the same offer are grouped into one task of at most `edgesPerRequest`, in the order of their tier and then of the order they were wanted, so
the rows on the screen come first. `Memory` (below) leaves out what is in flight, what failed for the session, and what waits for a time.

A provider that answers with a coarser resolution than a need's primary feeds moves the mark of the resolutions it gave only. The need stays
unmet; the planner tries the next offer that gives a primary feed, and where none is left the need is remembered as unmet for the session (in
`Memory`, beside `Missing`), so it is not planned again until the next start. The stand-in it gave draws the trace meanwhile.

A `Task` is an offer, its edges, a tier and a not-before time. The planner has no threads and reads no clock but the one it is given.

### The executor

The coordinator keeps the **memory** of the session that is not in the record: what is in flight, what an adapter said is missing (not asked
again this session), who has refused (that adapter stops for the session), who is offline (all its tasks wait a time), which edges were answered
"not ready" (they wait a time of their own and nothing else does), and the needs no offer could meet. These are the outcomes
`HistoryProvider::Outcome` has today (`Ok`, `Missing`, `Refused`, `Offline`, `Later`), with the same meaning; what moves is who acts on them. What
is *held* is never in the memory: it is the summary, and what was *asked* is the record, so after a restart the coordinator plans again from the
disk.

An adapter implements one call, which the coordinator makes from a worker of its own (one per adapter, as the history loader has one thread
for all today, and the source runner one per source):

```cpp
virtual std::vector<Outcome> fetch(Store &, Http &, const Offer &, const std::vector<EdgeKey> &, const Wait &);
```

It writes what it gets to the store and says what happened to each edge, and which resolutions it gave. It does not queue, pace, retry, expire or
remember. The coordinator writes the mark for each edge and resolution that was answered.

### Polls and backfills (later)

A source that is *loaded* (a list read every few minutes, the realtime sources together on a grid of the clock) is a different shape of the
same idea: an offer with `Live` freshness for many edges at once and no need to name them. The coordinator can run those as **polls** (an interval,
a grid, a retry after a failure) and the details of the instruments as **backfills** (a batch size, until done), so that the source runner's
timers and `loadDetails()` go too, and a source that has no list to read no longer uses `loadDetails()` as a timer. That is the second half of
the work, and the history comes first. A poll does not write the record: what it writes to a queue (today's bar) is not a history answer.

### Realtime, and streams

The realtime sources are to be read **as often as they allow**, and a source that can push is not to be polled at all. Only one adapter will push
(the one with a stream); every other realtime source is **polled**, so the poll path is the one that carries the program and the stream is an
optimisation for that one adapter, and the coordinator must work without it.

- **Polls.** An adapter that is read by asking declares a `Live` offer with the least interval it allows (and the edges one request takes). The
  coordinator reads it at that rate, the realtime sources together on the grid of the clock as the source runner does today (so that their
  prices are of one moment), and spends a request on the edges that matter first (visible, then watched, then the rest) where one request names
  one edge. The adapter's rate (above, under Budgets) is the limit, not a guess of the right interval: a source with a published limit (a price API
  with a quota per minute, say) declares it, and the coordinator spends it, and no more, by tier as the history's requests are.
- **Streams** (for the one adapter that has them). An adapter that is pushed to (a socket that sends quotes and the day's bar as they change) declares a `Stream` offer instead: the edges
  it can subscribe to, how many at once, and what a message says. The coordinator subscribes to the visible and the watched edges up to that
  number, and **stops polling those edges while the stream is healthy** (messages arrive, or a heartbeat does). When it breaks it polls them at once,
  tries to connect again with a back-off, and on a new connection **closes the gap from the last message to now** with the adapter's history offers: a
  stream is never trusted to have lost nothing. What a message writes is the same as what a poll writes (`setQuote`, the day's bar), so nothing
  that reads the store knows which was used.
- A stream adapter implements `connect`, `subscribe(edges)`, `unsubscribe(edges)` and a callback for messages; the coordinator owns the
  reconnection, the back-off, the subscription set (it follows the rows in view and the watched set) and the fall back to polling. The test
  adapter scripts connects, messages, silences and drops.

## Two programs, one rule: gapless

The same planner serves the app and, once its ingest is scheduled (step 7), the server. They differ in how *deep* they go and where the record is
kept, not in what they promise: **both stay gapless**.

- **Depth.** The app without a server wants the windows the period presets show, and its first run fills those. The server, on its first run for an
  edge, takes **as much history as the adapters can give**: the offer with the longest `span` (or, where an adapter takes a range, a walk
  back through the ranges until it answers with nothing), at every resolution the adapters give. The depth is a **goal** the program sets per
  edge, `Window(periods)` for the app and `Everything` for the server; needs are derived from it, and the planner is the same function.
- **Gapless, in both.** After the first fill no bar may be missing between the first bar and now, within the windows the program keeps, other
  than what the record accepts (the market's holidays, the spans found empty). The end and the inside are checked by the rules above, from the
  coverage and the record, with no calendar and no read of the bars. On the server the coverage is the bar store's (the first and last key and
  the count of each edge's bars), not only the summary's windows.
- **The record is where the data is**: the app's summary file, the server's catalog (adapter state). A gap that cannot be filled is asked for a
  few times, then recorded, and neither program asks for it for ever.
- **A calendar makes it exact, later.** With a market calendar (`plans/calendars.md`) `newest` becomes "the newest session that has closed", and
  the deficit counts the sessions between the first and the last bar instead of the weekdays, so a holiday is no longer a deficit at all. Nothing
  else in the planner changes. Until a market has a calendar the tolerance stands, and the plan does not wait for it.

## Where it lives and how it is tested

A new directory, `src/load/`, with no provider named in it: `Offer.h`, `Need.h`, `Record.{h,cpp}`, `Planner.{h,cpp}`, `Coordinator.{h,cpp}`. It
depends on the model (`Store`, `Snapshot::coverage`, `Period.h`) and on `Http` only through the adapters' `fetch`.

Tests are the point of the design:

- **`DummyAdapter`**: offers set by the test, outcomes scripted per edge and request (including which resolutions an answer gives and which
  bars it writes), and a log of every request made (the offer, the edges, the time). **`FakeClock`**, which only moves when the test says. **A
  single-threaded executor** with `step()` and `runUntilIdle()`, so that a test runs the coordinator to completion in microseconds, with no
  sleeping and no `waitIdle()`.
- **Planner tests** (pure, no store):
  - the gap after ten days is asked for when a list has written today's bar on top of it (the deficit, not the end); a weekend is not;
  - a hole the length of Easter (Thursday to Tuesday) is not asked for; a hole of three weekdays is asked for once, and once answered without
    being filled is not asked for again, in the session or after a restart;
  - a list writing today's bar after a history answer does not make the history look fresh, and does not hide its staleness;
  - an edge an offer does not `serve` (no order book) makes no task; a fund and a stock of one adapter take the offers their `serves` give them;
  - an offer whose `fills` leaves out the month is not used for a hole in the month, even when it is the cheapest that covers it;
  - the deficit falling as the window moves past a holiday lowers the mark, and a hole after it is then found;
  - an edge whose quote stopped is not asked for at the end day after day; an end found empty `EmptyAfter` times is recorded and left;
  - a long absence asks for the whole window; the cheapest covering offer is chosen; two edges of one offer make one batch, the screen first;
    a watched edge is planned when nothing is in view; a settled history is never planned again; a stale intraday window is;
  - a coarser answer moves the mark of its own resolution only, the need goes on to the next offer, and with none left is not planned again
    this session; an offer with no `byRange` always asks for the whole window.
- **Coordinator tests** (dummy adapters): the order of tasks by tier; a lower tier gets only what the visible one leaves and the whole rate when
  nothing is visible; `Missing` is not asked again, `Refused` stops that adapter and not the others, `Offline` waits a time and then goes on,
  `Later` waits for one edge only; the pause after a request; a restart (a new coordinator on the same store and record) plans from the coverage
  and the record and asks for nothing that is held or accepted; two adapters that serve one dataset; a stopping coordinator ends a request in
  progress; the visible and margin needs' queues are handed to `Store::want()`.
- The existing `HistoryTests.cpp` cases are ported as the first tests of the new code, so that what the loader promises today is kept.

## How to get there

Each step is a pull request that keeps the program working.

1. **Offers as data, the record, and the planner with the gap rules.** `Offer` (with `serves` and `fills`), `Need`, the record (the mark and the
   empty spans, in the summary file with its schema version bumped), `Planner`, tested alone. Every history adapter declares its offers and its
   `keep`; `HistoryLoader` asks the planner what to queue, in place of `need()` and `lifetime()`, and writes the mark as answers come. The gap
   rules are the one change of behaviour, the one that fixes the daily queue, and they come with the record that keeps them from asking for a hole
   no one can fill for ever.
2. **The executor.** The loader's queue, pacing, retries and memory move into the `Coordinator`, with the injected clock and the dummy-adapter
   tests; `HistoryLoader` stays as the object the Browser calls, a thin wrapper over it. `Store::want()` stays as it is, called by the coordinator.
3. **The goals.** `Window` and `Everything` as the planner's input, `Everything` tested with dummy adapters (the longest span, the range walk, a
   hole in an old history recorded empty without stopping the walk). The app uses `Window`; nothing runs `Everything` until step 7.
4. **The watched set and the tiers**, with the rates and the ceilings.
5. **Polls and backfills.** The source runner's timers, the realtime grid and `loadDetails()` move to the coordinator, with the least interval an adapter
   allows; an adapter says its interval and its batch and nothing else.
6. **Streams.** The `Stream` offer, the subscription set, the fall back to polling and the gap closed on a reconnect. Only one adapter pushes, so this
   step has one user, and the edges beyond its subscription limit, and every other adapter, stay on the poll path of step 5.
7. **The server's ingest** (done): `HistoryDriver` calls `HistoryLoader::wantEverything()` sweep after sweep, the coordinator plans `Everything` a
   slice of edges at a time (`CoordinatorOptions::everything_slice`, 300; the cursor stays at a slice that has work and moves on when it has none), and
   the record is in the database (`load/RecordStore.h`: `asked.sqlite` in the SQLite backend's directory, the `load_marks`/`load_spans`/`load_tallies`
   tables in MariaDB, `market::recordStoreOf()`), so a restart does not ask again for what was answered. A request that reached the whole gap and
   brought only part of it (`Answer::reached`) records that nothing is older, so the walk stops and staleness can be asked again. Coverage is the
   summary queues'. **Outside this plan:** a market calendar, which makes the gap rules exact.
8. **Discovery as polls** (done): a source declares the parts it reads (`Source::polls()`: a name and an interval each; Nordnet's lists: a list's own
   `interval`, else the refresh interval) and `Source::poll(name)` reads one; `load::Schedule` keeps a timer for each poll of a source (`add(polls)`,
   `polled(source, poll, pace)`), so a fund list that is priced once an hour is not skipped from inside a load made every five minutes. `SourceRunner` waits
   for the schedule and runs the polls on the source's thread, with the source's own pause between two (`pollPause()`); a poll that says `Refused` (403, 429)
   holds back every poll of that source for at least a minute (`Schedule::refused`). `load()` stays what reads every list that is due, in a row, for a caller
   that has no schedule. The polls are blocking reads on a thread of their own, so they are not requests of the coordinator's queue: the coordinator
   plans what is asked of edges, the schedule what is read as a whole.

## Decisions and open questions

- **One planner, a worker per adapter**: the planning is one thread's work and cheap; the waiting is per adapter, as it is today, so that a slow
  adapter does not hold the others up. (Decided; the alternative of one thread for everything is simpler and wrong for a source that pauses
  for seconds between requests.)
- **Where the app keeps the record** (decided): in `asked.sqlite` beside the summaries directory, not in a table of the summary files. The summary
  store is per dataset behind an interface that the server's MariaDB store and the tests implement too, and the record is only a cache. The server's
  record is in the server's database (step 7: a file in the SQLite directory, three tables in MariaDB).
- **Gaps from the coverage and a record, not from the bars** (decided): a queue on the disk is checked without being read, and the record is what
  makes a hole that cannot be filled stop being asked for. The price is the tolerance: a hole of two weekdays inside a daily queue is not seen until
  a calendar exists.
- **No adapter takes a date range today**: they answer a window of a fixed span. `byRange` is in the offer so that one that does is not forced into the
  whole window, and the planner is tested with it. Nothing in the first step needs it.
- **The newest bar there should be**: the day of the edge's quote (today where it has none) with the three-day tolerance now, and the newest
  session that has closed once a calendar exists. It is a function the planner is given, so a test replaces it and the calendar later replaces it
  for good.
- **How long a span is asked for before it is called empty**: `EmptyAfter` in the offer (a number of answers and a cut-off after the close),
  recorded where the data is kept.
- **The server's first run**: how deep "as much as possible" goes is the adapters' (their longest span, or the range walk). A gap inside an old
  history that a provider simply does not have is found empty, recorded and left alone; it does not stop the walk.
- **A stream's trust**: how long silence may last before a stream counts as broken (a number per adapter, with the heartbeat), and how many edges the
  coordinator may hold subscribed at once; both are the adapter's to declare.
- **Rates and ceilings**: the adapters' rates where none is published, and the lower tiers' ceilings, are guesses to set once there are numbers;
  they are constants in one place.
- **Does an adapter ever plan for itself?** An escape hatch, `Adapter::plan(...)` that may replace the planner's tasks for its own edges, is
  provided for a provider whose requests do not fit offers, and its use is to be justified in the adapter. With `serves` and `fills`, none of
  today's needs it.
- **Not in this plan**: what is stored (the summary and the bars stay as they are; the record is added beside them), a market calendar (it makes
  the gap rules exact when it comes, and nothing waits for it), the protocol of any particular stream (an adapter's), and what is shown.
