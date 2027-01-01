#!/usr/bin/env python3
"""Runs the stocks binary on the platforms with no screen (the line prompt plain through pipes and on a TERM=dumb pty, edited on a pty,
a terminal that cannot be addressed) and checks the commands' text output and that bad arguments write nothing.
Usage: verify_commands_without_screen.py STOCKS"""

import os
import pty
import select
import sqlite3
import subprocess
import sys
import tempfile
import time

STOCKS = sys.argv[1]
failures = 0


def check(cond, what):
    global failures
    if not cond:
        failures += 1
        print("FAIL: " + what)


def base_env(**extra):
    env = {"PATH": os.environ.get("PATH", "/usr/bin:/bin"), "HOME": TMP, "XDG_DATA_HOME": TMP, "XDG_CONFIG_HOME": TMP, "XDG_CACHE_HOME": TMP}
    env.update(extra)
    return env


def args_for(ui, *more):
    return [STOCKS, "--ui", ui, "--source", "physical", "--no-facts", "--no-summaries", "--portfolios", PORTFOLIOS, *more]


def pipe(ui, text, env=None):
    proc = subprocess.run(args_for(ui), input=text.encode(), capture_output=True, env=env or base_env(), timeout=60)
    return proc.returncode, proc.stdout.decode(errors="replace"), proc.stderr.decode(errors="replace")


def on_pty(args, env, lines, settle=1.0, timeout=60):
    master, slave = pty.openpty()
    proc = subprocess.Popen(args, stdin=slave, stdout=slave, stderr=slave, env=env, close_fds=True, start_new_session=True)
    os.close(slave)
    out = b""

    def drain(seconds):
        nonlocal out
        end = time.time() + seconds
        while time.time() < end:
            ready, _, _ = select.select([master], [], [], 0.1)
            if ready:
                try:
                    data = os.read(master, 65536)
                except OSError:
                    return
                if not data:
                    return
                out += data

    drain(settle * 2)
    for line in lines:
        os.write(master, line.encode())
        drain(settle)
    try:
        code = proc.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        proc.kill()
        code = None
    drain(0.2)
    os.close(master)
    return code, out.decode(errors="replace")


def portfolio_rows():
    if not os.path.exists(PORTFOLIOS):
        return 0
    con = sqlite3.connect(PORTFOLIOS)
    try:
        total = 0
        for (name,) in con.execute("select name from sqlite_master where type='table'"):
            if "transaction" in name.lower() or "portfolio" in name.lower():
                total += con.execute('select count(*) from "%s"' % name).fetchone()[0]
        return total
    finally:
        con.close()


with tempfile.TemporaryDirectory() as TMP:
    PORTFOLIOS = os.path.join(TMP, "portfolios.sqlite")

    # The plain line prompt through a pipe: help, usage, results, no escapes, EOF ends it.
    script = "\n".join([
        "help", "help buy", "show-portfolios", "show-source-status", "show-period-year", "show-chart",
        "buy", "buy Nobody ACME 1 1", "buy Nobody ACME 1 1 date=today",
        "new-portfolio", "new-portfolio \"Open quote EUR", "new-portfolio Retire XXX",
        "delete-portfolio Nobody", "undo", "redo", "show-history", "show-info",
        "add-to-watchlist", "show-all-news", "about", ""])
    code, out, err = pipe("line", script)
    check(code == 0, "line pipe: EOF exits 0 (got %r)" % code)
    check("\x1b" not in out and "\r" not in out, "line pipe: no ESC or CR in the output: %r" % out[:200])
    check(all(ord(c) < 128 for c in out), "line pipe: ASCII only")
    for word in ("buy", "sell", "new-portfolio", "show-history", "undo"):
        check(any(l.startswith(word + " ") for l in out.split("\n")), "line pipe: help lists %s" % word)
    check("usage:" in out, "line pipe: help BUY and errors give usage")
    check("Missing date" in out or "missing date" in out, "line pipe: buy with no date says so")
    check("Nothing to undo" in out, "line pipe: undo with nothing says so")
    check("Data sources" in out and "physical" in out, "line pipe: show-source-status prints a table")
    check("Showing 1 year" in out, "line pipe: a period command says what it shows")
    check("chart" in out and "show-history" in out, "line pipe: show-chart points to show-history")
    check("THIRD_PARTY_LICENSES.md" in out, "line pipe: about prints its text")
    check(portfolio_rows() == 0, "line pipe: invalid and missing arguments recorded nothing")

    code, out, err = pipe("line", "quit\nhelp\n")
    check(code == 0 and "help" not in out, "line pipe: quit stops reading: %r" % out)

    # terminal that cannot be addressed: the plain line prompt, no cursor addressing.
    code, out = on_pty(args_for("terminal"), base_env(TERM="dumb"), ["help buy\n", "show-portfolios\n", "quit\n"])
    check(code == 0, "TERM=dumb --ui terminal: quit exits 0 (got %r)" % code)
    check("\x1b[" not in out, "TERM=dumb --ui terminal: no escape sequences: %r" % out[:300])
    check("date=DATE" in out and "quit" in out, "TERM=dumb --ui terminal: help buy gives usage")

    # The plain prompt on a terminal: interactive, with a prompt.
    code, out = on_pty(args_for("line"), base_env(TERM="dumb"), ["show-portfolios\n", "buy\n", "\x04"])
    check(code == 0, "--ui line on TERM=dumb: Ctrl-D exits 0 (got %r)" % code)
    check("\x1b[" not in out, "--ui line on TERM=dumb: no escape sequences")
    check("none yet" in out.lower() or "no portfolio" in out.lower(), "--ui line on TERM=dumb: show-portfolios answers: %r" % out[-300:])

    # line: edited where it stands; the commands answer.
    code, out = on_pty(args_for("line"), base_env(TERM="xterm", LC_ALL="C.UTF-8"), ["show-portfolios\r", "buy\r", "undo\r", "quit\r"])
    check(code == 0, "--ui line: quit exits 0 (got %r)" % code)
    check("\x1b[?1049h" not in out, "--ui line: no alternate screen")
    check("usage:" in out and "Nothing to undo" in out, "--ui line: commands answer: %r" % out[-300:])
    check(portfolio_rows() == 0, "line: nothing recorded")

    # headless keeps no input: it runs until a signal.
    proc = subprocess.Popen(args_for("headless"), stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=base_env())
    time.sleep(1.5)
    check(proc.poll() is None, "headless: no input channel, keeps running")
    proc.terminate()
    try:
        check(proc.wait(timeout=10) == 0, "headless: SIGTERM ends it cleanly")
    except subprocess.TimeoutExpired:
        proc.kill()
        check(False, "headless: SIGTERM ends it")

if failures:
    print("%d failure(s)" % failures)
    sys.exit(1)
print("verify_commands_without_screen: ok")
