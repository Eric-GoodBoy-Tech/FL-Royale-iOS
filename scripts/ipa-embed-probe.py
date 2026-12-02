#!/usr/bin/env python3
"""ipa_embed_probe.py — embed a probe dylib into the macCatalyst iOS client bundle.

What it does (all offline; the game is never launched):

  1. clones the input <NR.app> with an APFS copy-on-write clone (`cp -c -R`),
  2. builds (or takes) a minimal arm64 **platform 6** probe dylib and places it at
     NR.app/Frameworks/<name>,
  3. appends one `LC_LOAD_DYLIB` (name = `@loader_path/Frameworks/<name>`) to the *main
     executable* inside the free zero padding that follows the existing load commands
     (this is SCOPE.md Q4 candidate ①), updating only `ncmds` and `sizeofcmds`,
  4. ad-hoc re-signs the dylib, the main executable and the bundle,
  5. writes before/after sha256 manifests, `otool -l` / `dyld_info` dumps and a precise
     list of the bytes it changed.

It never writes to the input bundle and never starts the game. The install name and the ad-hoc
signature are deterministic and ld64 derives LC_UUID from the content, so two runs on the same
input produce byte-identical files (checked by the ``idempotency`` command). The embedded dylib
MUST keep a valid LC_UUID: the simulator dyld rejects dependencies that lack it.

Examples
--------
  # static check of a bundle
  python3 porting/scripts/ipa-embed-probe.py verify --app /tmp/nr_play/base/NR.app

  # embed (fresh work dir; input is never touched)
  python3 porting/scripts/ipa-embed-probe.py embed \
      --input /tmp/nr_play/base/NR.app --work /tmp/ipa-embed-work \
      --evidence porting/evidence/ipa-embed-loader/raw

  # one-command rollback, proven byte-identical against the recorded manifest
  python3 porting/scripts/ipa-embed-probe.py rollback --work /tmp/ipa-embed-work

  # reproducibility proof: embed twice and compare every file
  python3 porting/scripts/ipa-embed-probe.py idempotency \
      --input /tmp/nr_play/base/NR.app --work-a /tmp/ipa-embed-work/run1 \
      --work-b /tmp/ipa-embed-work/run2
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import struct
import subprocess
import sys
import time

# ---------------------------------------------------------------- Mach-O constants
MH_MAGIC_64 = 0xFEEDFACF
MH_EXECUTE = 2
LC_LOAD_DYLIB = 0x0C
LC_BUILD_VERSION = 0x32
LC_CODE_SIGNATURE = 0x1D
PLATFORM_MACCATALYST = 6
PLATFORM_IOSSIMULATOR = 7
PLATFORM_IOS = 2
LC_VERSION_MIN_MACOSX = 0x24
LC_VERSION_MIN_IPHONEOS = 0x25
LC_VERSION_MIN_TVOS = 0x2F
LC_VERSION_MIN_WATCHOS = 0x30
CPU_TYPE_ARM64 = 16777228

PLATFORM_NAMES = {2: "iOS", 6: "MACCATALYST", 7: "IOSSIMULATOR"}
# canonical simulator SDK name, read from the installed Xcode's SDKSettings.plist
# All values below come from *real* local artifacts (no guessing):
#   CanonicalName / Version  -> iPhoneSimulator27.2.sdk/SDKSettings.plist
#   DTXcode / DTXcodeBuild   -> Xcode-27.2.0-Beta.app/Contents/version.plist
#                              (CFBundleShortVersionString=27.2 -> 2720, ProductBuildVersion=27B5019j)
#   DTSDKBuild/DTPlatformBuild -> same Xcode build id (this Xcode's SDKSettings.plist exposes
#                              only "Version", not a ProductBuildVersion; informational keys)
SIM_SDK_CANONICAL_NAME = "iphonesimulator27.2"
SIM_SDK_VERSION = "27.2"
SIM_DTXCODE = "2720"
SIM_DTXCODE_BUILD = "27B5019j"
SIM_SDK_BUILD = "27B5019j"
DEFAULT_DYLIB_NAME = "libcrprobe_ios.dylib"   # the real probe (porting/src/probe/build/*/libcrprobe_ios.dylib)
# "@loader_path/Frameworks/libcrprobe_ios.dylib" == 44 chars -> cmdsize 24+45 -> 72 (8-byte aligned)
DEFAULT_LOAD_PATH = "@loader_path/Frameworks/" + DEFAULT_DYLIB_NAME

PROBE_C = r"""
/* Minimal embed probe. Deliberately does NOT touch ObjC/UIKit/the class table:
   SCOPE.md Q4 requires the constructor to be inert apart from a log line. */
#include <stdio.h>
#include <unistd.h>
__attribute__((constructor)) static void cr_embed_probe_ctor(void) {
    fprintf(stderr, "[cr_embed_probe] ctor pid=%d\n", (int)getpid());
    fflush(stderr);
}
int cr_embed_probe_marker(void) { return 42; }
"""


# ---------------------------------------------------------------- helpers
def run(cmd, **kw):
    """Run a command, capture output, never raise on non-zero (caller decides)."""
    p = subprocess.run(cmd, capture_output=True, text=True, **kw)
    return p.returncode, p.stdout, p.stderr


def sha256_file(path, chunk=1 << 20):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            b = f.read(chunk)
            if not b:
                break
            h.update(b)
    return h.hexdigest()


def manifest(app: str) -> dict:
    """{relpath: 'sha256:<hex>'} for every regular file; symlinks as 'link:<target>'."""
    out = {}
    for root, dirs, files in os.walk(app):
        dirs.sort()
        for fn in sorted(files):
            p = os.path.join(root, fn)
            rel = os.path.relpath(p, app)
            if os.path.islink(p):
                out[rel] = "link:" + os.readlink(p)
            elif os.path.isfile(p):
                out[rel] = "sha256:" + sha256_file(p)
    return out


def write_manifest(m: dict, path: str):
    with open(path, "w") as f:
        for rel in sorted(m):
            f.write(f"{m[rel]}\t{rel}\n")


def read_manifest(path: str) -> dict:
    out = {}
    with open(path) as f:
        for ln in f:
            ln = ln.rstrip("\n")
            if not ln:
                continue
            val, rel = ln.split("\t", 1)
            out[rel] = val
    return out


def diff_manifests(a: dict, b: dict):
    only_a = sorted(set(a) - set(b))
    only_b = sorted(set(b) - set(a))
    changed = sorted(k for k in set(a) & set(b) if a[k] != b[k])
    return only_a, only_b, changed


class MachO:
    """Just enough Mach-O header/load-command parsing for this job."""

    def __init__(self, path: str):
        self.path = path
        with open(path, "rb") as f:
            self.data = f.read()
        self.size = len(self.data)
        (self.magic, self.cputype, self.cpusubtype, self.filetype,
         self.ncmds, self.sizeofcmds, self.flags, self.reserved) = struct.unpack_from("<IIIIIIII", self.data, 0)
        if self.magic != MH_MAGIC_64:
            raise SystemExit(f"{path}: not a 64-bit Mach-O (magic 0x{self.magic:08x})")
        self.cmds_end = 32 + self.sizeofcmds
        self.loads = []
        off = 32
        for _ in range(self.ncmds):
            cmd, cmdsize = struct.unpack_from("<II", self.data, off)
            self.loads.append((off, cmd, cmdsize))
            off += cmdsize
        self.parsed_cmds_end = off

    def build_version_platform(self):
        for off, cmd, cmdsize in self.loads:
            if cmd == LC_BUILD_VERSION:
                platform, _, _ = struct.unpack_from("<III", self.data, off + 8)
                return platform
        return None

    def version_min_kinds(self):
        return [cmd for (_, cmd, _) in self.loads
                if cmd in (LC_VERSION_MIN_MACOSX, LC_VERSION_MIN_IPHONEOS,
                           LC_VERSION_MIN_TVOS, LC_VERSION_MIN_WATCHOS)]

    def platform_summary(self):
        return {"lc_build_version_platform": self.build_version_platform(),
                "version_min_cmds": ["0x%02x" % c for c in self.version_min_kinds()]}

    def dylib_names(self):
        names = []
        for off, cmd, cmdsize in self.loads:
            if cmd in (0x0C, 0x18, 0x1F, 0x23):  # LOAD_DYLIB / LOAD_WEAK / REEXPORT / LAZY
                raw = self.data[off + 24: off + cmdsize]
                names.append(raw.split(b"\0")[0].decode("utf-8", "replace"))
        return names

    def dylibs(self):
        return self.dylib_names()

    def segments(self):
        segs = []
        for off, cmd, cmdsize in self.loads:
            if cmd == 0x19:  # LC_SEGMENT_64
                name = self.data[off + 8: off + 24].split(b"\0")[0].decode()
                vmaddr, vmsize, fileoff, filesize = struct.unpack_from("<QQQQ", self.data, off + 24)
                segs.append((name, vmaddr, vmsize, fileoff, filesize))
        return segs

    def padding_after_cmds(self):
        """[cmds_end, first_used_after_cmds) must be all zero; returns the free byte count."""
        used = [fo for (_, _, _, fo, fs) in self.segments() if fs > 0 and fo > self.cmds_end]
        # sections can start after the header too (__TEXT,__text at 16384)
        for off, cmd, cmdsize in self.loads:
            if cmd == 0x19:
                nsects = struct.unpack_from("<I", self.data, off + 64)[0]
                so = off + 72
                for _ in range(nsects):
                    vals = struct.unpack_from("<16s16sQQIIIIIIII", self.data, so)
                    sec_off = vals[4]
                    if sec_off > self.cmds_end:
                        used.append(sec_off)
                    so += 80
        end = min(used) if used else self.cmds_end
        chunk = self.data[self.cmds_end:end]
        return end, chunk

    def is_executable(self):
        return self.filetype == MH_EXECUTE


def is_macho(path: str) -> bool:
    try:
        with open(path, "rb") as f:
            return struct.unpack("<I", f.read(4))[0] == MH_MAGIC_64
    except Exception:
        return False


def macho_files(app: str):
    out = []
    for root, dirs, files in os.walk(app):
        dirs.sort()
        for fn in sorted(files):
            p = os.path.join(root, fn)
            if not os.path.islink(p) and is_macho(p):
                out.append(p)
    return out


SDK_MODE = "task7"   # "task7" = 27.0 (byte-identical to porting/evidence/ios-sim/scripts/min_to_build.py)
                     # "preserve" = keep each file's own sdk field


def min_to_build(path: str, target: int):
    """Old-style LC_VERSION_MIN_* -> LC_BUILD_VERSION(platform=target), same file length.

    There is no LC_VERSION_MIN_IPHONESIMULATOR, so a Mach-O that declares its platform with a
    16-byte LC_VERSION_MIN_* command cannot be re-stamped to the Simulator any other way. The
    24-byte LC_BUILD_VERSION is spliced into the same position and the 8 extra bytes are taken
    from the load-command padding that already exists before the first section, so every
    section/segment/symbol/signature file offset keeps its value and the file length is
    unchanged. Same technique as porting/evidence/ios-sim/scripts/min_to_build.py (task-7);
    byte-equality with that script is checked in the evidence.
    Returns (changes, before, after)."""
    with open(path, "r+b") as f:
        data = bytearray(f.read())
    orig_len = len(data)
    mo = MachO(path)
    before = mo.platform_summary()
    ncmds, sizeofcmds = struct.unpack_from("<II", data, 16)
    hdr_end = 32 + sizeofcmds
    target_off = None
    for off, cmd, cs in mo.loads:
        if cmd in (LC_VERSION_MIN_MACOSX, LC_VERSION_MIN_IPHONEOS,
                   LC_VERSION_MIN_TVOS, LC_VERSION_MIN_WATCHOS):
            target_off, old_cs = off, cs
            break
    if target_off is None:
        return [], before, before
    minos, old_sdk = struct.unpack_from("<II", data, target_off + 8)
    first_sec = min((s[3] for s in mo.segments() if s[4] > 0 and s[3] > hdr_end), default=hdr_end)
    # also consider section offsets
    sec_offs = []
    for off, cmd, cs in mo.loads:
        if cmd == 0x19:
            nsects, = struct.unpack_from("<I", data, off + 64)
            so = off + 72
            for _ in range(nsects):
                v = struct.unpack_from("<16s16sQQIIIIIIII", data, so)
                if v[4] > hdr_end:
                    sec_offs.append(v[4])
                so += 80
    if sec_offs:
        first_sec = min(first_sec, min(sec_offs))
    if first_sec - hdr_end < 8:
        raise SystemExit(f"{path}: only {first_sec - hdr_end} bytes of load-command slack, need 8")
    # sdk: task-7's tested converter hardcodes 27.0; --min-sdk-mode preserve keeps the file's own.
    new_cmd = struct.pack("<IIIIII", LC_BUILD_VERSION, 24, target, minos,
                          (27 << 16) if SDK_MODE == "task7" else old_sdk, 0)
    data[target_off:hdr_end + 8] = new_cmd + bytes(data[target_off + old_cs:hdr_end])
    struct.pack_into("<I", data, 20, sizeofcmds + 8)
    assert len(data) == orig_len, f"file length changed ({orig_len} -> {len(data)})"
    with open(path, "wb") as f:
        f.write(bytes(data))
    after = MachO(path).platform_summary()
    changes = [(target_off + 8, 0, target, "LC_VERSION_MIN->LC_BUILD_VERSION.platform")]
    return changes, before, after


def patch_macho_platform(path: str, target: int):
    """Rewrite the platform declaration of one Mach-O in place.

    * LC_BUILD_VERSION      -> platform field = target.
    * LC_VERSION_MIN_* only -> for target 7 (iOS Simulator) the 16-byte command is spliced into
      a 24-byte LC_BUILD_VERSION (there is no LC_VERSION_MIN_IPHONESIMULATOR); for target 6 the
      command kind is swapped to LC_VERSION_MIN_MACOSX (that exact form is runtime-validated).
    A file with neither command is left alone.
    Returns (changes, before_summary, after_summary)."""
    mo0 = MachO(path)
    if mo0.build_version_platform() is None and mo0.version_min_kinds() and target == PLATFORM_IOSSIMULATOR:
        return min_to_build(path, target)
    with open(path, "r+b") as f:
        data = bytearray(f.read())
    mo = MachO(path)
    before = mo.platform_summary()
    changes = []
    for off, cmd, cmdsize in mo.loads:
        if cmd == LC_BUILD_VERSION:
            cur = struct.unpack_from("<I", data, off + 8)[0]
            if cur != target:
                changes.append((off + 8, cur, target, "LC_BUILD_VERSION.platform"))
                struct.pack_into("<I", data, off + 8, target)
        elif cmd == LC_VERSION_MIN_MACOSX and target == 7:
            changes.append((off, cmd, LC_VERSION_MIN_IPHONEOS, "LC_VERSION_MIN_MACOSX->IPHONEOS"))
            struct.pack_into("<I", data, off, LC_VERSION_MIN_IPHONEOS)
        elif cmd == LC_VERSION_MIN_IPHONEOS and target == 6:
            changes.append((off, cmd, LC_VERSION_MIN_MACOSX, "LC_VERSION_MIN_IPHONEOS->MACOSX"))
            struct.pack_into("<I", data, off, LC_VERSION_MIN_MACOSX)
    if changes:
        with open(path, "wb") as f:
            f.write(data)
    after = MachO(path).platform_summary()
    return changes, before, after


def plutil_get(plist: str, key: str):
    rc, so, se = run(["plutil", "-extract", key, "raw", "-o", "-", plist])
    return so.strip() if rc == 0 else None


def patch_info_plist(app: str, target: int):
    """platform 7 -> iPhoneSimulator form (aligned to the installed simulator SDK +
    a real simulator app's Info.plist). platform 6 -> leave untouched (that exact form
    was validated at runtime in battleJ/K)."""
    plist = os.path.join(app, "Info.plist")
    keys = ("CFBundleSupportedPlatforms", "DTPlatformName", "DTSDKName", "DTPlatformVersion",
            "DTXcode", "DTXcodeBuild", "DTSDKBuild", "DTPlatformBuild",
            "MinimumOSVersion", "LSRequiresIPhoneOS", "UIDeviceFamily")
    before = {k: plutil_get(plist, k) for k in keys}
    if target != PLATFORM_IOSSIMULATOR:
        return [], before, before
    sets = [
        ("CFBundleSupportedPlatforms", "json", '["iPhoneSimulator"]'),
        ("DTPlatformName", "string", "iphonesimulator"),
        ("DTSDKName", "string", SIM_SDK_CANONICAL_NAME),
        ("DTPlatformVersion", "string", SIM_SDK_VERSION),
        ("DTXcode", "string", SIM_DTXCODE),
        ("DTXcodeBuild", "string", SIM_DTXCODE_BUILD),
        ("DTSDKBuild", "string", SIM_SDK_BUILD),
        ("DTPlatformBuild", "string", SIM_SDK_BUILD),
    ]
    applied = []
    for key, kind, val in sets:
        rc, so, se = run(["plutil", "-replace", key, "-" + kind, val, plist])
        applied.append((key, val, rc))
    after = {k: plutil_get(plist, k) for k in keys}
    return applied, before, after


def sign(path: str, entitlements: str | None = None, deep=False):
    cmd = ["codesign", "-f", "-s", "-", "--timestamp=none"]
    if entitlements:
        cmd += ["--entitlements", entitlements]
    if deep:
        cmd += ["--deep"]
    cmd += [path]
    return run(cmd)


# ---------------------------------------------------------------- commands
EXPECTED_PADDING_NAME = DEFAULT_LOAD_PATH


def cmd_verify(args):
    mo = MachO(args.app_exe)
    end, pad = mo.padding_after_cmds()
    zeros = all(b == 0 for b in pad)
    info = {
        "path": args.app_exe,
        "size": mo.size,
        "sha256": sha256_file(args.app_exe),
        "filetype": mo.filetype,
        "is_executable": mo.is_executable(),
        "ncmds": mo.ncmds,
        "sizeofcmds": mo.sizeofcmds,
        "cmds_end": mo.cmds_end,
        "parsed_cmds_end": mo.parsed_cmds_end,
        "cmds_consistent": mo.cmds_end == mo.parsed_cmds_end,
        "platform": mo.build_version_platform(),
        "padding_start": mo.cmds_end,
        "padding_end": end,
        "padding_bytes": end - mo.cmds_end,
        "padding_all_zero": zeros,
        "load_dylib_count": len(mo.dylibs()),
        "load_dylibs": mo.dylib_names(),
    }
    if args.app:
        inv = {}
        for mp in macho_files(args.app):
            mo2 = MachO(mp)
            key = (mo2.build_version_platform(), tuple("0x%02x" % c for c in mo2.version_min_kinds()))
            inv.setdefault(str(key), 0)
            inv[str(key)] += 1
        info["macho_platform_inventory"] = inv
    if args.json:
        print(json.dumps(info, indent=2, ensure_ascii=False))
    else:
        for k, v in info.items():
            if k == "load_dylibs":
                continue
            print(f"{k}: {v}")
        print("load_dylibs:")
        for n in info["load_dylibs"]:
            print(f"  {n}")
    if args.expect_load:
        ok = args.expect_load in info["load_dylibs"]
        print(f"expect_load({args.expect_load}): {'FOUND' if ok else 'MISSING'}")
        return 0 if ok else 1
    return 0


def cmd_manifest(args):
    m = manifest(args.app)
    write_manifest(m, args.out)
    print(f"{len(m)} files -> {args.out}")
    return 0


def build_probe_dylib(work: str, name: str, platform: int, extra_cc=None):
    """Build the probe dylib for the requested platform (6 = macCatalyst, 7 = iOS Simulator)."""
    src = os.path.join(work, "probe.c")
    out = os.path.join(work, "build", name)
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with open(src, "w") as f:
        f.write(PROBE_C)
    triple = "arm64-apple-ios17.0-macabi" if platform == PLATFORM_MACCATALYST else \
             "arm64-apple-ios17.0-simulator" if platform == PLATFORM_IOSSIMULATOR else \
             "arm64-apple-ios17.0"
    # NOTE: no -Wl,-no_uuid here. LC_UUID is REQUIRED: the simulator dyld refuses a dependency
    # with "missing LC_UUID load command" (measured: ipa-embed-run/raw/arm1-console.txt).
    # ld64 derives LC_UUID from the content, so the build stays reproducible (checked by the
    # idempotency command).
    cmd = ["clang", "-target", triple, "-dynamiclib", "-O1",
           "-install_name", "@rpath/" + name, "-o", out, src]
    if extra_cc:
        cmd[1:1] = extra_cc
    rc, so, se = run(cmd)
    if rc != 0:
        raise SystemExit(f"clang failed rc={rc}\n{se}")
    mo = MachO(out)
    plat = mo.build_version_platform()
    if plat != platform:
        raise SystemExit(f"built dylib platform={plat}, expected {platform} (triple {triple})")
    return out


def cmd_embed(args):
    global SDK_MODE
    t0 = time.time()
    target = args.platform
    SDK_MODE = getattr(args, "min_sdk_mode", "task7")
    work = args.work
    evidence = args.evidence
    if evidence:
        os.makedirs(evidence, exist_ok=True)
    os.makedirs(work, exist_ok=True)

    input_app = os.path.abspath(args.input)
    # main executable = CFBundleExecutable from Info.plist (fallback: first MH_EXECUTE
    # file at the bundle root).
    input_exe = main_executable(input_app)

    log = []
    def L(msg):
        print(msg)
        log.append(msg)

    # ---------- phase 0: preconditions on the pristine input (never modified)
    mo_in = MachO(input_exe)
    end, pad = mo_in.padding_after_cmds()
    if not mo_in.is_executable():
        raise SystemExit("input main file is not MH_EXECUTE")
    if end - mo_in.cmds_end < 72:
        raise SystemExit(f"not enough header padding: {end - mo_in.cmds_end} bytes")
    if not all(b == 0 for b in pad):
        raise SystemExit("header padding is not all zero -> refusing to patch")
    in_plat = mo_in.build_version_platform()
    if in_plat not in (PLATFORM_IOS, PLATFORM_MACCATALYST, PLATFORM_IOSSIMULATOR):
        raise SystemExit(f"input main-executable platform {in_plat} is not one of 2/6/7")
    L(f"[pre] input main-executable platform = {in_plat} ({PLATFORM_NAMES.get(in_plat, '?')}); "
      f"target = {target} ({PLATFORM_NAMES.get(target, '?')})")
    name = args.name
    load_path = "@loader_path/Frameworks/" + name
    # struct dylib_command { uint32 cmd; uint32 cmdsize; struct lc_str name(=24);
    #                        uint32 timestamp; uint32 current_version; uint32 compat_version; }
    body = load_path.encode() + b"\0"
    cmdsize = (24 + len(body) + 7) & ~7
    payload = struct.pack("<IIIIII", LC_LOAD_DYLIB, cmdsize, 24, 0, 0x10000, 0x10000) + body
    payload += b"\0" * (cmdsize - len(payload))
    if load_path in mo_in.dylib_names():
        raise SystemExit(f"{load_path} already present in the input (not a pristine bundle)")
    L(f"[pre] input={input_app}")
    L(f"[pre] main exe sha256={sha256_file(input_exe)} size={mo_in.size}")
    L(f"[pre] ncmds={mo_in.ncmds} sizeofcmds={mo_in.sizeofcmds} cmds_end={mo_in.cmds_end} "
      f"padding={end - mo_in.cmds_end}B all-zero ✓")
    L(f"[pre] new LC_LOAD_DYLIB name={load_path} cmdsize={cmdsize}")
    if cmdsize != 72:
        L(f"[warn] cmdsize is {cmdsize}, not 72 (depends on the dylib name length)")

    # ---------- phase 1: clone (CoW) — the only copy of the bundle
    out_app = os.path.join(work, "NR.app")
    if os.path.exists(out_app):
        shutil.rmtree(out_app)
    rc, so, se = run(["cp", "-c", "-R", input_app, out_app])
    if rc != 0:
        raise SystemExit(f"cp -c -R failed rc={rc}: {se}")
    out_exe = main_executable(out_app)
    L(f"[clone] cp -c -R {input_app} -> {out_app}")

    # ---------- phase 2: manifest BEFORE (of the clone == the pristine input)
    before = manifest(out_app)
    write_manifest(before, os.path.join(work, "before_sha256.txt"))
    if evidence:
        write_manifest(before, os.path.join(evidence, "before_sha256.txt"))
    L(f"[manifest] before: {len(before)} files")

    # ---------- phase 3: probe dylib into Frameworks/
    fw = os.path.join(out_app, "Frameworks")
    os.makedirs(fw, exist_ok=True)
    dylib_dst = os.path.join(fw, name)
    if args.dylib:
        shutil.copy2(args.dylib, dylib_dst)
        built = args.dylib
        L(f"[dylib] copied prebuilt {args.dylib} -> {dylib_dst}")
    else:
        built = build_probe_dylib(work, name, target)
        shutil.copy2(built, dylib_dst)
        L(f"[dylib] built {built} -> {dylib_dst}")
    mo_dylib = MachO(dylib_dst)
    L(f"[dylib] platform={mo_dylib.build_version_platform()} sha256={sha256_file(dylib_dst)}")

    # ---------- phase 3b: platform rewrite for every Mach-O in the bundle
    all_machos = macho_files(out_app)
    plat_rows = []
    patched_files = 0
    for mp in all_machos:
        ch, b, a = patch_macho_platform(mp, target)
        plat_rows.append((os.path.relpath(mp, out_app), b, a, len(ch)))
        if ch:
            patched_files += 1
    L(f"[platform] {len(all_machos)} Mach-O files; {patched_files} rewritten to platform {target}")
    if args.plist_mode == "align" or target == PLATFORM_IOSSIMULATOR:
        applied, pb, pa = patch_info_plist(out_app, target)
        L(f"[platform] Info.plist: {applied if applied else 'left untouched'}")
    else:
        applied, pb, pa = [], None, None
        L("[platform] Info.plist: left untouched (--plist-mode keep)")
    if evidence:
        with open(os.path.join(evidence, f"platform_{target}_machos.txt"), "w") as f:
            f.write(f"# every Mach-O in the bundle, platform rewrite to {target}\n")
            f.write("# relpath\tbefore\tafter\tbytes_changed\n")
            for rel, b, a, n in plat_rows:
                f.write(f"{rel}\t{b}\t{a}\t{n}\n")
        if pb is not None:
            with open(os.path.join(evidence, f"platform_{target}_infoplist.txt"), "w") as f:
                f.write("key\tbefore\tafter\n")
                for k in pb:
                    f.write(f"{k}\t{pb.get(k)}\t{pa.get(k)}\n")
        # vtool / otool spot checks on >=3 Mach-Os (main exe + 2 Frameworks)
        picks = [out_exe] + [p for p in all_machos if p != out_exe][:2]
        with open(os.path.join(evidence, f"platform_{target}_vtool.txt"), "w") as f:
            for p in picks:
                f.write(f"===== {os.path.relpath(p, out_app)} =====\n")
                rc, so, se = run(["vtool", "-show-build", p])
                f.write(so + se)
                rc, so, se = run(["otool", "-l", p])
                keep = []
                grab = 0
                for ln in so.splitlines():
                    if "LC_BUILD_VERSION" in ln or "LC_VERSION_MIN" in ln:
                        grab = 5
                    if grab > 0:
                        keep.append(ln); grab -= 1
                f.write("----- otool -l (platform cmds) -----\n" + "\n".join(keep) + "\n")

    # ---------- phase 4: patch the main executable
    with open(out_exe, "r+b") as f:
        f.seek(0)
        hdr = bytearray(f.read(32))
        struct.pack_into("<I", hdr, 16, mo_in.ncmds + 1)              # ncmds
        struct.pack_into("<I", hdr, 20, mo_in.sizeofcmds + cmdsize)   # sizeofcmds
        f.seek(0)
        f.write(hdr)
        f.seek(mo_in.cmds_end)
        f.write(payload)
        f.flush()
        os.fsync(f.fileno())
    mo_out = MachO(out_exe)
    L(f"[patch] wrote {cmdsize}B at file offset {mo_in.cmds_end}")
    L(f"[patch] ncmds {mo_in.ncmds} -> {mo_out.ncmds}; sizeofcmds {mo_in.sizeofcmds} -> {mo_out.sizeofcmds}")
    changed = []
    with open(input_exe, "rb") as a, open(out_exe, "rb") as b:
        da, db = a.read(), b.read()
    n = min(len(da), len(db))
    for i in range(n):
        if da[i] != db[i]:
            changed.append(i)
    L(f"[patch] byte-diff vs pristine: {len(changed)} differing bytes "
      f"(header fields + the new command); file size {len(da)} -> {len(db)}")
    if evidence:
        with open(os.path.join(evidence, "bytes_changed.txt"), "w") as f:
            f.write("# offsets (decimal) of every byte that differs from the pristine main executable\n")
            f.write(f"# pristine size={len(da)} patched size={len(db)} ncmds={mo_in.ncmds}->{mo_out.ncmds} "
                    f"sizeofcmds={mo_in.sizeofcmds}->{mo_out.sizeofcmds} cmdsize={cmdsize}\n")
            for i in changed:
                f.write(f"{i}\t0x{i:x}\t{da[i]:02x}\t{db[i]:02x}\n")
            if len(db) > len(da):
                f.write(f"# bytes {len(da)}..{len(db)-1}: appended (signature blob)\n")

    # ---------- phase 5: sign (dylib -> main exe -> bundle)
    ent = None
    if args.entitlements == "gta":
        ent = os.path.join(work, "ent_gta.plist")
        with open(ent, "w") as f:
            f.write('<?xml version="1.0" encoding="UTF-8"?>\n'
                    '<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" '
                    '"http://www.apple.com/DTDs/PropertyList-1.0.dtd">\n'
                    '<plist version="1.0"><dict>'
                    '<key>get-task-allow</key><true/>'
                    '<key>com.apple.security.get-task-allow</key><true/>'
                    '</dict></plist>\n')
    if not args.no_sign:
        signed = 0
        for mp in all_machos:
            rc, so, se = sign(mp, ent)
            if rc != 0:
                raise SystemExit(f"signing {mp} failed rc={rc}: {se}")
            signed += 1
        rc, so, se = sign(out_exe, ent)
        L(f"[sign] codesign main executable (2nd pass after header patch) rc={rc}")
        if rc != 0:
            raise SystemExit("signing main executable failed")
        rc, so, se = sign(out_app, ent)
        L(f"[sign] ad-hoc signed {signed} Mach-O files + main exe + bundle; bundle rc={rc}")
        if rc != 0:
            raise SystemExit("bundle signing failed")

    # ---------- phase 6: verification + evidence
    after = manifest(out_app)
    if evidence:
        write_manifest(after, os.path.join(evidence, "after_sha256.txt"))
    only_a, only_b, chg = diff_manifests(before, after)
    L(f"[manifest] after: {len(after)} files; added={only_b} changed={chg} removed={only_a}")

    checks = {}
    # 1) static load-command checks
    rc, so, se = run(["otool", "-l", out_exe])
    if evidence:
        open(os.path.join(evidence, "otool_l_main.txt"), "w").write(so + se)
    checks["otool_l_new_cmd"] = load_path in so
    rc, so2, se2 = run(["otool", "-L", out_exe])
    if evidence:
        open(os.path.join(evidence, "otool_L_main.txt"), "w").write(so2 + se2)
    checks["otool_L_name"] = load_path in so2
    rc, so3, se3 = run(["dyld_info", "-dependents", out_exe])
    dyld_txt = so3 + se3
    # NOTE: dyld_info cannot parse this client at all ("chained fixups, seg_count does not
    # match number of segments") -- verified identical on the pristine input, i.e. pre-existing
    # and NOT caused by the patch. Recorded as informational only.
    dyld_ok = "seg_count does not match" not in dyld_txt
    if evidence:
        with open(os.path.join(evidence, "dyld_info_after.txt"), "w") as f:
            f.write(f"# dyld_info -dependents (patched) rc={rc} parseable={dyld_ok}\n" + dyld_txt)
    # independent byte-level check with our own parser
    mo_check = MachO(out_exe)
    seen = [n for n in mo_check.dylib_names()]
    checks["parser_sees_cmd"] = load_path in seen
    checks["ncmds_130"] = mo_check.ncmds == mo_in.ncmds + 1
    checks["sizeofcmds_plus_cmdsize"] = mo_check.sizeofcmds == mo_in.sizeofcmds + cmdsize
    checks["cmds_end_consistent"] = mo_check.cmds_end == mo_check.parsed_cmds_end
    L(f"[verify] otool -l sees the command: {checks['otool_l_new_cmd']}; otool -L: {checks['otool_L_name']}; "
      f"own parser: {checks['parser_sees_cmd']}; dyld_info parseable={dyld_ok} (pre-existing limitation)")

    # 2) codesign --verify --strict
    vres = {}
    for label, target in (("dylib", dylib_dst), ("main_exe", out_exe), ("bundle", out_app)):
        rc, so, se = run(["codesign", "--verify", "--strict", "--verbose=2", target])
        vres[label] = {"rc": rc, "out": (so + se).strip()}
        L(f"[verify] codesign --verify --strict {label} rc={rc}")
    if evidence:
        with open(os.path.join(evidence, "codesign_verify.txt"), "w") as f:
            for k, v in vres.items():
                f.write(f"# {k}: rc={v['rc']}\n{v['out']}\n")
    checks["codesign_all_zero"] = all(v["rc"] == 0 for v in vres.values())

    # 3) seg_count unchanged (LC_SEGMENT_64 count)
    segs_in = [s[0] for s in mo_in.segments()]
    segs_out = [s[0] for s in mo_out.segments()]
    checks["segments_unchanged"] = segs_in == segs_out
    L(f"[verify] segments {segs_out} unchanged={checks['segments_unchanged']}")
    if evidence:
        with open(os.path.join(evidence, "segments.txt"), "w") as f:
            f.write("pristine: " + ", ".join(segs_in) + "\n")
            f.write("patched : " + ", ".join(segs_out) + "\n")

    # 4) zero app launches evidence.
    #    AUTHORITATIVE judge = `pgrep -x 'Nulls Royale'` (exact process NAME). `pgrep -f` is
    #    NOT usable here: it matches any process whose *command line* merely contains the
    #    string (measured false positive: another agent's bash heredoc quoting
    #    "/tmp/nr_play/base/NR.app/Nulls Royale").
    rc_x, pg_x, _ = run(["pgrep", "-x", "Nulls Royale"])
    rc_f, pg_f, _ = run(["pgrep", "-fl", "Nulls Royale"])
    mine, foreign = [], []
    for pid in pg_x.split():
        rc, cmdline, _ = run(["ps", "-p", pid, "-o", "command="])
        cmdline = cmdline.strip()
        (mine if (work in cmdline or "ipa-embed-work" in cmdline) else foreign).append((pid, cmdline))
    if evidence:
        with open(os.path.join(evidence, "pgrep_after_embed.txt"), "w") as f:
            f.write(f"# pgrep -x 'Nulls Royale' (exact NAME; authoritative) rc={rc_x}\n{pg_x}\n")
            f.write("# process table at end of embed, classified by executable path:\n")
            f.write(f"#   launched by THIS task (path under {work}) : {mine}\n")
            f.write(f"#   foreign (not launched by this task)        : {foreign}\n")
            f.write(f"# pgrep -fl (informational; also matches other agents' shell command lines) "
                    f"rc={rc_f}\n{pg_f}\n")
    # acceptance = this tool never starts the game; a foreign instance (e.g. another task's
    # simulator install) is recorded but is not ours.
    checks["no_game_process"] = len(mine) == 0
    L(f"[verify] processes named 'Nulls Royale': mine={len(mine)} foreign={len(foreign)} "
      f"{foreign if foreign else ''}")

    meta = {
        "input": input_app,
        "input_main_exe": input_exe,
        "input_main_sha256": sha256_file(input_exe),
        "work": work,
        "output_app": out_app,
        "output_main_exe": out_exe,
        "output_main_sha256": sha256_file(out_exe),
        "dylib": dylib_dst,
        "dylib_sha256": sha256_file(dylib_dst),
        "load_path": load_path,
        "cmdsize": cmdsize,
        "patch_offset": mo_in.cmds_end,
        "ncmds": [mo_in.ncmds, mo_out.ncmds],
        "sizeofcmds": [mo_in.sizeofcmds, mo_out.sizeofcmds],
        "entitlements": args.entitlements,
        "checks": checks,
        "codesign_verify": vres,
        "started": t0,
        "seconds": round(time.time() - t0, 2),
    }
    with open(os.path.join(work, "meta.json"), "w") as f:
        json.dump(meta, f, indent=2, ensure_ascii=False)
    if evidence:
        with open(os.path.join(evidence, "embed_log.txt"), "a") as f:
            f.write("\n".join(log) + "\n")
    print(json.dumps({k: meta[k] for k in ("ncmds", "sizeofcmds", "cmdsize", "patch_offset",
                                           "output_main_sha256", "dylib_sha256", "checks")},
                     indent=2, ensure_ascii=False))
    return 0 if all(checks.values()) else 1


def main_executable(app: str) -> str:
    """CFBundleExecutable from Info.plist, else the only MH_EXECUTE in the root."""
    plist = os.path.join(app, "Info.plist")
    if os.path.exists(plist):
        rc, so, se = run(["plutil", "-extract", "CFBundleExecutable", "raw", "-o", "-", plist])
        if rc == 0 and so.strip():
            p = os.path.join(app, so.strip())
            if os.path.exists(p):
                return p
    for fn in sorted(os.listdir(app)):
        p = os.path.join(app, fn)
        if os.path.isfile(p) and not os.path.islink(p):
            try:
                with open(p, "rb") as f:
                    if struct.unpack("<I", f.read(4))[0] == MH_MAGIC_64:
                        mo = MachO(p)
                        if mo.is_executable():
                            return p
            except Exception:
                pass
    raise SystemExit(f"no MH_EXECUTE found in {app}")


def cmd_rollback(args):
    work = args.work
    meta_path = os.path.join(work, "meta.json")
    if not os.path.exists(meta_path):
        raise SystemExit(f"{meta_path} missing; cannot know the pristine input")
    meta = json.load(open(meta_path))
    src = meta["input"]
    out_app = os.path.join(work, "NR.app")
    # one command: re-clone the pristine input over the working copy
    if os.path.exists(out_app):
        shutil.rmtree(out_app)
    rc, so, se = run(["cp", "-c", "-R", src, out_app])
    if rc != 0:
        raise SystemExit(f"cp -c -R failed rc={rc}: {se}")
    restored = manifest(out_app)
    base_path = args.manifest or os.path.join(args.evidence or "", "before_sha256.txt")
    if not base_path or not os.path.exists(base_path):
        # fall back to a manifest recorded next to meta.json
        alt = os.path.join(work, "before_sha256.txt")
        base_path = alt if os.path.exists(alt) else None
    if base_path and os.path.exists(base_path):
        base = read_manifest(base_path)
        only_base, only_res, chg = diff_manifests(base, restored)
        ok = not only_base and not only_res and not chg
        print(f"[rollback] restored {len(restored)} files from {src}")
        print(f"[rollback] vs manifest {base_path}: missing={len(only_base)} extra={len(only_res)} "
              f"changed={len(chg)}")
        for k in only_base[:10] + only_res[:10] + chg[:10]:
            print(f"   {k}")
        print(f"[rollback] byte-identical: {ok}")
        if args.evidence:
            with open(os.path.join(args.evidence, "rollback_check.txt"), "w") as f:
                f.write(f"source={src}\nmanifest={base_path}\nfiles={len(restored)}\n"
                        f"missing={only_base}\nextra={only_res}\nchanged={chg}\n"
                        f"byte_identical={ok}\n")
        return 0 if ok else 1
    print("[rollback] re-cloned but no manifest found to compare against")
    return 0


def cmd_idempotency(args):
    """Embed twice into two work dirs and compare every file of the two bundles."""
    common = {"evidence": None, "dylib": getattr(args, "dylib", None), "name": args.name,
              "platform": args.platform, "plist_mode": "auto",
              "entitlements": args.entitlements, "no_sign": False,
              "min_sdk_mode": "task7"}
    rc1 = cmd_embed(argparse.Namespace(**{**vars(args), "work": args.work_a, **common}))
    rc2 = cmd_embed(argparse.Namespace(**{**vars(args), "work": args.work_b, **common}))
    a = manifest(os.path.join(args.work_a, "NR.app"))
    b = manifest(os.path.join(args.work_b, "NR.app"))
    only_a, only_b, chg = diff_manifests(a, b)
    ok = not only_a and not only_b and not chg
    print(f"[idempotency] run1={len(a)} files run2={len(b)} files")
    print(f"[idempotency] only_in_run1={only_a}")
    print(f"[idempotency] only_in_run2={only_b}")
    print(f"[idempotency] differing={chg}")
    print(f"[idempotency] byte-identical across two runs: {ok}")
    if args.evidence:
        with open(os.path.join(args.evidence, "idempotency.txt"), "w") as f:
            f.write(f"run1={args.work_a}\nrun2={args.work_b}\nfiles_run1={len(a)} files_run2={len(b)}\n"
                    f"only_in_run1={only_a}\nonly_in_run2={only_b}\ndiffering={chg}\n"
                    f"byte_identical={ok}\n")
    return 0 if ok and rc1 == 0 and rc2 == 0 else 1


def build_parser():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)

    v = sub.add_parser("verify", help="static checks on a bundle (never modifies it)")
    v.add_argument("--app", required=True)
    v.add_argument("--expect-load", default=None)
    v.add_argument("--json", action="store_true")
    v.set_defaults(func=cmd_verify)

    m = sub.add_parser("manifest", help="sha256 manifest of every file in a bundle")
    m.add_argument("--app", required=True)
    m.add_argument("--out", required=True)
    m.set_defaults(func=cmd_manifest)

    e = sub.add_parser("embed", help="clone + inject LC_LOAD_DYLIB + sign")
    e.add_argument("--input", required=True)
    e.add_argument("--work", required=True)
    e.add_argument("--platform", type=int, choices=[2, 6, 7], default=6,
                   help="6 = macCatalyst (control), 7 = iOS Simulator (main target); "
                        "all Mach-O platform fields + Info.plist are rewritten accordingly")
    e.add_argument("--min-sdk-mode", choices=["task7", "preserve"], default="task7",
                   help="sdk field written into the spliced LC_BUILD_VERSION for the 4 old-style "
                        "Mach-Os: task7 = 27.0 (byte-identical to task-7's min_to_build.py), "
                        "preserve = keep the file's own sdk")
    e.add_argument("--plist-mode", choices=["auto", "align", "keep"], default="auto",
                   help="auto: platform 7 rewrites Info.plist to the simulator form, platform 6 "
                        "leaves it as-is; keep: never touch Info.plist")
    e.add_argument("--name", default=DEFAULT_DYLIB_NAME,
                   help=f"dylib file name under Frameworks/ (default {DEFAULT_DYLIB_NAME}; "
                        f"gives cmdsize 72)")
    e.add_argument("--dylib", default=None, help="use this prebuilt dylib instead of building one")
    e.add_argument("--entitlements", choices=["none", "gta"], default="none")
    e.add_argument("--no-sign", action="store_true")
    e.add_argument("--evidence", default=None)
    e.set_defaults(func=cmd_embed, app_exe=None)

    r = sub.add_parser("rollback", help="re-clone the pristine input over the working copy")
    r.add_argument("--work", required=True)
    r.add_argument("--manifest", default=None)
    r.add_argument("--evidence", default=None)
    r.set_defaults(func=cmd_rollback)

    i = sub.add_parser("idempotency", help="embed twice and compare every file")
    i.add_argument("--input", required=True)
    i.add_argument("--work-a", required=True)
    i.add_argument("--work-b", required=True)
    i.add_argument("--name", default=DEFAULT_DYLIB_NAME)
    i.add_argument("--platform", type=int, choices=[2, 6, 7], default=6)
    i.add_argument("--dylib", default=None, help="use this prebuilt dylib (e.g. the real probe)")
    i.add_argument("--entitlements", choices=["none", "gta"], default="none")
    i.add_argument("--evidence", default=None)
    i.set_defaults(func=cmd_idempotency)
    return p


if __name__ == "__main__":
    args = build_parser().parse_args()
    if getattr(args, "cmd", None) == "verify":
        args.app_exe = main_executable(args.app)
    sys.exit(args.func(args))
