#!/bin/sh
# Petites vérifications de cohérence (« gouttelettes ») :
# - police identique à celle de la version épinglée de Stack UI ;
# - aucune couleur en dur dans l'UI ;
# - pas de Pyannote, pas de @skip, pas de TODO dans le code ;
# - icônes et ressources présentes.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

fail() {
    echo "ECHEC (gouttelettes) : $*" >&2
    exit 1
}

TMP=$(mktemp -d "${TMPDIR:-/tmp}/plume-droplets.XXXXXX")
trap 'rm -rf "$TMP"' EXIT INT TERM

# 1. Police identique à celle de la version de Stack UI épinglée dans pkg/app/package.blood.
TAG=$(sed -n 's|.*supergeoff/stack-ui", tag: "\([^"]*\)".*|\1|p' pkg/app/package.blood)
[ -n "$TAG" ] || fail "version de stack_ui introuvable dans pkg/app/package.blood"
if curl -fsSL --max-time 30 "https://raw.githubusercontent.com/supergeoff/stack-ui/$TAG/fonts/Figtree-Variable.ttf" \
    -o "$TMP/police.ttf" 2>/dev/null; then
    cmp -s "$TMP/police.ttf" design/stack-ui/fonts/Figtree-Variable.ttf ||
        fail "Figtree-Variable.ttf diffère de la version $TAG de stack-ui"
else
    echo "avertissement : stack-ui injoignable, police non comparée à la version $TAG" >&2
fi

# 2. Aucune couleur en dur dans les sources de l'application.
if grep -R -n -I -E '#[0-9A-Fa-f]{3,8}\b|rgba?\(|Color\.(from_rgb|srgb)\(' pkg/app --include='*.blood' > "$TMP/colors.txt"; then
    cat "$TMP/colors.txt" >&2
    fail "couleur en dur dans pkg/app (utiliser la palette de stack_ui)"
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
    design/plume-fonts/Figtree-Regular.ttf \
    design/plume-fonts/Figtree-Medium.ttf design/plume-fonts/Figtree-SemiBold.ttf \
    design/plume-fonts/OFL.txt native/plume_tokens.h \
    packaging/windows/plume.wxs scripts/build-msi.ps1 scripts/check-msi.ps1 \
    scripts/build-native-win.ps1 scripts/package-windows.ps1 scripts/verify-windows.ps1 \
    pkg/app/win/app_native_win.c pkg/app/win/plume-clair.ico \
    native/win/common.c native/win/http_win.c native/win/keychain_win.c \
    native/win/audio_win.c native/win/ui_win.c native/win/import_win.c native/win/main.c; do
    [ -s "$f" ] || fail "ressource manquante : $f"
done

echo "ok: gouttelettes (police, couleurs, interdits, ressources)"
