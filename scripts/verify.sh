#!/bin/sh
# Vérifications complètes de Plume : check, lint, test, build release, gouttelettes, clés.
# Usage : ./scripts/verify.sh [--fast]
#   --fast : saute le test du faux serveur et le build du helper natif (développement).
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

export PATH="$HOME/.blood/toolchains/v0.0.30:$PATH"
export BLOOD_TOOLCHAIN_AUTO=1

FAST=0
for arg in "$@"; do
    case "$arg" in
        --fast) FAST=1 ;;
        *) echo "option inconnue : $arg" >&2; exit 2 ;;
    esac
done

echo "== blood check =="
blood check --all-errors

echo "== blood lint =="
blood lint

echo "== blood test =="
TEST_LOG=$(mktemp "${TMPDIR:-/tmp}/plume-test.XXXXXX")
trap 'rm -f "$TEST_LOG"' EXIT INT TERM
blood test --skip-tag verify 2>&1 | tee "$TEST_LOG"
# Refuse toute suite vide, refusée, ignorée ou en échec.
if ! grep -q 'passed=[1-9][0-9]*' "$TEST_LOG"; then
    echo "ECHEC : aucun test exécuté" >&2
    exit 1
fi
if grep -E 'failed=[1-9]|skipped=[1-9]|refused=[1-9]' "$TEST_LOG" >/dev/null; then
    echo "ECHEC : des tests ont échoué, été ignorés ou refusés" >&2
    exit 1
fi

echo "== blood build --release =="
blood build app.main --release -o build/plume

if [ "$FAST" -eq 0 ]; then
    echo "== helper natif =="
    ./scripts/build-native.sh
    echo "== faux serveur =="
    python3 tools/test_fake_server.py
fi

echo "== gouttelettes =="
./scripts/check-droplets.sh

echo "== recherche de clés =="
DATA_TEST_DIR="build/verify-data"
rm -rf "$DATA_TEST_DIR"
mkdir -p "$DATA_TEST_DIR/audio" "$DATA_TEST_DIR/logs"
printf 'journal de test\n' > "$DATA_TEST_DIR/logs/plume.log"
PLUME_DATA_DIR="$DATA_TEST_DIR" ./scripts/find-secrets.sh

echo "== verifications terminees =="
