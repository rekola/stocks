#!/usr/bin/env python3
"""Builds data/lists/instruments.csv: the one list of every instrument the Yahoo adapter knows (it has no discovery), one row for each
(ISIN, exchange) it is listed on, sorted by market capitalisation, largest first.

usage: build_instruments.py [--checkpoint FILE] [--output FILE] [--limit N] [--write-only] [--refresh-candidates]
  --checkpoint FILE      where the work is kept between runs (default ~/.cache/stocks/instruments.jsonl); outside the repository
  --output FILE          the list (default data/lists/instruments.csv of this script's repository)
  --limit N              ask about at most N more instruments in this run, then write the list and stop (default: all)
  --write-only           write the list from what the checkpoint has; no request
  --refresh-candidates   fetch the stock list again (it is kept beside the checkpoint, and read from there otherwise)

THE RUN IS HOURS and is meant to be killed and started again: every instrument answered is one line of the checkpoint, written at
once, and the next run goes on from the first one that is not there. The list is written every 200 instruments and at the end, from
whatever the checkpoint has, so a run that is stopped has left a list that works. Start it again with the same command to continue.

Where the instruments come from: a stock list that has an ISIN for every instrument and its market value (the ordinary shares, with
the shares that have no market value at 0, and the ETFs, with the fund's assets), largest first. Certificates, funds, preferred shares
and over-the-counter shares are not on Yahoo (or not as the instrument they are) and are left out; the report says how many.
Each ISIN is looked up by Yahoo's search endpoint, which answers an ISIN with its listings, each with the exchange it is on. The exchange is
mapped to its ISO 10383 code (MIC) by EXCHANGE_MIC below; an exchange that is not in it is left out and counted. Each listing's ticker is
checked against the chart (five daily bars): one with no price in the last two weeks is left out, and the last price and the day it is
the price of (the chart's last bar) are taken from that answer and kept in the row. The currency pairs and the indices are not from the
stock list: they are the rows below, given the price and the time of the chart check in the same way.

THE MARKET CAPITALISATION (`cap`) is only an order, for the order the adapter fills its rows in: US dollars (the list's number in the
currency of its row, at the rate of the day the run began, the pairs' charts), the largest of the markets an instrument is listed on;
0 where it is not known. A row of an instrument is the same size on every market it is on. A fund's assets are in its own currency, which the
list does not say: the row's, except the yen for the Japanese funds (named so), the one case where the difference is a hundred times.

Polite: two requests a second in all, and a wait that doubles from a minute on every 429 (the run stops after six in a row, to be
started again later; what it had is kept).
"""
import argparse
import csv
import json
import os
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

HOSTS = ["query1.finance.yahoo.com", "query2.finance.yahoo.com"]
INTERVAL = 0.5          # seconds between two requests to Yahoo: two a second
FRESH_DAYS = 14         # a last price older than this is no price: the ticker is dormant or gone
SAVE_EVERY = 200
USER_AGENT = "Mozilla/5.0 (compatible; stocks)"

# What Yahoo calls an exchange (the `exchange` of a search answer) and the ISO 10383 code of the market, which the program knows by
# (src/source/KnownMarkets.cpp: add a market there with its code and name before it is here). `--check-mics FILE` checks every code here
# against the ISO 10383 database (a CSV from iso20022.org) and says which is not an active MIC there. A listing on an exchange that is not
# here is left out of the list and counted in the report, with the exchange's code, which is how a missing one is found; the next run
# asks again for the instruments that had one left out for an exchange that is here by now.
# Yahoo spells some exchanges two ways in its search answers: by its own short code (NYQ, EBS, BRU) and, it seems, now and then by
# the MIC itself or by a longer name (NYSE, XSWX, XBRU, TSX, OSTO). Both are here.
EXCHANGE_MIC = {
    # the main exchange of a country, and the American ones
    "NMS": "XNAS", "NGM": "XNAS", "NCM": "XNAS", "NAS": "XNAS", "NYQ": "XNYS", "NYS": "XNYS", "NYSE": "XNYS", "ASE": "XASE", "AMEX": "XASE", "PCX": "ARCX",
    "TOR": "XTSE", "TSX": "XTSE", "VAN": "XTSX", "TSXV": "XTSX",
    "LSE": "XLON", "GER": "XETR", "PAR": "XPAR", "XPAR": "XPAR", "AMS": "XAMS", "XAMS": "XAMS", "BRU": "XBRU", "XBRU": "XBRU", "LIS": "XLIS",
    "ISE": "XDUB", "MIL": "XMIL", "MCE": "XMAD", "XMAD": "XMAD", "VIE": "XWBO", "EBS": "XSWX", "XSWX": "XSWX", "STO": "XSTO", "OSTO": "XSTO",
    "CPH": "XCSE", "OSL": "XOSL", "HEL": "XHEL", "OHEL": "XHEL", "ICE": "XICE",
    "ATH": "XATH", "WSE": "XWAR", "BUD": "XBUD", "PRA": "XPRA", "TLV": "XTAE", "IST": "XIST",
    "JPX": "XTKS", "HKG": "XHKG", "ASX": "XASX", "NZE": "XNZE", "SES": "XSES", "KSC": "XKRX", "KOE": "XKOS", "TAI": "XTAI",
    "TWO": "ROCO", "SHH": "XSHG", "SHZ": "XSHE", "NSI": "XNSE", "BSE": "XBOM", "SAO": "BVMF", "MEX": "XMEX", "BUE": "XBUE",
    "JNB": "XJSE", "SAU": "XSAU", "KLS": "XKLS", "JKT": "XIDX", "SET": "XBKK", "BVC": "XBOG",
    # the other venues: the German regional floors, the multilateral and the over-the-counter ones. Each reports a price of its own for a
    # share that another market lists, and is a row of its own (the same ISIN on another market is right)
    "STU": "XSTU", "FRA": "XFRA", "MUN": "XMUN", "DUS": "XDUS", "HAM": "XHAM", "HAN": "XHAN", "LUX": "XLUX",
    "TEX": "TXSE", "CXE": "CHIX", "BTS": "BATS", "NEO": "NEOE", "CNQ": "XCNQ", "AQS": "AQXE",
    "OQX": "OTCQ", "OQB": "OTCB", "PNK": "OTCM",
    "OTCM": "OTCM", "TXSE": "TXSE",  # the same, by the MIC: the spelling of the long form

}
# Seen in a report and not mapped, because no MIC of the database is known to be theirs: IOB (the London international order book), LTS
# and XTER. PNK, the whole of OTC Pink, is given the operating MIC of OTC Markets (OTCM), as the tiers of the database are narrower.
# A new one is a line above, with its market in KnownMarkets.cpp.
# Yahoo spells some exchanges two ways in its search answers (the same instrument came back as NYQ in one run and NYSE in another).
QUOTE_TYPES = {"EQUITY", "ETF"}

# What the stock list calls an ordinary share (the others, preferred shares and over-the-counter ones, are left out), and where it is.
SHARE_TYPES = {"ESH", "ESHMTF"}
LIST_URL = "https://www.nordnet.fi/api/2/instrument_search/query/%s?sort_order=asc&sort_attribute=symbol&limit=1000"
LIST_HEADERS = {"Accept": "application/json", "Origin": "https://www.nordnet.fi", "Referer": "https://www.nordnet.fi/", "Client-Id": "NEXT"}

# ---- The rows that are not from the stock list: the currency pairs (base first, in market convention) and the indices ----
CURRENCY_NAMES = {
    "USD": "US dollar", "EUR": "Euro", "GBP": "British pound", "JPY": "Japanese yen", "CHF": "Swiss franc",
    "AUD": "Australian dollar", "NZD": "New Zealand dollar", "CAD": "Canadian dollar", "SEK": "Swedish krona",
    "NOK": "Norwegian krone", "DKK": "Danish krone", "PLN": "Polish zloty", "CZK": "Czech koruna",
    "HUF": "Hungarian forint", "RON": "Romanian leu", "TRY": "Turkish lira", "ZAR": "South African rand",
    "MXN": "Mexican peso", "BRL": "Brazilian real", "INR": "Indian rupee", "CNY": "Chinese yuan",
    "HKD": "Hong Kong dollar", "SGD": "Singapore dollar", "KRW": "South Korean won", "THB": "Thai baht",
    "ILS": "Israeli shekel", "AED": "UAE dirham", "SAR": "Saudi riyal", "IDR": "Indonesian rupiah",
    "PHP": "Philippine peso", "MYR": "Malaysian ringgit", "TWD": "New Taiwan dollar", "CLP": "Chilean peso",
    "COP": "Colombian peso", "ARS": "Argentine peso", "ISK": "Icelandic krona", "BGN": "Bulgarian lev",
}
MAJORS = ["EUR", "GBP", "AUD", "NZD", "USD", "CAD", "CHF", "JPY", "SEK", "NOK", "DKK"]
OTHERS = ["PLN", "CZK", "HUF", "RON", "TRY", "ZAR", "MXN", "BRL", "INR", "CNY", "HKD", "SGD", "KRW", "THB", "ILS",
          "AED", "SAR", "IDR", "PHP", "MYR", "TWD", "CLP", "COP", "ARS", "ISK", "BGN"]
INDICES = [  # base, name, Yahoo's ticker, ISIN
    ("DJIA", "Dow Jones Industrial Average", "^DJI", "US2605661048"),
    ("COMP", "NASDAQ Composite Index", "^IXIC", "XC0009694271"),
    ("DAX", "DAX Index (Germany)", "^GDAXI", "DE0008469008"),
    ("OMXSPI", "OMX Stockholm PI", "^OMXSPI", "SE0000744195"),
    ("SPX", "S&P 500", "^GSPC", "US78378X1072"),
]


def fixed_rows():
    """[(key, row without price and time, ticker)]: the currency pairs and the indices, which are kept as they are."""
    pairs = [(a, b) for i, a in enumerate(MAJORS) for b in MAJORS[i + 1:]]
    pairs += [("USD", o) for o in OTHERS]
    pairs += [("EUR", o) for o in OTHERS if o in ("PLN", "CZK", "HUF", "RON", "TRY", "ZAR", "CNY", "BGN", "ISK")]
    rows = [("fixed:" + a + b, ["currency", a, b, CURRENCY_NAMES[a], a + b + "=X", "", "XXXX", 0]) for a, b in pairs]
    rows += [("fixed:" + t, ["index", base, "pts", name, t, isin, "XXXX", 0]) for base, name, t, isin in INDICES]
    return rows


# ---- Requests ----
class Throttle:
    """Two requests a second in all, and a wait that doubles on every 429, from a minute on."""

    def __init__(self):
        self.last = 0.0
        self.requests = 0
        self.refusals = 0   # in a row

    def wait(self):
        pause = self.last + INTERVAL - time.monotonic()
        if pause > 0:
            time.sleep(pause)
        self.last = time.monotonic()
        self.requests += 1


THROTTLE = Throttle()


class Refused(Exception):
    """Yahoo has refused six times in a row: the run stops, to be started again later."""


def get_json(path, throttle=True):
    """The answer of Yahoo's `path` as JSON, None where it has none (a 4xx that is not a refusal). Waits out a 429."""
    for attempt in range(4):
        for host in HOSTS:
            if throttle:
                THROTTLE.wait()
            request = urllib.request.Request("https://" + host + path, headers={"User-Agent": USER_AGENT})
            try:
                with urllib.request.urlopen(request, timeout=30) as r:
                    THROTTLE.refusals = 0
                    return json.load(r)
            except urllib.error.HTTPError as e:
                if e.code == 429:
                    THROTTLE.refusals += 1
                    if THROTTLE.refusals >= 6:
                        raise Refused()
                    wait = 60 * 2 ** (THROTTLE.refusals - 1)
                    print("  (429: waiting %d s)" % wait, flush=True)
                    time.sleep(wait)
                    break
                if 400 <= e.code < 500:
                    return None
            except Exception:
                pass    # no answer: the other host, then the same again
        else:
            time.sleep(5)
    return None


def search(isin):
    """The listings of an ISIN: [(ticker, exchange code, name)], or None where the search failed (to be asked again)."""
    doc = get_json("/v1/finance/search?" + urllib.parse.urlencode({"q": isin, "quotesCount": 30, "newsCount": 0, "listsCount": 0}))
    if doc is None:
        return None
    return [(q["symbol"], q.get("exchange") or "", (q.get("longname") or q.get("shortname") or "").strip())
            for q in doc.get("quotes", []) if q.get("quoteType") in QUOTE_TYPES and q.get("symbol")]


def chart(ticker):
    """What the chart says of `ticker`: {currency, price, time (UTC, YYYY-MM-DDTHH:MM:SSZ), age (days)} of its last price, the one the adapter
    reads as its first real answer (regularMarketPrice at regularMarketTime), or of its last bar where the chart has none; None where it has no price."""
    doc = get_json("/v8/finance/chart/%s?range=5d&interval=1d" % urllib.parse.quote(ticker, safe=""))
    result = ((doc or {}).get("chart") or {}).get("result")
    if not result:
        return None
    meta, stamps = result[0].get("meta") or {}, result[0].get("timestamp") or []
    closes = (((result[0].get("indicators") or {}).get("quote") or [{}])[0]).get("close") or []
    bars = [(t, c) for t, c in zip(stamps, closes) if c is not None and c > 0]
    if not bars or not meta.get("currency"):
        return None
    t, price = bars[-1]
    if (meta.get("regularMarketPrice") or 0) > 0 and (meta.get("regularMarketTime") or 0) >= t:
        t, price = meta["regularMarketTime"], meta["regularMarketPrice"]
    age = (time.time() - t) / 86400
    return {"currency": meta["currency"], "price": price, "time": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(t)), "age": age}


# ---- The stock list ----
def fetch_list(name):
    out, offset = [], 0
    while True:
        request = urllib.request.Request(LIST_URL % name + "&offset=%d" % offset, headers=LIST_HEADERS)
        with urllib.request.urlopen(request, timeout=90) as r:
            doc = json.load(r)
        out += doc["results"]
        offset += len(doc["results"])
        if not doc["results"] or offset >= doc["total_hits"]:
            return out
        time.sleep(0.5)


def candidates(path, refresh):
    """The instruments to ask about: [{isin, name, kind, cap (in the currency of the row), currency}] and what was left out, by reason.
    Kept beside the checkpoint, so that a run that is started again asks the same questions in the same order."""
    if os.path.exists(path) and not refresh:
        with open(path, encoding="utf-8") as f:
            doc = json.load(f)
        return doc["candidates"], doc["left_out"]
    left = {"preferred shares": 0, "over-the-counter shares": 0, "no ISIN": 0}
    by = {}
    for row in fetch_list("stocklist"):
        info, company = row["instrument_info"], row.get("company_info") or {}
        kind = info.get("instrument_type")
        if not info.get("isin"):
            left["no ISIN"] += 1
        elif kind == "PESH":
            left["preferred shares"] += 1
        elif kind == "ESHOTC":
            left["over-the-counter shares"] += 1
        elif kind in SHARE_TYPES:
            by.setdefault(info["isin"], []).append(("company", (info.get("long_name") or info["name"]).strip(), company.get("market_cap") or 0, info["currency"]))
    for row in fetch_list("etflist"):
        info, fund = row["instrument_info"], row.get("fund_info") or {}
        if info.get("isin"):
            by.setdefault(info["isin"], []).append(("etf", (info.get("long_name") or info["name"]).strip(), fund.get("fund_total_market_value") or 0, info["currency"]))
        else:
            left["no ISIN"] += 1
    items = []
    for isin, rows in by.items():
        best = max(rows, key=lambda r: r[2])
        items.append({"isin": isin, "kind": best[0], "name": best[1], "caps": [[r[2], r[3]] for r in rows]})
    with open(path, "w", encoding="utf-8") as f:
        json.dump({"candidates": items, "left_out": left, "fetched": time.strftime("%Y-%m-%d")}, f)
    return items, left


def rates(currencies):
    """US dollars a unit of each currency, from the pairs' charts."""
    out = {"USD": 1.0}
    for c in sorted(set(currencies) - {"USD"}):
        info = chart(c + "USD=X")
        if info:
            out[c] = info["price"]
    return out


# ---- The checkpoint ----
def read_checkpoint(path):
    done, header = {}, None
    if os.path.exists(path):
        with open(path, encoding="utf-8") as f:
            for line in f:
                try:
                    rec = json.loads(line)
                except ValueError:
                    continue    # the line a killed run was writing
                if rec.get("key") == "rates":
                    header = rec["rates"]
                else:
                    done[rec["key"]] = rec
    return done, header


def append(path, rec):
    with open(path, "a", encoding="utf-8") as f:
        f.write(json.dumps(rec) + "\n")
        f.flush()


def upgrade(done, path):
    """A record of an earlier run has the day of its price and not the time: its listings are asked for their charts again (one request each)."""
    old = [rec for rec in done.values() if any("time" not in x for x in rec["rows"])]
    for n, rec in enumerate(old, 1):
        rows = []
        for x in rec["rows"]:
            info = chart(x["ticker"]) if "time" not in x else None
            if "time" in x:
                rows.append(x)
            elif info and info["age"] <= FRESH_DAYS:
                rows.append({**x, "quote": info["currency"], "price": info["price"], "time": info["time"]})
                x.pop("date", None)
        new = {"key": rec["key"], "rows": rows, "left": rec["left"]}
        for x in new["rows"]:
            x.pop("date", None)
        append(path, new)
        done[rec["key"]] = new
        if n % 100 == 0:
            print("  times of %d of %d earlier records" % (n, len(old)), flush=True)


def look_up(item):
    """The record of one instrument: its rows (a listing each) and what was left out of it."""
    listings = search(item["isin"])
    if listings is None:
        return None
    rows, left, taken = [], {}, set()
    for ticker, exchange, name in listings:
        mic = EXCHANGE_MIC.get(exchange)
        if not mic:
            left["exchange " + (exchange or "?")] = left.get("exchange " + (exchange or "?"), 0) + 1
            continue
        if mic in taken:
            continue
        info = chart(ticker)
        if not info or info["age"] > FRESH_DAYS:
            left["no recent price"] = left.get("no recent price", 0) + 1
            continue
        taken.add(mic)
        rows.append({"ticker": ticker, "mic": mic, "quote": info["currency"], "price": info["price"], "time": info["time"]})
    return {"key": item["isin"], "rows": rows, "left": left}


def look_up_fixed(key, row):
    info = chart(row[4])
    if not info or info["age"] > FRESH_DAYS:
        return {"key": key, "rows": [], "left": {"no recent price": 1}}
    return {"key": key, "rows": [{"ticker": row[4], "mic": "XXXX", "quote": row[2], "price": info["price"], "time": info["time"]}], "left": {}}


# ---- The list ----
JAPAN_ETF = ("Japan", "Nikkei", "TOPIX")   # a fund's assets are in its own currency, which the list does not say: the yen for these, the row's for the rest


def usd_cap(item, fx):
    """The largest of the instrument's market values, in US dollars (an integer), 0 where none is known or the currency has no rate."""
    best = 0
    for cap, currency in item["caps"]:
        if item["kind"] == "etf" and any(w in item["name"] for w in JAPAN_ETF):
            currency = "JPY"
        if cap and currency in fx:
            best = max(best, int(cap * fx[currency]))
    return best


def number(v):
    return ("%.6f" % v).rstrip("0").rstrip(".") if v < 1000 else ("%.4f" % v).rstrip("0").rstrip(".")


def write_list(output, items, done, fx):
    rows, tickers, pairs = [], set(), set()
    for key, row in [(k, r) for k, r in fixed_rows()]:
        rec = done.get(key)
        if rec and rec["rows"] and "time" in rec["rows"][0]:
            x = rec["rows"][0]
            rows.append((0, len(rows), row[:7] + [0, number(x["price"]), x["time"]]))
    fixed = len(rows)
    for item in items:
        rec = done.get(item["isin"])
        if not rec or not rec["rows"]:
            continue
        cap = usd_cap(item, fx)
        base = rec["rows"][0]["ticker"]
        for x in rec["rows"]:
            if "time" not in x or x["ticker"] in tickers or (item["isin"], x["mic"]) in pairs:
                continue
            tickers.add(x["ticker"])
            pairs.add((item["isin"], x["mic"]))
            rows.append((cap, len(rows), [item["kind"], base, x["quote"], item["name"], x["ticker"], item["isin"], x["mic"], cap,
                                          number(x["price"]), x["time"]]))
    for r in rows[:fixed]:
        tickers.add(r[2][4])
    rows.sort(key=lambda r: (-r[0], r[1]))
    tmp = output + ".tmp"
    with open(tmp, "w", newline="", encoding="utf-8") as f:
        f.write("# Every instrument the Yahoo adapter knows, one row for each (ISIN, market), the largest by market value first: tools/lists/build_instruments.py\n")
        f.write("# kind,base,quote,name,yahoo,isin,mic,cap,price,time: what one unit of `base` costs in `quote`; `yahoo` is Yahoo's ticker; `mic` is the ISO 10383 code of the market\n")
        f.write("# (XXXX: none, for a currency pair or an index); `cap` is the market value in US dollars, only an order (0: not known); `price` is the last price\n")
        f.write("# in `quote` and `time` the instant it is the price of (UTC, YYYY-MM-DDTHH:MM:SSZ): what a row shows until Yahoo has been asked, so a row is never without a price\n")
        w = csv.writer(f, lineterminator="\n")
        w.writerow(["kind", "base", "quote", "name", "yahoo", "isin", "mic", "cap", "price", "time"])
        w.writerows(r[2] for r in rows)
    os.replace(tmp, output)
    return len(rows)


def report(items, done, left_stock, output_rows):
    asked = [i for i in items if i["isin"] in done]
    with_rows = [i for i in asked if done[i["isin"]]["rows"]]
    left = {}
    for i in asked:
        for reason, n in done[i["isin"]]["left"].items():
            left[reason] = left.get(reason, 0) + n
    print("list: %d rows. Asked about %d of %d instruments (%d have a listing that answered); %d not asked yet." %
          (output_rows, len(asked), len(items), len(with_rows), len(items) - len(asked)), flush=True)
    print("left out of the stock list: %s" % ", ".join("%d %s" % (n, r) for r, n in left_stock.items()), flush=True)
    exchanges = sorted(((n, r) for r, n in left.items() if r.startswith("exchange ")), reverse=True)
    print("left out of the listings: %s" % ", ".join("%d %s" % (n, r) for r, n in sorted(left.items()) if not r.startswith("exchange ")), flush=True)
    print("listings on exchanges not in EXCHANGE_MIC (%d): %s" % (sum(n for n, _ in exchanges), ", ".join("%s %d" % (r[9:], n) for n, r in exchanges[:30])), flush=True)


def check_mics(path):
    """Every market code of EXCHANGE_MIC must be an active MIC of the ISO 10383 database. Returns the number that is not."""
    with open(path, encoding="utf-8-sig", newline="") as f:
        rows = {r["MIC"]: r for r in csv.DictReader(f)}
    bad = 0
    with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "src", "source", "KnownMarkets.cpp"), encoding="utf-8") as f:
        known = f.read()
    for mic in sorted(set(EXCHANGE_MIC.values())):
        row = rows.get(mic)
        status = row["STATUS"] if row else "not in the database"
        if '"%s"' % mic not in known:
            status += ", NOT IN KnownMarkets.cpp"
            bad += 1
        if row is None or row["STATUS"] not in ("ACTIVE", "UPDATED"):   # UPDATED: still valid, its record was changed
            bad += 1
        print("%-5s %-22s %s" % (mic, status, row["MARKET NAME-INSTITUTION DESCRIPTION"] if row else ""))
    print("%d codes, %d not active" % (len(set(EXCHANGE_MIC.values())), bad))
    return 1 if bad else 0


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--checkpoint", default=os.path.expanduser("~/.cache/stocks/instruments.jsonl"))
    parser.add_argument("--output", default=os.path.join(here, "..", "..", "data", "lists", "instruments.csv"))
    parser.add_argument("--limit", type=int, default=0)
    parser.add_argument("--write-only", action="store_true")
    parser.add_argument("--refresh-candidates", action="store_true")
    parser.add_argument("--check-mics", metavar="CSV", help="check the codes of EXCHANGE_MIC against the ISO 10383 database (a CSV) and exit")
    args = parser.parse_args()
    if args.check_mics:
        sys.exit(check_mics(args.check_mics))
    os.makedirs(os.path.dirname(os.path.abspath(args.checkpoint)), exist_ok=True)
    candidates_file = args.checkpoint + ".candidates.json"

    if args.write_only and not os.path.exists(candidates_file):
        sys.exit("no checkpoint to write from: %s" % candidates_file)
    items, left_stock = candidates(candidates_file, args.refresh_candidates and not args.write_only)
    # The largest first, so that a run that stops has the ones that matter. The rates are of the day the run began and kept with it.
    done, fx = read_checkpoint(args.checkpoint)
    if fx is None and not args.write_only:
        fx = rates(c for item in items for _, c in item["caps"])
        append(args.checkpoint, {"key": "rates", "rates": fx, "day": time.strftime("%Y-%m-%d")})
        print("rates: %d currencies" % len(fx), flush=True)
    fx = fx or {"USD": 1.0}
    # An instrument that had a listing left out for an exchange that has a market by now is asked again (its other listings are asked too).
    for key in [k for k, rec in done.items() if any(w.startswith("exchange ") and w[9:] in EXCHANGE_MIC for w in rec["left"])]:
        del done[key]
    items.sort(key=lambda i: (-usd_cap(i, fx), i["isin"]))

    if not args.write_only:
        upgrade(done, args.checkpoint)
        queue = [("fixed", k, row) for k, row in fixed_rows() if k not in done] + [("item", i["isin"], i) for i in items if i["isin"] not in done]
        total, started, count = len(queue), time.time(), 0
        print("%d to ask about (%d of %d done)" % (total, len(done), len(done) + total), flush=True)
        try:
            for what, key, thing in queue:
                if args.limit and count >= args.limit:
                    break
                rec = look_up_fixed(key, thing) if what == "fixed" else look_up(thing)
                if rec is None:
                    continue    # no answer: not recorded, asked again by the next run
                append(args.checkpoint, rec)
                done[key] = rec
                count += 1
                if count % 25 == 0:
                    rate = count / (time.time() - started)
                    print("  %d of %d, %d requests, %.1f instruments a minute, about %.0f minutes to go" %
                          (count, total, THROTTLE.requests, rate * 60, (total - count) / rate / 60), flush=True)
                if count % SAVE_EVERY == 0:
                    write_list(args.output, items, done, fx)
        except Refused:
            print("Yahoo refused (429) six times in a row: stopping. Start the same command again later.", flush=True)
        except KeyboardInterrupt:
            print("interrupted", flush=True)
    n = write_list(args.output, items, done, fx)
    report(items, done, left_stock, n)


if __name__ == "__main__":
    main()
