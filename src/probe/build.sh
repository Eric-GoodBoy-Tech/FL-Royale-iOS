#!/usr/bin/env bash
#
# build.sh — build libcrprobe_ios.dylib with the SYSTEM clang (never the NDK),
# ad-hoc sign it, and (for host-runnable targets) build the self-proof host.
#
#   bash build.sh                      # macos      (default, unchanged behaviour)
#   bash build.sh --target=maccatalyst # macCatalyst client copy on this Mac
#   bash build.sh --target=ios-sim     # iOS Simulator slice (platform 7)
#   bash build.sh --target=ios-device  # iOS device slice (platform 2, build only)
#   bash build.sh --target=ios         # alias of ios-device
#
# Extra flags (used by bridge-check.sh for the address-table test variants):
#   --offsets-header=FILE   use this generated offset table instead of
#                           regenerating src/probe_offsets_generated.h
#   --out-dir=DIR           write artifacts to DIR (default build[/<target>])
#
# Target platforms (LC_BUILD_VERSION platform, verified with vtool -show-build):
#   macos=1  maccatalyst=6  ios-sim=7  ios-device=2
#
# iOS targets need an Xcode with the iOS SDKs. Global xcode-select is NEVER
# changed; pass it in per invocation (auto-detected under /Applications/Xcode*.app
# when neither CRPROBE_DEVELOPER_DIR nor DEVELOPER_DIR is set):
#   DEVELOPER_DIR=/Applications/Xcode-27.2.0-Beta.app/Contents/Developer \
#     bash build.sh --target=ios-sim
#
# Outputs (all inside porting/src/probe/build/, never a game artifact):
#   build/libcrprobe_ios.dylib            + build/selfhost            (macos)
#   build/maccatalyst/libcrprobe_ios.dylib + build/maccatalyst/selfhost
#   build/ios-sim/libcrprobe_ios.dylib    + build/ios-sim/selfhost_sim
#   build/ios-device/libcrprobe_ios.dylib (build + sign + static facts only)
#   build/<target>/slice.txt              platform/minos/sdk record
#
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BUILD="${HERE}/build"
SRC="${HERE}/src"
HOST_DIR="${HERE}/host"
TARGET="macos"
CODESIGN="/usr/bin/codesign"
DEPLOYMENT_TARGET="${CRPROBE_IOS_DEPLOYMENT_TARGET:-17.0}"
OFFSETS_HEADER=""
OUT_DIR_OVERRIDE=""
EMPTY_TABLE_BUILD=0
# Default shape = the reference RESEARCH build (LOCAL_APP off, diagnostic flag
# on), matching cr_replay_probe.cpp:8623-8624's `#elif
# FIRSTLIGHT_ENABLE_COLD_CLONE_DIAGNOSTIC` branch. --local-app selects the
# reference PRODUCT shape (tools/build.py:76 defines both flags, so the #elif
# is preprocessed away there).
EXTRA_DEFINES=("-DFIRSTLIGHT_ENABLE_COLD_CLONE_DIAGNOSTIC=1")

usage() {
  sed -n '3,27p' "$0" | sed 's/^# \{0,1\}//'
}

while [ "$#" -gt 0 ]; do
  argument="$1"
  case "${argument}" in
    --target=macos) TARGET="macos" ;;
    --target=maccatalyst) TARGET="maccatalyst" ;;
    --target=ios-sim) TARGET="ios-sim" ;;
    --target=ios-device|--target=ios) TARGET="ios-device" ;;
    --offsets-header=*) OFFSETS_HEADER="${argument#--offsets-header=}" ;;
    --out-dir=*) OUT_DIR_OVERRIDE="${argument#--out-dir=}" ;;
    --offsets-header) shift; OFFSETS_HEADER="${1:-}" ;;
    --out-dir) shift; OUT_DIR_OVERRIDE="${1:-}" ;;
    --target) shift; TARGET="${1:-}" ;;
    -h|--help) usage; exit 0 ;;
    --local-app) EXTRA_DEFINES=("-DFIRSTLIGHT_LOCAL_APP=1" "-DFIRSTLIGHT_ENABLE_COLD_CLONE_DIAGNOSTIC=1") ;;
    --diagnostic) EXTRA_DEFINES=("-DFIRSTLIGHT_ENABLE_COLD_CLONE_DIAGNOSTIC=1") ;;
    --define=*) EXTRA_DEFINES+=("-D${argument#--define=}") ;;
    --define) shift; EXTRA_DEFINES+=("-D${1:-}") ;;
    *) echo "build.sh: unknown argument: ${argument}" >&2; exit 2 ;;
  esac
  shift
done

# --- system clang only -----------------------------------------------------
# The Android probe is built by the NDK; this dylib deliberately is not.
if [ "${CRPROBE_CLANG:-}" != "" ]; then
  CLANG="${CRPROBE_CLANG}"
elif [ -x /usr/bin/clang++ ]; then
  CLANG="/usr/bin/clang++"
else
  CLANG="$(command -v clang++)"
fi
case "${CLANG}" in
  *ndk*|*[Nn][Dd][Kk]*|*android*)
    echo "build.sh: refusing an Android/NDK clang: ${CLANG}" >&2
    exit 3
    ;;
esac
if [ -n "${ANDROID_NDK_HOME:-}${ANDROID_NDK_ROOT:-}${NDK_ROOT:-}${NDK_BUILD:-}" ]; then
  echo "build.sh: note: ANDROID_NDK_* is set; ignoring it, using ${CLANG}" >&2
fi
if "${CLANG}" --version 2>&1 | grep -qi "android"; then
  echo "build.sh: refusing a clang that targets Android: ${CLANG}" >&2
  exit 3
fi

# --- canonicalize path flags (a relative --offsets-header would otherwise be
# resolved relative to src/, because #include uses the including file's dir) --
canonicalize() { # canonicalize <path> -> absolute path on stdout
  case "$1" in
    /*) printf '%s' "$1" ;;
    *) (cd "$(dirname "$1")" 2>/dev/null && printf '%s/%s' "$(pwd)" "$(basename "$1")") || printf '%s' "$1" ;;
  esac
}
if [ -n "${OFFSETS_HEADER}" ]; then
  OFFSETS_HEADER="$(canonicalize "${OFFSETS_HEADER}")"
fi
if [ -n "${OUT_DIR_OVERRIDE}" ]; then
  mkdir -p "${OUT_DIR_OVERRIDE}"
  OUT_DIR_OVERRIDE="$(canonicalize "${OUT_DIR_OVERRIDE}")"
fi

# --- SDK resolution (never touches the global xcode-select setting) --------
# An explicit CRPROBE_DEVELOPER_DIR / DEVELOPER_DIR is honoured as-is (and is
# allowed to fail); only when neither is set do we auto-detect an Xcode under
# /Applications, because the machine default here is CommandLineTools and has
# no iOS SDK.
EXPLICIT_DEVELOPER_DIR=0
if [ -n "${CRPROBE_DEVELOPER_DIR:-}" ]; then
  export DEVELOPER_DIR="${CRPROBE_DEVELOPER_DIR}"
  EXPLICIT_DEVELOPER_DIR=1
elif [ -n "${DEVELOPER_DIR:-}" ]; then
  EXPLICIT_DEVELOPER_DIR=1
fi

autodetect_developer_dir() { # autodetect_developer_dir <sdk-name>
  local candidate
  for candidate in /Applications/Xcode-27.2.0-Beta.app /Applications/Xcode-beta.app /Applications/Xcode.app /Applications/Xcode*.app; do
    [ -d "${candidate}/Contents/Developer" ] || continue
    if DEVELOPER_DIR="${candidate}/Contents/Developer" xcrun --sdk "$1" --show-sdk-path >/dev/null 2>&1; then
      echo "${candidate}/Contents/Developer"
      return 0
    fi
  done
  return 1
}

resolve_sdk() { # resolve_sdk <sdk-name>  -> echoes the SDK path, or exits 4
  local sdk="$1" developer_dir
  if xcrun --sdk "${sdk}" --show-sdk-path >/dev/null 2>&1; then
    xcrun --sdk "${sdk}" --show-sdk-path
    return 0
  fi
  if [ "${EXPLICIT_DEVELOPER_DIR}" -eq 0 ]; then
    if developer_dir="$(autodetect_developer_dir "${sdk}")"; then
      export DEVELOPER_DIR="${developer_dir}"
      echo "build.sh: auto-detected DEVELOPER_DIR=${DEVELOPER_DIR} for SDK '${sdk}' (global xcode-select untouched)" >&2
      xcrun --sdk "${sdk}" --show-sdk-path
      return 0
    fi
  fi
  echo "build.sh: no SDK '${sdk}' available (xcode-select points at '$(xcode-select -p 2>/dev/null || echo unknown)')." >&2
  echo "build.sh: pass one explicitly without changing global settings, e.g." >&2
  echo "  DEVELOPER_DIR=/Applications/Xcode-27.2.0-Beta.app/Contents/Developer bash build.sh --target=${TARGET}" >&2
  exit 4
}

echo "== toolchain =="
echo "clang: ${CLANG}"
# A broken DEVELOPER_DIR makes clang itself fail; report it instead of dying on
# `set -e` before the actionable SDK message below.
CLANG_VERSION="$("${CLANG}" --version 2>&1 | head -2 || true)"
echo "${CLANG_VERSION}"
echo "target: ${TARGET}"
echo "host arch: $(uname -m), $(sw_vers -productVersion 2>/dev/null || true)"

mkdir -p "${BUILD}"
if [ -n "${OUT_DIR_OVERRIDE}" ]; then
  OUT="${OUT_DIR_OVERRIDE}"
elif [ "${TARGET}" = "macos" ]; then
  OUT="${BUILD}"
else
  OUT="${BUILD}/${TARGET}"
fi
mkdir -p "${OUT}"
DYLIB="${OUT}/libcrprobe_ios.dylib"

OFFSETS_FLAG=()
if [ -n "${OFFSETS_HEADER}" ]; then
  [ -f "${OFFSETS_HEADER}" ] || { echo "build.sh: --offsets-header ${OFFSETS_HEADER} not found" >&2; exit 7; }
  echo "== offsets table (provided) =="
  echo "using ${OFFSETS_HEADER}"
  if grep -q "kProbeOffsetPresentCount = 0" "${OFFSETS_HEADER}"; then
    # F1 (task-23): an all-MISSING table may only be built when it is an
    # explicitly marked test table generated with --no-default-sources.
    if grep -q "TEST-ONLY empty table" "${OFFSETS_HEADER}"; then
      echo "build.sh: WARNING: building with a TEST-ONLY all-MISSING offsets table (${OFFSETS_HEADER})" >&2
      EMPTY_TABLE_BUILD=1
    else
      echo "build.sh: FAIL-CLOSED: provided offsets header locates nothing and is not marked" >&2
      echo "  TEST-ONLY; refusing to build (generate with --no-default-sources for tests)" >&2
      exit 9
    fi
  fi
  OFFSETS_FLAG=(-DCRPROBE_OFFSETS_HEADER='"'"${OFFSETS_HEADER}"'"')
elif [ -f "${HERE}/tools/gen_offsets.py" ] && command -v python3 >/dev/null 2>&1; then
  echo "== offsets table (generated from evidence JSON) =="
  python3 "${HERE}/tools/gen_offsets.py" --out "${SRC}/probe_offsets_generated.h" --repo-root "${HERE}/../.." \
    || { echo "build.sh: gen_offsets.py failed (fail-closed; see the message above)" >&2; exit 9; }
  if grep -q "TEST-ONLY synthetic" "${SRC}/probe_offsets_generated.h"; then
    echo "build.sh: refusing to build with a synthetic offsets header" >&2
    exit 7
  fi
  if grep -q "kProbeOffsetPresentCount = 0" "${SRC}/probe_offsets_generated.h"; then
    echo "build.sh: FAIL-CLOSED: the generated offsets table locates nothing; refusing to build" >&2
    exit 9
  fi
  # F1 (task-23): pin the canonical header. A copy of this tree that cannot see
  # porting/evidence now fails in gen_offsets.py (rc=9); if the evidence really
  # changed, the pin must be re-reviewed and re-pinned deliberately.
  if [ -f "${HERE}/tools/canonical-offsets.sha256" ] && [ "${CRPROBE_ALLOW_OFFSETS_CHANGE:-0}" != "1" ]; then
    if ! (cd "${HERE}" && shasum -a 256 -c tools/canonical-offsets.sha256 >/dev/null 2>&1); then
      ACTUAL_SHA="$(shasum -a 256 "${SRC}/probe_offsets_generated.h" | awk '{print $1}')"
      echo "build.sh: FAIL-CLOSED: offsets header does not match tools/canonical-offsets.sha256" >&2
      echo "  actual:   ${ACTUAL_SHA}" >&2
      echo "  pinned:   $(awk '/^[0-9a-f]{64}/ {print $1}' "${HERE}/tools/canonical-offsets.sha256")" >&2
      echo "  If the evidence change is intended, re-pin deliberately:" >&2
      echo "    shasum -a 256 src/probe_offsets_generated.h > tools/canonical-offsets.sha256" >&2
      echo "  Escape hatch (diagnostics only): CRPROBE_ALLOW_OFFSETS_CHANGE=1" >&2
      exit 9
    fi
  fi
  OFFSET_HEADER_SHA="$(shasum -a 256 "${SRC}/probe_offsets_generated.h" | awk '{print $1}')"
  echo "src/probe_offsets_generated.h sha256=${OFFSET_HEADER_SHA}"
else
  [ -f "${SRC}/probe_offsets_generated.h" ] || {
    echo "build.sh: no python3 to generate src/probe_offsets_generated.h and the file is absent" >&2
    exit 7
  }
  echo "build.sh: keeping the existing src/probe_offsets_generated.h (no python3)"
fi

COMMON_FLAGS=(
  -std=c++17 -fPIC -shared -fvisibility=hidden -fno-omit-frame-pointer
  -O2 -Wall -Wextra -Werror -fblocks -install_name @rpath/libcrprobe_ios.dylib
  -lobjc -lz
  -DCRPROBE_IOS_PACKAGE_NAME='"'"${CRPROBE_PACKAGE_NAME:-dev.firstlight.crprobe-ios}"'"'
  "${EXTRA_DEFINES[@]}"
)
SOURCES=(
  "${SRC}/probe_call_arm64.S"
  "${SRC}/probe_combat_entry_arm64.S"
  "${SRC}/probe_modal_suppress_arm64.S"
  "${SRC}/probe_remaining_entry_arm64.S"
  "${SRC}/probe_remaining_entry.cpp"
  "${SRC}/probe_log.cpp"
  "${SRC}/probe_sha256.cpp"
  "${SRC}/probe_image_digest.cpp"
  "${SRC}/probe_engine_bridge.cpp"
  "${SRC}/probe_native_touch.cpp"
  "${SRC}/probe_local_state.cpp"
  "${SRC}/probe_replay.mm"
  "${SRC}/probe_battle_log.cpp"
  "${SRC}/probe_battle_picker_bridge.cpp"
  "${SRC}/probe_battle_picker_host.mm"
  "${SRC}/probe_combat_eta.cpp"
  "${SRC}/probe_eta_image_verify.cpp"
  "${SRC}/probe_disk_macho_identity.cpp"
  "${SRC}/probe_observe.cpp"
  "${SRC}/probe_observe_fixture.cpp"
  "${SRC}/probe_observe_entities.cpp"
  "${SRC}/probe_observe_live.cpp"
  "${SRC}/probe_observe_live_fixture.cpp"
  "${SRC}/probe_observe_atomic.cpp"
  "${SRC}/probe_selfmatch.cpp"
  "${SRC}/probe_stage.cpp"
  "${SRC}/probe_attestation.cpp"
  "${SRC}/probe_runner_identity.mm"
  "${SRC}/probe_server.cpp"
  "${SRC}/probe_control_receive.cpp"
  "${SRC}/probe_bootstrap.cpp"
  "${SRC}/probe_render_gate.mm"
)

# --- B-39: recursive .inc include graph (each fragment compiled once) ------
# Every compiled TU (SOURCES) is walked through quoted #include "*.inc" edges;
# nested .inc includes are followed, so the map is the actual transitive
# graph, not a direct-edge scan. A fragment's total edge count across all
# roots must be 0 (unused) or exactly 1 (compiled once); >1 is a duplicate
# inclusion and fails (the link would see duplicate definitions). A fragment
# listed directly in SOURCES also fails. No source file is edited.
INCLUDE_MAP="${OUT}/include-map.txt"
INCLUDE_EDGES="${OUT}/include-edges.txt"
INCLUDE_FAIL=0
: > "${INCLUDE_EDGES}"

collect_inc_includes() { # <file> -> one fragment path per line
  grep -oE '^[[:space:]]*#[[:space:]]*include[[:space:]]*"[^"]+\.inc"' "$1" 2>/dev/null \
    | sed -E 's/^[^"]*"([^"]+)"$/\1/' || true
}

walk_inc_includes() { # <file> <root> <depth>
  local inc_file="$1" inc_root="$2" inc_depth="$3" inc_ref inc_path
  [ "${inc_depth}" -le 16 ] || return 0
  while IFS= read -r inc_ref; do
    [ -n "${inc_ref}" ] || continue
    case "${inc_ref}" in
      /*) inc_path="${inc_ref}" ;;
      *) inc_path="$(cd "$(dirname "${inc_file}")" 2>/dev/null && pwd)/${inc_ref}" ;;
    esac
    [ -f "${inc_path}" ] || continue
    printf '%s\t%s\n' "$(basename "${inc_path}")" "${inc_root}" >> "${INCLUDE_EDGES}"
    walk_inc_includes "${inc_path}" "${inc_root}" $((inc_depth + 1))
  done < <(collect_inc_includes "${inc_file}")
}

for source in "${SOURCES[@]}"; do
  case "${source}" in
    *.inc)
      echo "build.sh: B-39 FAIL: fragment listed directly in SOURCES: ${source}" >&2
      INCLUDE_FAIL=1
      continue
      ;;
  esac
  walk_inc_includes "${source}" "$(basename "${source}")" 0
done

{
  echo "# B-39 recursive include graph (target=${TARGET})"
  echo -e "fragment\ttextual_edges\tstatus\troots"
} > "${INCLUDE_MAP}"
shopt -s nullglob
for fragment in "${SRC}"/*.inc; do
  name="$(basename "${fragment}")"
  occurrences="$(awk -F'\t' -v n="${name}" '$1 == n { count++ } END { print count + 0 }' "${INCLUDE_EDGES}")"
  roots="$(awk -F'\t' -v n="${name}" '$1 == n && !seen[$2]++ { printf "%s%s", sep, $2; sep = "," }' "${INCLUDE_EDGES}")"
  if [ "${occurrences}" -eq 1 ]; then
    status="ok"
  elif [ "${occurrences}" -eq 0 ]; then
    status="not-included"
  else
    status="DUPLICATE"
    echo "build.sh: B-39 FAIL: ${name} has ${occurrences} include edges (${roots})" >&2
    INCLUDE_FAIL=1
  fi
  [ -z "${roots}" ] && roots="-"
  printf '%s\t%d\t%s\t%s\n' "${name}" "${occurrences}" "${status}" "${roots}" >> "${INCLUDE_MAP}"
done
shopt -u nullglob

REQUIRED_INCLUDES=(
  probe_cold_player_scene.inc
  probe_cold_home_scene.inc
  probe_cold_clone_adapter.inc
  probe_normal_tick_mailbox.inc
  probe_offline_login_synthetic_probe.inc
  probe_main_battle_button_observer.inc
  probe_normal_26349_transition_observer.inc
  probe_normal_mode4_origin_observer.inc
  probe_offline_29789_metadata_observer.inc
  probe_offline_login_metadata_observer.inc
  probe_offline_login_state_tick_observer.inc
  engine_instance.inc
  probe_resident_multimatch.inc  # G-60 CU-000591..600 resident slot lifecycle
)
for required in "${REQUIRED_INCLUDES[@]}"; do
  if ! awk -F'\t' -v n="${required}" '$1 == n && $2 == 1 && $3 == "ok" { found = 1 } END { exit(found ? 0 : 1) }' "${INCLUDE_MAP}"; then
    echo "build.sh: B-39 FAIL: required fragment ${required} is not compiled exactly once" >&2
    INCLUDE_FAIL=1
  fi
done

if [ "${INCLUDE_FAIL}" -ne 0 ]; then
  echo "build.sh: B-39 include graph (${INCLUDE_MAP}):" >&2
  cat "${INCLUDE_MAP}" >&2
  exit 10
fi
echo "== B-39 recursive include graph =="
awk -F'\t' 'NR > 2 && $2 > 0 { printf "  %-55s %s  %s\n", $1, $2, $4 }' "${INCLUDE_MAP}"

# Per-target flags. host=1 means the slice can also run on this Mac, so the
# self-proof host binary is built and signed for the same platform.
HOST=0
HOST_NAME="selfhost"
case "${TARGET}" in
  macos)
    # Host slice only. No runtime __TEXT patching: the app must be patched on
    # disk by tools/patch_app_buildtime.py.
    TARGET_FLAGS=(-arch arm64 -mmacosx-version-min=12.0 -DCRPROBE_HOST_MEMORY_API=1)
    LINK_FRAMEWORKS=(-framework AppKit -framework Foundation)
    PLATFORM_NAME="MACOS"; PLATFORM_NUMBER="1"
    SDK_PATH="$(xcrun --sdk macosx --show-sdk-path)"
    HOST=1
    ;;
  maccatalyst)
    MACOS_SDK="$(resolve_sdk macosx)"
    SDK_PATH="${MACOS_SDK}"
    TARGET_FLAGS=(-target "arm64-apple-ios${DEPLOYMENT_TARGET}-macabi" -isysroot "${MACOS_SDK}" -DCRPROBE_HOST_MEMORY_API=1)
    LINK_FRAMEWORKS=(-isystem "${MACOS_SDK}/System/iOSSupport/usr/include"
                     -iframework "${MACOS_SDK}/System/iOSSupport/System/Library/Frameworks"
                     -framework UIKit -framework Foundation)
    PLATFORM_NAME="MACCATALYST"; PLATFORM_NUMBER="6"
    HOST=1
    ;;
  ios-sim)
    SIM_SDK="$(resolve_sdk iphonesimulator)"
    SDK_PATH="${SIM_SDK}"
    # Simulator runs on the Mac and may keep the TEST-ONLY read-only-page fixture.
    TARGET_FLAGS=(-target "arm64-apple-ios${DEPLOYMENT_TARGET}-simulator" -isysroot "${SIM_SDK}" -DCRPROBE_HOST_MEMORY_API=1)
    LINK_FRAMEWORKS=(-framework UIKit -framework Foundation)
    PLATFORM_NAME="IOSSIMULATOR"; PLATFORM_NUMBER="7"
    HOST=1
    HOST_NAME="selfhost_sim"
    ;;
  ios-device)
    OS_SDK="$(resolve_sdk iphoneos)"
    SDK_PATH="${OS_SDK}"
    # Device slice: no mprotect/vm_protect/__clear_cache and no runtime text
    # patches. Both macros stay undefined (=0) here on purpose.
    TARGET_FLAGS=(-target "arm64-apple-ios${DEPLOYMENT_TARGET}" -isysroot "${OS_SDK}")
    LINK_FRAMEWORKS=(-framework UIKit -framework Foundation)
    PLATFORM_NAME="IOS"; PLATFORM_NUMBER="2"
    HOST=0
    ;;
esac

echo "sdk: ${SDK_PATH}"
echo "dev target: ${TARGET} (expect platform ${PLATFORM_NAME}=${PLATFORM_NUMBER})"

echo "== compile =="
echo "${CLANG} ${COMMON_FLAGS[*]} ${TARGET_FLAGS[*]} ${OFFSETS_FLAG[*]} ${LINK_FRAMEWORKS[*]} <sources> -o ${DYLIB}"
"${CLANG}" "${COMMON_FLAGS[@]}" "${TARGET_FLAGS[@]}" "${OFFSETS_FLAG[@]}" "${LINK_FRAMEWORKS[@]}" "${SOURCES[@]}" -o "${DYLIB}"

echo "== ad-hoc sign dylib =="
"${CODESIGN}" --force --sign - --timestamp=none "${DYLIB}"
"${CODESIGN}" --verify --strict --verbose=2 "${DYLIB}"

SELFHOST="${OUT}/${HOST_NAME}"
if [ "${HOST}" -eq 1 ]; then
  echo "== build self-proof host (${HOST_NAME}) =="
  case "${TARGET}" in
    macos) HOST_FLAGS=(-arch arm64 -mmacosx-version-min=12.0) ;;
    maccatalyst) HOST_FLAGS=(-target "arm64-apple-ios${DEPLOYMENT_TARGET}-macabi" -isysroot "${MACOS_SDK}") ;;
    ios-sim) HOST_FLAGS=(-target "arm64-apple-ios${DEPLOYMENT_TARGET}-simulator" -isysroot "${SIM_SDK}") ;;
  esac
  "${CLANG}" -x c -std=c11 -O1 -Wall -Wextra -Werror "${HOST_FLAGS[@]}" \
    "-DCRPROBE_DYLIB_PATH=\"${DYLIB}\"" -o "${SELFHOST}" "${HOST_DIR}/selfhost.c"
  "${CODESIGN}" --force --sign - --timestamp=none "${SELFHOST}"
  "${CODESIGN}" --verify --strict --verbose=2 "${SELFHOST}"
else
  echo "== self-proof host skipped for ${TARGET} (device slice: build + sign + static facts only) =="
fi

echo "== artifacts =="
file "${DYLIB}"
otool -D "${DYLIB}" | tail -1
otool -hv "${DYLIB}" | tail -1
lipo -info "${DYLIB}"
nm -gU "${DYLIB}" | sed 's/^/  exported: /'
[ "${HOST}" -eq 1 ] && file "${SELFHOST}"

get_platform() { # get_platform <macho>
  vtool -show-build "$1" 2>/dev/null | awk '/platform /{print $2; exit}'
}
UUID_COUNT="$(otool -l "${DYLIB}" 2>/dev/null | grep -c LC_UUID)"
if [ "${UUID_COUNT}" -lt 1 ]; then
  echo "build.sh: ${DYLIB} has no LC_UUID; dyld refuses such images" >&2
  exit 6
fi
MEASURED_PLATFORM="$(get_platform "${DYLIB}")"
{
  echo "target=${TARGET}"
  echo "clang=${CLANG}"
  echo "sdk=${SDK_PATH}"
  echo "deployment_target=${DEPLOYMENT_TARGET}"
  echo "expected_platform=${PLATFORM_NAME}(${PLATFORM_NUMBER})"
  echo "measured_platform=${MEASURED_PLATFORM}"
  echo "lc_uuid_count=${UUID_COUNT}"
  echo "offsets_header=${OFFSETS_HEADER:-src/probe_offsets_generated.h}"
  if [ "${EMPTY_TABLE_BUILD:-0}" = "1" ]; then echo "offsets_table=TEST-ONLY-EMPTY(present=0)"; else echo "offsets_table=canonical"; fi
  grep -m1 "kProbeOffsetPresentCount = " "${SRC}/probe_offsets_generated.h" 2>/dev/null | sed 's/^/  /' || true
  if [ -f "${SRC}/probe_offsets_generated.h" ]; then
    echo "offsets_header_sha256=$(shasum -a 256 "${SRC}/probe_offsets_generated.h" | awk '{print $1}')"
  fi
  vtool -show-build "${DYLIB}" 2>/dev/null | sed 's/^/  /'
} >"${OUT}/slice.txt"
cat "${OUT}/slice.txt"

if [ "${MEASURED_PLATFORM}" != "${PLATFORM_NAME}" ]; then
  echo "build.sh: platform mismatch: expected ${PLATFORM_NAME}, vtool says ${MEASURED_PLATFORM}" >&2
  exit 5
fi

echo "BUILD_OK target=${TARGET} platform=${MEASURED_PLATFORM} dylib=${DYLIB}"
