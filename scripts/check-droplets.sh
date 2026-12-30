#!/bin/sh
# Petites vérifications de cohérence (« gouttelettes ») :
# - copie Stack UI identique au commit noté dans VERSION (manifeste local + amont) ;
# - constantes de style régénérées depuis tokens.json, aucune couleur en dur dans l'UI ;
# - pas de Pyannote, pas de @skip, pas de TODO dans le code ;
# - icônes et ressources présentes.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

fail() {
    echo "ECHEC (gouttelettes) : $*" >&2
    exit 1
}

# 1. Copie Stack UI : manifeste local.
[ -f VERSION ] || fail "VERSION manquant"
COMMIT=$(tr -d '[:space:]' < VERSION)
[ -f design/stack-ui/manifest.sha256 ] || fail "design/stack-ui/manifest.sha256 manquant"
shasum -a 256 -c design/stack-ui/manifest.sha256 >/dev/null ||
    fail "design/stack-ui ne correspond pas à manifest.sha256"

# Comparaison avec le commit amont (téléchargement vérifié). Si le réseau est absent,
# on se rabat sur une copie locale du dépôt stack-ui si elle est exactement au bon commit.
UPSTREAM_URL=${STACK_UI_RAW:-https://raw.githubusercontent.com/supergeoff/stack-ui}
REMOTE_OK=0
TMP=$(mktemp -d "${TMPDIR:-/tmp}/plume-droplets.XXXXXX")
trap 'rm -rf "$TMP"' EXIT INT TERM
if curl -fsSL --max-time 20 "$UPSTREAM_URL/$COMMIT/tokens.json" -o "$TMP/tokens.json" 2>/dev/null &&
    curl -fsSL --max-time 30 "$UPSTREAM_URL/$COMMIT/fonts/Figtree-Variable.ttf" -o "$TMP/fonts.ttf" 2>/dev/null; then
    cmp -s "$TMP/tokens.json" design/stack-ui/tokens.json ||
        fail "tokens.json diffère du commit $COMMIT de stack-ui"
    cmp -s "$TMP/fonts.ttf" design/stack-ui/fonts/Figtree-Variable.ttf ||
        fail "Figtree-Variable.ttf diffère du commit $COMMIT de stack-ui"
    REMOTE_OK=1
elif [ -d "~/projets/stack-ui/.git" ]; then
    LOCAL_HEAD=$(git -C "~/projets/stack-ui" rev-parse HEAD 2>/dev/null || true)
    if [ "$LOCAL_HEAD" = "$COMMIT" ]; then
        cmp -s "~/projets/stack-ui/tokens.json" design/stack-ui/tokens.json ||
            fail "tokens.json diffère de la copie locale stack-ui"
        cmp -s "~/projets/stack-ui/fonts/Figtree-Variable.ttf" design/stack-ui/fonts/Figtree-Variable.ttf ||
            fail "Figtree-Variable.ttf diffère de la copie locale stack-ui"
    else
        echo "avertissement : stack-ui amont injoignable et copie locale pas au commit $COMMIT" >&2
    fi
else
    echo "avertissement : stack-ui amont injoignable, comparaison limitée au manifeste local" >&2
fi

# 2. Constantes de style régénérées, aucune couleur en dur dans les sources de l'application.
cp pkg/app/tokens.blood "$TMP/tokens.blood.orig"
cp native/plume_tokens.h "$TMP/plume_tokens.h.orig"
python3 tools/gen_tokens.py >/dev/null
if ! cmp -s "$TMP/tokens.blood.orig" pkg/app/tokens.blood; then
    cp "$TMP/tokens.blood.orig" pkg/app/tokens.blood
    cp "$TMP/plume_tokens.h.orig" native/plume_tokens.h
    fail "pkg/app/tokens.blood n'est pas à jour : lancer python3 tools/gen_tokens.py"
fi
if ! cmp -s "$TMP/plume_tokens.h.orig" native/plume_tokens.h; then
    cp "$TMP/plume_tokens.h.orig" native/plume_tokens.h
    fail "native/plume_tokens.h n'est pas à jour : lancer python3 tools/gen_tokens.py"
fi
if grep -R -n -I -E '#[0-9A-Fa-f]{3,8}\b|rgba?\(' pkg/app --include='*.blood' | grep -v '^pkg/app/tokens.blood:' > "$TMP/colors.txt"; then
    if [ -s "$TMP/colors.txt" ]; then
        cat "$TMP/colors.txt" >&2
        fail "couleur en dur dans pkg/app (utiliser les constantes de tokens.blood)"
    fi
fi

# 3. Interdits : Pyannote dans le code, @skip, TODO.
if find pkg native tools scripts -type f ! -name check-droplets.sh -print0 |
    xargs -0 grep -n -I -i -E 'pyannote' 2>/dev/null > "$TMP/py.txt"; then
    cat "$TMP/py.txt" >&2
    fail "Pyannote interdit dans le code"
fi
if find pkg -type f -name '*.blood' -print0 |
    xargs -0 grep -n -I '@skip' 2>/dev/null > "$TMP/skip.txt"; then
    cat "$TMP/skip.txt" >&2
    fail "@skip interdit"
fi
if find pkg native tools -type f ! -name check-droplets.sh -print0 |
    xargs -0 grep -n -I -E '\b(TODO|FIXME|XXX)\b' 2>/dev/null > "$TMP/todo.txt"; then
    cat "$TMP/todo.txt" >&2
    fail "TODO/FIXME interdit dans le code livré"
fi

# 4. Ressources présentes.
for f in \
    icones/plume-sombre.icns icones/plume-clair.icns icones/plume-barre-des-menus.svg \
    icones/plume-clair.ico icones/plume-sombre.ico \
    assets/essai-deux-voix.flac design/stack-ui/fonts/Figtree-Variable.ttf \
    design/plume-ui.json design/plume-fonts/Figtree-Regular.ttf \
    design/plume-fonts/Figtree-Medium.ttf design/plume-fonts/Figtree-SemiBold.ttf \
    design/plume-fonts/OFL.txt native/plume_tokens.h \
    tools/gen_tokens.py \
    packaging/windows/install.ps1 packaging/windows/uninstall.ps1 packaging/windows/LISEZ-MOI.txt \
    scripts/build-native-win.ps1 scripts/package-windows.ps1 scripts/verify-windows.ps1 \
    pkg/app/win/app_native_win.c pkg/app/win/plume-clair.ico \
    native/win/common.c native/win/http_win.c native/win/keychain_win.c \
    native/win/audio_win.c native/win/ui_win.c native/win/import_win.c native/win/main.c; do
    [ -s "$f" ] || fail "ressource manquante : $f"
done

echo "ok: gouttelettes (stack-ui, jetons, interdits, ressources)"
