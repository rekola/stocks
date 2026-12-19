# Command-first stocks

Every application operation is a named command. The screen, the menus, the keys, the palette and the line
prompt (`--ui dumb`, `--ui line`, a terminal that cannot be addressed) run the same command, which calls one
shared operation. A screen only collects what a bare command lacks.

## Layers

- `CommandArguments` — the argument grammar of a command line: positional words, `name=value` options, quotes.
- `InstrumentLookup` — resolves a word (ISIN, ticker, a market's symbol, exact name) to one group, with the
  quote currency and market as disambiguation; zero or several matches are reported, never resolved by order.
- `Operations` (`ChangeHistory`, `PortfolioOperations`) — validated writes: make, rename and delete a portfolio,
  buy and sell, put on and take off a list; every write is one entry of the undo history. The forms of the
  screen call these after collecting their fields.
- `Reports` — text of what the screen shows (holdings, transactions, info, source status, news, history), built
  from the same models and builders as the screen.
- `TextCommands` — parses the arguments of a command, calls the operation or the report and says the result.
  Never opens a modal.
- `Browser` — registers the commands; with no arguments on a screen a command does what it did, with arguments
  or without a screen it runs through `TextCommands`.

## Argument grammar

    command word word name=value name="two words"

Words and values are split at blanks; `"…"` or `'…'` keeps blanks (`\"` and `\\` inside double quotes). A name
is letters and hyphens and is lower-cased. Numbers are `1234.5` or `1234,5` (a comma is a decimal point), dates
`YYYY-MM-DD` or `today`. A mutation needs every field named; nothing is defaulted from the screen.

## Classification of commands

- Text, same operation as the screen: presets (`show-*`, `show-top-*`), news presets, `show-info`,
  `show-history`, `show-source-status`, `show-portfolios`, `show-portfolio`, `show-transactions`, `show-period-*`,
  `next-period`, `previous-period`, `new-portfolio`, `rename-portfolio`, `delete-portfolio`, `buy`, `sell`,
  `add-to-watchlist`, `remove-from-watchlist`, `undo`, `redo`, `quit`.
- Presentation only (say so without a screen): `next-context`, `previous-context`, `next-preset`,
  `previous-preset`, `focus-tags`, `focus-table`, `row-menu`, `show-chart`, `toggle-fullscreen`.

## Remaining

- `show-chart` has the text counterpart `show-history`; a drawn chart in the line platform is not planned.
- Selection-relative commands of the screen (a row's info, buy and sell) keep their forms; the text forms
  need explicit instruments.
- Portfolio creation with a currency needs a source that has currency instruments; `--source physical` has none, so the
  end-to-end script (`tools/verify_commands_without_screen.py`) covers help, reports, usage, refusals, quit and EOF on
  every platform, while the writes are tested over a store (`TextCommandsTests`, `BrowserTests`).
- A seeded facts file for the end-to-end script, to run a full buy/sell/undo session through the binary.
- Text forms for the chart's cursor reading and for the heatmap-like presets.
