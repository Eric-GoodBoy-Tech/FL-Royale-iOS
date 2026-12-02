#!/usr/bin/env bash
# build_flshell_device.sh — DEVICE (platform 2 / iphoneos) builder for the L7
# product-face shell dylib, kept in porting/tools/ so the DEVICE slice no longer
# depends on the OUT-OF-DATE evidence/device-standard/scripts/build_flshell_device.sh
# (which compiles only 2 of the canonical 5 Swift sources and therefore fails).
#
# THIS FILE IS THE FIX for device-slice-report.md §2 D3 and §8.  It is the
# device variant of src/shell/skeleton/build_flshell.sh and
# compiles the SAME canonical 5-file Swift source set, for real hardware:
#
#   ShellSurface.swift  ResourceBootstrap.swift  ProductLoop.swift
#   DeckStore.swift     ShellE2E.swift
#
# The canonical builder targets arm64-apple-ios17.0-simulator (platform 7);
# this variant targets arm64-apple-ios17.0 (iPhoneOS SDK, platform 2) so the
# carried shell is loadable by a real-device dyld.
#
# Sources are READ-ONLY references into src/shell/skeleton/.
# This script does NOT modify anything under porting/evidence/**.
#
# Usage:  bash porting/tools/build_flshell_device.sh [OUT_DIR]
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SKEL="$HERE/../src/shell/skeleton"
export DEVELOPER_DIR="${DEVELOPER_DIR:-/Applications/Xcode-27.2.0-Beta.app/Contents/Developer}"
export PATH="$DEVELOPER_DIR/usr/bin:$DEVELOPER_DIR/Toolchains/XcodeDefault.xctoolchain/usr/bin:$PATH"

SWIFT_SRCS=(
  "$SKEL/ShellSurface.swift"
  "$SKEL/ResourceBootstrap.swift"
  "$SKEL/ProductLoop.swift"
  "$SKEL/DeckStore.swift"
  "$SKEL/ShellE2E.swift"
)

for f in "${SWIFT_SRCS[@]}" "$SKEL/flshell_control.c" "$SKEL/flshell_install.m" \
         "$SKEL/FlShellBridge.h"; do
  [ -f "$f" ] || { echo "build_flshell_device.sh: FATAL: missing source $f" >&2; exit 3; }
done

OUT="${1:-/tmp/device-standard/flshell-build}"
SDK="$(xcrun --sdk iphoneos --show-sdk-path)"
TARGET="arm64-apple-ios17.0"
DYLIB="$OUT/libflshell.dylib"

rm -rf "$OUT"; mkdir -p "$OUT"

echo "== 1/3 C control client + ObjC constructor -> objects (device) =="
clang -target "$TARGET" -isysroot "$SDK" -O2 -Wall -Wextra -Werror -fPIC \
  -c "$SKEL/flshell_control.c" -o "$OUT/flshell_control.o"
clang -target "$TARGET" -isysroot "$SDK" -O2 -Wall -Wextra \
  -c "$SKEL/flshell_install.m" -o "$OUT/flshell_install.o"

echo "== 2/3 SwiftUI surface + resource bootstrap + product loop + deck store + e2e -> libflshell.dylib (device) =="
echo "    swift sources (canonical 5): ${SWIFT_SRCS[*]##*/}"
xcrun swiftc -swift-version 5 -O -target "$TARGET" -sdk "$SDK" \
  -parse-as-library -emit-library -module-name FlShell \
  -import-objc-header "$SKEL/FlShellBridge.h" \
  "${SWIFT_SRCS[@]}" \
  "$OUT/flshell_control.o" "$OUT/flshell_install.o" \
  -Xlinker -install_name -Xlinker @loader_path/Frameworks/libflshell.dylib \
  -framework SwiftUI -framework UIKit -framework Foundation \
  -o "$DYLIB"

echo "== 3/3 ad-hoc sign =="
codesign --force --sign - --timestamp=none "$DYLIB"
codesign --verify --strict "$DYLIB"

echo "== artifacts =="
echo "dylib    $DYLIB"
echo "sha256   $(shasum -a 256 "$DYLIB" | cut -d' ' -f1)"
echo "install  $(otool -D "$DYLIB" | tail -1)"
echo "BUILD_FLSHELL_DEVICE_OK $DYLIB"
