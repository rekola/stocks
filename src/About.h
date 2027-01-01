#pragma once

// What the about command shows: Markdown in the dialog, plain text where there is no screen.
namespace about {

inline constexpr const char * kTitle = "About";

inline constexpr const char * kMarkdown = R"(# stocks

A **stock data browser** for the terminal and a window: markets, portfolios, news and top performers.

The licences of the third-party code it uses are in THIRD_PARTY_LICENSES.md, with the source at github.com/rekola/stocks.

*Press Escape to close this dialog.*
)";

inline constexpr const char * kText =
    "stocks: a stock data browser for the terminal and a window: markets, portfolios, news and top performers.\n"
    "The licences of the third-party code it uses are in THIRD_PARTY_LICENSES.md, with the source at github.com/rekola/stocks.";

}  // namespace about
