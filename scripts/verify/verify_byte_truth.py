#!/usr/bin/env python3
"""verify_byte_truth.py — round-trip the 乙 (build-time byte patch) spec against a
Mach-O main executable, with a SEGMENT-AWARE VA->file-offset mapper.

The 乙 spec is the one produced by tools/telemetry-3/scripts/patch_ring3.py:
  * 9 flow-gate entry `ret` stubs (門1..門5)
  * 35 telemetry event sites: 16-byte entry signature + entry+4 `b cave_i` stub
    + 35 __TEXT-tail caves + 64-byte emit cell + 128-slot ring
  * 1 Usercentrics consent-gate branch (uc1)

patch_ring3.py computes file offsets as `VA - 0x100000000`.  That identity holds
for the file-backed part of __TEXT only.  __J_W (which holds the emit CELL and the
RING) sits at a different file offset because of an inter-segment virtual gap, and
__TEXT's cave region is file-backed.  This tool maps every VA through the real
LC_SEGMENT_64 table so the verification is physically correct.

Usage: verify_byte_truth.py <macho> [--spec-dir DIR] [--out TABLE.tsv] [--json OUT.json]
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import struct
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
DEFAULT_SPEC_DIR = REPO_ROOT / "tools" / "telemetry-3" / "scripts"
B = 0x100000000
LC_SEGMENT_64 = 0x19
UC_VA = 0x100E537E4
UC_EXP = "48050036"
UC_PATCH = "2A000014"
CAVE_BASE_VA = 0x101366000
CAVE_STRIDE = 0x80
CELL_VA = 0x1016099F0
CELL_BYTES = 0x40
RING_VA = 0x10160A000
RING_BYTES = 0x2000


def load_spec(spec_dir):
    """Import the modified gates, untouched-entry guards and event sites."""
    sys.path.insert(0, spec_dir)
    import patch_ring3  # type: ignore
    return patch_ring3.FLOW_GATES, patch_ring3.FLOW_PRESERVED, patch_ring3.SITES


def parse_segments(data):
    """Read bounded LC_SEGMENT_64 records; reject malformed/truncated images."""
    if len(data) < 32 or struct.unpack_from("<I", data, 0)[0] != 0xFEEDFACF:
        raise ValueError("not a complete 64-bit little-endian Mach-O header")
    ncmds, sizeofcmds = struct.unpack_from("<II", data, 16)
    commands_end = 32 + sizeofcmds
    if commands_end > len(data):
        raise ValueError("load command table extends beyond EOF")
    off = 32
    segs = []
    for _ in range(ncmds):
        if off + 8 > commands_end:
            raise ValueError("load command header exceeds the declared table")
        cmd, cmdsize = struct.unpack_from("<II", data, off)
        if cmdsize < 8 or cmdsize % 8 or off + cmdsize > commands_end:
            raise ValueError("invalid load command size")
        if cmd == LC_SEGMENT_64:
            if cmdsize < 72:
                raise ValueError("truncated LC_SEGMENT_64")
            nsects = struct.unpack_from("<I", data, off + 64)[0]
            if 72 + nsects * 80 != cmdsize:
                raise ValueError("segment section count disagrees with command size")
            segname = data[off + 8:off + 24].split(b"\x00", 1)[0].decode("utf-8", "replace")
            vmaddr, vmsize = struct.unpack_from("<QQ", data, off + 24)
            fileoff, filesize = struct.unpack_from("<QQ", data, off + 40)
            initprot = struct.unpack_from("<I", data, off + 60)[0]
            if filesize > vmsize or vmaddr + vmsize > 1 << 64:
                raise ValueError(f"invalid segment virtual range: {segname}")
            if filesize and fileoff + filesize > len(data):
                raise ValueError(f"segment file range extends beyond EOF: {segname}")
            segs.append(dict(segname=segname, vmaddr=vmaddr, vmsize=vmsize,
                             fileoff=fileoff, filesize=filesize, initprot=initprot))
        off += cmdsize
    if off != commands_end:
        raise ValueError("load command count disagrees with declared byte size")
    # A virtual address must have one unambiguous owning segment. Empty
    # segments own no addresses; touching half-open intervals are valid.
    nonempty = sorted((s for s in segs if s["vmsize"]), key=lambda s: s["vmaddr"])
    for left, right in zip(nonempty, nonempty[1:]):
        if left["vmaddr"] + left["vmsize"] > right["vmaddr"]:
            raise ValueError(
                f"overlapping segment VM ranges: {left['segname']} / {right['segname']}")
    return segs


def seg_of(segs, va):
    for s in segs:
        if s["vmaddr"] <= va < s["vmaddr"] + s["vmsize"]:
            return s
    return None


def va_to_off(segs, va, size):
    """Map va..va+size to a file offset, or None when it is pure zero-fill.

    Returns (fileoff, kind) where kind in {'file','zerofill','mixed'}.
    Raises if the VA falls in no segment.
    """
    s = seg_of(segs, va)
    if s is None:
        raise ValueError(f"VA {va:#x} not in any segment")
    end = va + size
    if end > s["vmaddr"] + s["vmsize"]:
        raise ValueError(f"VA range {va:#x}+{size:#x} crosses segment {s['segname']}")
    seg_end = s["fileoff"] + s["filesize"]
    in_file = va < s["vmaddr"] + s["filesize"]
    if not in_file:
        return None, "zerofill"
    fo = s["fileoff"] + (va - s["vmaddr"])
    if fo + size <= seg_end:
        return fo, "file"
    return fo, "mixed"


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("macho")
    ap.add_argument("--spec-dir", default=str(DEFAULT_SPEC_DIR))
    ap.add_argument("--out")
    ap.add_argument("--json")
    args = ap.parse_args()

    data = open(args.macho, "rb").read()
    segs = parse_segments(data)
    FLOW_GATES, FLOW_PRESERVED, SITES = load_spec(args.spec_dir)

    rows = []

    def check(kind, name, va, size, exp_hex, note=""):
        try:
            fo, how = va_to_off(segs, va, size)
        except ValueError as e:
            rows.append(dict(kind=kind, name=name, va=va, size=size, fileoff=None,
                             how="ERR", expected=exp_hex, actual="", verdict="FAIL",
                             note=str(e)))
            return False
        if fo is None:
            actual = "00" * size  # zero-fill is logically zero
            how = "zerofill"
        else:
            actual = data[fo:fo + size].hex()
        ok = actual.upper() == exp_hex.upper()
        if size > 16:
            disp = (f"ZERO[{size}B]" if all(c == "0" for c in actual)
                    else "sha256=" + hashlib.sha256(bytes.fromhex(actual)).hexdigest())
        else:
            disp = actual.upper()
        rows.append(dict(kind=kind, name=name, va=va, size=size, fileoff=fo, how=how,
                         expected=(exp_hex.upper() if size <= 16 else f"ZERO[{size}B]"),
                         actual=disp,
                         verdict="OK" if ok else "MISMATCH", note=note))
        return ok

    # (A) flow gates: pre-byte must equal exp
    for name, va, exp in FLOW_GATES:
        check("FLOW", name, va, 4, exp, "pre-byte for declared flow gate (men2 side-effect NOP; others RET)")

    for name, va, exp in FLOW_PRESERVED:
        check("FLOW-preserved", name, va, 4, exp, "stock entry must remain intact")

    # (B) event sites: 16-byte entry signature
    for name, va, exp16, idx, seg in SITES:
        check("EVENT", name, va, len(exp16) // 2, exp16, f"site={idx} segment={seg}")

    # uc1
    check("UC", "uc1 Usercentrics consent-gate", UC_VA, 4, UC_EXP, f"-> {UC_PATCH}")

    # injection surfaces must be zero on the pristine device image
    check("CAVE", "cave@site0", CAVE_BASE_VA, 4, "00000000", "injection point zero")
    check("CAVE", "cave@site34", CAVE_BASE_VA + 34 * CAVE_STRIDE, 4, "00000000",
          "injection point zero")
    check("CELL", "emit cell (__J_W tail)", CELL_VA, CELL_BYTES, "00" * CELL_BYTES,
          "must be zero-filled")
    check("RING", "ring (__J_W tail)", RING_VA, RING_BYTES, "00" * RING_BYTES,
          "must be zero-filled")

    total = len(rows)
    ok = sum(1 for r in rows if r["verdict"] == "OK")
    mism = [r for r in rows if r["verdict"] != "OK"]

    hdr = "KIND\tNAME\tVA\tSIZE\tFILEOFF\tHOW\tEXPECTED\tACTUAL\tVERDICT\tNOTE"
    lines = [hdr]
    for r in rows:
        fo = hex(r["fileoff"]) if r["fileoff"] is not None else "-"
        lines.append("\t".join([r["kind"], r["name"], hex(r["va"]), str(r["size"]),
                                fo, r["how"], r["expected"], r["actual"],
                                r["verdict"], r["note"]]))
    table = "\n".join(lines) + "\n"
    if args.out:
        open(args.out, "w").write(table)

    summary = dict(binary=args.macho, sha256=sha256(args.macho),
                   segments=segs, total=total, ok=ok, mismatches=len(mism),
                   mismatched=[r["name"] for r in mism])
    if args.json:
        open(args.json, "w").write(json.dumps(summary, indent=2))

    print(table)
    print(f"SUMMARY total={total} ok={ok} mismatch={len(mism)} sha256={summary['sha256']}")
    return 0 if not mism else 1


if __name__ == "__main__":
    sys.exit(main())
