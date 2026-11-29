# The load coordinator

Status: plan, nothing built.

What the program loads, and when, is decided in several places. This plan puts the decisions in one, a **load coordinator** that works with
every adapter through what the adapter *declares* (what it can give, at which resolutions, over which spans, how often, in what batches) and
that knows what is *wanted* and what is *held*. An adapter then only says how to ask and how to read the answer; it is not a scheduler. The
coordinator is a pure planner and a thin executor, so it can be tested with dummy adapters and a fake clock, without threads, sleeps or HTTP.

## Where the scheduling is today

| Where | What it decides |
|---|---|
| `SourceRunner` (`source/SourceRunner.cpp`) | One thread per source: `load()` every `refreshInterval()`, the realtime sources together on a grid of the clock, `loadDetails()` in batches every `detailsInterval()` until the source says there are no more. |
| `HistoryLoader` (`history/HistoryLoader.cpp`) | The queue of the edges the Browser wants (the rows on screen and a margin), pacing between requests, retries, "missing", "refused", "offline", "later", batches of one provider and one request. |
| `HistoryProvider` (`history/HistoryProvider.h`) | Per adapter, in code: `need()` (which request an edge needs for a period, and whether the store has it already), `lifetime()` (how long a request stays good), `keep()` (the window the summary keeps), `batchSize()`, `pause()`. |
| `Store::want()` | Reads the summary queues of the rows on screen from the disk, on a thread of the store's own. |
| `periodCovered()` (`model/Period.cpp`) | Whether the queues the edge has cover a period: how far back they reach, and when they were fetched. |
| Several adapters | Their own refresh intervals, retries after a failure and pauses between requests, and one that uses `loadDetails()` as a poll to see whether its list of instruments is out of date. |

## What goes wrong

- **A gap is not noticed.** `periodCovered()` asks how far back a queue reaches from its *last* bar, never whether the last bar is recent, and a
  request with no lifetime is never repeated while it counts as covered. A program that was closed for ten days appends today's bar to a daily queue
  that ends ten days ago, and the month and the quarter draw a straight line over the hole. (In an adapter whose daily request has no lifetime; the
  week, the day and the year have one and are asked for again, so they cannot keep a gap.)
- **Every adapter re-derives the same decisions**: the request a period needs, how long it stays good, what to do about a gap, how to pace. The
  next adapter will do it again, and differently.
- **Only what is on the screen is kept current.** A holding that is not in view is stale until it is.
- **The decisions cannot be tested alone.** `tests/HistoryTests.cpp` needs a loader thread, a fake `Http`, a fake provider and waits to see
  whether an edge was asked for; a rule such as "after ten days off, ask for the daily bars again" has no unit of its own to test.
- **Disk and network are two mechanisms.** `Store::want()` reads the disk, `HistoryLoader::want()` asks the network, and "the disk first" is a
  special case inside `need()`.

## The design

Four things are kept apart.

- **Offers**: what an adapter *can give*, declared as data.
- **Needs**: what the program *wants*, derived from the rows shown, the holdings and the periods, by the coordinator, never by an adapter.
- **Coverage**: what is *held*, from the summary (`Snapshot::coverage()`: the keys of the first and last bar, the count, when it was fetched).
- **Time**: an injected clock, so that "now" is never read from the system inside a decision.

### Offers (declared by an adapter)

An adapter lists its offers, one per kind of request it can make. An offer is a plain struct:

```cpp
struct Offer {
  int id;                              // the adapter's own number for the request
  std::vector<std::string> datasets;   // the datasets whose edges it can load
  std::vector<Resolution> gives;       // the resolutions an answer holds (a request may give several, and may give a coarser one than asked)
  std::chrono::seconds span;           // how far back from the newest bar an answer reaches (zero: one bar, today's)
  bool byRange = false;                // a date range can be asked for; otherwise the answer is always the whole window of `span`
  size_t edgesPerRequest = 1;          // how many edges one request takes
  std::chrono::milliseconds pause{0};  // the wait after a request of this offer, if longer than the coordinator's
  int cost = 1;                        // a relative cost of one request: the planner takes the cheapest offer that does the job
  Freshness freshness;                 // how long what it gives stays good: a duration, `Settled` (history that does not change), or `Live`
};
```

What an adapter keeps of the window the summary holds is the same declaration: the retention of a resolution (`keep()` today) is the longest
`span` among the offers that give it. Adapters stop writing `need()`, `lifetime()` and `keep()` as code.

The summary store is an adapter like the others: an offer with `cost` zero, `Settled` freshness, that gives what the disk holds. "The disk before the network" is then
the planner choosing the cheapest offer, not a special case, and `Store::want()` is the executor of that offer.

### Needs (derived by the coordinator)

A need is: an edge, the resolutions and the span the periods in view read (`Period.h`: `readsOf`, `info().days`, `feeds`; the table of periods is the
one place that knows which resolution feeds which period), the oldest `fetched` it will stand, and a **tier**:

1. **Visible**: the rows on screen.
2. **Margin**: the rows around them.
3. **Watched**: what the portfolios hold and what a watchlist names, even when not in view, so that a holding is current when the user looks.
4. **Background**: anything else a policy wants kept (none to begin with).

The Browser says the first two as it does now (`want(edges, period)`); the watched set is read from the store. A tier has a budget (requests
per minute, per adapter) so that a long background fill cannot keep a visible row waiting.

### The planner (a pure function)

```cpp
std::vector<Task> plan(const std::vector<Need> &, const CoverageView &, const std::vector<Offer> &, const Memory &, Timestamp now);
```

For each need it finds what is missing, in this order:

1. **Reach**: the queue's first bar is later than the span asked for (or the queue does not exist).
2. **Recency (the gap)**: the queue's last bar is older than the newest bar there should be. Until a market calendar exists (`plans/calendars.md`) the
   newest bar *there should be* is the day of the edge's quote, or today, and a queue is behind it when more than three calendar days are
   missing: a weekend or one holiday is not a gap, and a longer one costs one harmless request, after which `fetched` moves and it is not asked again.
3. **Staleness**: `fetched` is older than the offer's freshness (the day's intraday window after a quarter of an hour, a settled history never).

Then it picks the **cheapest offer** whose `gives` includes the resolution, whose `span` covers the gap plus a margin (a gap of ten days takes the
smallest offer that reaches back far enough, not the longest), and, where `byRange`, only the missing range. Needs for different edges that choose
the same offer are grouped into one task of at most `edgesPerRequest`, in the order of their tier and then of the order they were wanted, so the
rows on the screen come first. `Memory` (below) leaves out what is in flight, what failed for the session, and what waits for a time.

A `Task` is an offer, its edges, a tier and a not-before time. The planner has no threads and reads no clock but the one it is given.

### The executor

The coordinator keeps the **memory** that cannot be derived from the store: what is in flight, what an adapter said is missing (not asked again
this session), who has refused (that adapter stops for the session), who is offline (all its tasks wait a time), and which edges were answered
"not ready" (they wait a time of their own and nothing else does). These are the outcomes `HistoryProvider::Outcome` has today (`Ok`, `Missing`,
`Refused`, `Offline`, `Later`), with the same meaning; what moves is who acts on them. What is *held* is never in the memory: it is the summary, so
after a restart the coordinator plans again from the disk, and `fetched` is the only clock a request keeps.

An adapter implements one call, which the coordinator makes from a worker of its own (one per adapter, as the history loader has one thread
for all today, and the source runner one per source):

```cpp
virtual std::vector<Outcome> fetch(Store &, Http &, const Offer &, const std::vector<EdgeKey> &, const Wait &);
```

It writes what it gets to the store and says what happened to each edge. It does not queue, pace, retry, expire or remember. A provider that
substitutes a coarser resolution for the one asked reports what it returned, and the planner treats the need as met for that resolution only.

### Polls and backfills (later)

A source that is *loaded* (a list read every few minutes, the realtime sources together on a grid of the clock) is a different shape of the
same idea: an offer with `Live` freshness for many edges at once and no need to name them. The coordinator can run those as **polls** (an interval,
a grid, a retry after a failure) and the details of the instruments as **backfills** (a batch size, until done), so that the source runner's
timers and `loadDetails()` go too, and a source that has no list to read no longer uses `loadDetails()` as a timer. That is the second half of
the work, and the history comes first.

## Two modes: filling the presets, and keeping a record

The same planner serves two programs, which differ in what they want, not in how they decide.

- **The app without a server: fill.** What is wanted is what the period presets show (the windows the summary keeps). Once a window is
  held and fresh nothing more is asked for, and a gap is closed by the smallest request that fills the window.
- **The server: collect, then stay gapless.** On its first run for an edge it takes **as much history as the adapters can give**: the offer
  with the longest `span` (or, where an adapter takes a range, a walk back through the ranges until it answers with nothing), at every resolution
  the adapters give, down to what each keeps. After that the edge must stay **gapless**: for every session its market's calendar says there
  should have been, between the edge's first bar and now, there is a bar. Each session that closes makes a need ("today's bar is
  expected from ten minutes after the close"), and a need that an adapter does not meet is retried with a back-off until a cut-off, after which
  the session is recorded as *empty* (the calendar said open and the provider has nothing: a holiday it did not know) and is not asked for again.

What the two need from the coordinator is the same three things, so they are in the design and not in either program:

1. **A goal per edge**, set by the program: `Window(periods)` for the app, `Everything` for the server. The needs are derived from it, and
   the planner is the same function.
2. **A way to see an interior gap, not only a stale end.** The coverage of a queue says its first and last bar and how many bars it has; with a
   calendar, the number of sessions between the first and the last is known, so *count below the expected number* is a gap, with no list of
   dates kept. Where the missing sessions themselves are wanted (the server asks for exactly those), they are the sessions of the calendar with
   no bar, read from the bar store.
3. **A record of what was asked and found empty**, kept where the data is (the server's database, the app's summary), so that a session the
   provider will never fill is asked for a few times and then left alone, and a restart does not ask again.

### What it needs from a calendar

Only the **trading dates** to begin with: `sessions(calendar, day)` (are there any, and their UTC intervals), and the *newest session at or before
an instant*. That replaces the rule of three calendar days: a queue is behind when a session has closed since its last bar, and the count
rule above tells an interior gap. Hours, expected bars per resolution and the 24-hour markets (`plans/calendars.md`) come later and make the
intraday checks exact; until a market has a calendar the planner uses a weekday rule with a tolerance, and says so.

## Where it lives and how it is tested

A new directory, `src/load/`, with no provider named in it: `Offer.h`, `Need.h`, `Planner.{h,cpp}`, `Coordinator.{h,cpp}`. It depends on the model
(`Store`, `Snapshot::coverage`, `Period.h`) and on `Http` only through the adapters' `fetch`.

Tests are the point of the design:

- **`DummyAdapter`**: offers set by the test, outcomes scripted per edge and request, and a log of every request made (the offer, the edges, the
  time). **`FakeClock`**, which only moves when the test says. **A single-threaded executor** with `step()` and `runUntilIdle()`, so that a test runs
  the coordinator to completion in microseconds, with no sleeping and no `waitIdle()`.
- **Planner tests** (pure, no store): the gap after ten days is asked for and a weekend is not; a long absence asks for the whole window; the
  cheapest covering offer is chosen; two edges of one offer make one batch, the screen first; a watched edge is planned when nothing is in
  view; a settled history is never planned again; a stale intraday window is; a coarser answer meets a need only for its own resolution; an
  offer with no `byRange` always asks for the whole window.
- **Coordinator tests** (dummy adapters): the order of tasks by tier; the budget of a tier; `Missing` is not asked again, `Refused` stops that
  adapter and not the others, `Offline` waits a time and then goes on, `Later` waits for one edge only; the pause after a request; a restart
  (a new coordinator on the same store) plans from the coverage and asks for nothing that is held; two adapters that serve one dataset; a
  stopping coordinator ends a request in progress.
- The existing `HistoryTests.cpp` cases are ported as the first tests of the new code, so that what the loader promises today is kept.

## How to get there

Each step is a pull request that keeps the program working.

1. **Offers as data, and the planner, with the gap rule.** `Offer`, `Need`, `Planner`, tested alone. Every history adapter declares its offers;
   `HistoryLoader` asks the planner what to queue, in place of `need()` and `lifetime()`. The gap rule is the one change of behaviour, and the one
   that fixes the daily queue.
2. **The executor.** The loader's queue, pacing, retries and memory move into the `Coordinator`, with the injected clock and the dummy-adapter
   tests; `HistoryLoader` stays as the object the Browser calls, a thin wrapper over it. `Store::want()` becomes the executor of the summary's offer.
3. **The calendar's trading dates** (`plans/calendars.md`, steps 1 and 2, dates only) replace the three-day tolerance of step 1, and the
   interior-gap check by count comes in with them. **The server's goal**: everything, then gapless, with the record of empty sessions.
4. **The watched set and the tiers**, with their budgets.
5. **Polls and backfills.** The source runner's timers, the realtime grid and `loadDetails()` move to the coordinator; an adapter says its interval and
   its batch and nothing else.
6. **Outside this plan:** the server's own ingest of external datasets, which is run by hand today and not scheduled, becomes a use of the same
   coordinator.

## Decisions and open questions

- **One planner, a worker per adapter**: the planning is one thread's work and cheap; the waiting is per adapter, as it is today, so that a slow
  adapter does not hold the others up. (Decided; the alternative of one thread for everything is simpler and wrong for a source that pauses
  for seconds between requests.)
- **No adapter takes a date range today**: they answer a window of a fixed span. `byRange` is in the offer so that one that does is not forced into the
  whole window, and the planner is tested with it. Nothing in the first step needs it.
- **The newest bar there should be**: the newest session of the market's calendar that has closed (plus a delay after the close), once the calendar's
  dates exist (step 3); until then the day of the edge's quote and a tolerance of three calendar days. The planner takes it from a function the test can
  replace.
- **How long a session is asked for before it is called empty**: a number of tries and a cut-off after the close (hours, for a provider that
  publishes late), per adapter in its offer, and recorded where the data is kept.
- **The server's first run**: how deep "as much as possible" goes is the adapters' (their longest span, or the range walk), and it is not the
  calendar's: where the calendar is not trusted (before about 2006 for the hours; see `plans/calendars.md`) a bar the provider gives on a day the calendar
  calls closed is kept, and a day the calendar calls open and the provider lacks is not counted as a gap before the date the calendar is trusted from.
- **Priorities and budgets**: the tiers above, and a first budget per adapter per minute, are guesses to set once there are numbers; they are
  constants in one place.
- **Does an adapter ever plan for itself?** An escape hatch, `Adapter::plan(...)` that may replace the planner's tasks for its own edges, is
  provided for a provider whose requests do not fit offers, and its use is to be justified in the adapter. None of today's needs it.
- **Not in this plan**: what is stored (the summary and the bars stay as they are), a market calendar, push feeds (a streaming adapter would be a source
  that says its quotes as they come and has no offers), and what is shown.
