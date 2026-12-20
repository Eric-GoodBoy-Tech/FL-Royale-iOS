#!/usr/bin/env bash
# build_flai_boot_ios.sh — compile the G7 DEVICE host-bootstrap injection dylib
#                          `libflai_boot.dylib` (source: flai_boot.m).
#
#   bash porting/src/runtime/bridge/ios/build_flai_boot_ios.sh            # device
#   bash porting/src/runtime/bridge/ios/build_flai_boot_ios.sh device     # device
#
# No sudo / no downloads / no signing.  The dylib is built for the device slice
# (platform IOS=2, arm64, minos 15.1 — matching lib_flai_host.dylib, <= the
# exported probe's 17.0) and installed as a sibling of Python.framework inside
# the app's Frameworks/ dir, so its rpath is @loader_path and every dependency
# resolves as @rpath/<name> or @loader_path/... (no absolute paths).
#
# Output under ${OUT:-porting/src/runtime/bridge/ios/build_ios}:
#   device/flai_boot.o
#   device/libflai_boot.dylib
#   flai_boot.build.log
# No delivery copy is written back into the source directory.
set -euo pipefail

IOS="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"     # porting/src/runtime/bridge/ios
AI="$(cd "$IOS/../.." && pwd)"                          # porting/ai-ios
DATA_ROOT="${CR_DATA_ROOT:-$HOME/fl-royale-ios-data}"
OUT="${OUT:-$IOS/build_ios}"
LOG="$OUT/flai_boot.build.log"
DEPLOY="${DEPLOY:-15.1}"

PYXC="$DATA_ROOT/ai-ios/runtime/Python.xcframework/ios-arm64"
PYHEADERS="$PYXC/Python.framework/Headers"
HOST_DEV="$OUT/device/lib_flai_host.dylib"
RT_DEV="$OUT/device/lib_flai_runtime.dylib"
CARRIER="${CARRIER_DEV:-$AI/bridge/libflai_ios.dylib}"
O="$OUT/device"

mkdir -p "$O"
: > "$LOG"

log() { printf '%s\n' "$@" | tee -a "$LOG"; }

[ -f "$IOS/flai_boot.m" ]        || { echo "FATAL: missing $IOS/flai_boot.m" >&2; exit 3; }
[ -d "$PYHEADERS" ]              || { echo "FATAL: no Python headers at $PYHEADERS" >&2; exit 3; }
[ -f "$HOST_DEV" ]               || { echo "FATAL: missing $HOST_DEV (run build_platform_runtime_ios.sh first)" >&2; exit 3; }
[ -f "$RT_DEV" ]                 || { echo "FATAL: missing $RT_DEV" >&2; exit 3; }
[ -f "$CARRIER" ]                || { echo "FATAL: missing $CARRIER" >&2; exit 3; }

SDK="$(xcrun --sdk iphoneos --show-sdk-path)"
TARGET="arm64-apple-ios$DEPLOY"
COMMON=(-target "$TARGET" -isysroot "$SDK" -fobjc-arc -I "$IOS" -I "$PYHEADERS")

{
  echo "=============================================================="
  echo "== libflai_boot.dylib  target=$TARGET"
  echo "==   sdk      = $SDK"
  echo "==   pyheaders= $PYHEADERS"
  echo "==   host     = $HOST_DEV"
  echo "==   runtime  = $RT_DEV"
  echo "==   carrier  = $CARRIER"
  echo "=============================================================="
  echo "== 1/4 syntax-only =="
} | tee -a "$LOG"

set -x
xcrun --sdk iphoneos clang "${COMMON[@]}" -fsyntax-only "$IOS/flai_boot.m" 2>&1 | tee -a "$LOG"
set +x

log "== 2/4 compile object =="
set -x
xcrun --sdk iphoneos clang "${COMMON[@]}" -c "$IOS/flai_boot.m" -o "$O/flai_boot.o" 2>&1 | tee -a "$LOG"
set +x

log "== 3/4 link libflai_boot.dylib =="
LINK=(-target "$TARGET" -isysroot "$SDK" -dynamiclib -fobjc-arc
      -Wl,-install_name,@rpath/libflai_boot.dylib
      -o "$O/libflai_boot.dylib"
      "$O/flai_boot.o"
      "$HOST_DEV" "$RT_DEV" "$CARRIER"
      -F "$PYXC" -framework Python -Wl,-rpath,@loader_path
      -framework Foundation -framework CoreFoundation -lc++)
set -x
xcrun --sdk iphoneos clang "${LINK[@]}" 2>&1 | tee -a "$LOG"
set +x

log "== 4/4 evidence: install_name / deps / arch / platform / nm =="
{
  echo "--- otool -D (install name)"
  otool -D "$O/libflai_boot.dylib"
  echo "--- otool -L (dependencies)"
  otool -L "$O/libflai_boot.dylib"
  echo "--- lipo -info"
  lipo -info "$O/libflai_boot.dylib"
  echo "--- vtool -show-build"
  vtool -show-build "$O/libflai_boot.dylib" 2>&1 | grep -E 'platform|minos|sdk'
  echo "--- nm -gU exported (FLHost/boot/probe hooks)"
  nm -gU "$O/libflai_boot.dylib" | grep -E '_flai_boot_|_FLHost' || true
  echo "--- nm -u undefined (must resolve to @rpath/sibling deps at load)"
  nm -u "$O/libflai_boot.dylib" | grep -E 'FLHost|PyInit|Py_|crprobe' || true
} | tee -a "$LOG"

log "OK -> $O/libflai_boot.dylib"
log "full log -> $LOG"
