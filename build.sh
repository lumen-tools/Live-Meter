#!/bin/sh
# Builds "Live Meter.exe" with MinGW-w64 (cross-compiled on Linux, e.g. Ubuntu: apt install g++-mingw-w64-x86-64).
set -e
cd "$(dirname "$0")"
VERSION=$(cat VERSION)
NUMBERS=$(echo "$VERSION" | awk -F. '{printf "%d,%d,%d,0", $1, $2, $3}')
mkdir -p build
x86_64-w64-mingw32-windres -I src -DLM_VERSION_NUMBERS="$NUMBERS" -DLM_VERSION_STRING="\\\"$VERSION\\\"" \
    src/resource.rc -O coff -o build/resource.o
x86_64-w64-mingw32-g++ -std=c++17 -O2 -municode -mwindows -static -s -DLM_VERSION="\"$VERSION\"" \
    src/main.cpp build/resource.o -o "build/Live Meter.exe" \
    -lole32 -luuid -lcomctl32 -lgdi32 -luser32 -lshell32 -ladvapi32
echo "Built build/Live Meter.exe ($VERSION)"
