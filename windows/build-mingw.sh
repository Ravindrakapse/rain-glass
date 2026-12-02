#!/bin/bash
# Cross-compiles RainGlass.exe from macOS/Linux with mingw-w64 (brew install mingw-w64).
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p build
x86_64-w64-mingw32-windres rainglass.rc -O coff -o build/rainglass.res
x86_64-w64-mingw32-g++ -std=c++17 -O2 -municode -mwindows -DUNICODE -D_UNICODE -DNOMINMAX -DWIN32_LEAN_AND_MEAN \
    src/*.cpp build/rainglass.res -o build/RainGlass.exe \
    -static -static-libgcc -static-libstdc++ \
    -ld3d11 -ldxgi -lwinmm -lwindowscodecs -lole32 -lshell32 -luser32 -lgdi32 -ladvapi32 -luuid
echo "built: windows/build/RainGlass.exe"
