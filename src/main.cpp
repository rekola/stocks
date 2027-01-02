// The stock browser: cellui's Table, TagBar and trace chart over a store of candles that data sources fill on a thread of their own.
#include "Browser.h"
#include "ChangeThrottle.h"
#include "Sources.h"
#include "history/HistoryLoader.h"
#include "load/RecordStore.h"
#include "icons/IconLoader.h"
#include "model/SqliteFactStore.h"
#include "model/SqliteSummaryStore.h"
#include "source/SourceRunner.h"
#include "source/MarketServerSource.h"
#include "source/DataDirectory.h"

#include <cellui/Application.h>
#include <cellui/ThreadPosts.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

int main(int argc, char ** argv) {
  std::string error;
  cellui::ApplicationOptions app_options;
  app_options.title = "stocks";
  auto app = cellui::Application::open(argc, argv, std::move(app_options), &error);
  if (!app) {
    std::fprintf(stderr, "stocks: %s\n", error.c_str());
    return 1;
  }
  // The GPU and its driver, where one draws.
  if (const std::string what = app->backend().description(); !what.empty()) std::fprintf(stderr, "Display: %s\n", what.c_str());
  // The display is closed before a message is printed, or the terminal's alternate screen would swallow it.
  auto fail = [&app](int status, const std::string & message) {
    app.reset();
    std::fprintf(stderr, "%s\n", message.c_str());
    return status;
  };
  std::string source_name;  // empty: defaultSources()
  std::string list_directory;
  std::vector<std::string> market_names;
  std::string facts_file;
  bool keep_facts = true;
  std::string portfolios_file;
  bool keep_portfolios = true;
  std::string summaries_directory;
  bool keep_summaries = true;
  // Where the market-data server is: --market-server, else the environment, else the server's own default.
  std::string market_server_url;
  const auto & args = app->arguments();
  for (size_t i = 0; i < args.size(); i++) {
    if (args[i] == "--source" && i + 1 < args.size()) source_name = args[++i];
    else if (args[i].rfind("--source=", 0) == 0) source_name = args[i].substr(9);
    else if (args[i] == "--market" && i + 1 < args.size()) market_names.push_back(args[++i]);
    else if (args[i].rfind("--market=", 0) == 0) market_names.push_back(args[i].substr(9));
    else if (args[i] == "--facts" && i + 1 < args.size()) facts_file = args[++i];
    else if (args[i].rfind("--facts=", 0) == 0) facts_file = args[i].substr(8);
    else if (args[i] == "--no-facts") keep_facts = false;
    else if (args[i] == "--portfolios" && i + 1 < args.size()) portfolios_file = args[++i];
    else if (args[i].rfind("--portfolios=", 0) == 0) portfolios_file = args[i].substr(13);
    else if (args[i] == "--no-portfolios") keep_portfolios = false;
    else if (args[i] == "--summaries" && i + 1 < args.size()) summaries_directory = args[++i];
    else if (args[i].rfind("--summaries=", 0) == 0) summaries_directory = args[i].substr(12);
    else if (args[i] == "--no-summaries") keep_summaries = false;
    else if (args[i] == "--market-server" && i + 1 < args.size()) market_server_url = args[++i];
    else if (args[i].rfind("--market-server=", 0) == 0) market_server_url = args[i].substr(16);
    else if (args[i] == "--lists" && i + 1 < args.size()) list_directory = args[++i];
    else if (args[i].rfind("--lists=", 0) == 0) list_directory = args[i].substr(8);
    else {
      return fail(
          2,
          std::string("usage: ") + argv[0] +
              " [--ui auto|terminal|window|vulkan|line|headless] [--theme original|dark|light] "
              "[--source " +
              sources::kSourceNames +
              "] [--facts FILE | --no-facts] [--portfolios FILE | --no-portfolios] [--summaries DIR | --no-summaries] [--lists DIR] [--market MIC|NAME]... [--market-server URL]\n"
              "  --ui auto tries vulkan (a window on a GPU, in builds with it), window, terminal; dumb reads commands line by line (pipes, teleprinters), line edits them on a terminal, headless has no input");
    }
  }
  // One source, for now: the instrument lists are the yahoo source's own; it reads them when it loads.
  std::vector<std::string> source_names = source_name.empty() ? sources::defaultNames() : sources::splitNames(source_name);
  if (market_server_url.empty())
    if (const char * env = std::getenv("STOCKS_MARKET_SERVER"); env && *env) market_server_url = env;
  if (market_server_url.empty()) market_server_url = MarketServerSource::kDefaultUrl;
  // --source takes one name or several, separated by commas ("nordnet,funds:NAME"): they run at once, each on a thread of its own.
  sources::Environment environment;
  environment.mode = sources::Mode::App;
  environment.lists = ListSpec{list_directory, market_names};
  environment.market_server_url = market_server_url;
  std::vector<std::unique_ptr<Source>> sources;
  if (std::string why; !sources::makeSources(source_names, environment, sources, why)) return fail(2, "stocks: " + why);

  // The way from the threads of the store, the loaders and the sources to the UI thread. What the fact files say before the display is up waits
  // for it; what is said after it is closed is dropped, since the threads outlive it.
  struct Ui {
    std::mutex mutex;
    cellui::ThreadInbox * inbox = nullptr;
    ChangeThrottle * throttle = nullptr;
    bool closed = false;
    std::vector<std::string> early;
    void say(std::string text) {
      std::lock_guard lock(mutex);
      if (inbox) inbox->post(SourceMessage{std::move(text)});
      else if (!closed) early.push_back(std::move(text));
    }
    void changed() {
      std::lock_guard lock(mutex);
      if (throttle) throttle->changed();
    }
    void iconsLoaded() {
      std::lock_guard lock(mutex);
      if (inbox) inbox->post(IconsLoaded{});
    }
    void open(cellui::ThreadInbox & to, ChangeThrottle & through) {
      std::lock_guard lock(mutex);
      inbox = &to;
      throttle = &through;
      for (std::string & text : early) inbox->post(SourceMessage{std::move(text)});
      early.clear();
    }
    void close() {
      std::lock_guard lock(mutex);
      inbox = nullptr;
      throttle = nullptr;
      closed = true;
    }
  };
  auto ui = std::make_shared<Ui>();
  StoreOptions store_options;
  // The adapters give the ISINs of what their source gives none for (source/KnownIsins.h): an instrument that comes with none is not kept, and says so.
  store_options.invent_isins = false;
  // What the store refuses (a MIC that two markets would have) is said once, on the status line.
  store_options.changed = [ui] { ui->changed(); };
  // The screen is up at once: the facts, the edges and their prices are read on a thread of the store's own, the portfolios' first.
  store_options.restore = StoreOptions::Restore::InBackground;
  store_options.notice = [ui](const std::string & text) { ui->say("facts: " + text); };
  const std::filesystem::path facts_path = !keep_facts ? std::filesystem::path{} : facts_file.empty() ? defaultFactsFile() : std::filesystem::path(facts_file);
  const std::filesystem::path portfolios_path =
      !keep_portfolios ? std::filesystem::path{} : portfolios_file.empty() ? defaultPortfoliosFile() : std::filesystem::path(portfolios_file);
  if (!facts_path.empty() && !portfolios_path.empty()) {
    std::error_code facts_error, portfolios_error, equivalent_error;
    const auto canonical = [](const std::filesystem::path & path, std::error_code & error_code) {
      const auto absolute = std::filesystem::absolute(path, error_code);
      return error_code ? absolute : std::filesystem::weakly_canonical(absolute, error_code);
    };
    const auto facts_canonical = canonical(facts_path, facts_error);
    const auto portfolios_canonical = canonical(portfolios_path, portfolios_error);
    if ((!facts_error && !portfolios_error && facts_canonical == portfolios_canonical) ||
        std::filesystem::equivalent(facts_path, portfolios_path, equivalent_error))
      return fail(2, "stocks: --facts and --portfolios must use different files");
  }
  if (!facts_path.empty())
    store_options.facts = openSqliteFactStore(facts_path, [ui](const std::string & text) { ui->say("facts: " + text); });
  if (!portfolios_path.empty())
    store_options.portfolios = openSqlitePortfolioStore(portfolios_path, [ui](const std::string & text) { ui->say("portfolios: " + text); });
  // The summaries of the edges (the quote and the queues behind the sparklines), a file for each dataset in a directory of their own.
  std::shared_ptr<load::RecordStore> asked;  // what the history loader has asked for, kept beside the summaries it is read against
  if (keep_summaries) {
    const std::filesystem::path directory = summaries_directory.empty() ? defaultSummariesDirectory() : std::filesystem::path(summaries_directory);
    if (!directory.empty()) asked = load::openSqliteRecordStore(directory.parent_path() / "asked.sqlite", [ui](const std::string & text) { ui->say(text); });
    if (!directory.empty()) store_options.summaries = openSqliteSummaries(directory, [ui](const std::string & text) { ui->say("summaries: " + text); });
  }
  std::shared_ptr<Store> store = makeMemoryStore(std::move(store_options));
  // The loader and the sources run on threads of their own and tell the UI thread what happened.
  auto icons = std::make_shared<IconLoader>(makeHttp(), IconLoader::Options{.cache_dir = defaultIconCacheDir()}, [ui] { ui->iconsLoaded(); });
  HistoryLoader::Options history_options;
  history_options.record = asked;
  auto history = std::make_shared<HistoryLoader>(
      store, makeHttp(), history_options, [ui] { ui->changed(); }, [ui](std::string text) { ui->say(std::move(text)); });
  // A source that has the history of what it found, but not with the rest, hands the loader what loads it when it is wanted. This is
  // before any source has run: each source is asked for it once, here.
  for (const auto & s : sources) history->addProvider(s->historyProvider());
  // The stream of the source that pushes (Nordnet's lists), kept by the loader; its connections end before the loader goes (declared after it).
  auto stream = sources::followStream(*history, sources, *store, [ui](const std::string & text) { ui->say(text); }, [ui] { ui->changed(); });
  std::optional<SourceRunner> runner;  // started once the browser hears it, and stopped after the display is closed
  int status = 0;
  {
    cellui::ThreadInbox inbox(app->backend().eventLoop(), app->widgets());
    // Every thread that changes the store says so here: the display is told at once and then at most every 250 ms, with the last change of a burst told after it
    // (a stream's flushes, the end of a poll, a batch of history are one wake-up of the UI thread each interval and not many). After the inbox, so gone before it.
    ChangeThrottle store_throttle(std::chrono::milliseconds(250), [&inbox] { inbox.post(StoreChanged{}); });
    ui->open(inbox, store_throttle);
    // Declared after the inbox, so gone before it: nothing says anything to a display that is gone.
    struct CloseUi {
      Ui & ui;
      ~CloseUi() { ui.close(); }
    } close_ui{*ui};
    Browser browser(*app, store, icons, history);
    if (stream) browser.setExtraChannels([&stream](const std::vector<EdgeKey> & edges) { return stream->extraChannelsFor(edges); });
    runner.emplace(store, std::move(sources), [ui] { ui->changed(); }, [ui](std::string text) { ui->say(std::move(text)); });
    browser.setSourceStatus([&runner] { return runner->status(); });
    status = app->run();
  }
  // The display goes first: stopping the threads waits on the requests in progress, and a screen or window that stays up meanwhile looks
  // as if the key had not been heard.
  app.reset();
  // All are told before any is joined, so the waits overlap.
  runner->requestStop();
  history->requestStop();
  icons->requestStop();
  runner.reset();
  stream.reset();
  store->flush();  // what the sources last said is on disk before the program ends
  return status;
}
