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

  // What the sources said of the nodes is read from the file before they run. What goes wrong with the file is a message on
  // the status line once the display is up.
  struct FactMessages {
    std::mutex mutex;
    std::vector<std::string> early;         // said before the display is up
    std::function<void(std::string)> post;  // once it is: to the status line, from any thread
    void say(std::string text) {
      std::lock_guard lock(mutex);
      if (post) post(std::move(text));
      else early.push_back(std::move(text));
    }
  };
  auto fact_messages = std::make_shared<FactMessages>();
  // What the store's own thread says when it has read queues into the store (a trace to draw): to the UI thread, once there is one.
  struct Changed {
    std::mutex mutex;
    std::function<void()> post;
    void say() {
      std::lock_guard lock(mutex);
      if (post) post();
    }
  };
  auto store_changed = std::make_shared<Changed>();
  StoreOptions store_options;
  // The adapters give the ISINs of what their source gives none for (source/KnownIsins.h): an instrument that comes with none is not kept, and says so.
  store_options.invent_isins = false;
  // What the store refuses (a MIC that two markets would have) is said once, on the status line.
  store_options.changed = [store_changed] { store_changed->say(); };
  // The screen is up at once: the facts, the edges and their prices are read on a thread of the store's own, the portfolios' first.
  store_options.restore = StoreOptions::Restore::InBackground;
  store_options.notice = [fact_messages](const std::string & text) { fact_messages->say("facts: " + text); };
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
    store_options.facts = openSqliteFactStore(facts_path, [fact_messages](const std::string & text) { fact_messages->say("facts: " + text); });
  if (!portfolios_path.empty())
    store_options.portfolios = openSqlitePortfolioStore(portfolios_path, [fact_messages](const std::string & text) { fact_messages->say("portfolios: " + text); });
  // The summaries of the edges (the quote and the queues behind the sparklines), a file for each dataset in a directory of their own.
  std::shared_ptr<load::RecordStore> asked;  // what the history loader has asked for, kept beside the summaries it is read against
  if (keep_summaries) {
    const std::filesystem::path directory = summaries_directory.empty() ? defaultSummariesDirectory() : std::filesystem::path(summaries_directory);
    if (!directory.empty()) asked = load::openSqliteRecordStore(directory.parent_path() / "asked.sqlite", [fact_messages](const std::string & text) { fact_messages->say(text); });
    if (!directory.empty()) store_options.summaries = openSqliteSummaries(directory, [fact_messages](const std::string & text) { fact_messages->say("summaries: " + text); });
  }
  std::shared_ptr<Store> store = makeMemoryStore(std::move(store_options));
  // The loader and the sources run on threads of their own and tell the UI thread what happened.
  cellui::ThreadInbox inbox(app->backend().eventLoop(), app->widgets());
  {
    std::lock_guard lock(fact_messages->mutex);
    fact_messages->post = [&inbox](std::string text) { inbox.post(SourceMessage{std::move(text)}); };
    for (std::string & text : fact_messages->early) fact_messages->post(std::move(text));
    fact_messages->early.clear();
  }
  // Every thread that changes the store says so here: the display is told at once and then at most every 250 ms, with the last change of a burst told after it
  // (a stream's flushes, the end of a poll, a batch of history are one wake-up of the UI thread each interval and not many). After the inbox, so gone before it.
  ChangeThrottle store_throttle(std::chrono::milliseconds(250), [&inbox] { inbox.post(StoreChanged{}); });
  {
    std::lock_guard lock(store_changed->mutex);
    store_changed->post = [&store_throttle] { store_throttle.changed(); };
  }
  // Declared after the inbox, so gone before it: nothing says anything to a display that is gone.
  struct StopPosting {
    FactMessages & messages;
    Changed & changed;
    ~StopPosting() {
      {
        std::lock_guard lock(messages.mutex);
        messages.post = nullptr;
      }
      std::lock_guard lock(changed.mutex);
      changed.post = nullptr;
    }
  } stop_posting{*fact_messages, *store_changed};
  auto icons = std::make_shared<IconLoader>(makeHttp(), IconLoader::Options{.cache_dir = defaultIconCacheDir()}, [&inbox] { inbox.post(IconsLoaded{}); });
  HistoryLoader::Options history_options;
  history_options.record = asked;
  auto history = std::make_shared<HistoryLoader>(
      store, makeHttp(), history_options, [&store_throttle] { store_throttle.changed(); },
      [&inbox](std::string text) { inbox.post(SourceMessage{std::move(text)}); });
  // A source that has the history of what it found, but not with the rest, hands the loader what loads it when it is wanted. This is
  // before any source has run: each source is asked for it once, here.
  for (const auto & s : sources) history->addProvider(s->historyProvider());
  // The stream of the source that pushes (Nordnet's lists), kept by the loader; its connections end before the loader goes (declared after it).
  const auto stream = sources::followStream(*history, sources, *store, [&inbox](const std::string & text) { inbox.post(SourceMessage{text}); },
                                         [&store_throttle] { store_throttle.changed(); });
  Browser browser(*app, store, icons, history);
  if (stream) browser.setExtraChannels([&stream](const std::vector<EdgeKey> & edges) { return stream->extraChannelsFor(edges); });
  SourceRunner runner(
      store, std::move(sources), [&store_throttle] { store_throttle.changed(); },
      [&inbox](std::string text) { inbox.post(SourceMessage{std::move(text)}); });
  browser.setSourceStatus([&runner] { return runner.status(); });
  const int status = app->run();
  store->flush();  // what the sources last said is on disk before the program ends
  return status;
}
