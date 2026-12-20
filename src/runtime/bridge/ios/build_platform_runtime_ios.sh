#!/usr/bin/env bash
# build_platform_runtime_ios.sh — compile the G7 platform runtime for the
# iOS DEVICE and iOS SIMULATOR slices (sibling of the proven macabi builder
# build_platform_runtime.sh; this file never edits that one).
#
# Builds, with no sudo / no downloads / no signing:
#   * porting/src/runtime/bridge/ios/{FLPlatformRuntime.mm,flai_runtime_module.m}
#     -> _flai_runtime extension dylib  `lib_flai_runtime.dylib`;
#   * porting/src/runtime/bridge/ios/flai_host_bootstrap.m
#     -> host integration scaffold      `lib_flai_host.dylib`;
#   for both the iphoneos (device, platform IOS=2) and iphonesimulator
#   (platform IOSSIMULATOR=7) SDKs.
#
#   bash porting/src/runtime/bridge/ios/build_platform_runtime_ios.sh           # device + sim
#   bash porting/src/runtime/bridge/ios/build_platform_runtime_ios.sh device    # device only
#   bash porting/src/runtime/bridge/ios/build_platform_runtime_ios.sh sim       # sim only
#
# Output (scratch): porting/src/runtime/bridge/ios/build_ios/{device,sim}/
#   lib_flai_runtime.dylib   (install_name @rpath/lib_flai_runtime.dylib)
#   lib_flai_host.dylib      (install_name @rpath/lib_flai_host.dylib)
#
# The two dylibs are installed as siblings of Python.framework inside the app's
# Frameworks/ dir, so the runtime rpath is @loader_path (mirrors the macabi
# builder); lib_flai_host.dylib additionally weak-links libflai_ios.dylib on the
# same @loader_path.  No source file is modified.
set -euo pipefail

IOS="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"          # porting/src/runtime/bridge/ios
AI="$(cd "$IOS/../.." && pwd)"                               # porting/ai-ios
DATA_ROOT="${CR_DATA_ROOT:-$HOME/fl-royale-ios-data}"
OUT="${OUT:-$IOS/build_ios}"
WHICH="${1:-all}"

# Explicit carrier override is required by the product builder; legacy callers
# retain their original path, but neither may silently link without it.

# minos 15.1 matches the proven CPython/carrier iOS slices (Python.framework is
# 13.0, carrier is 15.1); keeping the runtime at 15.1 keeps the carrier chain
# coherent and <= the exported probe's 17.0.
DEPLOY="${DEPLOY:-15.1}"

log() { printf '%s\n' "$@" | tee -a "$OUT/build.log"; }

build_one() {
  local name="$1" target="$2" sdkname="$3" pylib="$4" carrier="$5"
  local sdk; sdk="$(xcrun --sdk "$sdkname" --show-sdk-path)"
  local O="$OUT/$name"
  mkdir -p "$O"
  local PYHEADERS="$pylib/Python.framework/Headers"
  [ -d "$PYHEADERS" ] || { echo "FATAL: no Python headers at $PYHEADERS" >&2; exit 3; }
  [ -f "$pylib/Python.framework/Python" ] || { echo "FATAL: missing Python binary" >&2; exit 3; }
  [ -f "$carrier" ] || { echo "FATAL: missing carrier: $carrier" >&2; exit 3; }

  local COMMON=(-target "$target" -isysroot "$sdk" -fobjc-arc -I "$IOS" -I "$PYHEADERS")
  local SOURCES=(FLPlatformRuntime.mm flai_runtime_module.m flai_host_bootstrap.m)

  {
    echo
    echo "=============================================================="
    echo "== $name  target=$target"
    echo "==   sdk    = $sdk"
    echo "==   pylib  = $pylib"
    echo "==   carrier= $carrier"
    echo "=============================================================="
    echo "== 1/5 syntax-only =="
  } | tee -a "$OUT/build.log"

  local src base
  for src in "${SOURCES[@]}"; do
    set -x
    xcrun --sdk "$sdkname" clang "${COMMON[@]}" -fsyntax-only "$IOS/$src"
    set +x
  done | tee -a "$OUT/build.log"

  log "== 2/5 compile .o =="
  for src in "${SOURCES[@]}"; do
    base="${src%.*}"
    set -x
    xcrun --sdk "$sdkname" clang "${COMMON[@]}" -c "$IOS/$src" -o "$O/$base.o"
    set +x
  done | tee -a "$OUT/build.log"

  log "== 3/5 link lib_flai_runtime.dylib =="
  local LINK=(-target "$target" -isysroot "$sdk" -dynamiclib -fobjc-arc
              -Wl,-install_name,@rpath/lib_flai_runtime.dylib
              -o "$O/lib_flai_runtime.dylib"
              "$O/FLPlatformRuntime.o" "$O/flai_runtime_module.o"
              -framework Foundation -framework CoreFoundation -lc++)
  LINK+=(-F "$pylib" -framework Python -Wl,-rpath,@loader_path)
  set -x
  xcrun --sdk "$sdkname" clang "${LINK[@]}"
  set +x
  # (set -x stream is merged by the caller's tee)

  log "== 4/5 link lib_flai_host.dylib (host scaffold) =="
  local HOSTLINK=(-target "$target" -isysroot "$sdk" -dynamiclib -fobjc-arc
                  -Wl,-install_name,@rpath/lib_flai_host.dylib
                  -o "$O/lib_flai_host.dylib"
                  "$O/flai_host_bootstrap.o")
  HOSTLINK+=("$O/lib_flai_runtime.dylib" "$carrier")
  HOSTLINK+=(-framework Foundation -framework CoreFoundation -lc++)
  HOSTLINK+=(-F "$pylib" -framework Python -Wl,-rpath,@loader_path)
  set -x
  xcrun --sdk "$sdkname" clang "${HOSTLINK[@]}"
  set +x

  log "== 5/5 nm -gU key symbols =="
  set -x
  nm -gU "$O/lib_flai_runtime.dylib" | grep -E '_PyInit__flai_runtime|_OBJC_CLASS_\$_FL' || true
  nm -gU "$O/lib_flai_host.dylib"  | grep -E '_FLHost' || true
  set +x
  log "lib_flai_runtime symbols: $(nm -gU "$O/lib_flai_runtime.dylib" | grep -cE '_PyInit__flai_runtime|_OBJC_CLASS_\$_FL')"
  log "lib_flai_host symbols:    $(nm -gU "$O/lib_flai_host.dylib"  | grep -cE '_FLHost')"
  log "OK -> $O/lib_flai_runtime.dylib + $O/lib_flai_host.dylib"
}

mkdir -p "$OUT"
: > "$OUT/build.log"

DEV_PY="$DATA_ROOT/ai-ios/runtime/Python.xcframework/ios-arm64"
SIM_PY="$DATA_ROOT/ai-ios/runtime/Python.xcframework/ios-arm64_x86_64-simulator"
DEV_CARRIER="${CARRIER_DEV:-$AI/bridge/libflai_ios.dylib}"
SIM_CARRIER="$AI/bridge/libflai_ios-simulator.dylib"

case "$WHICH" in
  device) build_one device "arm64-apple-ios$DEPLOY"            iphoneos        "$DEV_PY" "$DEV_CARRIER" ;;
  sim)    build_one sim    "arm64-apple-ios$DEPLOY-simulator"  iphonesimulator "$SIM_PY" "$SIM_CARRIER" ;;
  all)
    build_one device "arm64-apple-ios$DEPLOY"           iphoneos        "$DEV_PY" "$DEV_CARRIER"
    build_one sim    "arm64-apple-ios$DEPLOY-simulator" iphonesimulator "$SIM_PY" "$SIM_CARRIER"
    ;;
  *) echo "usage: $0 [device|sim|all]" >&2; exit 2 ;;
esac

echo
echo "done -> $OUT   (full log: $OUT/build.log)"
