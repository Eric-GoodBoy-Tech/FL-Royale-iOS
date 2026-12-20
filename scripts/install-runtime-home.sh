#!/usr/bin/env bash
# install-runtime-home.sh -- stage the pinned runtime-update pack into an APPHOME.
#
# Usage: install-runtime-home.sh <APPHOME> [PACK] [--delta|--full] [--sums PATH]
#
# Modes:
#   --delta  The pack is a delta. Verify every shipped file against the pack's
#            SHA-256 list (default: <PACK>/../runtime-update.SHA256SUMS) and
#            require that list to cover exactly the shipped files. Missing
#            full-merge entries are expected; any mismatch, missing or extra
#            file exits nonzero.
#   --full   The pack is a full merge. Every fingerprint.json entry must exist
#            under the tree and match its SHA-1; any missing or mismatch exits
#            nonzero.
#   (auto)   With no flag: delta when a SHA-256 list is found, otherwise full.
#
# The top-level fingerprint.json and assets.scdb SHA-256 constants are always
# checked against the pack. fingerprint.json entry digests are SHA-1 by format.
set -euo pipefail

APPHOME="${1:?usage: install-runtime-home.sh <APPHOME> [PACK] [--delta|--full] [--sums PATH]}"
shift
if [ $# -gt 0 ] && [ "${1#-}" = "$1" ]; then
  PACK="$1"; shift
else
  PACK="${PACK:-${CR_DATA_ROOT:-$HOME/fl-royale-ios-data}/resources/pack/runtime-update}"
fi
[ -n "$PACK" ] || { echo "FATAL: PACK is required (positional PACK or PACK env)" >&2; exit 2; }
MODE="auto"
SUMS=""
while [ $# -gt 0 ]; do
  case "$1" in
    --delta) MODE="delta"; shift ;;
    --full) MODE="full"; shift ;;
    --sums) SUMS="${2:?--sums needs a path}"; shift 2 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done

EXPECT_FP=e0cb2fb9eb2fdd0df1afcb00df3e3ba61cf25aa8b24e39c17cc391d952a4e339
EXPECT_ASSETS=4b99bfd5d5fb52fe79bba74cd1990ce08fc4f46064d905c64cb5c281b6474e7b

log() { echo "[runtime-home] $*"; }

[ -d "$PACK" ] || { log "FATAL: pack not found: $PACK"; exit 2; }
[ -f "$PACK/fingerprint.json" ] || { log "FATAL: missing $PACK/fingerprint.json"; exit 2; }
[ -f "$PACK/assets.scdb" ] || { log "FATAL: missing $PACK/assets.scdb"; exit 2; }

FP="$(shasum -a 256 "$PACK/fingerprint.json" | cut -d' ' -f1)"
AS="$(shasum -a 256 "$PACK/assets.scdb" | cut -d' ' -f1)"
[ "$FP" = "$EXPECT_FP" ] || { log "FATAL pack fingerprint.json sha mismatch: $FP"; exit 3; }
[ "$AS" = "$EXPECT_ASSETS" ] || { log "FATAL pack assets.scdb sha mismatch: $AS"; exit 4; }
PACK_VER="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["version"])' "$PACK/fingerprint.json")"

if [ "$MODE" = "auto" ]; then
  if [ -z "$SUMS" ] && [ -f "$(dirname "$PACK")/runtime-update.SHA256SUMS" ]; then
    SUMS="$(dirname "$PACK")/runtime-update.SHA256SUMS"
  fi
  if [ -z "$SUMS" ] && [ -f "$PACK/SHA256SUMS" ]; then
    SUMS="$PACK/SHA256SUMS"
  fi
  if [ -n "$SUMS" ]; then MODE="delta"; else MODE="full"; fi
fi
if [ "$MODE" = "delta" ] && [ -z "$SUMS" ]; then
  if [ -f "$(dirname "$PACK")/runtime-update.SHA256SUMS" ]; then
    SUMS="$(dirname "$PACK")/runtime-update.SHA256SUMS"
  elif [ -f "$PACK/SHA256SUMS" ]; then
    SUMS="$PACK/SHA256SUMS"
  else
    log "FATAL: delta mode needs a SHA-256 list (--sums PATH)"
    exit 7
  fi
fi
if [ "$MODE" = "delta" ]; then
  [ -f "$SUMS" ] || { log "FATAL: SHA-256 list not found: $SUMS"; exit 7; }
fi
if [ -n "$SUMS" ]; then
  SUMS="$(cd "$(dirname "$SUMS")" && pwd)/$(basename "$SUMS")"
fi
log "pack version=$PACK_VER fingerprint=$FP mode=$MODE sums=${SUMS:-none}"

DOCS="$APPHOME/Documents"
TARGET="$DOCS/updated"
STAGING="$DOCS/.updated.staging"
MARKER="$DOCS/fl-runtime-install-marker.json"
LOCK="$DOCS/.fl-runtime-install.lock"
mkdir -p "$DOCS"

verify_delta() {
  local tree="$1" logf="$DOCS/.runtime-sums.log"
  if ! ( cd "$tree" && shasum -a 256 -c "$SUMS" ) > "$logf" 2>&1; then
    log "FATAL: runtime checksum verification failed"
    grep -v ': OK$' "$logf" | head -20 || true
    return 8
  fi
  if ! python3 - "$tree" "$SUMS" <<'PY'
import pathlib, sys
root = pathlib.Path(sys.argv[1])
sums = pathlib.Path(sys.argv[2])
listed = []
for line in sums.read_text().splitlines():
    line = line.strip()
    if not line or line.startswith("#"):
        continue
    parts = line.split(None, 1)
    if len(parts) != 2:
        continue
    path = parts[1].strip()
    if path.startswith("*"):
        path = path[1:]
    if path.startswith("./"):
        path = path[2:]
    listed.append(path)
shipped = {str(p.relative_to(root)) for p in root.rglob("*") if p.is_file()}
listed_set = set(listed)
missing = sorted(listed_set - shipped)
extra = sorted(shipped - listed_set)
print("delta inventory: shipped=%d listed=%d missing=%d extra=%d"
      % (len(shipped), len(listed_set), len(missing), len(extra)))
if missing:
    print("MISSING", missing[:10])
    sys.exit(4)
if extra:
    print("EXTRA", extra[:10])
    sys.exit(5)
PY
  then
    rm -f "$logf"
    return 9
  fi
  rm -f "$logf"
  log "delta pack verified: $(find "$tree" -type f | wc -l | tr -d ' ') files"
}

verify_full() {
  local tree="$1"
  python3 - "$tree" "$PACK/fingerprint.json" <<'PY'
import hashlib, json, os, sys
root, manifest_path = sys.argv[1], sys.argv[2]
m = json.load(open(manifest_path))
bad = miss = ok = 0
for f in m["files"]:
    p = os.path.join(root, f["file"])
    if not os.path.exists(p):
        miss += 1
        if miss <= 10:
            print("MISSING", f["file"])
        continue
    h = hashlib.sha1()
    with open(p, "rb") as fh:
        for b in iter(lambda: fh.read(1 << 20), b""):
            h.update(b)
    digest = h.hexdigest()
    if digest != f["sha"]:
        bad += 1
        if bad <= 10:
            print("MISMATCH", f["file"], digest, f["sha"])
    else:
        ok += 1
print("verify: manifest_files=%d ok=%d missing=%d mismatched=%d"
      % (len(m["files"]), ok, miss, bad))
sys.exit(0 if miss == 0 and bad == 0 else 3)
PY
}

verify_tree() {
  if [ "$MODE" = "delta" ]; then verify_delta "$1"; else verify_full "$1"; fi
}

if [ -f "$MARKER" ] && [ -f "$TARGET/assets.scdb" ]; then
  MVER="$(python3 -c 'import json,sys
try: print(json.load(open(sys.argv[1])).get("version",""))
except Exception: print("")' "$MARKER" 2>/dev/null || echo "")"
  if [ "$MVER" = "$PACK_VER" ]; then
    if verify_tree "$TARGET"; then
      log "already installed version $PACK_VER -- verified"
      echo "RUNTIME_HOME_OK $TARGET"
      exit 0
    fi
    log "existing target failed verification; reinstalling"
  fi
fi

if ! mkdir "$LOCK" 2>/dev/null; then
  log "install already running (lock exists): $LOCK"
  exit 5
fi
ROLLBACK="$DOCS/.updated.rollback.$$"
SWAPPED=0
COMMITTED=0
cleanup() {
  status=$?
  if [ "$COMMITTED" -ne 1 ]; then
    if [ -d "$ROLLBACK" ]; then
      if [ "$SWAPPED" -eq 1 ] && [ -d "$TARGET" ]; then
        mv "$TARGET" "$DOCS/.updated.failed.$$" 2>/dev/null || true
      fi
      mv "$ROLLBACK" "$TARGET" 2>/dev/null || true
      rm -rf "$DOCS/.updated.failed.$$" 2>/dev/null || true
    elif [ "$SWAPPED" -eq 1 ] && [ -d "$TARGET" ]; then
      rm -rf "$TARGET" 2>/dev/null || true
    fi
  fi
  rmdir "$LOCK" 2>/dev/null || true
  exit "$status"
}
trap cleanup EXIT

NEED="$(du -sk "$PACK" | cut -f1)"
AVAIL="$(df -k "$DOCS" | tail -1 | awk '{print $4}')"
log "space: need ${NEED}K avail ${AVAIL}K"
[ "$AVAIL" -gt $((NEED + NEED / 10)) ] || { log "FATAL insufficient space"; exit 6; }

rm -rf "$STAGING"; mkdir -p "$STAGING"
log "staging copy -> $STAGING"
cp -c -R "$PACK/." "$STAGING/"
verify_tree "$STAGING"
if [ -d "$TARGET" ]; then
  rm -rf "$ROLLBACK"
  mv "$TARGET" "$ROLLBACK"
fi
mv "$STAGING" "$TARGET"
SWAPPED=1

python3 - "$MARKER" "$PACK_VER" "$FP" "$(date -u +%FT%TZ)" <<'PY'
import json, sys
json.dump({"version": sys.argv[2], "fingerprintSha256": sys.argv[3], "writtenAt": sys.argv[4]},
          open(sys.argv[1], "w"), indent=2, sort_keys=True)
PY

COMMITTED=1
rm -rf "$ROLLBACK" 2>/dev/null || true

log "installed runtime update $PACK_VER -> $TARGET"
echo "RUNTIME_HOME_OK $TARGET"
