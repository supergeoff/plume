#!/bin/sh
# Empaquette dist/Plume.app pour une release GitHub : DMG (glisser dans Applications), ZIP et SHA256SUMS.
# Usage : ./scripts/package-release.sh <version> [dossier_sortie]
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

VERSION=${1:-}
[ -n "$VERSION" ] || { echo "usage : $0 <version> [dossier_sortie]" >&2; exit 2; }
VERSION=${VERSION#v}
OUT=${2:-"$ROOT/release"}
APP="$ROOT/dist/Plume.app"

[ -d "$APP" ] || { echo "ECHEC : $APP absent (lancer scripts/build-app.sh)" >&2; exit 1; }
codesign --verify --deep --strict "$APP"

rm -rf "$OUT"
mkdir -p "$OUT"
STAGE=$(mktemp -d "${TMPDIR:-/tmp}/plume-package.XXXXXX")
STAGE=$(cd "$STAGE" && pwd -P)
MNT="$STAGE/mnt"
cleanup() {
    if [ -d "$MNT" ] && mount | grep -qF " on $MNT "; then
        hdiutil detach "$MNT" >/dev/null 2>&1 || hdiutil detach -force "$MNT" >/dev/null 2>&1 || true
    fi
    rm -rf "$STAGE"
}
trap cleanup EXIT INT TERM

# L'image est créée vide puis remplie après montage : sur macOS 26, `hdiutil create -srcfolder`
# échoue au démontage de son image temporaire (« Ressource occupée »).
APP_MB=$(du -sm "$APP" | awk '{print $1}')
SIZE_MB=$((APP_MB + 64))
RW="$STAGE/plume-rw.dmg"
DMG="$OUT/Plume-$VERSION-macos-arm64.dmg"
ZIP="$OUT/Plume-$VERSION-macos-arm64.zip"
mkdir -p "$MNT"
hdiutil create -quiet -size "${SIZE_MB}m" -fs HFS+ -volname "Plume $VERSION" "$RW"
hdiutil attach -nobrowse -noverify -mountpoint "$MNT" "$RW" >/dev/null
cp -R "$APP" "$MNT/Plume.app"
ln -s /Applications "$MNT/Applications"
cat > "$MNT/LISEZ-MOI.txt" <<DOC
Plume $VERSION pour macOS 15 ou plus récent (Apple Silicon).

1. Glissez Plume dans le dossier Applications.
2. Au premier lancement, faites un clic droit sur Plume puis « Ouvrir » (l'application est signée
   localement, sans identifiant Apple Developer). Vous pouvez aussi retirer la quarantaine :
   xattr -dr com.apple.quarantine /Applications/Plume.app
3. Ouvrez Plume et suivez le guide des autorisations (micro, son du système, accessibilité,
   notifications), puis renseignez les adresses, clés et modèles des serveurs dans Réglages.
DOC
sync
hdiutil detach "$MNT" >/dev/null
hdiutil convert -quiet "$RW" -format UDZO -o "$DMG"
ditto -c -k --keepParent "$APP" "$ZIP"
(
    cd "$OUT"
    shasum -a 256 "$(basename "$DMG")" "$(basename "$ZIP")" > SHA256SUMS.txt
)
cleanup
trap - EXIT INT TERM
ls -lh "$OUT"
