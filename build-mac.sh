#!/bin/sh
# Builds "Live Meter.app" (Apple Silicon and Intel) on a Mac with the Xcode command line tools.
set -e
cd "$(dirname "$0")"
VERSION=$(cat VERSION)
APP="build/Live Meter.app"
rm -rf "$APP" build/icon.iconset
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources" build/icon.iconset
clang++ -std=c++17 -fobjc-arc -O2 -arch arm64 -arch x86_64 -mmacosx-version-min=14.2 \
    src/mac/main.mm -o "$APP/Contents/MacOS/Live Meter" \
    -framework Cocoa -framework Carbon -framework CoreAudio -framework AudioToolbox -framework ServiceManagement
sed "s/@VERSION@/$VERSION/g" src/mac/Info.plist > "$APP/Contents/Info.plist"
for s in 16 32 128 256 512; do
    sips -z $s $s assets/icon-1024.png --out "build/icon.iconset/icon_${s}x${s}.png" >/dev/null
    sips -z $((s * 2)) $((s * 2)) assets/icon-1024.png --out "build/icon.iconset/icon_${s}x${s}@2x.png" >/dev/null
done
iconutil -c icns build/icon.iconset -o "$APP/Contents/Resources/AppIcon.icns"
codesign --force --deep --sign - "$APP"   # ad-hoc, so macOS can remember the permission
ditto -c -k --keepParent "$APP" "build/Live Meter macOS.zip"
echo "Built $APP ($VERSION)"
