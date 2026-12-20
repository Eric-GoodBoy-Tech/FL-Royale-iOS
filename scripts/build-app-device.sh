#!/usr/bin/env bash
# build_nr_app_device.sh -- ONE-COMMAND producer of a DEVICE-STANDARD NR.app.
#
# Sibling of scripts/build-app-sim.sh (which emits an iOS-SIMULATOR bundle, platform 7).
# This script NEVER edits that file and never rewrites a platform field away from 2.
#
# Pipeline (all offline; the client is never launched):
#   0. verify the input is the pristine DEVICE app: main-exe platform == IOS(2),
#      sha256 pinned to the known device baseline.
#   1. rebuild the MERGED probe from porting/src/probe/src for ios-device
#      (`--target=ios-device`, platform 2).
#   2. clone the device app (CoW) and embed that device probe through the client's
#      own LC_LOAD_DYLIB, KEEPING platform 2 everywhere (ipa_embed_probe.py --platform 2).
#   3. apply the byte-verified 乙 patch set on the main executable:
#        - 門2..門5   : declared flow-gate patches
#        - telemetry  : 35 event entry+4 jump-stubs + 35 __TEXT-tail caves
#                       + 64-byte emit cell + 128-slot ring (patch_ring3.py)
#        - uc1/UC     : Usercentrics consent-gate branch redirect
#      (0x18294 -- the former 門1 -- is NOT ret-stubbed: it is the GameApp
#       pending-event setter and is installed in stage [3b] by
#       src/probe/tools/patch_app_buildtime.py, the ONE install path:
#       4-byte b -> __TEXT cave + writable __DATA slot, no runtime __TEXT write.)
#   3b. build-time hook install (0x18294 setter + 0x712968 authority) + verify
#   4. build libflshell.dylib FOR DEVICE (iphoneos SDK / arm64-apple-ios17.0) and
#      carry it as a SECOND LC_LOAD_DYLIB.
#   5. ad-hoc re-sign every Mach-O + the main executable + the bundle.
#   6. static validation: vtool platform==2 on main + every Mach-O, codesign
#      structure valid, and the POST-patch byte table re-verified.
#   7. write before/after sha256 manifests.
#
# NOTE (sideloading): the ad-hoc signature (`codesign -`) is a build-time
# PLACEHOLDER.  A real iPhone needs a development certificate / an App Store
# re-sign; re-sign the finished NR.app with the device's provisioning identity
# before installing.  Nothing else in this pipeline changes for that.
#
# Usage:
#   bash porting/scripts/build-app-device.sh [--out DIR] [--device-app APP]
#        [--probe PATH] [--no-shell] [--no-telemetry] [--local-app|--diagnostic]
#
# Env: DEVELOPER_DIR (default /Applications/Xcode-27.2.0-Beta.app/Contents/Developer)
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PORT="$REPO_ROOT"
DATA_ROOT="${CR_DATA_ROOT:-$HOME/fl-royale-ios-data}"
export DEVELOPER_DIR="${DEVELOPER_DIR:-/Applications/Xcode-27.2.0-Beta.app/Contents/Developer}"
export PATH="$DEVELOPER_DIR/usr/bin:$DEVELOPER_DIR/Toolchains/XcodeDefault.xctoolchain/usr/bin:$PATH"

OUT="${OUT:-/tmp/device-standard/bundle}"
# Default input: a pristine DEVICE app extracted from the canonical IPA
# (main-exe sha == DEVICE_MAIN_SHA gate). --device-app still overrides.
DEV_APP="${DEVICE_APP:-$DATA_ROOT/artifacts/pristine-device/NR.app}"
PROBE=""
WITH_SHELL=1
WITH_TELEMETRY=1
LOCAL_APP="${CRPROBE_LOCAL_APP:-0}"

while [ $# -gt 0 ]; do
  case "$1" in
    --out)          OUT="$2"; shift 2 ;;
    --device-app)   DEV_APP="$2"; shift 2 ;;
    --probe)        PROBE="$2"; shift 2 ;;
    --no-shell)     WITH_SHELL=0; shift ;;
    --no-telemetry) WITH_TELEMETRY=0; shift ;;
    --local-app)    LOCAL_APP=1; shift ;;
    --diagnostic)   LOCAL_APP=0; shift ;;
    -h|--help)      sed -n '2,45p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "build_nr_app_device.sh: unknown argument: $1" >&2; exit 2 ;;
  esac
done

# pristine DEVICE baseline (platform 2).  Re-extract from the IPA if this differs.
DEVICE_MAIN_SHA="efc0701b1d727f1e95136a39b2ade4831aeaae9a97a87e98c14cf3e1d452ccf9"
PROBE_SPEC_DIR="$PORT/tools/telemetry-3/scripts"
VERIFY="$PORT/scripts/verify/verify_byte_truth.py"
POSTVERIFY="$PORT/scripts/verify/verify_post_patch.py"
LOG="$OUT/build.log"
rm -rf "$OUT"
mkdir -p "$OUT"
: > "$LOG"
log() { echo "$@" | tee -a "$LOG"; }
sha() { shasum -a 256 "$1" | awk '{print $1}'; }
PLATHELPER="$PORT/scripts/verify/platform_of.py"
plat() { python3 "$PLATHELPER" "$1" 2>/dev/null; }
platlong() { python3 "$PLATHELPER" --long "$1" 2>/dev/null; }

log "=============================================================="
log "build_nr_app_device.sh  $(date -u +%FT%TZ)"
log "OUT=$OUT  DEV_APP=$DEV_APP  shell=$WITH_SHELL  telemetry=$WITH_TELEMETRY"
log "=============================================================="

# -- 0. pristine device baseline ------------------------------------------------
[ -d "$DEV_APP" ] || { log "FATAL: device app not found: $DEV_APP"; exit 3; }
DEV_EXE_NAME="$(plutil -extract CFBundleExecutable raw -o - "$DEV_APP/Info.plist")"
DEV_MAIN="$DEV_APP/$DEV_EXE_NAME"
DEV_SHA="$(sha "$DEV_MAIN")"
DEV_PLAT="$(plat "$DEV_MAIN")"
log "[0] device main exe=$DEV_EXE_NAME platform=$DEV_PLAT sha256=$DEV_SHA"
[ "$DEV_PLAT" = "IOS" ] || { log "FATAL: input main platform=$DEV_PLAT != IOS(2)"; exit 3; }
[ "$DEV_SHA" = "$DEVICE_MAIN_SHA" ] || {
  log "FATAL: device main sha mismatch (expected $DEVICE_MAIN_SHA)"; exit 3; }
log "[0] baseline byte-truth scan (device, PRE-patch)"
python3 "$VERIFY" "$DEV_MAIN" --out "$OUT/byte-truth-device.tsv" \
  --json "$OUT/byte-truth-device.json" >>"$LOG" 2>&1
BYTES_MISMATCH="$(python3 -c 'import json,sys;print(json.load(open(sys.argv[1]))["mismatches"])' "$OUT/byte-truth-device.json")"
[ "$BYTES_MISMATCH" = "0" ] || { log "FATAL: device byte-truth mismatch=$BYTES_MISMATCH"; exit 3; }
log "[0] byte-truth on device: all sites match (mismatches=0)"

# -- 1. merged device probe -----------------------------------------------------
if [ -z "$PROBE" ]; then
  log "[1] build merged ios-device probe from porting/src/probe"
  log "    canonical merged bridge sha256=$(sha "$PORT/src/probe/src/probe_engine_bridge.cpp")"
  { for f in "$PORT"/src/probe/src/*.cpp "$PORT"/src/probe/src/*.h "$PORT"/src/probe/src/*.inc "$PORT"/src/probe/src/*.S; do
      shasum -a 256 "$f"; done; } | sort -k2 > "$OUT/probe-src-before.sha256"
  PROBE_DEFINE_FLAGS=()
  if [ "$LOCAL_APP" = "1" ]; then
    PROBE_DEFINE_FLAGS+=(--local-app)
  fi
  bash "$PORT/src/probe/build.sh" --target=ios-device "${PROBE_DEFINE_FLAGS[@]}" \
    --offsets-header="$PORT/src/probe/src/probe_offsets_generated.h" \
    --out-dir="$OUT/probe-build" >>"$LOG" 2>&1
  { for f in "$PORT"/src/probe/src/*.cpp "$PORT"/src/probe/src/*.h "$PORT"/src/probe/src/*.inc "$PORT"/src/probe/src/*.S; do
      shasum -a 256 "$f"; done; } | sort -k2 > "$OUT/probe-src-after.sha256"
  if diff -q "$OUT/probe-src-before.sha256" "$OUT/probe-src-after.sha256" >/dev/null; then
    log "    source UNCHANGED during probe build"
  else
    log "    WARNING: probe sources changed during the build (concurrent merge?)"
  fi
  PROBE="$OUT/probe-build/libcrprobe_ios.dylib"
fi
[ -f "$PROBE" ] || { log "FATAL: probe dylib not found: $PROBE"; exit 3; }
[ "$(plat "$PROBE")" = "IOS" ] || { log "FATAL: probe dylib platform != IOS(2)"; exit 3; }
log "[1] device probe=$PROBE platform=$(plat "$PROBE") sha256=$(sha "$PROBE")"

# -- 2. clone device app + embed probe, KEEPING platform 2 ----------------------
log "[2] clone device app + embed probe LC_LOAD_DYLIB (platform kept 2)"
python3 "$PORT/scripts/ipa-embed-probe.py" embed \
  --input "$DEV_APP" --work "$OUT" --platform 2 --dylib "$PROBE" \
  --evidence "$OUT/embed-evidence" >>"$LOG" 2>&1
MAIN="$OUT/NR.app/$DEV_EXE_NAME"
[ -f "$MAIN" ] || { log "FATAL: main exe missing after embed"; exit 4; }
[ "$(plat "$MAIN")" = "IOS" ] || { log "FATAL: main platform != IOS(2) after embed"; exit 4; }
log "[2] embedded main platform=$(plat "$MAIN") sha256=$(sha "$MAIN")"

# -- 3. FULL 乙 patch set -------------------------------------------------------
if [ "$WITH_TELEMETRY" = "1" ]; then
  log "[3] 乙: 門2-5 flow gates + 35 telemetry caves/ring/cell via patch_ring3.py"
  python3 "$PROBE_SPEC_DIR/patch_ring3.py" "$MAIN" "$OUT/patch-log.tsv" >>"$LOG" 2>&1
  log "[3] 乙: uc1/Usercentrics consent-gate redirect (0x100e537e4 48050036 -> 2A000014)"
fi
python3 - "$MAIN" <<'PY' | tee -a "$LOG"
import sys
p = sys.argv[1]
d = bytearray(open(p, "rb").read())
B = 0x100000000
va, exp, patch = 0x100e537e4, "48050036", "2A000014"
off = va - B
cur = d[off:off + 4].hex().upper()
assert cur == exp, f"UC pre-byte mismatch: {cur} != {exp}"
d[off:off + 4] = bytes.fromhex(patch)
open(p, "wb").write(d)
print(f"[3] UC patched VA={va:#x} off={off:#x} {exp} -> {patch}")
PY
log "[3] main sha256=$(sha "$MAIN")"

# -- 3b. build-time hook install (SINGLE path for 0x18294 + 0x712968) --------
# patch_ring3.py deliberately does NOT ret-stub 0x18294 (the GameApp pending-
# event setter).  That code point, and the cold-scene authority at 0x712968,
# are installed here as an on-disk 4-byte b -> __TEXT cave + writable __DATA
# slot, then statically re-verified.  No runtime __TEXT write is used.
log "[3b] build-time setter+authority install via patch_app_buildtime.py (in place)"
python3 "$PORT/src/probe/tools/patch_app_buildtime.py" \
  --app "$OUT/NR.app" --in-place \
  --emit-manifest "$OUT/buildtime-patch-manifest.json" >>"$LOG" 2>&1
python3 "$PORT/src/probe/tools/patch_app_buildtime.py" \
  --verify --app "$OUT/NR.app" \
  --emit-manifest "$OUT/buildtime-patch-manifest.json" | tee -a "$LOG"
# The probe is compiled against the checked-in generated header; assert the
# fresh manifest's structural constants still match it (the two k*Sha256 lines
# are excluded: they record this run's exact input/output identity).
python3 - "$OUT/buildtime-patch-manifest.json" \
         "$PORT/src/probe/src/probe_buildtime_patch_generated.h" <<'PY' | tee -a "$LOG"
import json, re, sys
manifest = json.load(open(sys.argv[1]))
header = open(sys.argv[2]).read()
def const(name):
    match = re.search(rf'{name}\s*=\s*(0x[0-9a-fA-F]+|\d+)[uUlL]*\s*;', header)
    return int(match.group(1), 0) if match else None
slots = manifest["header_edit"]["new_section"]["slots"]
checks = {
    "schema": const("kSchema") == manifest["schema"],
    "authority_site_word": const("kAuthoritySiteWord") == manifest["authority_site_word"],
    "setter_site_word": const("kSetterSiteWord") == manifest["setter_site_word"],
    "cave_offset": const("kCaveOffset") == manifest["cave"]["file_offset"],
    "cave_code_size": const("kCaveCodeSize") == manifest["cave"]["code_size"],
    "cave_size": const("kCaveSize") == manifest["cave"]["size"],
    "cave_crc": const("kCaveCodeFnv1a32") == manifest["cave"]["crc_fnv1a32"],
    "authority_slot": const("kAuthoritySlotOffset") == slots["authority"]["probe_offset"],
    "setter_slot": const("kSetterSlotOffset") == slots["setter"]["probe_offset"],
    "setter_continuation": const("kSetterContinuationOffset") == 0x182a4,
}
for record in manifest.get("command_carriers", []):
    prefix = record["prefix"]
    checks[f"{prefix}_site"] = const(f"k{prefix}SiteOffset") == record["site_offset"]
    checks[f"{prefix}_word"] = const(f"k{prefix}SiteWord") == int(record["patched_word"], 16)
    checks[f"{prefix}_slot"] = const(f"k{prefix}SlotOffset") == record["slot"]["probe_offset"]
    checks[f"{prefix}_crc"] = const(f"k{prefix}CaveCodeFnv1a32") == record["cave"]["crc_fnv1a32"]
    checks[f"{prefix}_continue"] = (const(f"k{prefix}ContinueOffset")
                                    == int(record["continuation"], 16) - manifest["image_base"])
bad = sorted(name for name, ok in checks.items() if not ok)
print("[3b] generated-header drift check: " + (f"OK ({len(checks)} constants)" if not bad else "FAIL: " + ", ".join(bad)))
raise SystemExit(1 if bad else 0)
PY
log "[3b] main sha256=$(sha "$MAIN")"
# [3c] The device stock-step + full-entry combat carriers are installed by
# scripts/build-app-product-device.py AFTER the final LC_LOAD_DYLIB set (the
# product adds libflai_boot) and BEFORE its final signature. Installing them
# here would bind a profile to the 131-command diagnostic geometry and the
# product's extra load command would then break the pinned identity.

# -- 4. device shell dylib as a SECOND LC_LOAD_DYLIB ----------------------------
if [ "$WITH_SHELL" = "1" ]; then
  log "[4] build DEVICE libflshell.dylib + carry it"
  # FIX (device-slice-report D3): use the porting/tools/ builder that compiles the
  # canonical 5-file Swift source set, NOT the stale evidence/device-standard script.
  bash "$PORT/tools/build_flshell_device.sh" \
    "$OUT/flshell-build" >>"$LOG" 2>&1
  SHELL_DYLIB="$OUT/flshell-build/libflshell.dylib"
  [ -f "$SHELL_DYLIB" ] || { log "FATAL: shell dylib not built"; exit 5; }
  [ "$(plat "$SHELL_DYLIB")" = "IOS" ] || { log "FATAL: shell dylib platform != IOS(2)"; exit 5; }
  cp "$SHELL_DYLIB" "$OUT/NR.app/Frameworks/libflshell.dylib"
  python3 "$PORT/src/shell/scripts/add_load_dylib.py" \
    "$MAIN" "@loader_path/Frameworks/libflshell.dylib" | tee -a "$LOG"
  log "[4] shell dylib sha256=$(sha "$OUT/NR.app/Frameworks/libflshell.dylib")"
  log "[4] main sha256=$(sha "$MAIN")"
fi

# -- 5. ad-hoc re-sign every Mach-O + main + bundle ----------------------------
log "[5] ad-hoc re-sign"
python3 - "$OUT/NR.app" <<'PY' > "$OUT/machos.txt"
import os, sys
app = sys.argv[1]
for root, dirs, files in os.walk(app):
    dirs.sort()
    for fn in sorted(files):
        p = os.path.join(root, fn)
        try:
            with open(p, "rb") as f:
                if f.read(4) == b"\xcf\xfa\xed\xfe":
                    print(p)
        except OSError:
            pass
PY
while IFS= read -r m; do codesign --force --sign - --timestamp=none "$m" >>"$LOG" 2>&1; done < "$OUT/machos.txt"
codesign --force --sign - --timestamp=none "$MAIN" >>"$LOG" 2>&1
if [ "$LOCAL_APP" = "0" ]; then
  python3 "$PORT/src/probe/tools/gen_runner_identity.py" --app "$OUT/NR.app" --reference-content --refresh >>"$LOG" 2>&1
fi
codesign --force --sign - --timestamp=none "$OUT/NR.app" >>"$LOG" 2>&1
if [ "$LOCAL_APP" = "0" ]; then
  python3 "$PORT/src/probe/tools/gen_runner_identity.py" --app "$OUT/NR.app" --reference-content --verify >>"$LOG" 2>&1
fi
log "[5] signed $(wc -l < "$OUT/machos.txt" | tr -d ' ') Mach-O(s) + main + bundle"

# -- 6. static validation -------------------------------------------------------
log "[6] static validation"
# 6a. platform 2 on main + EVERY Mach-O
PLAT_FAIL=0
{ echo "relpath	platform(long)	expected";
  echo "$DEV_EXE_NAME	$(platlong "$MAIN")	IOS";
  while IFS= read -r m; do
    rel="${m#$OUT/NR.app/}"
    if [ "$rel" = "$DEV_EXE_NAME" ]; then continue; fi
    pl="$(platlong "$m")"
    echo "$rel	$pl	IOS"
    p="$(plat "$m")"
    [ "$p" = "IOS" ] || PLAT_FAIL=1
  done < "$OUT/machos.txt"; } > "$OUT/platform-check.tsv"
[ "$(plat "$MAIN")" = "IOS" ] || PLAT_FAIL=1
[ "$PLAT_FAIL" = "0" ] || { log "FATAL: a Mach-O is not platform IOS(2)"; cat "$OUT/platform-check.tsv" | tee -a "$LOG"; exit 6; }
log "[6] vtool: main + all $(wc -l < "$OUT/machos.txt" | tr -d ' ') Mach-O(s) are platform IOS(2)"
# 6b. codesign structure
codesign --verify --deep --strict --verbose=2 "$OUT/NR.app" >>"$LOG" 2>&1 \
  && log "[6] codesign --verify --deep --strict: OK" \
  || { log "FATAL: codesign verify failed"; exit 6; }
# 6c. POST-patch byte table re-verified (independent reconstruction)
python3 "$POSTVERIFY" --patched "$MAIN" --pristine "$DEV_MAIN" \
  --out "$OUT/post-patch-verify.tsv" --json "$OUT/post-patch-verify.json" >>"$LOG" 2>&1
log "[6] post-patch byte table: $(grep -c $'\tOK\t' "$OUT/post-patch-verify.tsv") OK / $(grep -c MISMATCH "$OUT/post-patch-verify.tsv") mismatch"
if grep -q MISMATCH "$OUT/post-patch-verify.tsv"; then log "FATAL: post-patch byte mismatch"; exit 6; fi

# -- 7. manifests ---------------------------------------------------------------
log "[7] sha256 manifest"
( cd "$OUT/NR.app" && find . -type f -print0 | sort -z | xargs -0 shasum -a 256 ) > "$OUT/MANIFEST-NR.app.sha256"
{
  echo "DEVICE_MAIN_SHA256=$(sha "$DEV_MAIN")"
  echo "MAIN_SHA256=$(sha "$MAIN")"
  echo "PROBE_SHA256=$(sha "$OUT/NR.app/Frameworks/libcrprobe_ios.dylib")"
  [ "$WITH_SHELL" = "1" ] && echo "SHELL_SHA256=$(sha "$OUT/NR.app/Frameworks/libflshell.dylib")"
  echo "MAIN_PLATFORM=$(plat "$MAIN")"
} >> "$LOG"
sha "$MAIN" > "$OUT/MAIN.sha256"
log "BUNDLE_READY $OUT/NR.app"
