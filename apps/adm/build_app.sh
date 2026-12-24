#!/bin/bash
# Construit "SAWTCH ADM.app" (macOS 11+), sans Xcode ni JUCE :  apps/adm/build_app.sh <dossier de sortie> [version] [options clang]
# Universel par defaut ; ARCHS="arm64" pour une seule architecture.
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"; out="$1"; ver="${2:-0.1.0}"; shift; [ $# -gt 0 ] && shift
app="$out/SAWTCH ADM.app"
if [ -e "$app" ]; then echo "existe deja : $app" >&2; exit 1; fi
mkdir -p "$app/Contents/MacOS" "$app/Contents/Resources"
flags=(); for a in ${ARCHS:-arm64 x86_64}; do flags+=(-arch "$a"); done
clang++ "${flags[@]}" -O2 -std=c++17 -fobjc-arc -Wall -Wextra -Wno-missing-braces -mmacosx-version-min=11.0 -I"$root/core" -I"$root/core/adm" "$@" "$root/apps/adm/AdmApp.mm" \
  -framework Cocoa -framework WebKit -framework AudioToolbox -framework AVFoundation -framework CoreAudio -framework CoreMIDI -framework Security -o "$app/Contents/MacOS/SAWTCH ADM"
sed "s/@VERSION@/$ver/g" "$root/apps/adm/Info.plist" > "$app/Contents/Info.plist"
cp "$root/apps/adm/adm.html" "$root/apps/adm/AppIcon.icns" "$root/Resources/hrtf_sadie_d2_48k.bin" "$app/Contents/Resources/"
plutil -lint -s "$app/Contents/Info.plist"
codesign --force -s - "$app"; codesign --verify --strict "$app"
echo "$app"
