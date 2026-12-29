#!/bin/sh
# Lance le faux serveur Plume en avant-plan.
# Usage : scripts/run-fake-server.sh [port]
# Dossier d'état : FAKE_STATE_DIR ou /tmp/plume-fake-server-<port>.
set -eu

if [ $# -gt 0 ]; then
  PORT="$1"
  shift
else
  PORT=18080
fi

HOST="${FAKE_HOST:-127.0.0.1}"
STATE_DIR="${FAKE_STATE_DIR:-/tmp/plume-fake-server-$PORT}"
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"

exec python3 "$SCRIPT_DIR/../tools/fake_server.py" \
  --port "$PORT" \
  --host "$HOST" \
  --state-dir "$STATE_DIR" \
  "$@"
