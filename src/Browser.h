#pragma once

#include "DownloadMeter.h"
#include "history/HistoryLoader.h"
#include "model/Period.h"
#include "Operations.h"
#include "Positions.h"
#include "PricePopup.h"
#include "Top.h"
#include "TextCommands.h"
#include "TopPage.h"
#include "icons/IconLoader.h"
#include "model/Store.h"
#include "source/SourceRunner.h"

#include <cellui/Application.h>
#include <cellui/Label.h>
#include <cellui/StatusLine.h>
#include <cellui/Tooltip.h>
#include <cellui/Table.h>
#include <cellui/TagBar.h>

#include <chrono>
#include <functional>
#include <memory>
#include <optional>

// The screen: tags on the top row, the table filling what is between them
// and the info and status lines, laid out again whenever the display changes size.
// A **context** is a view of the store with its own tags, columns and model: Markets (the presets of edges, `Quotes`), Portfolio (the
// portfolios by name, and what the chosen one holds, `Positions`) and News (the presets of news by its kind, newest first, `NewsTable`). Tab goes to the next context and Shift+Tab to the previous; the
// period tags stay and apply to both, and each context keeps its own tag, sort and scroll position while the program runs.
// The period tags at the right end of that row choose the period the Change and the trace columns show (the headings
// name it); it is one for every row, and kept while the session runs.
// Commands (named, run by a key or from the application's command palette) do what
// the keys and the mouse do: show a preset, choose a period, move the focus, quit. A click on a
// heading sorts by it. The status line is the echo area.
// Top is the page of the top performers (Top.h): for each period the cards of the groups that rose most, under the period's heading; the tags are the
// presets of what is ranked (stocks, a market, funds ...), and there are no period tags, since every period is on the page.
enum class Context { Markets, Portfolio, News, Top };
inline constexpr size_t kContextCount = 4;

class Quotes;

class Browser {
 public:
  // Shows what `store` holds: a preset is a market of that name, a row an edge in it.
  // `icons` loads the pictures of the icon column; without it the rows have none.
  // `history` loads the price history of the rows on screen; without it the rows have what the sources gave.
  Browser(cellui::Application & app, std::shared_ptr<Store> store, std::shared_ptr<IconLoader> icons = nullptr,
          std::shared_ptr<HistoryLoader> history = nullptr);

  // What names the single-instrument stream channels for the rows on screen that no list channel carries (`sources::StreamHandle::extraChannelsFor`); without it
  // there are none. Called on the UI thread, with the edges on screen, most wanted first.
  void setExtraChannels(std::function<std::vector<std::string>(const std::vector<EdgeKey> &)> f) { extra_channels_ = std::move(f); }

  // What the data source adapters are doing (`SourceRunner::status`), for the source-status command; without it the command says there is none.
  void setSourceStatus(std::function<std::vector<SourceRunner::Status>()> f) { source_status_ = std::move(f); }

  cellui::Table & table() { return table_; }
  cellui::TagBar & tags() { return tags_; }
  cellui::TagBar & periodTags() { return periods_; }
  Period period() const { return period_; }
  Context context() const { return context_; }
  // The portfolio the Portfolio context shows (none where there is none).
  PortfolioId shownPortfolio() const { return portfolio_; }
  cellui::StatusLine & statusLine() { return status_; }
  // What today is, as a day number, for the date a trade starts with (the system's clock by default; a test sets its own).
  void setToday(std::function<int64_t()> today) { today_ = std::move(today); }
  // The clock that says what is live in a row (Group.h); the machine's by default; a test sets its own. Set before a table is shown.
  void setClock(TimeFn clock) { clock_ = std::move(clock); }
  // How many of the user's changes can be taken back, and made again.
  size_t undoDepth() const { return changes_.undoDepth(); }
  size_t redoDepth() const { return changes_.redoDepth(); }
  // The table of datasets that opens over a price the pointer rests on (Markets only).
  const cellui::Tooltip & pricePopup() const { return price_popup_; }
  // How soon the table follows the store again: a source that writes a page a second, or a store of tens of thousands of
  // rows that changes all the time, is shown at most this often (default a quarter of a second).
  void setMinRefreshInterval(double seconds) { min_refresh_ = seconds; }

 private:
  // The rows of preset `i` from the store's current snapshot.
  void showPreset(int i);
  // Where there is no screen to select a preset on, or the command has arguments (`period=P`, `count=N`), the request is answered by printing the
  // preset's instruments: `top` lists every period's best, else the period's. The commands are the same either way; this is the presenter they use there.
  void printPreset(int i, bool top, const std::string & args);
  // Says something to the person: the status line on a screen, the line prompt or the log where there is none (Application::print).
  void say(const std::string & text);
  // What only a screen's person needs told (which tag is shown): nothing where there is none.
  void announce(const std::string & text);
  // Says what a write did, and shows it where the write took.
  void report(const WriteResult &);
  // A command that only changes what a screen shows: where there is none, it says so.
  bool needsScreen(const char * what);
  // The positions of the `i`th portfolio of the tags.
  void showPortfolio(int i);
  // The news of the `i`th news preset.
  void showNews(int i);
  void refreshNews(std::shared_ptr<const Snapshot>);
  // The top performers of the `i`th Top preset, as the page of cards.
  void showTop(int i);
  void refreshTop(std::shared_ptr<const Snapshot>);
  // The edge a card stands for (one member of its group), if there is one at the place.
  std::optional<EdgeKey> topEdge(int section, int index) const;
  // The chart of a card's line over its period, and its info.
  void openTopChart(int section, int index);
  void showTopInfo(const EdgeKey &);
  // Tells the history loader which edges the cards on the page are made of, each for the period it is shown in.
  void requestTopHistory();
  // What a tag stands for in the context shown.
  void showTag(int i);
  void showContext(Context);
  void nextContext(int delta);
  // What a context's view was when it was left, and puts it back.
  void saveView();
  void restoreView();
  // Puts the tags and the model of the context shown in place.
  void enterContext();
  // The portfolios as tags, by name; true if they were not those shown. `prefer` is the one to keep selected, if it is still there.
  bool syncPortfolioTags(const Snapshot &, PortfolioId prefer);
  // The line that says there is nothing to show where there is none, over the table; hidden otherwise.
  void showEmptyHint();
  void refreshPortfolio(std::shared_ptr<const Snapshot>);
  // The key a row is known by across refreshes (an edge in Markets, a position in Portfolio).
  std::optional<EdgeKey> selectedKey() const;
  int rowOfKey(const EdgeKey &) const;
  // The same for the News context: an item is its dataset and its id.
  std::string selectedNewsKey() const;
  int rowOfNewsKey(const std::string &) const;
  // Tells the icon loader which rows are on screen and near it: those first, then the screens after and before.
  void requestIcons();
  // Shows `period` in the change and the trace columns, their headings and the period tags.
  void showPeriod(Period);
  void setColumns();
  // Gives the model the columns that preset `preset` and the display's width call for (the day's volume and the market value only on a wide
  // display, and only where the preset is of instruments that have them); whether the table's columns changed.
  bool arrangeColumns(Quotes &, int preset) const;
  // Tells the history loader which rows are on screen and near it, when that changed.
  void requestHistory();
  // Opens or closes the popup of the datasets behind a price, by the cell `row` and `column` of the table the pointer rests on (-1: none).
  void updatePricePopup(int row, int column);
  // Shows what the store holds now, keeping the sort, the scroll position and the selected row.
  void refresh();
  // The view is changed by what arrives (the store's data, icons, a source's message) only once every min_refresh_, all at
  // the same time: whatever is waiting is shown together when it is time, and at once when it has been a while. True while
  // something still waits: the loop is woken when it is time (`flushWait()`), no frame asks for the next in the meantime.
  bool flushUpdates();
  // How long the loop may wait before what waits is shown, in milliseconds: none when it is time, and negative when nothing waits or the frame
  // for it has been asked for (a loop that is told "now" until the frame has started would spin in the meantime).
  int flushWait() const;
  double refreshWait() const;  // seconds the view keeps what it shows, whatever arrives
  void layout(int rows, int cols);
  // The info line's help: the keys as this display's keymap binds them.
  void showHelp();
  // The link text from the backend, drawn again when it changed.
  void showLink();
  void showDownload();
  bool sampleDownload();
  int downloadWait() const;
  static constexpr double kDownloadInterval = 0.5;  // seconds between the readings of the meter
  // The attribute viewer for the selected row, from the store's snapshot now.
  void showInfo();
  // The transactions of the selected position (or the one the menu was opened on) in the portfolio shown, as a table: to see that
  // what was entered is right. Only the Portfolio context has positions.
  void showTransactions();
  // The data source adapters and whether each is working, as a dialog.
  void showSourceStatus();
  void showAbout();
  // The selected row's trace of the period shown as a large chart over the dimmed screen: the line, its values and dates, and a cursor
  // to read it with. A click on a trace cell opens it for that row, and so does Enter on one.
  void showChart();
  // The chart of `row`, if `column` is a trace column.
  void openChartAt(int row, int column);
  // Whether the history of an edge for a period is on its way (the loader has work and the bars that cover it are not there): what a chart says
  // while it waits.
  bool historyLoading(const Snapshot &, const EdgeKey &, Period) const;
  // Brings the chart that is open up to date with the store: set while one is open, run when bars arrive (StoreChanged) and when the loader
  // stops or starts, since the data it was built from, once, is not what it has later.
  std::function<void()> chart_refresh_;
  bool chart_busy_ = false;
  // The menu of a row (the button at the end of it): info, a position's transactions, buy and sell, and the lists it can be put on or
  // taken off.
  void openMenu(int row);
  // The screen cell of a row's menu button, which the menu opens from.
  std::pair<int, int> menuAnchor(int row) const;
  // Puts the selected row (or the one the menu was opened on) on a list of kLists, or takes it off; the user's change, which undo takes back.
  void changeList(size_t list, bool add);
  // What a row is called in the menu's title and in messages.
  std::string rowLabel(int row) const;
  void defineCommands();
  TextCommands::Environment textEnvironment();
  void bindKeys();

  // The forms of the user's changes to her portfolios (src/BrowserPortfolio.cpp): they collect the fields and hand them to PortfolioOperations,
  // which is also what the commands with arguments end in.
  void trade(portfolio::Side);
  // Asks a name and a currency and makes the portfolio, which becomes the one shown; none if it was cancelled.
  std::optional<PortfolioId> makePortfolio(const std::string & title);
  void renamePortfolio();
  void deletePortfolio();
  // The portfolio the commands act on: the one shown, or the last one shown.
  PortfolioId currentPortfolio() const;
  // Shows what a write changed now, bypassing the pause between refreshes: the user asked for it.
  void wrote();

  cellui::Application & app_;
  std::shared_ptr<Store> store_;
  ChangeHistory changes_;
  PortfolioOperations operations_;
  TextCommands text_;
  std::shared_ptr<IconLoader> icons_;
  std::shared_ptr<HistoryLoader> history_;
  std::function<std::vector<std::string>(const std::vector<EdgeKey> &)> extra_channels_;
  std::function<std::vector<SourceRunner::Status>()> source_status_;
  cellui::TagBar tags_, periods_;
  Period period_ = kDefaultPeriod;
  // How much room the display gives the markets table: narrow (under 110 cells) hides the high and low columns and has narrow ones, wide (140 and up) has
  // the roomiest (setColumns, layout).
  enum class Fit { Narrow, Medium, Wide };
  Fit fit_ = Fit::Medium;
  cellui::Table table_;
  TopPage top_;         // the Top context's page, where the table is
  TopLists top_lists_;  // what it shows: the edge of each card, by period
  int shown_top_ = -1;  // the Top preset it shows
  int top_count_ = 0;   // how many winners and how many losers each period has: a row of the width's columns each
  std::vector<std::pair<EdgeKey, Period>> top_wanted_, top_sent_;  // the members of its cards, each for the period of its section; what the loader was last told
  int64_t top_sent_minute_ = -1;
  cellui::Label info_;
  cellui::Label hint_;  // over the table's first rows where the Portfolio context has nothing to show
  cellui::Label down_;  // what the sources are sending in, left of the link
  DownloadMeter meter_;
  double last_download_shown_ = 0;
  uint64_t shown_total_ = 0;
  bool download_shown_ = false;   // the meter has been read and shown once
  bool download_active_ = false;  // data came since the last reading, or the rate is still falling
  cellui::Label link_;  // the display's link, at the right end of the info line
  cellui::StatusLine status_;
  cellui::Tooltip price_popup_;
  int hover_row_ = -1, hover_column_ = -1;  // the cell the pointer rests on, as the table said (model row, column), while it does
  uint64_t shown_version_ = 0;  // of the snapshot the table shows
  int shown_preset_ = -1;       // the preset the table shows
  int shown_news_ = -1;         // the news preset the table shows
  Context context_ = Context::Markets;
  PortfolioId portfolio_;                    // the portfolio the Portfolio context shows
  std::vector<PortfolioId> portfolio_ids_;   // the portfolios, as the tags of the Portfolio context list them
  bool restoring_ = false;                   // the tags are being put back: choosing one is not a user's choice
  // What each context was left as: its tag, sort and scroll position (and the row), kept while the program runs.
  struct View {
    int tag = 0;
    PortfolioId portfolio;
    int sort_column = -1;
    cellui::SortOrder sort_order = cellui::SortOrder::NONE;
    int first_position = 0;
    std::optional<EdgeKey> selected;
    std::string news;  // the item selected in News
  };
  View views_[kContextCount];
  std::function<int64_t()> today_;
  TimeFn clock_;
  PortfolioId last_traded_;  // the portfolio the last trade went to: where the next is offered
  // What the history loader was last told is wanted: the edges, in the order sent, and the period. The edges themselves and
  // not where the view is, as a sort (a click on a heading, or a store change that sorts again) puts other edges at the
  // same positions.
  std::vector<EdgeKey> history_edges_, history_scratch_;
  std::optional<Period> history_period_;
  int64_t history_minute_ = 0;  // the wall minute it was told in: told again every minute, for the requests that have expired
  double min_refresh_ = 0.25;
  double refresh_cost_ = 0;  // seconds the last refresh took: the next waits longer than that many times over, so loading never keeps the UI busy
  std::chrono::steady_clock::time_point last_refresh_{};
  // The row a menu or a click on a trace was opened on, by what it shows (the key of its edge or position), while the command it runs: not the selected one,
  // and found again by its key since the rows may have moved, or gone, meanwhile.
  std::optional<EdgeKey> action_key_;
  std::optional<PortfolioId> action_portfolio_;
  // The model row the command is for: the one the action is on, else the selected; -1 where it is gone.
  int actionRow() const;
  // Makes `row` the one the commands run meanwhile are for.
  class ActionScope {
   public:
    ActionScope(Browser &, int row);
    ~ActionScope();
    ActionScope(const ActionScope &) = delete;
    ActionScope & operator=(const ActionScope &) = delete;

   private:
    Browser & browser_;
    std::optional<EdgeKey> key_;
    std::optional<PortfolioId> portfolio_;
  };
  bool flush_requested_ = false;  // the frame that shows what waits has been asked for
  bool pending_ = false;        // the store changed and the table does not show it yet
  bool icons_pending_ = false;  // an icon arrived and the table does not show it yet
  std::optional<std::string> message_pending_;  // what a source said, not yet on the status line
  cellui::Connection top_open_, period_tag_, button_, chart_click_, chart_enter_, resized_, display_, tag_, message_, frame_, changed_, said_, loaded_, hovered_, pressed_, wheeled_, key_;
};
