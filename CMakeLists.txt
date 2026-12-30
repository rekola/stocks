cmake_minimum_required(VERSION 3.20)
project(stocks LANGUAGES C CXX)

# A plain `cmake -B build` would otherwise pass no -O flag at all, to stocks or to anything it fetches.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Choose the type of build." FORCE)
  set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS "Debug" "Release" "MinSizeRel" "RelWithDebInfo")
endif()

# Compile through ccache where it is installed; -DCMAKE_CXX_COMPILER_LAUNCHER= turns it off.
find_program(CCACHE_PROGRAM ccache)
if(CCACHE_PROGRAM)
  foreach(lang C CXX)
    if(NOT DEFINED CMAKE_${lang}_COMPILER_LAUNCHER)
      set(CMAKE_${lang}_COMPILER_LAUNCHER ${CCACHE_PROGRAM})
    endif()
  endforeach()
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# cellui is not pinned: the two are developed together, so this follows its
# main branch (re-run cmake to update). To work against a local checkout:
#   cmake -B build -DFETCHCONTENT_SOURCE_DIR_CELLUI=/path/to/cellui
# The window needs GTK 4.10 or later where there is one (Linux); without it
# stocks is terminal only, and `--ui window` says so.
if(NOT WIN32 AND NOT APPLE AND NOT DEFINED CELLUI_ENABLE_GTK)
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(STOCKS_GTK4 QUIET gtk4>=4.10)
  endif()
  if(STOCKS_GTK4_FOUND)
    set(CELLUI_ENABLE_GTK ON)
  endif()
endif()

# The Vulkan window (--ui vulkan) is optional, Linux only: the system's SDL3 (libsdl3-dev, Ubuntu 25.04 and later),
# never built from source, and a Vulkan device at run time. On where SDL3 is found, as GTK is.
set(STOCKS_ENABLE_VULKAN_DEFAULT OFF)
if(NOT WIN32 AND NOT APPLE)
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(STOCKS_SDL3 QUIET sdl3)
  endif()
  if(STOCKS_SDL3_FOUND)
    set(STOCKS_ENABLE_VULKAN_DEFAULT ON)
  endif()
endif()
option(STOCKS_ENABLE_VULKAN "Build the Vulkan window UI (--ui vulkan, Linux)" ${STOCKS_ENABLE_VULKAN_DEFAULT})
if(STOCKS_ENABLE_VULKAN AND NOT STOCKS_SDL3_FOUND)
  message(FATAL_ERROR "STOCKS_ENABLE_VULKAN requested but SDL3 was not found (install libsdl3-dev)")
endif()
if(NOT STOCKS_ENABLE_VULKAN)
  message(STATUS "Vulkan window: not built (SDL3 not enabled or not found; --ui vulkan has no window)")
endif()
# A forced cache entry: cellui's own set(... CACHE) would drop a plain variable and let AUTO take over.
if(STOCKS_ENABLE_VULKAN)
  set(CELLUI_ENABLE_SDL ON CACHE STRING "" FORCE)
else()
  set(CELLUI_ENABLE_SDL OFF CACHE STRING "" FORCE)
endif()

# The dependencies' own CMake warnings (a policy version too old for CMake, a Find module's name) are theirs to fix, not ours.
set(CMAKE_SUPPRESS_DEVELOPER_WARNINGS ON CACHE BOOL "" FORCE)
set(CMAKE_WARN_DEPRECATED OFF CACHE BOOL "" FORCE)

include(FetchContent)
FetchContent_Declare(cellui
  GIT_REPOSITORY https://github.com/rekola/cellui
  GIT_TAG main)
FetchContent_MakeAvailable(cellui)

# immer: persistent (structure-sharing) vectors and maps, header-only, Boost licence. The store is an immutable value
# built from them. Pinned: a new release is a deliberate bump.
set(immer_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(immer_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(immer_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(immer_BUILD_EXTRAS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(immer
  GIT_REPOSITORY https://github.com/arximboldi/immer
  GIT_TAG v0.8.1)
FetchContent_MakeAvailable(immer)

# httpclient: one HTTP interface over WinHTTP and libcurl (Linux, macOS: libcurl; Windows: WinHTTP). It folds host
# names with utf8proc, the installed one or a fetched copy, as cellui does. Pinned.
FetchContent_Declare(httpclient
  GIT_REPOSITORY https://github.com/rekola/httpclient
  GIT_TAG 0a6e6a3fd26059b69413f640bc36c27f6dd63f17)
FetchContent_MakeAvailable(httpclient)

# nlohmann/json: reads the providers' answers. Header-only; pinned.
set(JSON_BuildTests OFF CACHE BOOL "" FORCE)
set(JSON_Install OFF CACHE BOOL "" FORCE)
FetchContent_Declare(json
  GIT_REPOSITORY https://github.com/nlohmann/json
  GIT_TAG v3.11.3)
FetchContent_MakeAvailable(json)

# pugixml: reads the Bank of Finland's XML report. Small, one source file, MIT licence (THIRD_PARTY_LICENSES.md); pinned.
set(PUGIXML_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(PUGIXML_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(pugixml
  GIT_REPOSITORY https://github.com/zeux/pugixml
  GIT_TAG v1.14)
FetchContent_MakeAvailable(pugixml)

# SQLiteCpp: RAII C++ wrapper over SQLite (MIT), built with its bundled SQLite amalgamation (public domain) so no system
# library is needed on any platform. Keeps the node attributes between runs (src/model/SqliteFactStore.cpp, the one
# place that names it). Pinned to 3.4.0 (21 September 2026); a new release is a deliberate bump.
set(SQLITECPP_INTERNAL_SQLITE ON CACHE BOOL "" FORCE)
set(SQLITECPP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(SQLITECPP_RUN_CPPLINT OFF CACHE BOOL "" FORCE)
set(SQLITECPP_RUN_CPPCHECK OFF CACHE BOOL "" FORCE)
set(SQLITECPP_INSTALL OFF CACHE BOOL "" FORCE)
set(SQLITECPP_INCLUDE_SCRIPT OFF CACHE BOOL "" FORCE)
set(SQLITE_OMIT_LOAD_EXTENSION ON CACHE BOOL "" FORCE)
FetchContent_Declare(SQLiteCpp
  GIT_REPOSITORY https://github.com/SRombauts/SQLiteCpp
  GIT_TAG df0a28ca9733f687ab7ce77f070c0df84368a45e)  # 3.4.0
FetchContent_MakeAvailable(SQLiteCpp)

# The data model: plain values and the Store they live in. Knows nothing of the screen.
add_library(stocks_model STATIC src/model/MemoryStore.cpp src/model/Isin.cpp src/model/Period.cpp src/model/RegimeGrid.cpp src/model/ChartAxis.cpp src/model/Group.cpp src/model/NodeKey.cpp src/model/LegacyNodeKey.cpp
  src/model/FactWriter.cpp src/model/SqliteFactStore.cpp src/model/SummaryRecords.cpp src/model/SummaryWriter.cpp src/model/BarWriter.cpp src/model/SqliteSummaryStore.cpp src/model/SqliteBarStore.cpp src/load/Planner.cpp src/load/Watched.cpp src/load/Record.cpp src/load/SqliteRecordStore.cpp src/portfolio/Portfolio.cpp src/portfolio/Transaction.cpp)
target_include_directories(stocks_model PUBLIC src)
target_compile_features(stocks_model PUBLIC cxx_std_20)
find_package(Threads REQUIRED)
target_link_libraries(stocks_model PUBLIC immer Threads::Threads)
# Private: no header names SQLiteCpp.
target_link_libraries(stocks_model PRIVATE SQLiteCpp nlohmann_json::nlohmann_json)

# The browser: the screen, its commands and the rows it shows, as a library so the tests can drive it.
# The blocking GET and POST over httpclient, apart from the browser so that the market-data programs need no window toolkit.
add_library(stocks_http STATIC src/source/Http.cpp)
target_include_directories(stocks_http PUBLIC src)
target_link_libraries(stocks_http PUBLIC httpclient::httpclient)

# The client of the market-data server (src/source/MarketServer*): its sources and its history provider, apart from the browser so that the server's
# own tests can load from a server they run.
add_library(stocks_market_client STATIC src/source/MarketServerSource.cpp src/source/MarketServerHistory.cpp)
target_compile_features(stocks_market_client PUBLIC cxx_std_20)
target_include_directories(stocks_market_client PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(stocks_market_client PUBLIC stocks_model stocks_nodes stocks_http PRIVATE nlohmann_json::nlohmann_json)

# How the sources make the nodes of the store (the currency, the instrument by its ISIN, the unit a price is in, the markets by their MIC) and where
# the data directory is: apart from the browser, so that the market-data server makes its instruments in exactly the same way as the application.
add_library(stocks_nodes STATIC src/source/InstrumentLists.cpp src/source/KnownMarkets.cpp src/source/DataDirectory.cpp)
target_include_directories(stocks_nodes PUBLIC src)
target_link_libraries(stocks_nodes PUBLIC cellui stocks_model)  # cellui: its number parsing, which never reads the locale
target_compile_definitions(stocks_nodes PUBLIC STOCKS_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")

# The sources (the adapters of the providers, what runs them and what loads their history) and the one list that names them (src/Sources.h): apart from the
# browser, so that the market-data server runs the very same adapters as the application. cellui is only its number parsing.
add_library(stocks_sources STATIC src/Sources.cpp src/history/HistoryLoader.cpp src/load/Coordinator.cpp src/load/Schedule.cpp src/load/Stream.cpp src/source/NordnetHistory.cpp src/source/YahooSource.cpp src/source/YahooHistory.cpp src/source/YahooChart.cpp src/source/YahooSession.cpp src/source/YahooBars.cpp src/source/NordnetSource.cpp src/source/NordnetPrice.cpp src/source/NordnetBooks.cpp src/source/NordnetStream.cpp src/source/Sse.cpp src/source/SourceRunner.cpp src/source/DatasetCodes.cpp
  src/source/FundRows.cpp src/source/FundSource.cpp src/source/NordnetDetails.cpp src/source/Countries.cpp src/source/NordnetNews.cpp src/source/SuomenPankkiSource.cpp src/source/EcbSource.cpp src/source/PhysicalSource.cpp src/source/GoldApiSource.cpp src/source/GoldPriceSource.cpp src/source/GoldPriceHistory.cpp src/source/SeriesReader.cpp src/source/SchemaFile.cpp src/source/MetalSource.cpp src/source/SifterSource.cpp)
target_include_directories(stocks_sources PUBLIC src)
target_link_libraries(stocks_sources PUBLIC cellui stocks_model stocks_nodes stocks_http stocks_market_client httpclient::httpclient nlohmann_json::nlohmann_json pugixml::pugixml)

add_library(stocks_lib STATIC src/SourceStatus.cpp src/Browser.cpp src/BrowserPortfolio.cpp src/CommandArguments.cpp src/InstrumentLookup.cpp src/Operations.cpp src/Reports.cpp src/TextCommands.cpp src/Positions.cpp src/News.cpp src/AttributeView.cpp src/TransactionsView.cpp src/Quotes.cpp src/Cards.cpp src/PresetList.cpp src/ChartData.cpp src/Top.cpp src/TopPage.cpp src/PricePopup.cpp src/icons/IconLoader.cpp)
target_include_directories(stocks_lib PUBLIC src)
target_link_libraries(stocks_lib PUBLIC stocks_sources cellui stocks_model stocks_nodes stocks_http stocks_market_client httpclient::httpclient nlohmann_json::nlohmann_json pugixml::pugixml)
target_compile_definitions(stocks_lib PUBLIC STOCKS_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
  STOCKS_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")

add_executable(stocks src/main.cpp)

# The data the program ships with (data/lists, data/funds): a copy beside the program in the build directory, and in share/stocks when installed
# (the program is found by its own path, so either place works wherever it is run from).
# The old copy goes first: a file that has left data/ (an old list) must not stay beside the program, where every *.csv of data/lists is read.
add_custom_target(stocks_data ALL COMMAND ${CMAKE_COMMAND} -E remove_directory $<TARGET_FILE_DIR:stocks>/data
                  COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/data $<TARGET_FILE_DIR:stocks>/data
                  COMMENT "Copying data beside the program")
add_dependencies(stocks stocks_data)
include(GNUInstallDirs)
install(TARGETS stocks RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY data/ DESTINATION ${CMAKE_INSTALL_DATADIR}/stocks)
target_link_libraries(stocks PRIVATE stocks_lib)

# What a period costs on tens of thousands of rows (run it in a Release build; see the file).
add_executable(stocks_frame_bench tools/FrameBench.cpp)
target_link_libraries(stocks_frame_bench PRIVATE stocks_lib)
add_executable(stocks_period_bench tools/PeriodBench.cpp)
target_link_libraries(stocks_period_bench PRIVATE stocks_lib)
# What start-up costs on a million facts and thirty thousand edges (run it in a Release build; see the file).
add_executable(stocks_restore_bench tools/RestoreBench.cpp)
target_link_libraries(stocks_restore_bench PRIVATE stocks_model)

enable_testing()
# The program starts, reads its command line through cellui and says what is wrong with it.
add_test(NAME stocks_rejects_an_unknown_ui COMMAND stocks --ui nonesuch)
set_tests_properties(stocks_rejects_an_unknown_ui PROPERTIES PASS_REGULAR_EXPRESSION "unknown --ui")
add_test(NAME stocks_rejects_shared_database_path COMMAND stocks --ui headless
  --facts "${CMAKE_CURRENT_BINARY_DIR}/shared.sqlite" --portfolios "${CMAKE_CURRENT_BINARY_DIR}/./shared.sqlite")
set_tests_properties(stocks_rejects_shared_database_path PROPERTIES PASS_REGULAR_EXPRESSION "must use different files" TIMEOUT 5)

# The benchmarks are built with everything else (above), and run here at a tiny size, so that a change to the store's interface
# breaks a test and not a benchmark nobody runs. Their numbers mean nothing at this size; a crash or a missing line fails.
add_test(NAME stocks_period_bench_smoke COMMAND stocks_period_bench 30)
set_tests_properties(stocks_period_bench_smoke PROPERTIES PASS_REGULAR_EXPRESSION "30 rows, 60 daily bars each.*build.*reference.*year +period" TIMEOUT 60)
add_test(NAME stocks_period_bench_full_smoke COMMAND stocks_period_bench 30 full)
set_tests_properties(stocks_period_bench_full_smoke PROPERTIES PASS_REGULAR_EXPRESSION "30 rows, 60 daily \\+ 100 5m.*year +period" TIMEOUT 60)
add_test(NAME stocks_frame_bench_smoke COMMAND stocks_frame_bench 30)
set_tests_properties(stocks_frame_bench_smoke PROPERTIES PASS_REGULAR_EXPRESSION "PageDown.*present again.*store change" TIMEOUT 60)

# The one-off script that moves a portfolio file's transactions from one ISIN to another (tools/rekey_isin.py).
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
  add_test(NAME stocks_rekey_isin COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/tools/rekey_isin.py --selftest)
  set_tests_properties(stocks_rekey_isin PROPERTIES PASS_REGULAR_EXPRESSION "rekey_isin: ok")
  # No text-to-float conversion that consults the locale (strtod, atof, scanf %f ...): use std::from_chars.
  add_test(NAME stocks_no_locale_numbers COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/tools/check_no_locale_numbers.py)
  # The commands on the platforms with no screen (dumb through a pipe and a pty, line, a terminal that cannot be addressed, headless).
  if(UNIX)
    add_test(NAME stocks_commands_without_screen COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/tools/verify_commands_without_screen.py $<TARGET_FILE:stocks>)
    set_tests_properties(stocks_commands_without_screen PROPERTIES PASS_REGULAR_EXPRESSION "verify_commands_without_screen: ok" TIMEOUT 300)
  endif()
endif()

# The browser on cellui's test display (no terminal or window): keys in, what it shows out.
add_executable(stocks_tests tests/test_main.cpp tests/Synthetic.cpp tests/BrowserTests.cpp tests/ModelTests.cpp tests/SourceTests.cpp tests/YahooTests.cpp tests/YahooBarsTests.cpp tests/RegimeGridTests.cpp tests/InstrumentListsTests.cpp tests/NordnetTests.cpp tests/HistoryTests.cpp tests/NordnetHistoryTests.cpp tests/DatesTests.cpp tests/IconTests.cpp tests/FundTests.cpp tests/DataDirectoryTests.cpp tests/FactTests.cpp tests/NodeKeyTests.cpp tests/NordnetDetailsTests.cpp tests/NordnetNewsTests.cpp tests/SuomenPankkiTests.cpp tests/EcbTests.cpp tests/PortfolioTests.cpp tests/PortfolioFileTests.cpp tests/PhysicalTests.cpp tests/KnownIsinsTests.cpp tests/GoldApiTests.cpp tests/GoldPriceTests.cpp tests/SeriesReaderTests.cpp tests/MetalTests.cpp tests/SifterTests.cpp tests/SummaryTests.cpp tests/SummaryStoreTests.cpp tests/BarStoreTests.cpp tests/GroupTests.cpp tests/MarketServerTests.cpp tests/LoadPlannerTests.cpp tests/LoadCoordinatorTests.cpp tests/LoadScheduleTests.cpp tests/LoadStreamTests.cpp tests/SseTests.cpp tests/NordnetStreamTests.cpp tests/ChangeThrottleTests.cpp tests/DownloadMeterTests.cpp tests/TopTests.cpp tests/ChartDataTests.cpp tests/SourceStatusTests.cpp tests/TextCommandsTests.cpp)
target_link_libraries(stocks_tests PRIVATE stocks_lib SQLiteCpp)  # the tests of the file make an old one with it
add_test(NAME stocks_tests COMMAND stocks_tests)
set_tests_properties(stocks_tests PROPERTIES TIMEOUT 180)  # 45 to 60 s on the macOS runner: 60 timed out once

# The market-data server and its ingest (server/, plans/server.md): off unless asked for, so that building the application fetches and
# compiles none of the server's libraries (cpp-httplib, miniz, zlib, libmariadb). Not built on Windows.
option(STOCKS_BUILD_SERVER "Build market-server and market-ingest, and their tests" OFF)
if(STOCKS_BUILD_SERVER)
  if(WIN32)
    message(FATAL_ERROR "STOCKS_BUILD_SERVER: the market-data server is not built on Windows")
  endif()
  add_subdirectory(server)
endif()

# Warnings are errors for our own code (as in synth). They are set on our targets only, never in CMAKE_CXX_FLAGS: that would
# reach the dependencies (cellui, immer, pugixml, SQLiteCpp, ...), which are built with the flags they come with.
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  set(STOCKS_WARNING_FLAGS -Wall -Werror=return-type -Werror=parentheses -Werror=switch -Werror=address -Werror=cast-qual
    -Werror=non-virtual-dtor -Werror=sign-conversion -Werror=sign-compare -Werror=sign-promo -Werror=redundant-decls -Werror=shadow
    -Werror=missing-declarations -Werror=unused-variable -Werror=unused-but-set-variable -Werror=unused-function
    -Werror=range-loop-construct -Werror=format -Wformat=2)
  if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    list(APPEND STOCKS_WARNING_FLAGS -Werror=logical-op -Werror=duplicated-cond -Werror=duplicated-branches)
  endif()
  # Their headers are SYSTEM includes, so templates instantiated from them are not held to our flags (as synth does for third_party/).
  foreach(dep immer nlohmann_json pugixml SQLiteCpp httpclient)
    foreach(name ${dep} ${dep}::${dep})
      if(TARGET ${name})
        get_target_property(aliased ${name} ALIASED_TARGET)
        if(aliased)
          set(real ${aliased})
        else()
          set(real ${name})
        endif()
        get_target_property(dirs ${real} INTERFACE_INCLUDE_DIRECTORIES)
        if(dirs)
          set_property(TARGET ${real} APPEND PROPERTY INTERFACE_SYSTEM_INCLUDE_DIRECTORIES ${dirs})
        endif()
      endif()
    endforeach()
  endforeach()
  foreach(t stocks_model stocks_market_client stocks_sources stocks_lib stocks stocks_frame_bench stocks_period_bench stocks_restore_bench stocks_tests)
    if(TARGET ${t})
      target_compile_options(${t} PRIVATE ${STOCKS_WARNING_FLAGS})
    endif()
  endforeach()
endif()
