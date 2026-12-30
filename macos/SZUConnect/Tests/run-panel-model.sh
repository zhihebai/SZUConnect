#!/bin/bash
# Exercises the native presentation from public model operations. No status item,
# permission prompts, network services, default profile, or credential store.
set -eu
TEST_ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
BUILD=$(mktemp -d "${TMPDIR:-/tmp}/szu-panel.XXXXXX")
trap 'rm -rf "$BUILD"' EXIT HUP INT TERM
cd "$TEST_ROOT/Sources"
for unit in SrunCore CampusPhysicalCurl; do
    xcrun --sdk macosx clang++ -std=c++17 -c "$unit.cpp" -o "$BUILD/$unit.o"
done
# The test executable supplies the entry point.
sed 's/^@main struct SZUConnectApp/struct SZUConnectApp/' SZUConnectApp.swift > "$BUILD/SZUConnectApp.swift"
files=()
for source in *.swift Generated/*.swift; do
    if [[ "$source" != SZUConnectApp.swift ]]; then files+=("$source"); fi
done
xcrun --sdk macosx swiftc -parse-as-library -swift-version 5 -j 4 -module-cache-path "$BUILD/cache" \
    -import-objc-header SrunCore.h "${files[@]}" "$BUILD/SZUConnectApp.swift" \
    "$TEST_ROOT/Tests/PanelModelTests.swift" "$TEST_ROOT/Tests/LinkMotionTests.swift" "$BUILD/SrunCore.o" "$BUILD/CampusPhysicalCurl.o" \
    -lcurl -Xlinker -lc++ -o "$BUILD/panel"
"$BUILD/panel"
