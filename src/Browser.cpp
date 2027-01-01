#include <cstring>
#include "source/Http.h"
#include "Browser.h"
#include "About.h"
#include "load/Watched.h"

#include "AttributeView.h"
#include "CommandArguments.h"
#include "PresetList.h"
#include "Reports.h"
#include "Cards.h"
#include "ChartData.h"
#include "SourceStatus.h"
#include "TransactionsView.h"
#include "News.h"
#include "PricePopup.h"
#include "Quotes.h"
#include "model/Dates.h"
#include "source/Source.h"

#include <cellui/ChartModal.h>
#include <cellui/FormModal.h>
#include <cellui/InfoModal.h>
#include <cellui/PopupMenu.h>
#include <cellui/Layout.h>

#include <algorithm>
#include <cassert>
#include <cmath>

using namespace cellui;

namespace {

// A preset is a selection of rows: of the groups (an instrument in a unit, whatever markets list it) of the kinds it names, or of a list the user keeps. One
// that names a market (by its MIC) is the exception: it shows what that market says, the groups with a member there and the member's own
// numbers. No mic is every market. A preset with a `list` is the groups the user put on that list (kLists, below).
struct Preset {
  const char * tag;
  const char * command;
  const char *mic = nullptr;
  KindSet kinds;
  const char * list = nullptr;
  // The columns beside the price that suit its instruments, where the display is wide enough for them: what was traded over the period, in currency
  // (what anything with bars can say) and the size of the issue: a company's market value, or a fund's net assets, each the number of shares (units) kept
  // for the instrument at the price now, so that it moves with the price. A preset of instruments that have neither (currency pairs, indices) leaves them out;
  // one of a mix (All, the watchlist) has them, empty where a row has no number.
  bool volume = false;
  Quotes::Size size = Quotes::Size::None;
  const char * without = nullptr;  // of every market but not the groups that are only on this one (Commodities: the physical items are on XOFF only)
};
constexpr Preset kPresets[] = {
    {"Commodities", "show-commodities", nullptr, InstrumentKind::Commodity, nullptr, true, Quotes::Size::None, kOffExchange},
    {"Nasdaq Helsinki", "show-nasdaq-helsinki", "XHEL", {}, nullptr, true, Quotes::Size::MarketCap},
    {"Currencies", "show-currencies", nullptr, {InstrumentKind::Currency, InstrumentKind::Crypto}},  // the coins are money too
    {"Indices", "show-indices", nullptr, InstrumentKind::Index},
    {"Funds", "show-funds", nullptr, InstrumentKind::Fund, nullptr, false, Quotes::Size::NetAssets},  // of every market, whoever lists them
    {"ETFs", "show-etfs", nullptr, InstrumentKind::Etf, nullptr, true},                // of every market
    {"Certificates", "show-certificates", nullptr, InstrumentKind::Certificate, nullptr, true},
    // What is held in hand and traded off exchange: the estimated gold bar and coin now, platinum and scrap gold when they come. Commodities on XOFF.
    {"Physical", "show-physical", kOffExchange, InstrumentKind::Commodity},
    {"All", "show-all", nullptr, {}, nullptr, true, Quotes::Size::MarketCap},
    {"Watchlist", "show-watchlist", nullptr, {}, "watchlist", true, Quotes::Size::MarketCap}};

// The lists the user keeps, each a code (what the store keeps its edges under) and a name. A row is put on one from its menu, and the
// list is shown by the preset that names it (kPresets): a new list is a line here and a line there, and the menu, the commands
// (add-to-<code>, remove-from-<code>) and the undo follow.
struct UserList {
  const char * code;
  const char * name;
};
constexpr UserList kLists[] = {{"watchlist", "Watchlist"}};

// A news preset is a selection of the news by what it says under a predicate: its kind (press release, analysis, news), or, with
// `general`, the news that is about nothing in particular.
struct NewsPreset {
  const char * tag;
  const char * command;
  const char * kind = nullptr;
  bool general = false;
};
constexpr NewsPreset kNewsPresets[] = {{"All", "show-all-news"},
                                       {"Press releases", "show-press-releases", kPressRelease},
                                       {"Analyses", "show-analyses", kAnalysis},
                                       {"News", "show-news-stories", kNewsStory},
                                       {"General", "show-general-news", nullptr, true}};

std::function<bool(const NewsItem &)> newsKeep(const NewsPreset & preset) {
  if (preset.general) return [](const NewsItem & n) { return n.about.empty(); };
  if (!preset.kind) return {};
  const std::string kind = preset.kind;
  return [kind](const NewsItem & n) { return newsText(n, predicate::kind) == kind; };
}

// The one button at the end of a row opens the row's menu: the hamburger, three equal lines (U+2261, identical to, in Mathematical
// Operators with the circled plus and minus that were here before), which the monospace fonts terminals and the window use have, one
// cell wide. The trigram (U+2630) is in fewer of them and its lines came with margins of their own where it was not.
// From these many columns the markets table has all its columns (medium), and its roomiest widths (wide); below the first (a terminal of 80) it has
// no high and low columns and narrower ones.
constexpr int kMediumCols = 110, kWideCols = 140;
constexpr const char * kMenuGlyph = "\xE2\x89\xA1";

Quotes::Scope scopeOf(const Snapshot & snapshot, const Preset & preset) {
  if (!preset.mic)
    return {.all = true, .without = preset.without ? snapshot.findMarket(preset.without) : std::nullopt, .kinds = preset.kinds};
  return {.market = snapshot.findMarket(preset.mic), .kinds = preset.kinds};
}

// The edges of a preset, one for each group that is a row: a list's, a market's, or everything.
std::vector<EdgeKey> edgesOf(const Snapshot & snapshot, const Preset & preset) {
  if (preset.list) {
    std::vector<EdgeKey> keys;
    for (const GroupKey & group : snapshot.listMembers(preset.list))
      if (const std::vector<EdgeKey> members = membersOf(snapshot, group); !members.empty()) keys.push_back(members.front());
    return keys;
  }
  if (!preset.mic) {
    std::vector<EdgeKey> keys = allQuoteEdges(snapshot, preset.without ? snapshot.findMarket(preset.without) : std::nullopt);
    std::erase_if(keys, [&](const EdgeKey & k) { return !preset.kinds.admits(snapshot.kind(k.base)); });
    return keys;
  }
  if (const auto market = snapshot.findMarket(preset.mic)) return quoteEdges(snapshot, *market, preset.kinds);
  return {};
}

// Whether two lists of edges stand for the same groups, in any order.
bool sameEdges(const std::vector<EdgeKey> & a, const std::vector<EdgeKey> & b) {
  if (a.size() != b.size()) return false;
  std::vector<GroupKey> x, y;
  for (const EdgeKey & k : a) x.push_back(groupOf(k));
  for (const EdgeKey & k : b) y.push_back(groupOf(k));
  std::sort(x.begin(), x.end());
  std::sort(y.begin(), y.end());
  return x == y;
}

// The room the presets are given beside the period tags before those go: the tags wrap onto lines, and the period tags come only where
// what is left is wide enough to be worth wrapping in.
constexpr int kMinPresetCols = 40;
// The most lines the presets may take, so that the table keeps the screen.
constexpr int kMaxPresetLines = 4;

// Wide enough for "Link: Full speed, 480 kB/s, RTT 38 ms (pinned)".
constexpr int kLinkCols = 52;
// Wide enough for "Down: 123 MB/s, 999 GB in all ".
constexpr int kDownCols = 32;

}  // namespace

Browser::Browser(Application & app, std::shared_ptr<Store> store, std::shared_ptr<IconLoader> icons,
                 std::shared_ptr<HistoryLoader> history)
    : app_(app), store_(std::move(store)), operations_(*store_, changes_), text_(store_, changes_, textEnvironment()), icons_(std::move(icons)), history_(std::move(history)), tags_(app.root()), periods_(app.root()), table_(app.root(), app.charts()), top_(app.root(), app.charts()), info_(app.root()), hint_(app.root()), down_(app.root()), link_(app.root()), status_(app.root()), price_popup_(app.root()) {
  tags_.attach(app.widgets());
  periods_.attach(app.widgets());
  table_.attach(app.widgets());
  top_.attach(app.widgets());
  top_.show(false);
  info_.attach(app.widgets());
  hint_.attach(app.widgets());
  down_.attach(app.widgets());
  link_.attach(app.widgets());
  status_.attach(app.widgets());
  std::vector<std::string> tags;
  for (const Preset & preset : kPresets) tags.push_back(preset.tag);
  tags_.setTags(std::move(tags));
  std::vector<std::string> periods;
  for (size_t i = 0; i < kPeriodCount; i++) periods.push_back(info(static_cast<Period>(i)).label);
  periods_.setTags(std::move(periods));
  info_.setColors(&StyleProvider::info_line_fg_color, &StyleProvider::info_line_bg_color);
  hint_.setVisible(false);
  link_.setColors(&StyleProvider::info_line_fg_color, &StyleProvider::info_line_bg_color);
  down_.setColors(&StyleProvider::info_line_fg_color, &StyleProvider::info_line_bg_color);
  down_.setStyle({TextFont::PROPORTIONAL, TextOverflow::ELLIPSIS, kPlainFace, TextAlign::RIGHT});
  link_.setStyle({TextFont::PROPORTIONAL, TextOverflow::ELLIPSIS, kPlainFace, TextAlign::RIGHT});
  setColumns();
  defineCommands();
  bindKeys();
  showHelp();
  showLink();
  showDownload();
  layout(app.rows(), app.cols());
  resized_ = app.resized.connect([this](int rows, int cols) { layout(rows, cols); });
  // The keymap profile (the help's key names) and the theme's colours come with the display.
  display_ = app.display_changed.connect([this] {
    showHelp();
    info_.render();
    showLink();
    showDownload();
  });
  // A change of the link shows in the info line, so a frame is wanted.
  app.backend().setLinkHandler([this](const LinkStatus &) {
    showLink();
    app_.requestFrame();
  });
  // The menu button opens the menu of the row it was clicked on; the selection stays where it was.
  button_ = table_.button_clicked.connect([this](int row, int, int) { openMenu(row); });
  // Enter on a card, or a click on one, opens the chart of its line.
  top_open_ = top_.activated.connect([this](int section, int index) { openTopChart(section, index); });
  // A click on a trace cell, or Enter on one, opens its chart.
  chart_click_ = table_.cell_clicked.connect([this](int row, int column) { openChartAt(row, column); });
  chart_enter_ = table_.cell_activated.connect([this](int row, int column) { openChartAt(row, column); });
  period_tag_ = periods_.chosen.connect([this](int i) {
    if (i >= 0) showPeriod(static_cast<Period>(i));
  });
  periods_.select(static_cast<int>(period_));
  tag_ = tags_.chosen.connect([this](int i) {
    if (i < 0 || restoring_) return;
    showTag(i);
    table_.select(0);
    if (context_ == Context::News) announce(std::string("Showing ") + kNewsPresets[i].tag + " news");
    else if (context_ == Context::Top) announce(std::string("Showing Top: ") + kPresets[i].tag);
    else if (context_ == Context::Markets) announce(std::string("Showing ") + kPresets[i].tag);
    else if (const auto positions = std::dynamic_pointer_cast<Positions>(table_.model())) announce(positions->summary());
  });
  changed_ = table_.on<StoreChanged>([this](const StoreChanged &, EventContext &) {
    pending_ = true;
    flushUpdates();
    if (chart_refresh_) chart_refresh_();
    app_.requestFrame();  // the data came from another thread, not from an input
    return Handled::no;
  });
  // An icon arrived on the loader's thread: draw the table again where it is (no new model, so the scroll position, the
  // selection and the sort stay).
  loaded_ = table_.on<IconsLoaded>([this](const IconsLoaded &, EventContext &) {
    icons_pending_ = true;
    flushUpdates();
    app_.requestFrame();
    return Handled::no;
  });
  said_ = table_.on<SourceMessage>([this](const SourceMessage & m, EventContext &) {
    message_pending_ = m.text;
    flushUpdates();
    app_.requestFrame();
    return Handled::no;
  });
  // The pointer resting on a price opens the table of the datasets it is made from; a press, the wheel or a key closes it, and the frame brings it
  // up to date (the prices, the sort or the scroll position may have changed under it).
  hovered_ = table_.cell_hovered.connect([this](int row, int column) {
    hover_row_ = row;
    hover_column_ = column;
    updatePricePopup(row, column);
  });
  auto close = [this](auto &&...) {
    hover_row_ = hover_column_ = -1;
    price_popup_.hide();
    return Handled::no;
  };
  pressed_ = table_.on<MouseDown>(close, Phase::capture);
  wheeled_ = table_.on<Wheel>(close, Phase::capture);
  key_ = table_.on<KeyDown>(close, Phase::capture);
  message_ = app.message.connect([this](const std::string & text) { status_.setMessage(text); });
  tags_.select(0);
  app.input().setFocus(&table_);
  // The table eases to a scroll position where the display scrolls smoothly: it moves with each frame, and asks for the next.
  frame_ = app.frame_started.connect([this](double seconds) {
    flush_requested_ = false;
    requestIcons();
    requestHistory();
    // A chart that is open says it is loading while the loader works: it is told when that stops or starts.
    if (chart_refresh_ && history_ && history_->busy() != chart_busy_) {
      chart_busy_ = !chart_busy_;
      chart_refresh_();
    }
    flushUpdates();
    if (context_ == Context::Top) {
      requestTopHistory();
      if (top_.render()) app_.requestFrame();
      return;
    }
    if (price_popup_.visible()) updatePricePopup(hover_row_, hover_column_);
    if (table_.tick(seconds)) app_.requestFrame();
  });
  // The loop is woken for what is not a frame's own work: the meter is looked at twice a second, and what arrived and was held back is shown
  // when the wait is over. A frame is asked for only when there is something to show; a frame that asked for the next to see whether it was time
  // yet would draw 800 frames a second.
  app.setBeforeTurn([this] {
    const int download = downloadWait(), flush = flushWait();
    return flush < 0 ? download : std::min(download, flush);
  });
  app.setAfterTurn([this](bool) {
    if (downloadWait() == 0 && sampleDownload()) app_.requestFrame();
    if (flushWait() == 0) {
      flush_requested_ = true;
      app_.requestFrame();
    }
  });
}

void Browser::say(const std::string & text) { app_.print(text); }

void Browser::announce(const std::string & text) {
  if (app_.hasScreen()) say(text);
}

bool Browser::needsScreen(const char * what) {
  if (app_.hasScreen()) return false;
  say(std::string(what) + " only changes what a screen shows, and there is none here");
  return true;
}

Browser::ActionScope::ActionScope(Browser & browser, int row) : browser_(browser), key_(browser.action_key_), portfolio_(browser.action_portfolio_) {
  browser.action_key_.reset();
  browser.action_portfolio_.reset();
  if (row < 0) return;
  if (auto * quotes = dynamic_cast<const Quotes *>(browser.table_.model().get())) {
    if (row < quotes->rowCount()) browser.action_key_ = quotes->edge(row);
  } else if (auto * positions = dynamic_cast<const Positions *>(browser.table_.model().get())) {
    if (row < positions->rowCount()) {
      browser.action_key_ = positions->key(row);
      browser.action_portfolio_ = positions->portfolio();
    }
  }
}

Browser::ActionScope::~ActionScope() {
  browser_.action_key_ = key_;
  browser_.action_portfolio_ = portfolio_;
}

int Browser::actionRow() const {
  if (!action_key_) return table_.selectedRow();
  // The row the action was opened on, wherever the model has put it since (a sort, a refresh); none if it has left or another portfolio is shown.
  if (action_portfolio_) {
    const auto * positions = dynamic_cast<const Positions *>(table_.model().get());
    if (!positions || positions->portfolio() != *action_portfolio_) return -1;
  }
  return rowOfKey(*action_key_);
}

void Browser::setColumns() {
  if (context_ == Context::Top) return;  // the page of cards has no columns, and the table's are the last context's own until it is shown again
  if (context_ == Context::News) {
    table_.setColumns({{.title = "Time (UTC)", .width = 16},
                       {.title = "Kind", .width = 14},
                       {.title = "Headline", .width = 0},
                       {.title = "About", .width = 26},
                       {.title = "Source", .width = 9}});
    return;
  }
  if (context_ == Context::Markets) {
    const auto quotes = std::dynamic_pointer_cast<Quotes>(table_.model());
    // Three steps by the width of the display (Fit). There is no column for the market or the dataset: a row is what its markets and datasets say
    // together, and Show info says which.
    //   narrow (80)   no Low and High columns (the table has 8): icon 2, Base 12 (an ISIN), Quote 5, Price 9, Change 10, trace 10, menu 1 and 7 gaps
    //                 leave the Name 23 cells at 80 columns (the scrollbar has the last one);
    //   medium (110)  all 10: Base 12, Quote 6, Price 9, Change 11, Low 9, High 9, trace 12, menu 1 and 9 gaps leave the Name 29 at 110;
    //   wide (140)    trace 16, and Bid and Ask 9 each: the Name has about 35 at 140.
    std::vector<cellui::TableColumn> columns = {{.title = "", .width = 2, .sortable = false, .icon = true, .icon_fallback = true},
                                                {.title = "Base", .width = 12},
                                                {.title = "Quote", .width = fit_ == Fit::Narrow ? 5 : 6},
                                                {.title = "Name", .width = 0},
                                                {.title = "Price", .width = 9, .align = Align::RIGHT}};
    // The best bid and ask the sources say, beside the price, where the display has room (arrangeColumns).
    if (quotes && quotes->has(Quotes::BID)) {
      columns.push_back({.title = "Bid", .width = 9, .align = Align::RIGHT});
      columns.push_back({.title = "Ask", .width = 9, .align = Align::RIGHT});
    }
    columns.push_back({.title = changeTitle(period_), .width = fit_ == Fit::Narrow ? 10 : 11, .align = Align::RIGHT});
    if (fit_ != Fit::Narrow) {
      columns.push_back({.title = lowTitle(period_), .width = 9, .align = Align::RIGHT});
      columns.push_back({.title = highTitle(period_), .width = 9, .align = Align::RIGHT});
    }
    // Where the preset has them and the display has room (arrangeColumns): the period's turnover (volume in currency) and the size of the issue, before the trace.
    if (quotes && quotes->has(Quotes::VOLUME)) columns.push_back({.title = "Turnover", .width = 9, .align = Align::RIGHT});
    if (quotes && quotes->has(Quotes::SIZE)) columns.push_back({.title = quotes->size() == Quotes::Size::NetAssets ? "Net assets" : "Mkt cap", .width = 10, .align = Align::RIGHT});
    columns.push_back({.title = info(period_).trace, .width = fit_ == Fit::Narrow ? 10 : fit_ == Fit::Medium ? 12 : 16, .sortable = false, .trace = true});
    columns.push_back({.title = "", .buttons = {kMenuGlyph}});
    table_.setColumns(std::move(columns));
    return;
  }
  const auto positions = std::dynamic_pointer_cast<Positions>(table_.model());
  table_.setColumns({{.title = "", .width = 2, .sortable = false, .icon = true, .icon_fallback = true},
                     {.title = "Symbol", .width = 12},
                     {.title = "Name", .width = 0},
                     {.title = "Quantity", .width = 8, .align = Align::RIGHT},
                     {.title = "Avg cost", .width = 8, .align = Align::RIGHT},
                     {.title = "Price", .width = 8, .align = Align::RIGHT},
                     {.title = positions ? positions->valueTitle() : "Value", .width = 10, .align = Align::RIGHT},
                     {.title = "Weight", .width = 6, .align = Align::RIGHT},
                     {.title = "P&L", .width = 8, .align = Align::RIGHT},
                     {.title = "P&L %", .width = 7, .align = Align::RIGHT},
                     {.title = changeTitle(period_), .width = 10, .align = Align::RIGHT},
                     {.title = info(period_).trace, .width = 12, .sortable = false, .trace = true},
                     {.title = "", .buttons = {kMenuGlyph}}});
}

void Browser::showPeriod(Period period) {
  if (context_ == Context::Top) {
    say("The top performers are shown for every period");
    return;
  }
  if (period == period_) {
    if (!app_.hasScreen()) say(std::string("Showing ") + info(period_).trace);
    return;
  }
  period_ = period;
  periods_.select(static_cast<int>(period_));  // the tag, where there are tags (its own signal finds the period shown)
  if (auto quotes = std::dynamic_pointer_cast<Quotes>(table_.model())) quotes->setPeriod(period_);
  if (auto positions = std::dynamic_pointer_cast<Positions>(table_.model())) positions->setPeriod(period_);
  setColumns();  // the headings; the sort and the scroll position stay
  table_.modelChanged();
  say(std::string("Showing ") + info(period_).trace);
  app_.requestFrame();
}

bool Browser::arrangeColumns(Quotes & quotes, int preset) const {
  const bool wide = fit_ == Fit::Wide;
  return quotes.setLayout(fit_ == Fit::Narrow, wide && kPresets[preset].volume, wide ? kPresets[preset].size : Quotes::Size::None, wide);
}

void Browser::printPreset(int i, bool top, const std::string & text) {
  const std::string usage = std::string(top ? "show-top-" : "show-") + (kPresets[i].command + std::strlen("show-")) + " [period=PERIOD] [count=N]";
  const CommandArguments args = CommandArguments::parse(text);
  std::string why = args.error;
  if (why.empty()) why = args.checkOptions({"period", "count"});
  if (why.empty() && !args.words.empty()) why = "unexpected word \"" + args.words.front() + "\"";
  Period period = period_;
  if (why.empty() && args.has("period")) {
    if (const auto named = TextCommands::periodNamed(*args.option("period"))) period = *named;
    else why = "No period called " + *args.option("period");
  }
  size_t count = top ? 10 : 20;
  if (why.empty() && args.has("count")) {
    const auto n = parseFormNumber(*args.option("count"));
    if (!n || *n < 1 || *n > 1000 || *n != std::floor(*n)) why = "count= is a whole number from 1 to 1000";
    else count = static_cast<size_t>(*n);
  }
  if (!why.empty()) {
    say(why + "\nusage: " + usage);
    return;
  }
  const auto snapshot = store_->snapshot();
  const Preset & preset = kPresets[i];
  const std::optional<MarketId> market = preset.mic ? snapshot->findMarket(preset.mic) : std::nullopt;
  PresetListScope scope;
  scope.period = period;
  scope.count = count;
  scope.title = std::string(preset.tag) + (top ? ": top performers" : ": best performers");
  scope.top = TopScope{market, {}, clock_};
  const std::string ellipsis = app_.asciiOutput() ? "~" : "\xE2\x80\xA6";
  app_.printLines(presetLines(*snapshot, edgesOf(*snapshot, preset), scope, app_.outputColumns(), ellipsis));
}

void Browser::showPreset(int i) {
  auto snapshot = store_->snapshot();
  // The sort follows its column to the next preset's table, which may have others: by the model's own column.
  const int column = table_.sortColumn();
  const SortOrder order = table_.sortOrder();
  const auto before = std::dynamic_pointer_cast<Quotes>(table_.model());
  const int own = !before ? column : before->ownColumn(column);
  auto quotes = std::make_shared<Quotes>(snapshot, edgesOf(*snapshot, kPresets[i]), icons_);
  quotes->setClock(clock_);
  quotes->setPeriod(period_);
  arrangeColumns(*quotes, i);
  if (kPresets[i].mic && !kPresets[i].list) quotes->setMarket(snapshot->findMarket(kPresets[i].mic));
  table_.setModel(quotes);
  setColumns();
  if (column >= 0) {
    const int now = own >= 0 ? quotes->tableColumn(own) : -1;
    table_.sortBy(now, now >= 0 ? order : SortOrder::NONE);  // a column this preset does not have: no sort
  }
  shown_version_ = snapshot->version();
  shown_preset_ = i;
  last_refresh_ = std::chrono::steady_clock::now();
  showEmptyHint();
}

double Browser::refreshWait() const { return min_refresh_ > 0 ? std::max(min_refresh_, 10 * refresh_cost_) : 0; }

int Browser::flushWait() const {
  if ((!pending_ && !icons_pending_ && !message_pending_) || flush_requested_) return -1;
  const double left = refreshWait() - std::chrono::duration<double>(std::chrono::steady_clock::now() - last_refresh_).count();
  return left <= 0 ? 0 : static_cast<int>(std::ceil(left * 1000));
}

bool Browser::flushUpdates() {
  if (!pending_ && !icons_pending_ && !message_pending_) return false;
  const auto now = std::chrono::steady_clock::now();
  // A refresh lists every row again and sorts them (tens of milliseconds at 30 000 rows) and data keeps arriving for minutes: wait
  // at least ten times what the last one cost, so it takes a tenth of the time at most. A test that sets no wait gets none. The
  // wait is one for all that changes the view, so a screen that is blurred under a dialog, or a trace that moves, changes at one
  // moment and not at several.
  const double wait = refreshWait();
  if (std::chrono::duration<double>(now - last_refresh_).count() < wait) return true;  // the loop is woken when it is time (flushWait())
  last_refresh_ = now;
  if (message_pending_) {
    say(*message_pending_);
    message_pending_.reset();
  }
  if (pending_) {
    pending_ = false;
    icons_pending_ = false;  // a refresh draws the table again, icons and all
    refresh();
    refresh_cost_ = std::chrono::duration<double>(std::chrono::steady_clock::now() - now).count();
  }
  if (icons_pending_) {
    icons_pending_ = false;
    table_.render();  // no new model, so the scroll position, the selection and the sort stay
  }
  return false;
}

void Browser::requestIcons() {
  auto * quotes = dynamic_cast<const Quotes *>(table_.model().get());
  auto * positions = dynamic_cast<const Positions *>(table_.model().get());
  if (!icons_ || (!quotes && !positions) || context_ == Context::Top) return;
  const int count = table_.model()->rowCount(), first = table_.firstVisiblePosition(), view = std::max(1, table_.visibleRows());
  std::vector<std::string> urls;
  auto add = [&](int position) {
    const int row = table_.rowAt(position);
    if (row < 0) return;
    std::string url = quotes ? quotes->iconUrl(row) : positions->iconUrl(row);
    if (!url.empty()) urls.push_back(std::move(url));
  };
  const int margin = view;
  for (int p = first; p < std::min(count, first + view + margin); p++) add(p);  // on screen, then the screens after
  for (int p = first - 1; p >= std::max(0, first - margin); p--) add(p);        // then the ones before
  icons_->want(urls);
}

void Browser::requestHistory() {
  auto * quotes = dynamic_cast<const Quotes *>(table_.model().get());
  auto * positions = dynamic_cast<const Positions *>(table_.model().get());
  if (!history_ || (!quotes && !positions) || context_ == Context::Top) return;
  const int count = table_.model()->rowCount(), first = table_.firstVisiblePosition(), view = std::max(1, table_.visibleRows());
  const int64_t minute = std::chrono::duration_cast<std::chrono::minutes>(std::chrono::steady_clock::now().time_since_epoch()).count();
  // Listed every frame (three screens of rows, into a buffer that is kept) and compared with what was sent: a sort or a scroll
  // changes them, a frame that only draws does not.
  std::vector<EdgeKey> & edges = history_scratch_;
  edges.clear();
  auto add = [&](int position) {
    const int row = table_.rowAt(position);
    if (row < 0) return;
    if (quotes) {
      for (const EdgeKey & member : quotes->members(row)) edges.push_back(member);  // every dataset's bars make the row's
    }
    else for (const EdgeKey & member : positions->members(row)) edges.push_back(member);  // the edges of the positions on screen
  };
  // Each is a request a second: what is on screen, then the screen after and the one before.
  for (int p = first; p < std::min(count, first + view); p++) add(p);
  const size_t visible = edges.size();
  for (int p = first + view; p < std::min(count, first + 2 * view); p++) add(p);
  for (int p = first - 1; p >= std::max(0, first - view); p--) add(p);
  if (history_period_ == period_ && minute == history_minute_ && edges == history_edges_) return;  // the same rows as the minute before: the loader has them
  history_period_ = period_;
  history_minute_ = minute;
  std::swap(history_edges_, history_scratch_);
  history_->want(history_edges_, period_, visible);
  history_->wantLive(history_edges_, visible);  // the prices of the same rows, where an adapter is read by asking edge by edge
  // A stream of its own for the rows on screen that no list stream carries, as many as the adapter allows.
  if (extra_channels_) history_->wantExtraChannels(extra_channels_(std::vector<EdgeKey>(history_edges_.begin(), history_edges_.begin() + static_cast<std::ptrdiff_t>(std::min(visible, history_edges_.size())))));
  // What the portfolios hold and the lists name is kept current whether or not it is shown, behind the rows.
  std::vector<std::string> lists;
  for (const UserList & list : kLists) lists.push_back(list.code);
  history_->wantWatched(load::watchedEdges(*store_->snapshot(), lists), period_);
}

// The popup is open while the pointer rests on a price of the Markets table whose row has datasets behind it: under that row, at the Price column.
void Browser::updatePricePopup(int row, int column) {
  const auto quotes = context_ == Context::Markets ? std::dynamic_pointer_cast<Quotes>(table_.model()) : nullptr;
  if (!quotes || row < 0 || column < 0 || column != quotes->tableColumn(Quotes::PRICE)) return price_popup_.hide();
  if (row >= quotes->rowCount()) return price_popup_.hide();
  const Mix & mix = quotes->mix(row);
  if (mix.members.empty()) return price_popup_.hide();
  int position = 0;
  while (position < quotes->rowCount() && table_.rowAt(position) != row) position++;
  const int line = (position - table_.firstVisiblePosition()) * table_.rowHeight();
  const auto snapshot = store_->snapshot();
  const auto lines = priceLines(*snapshot, mix, [&](double v) { return quotes->priceText(row, v); }, clock_ ? clock_() : systemNow());
  price_popup_.show(table_.screenPosition().first + 1 + line, table_.columnSpan(column).first, priceTable(lines));
}

void Browser::refresh() {
  auto snapshot = store_->snapshot();
  if (context_ == Context::Portfolio) {
    if (snapshot->version() != shown_version_) refreshPortfolio(std::move(snapshot));
    return;
  }
  if (context_ == Context::News) {
    if (snapshot->version() != shown_version_) refreshNews(std::move(snapshot));
    return;
  }
  if (context_ == Context::Top) {
    if (snapshot->version() != shown_version_) refreshTop(std::move(snapshot));
    return;
  }
  const int preset = tags_.selected();
  if (preset < 0 || snapshot->version() == shown_version_) return;
  std::optional<EdgeKey> selected;
  auto quotes = std::dynamic_pointer_cast<Quotes>(table_.model());
  if (quotes && table_.selectedRow() >= 0) selected = quotes->edge(table_.selectedRow());

  // A list is a few rows the user chose, so it is looked at whole: the same edges, and it is the same preset with new data.
  std::optional<std::vector<EdgeKey>> members;
  if (kPresets[preset].list) members = edgesOf(*snapshot, kPresets[preset]);
  if (quotes && preset == shown_preset_ && (!members || sameEdges(*members, quotes->edges()))) {
    // The same preset with new data: change the rows in place, which keeps the scroll position, the sort and the selection
    // (setModel would put the table back at the top).
    // Most changes are new bars for rows already listed: then the rows stay as they are, and with no sort the order too, so the
    // table is drawn again and nothing is sorted or put in order again.
    // The rows keep their places and a row that appears goes last: the store says which have, so nothing is listed or compared
    // again unless there are some.
    bool same_rows = true;
    if (members) quotes->setSnapshot(snapshot);
    else same_rows = !(quotes->hasNewRows(*snapshot) ? quotes->addRows(snapshot, scopeOf(*snapshot, kPresets[preset])) : (quotes->setSnapshot(snapshot), false));
    shown_version_ = snapshot->version();
    if (same_rows && table_.sortColumn() < 0) table_.render();
    else table_.modelChanged();
  } else {
    showPreset(preset);  // keeps the sort
    quotes = std::dynamic_pointer_cast<Quotes>(table_.model());
  }
  // The row that was selected is selected still, wherever it is now.
  int row = quotes->rowCount() > 0 ? 0 : -1;
  for (int r = 0; selected && r < quotes->rowCount(); r++)
    if (groupOf(quotes->edge(r)) == groupOf(*selected)) row = r;
  if (row >= 0) table_.reselect(row);  // the view stays where it is
  showEmptyHint();
}

// The same for the Portfolio context: the portfolios may have changed (one made, renamed or deleted, here or by an undo), and the
// positions are worked out again from the newer snapshot, which keeps the sort, the scroll position and the selected row.
void Browser::refreshPortfolio(std::shared_ptr<const Snapshot> snapshot) {
  const std::optional<EdgeKey> selected = selectedKey();
  const bool moved = syncPortfolioTags(*snapshot, portfolio_);
  auto positions = std::dynamic_pointer_cast<Positions>(table_.model());
  if (moved || !positions || positions->portfolio() != portfolio_) {
    const int column = table_.sortColumn();
    const SortOrder order = table_.sortOrder();
    showPortfolio(tags_.selected());
    if (column >= 0) table_.sortBy(column, order);
    positions = std::dynamic_pointer_cast<Positions>(table_.model());
  } else {
    positions->setSnapshot(snapshot);
    shown_version_ = snapshot->version();
    setColumns();  // the value's heading names the currency, and a star where the total is incomplete
    table_.modelChanged();
  }
  int row = positions && positions->rowCount() > 0 ? 0 : -1;
  if (selected) row = std::max(row, rowOfKey(*selected));
  if (row >= 0) table_.reselect(row);
  showEmptyHint();
}

// The same for the News context: the items again from the newer snapshot, which keeps the sort, the scroll position and the item
// selected.
void Browser::refreshNews(std::shared_ptr<const Snapshot> snapshot) {
  auto news = std::dynamic_pointer_cast<NewsTable>(table_.model());
  if (!news || tags_.selected() != shown_news_) {
    const int column = table_.sortColumn();
    const SortOrder order = table_.sortOrder();
    showNews(tags_.selected());
    if (column >= 0) table_.sortBy(column, order);
    return;
  }
  const std::string selected = selectedNewsKey();
  news->setSnapshot(snapshot);
  shown_version_ = snapshot->version();
  table_.modelChanged();
  int row = news->rowCount() > 0 ? 0 : -1;
  if (!selected.empty()) row = std::max(row, rowOfNewsKey(selected));
  if (row >= 0) table_.reselect(row);
  showEmptyHint();
}

void Browser::showNews(int i) {
  i = std::clamp(i, 0, static_cast<int>(std::size(kNewsPresets)) - 1);
  auto snapshot = store_->snapshot();
  table_.setModel(std::make_shared<NewsTable>(snapshot, newsKeep(kNewsPresets[i])));
  shown_version_ = snapshot->version();
  shown_news_ = i;
  last_refresh_ = std::chrono::steady_clock::now();
  showEmptyHint();
}

std::string Browser::selectedNewsKey() const {
  const auto * news = dynamic_cast<const NewsTable *>(table_.model().get());
  const int row = table_.selectedRow();
  return news && row >= 0 && row < news->rowCount() ? NewsTable::keyOf(news->item(row)) : std::string();
}

int Browser::rowOfNewsKey(const std::string & key) const {
  const auto * news = dynamic_cast<const NewsTable *>(table_.model().get());
  for (int r = 0; news && r < news->rowCount(); r++)
    if (NewsTable::keyOf(news->item(r)) == key) return r;
  return -1;
}

// The tags on the top rows (one cell in), a gap, the table, the info line and the status line. The presets go onto as many lines as they
// need, the period tags at the right end of the first.
void Browser::layout(int rows, int cols) {
  const Fit fit = cols < kMediumCols ? Fit::Narrow : cols < kWideCols ? Fit::Medium : Fit::Wide;
  if (fit != fit_) {
    auto quotes = std::dynamic_pointer_cast<Quotes>(table_.model());
    int column = table_.sortColumn();
    const SortOrder order = table_.sortOrder();
    const int own = quotes && column >= 0 ? quotes->ownColumn(column) : -1;
    fit_ = fit;
    const bool moves = quotes && shown_preset_ >= 0 && arrangeColumns(*quotes, shown_preset_);
    if (moves) {
      // The columns the table has change: the sort follows its column, and one by a column that is hidden now is dropped.
      column = own < 0 ? -1 : quotes->tableColumn(own);
    }
    setColumns();  // the markets table has its columns for the width; the scroll position stays
    if (moves) table_.sortBy(column, column >= 0 ? order : SortOrder::NONE);
    table_.modelChanged();
  }
  // The period tags have the right end of the top row, where there is room beside the presets: all of them on one line, or at
  // least what is worth wrapping in.
  const int periodCols = std::min(periods_.preferredWidth(), cols);
  // The page of the top performers has every period on it: no period tags there.
  const bool top = context_ == Context::Top;
  const bool room = !top && cols - 2 - periodCols >= std::min(tags_.preferredWidth(), kMinPresetCols);
  const int tag_cols = std::max(1, cols - 1 - (room ? periodCols : 1));
  const int lines = std::clamp(tags_.lines(tag_cols), 1, std::max(1, std::min(kMaxPresetLines, rows / 4)));
  layoutRows(0, 0, rows, cols, {{.size = lines}, {.size = 1}, {.widget = top ? static_cast<cellui::Widget *>(&top_) : &table_, .fill = 1}, {.size = 1}, {.widget = &status_}});
  layoutColumns(0, 0, lines, cols, {{.size = 1}, {.widget = &tags_, .fill = 1}, {.widget = &periods_, .size = room ? periodCols : 1}});  // not 0: a bar of no width is not drawn again
  // Where there is no room the bar has no tags at all (the headings still name the period).
  if (room != !periods_.tags().empty()) {
    std::vector<std::string> labels;
    for (size_t i = 0; room && i < kPeriodCount; i++) labels.push_back(info(static_cast<Period>(i)).label);
    periods_.setTags(std::move(labels));
    if (room) periods_.select(static_cast<int>(period_));
  }
  layoutColumns(lines + 2, 0, 1, cols, {{.widget = &hint_, .fill = 1}});  // the first row under the heading
  if (top) {
    // As many cards as fill two rows of the width: another width has another number, so the page is made again.
    if (shown_top_ >= 0 && top_count_ != cellui::CardView::columnsFor(top_.getDim().second)) showTop(shown_top_);
    else top_.redraw();
  }
  layoutColumns(rows - 2, 0, 1, cols, {{.widget = &info_, .fill = 1}, {.widget = &down_, .size = std::min(kDownCols, cols / 4)}, {.widget = &link_, .size = std::min(kLinkCols, cols / 2)}});
}

void Browser::showLink() { link_.setText(linkStatusText(app_.backend().linkStatus()) + " "); }

void Browser::showDownload() { down_.setText(downloadText(meter_) + "  "); }

// Reads the byte count of every real Http and shows it, from the loop's own turn (once a half second: `downloadWait()` says when). Says whether
// a frame is wanted to show it: data came since the last reading, or the rate has yet to fall to nothing. A frame that asked for the next for as
// long as data was coming would never end while a stream is open, and a loop that waits for a reading only a frame takes would spin until the
// first frame (the window's first frame waits for an idle loop).
bool Browser::sampleDownload() {
  const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
  const uint64_t total = httpBytesDownloaded();
  meter_.sample(total, now);
  download_active_ = total != shown_total_ || meter_.rate() > 0;
  last_download_shown_ = now;
  shown_total_ = total;
  showDownload();
  const bool first = !download_shown_;
  download_shown_ = true;
  return download_active_ || first;
}

// How long the loop may wait before the meter is read again, in milliseconds: none once a reading is due, and a reading clears that.
int Browser::downloadWait() const {
  const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
  return std::max(0, static_cast<int>(std::ceil((last_download_shown_ + kDownloadInterval - now) * 1000)));
}

void Browser::showHelp() {
  info_.setText(" stocks.  " + app_.bindingFor("command-palette") + ": commands, click a heading: sort, Tab: switch context, " +
                app_.bindingFor("quit") + ": quit");
}

void Browser::showChart() {
  // On the page of cards it is the card the cursor is on.
  if (context_ == Context::Top) {
    const cellui::CardPos at = top_.cards().cursor();
    if (!at.valid()) say("No card selected");
    else openTopChart(at.section, at.index);
    return;
  }
  const int first = actionRow();
  auto quotes = std::dynamic_pointer_cast<Quotes>(table_.model());
  auto positions = std::dynamic_pointer_cast<Positions>(table_.model());
  if ((!quotes && !positions) || first < 0) {
    say("No row selected");
    return;
  }
  // The chart of a row, or why there is none.
  auto build = [&](int row, std::string & why) -> std::optional<cellui::ChartData> {
    const std::optional<EdgeKey> found = quotes ? std::optional<EdgeKey>(quotes->edge(row)) : positions->priceEdge(row);
    if (!found) {
      why = "No price for this position, so nothing to chart";
      return std::nullopt;
    }
    auto snapshot = store_->snapshot();
    const PeriodView view = quotes ? groupPeriodView(*snapshot, quotes->group(row), period_, true, quotes->filter(), &quotes->mix(row))
                                   : periodView(*snapshot, *found, period_, true);
    return chartDataOf(*snapshot, *found, view, period_, historyLoading(*snapshot, *found, period_), why);
  };
  std::string why;
  std::optional<cellui::ChartData> data = build(first, why);
  if (!data) {
    say(why);
    return;
  }
  cellui::ChartModal chart(app_.widgets(), app_.root(), app_.backend().eventLoop(), app_.charts(), std::move(*data));
  // Up and Down go on to the next row above or below, in the order the table shows them, that has a chart, and stop at the ends.
  // The table's selection goes with it, so it is where the chart left it when it is closed.
  int position = 0;
  for (int i = 0; i < table_.model()->rowCount(); i++) {
    if (table_.rowAt(i) == first) position = i;
  }
  int shown = first;  // the model row the chart is of
  chart.onStep = [&](int delta) {
    for (int p = position + delta; p >= 0 && p < table_.model()->rowCount(); p += delta) {
      const int row = table_.rowAt(p);
      std::string unused;
      if (row < 0) continue;
      if (std::optional<cellui::ChartData> next = build(row, unused)) {
        position = p;
        shown = row;
        table_.select(row);
        chart.setData(std::move(*next));
        app_.requestFrame();
        return;
      }
    }
  };
  // The data was built when it opened: bars that arrive meanwhile (StoreChanged), or the loader finishing, bring it up to date.
  chart_busy_ = history_ && history_->busy();
  chart_refresh_ = [&] {
    std::string unused;
    if (std::optional<cellui::ChartData> now = build(shown, unused)) chart.update(std::move(*now));
  };
  // The input that got us here does not return until the chart is closed, so no frame follows it: ask for the one that shows the
  // new selection and the chart.
  app_.requestFrame();
  chart.showModal();
  chart_refresh_ = nullptr;
  app_.requestFrame();
}

void Browser::openChartAt(int row, int column) {
  const auto & columns = table_.columns();
  if (column < 0 || column >= static_cast<int>(columns.size()) || !columns[static_cast<size_t>(column)].trace) return;
  ActionScope scope(*this, row);
  showChart();
}

// The chart of a card's line over the period of its section, and the next and the previous card with a line by Up and Down as in the table.
void Browser::openTopChart(int section, int index) {
  const std::optional<EdgeKey> first = topEdge(section, index);
  if (!first) {
    say("No card selected");
    return;
  }
  const Preset & preset = kPresets[static_cast<size_t>(std::max(0, shown_top_))];
  auto build = [&](int s, int i, std::string & why) -> std::optional<cellui::ChartData> {
    const std::optional<EdgeKey> edge = topEdge(s, i);
    if (!edge) return std::nullopt;
    const auto snapshot = store_->snapshot();
    const Period period = static_cast<Period>(s);
    const Mix mix = mixOf(*snapshot, groupOf(*edge), {}, preset.mic ? snapshot->findMarket(preset.mic) : std::nullopt, clock_ ? clock_() : 0);
    return chartDataOf(*snapshot, *edge, groupPeriodView(*snapshot, groupOf(*edge), period, true, {}, &mix), period, historyLoading(*snapshot, *edge, period), why);
  };
  std::string why;
  std::optional<cellui::ChartData> data = build(section, index, why);
  if (!data) {
    say(why);
    return;
  }
  cellui::ChartModal chart(app_.widgets(), app_.root(), app_.backend().eventLoop(), app_.charts(), std::move(*data));
  // Up and Down go on to the next card of the same period, in the order of the page, that has a line, and stop at its ends.
  int at = index;
  chart_busy_ = history_ && history_->busy();
  chart_refresh_ = [&] {
    std::string unused;
    if (std::optional<cellui::ChartData> now = build(section, at, unused)) chart.update(std::move(*now));
  };
  chart.onStep = [&](int delta) {
    for (int i = at + delta; i >= 0 && i < static_cast<int>(top_lists_.best[static_cast<size_t>(section)].size() + top_lists_.worst[static_cast<size_t>(section)].size()); i += delta) {
      std::string unused;
      if (std::optional<cellui::ChartData> next = build(section, i, unused)) {
        at = i;
        top_.cards().setCursor({section, i});
        chart.setData(std::move(*next));
        app_.requestFrame();
        return;
      }
    }
  };
  app_.requestFrame();
  chart.showModal();
  chart_refresh_ = nullptr;
  app_.requestFrame();
}

bool Browser::historyLoading(const Snapshot & snapshot, const EdgeKey & edge, Period period) const {
  return history_ && history_->busy() && !periodCovered(snapshot, edge, period).covered;
}

void Browser::showInfo() {
  if (context_ == Context::Top) {
    const cellui::CardPos at = top_.cards().cursor();
    if (const std::optional<EdgeKey> edge = at.valid() ? topEdge(at.section, at.index) : std::nullopt) showTopInfo(*edge);
    else say("No card selected");
    return;
  }
  const int row = actionRow();
  if (auto news = std::dynamic_pointer_cast<NewsTable>(table_.model())) {
    if (row < 0 || row >= news->rowCount()) {
      say("No row selected");
      return;
    }
    auto snapshot = store_->snapshot();
    const NewsItem item = news->item(row);
    AttributeModal modal(app_.widgets(), app_.root(), app_.backend().eventLoop(), "News: " + item.headline, snapshot, buildNewsInfo(*snapshot, item));
    app_.requestFrame();
    modal.showModal();
    app_.requestFrame();
    return;
  }
  auto quotes = std::dynamic_pointer_cast<Quotes>(table_.model());
  auto positions = std::dynamic_pointer_cast<Positions>(table_.model());
  if ((!quotes && !positions) || row < 0) {
    say("No row selected");
    return;
  }
  // A position is shown by its price edge, the listing it is valued by.
  std::optional<EdgeKey> found = quotes ? std::optional<EdgeKey>(quotes->edge(row)) : positions->priceEdge(row);
  if (!found) {
    say("No price for this position, so nothing to show");
    return;
  }
  const EdgeKey edge = *found;
  auto snapshot = store_->snapshot();
  std::string label = snapshot->ticker(edge.base);
  if (label.empty()) label = snapshot->name(edge.base);
  std::string title = "Info: " + label;
  AttributeModal modal(app_.widgets(), app_.root(), app_.backend().eventLoop(), std::move(title), snapshot,
                     buildInfo(*snapshot, edge, quotes ? &quotes->mix(row) : nullptr));
  // The input that got us here does not return until the modal closes, so no frame follows it: ask for the one that shows
  // the new selection and the dialog.
  app_.requestFrame();
  // The terminal and the window select and copy the dialog's text themselves while it is up, so it gets no clicks.
  app_.backend().setNativeSelection(modal.wantsNativeSelection());
  modal.showModal();
  app_.backend().setNativeSelection(false);
  app_.requestFrame();
}

void Browser::showTopInfo(const EdgeKey & edge) {
  auto snapshot = store_->snapshot();
  std::string label = snapshot->ticker(edge.base);
  if (label.empty()) label = snapshot->name(edge.base);
  const Preset & preset = kPresets[static_cast<size_t>(std::max(0, shown_top_))];
  const Mix mix = mixOf(*snapshot, groupOf(edge), {}, preset.mic ? snapshot->findMarket(preset.mic) : std::nullopt, clock_ ? clock_() : 0);
  AttributeModal modal(app_.widgets(), app_.root(), app_.backend().eventLoop(), "Info: " + label, snapshot, buildInfo(*snapshot, edge, &mix));
  app_.requestFrame();
  app_.backend().setNativeSelection(modal.wantsNativeSelection());
  modal.showModal();
  app_.backend().setNativeSelection(false);
  app_.requestFrame();
}

void Browser::showAbout() {
  InfoModal modal(app_.widgets(), app_.root(), app_.backend().eventLoop(), about::kTitle, about::kMarkdown);
  app_.requestFrame();
  app_.backend().setNativeSelection(modal.wantsNativeSelection());
  modal.showModal();
  app_.backend().setNativeSelection(false);
  app_.requestFrame();
}

void Browser::showSourceStatus() {
  if (!source_status_) {
    say("No data sources are running");
    return;
  }
  const int64_t now = clock_ ? clock_() : std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
  SourceStatusModal modal(app_.widgets(), app_.root(), app_.backend().eventLoop(), buildSourceStatusTable(source_status_(), now));
  app_.requestFrame();
  app_.backend().setNativeSelection(modal.wantsNativeSelection());
  modal.showModal();
  app_.backend().setNativeSelection(false);
  app_.requestFrame();
}

void Browser::showTransactions() {
  const int row = actionRow();
  auto positions = std::dynamic_pointer_cast<Positions>(table_.model());
  if (!positions) {
    say("Only a position has transactions: choose one in the Portfolio context (Tab)");
    return;
  }
  if (row < 0 || row >= positions->rowCount()) {
    say("No row selected");
    return;
  }
  auto snapshot = store_->snapshot();
  const portfolio::Position & p = positions->row(row).position;
  TransactionTable table = buildTransactionTable(*snapshot, positions->portfolio(), p.instrument, p.quote);
  const std::string title = "Transactions: " + rowLabel(row) + " in " + snapshot->name(NodeRef(positions->portfolio()));
  const size_t count = table.rows.size();
  const std::string summary = std::to_string(count) + (count == 1 ? " transaction" : " transactions") + ", prices in " + table.currency + ". Held " +
                              quantityText(p.quantity) + " at an average cost of " + fixed(p.average_cost, 2) + " " + table.currency + ", fees included";
  TransactionsModal modal(app_.widgets(), app_.root(), app_.backend().eventLoop(), title, std::move(table), summary);
  // The input that got us here does not return until the modal closes, so no frame follows it: ask for the one that shows it.
  app_.requestFrame();
  app_.backend().setNativeSelection(modal.wantsNativeSelection());
  modal.showModal();
  app_.backend().setNativeSelection(false);
  app_.requestFrame();
}

std::optional<EdgeKey> Browser::selectedKey() const {
  const int row = table_.selectedRow();
  if (row < 0) return std::nullopt;
  if (auto * quotes = dynamic_cast<const Quotes *>(table_.model().get())) return quotes->edge(row);
  if (auto * positions = dynamic_cast<const Positions *>(table_.model().get())) return positions->key(row);
  return std::nullopt;
}

int Browser::rowOfKey(const EdgeKey & key) const {
  if (auto * quotes = dynamic_cast<const Quotes *>(table_.model().get())) {
    for (int r = 0; r < quotes->rowCount(); r++)
      if (groupOf(quotes->edge(r)) == groupOf(key)) return r;
  } else if (auto * positions = dynamic_cast<const Positions *>(table_.model().get())) {
    for (int r = 0; r < positions->rowCount(); r++)
      if (groupOf(positions->key(r)) == groupOf(key)) return r;
  }
  return -1;
}

void Browser::showTag(int i) {
  if (context_ == Context::Top) showTop(i);
  else if (context_ == Context::Markets) showPreset(i);
  else if (context_ == Context::News) showNews(i);
  else showPortfolio(i);
}

void Browser::showTop(int i) {
  shown_top_ = std::clamp(i, 0, static_cast<int>(std::size(kPresets)) - 1);
  top_.cards().reset();
  refreshTop(store_->snapshot());
}

// The page is made again from the snapshot: the best of each period of the preset, as cards. A card is the group's, what the datasets that count say together,
// or one market's where the preset is of one (Cards.h); the cursor stays on its place.
void Browser::refreshTop(std::shared_ptr<const Snapshot> snapshot) {
  if (shown_top_ < 0) return;
  const Preset & preset = kPresets[static_cast<size_t>(shown_top_)];
  const std::optional<MarketId> market = preset.mic ? snapshot->findMarket(preset.mic) : std::nullopt;
  top_count_ = cellui::CardView::columnsFor(top_.getDim().second);
  top_lists_ = topPerformers(*snapshot, edgesOf(*snapshot, preset), static_cast<size_t>(top_count_), {market, {}, clock_});
  const CardScope scope{market, {}, clock_};
  std::vector<cellui::CardSection> sections;
  top_wanted_.clear();
  for (size_t p = 0; p < kPeriodCount; p++) {
    const Period period = static_cast<Period>(p);
    cellui::CardSection section;
    section.heading = info(period).trace;
    section.note = top_lists_.best[p].empty() ? "no numbers for this period yet" : "of " + std::to_string(top_lists_.ranked[p]);
    section.break_at = static_cast<int>(top_lists_.best[p].size());  // the winners are the first row, the losers the second
    std::vector<Performer> shown = top_lists_.best[p];
    shown.insert(shown.end(), top_lists_.worst[p].begin(), top_lists_.worst[p].end());
    for (const Performer & performer : shown) {
      const Mix mix = mixOf(*snapshot, groupOf(performer.edge), scope.filter, market, clock_ ? clock_() : 0);
      section.cards.push_back(cardOf(*snapshot, performer.edge, period, scope, &mix));
      // The bars of every dataset that makes the card are what its line and its change are made from.
      for (const Member & m : mix.members)
        if (m.state == MemberState::Used || m.state == MemberState::Behind || m.state == MemberState::Stale) top_wanted_.push_back({m.edge, period});
    }
    sections.push_back(std::move(section));
  }
  top_.cards().setSections(std::move(sections));
  shown_version_ = snapshot->version();
  last_refresh_ = std::chrono::steady_clock::now();
  showEmptyHint();
  app_.requestFrame();
}

std::optional<EdgeKey> Browser::topEdge(int section, int index) const {
  if (section < 0 || section >= static_cast<int>(kPeriodCount) || index < 0) return std::nullopt;
  const auto & best = top_lists_.best[static_cast<size_t>(section)];
  const auto & worst = top_lists_.worst[static_cast<size_t>(section)];
  if (index < static_cast<int>(best.size())) return best[static_cast<size_t>(index)].edge;
  const size_t j = static_cast<size_t>(index) - best.size();
  if (j >= worst.size()) return std::nullopt;
  return worst[j].edge;
}

// What the loader is asked for while the page is shown: the cards' members for the periods they are in, again each minute as the table does.
void Browser::requestTopHistory() {
  if (!history_) return;
  const int64_t minute = std::chrono::duration_cast<std::chrono::minutes>(std::chrono::steady_clock::now().time_since_epoch()).count();
  if (minute == top_sent_minute_ && top_wanted_ == top_sent_) return;
  top_sent_minute_ = minute;
  top_sent_ = top_wanted_;
  history_->wantEach(top_wanted_);
  std::vector<std::string> lists;
  for (const UserList & list : kLists) lists.push_back(list.code);
  history_->wantWatched(load::watchedEdges(*store_->snapshot(), lists), period_);
}

void Browser::showPortfolio(int i) {
  portfolio_ = i >= 0 && i < static_cast<int>(portfolio_ids_.size()) ? portfolio_ids_[static_cast<size_t>(i)] : PortfolioId{};
  auto snapshot = store_->snapshot();
  auto positions = std::make_shared<Positions>(snapshot, portfolio_, icons_, clock_);
  positions->setPeriod(period_);
  table_.setModel(positions);
  setColumns();  // the value's heading names the portfolio's currency
  shown_version_ = snapshot->version();
  last_refresh_ = std::chrono::steady_clock::now();
  showEmptyHint();
}

bool Browser::syncPortfolioTags(const Snapshot & snapshot, PortfolioId prefer) {
  const std::vector<PortfolioId> ids = snapshot.portfolios();
  std::vector<std::string> labels;
  for (PortfolioId id : ids) labels.push_back(snapshot.name(NodeRef(id)));
  const auto at = std::find(ids.begin(), ids.end(), prefer);
  int index = at != ids.end() ? static_cast<int>(at - ids.begin()) : ids.empty() ? -1 : 0;
  portfolio_ = index >= 0 ? ids[static_cast<size_t>(index)] : PortfolioId{};
  const bool changed = ids != portfolio_ids_ || labels != tags_.tags();
  portfolio_ids_ = ids;
  const bool was = restoring_;
  restoring_ = true;  // choosing the tag here is not the user's
  if (changed) {
    tags_.setTags(labels);
    layout(app_.rows(), app_.cols());  // they may take more or fewer lines
  }
  tags_.select(index);
  restoring_ = was;
  return changed || (index >= 0 && portfolio_ != prefer);
}

void Browser::showEmptyHint() {
  std::string text;
  if (context_ == Context::Portfolio) {
    if (portfolio_ids_.empty()) text = "No portfolio yet. Make one with new-portfolio (" + app_.bindingFor("command-palette") + " for the commands).";
    else if (auto positions = std::dynamic_pointer_cast<Positions>(table_.model()); positions && positions->rowCount() == 0)
      text = "Nothing held in this portfolio yet. Buy from a row in Markets (Tab): the menu button at the end of the row.";
  }
  if (context_ == Context::Markets && tags_.selected() >= 0) {
    const Preset & preset = kPresets[static_cast<size_t>(tags_.selected())];
    if (auto quotes = std::dynamic_pointer_cast<Quotes>(table_.model()); preset.list && quotes && quotes->rowCount() == 0)
      text = std::string("Nothing on the ") + preset.tag + " yet. Put a row on it from the menu button at the end of the row.";
  }
  if (context_ == Context::Top && top_.cards().cardCount() == 0)
    text = "Nothing to rank yet: the cards are the ones that rose most, from what the sources have said of each period.";
  if (context_ == Context::News) {
    if (auto news = std::dynamic_pointer_cast<NewsTable>(table_.model()); news && news->rowCount() == 0)
      text = "No news yet: a source that has news loads it as it runs.";
  }
  hint_.setText(text);
  hint_.setVisible(!text.empty());
}

void Browser::saveView() {
  View & v = views_[static_cast<size_t>(context_)];
  v.tag = tags_.selected();
  v.portfolio = portfolio_;
  v.sort_column = table_.sortColumn();
  v.sort_order = table_.sortOrder();
  v.first_position = table_.firstVisiblePosition();
  v.selected = selectedKey();
  v.news = selectedNewsKey();
}

void Browser::restoreView() {
  if (context_ == Context::Top) return;  // the page's own view is the cards' cursor, which stays where it was
  const View & v = views_[static_cast<size_t>(context_)];
  if (v.sort_column >= 0 && v.sort_column < static_cast<int>(table_.columns().size())) table_.sortBy(v.sort_column, v.sort_order);
  const int count = table_.model() ? table_.model()->rowCount() : 0;
  int row = context_ == Context::News ? (v.news.empty() ? -1 : rowOfNewsKey(v.news)) : v.selected ? rowOfKey(*v.selected) : -1;
  if (row < 0 && count > 0) row = 0;
  if (row >= 0) table_.reselect(row);
  table_.scrollToPosition(v.first_position);
}

void Browser::enterContext() {
  auto snapshot = store_->snapshot();
  const View & v = views_[static_cast<size_t>(context_)];
  const bool was = restoring_;
  restoring_ = true;
  table_.sortBy(-1, SortOrder::NONE);  // the columns are another context's: so was the sort
  // The page of cards is where the table is, in the Top context only.
  const bool top = context_ == Context::Top;
  table_.setVisible(!top);
  top_.show(top);
  if (top) {
    std::vector<std::string> tags;
    for (const Preset & preset : kPresets) tags.push_back(preset.tag);
    tags_.setTags(std::move(tags));
    shown_top_ = -1;  // laid out, and then shown whole
    layout(app_.rows(), app_.cols());
    const int tag = std::clamp(v.tag, 0, static_cast<int>(std::size(kPresets)) - 1);
    tags_.select(tag);
    showTop(tag);
  } else if (context_ == Context::Markets) {
    std::vector<std::string> tags;
    for (const Preset & preset : kPresets) tags.push_back(preset.tag);
    tags_.setTags(std::move(tags));
    layout(app_.rows(), app_.cols());
    const int tag = std::clamp(v.tag, 0, static_cast<int>(std::size(kPresets)) - 1);
    tags_.select(tag);
    setColumns();
    showPreset(tag);
  } else if (context_ == Context::News) {
    std::vector<std::string> tags;
    for (const NewsPreset & preset : kNewsPresets) tags.push_back(preset.tag);
    tags_.setTags(std::move(tags));
    layout(app_.rows(), app_.cols());
    const int tag = std::clamp(v.tag, 0, static_cast<int>(std::size(kNewsPresets)) - 1);
    tags_.select(tag);
    setColumns();
    showNews(tag);
  } else {
    syncPortfolioTags(*snapshot, v.portfolio);
    showPortfolio(tags_.selected());
  }
  restoring_ = was;
  restoreView();
  hint_.setVisible(false);
  showEmptyHint();
  if (!top) layout(app_.rows(), app_.cols());  // the table is the one in its place again
  app_.input().setFocus(top ? static_cast<cellui::Widget *>(&top_) : &table_);
  if (top) announce(std::string("Showing Top: ") + kPresets[static_cast<size_t>(tags_.selected())].tag);
  else if (context_ == Context::Markets) announce(std::string("Showing Markets: ") + kPresets[static_cast<size_t>(tags_.selected())].tag);
  else if (context_ == Context::News) announce(std::string("Showing News: ") + kNewsPresets[static_cast<size_t>(tags_.selected())].tag);
  else if (auto positions = std::dynamic_pointer_cast<Positions>(table_.model()); positions && portfolio_.valid()) announce(positions->summary());
  else announce("Showing Portfolio: none yet");
  app_.requestFrame();
}

void Browser::showContext(Context context) {
  if (context == context_) return;
  saveView();
  context_ = context;
  enterContext();
}

void Browser::nextContext(int delta) {
  const int count = static_cast<int>(kContextCount);
  showContext(static_cast<Context>((static_cast<int>(context_) + delta % count + count) % count));
}

// The name a row goes by in a title or a message: its symbol, else its name.
std::string Browser::rowLabel(int row) const {
  if (auto quotes = std::dynamic_pointer_cast<Quotes>(table_.model())) {
    const auto snapshot = store_->snapshot();
    const EdgeKey & edge = quotes->edge(row);
    const std::string symbol = snapshot->ticker(edge.base);
    return symbol.empty() ? snapshot->name(NodeRef(edge.base)) : symbol;
  }
  if (auto positions = std::dynamic_pointer_cast<Positions>(table_.model())) return positions->text(row, Positions::SYMBOL);
  return {};
}

// Where the menu button of a model row is on the screen: its line in the table (the heading is the first line), and the table's last
// column but one (the button is the last cell of a row). A row out of view is taken to be on the first line.
std::pair<int, int> Browser::menuAnchor(int row) const {
  const auto [top, left] = table_.screenPosition();
  const int first = table_.firstVisiblePosition(), count = table_.visibleRows();
  int line = 0;
  for (int p = first; p < first + count; p++)
    if (table_.rowAt(p) == row) line = p - first;
  return {top + 1 + line, left + table_.getDim().second - 2};
}

// The menu of a row: what it can be done with, as a list to choose from. What is offered depends on the row (buy and sell where it can be
// bought, a list to be put on or taken off where it is not on it or is). Each entry is a named command, which the menu runs itself when it
// closes, for the row it was opened on: the row is kept by what it shows, since the table may be sorted or refreshed while the menu or a
// form over it is up.
void Browser::openMenu(int row) {
  auto quotes = std::dynamic_pointer_cast<Quotes>(table_.model());
  auto positions = std::dynamic_pointer_cast<Positions>(table_.model());
  if ((!quotes && !positions) || row < 0 || row >= table_.model()->rowCount()) {
    say("No row selected");
    return;
  }
  const auto snapshot = store_->snapshot();
  std::vector<PopupMenu::Item> items{{"Show info", false, true, Command{"show-info"}}};
  if (positions) items.push_back({"Show transactions", false, true, Command{"show-transactions"}});
  // A position is of something that is traded; an edge of Markets is, unless it is an index, a spot price, a currency pair or a rate.
  if (!quotes || portfolio::tradable(*snapshot, quotes->group(row))) {
    items.push_back({"Buy", false, true, Command{"buy"}});
    items.push_back({"Sell", false, true, Command{"sell"}});
  }
  // The lists are of groups, which only Markets has: a position is of no dataset.
  if (quotes) {
    for (const UserList & list : kLists) {
      const bool on = snapshot->onList(list.code, quotes->group(row));
      items.push_back({std::string(on ? "Take off the " : "Put on the ") + list.name, false, true, Command{std::string(on ? "remove-from-" : "add-to-") + list.code}});
    }
  }
  // A menu of the usual kind: it opens in place, under the button, and leaves the screen as it is.
  PopupMenu menu(app_.widgets(), app_.root(), app_.backend().eventLoop(), std::move(items));
  const auto [anchor_row, anchor_col] = menuAnchor(row);
  menu.setAnchor(anchor_row, anchor_col);
  // The chosen command runs inside showModal(), once the menu has closed: the row is the one the menu was opened on, and the selection stays where it was.
  const ActionScope scope(*this, row);
  // The input that got us here does not return until the menu is closed, so no frame follows it: ask for the one that shows it.
  app_.requestFrame();
  menu.showModal();
  app_.requestFrame();
}

// Puts the row the command is for on a list, or takes it off. A change of hers, so it can be taken back.
void Browser::changeList(size_t index, bool add) {
  const UserList & list = kLists[index];
  const int row = actionRow();
  auto quotes = std::dynamic_pointer_cast<Quotes>(table_.model());
  if (!quotes) {
    say(std::string("Only a row of Markets can be put on the ") + list.name + ": it is a list of groups");
    return;
  }
  if (row < 0 || row >= quotes->rowCount()) {
    say("No row selected");
    return;
  }
  report(operations_.changeList(list.code, list.name, quotes->group(row), rowLabel(row), add));
}

void Browser::defineCommands() {
  CommandRegistry & commands = app_.commands();
  // A command with arguments, or one run where there is no screen, takes them as text (TextCommands.h) and writes through the same operations as
  // the screen's forms; bare, on a screen, it does what the keys and the buttons do, which may open a form for what it lacks.
  auto define = [&](const std::string & name, const std::string & description, std::function<void()> screen, std::function<void(const std::string &)> text) {
    commands.defineWithArgs(Command{name}, description, [this, screen = std::move(screen), text = std::move(text)](const std::string & args) {
      if (args.empty() && app_.hasScreen() && screen) screen();
      else text(args);
    });
    if (const std::string usage = TextCommands::usage(name); !usage.empty()) commands.setDetail(name, usage);
  };
  const std::string preset_usage = "[period=PERIOD] [count=N]\n  PERIOD: day, week, month, quarter, year, year3, year10 or 1d 1w 1m 3m 1y 3y 10y (default: the period shown). N: how many instruments.";
  for (size_t i = 0; i < std::size(kPresets); i++) {
    // A preset is of the Markets context: from another, that is shown first.
    const std::string name = kPresets[i].command;
    define(name, std::string("Show the ") + kPresets[i].tag + " preset", [this, i] {
      showContext(Context::Markets);
      tags_.select(static_cast<int>(i));
    }, [this, i](const std::string & args) { printPreset(static_cast<int>(i), false, args); });
    commands.setDetail(name, name + " " + preset_usage);
  }
  for (size_t i = 0; i < std::size(kPresets); i++) {
    // The Top context has the same presets as Markets: show-nasdaq-helsinki is show-top-nasdaq-helsinki there.
    const std::string name = std::string("show-top-") + (kPresets[i].command + std::strlen("show-"));
    define(name, std::string("Show the top performers of ") + kPresets[i].tag + " over every period, as cards", [this, i] {
      showContext(Context::Top);
      tags_.select(static_cast<int>(i));
    }, [this, i](const std::string & args) { printPreset(static_cast<int>(i), true, args); });
    commands.setDetail(name, name + " " + preset_usage);
  }
  for (size_t i = 0; i < std::size(kNewsPresets); i++) {
    const std::string name = kNewsPresets[i].command;
    define(name, std::string("Show the ") + kNewsPresets[i].tag + " news, newest first", [this, i] {
      showContext(Context::News);
      tags_.select(static_cast<int>(i));
    }, [this, i](const std::string & args) { text_.showNews(std::string(kNewsPresets[i].tag) + " news", newsKeep(kNewsPresets[i]), args); });
    commands.setDetail(name, name + " [count=N]\n  The newest N news items (default 20): time, kind, source, what each is about, the headline and the URL.");
  }
  for (size_t i = 0; i < std::size(kLists); i++) {
    const std::string code = kLists[i].code, name = kLists[i].name;
    define("add-to-" + code, "Put an instrument (the selected row) on the " + name, [this, i] { changeList(i, true); },
           [this, code, name](const std::string & args) { text_.changeList(code, name, true, args); });
    define("remove-from-" + code, "Take an instrument (the selected row) off the " + name, [this, i] { changeList(i, false); },
           [this, code, name](const std::string & args) { text_.changeList(code, name, false, args); });
  }
  // What only changes what a screen shows says so where there is none.
  auto presentation = [&](const std::string & name, const std::string & description, std::function<void()> fn) {
    commands.define(Command{name}, description, [this, name, fn = std::move(fn)] {
      if (!needsScreen(name.c_str())) fn();
    });
  };
  presentation("next-preset", "Show the next tag (preset, or portfolio)", [this] { tags_.select(std::min(tags_.selected() + 1, static_cast<int>(tags_.tags().size()) - 1)); });
  presentation("previous-preset", "Show the previous tag (preset, or portfolio)", [this] { tags_.select(std::max(tags_.selected() - 1, 0)); });
  presentation("next-context", "Switch to the next context (Markets, Portfolio, News, Top)", [this] { nextContext(1); });
  presentation("previous-context", "Switch to the previous context (Markets, Portfolio, News, Top)", [this] { nextContext(-1); });
  for (size_t i = 0; i < kPeriodCount; i++) {
    const PeriodInfo & p = info(static_cast<Period>(i));
    commands.define(Command{std::string("show-period-") + p.id}, std::string("Show the change and the trace over ") + p.trace, [this, i] { showPeriod(static_cast<Period>(i)); });
  }
  commands.define(Command{"next-period"}, "Show the next period in the change and the trace (1d, 1w, 1m, 3m, 1y, 3y, 10y, then round)", [this] { showPeriod(nextPeriod(period_)); });
  commands.define(Command{"previous-period"}, "Show the previous period in the change and the trace", [this] { showPeriod(previousPeriod(period_)); });
  presentation("focus-tags", "Move the keyboard to the preset tags", [this] { app_.input().setFocus(&tags_); });
  presentation("focus-table", "Move the keyboard to the table", [this] { app_.input().setFocus(&table_); });
  define("show-info", "Show everything known about an instrument (the selected row)", [this] { showInfo(); }, [this](const std::string & args) { text_.showInfo(args); });
  define("show-history", "Show an instrument's closing prices over a period as text, with its change, high and low", nullptr,
         [this](const std::string & args) { text_.showHistory(args); });
  define("show-source-status", "Show the data source adapters and whether each is working", [this] { showSourceStatus(); },
         [this](const std::string & args) { text_.showSourceStatus(args); });
  define("show-transactions", "Show the transactions of a position (the selected one) or of a portfolio, as a table", [this] { showTransactions(); },
         [this](const std::string & args) { text_.showTransactions(args); });
  define("show-portfolios", "List the portfolios: currency, positions, transactions and value", nullptr, [this](const std::string & args) { text_.showPortfolios(args); });
  define("show-portfolio", "Show what a portfolio holds, a row to a position", nullptr, [this](const std::string & args) { text_.showPortfolio(args); });
  define("about", "Show what this program is and where its licences are", [this] { showAbout(); },
         [this](const std::string & args) { text_.showAbout(args); });
  commands.define(Command{"row-menu"}, "Open the menu of the selected row: its info, buy and sell, and the lists it can be put on", [this] {
    if (!needsScreen("row-menu")) openMenu(actionRow());
  });
  commands.define(Command{"show-chart"}, "Show the selected row's trace of the period as a large chart", [this] {
    if (!app_.hasScreen()) say("show-chart draws a chart and there is no screen here: show-history INSTRUMENT prints the prices of the period");
    else showChart();
  });
  define("buy", "Buy an instrument (the selected row) in a portfolio: quantity, price, date, fee and a note", [this] { trade(portfolio::Side::Buy); },
         [this](const std::string & args) { text_.trade(portfolio::Side::Buy, args); });
  define("sell", "Sell an instrument (the selected row) from a portfolio: quantity, price, date, fee and a note", [this] { trade(portfolio::Side::Sell); },
         [this](const std::string & args) { text_.trade(portfolio::Side::Sell, args); });
  define("new-portfolio", "Make a portfolio: a name and the currency its value is shown in", [this] { makePortfolio("New portfolio"); },
         [this](const std::string & args) { text_.newPortfolio(args); });
  define("rename-portfolio", "Rename the portfolio shown (or the one named)", [this] { renamePortfolio(); }, [this](const std::string & args) { text_.renamePortfolio(args); });
  define("delete-portfolio", "Delete the portfolio shown (or the one named), with everything said of it (undo brings it back)", [this] { deletePortfolio(); },
         [this](const std::string & args) { text_.deletePortfolio(args); });
  define("undo", "Take back the last change to the portfolios and lists", nullptr, [this](const std::string & args) { text_.undo(args); });
  define("redo", "Make the change that was taken back again", nullptr, [this](const std::string & args) { text_.redo(args); });
  commands.define(Command{"toggle-fullscreen"}, "Fill the whole screen with the window, or give it back (a terminal's window is its own)", [this] {
    if (needsScreen("toggle-fullscreen")) return;
    cellui::Backend & backend = app_.backend();
    if (!backend.setFullscreen(!backend.fullscreen())) say("Full screen is only for the window");
  });
}

TextCommands::Environment Browser::textEnvironment() {
  TextCommands::Environment environment;
  environment.say = [this](const std::string & text) { say(text); };
  environment.lines = [this](const std::vector<StyledLine> & lines) { app_.printLines(lines); };
  environment.today = [this] { return today_ ? today_() : dayNumberOfInstant(systemNow()); };
  environment.clock = [this]() -> Timestamp { return clock_ ? clock_() : systemNow(); };
  environment.layout = [this] { return reports::Layout{std::max(20, app_.outputColumns()), app_.asciiOutput() ? "~" : "\xE2\x80\xA6"}; };
  environment.period = [this] { return period_; };
  environment.source_status = [this] { return source_status_ ? source_status_() : std::vector<SourceRunner::Status>{}; };
  environment.wrote = [this] { wrote(); };
  return environment;
}

void Browser::bindKeys() {
  Keymap & keymap = app_.keymap();
  // Tab and Shift+Tab switch the context in both profiles: what nothing takes walks the focus, so these are taken here.
  keymap.bind("Tab", Command{"next-context"});
  keymap.bind(KeymapProfile::TERMINAL, "S-Tab", Command{"previous-context"});
  keymap.bind(KeymapProfile::DESKTOP, "Shift+Tab", Command{"previous-context"});
  keymap.bind("i", Command{"show-info"});
  keymap.bind("c", Command{"show-chart"});
  keymap.bind(KeymapProfile::TERMINAL, "C-x =", Command{"show-info"});  // where the point is, as in Emacs
  // The period: ] and [ step through them; a direct choice is C-c and a letter (d w m q y 3 t: day, week, month, quarter, year, three years, ten) in the
  // terminal (C-c and a letter is what Emacs leaves to the user), Alt and a digit on the desktop.
  keymap.bind("]", Command{"next-period"});
  keymap.bind("[", Command{"previous-period"});
  constexpr const char * kLetters = "dwmqy3t";  // 3: three years, t: ten
  for (size_t i = 0; i < kPeriodCount; i++) {
    const std::string command = std::string("show-period-") + info(static_cast<Period>(i)).id;
    keymap.bind(KeymapProfile::TERMINAL, std::string("C-c ") + kLetters[i], Command{command});
    keymap.bind(KeymapProfile::DESKTOP, "Alt+" + std::to_string(i + 1), Command{command});
  }
  keymap.bind(KeymapProfile::DESKTOP, "F11", Command{"toggle-fullscreen"});
  // Undo and redo of the user's changes, as each keymap has them. In the terminal: C-x u and C-/ (a terminal sends C-/ as C-_, which
  // Emacs also binds, so that is bound too), and C-M-_ for redo; on the desktop Ctrl+Z and Ctrl+Y. buy and sell have no key: the
  // buttons at the end of a row and the palette reach them.
  keymap.bind(KeymapProfile::TERMINAL, "C-x u", Command{"undo"});
  keymap.bind(KeymapProfile::TERMINAL, "C-/", Command{"undo"});
  keymap.bind(KeymapProfile::TERMINAL, "C-_", Command{"undo"});
  keymap.bind(KeymapProfile::TERMINAL, "C-M-_", Command{"redo"});
  keymap.bind(KeymapProfile::DESKTOP, "Ctrl+Z", Command{"undo"});
  keymap.bind(KeymapProfile::DESKTOP, "Ctrl+Y", Command{"redo"});
  assert(keymap.allBoundIn(app_.commands()));
}
