#!/usr/bin/env python3
"""The web UI for the backtester.

Serves the page (web/index.html, app.js, style.css) and the run files in runs/, which
hft_system and the bot write. Standard library only, and deliberately narrow:

  * it listens on 127.0.0.1, so nothing outside this machine can reach it;
  * it serves exactly those three page files and *.json files directly inside runs/ -
    nothing else in the project, so the Groww token in state/ can never be read through it;
  * it only reads. The UI cannot start, stop or change a run.

Usage:  python3 web/server.py [--port 8080]
"""

import argparse
import http.server
import json
import pathlib
import re
import sys
import urllib.parse

ROOT = pathlib.Path(__file__).resolve().parent.parent
WEB = ROOT / "web"
RUNS = ROOT / "runs"

PAGES = {
    "/": ("index.html", "text/html; charset=utf-8"),
    "/index.html": ("index.html", "text/html; charset=utf-8"),
    "/app.js": ("app.js", "text/javascript; charset=utf-8"),
    "/style.css": ("style.css", "text/css; charset=utf-8"),
}

RUN_NAME = re.compile(r"^[A-Za-z0-9_.-]+\.json$")


def run_path(name):
    """The run file for a name from a URL, or None if it is not one."""
    if not RUN_NAME.match(name) or ".." in name:
        return None
    path = (RUNS / name).resolve()
    if path.parent != RUNS.resolve() or not path.is_file():
        return None
    return path


def summarise(path):
    """What the run list shows, read from the run file itself."""
    try:
        run = json.loads(path.read_text())
    except (OSError, ValueError):
        return None  # mid-rename or not a run file; the next poll will see it
    if run.get("format") != "hft-run/1":
        return None
    columns = run.get("bar_columns", [])
    warm = columns.index("warm_up") if "warm_up" in columns else None
    bars = run.get("bars", [])
    metrics = run.get("metrics") or {}
    return {
        "name": path.name,
        "kind": run.get("kind", ""),
        "status": run.get("status", ""),
        "symbol": run.get("symbol", ""),
        "strategy": run.get("strategy", ""),
        "interval_minutes": run.get("interval_minutes", 0),
        "bars": len(bars),
        "live_bars": sum(1 for bar in bars if warm is None or bar[warm] == 0),
        "first_time": bars[0][0] if bars else None,
        "last_time": bars[-1][0] if bars else None,
        "total_return_pct": metrics.get("total_return_pct"),
        "modified": path.stat().st_mtime,
    }


class Handler(http.server.BaseHTTPRequestHandler):
    server_version = "BacktesterUI/1"

    def do_GET(self):
        path = urllib.parse.urlparse(self.path).path
        if path in PAGES:
            name, content_type = PAGES[path]
            return self.send_bytes((WEB / name).read_bytes(), content_type)
        if path == "/api/runs":
            RUNS.mkdir(exist_ok=True)
            runs = [s for s in (summarise(p) for p in RUNS.glob("*.json")) if s]
            runs.sort(key=lambda run: run["modified"], reverse=True)
            return self.send_bytes(json.dumps(runs).encode(), "application/json")
        if path.startswith("/api/runs/"):
            found = run_path(urllib.parse.unquote(path[len("/api/runs/"):]))
            if found is None:
                return self.send_error(404, "no such run")
            return self.send_bytes(found.read_bytes(), "application/json")
        self.send_error(404)

    def send_bytes(self, body, content_type):
        self.send_response(200)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, format, *args):
        pass  # quiet: the page polls every few seconds


def main():
    parser = argparse.ArgumentParser(description="Web UI for backtest and live runs.")
    parser.add_argument("--port", type=int, default=8080)
    args = parser.parse_args()

    RUNS.mkdir(exist_ok=True)
    server = http.server.ThreadingHTTPServer(("127.0.0.1", args.port), Handler)
    print(f"Backtester UI: http://127.0.0.1:{args.port}  (runs from {RUNS})  Ctrl-C to stop.", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
