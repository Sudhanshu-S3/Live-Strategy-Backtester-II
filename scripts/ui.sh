#!/usr/bin/env bash
#
# The web UI: every run in runs/ (backtests and live sessions), drawn and kept up to date
# while a live session runs. Read-only; it cannot start, stop or change a run.
#
#   scripts/ui.sh              # http://127.0.0.1:8080
#   scripts/ui.sh --port 9000

set -euo pipefail
cd "$(dirname "$0")/.."
exec python3 web/server.py "$@"
