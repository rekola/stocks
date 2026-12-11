#include "Quotes.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <vector>

namespace {

// A currency is its code ("EUR" of EUR/USD); anything else its universal ticker, else its ISIN: what a market or dataset calls it is not
// the row's, since the row is of all of them.
std::string baseOf(const Snapshot & snapshot, const EdgeKey & key) { return snapshot.ticker(key.base); }

// What the dataset calls it on that market: "EUR/USD" rather than the euro on every row of a base, and the name each market
// gives an instrument listed on several; the instrument's own where there is none.
std::string nameOf(const Snapshot & snapshot, const EdgeKey & key) {
  if (auto listing = snapshot.listing(key); listing && !listing->name.empty()) return listing->name;
  return snapshot.name(key.base);
}

std::string quoteOf(const Snapshot & snapshot, const EdgeKey & key) {
  return snapshot.symbol(key.quote);
}

// The rows of a market in the order of their keys: the instrument, then the quote. That order is stable
// and costs nothing; a heading sorts by what a person looks for.
// One edge for each group that has a member on the market: the first (the edges of a market are sorted by base, quote and dataset, so the
// members of a group on it are together).
void appendEdges(const Snapshot & snapshot, MarketId market, std::vector<EdgeKey> & out) {
  const size_t first = out.size();
  for (const EdgeKey & key : snapshot.edges(market)) {
    if (!snapshot.listed(key)) continue;  // no price and no daily queue: a book alone has no row
    if (out.size() > first && groupOf(out.back()) == groupOf(key)) continue;
    out.push_back(key);
  }
}

}  // namespace

std::vector<EdgeKey> quoteEdges(const Snapshot &snapshot, MarketId market,
                                KindSet kinds) {
  std::vector<EdgeKey> keys;
  appendEdges(snapshot, market, keys);
  std::erase_if(keys, [&](const EdgeKey &k) { return !kinds.admits(snapshot.kind(k.base)); });
  return keys;
}

std::vector<EdgeKey> allQuoteEdges(const Snapshot & snapshot, std::optional<MarketId> without) {
  // A group is on every market that lists it, and a row once: the first edge found stands for it.
  std::vector<EdgeKey> keys;
  std::unordered_set<GroupKey> seen;
  for (MarketId m : snapshot.edgeMarkets()) {
    if (without && m == *without) continue;  // a group is a row here only for what it has elsewhere
    std::vector<EdgeKey> of;
    appendEdges(snapshot, m, of);
    for (const EdgeKey & key : of)
      if (seen.insert(groupOf(key)).second) keys.push_back(key);
  }
  return keys;
}

namespace {

// The digits of a whole number held in a double (every double from 2^53 up is one), without the locale and without a
// printf: the mantissa doubled once for each power of two, in base 10^9.
std::string wholeDigits(double v) {
  int exponent = 0;
  const double fraction = std::frexp(v, &exponent);  // v = fraction * 2^exponent, fraction in [0.5, 1)
  uint64_t mantissa = static_cast<uint64_t>(std::ldexp(fraction, 53));
  exponent -= 53;  // v = mantissa * 2^exponent, and exponent is not negative for a value of 2^53 or more
  constexpr uint32_t kBase = 1'000'000'000;
  std::vector<uint32_t> limbs;  // least significant first
  for (; mantissa > 0; mantissa /= kBase) limbs.push_back(static_cast<uint32_t>(mantissa % kBase));
  for (int i = 0; i < exponent; i++) {
    uint32_t carry = 0;
    for (uint32_t & limb : limbs) {
      const uint64_t doubled = uint64_t{limb} * 2 + carry;
      limb = static_cast<uint32_t>(doubled % kBase);
      carry = static_cast<uint32_t>(doubled / kBase);
    }
    if (carry) limbs.push_back(carry);
  }
  std::string out = std::to_string(limbs.back());
  for (size_t i = limbs.size() - 1; i-- > 0;) {
    const std::string part = std::to_string(limbs[i]);
    out += std::string(9 - part.size(), '0') + part;
  }
  return out;
}

}  // namespace

std::string fixed(double v, int decimals, bool sign) {
  // No value, no text.
  if (!std::isfinite(v)) return "";
  // Whole numbers only: a locale-aware formatter writes the locale's decimal point, and a window toolkit sets the locale (a
  // decimal comma then reads back as another number when the table sorts).
  const double magnitude = std::abs(v);
  constexpr double kLimit = 9007199254740992.0;  // 2^53: from here a double is a whole number, and below it times a power of ten is exact enough
  decimals = std::max(decimals, 0);
  long long unit = 1;
  int kept = 0;  // the decimals that fit; the rest of what is asked for is zeros (a value this large has no more to say)
  while (kept < decimals && magnitude * static_cast<double>(unit) * 10 < kLimit) {
    unit *= 10;
    kept++;
  }
  std::string out;
  bool zero = false;
  if (magnitude >= kLimit) {
    out = wholeDigits(magnitude);  // 2^53 or more: a whole number
  } else {
    const long long n = std::llround(magnitude * static_cast<double>(unit));
    zero = n == 0;
    out = std::to_string(n / unit);
    if (kept > 0) {
      const std::string fraction = std::to_string(n % unit);
      out += '.' + std::string(static_cast<size_t>(kept) - fraction.size(), '0') + fraction;
    }
  }
  if (decimals > kept) out += (kept == 0 ? "." : "") + std::string(static_cast<size_t>(decimals - kept), '0');
  if (v < 0 && !zero) out.insert(out.begin(), '-');
  else if (sign) out.insert(out.begin(), '+');
  return out;
}

Quotes::Quotes(std::shared_ptr<const Snapshot> snapshot, std::vector<EdgeKey> keys, std::shared_ptr<IconLoader> icons)
    : icons_(std::move(icons)) {
  reset(std::move(snapshot), std::move(keys));
}

std::string iconSymbolOf(const Snapshot & snapshot, InstrumentId instrument) {
  if (auto symbol = snapshot.attribute(instrument, predicate::iconSymbol)) return asText(*symbol).value_or("");
  switch (snapshot.kind(instrument)) {
    case InstrumentKind::Index: return "📈";
    case InstrumentKind::Currency: return "💱";
    default: return {};
  }
}

std::optional<cellui::Color> iconColorOf(const Snapshot & snapshot, InstrumentId instrument) {
  if (auto color = snapshot.attribute(instrument, predicate::iconColor))
    if (auto text = asText(*color); text && !text->empty()) return cellui::Color(*text);
  return std::nullopt;
}

std::string Quotes::iconUrl(int r) const {
  auto url = snapshot_->attribute(edge(r).base, predicate::iconUrl);
  return url ? asText(*url).value_or("") : std::string();
}

std::shared_ptr<const cellui::TableIcon> Quotes::icon(int r, int c) const {
  if (!icons_ || c != ICON) return nullptr;
  const std::string url = iconUrl(r);
  return url.empty() ? nullptr : icons_->get(url);
}

std::string Quotes::iconFallback(int r, int c) const { return c == ICON ? iconSymbolOf(*snapshot_, edge(r).base) : std::string(); }

std::optional<cellui::Color> Quotes::iconFallbackColor(int r, int c) const { return c == ICON ? iconColorOf(*snapshot_, edge(r).base) : std::nullopt; }

void Quotes::reset(std::shared_ptr<const Snapshot> snapshot, std::vector<EdgeKey> keys) {
  keys_ = std::move(keys);
  groups_.clear();
  for (const EdgeKey & k : keys_) groups_.insert(groupOf(k));
  // `keys` are made from this snapshot; with none, the store's rows are read again when one comes (a market not found yet has none)
  rows_seen_ = keys_.empty() ? 0 : snapshot->quoteRowCount();
  setSnapshot(std::move(snapshot));
}

void Quotes::setClock(TimeFn clock) {
  clock_ = std::move(clock);
  mixes_.clear();
  traces_.clear();
  for (bool & b : built_) b = false;
}

void Quotes::setMarket(std::optional<MarketId> market) {
  market_ = market;
  mixes_.clear();
  traces_.clear();
  for (bool & b : built_) b = false;
}

bool Quotes::addRows(std::shared_ptr<const Snapshot> snapshot, const Scope & scope) {
  bool added = false;
  if (scope.market != market_) setMarket(scope.market);
  if (scope.resolved()) {  // until it is, the rows stay unread: the market may be the one they are in
    for (const EdgeKey & key : snapshot->quoteRowsSince(rows_seen_))
      if (scope.has(*snapshot, key) && groups_.insert(groupOf(key)).second) {  // an edge of a group that is a row is no new row
        keys_.push_back(key);
        added = true;
      }
    rows_seen_ = snapshot->quoteRowCount();
  }
  setSnapshot(std::move(snapshot));
  return added;
}

void Quotes::setSnapshot(std::shared_ptr<const Snapshot> snapshot) {
  snapshot_ = std::move(snapshot);
  mixes_.clear();
  traces_.clear();
  for (bool & b : built_) b = false;
}

const Mix & Quotes::mix(int r) const {
  auto it = mixes_.find(r);
  if (it == mixes_.end()) {
    if (mixes_.size() > 65536) mixes_.clear();
    it = mixes_.emplace(r, mixOf(*snapshot_, group(r), filter_, market_, clock_ ? clock_() : 0)).first;
  }
  return it->second;
}

std::vector<EdgeKey> Quotes::members(int r) const {
  std::vector<EdgeKey> out;
  for (const Member & m : mix(r).members)
    if (m.state == MemberState::Used || m.state == MemberState::Behind || m.state == MemberState::Stale) out.push_back(m.edge);
  return out;
}

void Quotes::setFilter(DatasetFilter filter) {
  filter_ = std::move(filter);
  mixes_.clear();
  traces_.clear();
  for (bool & b : built_) b = false;
}

// The price of a row is the members' together; none (a row whose bars are not loaded yet): undefined, which the table shows as nothing.
double Quotes::price(int r) const { return mix(r).price; }

// The members' own numbers for the period (Summary.h) made one: there from the first list a source gave, so a table sorts by it before any
// history is loaded, and the bars keep it up to date.
double Quotes::change(int r) const { return groupChange(*snapshot_, mix(r), period_); }

// The highest and the lowest price of the period (Summary.h `Ranges`), kept like the change.
double Quotes::high(int r) const { return groupRange(*snapshot_, mix(r), period_, true); }
double Quotes::low(int r) const { return groupRange(*snapshot_, mix(r), period_, false); }

void Quotes::setPeriod(Period period) {
  period_ = period;
  traces_.clear();
  built_[CHANGE] = built_[HIGH] = built_[LOW] = built_[VOLUME] = false;  // other numbers; every other sort key stands
}

namespace {
bool isNumeric(int column) {
  return column == Quotes::PRICE || column == Quotes::CHANGE || column == Quotes::HIGH || column == Quotes::LOW || column == Quotes::VOLUME ||
         column == Quotes::SIZE || column == Quotes::BID || column == Quotes::ASK;
}
size_t numberSlot(int column) {
  switch (column) {
    case Quotes::PRICE: return 0;
    case Quotes::CHANGE: return 1;
    case Quotes::HIGH: return 2;
    case Quotes::LOW: return 3;
    case Quotes::VOLUME: return 4;
    case Quotes::BID: return 6;
    case Quotes::ASK: return 7;
    default: return 5;
  }
}

// A volume or a market value as a short number: 1.23M, 45.6k, 789.
std::string compact(double v) {
  if (v >= 1e12) return fixed(v / 1e12, 2) + "T";
  if (v >= 1e9) return fixed(v / 1e9, 2) + "B";
  if (v >= 1e6) return fixed(v / 1e6, 2) + "M";
  if (v >= 1e3) return fixed(v / 1e3, 1) + "k";
  return fixed(v, 0);
}
}  // namespace

bool Quotes::setLayout(bool narrow, bool volume, Size size, bool sides) {
  std::vector<int> columns = {ICON, BASE, QUOTE, NAME, PRICE};
  if (sides) {
    columns.push_back(BID);
    columns.push_back(ASK);
  }
  columns.push_back(CHANGE);
  if (!narrow) {
    columns.push_back(LOW);
    columns.push_back(HIGH);
  }
  if (volume) columns.push_back(VOLUME);
  if (size != Size::None) columns.push_back(SIZE);
  columns.push_back(HISTORY);
  const bool same = columns == columns_ && size == size_;
  columns_ = std::move(columns);
  if (size != size_) built_[SIZE] = false;
  size_ = size;
  return !same;
}

// The best bid and ask are the members' own (Summary.h `Quote`), the ones that count for the price, combined like it.
double Quotes::bidAsk(int r, bool bid) const { return groupBidAsk(*snapshot_, mix(r), bid); }

// What was traded over the period in the row's currency (Summary.h `Ranges::traded`), kept like the high and the low.
double Quotes::volume(int r) const { return groupTraded(*snapshot_, mix(r), period_); }

// The number of shares (of units, for a fund) kept of the instrument, at the row's price now: the market value of a company, the net assets of a fund, so
// that it moves with the price and not only when a provider says it again.
double Quotes::sizeOf(int r) const {
  if (size_ == Size::None) return kUndefined;
  const auto v = snapshot_->attribute(edge(r).base, predicate::sharesOutstanding);
  const std::optional<double> shares = v ? asReal(*v) : std::nullopt;
  const double p = price(r);
  return shares && *shares > 0 && isDefined(p) && p > 0 ? *shares * p : kUndefined;
}

std::string changeTitle(Period period) { return std::string("Change ") + info(period).label; }
std::string highTitle(Period period) { return std::string(info(period).label) + " high"; }
std::string lowTitle(Period period) { return std::string(info(period).label) + " low"; }

std::string priceText(const Snapshot & snapshot, const EdgeKey & edge, double price) { return isRate(snapshot, edge) ? fixed(price, 3) + "%" : fixed(price, 2); }

std::string changeText(double v, bool rate) {
  if (!isDefined(v)) return "";  // no number yet: nothing, not a zero
  if (!rate) return fixed(v, 2, true) + "%";
  // A rate: basis points, whole, or one decimal below 10 bp.
  return fixed(v, std::abs(v) < 9.95 ? 1 : 0, true) + " bp";
}

std::optional<cellui::Color> trendColor(double change) {
  const std::optional<bool> up = trendUp(change);
  if (!up) return std::nullopt;
  return *up ? cellui::Color(0x3f, 0xb9, 0x50) : cellui::Color(0xf8, 0x51, 0x49);
}

std::string Quotes::priceText(int r, double v) const { return ::priceText(*snapshot_, edge(r), v); }

std::string Quotes::text(int r, int c) const {
  c = own(c);
  switch (c) {
    case BASE: return baseOf(*snapshot_, edge(r));
    case QUOTE: return quoteOf(*snapshot_, edge(r));
    case NAME: return nameOf(*snapshot_, edge(r));
    case PRICE: {
      const double v = price(r);
      return isDefined(v) ? priceText(r, v) : "";  // no price yet: nothing, not a zero
    }
    case HIGH:
    case LOW:
    case BID:
    case ASK: {
      const double v = c == HIGH ? high(r) : c == LOW ? low(r) : bidAsk(r, c == BID);
      return isDefined(v) ? priceText(r, v) : "";  // not known: nothing, not a zero
    }
    case VOLUME:
    case SIZE: {
      const double v = c == VOLUME ? volume(r) : sizeOf(r);
      return isDefined(v) ? compact(v) : "";
    }
    case CHANGE: {
      return changeText(change(r), isRate(*snapshot_, edge(r)));
    }
    default: return "";
  }
}

std::span<const float> Quotes::trace(int r, int) const { return traceOf(r).closes; }
std::span<const float> Quotes::traceLight(int r, int) const { return traceOf(r).light; }
double Quotes::traceSpan(int r, int) const { return traceOf(r).span; }

const PeriodView & Quotes::traceOf(int r) const {
  auto it = traces_.find(r);
  if (it == traces_.end()) {
    if (traces_.size() > 1024) traces_.clear();  // far more than a screen draws at once
    it = traces_.emplace(r, groupPeriodView(*snapshot_, group(r), period_, true, filter_, &mix(r))).first;
  }
  return it->second;
}

// The change and the trace beside it are one colour, the sign of the period's change (trendUp: the only place the rule is).
std::optional<cellui::Color> Quotes::color(int r, int c) const {
  c = own(c);
  if (c != CHANGE && c != HISTORY) return std::nullopt;
  return trendColor(change(r));
}

std::optional<double> Quotes::number(int r, int c) const {
  c = own(c);
  if (isNumeric(c)) {
    const double v = c == PRICE    ? price(r)
                     : c == CHANGE ? change(r)
                     : c == HIGH   ? high(r)
                     : c == LOW    ? low(r)
                     : c == VOLUME ? volume(r)
                     : c == BID    ? bidAsk(r, true)
                     : c == ASK    ? bidAsk(r, false)
                                   : sizeOf(r);
    return isDefined(v) ? std::optional<double>(v) : std::nullopt;
  }
  return std::nullopt;
}

// A sort asks for the same column of every row many times: the column is read once and kept.
void Quotes::build(int column) const {
  const int n = rowCount();
  if (isNumeric(column)) {
    std::vector<double> & v = numbers_[numberSlot(column)];
    v.resize(static_cast<size_t>(n));
    for (int r = 0; r < n; r++) {
      v[static_cast<size_t>(r)] = column == PRICE    ? price(r)
                                  : column == CHANGE ? change(r)
                                  : column == HIGH   ? high(r)
                                  : column == LOW    ? low(r)
                                  : column == VOLUME ? volume(r)
                                  : column == BID    ? bidAsk(r, true)
                                  : column == ASK    ? bidAsk(r, false)
                                                     : sizeOf(r);
    }
  } else if (column < HISTORY) {
    std::vector<std::string> & v = texts_[column];
    v.resize(static_cast<size_t>(n));
    for (int r = 0; r < n; r++) {
      std::string t = text(r, column);
      for (char & ch : t) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
      v[static_cast<size_t>(r)] = std::move(t);
    }
  }
  built_[column] = true;
}

int Quotes::compare(int a, int b, int column) const {
  column = own(column);
  if (column <= ICON || column == HISTORY) return 0;  // the icon and the trace sort as equal (and a column the table does not have)
  if (!built_[column]) build(column);
  if (isNumeric(column)) {
    const std::vector<double> & v = numbers_[numberSlot(column)];
    const double x = v[static_cast<size_t>(a)], y = v[static_cast<size_t>(b)];
    if (!isDefined(x) || !isDefined(y)) return isDefined(x) - isDefined(y);  // rows with no number sort before every number
    return x < y ? -1 : x > y ? 1 : 0;
  }
  const std::vector<std::string> & v = texts_[column];
  return v[static_cast<size_t>(a)].compare(v[static_cast<size_t>(b)]);
}
