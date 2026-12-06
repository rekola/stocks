# Quick start: market-data server and client

From nothing to a running `market-server` on one machine and the `stocks` app reading from it. Ubuntu 24.04 or like it; the server is at
`192.168.2.10` in the examples (use yours). Each step is explained in [market-server.md](market-server.md#setting-up).

## 1. Build and install the server

    sudo apt install build-essential cmake ninja-build pkg-config git libcurl4-openssl-dev libunistring-dev libcairo2-dev libfontconfig1-dev \
                     mariadb-server libmariadb-dev
    git clone https://github.com/rekola/stocks && cd stocks
    cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DSTOCKS_BUILD_SERVER=ON
    cmake --build build --target market-ingest market-server
    sudo install build/market-ingest build/market-server /usr/local/bin/
    sudo install -d /usr/local/share/stocks && sudo cp -r data/. /usr/local/share/stocks/

Without `libmariadb-dev` the build has SQLite only.

## 2. Create the database, the database user and its permissions

The programs create their own tables, so the user needs all privileges on its schema (there is no read-only user yet). Pick your own password.

    sudo systemctl enable --now mariadb
    sudo mariadb <<'SQL'
    CREATE DATABASE IF NOT EXISTS market CHARACTER SET utf8mb4;
    CREATE USER IF NOT EXISTS 'market'@'localhost' IDENTIFIED BY 'CHOOSE-A-LONG-PASSWORD';
    GRANT ALL PRIVILEGES ON market.* TO 'market'@'localhost';
    SQL
    mariadb -umarket -p market -e 'select 1'        # check the login

Leave MariaDB on its default `bind-address = 127.0.0.1`: clients talk to the server's HTTP API, never to the database.

*Just trying it out?* Skip this step and use `"database": { "type": "sqlite", "path": "market-data" }` in step 4 (see `market.example.json`).

## 3. Create the system user and directories

    sudo useradd --system --home-dir /var/lib/market --shell /usr/sbin/nologin market
    sudo install -d -o market -g market /var/lib/market /var/lib/market/histdata
    sudo install -d -o root -g market -m 750 /etc/market

## 4. Configure the server

`/etc/market/market.json`:

    {
      "database": { "type": "mariadb", "host": "localhost", "user": "market", "name": "market" },
      "datasets": { "histdata": { "cache_dir": "/var/lib/market/histdata" } },
      "server":   { "listen": "192.168.2.10", "port": 8080, "queue_budget_mb": 3072 }
    }

`listen` is the address to bind (`127.0.0.1` by default: this machine only; `0.0.0.0`: every interface). Leaving `"sources"` out runs the
whole server set (Nordnet, Yahoo, ECB, gold prices, funds...); `"sources": ["ecb", "goldprice"]` picks some, which is a good way to start small.

The database password is not in the file: it comes from the environment variable `MARKET_DB_PASSWORD`.

    echo 'MARKET_DB_PASSWORD=CHOOSE-A-LONG-PASSWORD' | sudo tee /etc/market/market.env >/dev/null
    sudo chown root:market /etc/market/market.env /etc/market/market.json
    sudo chmod 640 /etc/market/market.env /etc/market/market.json

**There is no authentication.** Anyone who can reach the port can read everything. Open it to your local network only:

    sudo ufw allow from 192.168.2.0/24 to any port 8080 proto tcp

## 5. Start the server

Try it in the foreground first:

    sudo -u market bash -c 'set -a; . /etc/market/market.env; market-server --config /etc/market/market.json'

Then check it from any machine on the network (`restoring` is true for a moment after start, and `/instruments` answers 503 meanwhile):

    curl http://192.168.2.10:8080/health        # {"status":"ok","restoring":false,"instruments":...,"sources":[...]}

To keep it running, save this as `/etc/systemd/system/market-server.service`:

    [Unit]
    Description=Market data server
    After=network-online.target mariadb.service
    Wants=network-online.target

    [Service]
    User=market
    EnvironmentFile=/etc/market/market.env
    WorkingDirectory=/var/lib/market
    ExecStart=/usr/local/bin/market-server --config /etc/market/market.json
    TimeoutStopSec=120
    Restart=on-failure
    RestartSec=5
    NoNewPrivileges=true
    ProtectSystem=strict
    ProtectHome=true
    PrivateTmp=true
    ReadWritePaths=/var/lib/market

    [Install]
    WantedBy=multi-user.target

and run:

    sudo systemctl daemon-reload
    sudo systemctl enable --now market-server
    journalctl -u market-server -f

The first full Nordnet run takes hours (history loads at about 40 instruments a minute) and uses several GB of memory and disk; the table fills as it goes.

## 6. (Optional) Load the offline HistData quotes

`market-ingest` must be run **with the server stopped**: the server never rereads the database, and two writers must not share it.

    sudo systemctl stop market-server
    sudo -u market bash -c 'set -a; . /etc/market/market.env; market-ingest histdata eurusd --level 5m --config /etc/market/market.json'
    sudo systemctl start market-server

Use `all` instead of `eurusd` for every pair (over an hour). It can be interrupted and rerun.

## 7. Configure the client

The client needs no database, no `STOCKS_BUILD_SERVER` and no provider access: it reaches only the server. On the client machine:

    sudo apt install build-essential cmake ninja-build pkg-config git libcurl4-openssl-dev libunistring-dev libcairo2-dev libfontconfig1-dev
    git clone https://github.com/rekola/stocks && cd stocks
    cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build

Point it at the server (the option wins over the environment variable, which wins over the default `http://127.0.0.1:8080`):

    build/stocks --source market-server --market-server http://192.168.2.10:8080

or

    export STOCKS_MARKET_SERVER=http://192.168.2.10:8080
    build/stocks --source market-server

`market-server` supplies all data, so it runs alone: it cannot be combined with other `--source` values. Rows appear from `/instruments`, and prices
and charts fill in as their bars load. If the server is down the app says so once and keeps trying.

## Troubleshooting

| Symptom | Likely cause |
|---|---|
| `cannot connect to localhost as market` | wrong user or password in `market.env`, or MariaDB is not running |
| `cannot listen on 192.168.2.10:8080` | the address is not this machine's, or the port is in use |
| `this build has no "mariadb" database` | built without `libmariadb-dev`; rebuild |
| client gets no answer | firewall, or `listen` is still `127.0.0.1` |
| `/instruments` answers 503 | the server is still restoring: wait until `/health` says `"restoring": false` |
| the app shows empty rows | the server has not loaded their bars yet; watch `journalctl -u market-server` |
