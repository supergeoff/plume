#!/bin/sh
# Construit, signe avec le certificat local stable et installe /Applications/Plume.app.
# Variables facultatives :
#   PLUME_APP_VERSION=4.0.5        version affichée
#   PLUME_SIGN_IDENTITY="..."      identité de signature (défaut : Plume Local Code Signing ; "-" = ad hoc pour la CI)
#   PLUME_NO_INSTALL=1             ne pas copier dans /Applications (laisse dist/Plume.app)
#   PLUME_APP_DEST=/chemin         autre destination que /Applications/Plume.app
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

export PATH="$HOME/.blood/toolchains/v0.0.28:$PATH"
export BLOOD_TOOLCHAIN_AUTO=1

VERSION=${PLUME_APP_VERSION:-4.0.5}
VERSION=${VERSION#v}
IDENTITY=${PLUME_SIGN_IDENTITY:-"Plume Local Code Signing"}
DEST=${PLUME_APP_DEST:-/Applications/Plume.app}

if [ "$IDENTITY" != "-" ]; then
    if ! security find-identity -v -p codesigning | grep -qF "$IDENTITY"; then
        echo "ECHEC : identité de signature introuvable : $IDENTITY" >&2
        echo "Créer et importer le certificat local (toujours le même) avant de construire." >&2
        exit 1
    fi
fi

echo "== compilation Blood (release) =="
blood build app.main --release -o build/plume

echo "== helper natif =="
./scripts/build-native.sh

echo "== bundle =="
APP="$ROOT/dist/Plume.app"
rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"
mkdir -p "$APP/Contents/Helpers/PlumeNative.app/Contents/MacOS"
cp build/plume "$APP/Contents/MacOS/Plume"
cp build/plume-native "$APP/Contents/Helpers/PlumeNative.app/Contents/MacOS/plume-native"
cp native/plume-native-Info.plist "$APP/Contents/Helpers/PlumeNative.app/Contents/Info.plist"
/usr/libexec/PlistBuddy -c "Set :CFBundleShortVersionString $VERSION" "$APP/Contents/Helpers/PlumeNative.app/Contents/Info.plist"
/usr/libexec/PlistBuddy -c "Set :CFBundleVersion $VERSION" "$APP/Contents/Helpers/PlumeNative.app/Contents/Info.plist"
chmod 755 "$APP/Contents/MacOS/Plume" "$APP/Contents/Helpers/PlumeNative.app/Contents/MacOS/plume-native"

cp icones/plume-clair.icns "$APP/Contents/Resources/plume-clair.icns"
cp icones/plume-sombre.icns "$APP/Contents/Resources/plume-sombre.icns"
cp icones/plume-barre-des-menus.svg "$APP/Contents/Resources/plume-barre-des-menus.svg"
cp assets/essai-deux-voix.flac "$APP/Contents/Resources/essai-deux-voix.flac"
mkdir -p "$APP/Contents/Resources/fonts" "$APP/Contents/Resources/stack-ui"
cp design/plume-fonts/Figtree-Regular.ttf "$APP/Contents/Resources/fonts/Figtree-Regular.ttf"
cp design/plume-fonts/Figtree-Medium.ttf "$APP/Contents/Resources/fonts/Figtree-Medium.ttf"
cp design/plume-fonts/Figtree-SemiBold.ttf "$APP/Contents/Resources/fonts/Figtree-SemiBold.ttf"
cp design/plume-fonts/OFL.txt "$APP/Contents/Resources/fonts/OFL.txt"
cp design/stack-ui/tokens.json "$APP/Contents/Resources/stack-ui/tokens.json"
cp VERSION "$APP/Contents/Resources/stack-ui/VERSION"
printf 'APPL????' > "$APP/Contents/PkgInfo"

cat > "$APP/Contents/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleDevelopmentRegion</key>
    <string>fr</string>
    <key>CFBundleDisplayName</key>
    <string>Plume</string>
    <key>CFBundleExecutable</key>
    <string>Plume</string>
    <key>CFBundleIdentifier</key>
    <string>com.plume.app</string>
    <key>CFBundleIconFile</key>
    <string>plume-clair</string>
    <key>CFBundleInfoDictionaryVersion</key>
    <string>6.0</string>
    <key>CFBundleLocalizations</key>
    <array>
        <string>fr</string>
    </array>
    <key>CFBundleName</key>
    <string>Plume</string>
    <key>CFBundlePackageType</key>
    <string>APPL</string>
    <key>CFBundleShortVersionString</key>
    <string>$VERSION</string>
    <key>CFBundleVersion</key>
    <string>$VERSION</string>
    <key>LSMinimumSystemVersion</key>
    <string>15.0</string>
    <key>LSApplicationCategoryType</key>
    <string>public.app-category.productivity</string>
    <key>NSHighResolutionCapable</key>
    <true/>
    <key>NSPrincipalClass</key>
    <string>NSApplication</string>
    <key>NSMicrophoneUsageDescription</key>
    <string>Plume utilise le micro pour enregistrer vos dictées et vos réunions.</string>
    <key>NSAudioCaptureUsageDescription</key>
    <string>Plume enregistre le son de la réunion (participants distants) avec le micro.</string>
    <key>NSAppleEventsUsageDescription</key>
    <string>Plume ouvre le dossier d'export et les réglages système demandés.</string>
</dict>
</plist>
EOF

echo "== signature ($IDENTITY) =="
# Une signature ad hoc change à chaque construction, et macOS oublierait les autorisations à chaque
# version : l'exigence de signature porte donc sur l'identifiant, le même pour l'application et son helper.
sign() {
    if [ "$IDENTITY" = "-" ]; then
        codesign --force --sign - --identifier com.plume.app \
            --requirements '=designated => identifier "com.plume.app"' "$1"
    else
        codesign --force --sign "$IDENTITY" --identifier com.plume.app "$1"
    fi
}
sign "$APP/Contents/Helpers/PlumeNative.app/Contents/MacOS/plume-native"
sign "$APP/Contents/Helpers/PlumeNative.app"
sign "$APP/Contents/MacOS/Plume"
sign "$APP"
codesign --verify --deep --strict "$APP"

echo "== installation =="
if [ "${PLUME_NO_INSTALL:-0}" = "1" ]; then
    echo "bundle prêt : $APP"
else
    rm -rf "$DEST"
    mkdir -p "$(dirname "$DEST")"
    ditto "$APP" "$DEST"
    codesign --verify --deep --strict "$DEST"
    echo "installé : $DEST"
fi
