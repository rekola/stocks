# Market-data server

Two programs beside the desktop app: `market-server` runs the data sources itself (Nordnet, Yahoo, the central banks, the gold and
metal prices, the funds and the metals), keeps what they say in a database and serves it to the app over a read-only HTTP API, and
`market-ingest` loads offline datasets (now HistData.com's 1-minute quotes) into the same database. The design is in
[plans/server.md](../plans/server.md).

## Overview

`market-ingest` loads external datasets, and `market-server` serves what it holds to the desktop app over a read-only
HTTP API (JSON, no key; it listens on the loopback address unless the config says otherwise). Both run on the
application's own `Store`: the ingest creates its instruments with the same calls and helpers as the sources do
(`addInstrument`, `currencyNode`, `setListing`, `appendCandles`). The store's data goes to the model's stores, which
in the application are SQLite files and on a server MariaDB (a schema of its own; needs `libmariadb`,
`sudo apt install libmariadb-dev`). `database.type` is `sqlite` or `mariadb`.

    cp market.example.json market.json                             # database, sources, raw file cache, listen address
    build/market-ingest histdata eurusd usdjpy --level 5m          # offline datasets: with the server stopped (see below)
    build/market-server --config market.json                       # runs the sources; GET /health, /instruments, /summary[?edge=ID,..&dataset=CODE&resolution=R,..]

`market-ingest DATASET [CODE...|all] [--level 5m|1h|1d|1w|all] [--refresh] [--config FILE]` does everything for one
dataset in one run: it finds the instruments, makes the missing nodes, gets the files (from the raw cache where they
are), builds the bars and writes them. Run it again at any time: bars written again change nothing. The one dataset
now is `histdata` (HistData.com's free 1-minute bid quotes, one file per request with a pause of two seconds); a pair
with no data this year is left out. `--refresh` asks again for the months of the current year and for the list of
pairs.

**Bars.** These are the bars the application's periods are drawn from, each ending at the instrument's last bar (this
data lags by weeks), keyed by slot number in UTC (`server/market/Bars.h`):

| period | bars |
|---|---|
| day | 5-minute |
| week | hourly |
| month, quarter | daily |
| year, 3 years, 10 years | weekly |

How much of each the summaries keep is the model's (`defaultKeep`: 1 day, 7 days, 365 days, 10 years). Every bar
written also goes to the model's `BarStore` (`StoreOptions::bars`), so a server holds more than the summaries: for
now the windows, later the whole history. The 1-minute data is not in the database: the downloaded zips are kept as
they came in `cache_dir`, which is the only copy, and nothing deletes from it.

The tests are `market_tests`; see [Tests](guide.md#tests) in the user guide.

## What the server runs

`market-server` is the application's sources without the screen. It builds the same adapters the app does, from the one list of them
(`src/Sources.{h,cpp}`: the app's `--source` and the server's `"sources"` are the same names), writes what they say into its own
`Store`, which is kept in its database (facts, summaries and bars, as above), and answers the API from that live `Store`: what a source
says is served at once, with no restart.

    nordnet yahoo spfb ecb goldprice gold-api physical sifter funds:NAME... metals:NAME...

The server's set is the default set (everything the application runs with no `--source`: the whole of Nordnet's lists, Yahoo's, the Bank of
Finland's and the ECB's rates, the gold and metal prices, and the funds and the metals by schema, one for each file of `data/funds` and
`data/metals`) without the sources that are not for a server: `market-server`, which is the application's client of this very program, and
`synthetic`, the made-up data of the tests. Each source is built for the program (`Mode::App` or `Mode::Server`) where it has something to
say: Nordnet's history is the recent windows of the application's periods in the app and **as far back as there is** on the server, which is
the server's job; the others are the same in both. On the server that is daily and weekly bars only: it asks Nordnet for no intraday history, and
the only intraday bars the server collects are those of the basket (below).

**Choosing them.** `"sources": ["nordnet", "yahoo", "funds:op"]` in `market.json` (absent: the server set; `[]`: none, the server only
serves what its database holds) and `--sources a,b,c` on the command line, which replaces the file's (`--sources ""` is none).

    build/market-server --config market.json --sources nordnet,ecb

At start a name that does not exist, two sources that write one dataset (two schema files that say one `dataset`), a name given twice, a
source that is not for the server and a source that supplies all data beside another are refused, as the application refuses them, and the
server does not start (exit code 2, the reason on stderr). So is `yahoo` where there is no data directory with its lists.

**Where the server finds its data.** The lists, the fund and metal schemas and the physical table are read from the data directories the
application finds (`findDataDirectory`, `src/source/DataDirectory.h`), the first of these that has the directory:

1. `data` in the **current directory** (a service's working directory too: keep an unrelated `data` out of it);
2. `data` beside the program (a build directory has a copy: the build puts it there);
3. `share/stocks` beside the program's own directory: a server installed in `/usr/local/bin` finds `/usr/local/share/stocks`;
4. the source tree the program was built from.

An installed server therefore needs the data copied once: `sudo install -d /usr/local/share/stocks && sudo cp -r data/. /usr/local/share/stocks/`
(the directories `lists`, `funds`, `metals`, `physical`, `regimes`). The server says at start which of `lists`, `funds`, `metals` and `regimes` it found, and where.

**What it says.** Each line on stderr is one line, with the time (UTC) in front, as `market-server:` lines are: what the store refused, what the
sources and the history loader say (a failing source, a refusal, a list left out), each sweep of the history, `sources started` and `stopped`.
Under systemd that is `journalctl -u market-server`.

**`/health`** is a JSON object and answers even while the server starts:

    {"status": "ok", "instruments": 14316, "restoring": false,
     "sources": [{"name": "nordnet", "datasets": ["NORDNET", "MORNINGSTAR"], "last_load": 1796425572, "error": null},
                 {"name": "ecb", "datasets": ["ECB"], "last_load": null, "error": "no answer"}],
     "basket": {"series": 140, "due": 0, "last_round": 1798061400, "error": null}}

`restoring` is true from the start until the database is read into memory (the facts, the summaries and the queues): `/instruments` and
`/summary` answer 503 with `{"error": ...}` meanwhile, and the sources have not started. `last_load` is the time (UTC seconds) the source's last
load that did not throw came back (null until there is one); `error` is what its last load threw (null when the last load did not: a source that
says "no answer" as a message instead of throwing shows no error here, but in the log). `instruments` is the number of edges with a quote.
`basket` is the collecting of the basket: how many series there are (an instrument at a resolution), how many are waiting to be asked for, when the last round that got an
answer ended (null until there is one) and what the last round could not do; `basket` is null while the server restores and where nothing is collected.

**Restoring, now or in the background.** The server restores its store in the background (`StoreOptions::Restore::InBackground`), and not
before it listens (`Now`). A million facts and thirty thousand edges take a while to read, and a service manager that finds nothing at the port
cannot tell a server that starts from one that is dead; `/health` says "restoring" at once. What the API must not do is answer from a half-restored
store (an instrument that is not read yet would look gone to a client), so it does not: until the facts, the summaries and every queue are in
memory, `/instruments` and `/summary` are a 503, and the sources and the history driver do not start. The first answer the API gives is the whole
database as it was.

**The history.** The application loads history for the rows on the screen. The server has no screen, so a driver
(`server/market/HistoryDriver.h`) says, sweep after sweep, that it wants everything: the whole history of every edge of the store, the ones whose
instrument has the largest `market-cap` fact first and then the rest. The load coordinator (`plans/load-coordinator.md`, goal `Everything`) plans it
a slice of 300 edges at a time and decides what is asked: an edge whose history is stored costs no request, one the provider has nothing of (a 404) is
not asked again, and the requests are made one at a time with the loader's pause (half a second) between them. What it asked and what the answers
were (its record: marks, empty spans) is kept in the database (`asked.sqlite` beside the SQLite files, three `load_*` tables in MariaDB), so a restart
does not ask again. After a sweep it waits five minutes (five seconds if the sources have found no edge yet) and starts another, for ever: an edge
that went stale is asked for again when its provider's lifetime says so. With Nordnet on the server (`Depth::Full`) a request is the whole history and
is made once for each edge, and the new day's bar is the daily discovery's.

**The basket.** Whichever sources run, `--sources ""` included, the server collects the bars of a fixed basket after every session of the US exchanges: 32
US-listed ETFs at 1 minute, 5 minutes, an hour and a day, and 6 currency pairs at 1 and 5 minutes (`data/regimes/basket.csv`). They are for the market regime view
(`plans/embeddings.md`), which is not built yet; they are collected now because Yahoo, where they come from, forgets 1-minute bars after 30 days and 5-minute bars
after 60 trading days. **A server that is off for longer than that has a gap that cannot be filled.** The bars go to the bar store alone, under the dataset
`BASKET`: no row of the application is made of them, and the API does not serve them.

The first round asks for everything Yahoo has, about 250 requests at one a second, some five minutes; after that it is about 140 requests a session, half an hour
after the close (16:30 in New York). A server that starts in the middle goes on from the last bars it has. Daily bars are adjusted for splits and dividends, so they are
got whole again at every start, every week and after a split or a dividend. No answer is tried again after ten minutes, a refusal after an hour. Each round is a line of the
log that begins with `basket:`. `market-ingest --basket-audit --config market.json` lists what there is of each instrument, and can be run beside the server.
`"collect_basket": false` in the `"server"` section turns the collecting off. An installed server needs `data/regimes` copied with the rest of the data; it says at start if it is not there.

**Stopping.** On SIGINT and SIGTERM the server stops the API, the collector of the basket, the history driver, the sources and the loader (a request in progress ends), makes
the stores write what they have (`store->flush()`) and exits with 0. What the sources last said is in the database then. A server that is killed
instead (SIGKILL, power) comes back with everything that was flushed before: the stores write on their own threads a moment after what a source says, a
batch in one transaction of SQLite or MariaDB, so a kill loses what was not written yet and leaves no half-written batch. (A test kills a server with SIGKILL after a
flush and starts another on its database.)

## What it needs

- **The network.** HTTPS to the providers of the sources it runs (api, search and chart hosts of Nordnet and Yahoo, the ECB, the Bank of
  Finland, goldprice.dev, api.gold-api.com, the funds' and the metal dealers' sites). The sources are polite (a pause between requests); the first
  full run of Nordnet is the long one (below). A provider that refuses (403, 429) stops its history for the rest of the run: restart the server
  to try it again.
- **Memory.** The API answers from the queues in memory (`server.queue_budget_mb` in the config, 2048 by default, is how much the queues may take; above
  it the ones not wanted for the longest are dropped from memory and are on the disk, and `/summary` leaves them out as "not loaded yet"). What a whole
  Nordnet run takes in all was not measured to its end: see below, and plan for several GB.
- **Disk.** The database: see the measurements below. The raw cache of the ingest is a separate directory.

**Measured** (one session, a container with 4 cores and 16 GB, SQLite, a build with no build type, `--sources nordnet` on the real Nordnet through the
session's proxy; the first full run was **not** completed, so the totals are extrapolations and are said to be):

- *Discovery:* 16,158 listings in about a minute from the start (14,316 edges after the store merged them), a database of 30 MB (the facts 15 MB,
  the summaries the rest), the process at 155 MB. A restart on that database had the 14,316 edges back in about 3 seconds (`restoring: true` for
  the first two).
- *History:* the loader makes a request every 1.4 s or so (its pause of half a second and the answer): **40 edges a minute**, the largest by market
  capitalisation first, 454 edges in 11 minutes. Those 454 are 1.58 million bars (980,000 daily and 600,000 weekly) and took the database from 30 MB
  to 193 MB: about **360 KB an edge, 100 bytes a bar**, and the process from 155 MB to 309 MB (0.34 MB an edge, still growing in a line when it was
  stopped).
- *Extrapolated, not measured:* 16,158 edges at 40 a minute is about **6.7 hours** for the history, and the same 360 KB an edge would be **5.8 GB** of
  database and 5.6 GB of memory, which is an upper bound: these were the largest companies, with the longest histories (ETFs, certificates and
  funds have far fewer bars). The other sources are small beside Nordnet: ECB, Bank of Finland, the metal and gold prices and the funds are some
  thousands of daily bars each.
- *Stopping:* SIGTERM while the history loaded: the server was gone in 1.7 seconds with its database flushed.

**Refused providers.** A provider that refuses (403, 429) is left alone for an hour (`loader.refusal_pause`, set by the server) and is asked again then;
the log says so when it stops. The bar store keeps bars with no open (a scalar series': rates, a fund's NAV): its open, high and low may be none (bars schema 2;
an older file starts over).


## The ingest is run with the server stopped

`market-ingest` is not a source of the server and it is not run beside it. The server reads its database when it starts and then keeps the store in
memory and writes it itself: it never reads the database again, so what another program writes in the meantime (the ingest's bars, summaries and facts) is
not served until the server is restarted, and two programs writing one database (SQLite's files take one writer at a time; the server writes a queue whole) is
not what either was made for. So the order is always: **stop the server, run the ingest, start the server.** The offline datasets
(`server/market/offline/`) stay offline: they are not added to the sources the server runs.

## In the app

Start the server (see [Setting up](#setting-up) for a machine of its own; on your own machine `build/market-server --config market.json` is
enough) and then the app with the `market-server` source:

    build/stocks --source market-server                              # the server on http://127.0.0.1:8080
    build/stocks --source market-server --market-server http://192.168.2.10:8080
    STOCKS_MARKET_SERVER=http://192.168.2.10:8080 build/stocks --source market-server

The option wins over the environment variable, and the environment variable over the default.

**The application needs no provider with the server.** The server runs the sources itself, so the app that uses it reaches nothing but the server (no Nordnet,
no Yahoo, no central bank, no metal dealer): it loads nothing on its own, and what it shows is what the server has loaded.

**The server supplies all data.** With `--source market-server` the server is the app's whole supply of market data: every
instrument and every bar comes from it, each under the dataset that produced it (HISTDATA today; the same symbol in two
datasets is two rows, and they are not combined). Nothing is fetched from Nordnet, Yahoo or any other provider, not even
for what the server has not got, and no source can run beside it: `--source nordnet,market-server` is refused with
"market-server supplies every dataset; it runs alone", and `--source market-server` replaces the default set (`spfb`,
`ecb`, `goldprice` and the others do not run). The rule is one function, `suppliesAllDataClash` (`src/source/DatasetCodes.cpp`),
so that a later mode in which the clients fetch for the server changes it and nothing else.

The rows come from `/instruments` when the app starts and every ten minutes (every half minute while the server cannot be
reached), and they show no price, change or trace until their bars are loaded: the rows on the screen first, then the ones
next to them, up to 50 edges in a request (`/summary?edge=ID,…&resolution=R`) and a request about every half a second.
Bars of a row that was loaded are asked for again after five minutes, when the row is on the screen. A row the server lists but has not
read from its disk yet is asked for again after five seconds, three times at most, and holds up no other row; a row the server has only
daily bars of is done after one request and shows its day from them; a part of an answer that cannot be read loses its row only,
and is said once; and an answer that is no summary at all (a proxy's page, a server starting) is asked for again later three times in a
row, then once a minute for as long as it lasts, never counted against a row, and the rows load when the server answers properly. Only
when the server gives no answer does the app stop asking for a minute. The list of instruments is read again within seconds when an
answer shows it is out of date (bars later than the list says, after an ingest), so that a queue the server has not loaded yet is waited
for and one it does not have is not. The prices are the
bars' closes and are as old as their last bar, which lags by weeks (see Bars above): the table has no column for the age of
a price, so look at the chart of a row, whose axis has the dates of its bars. If the server is down, the app says so once and
tries again; the rows already loaded stay.

**Not there yet with the server alone:** news and company details; realtime quotes (the server has only bars, so a price is a
bar's close and is never today's); a previous close as a provider gives it (the day's change is worked out from the daily
bars instead); the icons of instruments and the other facts a provider gives (a market's country, the number of shares); the
intraday bars of a dataset that has none; and a row that the server has no bars for yet is shown without a price.

## Setting up

For a machine of its own that serves the local network: Ubuntu 24.04 (or like it), its address 192.168.2.10, MariaDB on the same machine as the ingest and the
server, which is why the database user is `market`@`localhost` and nothing but the machine itself can reach the database. Change the address, the paths
and the password to yours. Commands with `sudo` are run by an administrator; the programs themselves run as a user of their own.

**1. Install what it needs and build the two programs.**

    sudo apt install build-essential cmake ninja-build pkg-config git libcurl4-openssl-dev libutf8proc-dev libcairo2-dev libfontconfig1-dev \
                     mariadb-server libmariadb-dev
    git clone https://github.com/rekola/stocks && cd stocks
    cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DSTOCKS_BUILD_SERVER=ON
    cmake --build build --target market-ingest market-server
    sudo install build/market-ingest build/market-server /usr/local/bin/
    sudo install -d /usr/local/share/stocks && sudo cp -r data/. /usr/local/share/stocks/     # the lists and schemas the sources read

Only the two programs are built (the window application is not needed on the server). `libmariadb-dev` is what makes `"type": "mariadb"` work; without
it the build has SQLite only and `"mariadb"` is refused with a message when a program starts.

**2. Make the database.** The programs make their own tables (and start them over if their schema version changes), so the user needs all rights on its
schema, and the server needs them as much as the ingest does: there is no read-only user yet.

    sudo systemctl enable --now mariadb
    sudo mariadb <<'SQL'
    CREATE DATABASE IF NOT EXISTS market CHARACTER SET utf8mb4;
    CREATE USER IF NOT EXISTS 'market'@'localhost' IDENTIFIED BY 'CHOOSE-A-LONG-PASSWORD';
    GRANT ALL PRIVILEGES ON market.* TO 'market'@'localhost';
    SQL

Leave MariaDB listening on the machine only (its default, `bind-address = 127.0.0.1`): the clients of the data talk to the server's HTTP API, never to the
database. Check the login: `mariadb -umarket -p market -e 'select 1'`.

**3. Make a user and the directories.** The raw cache holds the only copy of the 1-minute data, so give it a place that is backed up.

    sudo useradd --system --home-dir /var/lib/market --shell /usr/sbin/nologin market
    sudo install -d -o market -g market /var/lib/market /var/lib/market/histdata
    sudo install -d -o root -g market -m 750 /etc/market

**4. Write the settings.** `/etc/market/market.json` (the format is in `server/market/Config.h`):

    {
      "database": { "type": "mariadb", "host": "localhost", "user": "market", "name": "market" },
      "datasets": { "histdata": { "cache_dir": "/var/lib/market/histdata" } },
      "server":   { "listen": "192.168.2.10", "port": 8080, "queue_budget_mb": 3072 },
      "sources":  ["nordnet", "yahoo", "spfb", "ecb", "goldprice", "gold-api", "physical", "sifter", "funds:op", "funds:aktia", "funds:saastopankki", "metals:tavex", "metals:kar"]
    }

Leave `"sources"` out to run the whole server set (above); `[]` runs none.

The password is not in that file: the environment variable `MARKET_DB_PASSWORD` takes its place. Put it in a file only the service user and root can read:

    sudo install -o root -g market -m 640 /dev/null /etc/market/market.env
    echo 'MARKET_DB_PASSWORD=CHOOSE-A-LONG-PASSWORD' | sudo tee /etc/market/market.env >/dev/null
    sudo chgrp market /etc/market/market.json && sudo chmod 640 /etc/market/market.json

`listen` is the address the server binds: `192.168.2.10` serves the network that address is on and nothing else, `0.0.0.0` every interface of the machine,
`127.0.0.1` (the default) only the machine itself. **There is no authentication**: anyone who can reach the port can read everything the server has. Keep it
on the local network, and open the port to that network only:

    sudo ufw allow from 192.168.2.0/24 to any port 8080 proto tcp     # if ufw is the firewall, and the network is 192.168.2.0/24

**5. Load a first instrument, to see that it works.** The ingest and the server are run as the `market` user, with the password from the file:

    sudo -u market bash -c 'set -a; . /etc/market/market.env; market-ingest histdata eurusd --level 5m --config /etc/market/market.json'

It downloads one file (the latest month of EURUSD, two requests and a pause of two seconds), keeps the zip in `/var/lib/market/histdata`, makes the
instrument and its bars, and prints a line for each resolution (bars, first and last bar). The exit code is 0 only if nothing failed.

**6. Load everything, with the server not running.** `all` is every pair HistData lists that has data this year (61 of 66 at the time of writing), at every resolution:

    sudo -u market bash -c 'set -a; . /etc/market/market.env; market-ingest histdata all --config /etc/market/market.json'

The first run downloads about 1,400 files at two seconds a request and takes more than an hour, so run it where a closed terminal does not end it (`tmux`, or
`sudo systemd-run --uid=market --property=EnvironmentFile=/etc/market/market.env market-ingest histdata all --config /etc/market/market.json`, whose output is
in `journalctl`). It can be stopped and started again: what was downloaded is in the cache, and what was written is not written twice. A later run of the same command
makes no request for a file it has, and only asks again for the month that was not over when it was fetched (once it is over) and for the months of this year that
`--refresh` names.

The ingest is **not scheduled**: the history is loaded by hand, once (and again only if you want what HistData has published since), and the new data comes from
another source. Nothing in this guide starts it by itself.

**7. Start the server and look at it.** It runs the sources of the file (all of them, with no `"sources"`) and starts loading at once; `--sources a,b,c` picks others for one run.

    sudo -u market bash -c 'set -a; . /etc/market/market.env; market-server --config /etc/market/market.json'

and from another machine of the network:

    curl http://192.168.2.10:8080/health                       # {"instruments":61,"restoring":false,"sources":[...],"status":"ok"}
    curl http://192.168.2.10:8080/instruments
    curl 'http://192.168.2.10:8080/summary?edge=EUR/USD/XXXX/HISTDATA&resolution=1d'
    curl --compressed 'http://192.168.2.10:8080/summary?edge=EUR/USD/XXXX/HISTDATA,GBP/USD/XXXX/HISTDATA&resolution=1d,1w'

`--port` and `--listen` on the command line override the file. Anything but GET is refused (405), and there is no endpoint for raw bars.

**8. Keep the server running.** It is a service that runs for ever (the sources refresh, the history driver goes on): a unit for it,
`/etc/systemd/system/market-server.service`:

    [Unit]
    Description=Market data server (runs the sources, serves the API)
    After=network-online.target mariadb.service
    Wants=network-online.target

    [Service]
    User=market
    EnvironmentFile=/etc/market/market.env
    WorkingDirectory=/var/lib/market
    ExecStart=/usr/local/bin/market-server --config /etc/market/market.json
    # SIGTERM (the default) stops it cleanly: the API, the sources and the loader stop and the database is flushed. Give the flush time.
    KillSignal=SIGTERM
    TimeoutStopSec=120
    Restart=on-failure
    RestartSec=5
    # The server needs the network and its own directories only.
    NoNewPrivileges=true
    ProtectSystem=strict
    ProtectHome=true
    PrivateTmp=true
    ReadWritePaths=/var/lib/market

    [Install]
    WantedBy=multi-user.target

    sudo systemctl daemon-reload
    sudo systemctl enable --now market-server.service
    systemctl status market-server; journalctl -u market-server -f
    curl -s http://192.168.2.10:8080/health          # "restoring": false once it is up, and a "last_load" for each source as it loads

With a MariaDB on the machine nothing else is written outside `/var/lib/market`; with `"type": "sqlite"` the database directory (`"path"`) is under it too, and
the unit as it is will not write it elsewhere. A service that restarts (`Restart=on-failure`) reads its database again and starts the sources and the
history again from what it holds.

**The ingest and the server.** `market-ingest` is run with the server stopped, as in step 6: `sudo systemctl stop market-server`, the ingest, then
`sudo systemctl start market-server` (see "The ingest is run with the server stopped"). An ingest run that ends with an exit code other than 0 failed in something it says (a period it could not get, a write that was lost, no pair with data at all).

**9. Back it up.** The cache is the only copy of the 1-minute data and nothing deletes from it; the database can be made again from it (an ingest of
`all` then reads the cache and asks the site for little), but dump it anyway: `mariadb-dump market > market.sql`. If a new version of the program has another
schema, the stores start over on their own and the next ingest fills them again.

**If it does not work.** `cannot connect to localhost as market`: the user, the password in `market.env` or MariaDB itself. `cannot listen on 192.168.2.10:8080`:
the address is not this machine's, or the port is taken. A client on the network gets no answer: the firewall, or `listen` is `127.0.0.1`. `this build has no
"mariadb" database`: the programs were built without `libmariadb-dev`; build again. An ingest that ends with "every instrument came out inactive": the site did not
answer (or did not give a token), not a market that stopped; see the lines before it and try again later.
