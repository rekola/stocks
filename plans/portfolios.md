# Portfolio and command follow-ups

Status: open questions and optional extensions. See the [guide](../docs/guide.md#portfolios) for current behavior.

## The server

Proposed sync model for [the market server](server.md).

- **Market data and portfolios differ.** Market data is shared, public and rebuildable, and the server is its source of truth. A
  portfolio is private, per user and authenticated, and the server would be a backup and a sync point for it, never the only copy
  and never readable by other users.
- **The same store, per user.** The server's change feed (`/v1/changes?since=VERSION`) would carry a user's nodes, facts and events as
  it carries the rest, scoped to that user, so the portfolio code needs nothing a remote store does not already give. This is why
  there is no journal table of our own.
- **Merging two devices** is a union: keys are minted, so nothing clashes; a transaction has its id; a fact is the last said (the
  rule the data model already has), and a delete beats an edit. This is the whole policy until it is shown to be too crude.
- **Not decided**: the user's identity and authentication (a server question).

## Later, not planned in detail

Dealer quotes and bid valuation are tracked in [quotes](quotes.md).

Realized P&L and dividends (from the corporate actions the store already holds), FIFO lots, CSV import of a broker's export, a view over
every portfolio added up in one currency, allocation by kind and country, a benchmark to compare the portfolio with, a transactions view.

## Open

- Whether a position in an edge that no source loads any more is shown from its last stored price or marked stale: **not decided, and
  not handled**: the store does not keep bars between runs, so until a source has loaded the edge a position has no price, its
  value is empty and the total is marked incomplete; after that its last bar stands, however old. Marking it stale is later work.

- Verify the buy and sell glyphs in a real terminal and desktop font.

## Line commands

- A seeded facts file for the end-to-end script, to run a full buy/sell/undo session through the binary.
- Text forms for the chart's cursor reading and for the heatmap-like presets.
