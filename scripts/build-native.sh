#!/bin/sh
# Compile le helper natif Objective-C de Plume vers build/plume-native.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT="$ROOT/build"
mkdir -p "$OUT"

clang -fobjc-arc -O2 -Wall -Wextra -Wno-unused-parameter -Wno-deprecated-declarations \
  -mmacosx-version-min=15.0 \
  -Wl,-sectcreate,__TEXT,__info_plist,"$ROOT/native/plume-native-Info.plist" \
  -framework Foundation \
  -framework AppKit \
  -framework AVFoundation \
  -framework CoreAudio \
  -framework CoreMedia \
  -framework AudioToolbox \
  -framework Security \
  -framework UserNotifications \
  -framework CoreGraphics \
  -framework Carbon \
  -framework IOKit \
  -framework QuartzCore \
  -o "$OUT/plume-native" "$ROOT/native/plume-native.m"

echo "built $OUT/plume-native"
