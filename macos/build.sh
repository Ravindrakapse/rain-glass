#!/bin/bash
# Builds Rain Glass.app (no Xcode needed, just the Command Line Tools).
#   ./build.sh            -> build/Rain Glass.app
#   ./build.sh install    -> also copies it to ~/Applications and launches it
set -euo pipefail
cd "$(dirname "$0")"

APP="build/Rain Glass.app"
rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"

swiftc -O -swift-version 5 -target "$(uname -m)-apple-macos14.0" \
    -framework AppKit -framework Metal -framework MetalKit -framework MetalPerformanceShaders \
    -framework ScreenCaptureKit -framework AVFoundation -framework Carbon -framework ServiceManagement \
    Sources/*.swift -o "$APP/Contents/MacOS/RainGlass"

cp Info.plist "$APP/Contents/Info.plist"
codesign --force --sign - --identifier local.rainglass.RainGlass "$APP"
echo "built: $APP"

if [[ "${1:-}" == "install" ]]; then
    mkdir -p "$HOME/Applications"
    pkill -x RainGlass 2>/dev/null || true
    rm -rf "$HOME/Applications/Rain Glass.app"
    cp -R "$APP" "$HOME/Applications/"
    open "$HOME/Applications/Rain Glass.app"
    echo "installed: ~/Applications/Rain Glass.app"
fi
