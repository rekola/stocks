#pragma once

#include "source/DatasetCodes.h"
#include "source/InstrumentLists.h"
#include "source/Source.h"
#include "source/YahooHistory.h"
#include "source/YahooSession.h"

// Yahoo Finance's chart endpoint: daily candles, dividends and splits for the instruments of its list (data/lists/instruments.csv), and (YahooHistory)
// weekly bars for the longer periods. Unofficial and without a key, so it can change or throttle without notice; for personal use. The dataset is "yahoo".
//
// It runs beside the other sources as a dataset of its own, and does three things:
//  1. On the FIRST START only (the store has no edge of the dataset, once what it kept has been read) it gives every entry of the list its edge at
//     once, from the entry's old price: a listing and a placeholder quote, whose time is the list's own for the price. No request, no bar.
//  2. On demand: the history loader asks YahooHistory for the edges on the screen that have no daily queue (or one a day old).
//  3. The fill, `load()`: goes through the list, the rows with no market (currency pairs, indices) first, then in decreasing market value, and loads each entry that has no daily queue or an old one, up to a limit of
//     requests a pass, slowly (YahooSession.h: the requests of 2 and 3 share four a second, and a refusal stops both).
class YahooSource : public Source {
 public:
  // `list` is the instruments, or `spec` names the lists to read when it loads. `pace` is how fast it asks and how much (YahooSession.h).
  explicit YahooSource(InstrumentList list, YahooPace pace = {})
      : list_(std::move(list)), session_(std::make_shared<YahooSession>(std::move(pace))), history_(std::make_shared<YahooHistory>(session_)) {}
  explicit YahooSource(ListSpec spec, YahooPace pace = {})
      : spec_(std::move(spec)), fromFiles_(true), session_(std::make_shared<YahooSession>(std::move(pace))), history_(std::make_shared<YahooHistory>(session_)) {}

  // The kind of instrument a chart's `instrumentType` is: EQUITY, ETF, INDEX, FUTURE, CURRENCY. A future is taken as a commodity, which is what the lists hold;
  // an index future would be wrong. A type that is not known is Other.
  static InstrumentKind kindOfType(const std::string & type);

  std::string name() const override { return "yahoo"; }
  std::vector<std::string> datasetCodes() const override { return {kYahooDataset}; }
  std::string description() const override { return "Yahoo Finance: daily candles, dividends and splits (no key)"; }
  void load(Store &, Http &, SourceListener &) override;
  // The fill is a pass, and again after a while: what it has loaded is good for a day, and a pass has a limit.
  std::chrono::milliseconds refreshInterval() const override { return session_->pace().refresh; }
  std::shared_ptr<HistoryProvider> historyProvider() override { return history_; }

  // One chart response into the store as `entry`. False, with `error` set, when it holds no data, or when the entry names no
  // instrument or quote (an ISIN with a wrong check digit): it is left out, and nothing of it is written.
  static bool parse(const std::string & json, const ListEntry & entry, Store &, std::string & error);

  // The first start: every entry's edge, from its price (no request). Public for a test. An entry that cannot be named is left out, said once, and
  // not asked for again this session.
  void prime(Store &, const InstrumentList &, SourceListener &);
  // Whether the store has any edge of the Yahoo dataset.
  static bool hasEdges(const Snapshot &);

 private:
  enum class Parsed { Ok, Failed, LeftOut };  // LeftOut: the entry's instrument, quote or market cannot be named
  static Parsed parseEntry(const std::string & json, const ListEntry & entry, Store &, std::string & error);
  void fill(const InstrumentList & list, Store &, Http &, SourceListener &);

  InstrumentList list_;
  ListSpec spec_;
  bool fromFiles_ = false;
  std::shared_ptr<YahooSession> session_;
  std::shared_ptr<YahooHistory> history_;
};
