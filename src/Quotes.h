#pragma once

#include "icons/IconLoader.h"
#include "model/Group.h"
#include "model/Period.h"
#include "model/Store.h"
#include "portfolio/Portfolio.h"

#include <cellui/Table.h>

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// One table row is one group (model/Group.h): what one unit of `base` costs in `quote`, as the markets and datasets that report it say together.
// The symbol that stands for an instrument's icon where there is no picture: the one it says itself (iconSymbol), else one of its
// kind (an index 📈, a currency 💱: quoted in another, it is a currency pair); empty for none.
std::string iconSymbolOf(const Snapshot & snapshot, InstrumentId instrument);
// The colour the instrument says its symbol has (iconColor); none for the text colour.
std::optional<cellui::Color> iconColorOf(const Snapshot & snapshot, InstrumentId instrument);

// One edge for each group that has a row, with a member in a market or in any (in market order): what a table shows. The edge is the
// first member found, the one that stands for the group where its members have things in common (its base and quote).
std::vector<EdgeKey>
quoteEdges(const Snapshot &snapshot, MarketId market,
           KindSet kinds = {});
// `without`: not the groups that are only on that market (the physical items are the Physical preset's, not the Commodities').
std::vector<EdgeKey> allQuoteEdges(const Snapshot & snapshot, std::optional<MarketId> without = std::nullopt);

// A number with `decimals` places and a decimal point whatever the locale, with a sign when `sign`.
std::string fixed(double v, int decimals, bool sign = false);

// A price as a row shows it: two decimals, a rate in per cent with three; and a change as a row shows it: a price's in per cent with a sign, a rate's in
// basis points (the unit of `PeriodView::change()`). Cards say the same (Cards.h).
std::string priceText(const Snapshot & snapshot, const EdgeKey & edge, double price);
std::string changeText(double change, bool rate);
// The colour of a rise and of a fall, by the sign of a change (trendUp: the one rule); none for no number. A row's change and its trace, and a card's, are this.
std::optional<cellui::Color> trendColor(double change);

// The headings of the change and the trace columns name the period: "Change 1d", "1 day"; the low and the high columns: "1d low", "1d high".
std::string changeTitle(Period);
std::string highTitle(Period);
std::string lowTitle(Period);

// A list of groups as a table: base, quote, name, price, the change over a period and a trace of its closes. The rows are not
// built: a cell is read from the snapshot when the table asks for it, which is for the rows in view, so the cost of
// showing tens of thousands of rows, and of showing them again when the store changes, does not grow with their number.
// Only a sort reads a whole column, once, and keeps it until the rows change.
class Quotes : public cellui::TableModel {
 public:
  // The model's own columns. VOLUME, SIZE, BID and ASK come after the trace here; in the table VOLUME and SIZE are before it, where a preset has them, and BID and ASK
  // follow the price, where there is room (see `setLayout`).
  enum Column { ICON, BASE, QUOTE, NAME, PRICE, CHANGE, LOW, HIGH, HISTORY, VOLUME, SIZE, BID, ASK };
  // What the SIZE column is called: both are the number of shares (or of units of a fund) at the row's price, a company's market value or a fund's net assets.
  enum class Size { None, MarketCap, NetAssets };

  // `icons` supplies the pictures of the icon column; without it the column is empty.
  Quotes(std::shared_ptr<const Snapshot> snapshot, std::vector<EdgeKey> keys, std::shared_ptr<IconLoader> icons = nullptr);
  // The period the change column and the trace show: every row at once. The sort keys of the change are read again; the rows,
  // the sort and the scroll position are the table's, which is told with modelChanged().
  void setPeriod(Period);
  Period period() const { return period_; }
  // Which columns the table has. A narrow display hides the high and the low columns; `volume` and `size` add the period's turnover and the size of the issue
  // (the market value of a company, the net assets of a fund), where the preset and the room are for them; `sides` adds the best bid and ask beside the price, where there is room. The table's column `c` is the model's column `ownColumn(c)`: every call of the table takes
  // the columns it has, and the constants above are this model's own. Returns whether the table's columns changed.
  bool setLayout(bool narrow, bool volume, Size size, bool sides = false);
  Size size() const { return size_; }
  // The model's column for the table's, or -1 for one the table does not have (the menu button's).
  int ownColumn(int tableColumn) const { return tableColumn >= 0 && tableColumn < static_cast<int>(columns_.size()) ? columns_[static_cast<size_t>(tableColumn)] : -1; }
  // The table's column for a model column, or -1 where it is hidden.
  int tableColumn(int column) const {
    for (size_t i = 0; i < columns_.size(); i++)
      if (columns_[i] == column) return static_cast<int>(i);
    return -1;
  }
  bool has(Column column) const { return tableColumn(column) >= 0; }
  // Which edges a table shows: every market's, or one market's (not found yet: none, and what came meanwhile is read once it is).
  struct Scope {
    bool all = false;
    std::optional<MarketId> market; // only this market's edges, where set
    std::optional<MarketId> without; // not the groups that are only on this one, where set
    KindSet kinds; // only edges whose base is of one of these kinds, where set
    bool resolved() const { return all || market.has_value(); }
    bool has(const Snapshot &snapshot, const EdgeKey &key) const {
      return (all || (market && key.market == *market)) && !(without && key.market == *without) &&
             kinds.admits(snapshot.kind(key.base));
    }
  };
  // Whether the store has rows this model has not looked at: one comparison, so a refresh that brings only new bars for the rows
  // listed does nothing else.
  bool hasNewRows(const Snapshot & snapshot) const { return snapshot.quoteRowCount() != rows_seen_; }
  // Shows a newer snapshot and puts the rows that appeared since, in the scope, after the ones listed (the store says which they
  // are, so nothing is listed again or compared; the rows listed keep their places, and a sort is the user's to ask for).
  // Returns whether there were any. The caches go either way.
  bool addRows(std::shared_ptr<const Snapshot> snapshot, const Scope & scope);
  // Shows other edges, or the same from a newer snapshot: the caches go.
  void reset(std::shared_ptr<const Snapshot> snapshot, std::vector<EdgeKey> keys);
  // The same edges from a newer snapshot: the caches go, the rows and their order stay.
  void setSnapshot(std::shared_ptr<const Snapshot> snapshot);
  const std::vector<EdgeKey> & edges() const { return keys_; }

  int rowCount() const override { return static_cast<int>(keys_.size()); }
  std::string text(int r, int c) const override;
  // The edge that stands for a row: one member of its group, for what the members have in common (base and quote). Not its identity:
  // that is `group`.
  const EdgeKey & edge(int r) const { return keys_[static_cast<size_t>(r)]; }
  GroupKey group(int r) const { return groupOf(edge(r)); }
  // What the datasets that count say of the row together, and which count (Group.h).
  const Mix & mix(int r) const;
  // A price as the Price column shows it for row `r`: a rate in per cent.
  std::string priceText(int r, double) const;
  // The members of the row that count: the edges whose bars it is made from.
  std::vector<EdgeKey> members(int r) const;
  // The clock that says what is live (Group.h); empty: the machine's. The caches go.
  void setClock(TimeFn clock);
  // The market a preset of one market shows: only its members count, so the row says what that market says. None: every market's.
  void setMarket(std::optional<MarketId> market);
  // Which datasets count; empty: all. The user's switches. The caches go.
  void setFilter(DatasetFilter);
  const DatasetFilter & filter() const { return filter_; }
  // The icon URL of a row's base instrument, empty for none.
  std::string iconUrl(int r) const;
  std::shared_ptr<const cellui::TableIcon> icon(int r, int c) const override;
  // The symbol an instrument says stands for its icon, shown where there is no picture.
  std::string iconFallback(int r, int c) const override;
  std::optional<cellui::Color> iconFallbackColor(int r, int c) const override;
  std::span<const float> trace(int r, int) const override;
  std::span<const float> traceLight(int r, int) const override;
  double traceSpan(int r, int) const override;
  std::optional<cellui::Color> color(int r, int c) const override;
  // Prices and changes sort by their values, not their rounded text; the others by their text, letters of either case alike.
  // The change is the number as shown: basis points for a rate, per cent for a price. In a preset that mixes rates and prices
  // (All) they compare as raw numbers; there is no other ordering.
  std::optional<double> number(int r, int c) const override;
  int compare(int a, int b, int column) const override;

 private:
  double price(int r) const;
  double change(int r) const;  // over the period, in percent (basis points for a rate); undefined for no number
  double high(int r) const;    // the highest and the lowest price of the period, in the row's price unit; undefined for no number
  double low(int r) const;
  double bidAsk(int r, bool bid) const;  // the best bid or ask the row's members say; undefined for no number
  double volume(int r) const;     // what the row traded over the period, in its currency; undefined for no number
  double sizeOf(int r) const;     // the base instrument's number of shares at the row's price; undefined for no number

  int own(int c) const { return ownColumn(c); }  // -1 for a column the table does not have: it says nothing
  Size size_ = Size::None;
  std::vector<int> columns_ = {ICON, BASE, QUOTE, NAME, PRICE, CHANGE, LOW, HIGH, HISTORY};  // the model column of each of the table's, in order
  Period period_ = kDefaultPeriod;
  std::shared_ptr<IconLoader> icons_;
  std::shared_ptr<const Snapshot> snapshot_;
  std::vector<EdgeKey> keys_;
  size_t rows_seen_ = 0;  // how many of the store's rows (Snapshot::quoteRowCount()) the rows above are made from
  std::optional<MarketId> market_;
  TimeFn clock_;
  DatasetFilter filter_;
  std::unordered_set<GroupKey> groups_;                  // the groups the rows are
  mutable std::unordered_map<int, Mix> mixes_;           // the rows drawn or sorted lately
  const PeriodView & traceOf(int r) const;  // the row's period view with its trace, kept while it is drawn
  mutable std::unordered_map<int, PeriodView> traces_;  // the rows drawn lately, for the span trace() gives
  mutable std::vector<double> numbers_[8];                      // the sort keys of price, change, high, low, volume, market value, bid and ask
  mutable std::vector<std::string> texts_[HISTORY];             // and of the text columns, in lower case
  mutable bool built_[ASK + 1] = {};
  void build(int column) const;
};
