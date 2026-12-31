#!/bin/sh
# Vérifie que dist/Plume.app garde sa propre identité face aux autorisations de macOS, même lancé par
# un autre programme, et que sa signature garde la même exigence d'une version à l'autre.
# Usage : ./scripts/check-identity.sh (après build-app.sh). Données dans un dossier temporaire.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
APP="$ROOT/dist/Plume.app"
TMP=$(mktemp -d "${TMPDIR:-/tmp}/plume-identite.XXXXXX")
PIDS=""
trap 'for p in $PIDS; do kill "$p" 2>/dev/null || true; done; rm -rf "$TMP"' EXIT INT TERM

cat > "$TMP/sonde.c" <<'C'
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/types.h>
int main(int argc, char **argv) {
    pid_t (*f)(pid_t) = (pid_t (*)(pid_t))dlsym(RTLD_DEFAULT, "responsibility_get_pid_responsible_for_pid");
    if (f == NULL || argc < 2) return 1;
    printf("%d\n", f(atoi(argv[1])));
    return 0;
}
C
clang -o "$TMP/sonde" "$TMP/sonde.c"

# Témoin : un programme ordinaire lancé d'ici appartient à un autre, sinon le contrôle ne prouve rien.
sleep 60 & TEMOIN=$!
PIDS="$TEMOIN"
[ "$("$TMP/sonde" "$TEMOIN")" != "$TEMOIN" ] || { echo "ECHEC : témoin déjà responsable de lui-même" >&2; exit 1; }

PLUME_DATA_DIR="$TMP/donnees" "$APP/Contents/MacOS/Plume" > "$TMP/journal" 2>&1 & PLUME=$!
PIDS="$PIDS $PLUME"
sleep 8
kill -0 "$PLUME" 2>/dev/null || { echo "ECHEC : Plume s'est arrêté" >&2; cat "$TMP/journal" >&2; exit 1; }
HELPER=$(pgrep -P "$PLUME" plume-native || true)
[ -n "$HELPER" ] || { echo "ECHEC : helper absent" >&2; exit 1; }
echo "Plume $PLUME : responsable $("$TMP/sonde" "$PLUME")"
echo "helper $HELPER : responsable $("$TMP/sonde" "$HELPER")"
[ "$("$TMP/sonde" "$PLUME")" = "$PLUME" ] || { echo "ECHEC : Plume dépend du programme qui l'a lancé" >&2; exit 1; }
[ "$("$TMP/sonde" "$HELPER")" = "$PLUME" ] || { echo "ECHEC : le helper ne dépend pas de Plume" >&2; exit 1; }

# Le helper doit répondre par true ou false : un 1 serait lu comme un refus par Plume.
REPONSE=$( (printf '{"id":1,"cmd":"permissions.status"}\n'; sleep 3) | "$APP/Contents/Helpers/PlumeNative.app/Contents/MacOS/plume-native" | grep '"microphone"' | head -1)
echo "$REPONSE"
echo "$REPONSE" | grep -Eq '"accessibility": ?(true|false)' || { echo "ECHEC : réponse d'accessibilité illisible" >&2; exit 1; }

for f in "$APP" "$APP/Contents/Helpers/PlumeNative.app"; do
    codesign -d -r- "$f" 2>&1 | grep 'designated =>'
    if codesign -d -r- "$f" 2>&1 | grep -q 'cdhash'; then echo "ECHEC : signature liée à cette seule version : $f" >&2; exit 1; fi
done
echo "ok: une seule identité, com.plume.app"
