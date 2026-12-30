# stocks

[![Linux x86-64](https://github.com/rekola/stocks/actions/workflows/ci-linux-x86_64.yml/badge.svg)](https://github.com/rekola/stocks/actions/workflows/ci-linux-x86_64.yml)
[![Linux ARM64](https://github.com/rekola/stocks/actions/workflows/ci-linux-arm64.yml/badge.svg)](https://github.com/rekola/stocks/actions/workflows/ci-linux-arm64.yml)
[![Windows x86-64](https://github.com/rekola/stocks/actions/workflows/ci-windows-x86_64.yml/badge.svg)](https://github.com/rekola/stocks/actions/workflows/ci-windows-x86_64.yml)
[![macOS ARM64](https://github.com/rekola/stocks/actions/workflows/ci-macos-arm64.yml/badge.svg)](https://github.com/rekola/stocks/actions/workflows/ci-macos-arm64.yml)

![Screenshot](https://raw.githubusercontent.com/rekola/stocks/refs/heads/main/assets/screenshot1.png)

A stock data browser for the terminal and a GTK window, built on
[cellui](https://github.com/rekola/cellui).

- **Markets**: a sortable table of shares, funds, indices, currencies and crypto, commodities and interest rates, with
  a price trace on each row. It stays fast with tens of thousands of rows.
- **Portfolios**: record buys and sells and see each position's value and P&L.
- **News**: headlines about instruments, markets and countries.
- **Top**: the best performers of every period, from a day to ten years, as cards with a line, a price and the change.
- **Charts** of any row over a period from a day to ten years.
- Works offline: the last prices are kept between runs.

## Build

    cmake -B build
    cmake --build build -j

You need CMake, a C++ compiler, utf8proc (`libutf8proc-dev`; fetched where it is not installed) and, except on Windows, libcurl
(`libcurl4-openssl-dev`). The window needs GTK 4.10 or later; without it the program runs in the terminal only.
`libsdl3-dev` (Ubuntu 25.04 or later; SDL3 is never built from source) adds the Vulkan window (`--ui vulkan`), which is the
default where the machine has a GPU for it; `STOCKS_ENABLE_VULKAN` is on where SDL3 is found.
The other dependencies are fetched by CMake. To build against a local checkout of cellui, add
`-DFETCHCONTENT_SOURCE_DIR_CELLUI=/path/to/cellui`.

The build is `Release` unless `-DCMAKE_BUILD_TYPE` says otherwise. Where `ccache` is installed, CMake compiles through it
(`-DCMAKE_CXX_COMPILER_LAUNCHER=` turns that off).

The market-data server (`server/`, [docs](docs/market-server.md)) is not part of this build and none of its libraries are fetched.
To build it too, add `-DSTOCKS_BUILD_SERVER=ON` (not on Windows).

## Run

    build/stocks                      # default UI and data sources
    build/stocks --ui terminal        # or --ui window, --ui vulkan
    build/stocks --market XHEL        # keep only one market of the instrument list (repeatable)

Common keys:

| key | does |
|---|---|
| arrows, PgUp/PgDn, Home/End | move |
| `Tab`, `Shift+Tab` | switch between Markets, Portfolio, News and Top |
| `]`, `[` | next / previous period (1d … 10y) |
| `c` or `Enter` on a trace | show the row as a large chart |
| `i` | everything known about the row |
| `M-x` (`Ctrl+Shift+P` in the desktop keymap) | command palette: every command, its description and key |
| `C-x C-c` (`Ctrl+Q` in the desktop keymap) | quit |

The mouse works too: click a heading to sort, a tag or row to choose it, a trace to chart it, and the ≡ button at
the end of a row for its menu (info, buy, sell, watchlist).

## Documentation

- [User guide](docs/guide.md): the contexts, portfolios, the watchlist, the data sources, all the command-line
  options and where data is kept.
- [Quick start: server and client](docs/quick-start-server.md): database, user, config, service and client in one page
- [Market-data server](docs/market-server.md): `market-ingest` and `market-server`, which load historical data
  into a database and serve it to the app.
- [Glossary](docs/glossary.md) of the project's terms.
- Design plans: [data model](plans/data-model.md), [portfolios](plans/portfolios.md),
  [server](plans/server.md), [calendars](plans/calendars.md), [quotes](plans/quotes.md),
  [embeddings](plans/embeddings.md).

## Tests

    cmake --build build -j
    ctest --test-dir build --output-on-failure

`stocks_tests` drives the browser on a test display (keys in, what it shows out); `market_tests` (with `-DSTOCKS_BUILD_SERVER=ON`) tests the
market-data server's stores. See the [user guide](docs/guide.md#tests) for running them against MariaDB.
