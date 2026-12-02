#!/usr/bin/env python3
"""Generate a joint B03+B04 image profile from the actual patched candidate.

Inputs are one pinned pristine device main executable and the final candidate
produced by the canonical product builder.  The profile enumerates:

* every changed 128-byte block in the executable segments (entry stubs, T1
  body caves, the B04 cave, and the buildtime cave),
* the B04 slot envelope and the T1 slot table as runtime ranges (disk must be
  zero; the probe publishes pointers at install time),
* the raw __text hash and the pristine inverse hash.

The same producer serves the platform-2 device product and the platform-6
macCatalyst product.  --platform makes the expected LC_BUILD_VERSION platform
explicit so a Catalyst pin cannot be generated from a device image or the
reverse.  The Catalyst assembler rewrites the platform declaration of the
device main; only header/load-command bytes change, so the joint text and
carrier ranges stay in the same family while the pinned block bytes and the
signature-excluded whole-image identity differ.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "scripts" / "verify"))
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "src" / "probe" / "tools"))
from verify_byte_truth import parse_segments  # noqa: E402
from gen_runner_identity import image_identity_digest  # noqa: E402

IMAGE_BASE = 0x100000000
B04_STAMP = 0x1369F80
B04_STAMP_MAGIC = b"CRB04CAR"
B04_STAMP_ROWS = 14
RUNTIME_RANGES = (
    (0x101609A30, 0x88),   # T1 body slot table
    (0x101609B80, 0x200),  # B04 post/last-lr/pre slot envelope
)


def platform_of(data: bytes) -> int:
    ncmds, sizeofcmds = struct.unpack_from("<II", data, 16)
    off = 32
    end = off + sizeofcmds
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", data, off)
        if cmd == 0x32:
            return u32(data, off + 8)
        off += cmdsize
    raise SystemExit("candidate has no LC_BUILD_VERSION platform")


def sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def u32(data: bytes, offset: int) -> int:
    return struct.unpack_from("<I", data, offset)[0]


def section(data: bytes, name: bytes) -> tuple[int, int]:
    ncmds, sizeofcmds = struct.unpack_from("<II", data, 16)
    off = 32
    end = off + sizeofcmds
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", data, off)
        if cmd == 0x19 and off + 72 <= end:
            nsects = u32(data, off + 64)
            for index in range(nsects):
                base = off + 72 + index * 80
                sect = data[base:base + 16].split(b"\0", 1)[0]
                if sect == name:
                    addr, size, fileoff = struct.unpack_from("<QQI", data, base + 32)
                    return fileoff, size
        off += cmdsize
    raise SystemExit(f"section not found: {name!r}")


def stamp(data: bytes) -> tuple[bool, int]:
    if B04_STAMP + 16 > len(data):
        return False, 0
    rows = u32(data, B04_STAMP + 8)
    return data[B04_STAMP:B04_STAMP + 8] == B04_STAMP_MAGIC and rows == B04_STAMP_ROWS, rows


def executable_segments(data: bytes) -> list[dict]:
    return [s for s in parse_segments(data) if s["initprot"] & 4 and s["filesize"]]


def changed_ranges(pristine: bytes, candidate: bytes) -> list[dict]:
    ranges = []
    for seg in executable_segments(candidate):
        start = seg["fileoff"]
        stop = seg["fileoff"] + seg["filesize"]
        for off in range(start, stop, 128):
            size = min(128, stop - off)
            after = candidate[off:off + size]
            before = pristine[off:off + size]
            if after == before:
                continue
            ranges.append(dict(
                rva=seg["vmaddr"] - IMAGE_BASE + off - seg["fileoff"],
                file_offset=off,
                size=size,
                after=after.hex(),
                before=before.hex(),
            ))
    return ranges


def runtime_ranges(candidate: bytes, spans=RUNTIME_RANGES) -> list[dict]:
    ranges = []
    for va, length in spans:
        seg = next(s for s in parse_segments(candidate)
                   if s["vmaddr"] <= va < s["vmaddr"] + s["vmsize"])
        fileoff = seg["fileoff"] + va - seg["vmaddr"]
        for off in range(0, length, 128):
            size = min(128, length - off)
            chunk = candidate[fileoff + off:fileoff + off + size]
            if any(chunk):
                raise SystemExit(f"runtime range is not zero on disk: {va + off:#x}")
            ranges.append(dict(rva=va + off - IMAGE_BASE, file_offset=fileoff + off,
                               size=size, before="00" * size))
    return ranges


def array(data: bytes) -> str:
    return "{" + ",".join(f"0x{byte:02x}" for byte in data) + "}"


def render(candidate: bytes, pristine: bytes, ranges: list[dict], runtime: list[dict], *,
           namespace: str = "b04_image_pin", profile_name: str = "b04-native-carrier",
           image_identity_sha: str = "",
           note: tuple[str, ...] = (
               "// Generated from the actual B03+B04 device candidate; branch-local profile.",
               "// The final joint mainline profile is regenerated after semantic merge.",
           )) -> str:
    text_off, text_size = section(candidate, b"__text")
    pristine_text_off, pristine_text_size = section(pristine, b"__text")
    if (text_off, text_size) != (pristine_text_off, pristine_text_size):
        raise SystemExit("__text layout changed")
    ncmds, sizeofcmds = struct.unpack_from("<II", candidate, 16)
    lines = [
        "#pragma once",
        *note,
        '#include "probe_eta_image_pin_v2.h"',
        f"namespace crprobe {{ namespace {namespace} {{",
        f"inline constexpr char kTextSha[] = \"{sha(candidate[text_off:text_off + text_size])}\";",
        f"inline constexpr char kImageIdentitySha[] = \"{image_identity_sha}\";",
        f"inline constexpr char kOriginalTextSha[] = \"{sha(pristine[pristine_text_off:pristine_text_off + pristine_text_size])}\";",
        f"inline constexpr std::uint64_t kTextOffset = {text_off}, kTextSize = {text_size};",
        f"inline constexpr std::uint32_t kLoadCommandCount = {ncmds}, kLoadCommandBytes = {sizeofcmds};",
        f"inline constexpr std::uint64_t kStampOffset = {B04_STAMP};",
        f"inline constexpr std::uint32_t kStampRows = {B04_STAMP_ROWS};",
        "inline constexpr eta_image_pin::Range kRanges[] = {",
    ]
    for item in ranges:
        lines.append(
            f"{{{item['rva']},{item['file_offset']},{item['size']},"
            f"{array(bytes.fromhex(item['after']))},{array(bytes.fromhex(item['before']))}}},")
    lines += ["};", "inline constexpr eta_image_pin::RuntimeRange kRuntimeRanges[] = {"]
    for item in runtime:
        lines.append(
            f"{{{item['rva']},{item['file_offset']},{item['size']},"
            f"{array(bytes.fromhex(item['before']))}}},")
    lines += [
        "};",
        "inline constexpr eta_image_pin::Profile kProfile = {",
        f'  "{profile_name}", kTextSha, kOriginalTextSha, kTextOffset, kTextSize,',
        "  kLoadCommandCount, kLoadCommandBytes,",
        "  {{kRanges,sizeof(kRanges)/sizeof(kRanges[0])}},1,",
        "  {{kRuntimeRanges,sizeof(kRuntimeRanges)/sizeof(kRuntimeRanges[0])}},1,",
        "  false,0,0,0,0,nullptr,0,0,0,0};",
        "}}",
        "",
    ]
    return "\n".join(lines)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pristine", type=Path, required=True)
    parser.add_argument("--candidate", type=Path, required=True)
    parser.add_argument("--header", type=Path, required=True)
    parser.add_argument("--facts", type=Path, required=True)
    parser.add_argument("--platform", type=lambda value: int(value, 0), default=2,
                        choices=(2, 6),
                        help="expected LC_BUILD_VERSION platform (2 device, 6 Catalyst)")
    parser.add_argument("--namespace", default="b04_image_pin")
    parser.add_argument("--profile-name", default="b04-native-carrier")
    parser.add_argument("--note", action="append")
    parser.add_argument("--runtime", action="append", metavar="VA:LEN",
                        help="runtime-zero span (repeatable); default is the B04 slot envelope")
    args = parser.parse_args()
    if args.namespace != "b04_image_pin" and args.profile_name == "b04-native-carrier":
        raise SystemExit("a non-default namespace needs an explicit --profile-name")
    spans = [tuple(int(x, 0) for x in item.split(":")) for item in args.runtime] if args.runtime else RUNTIME_RANGES
    note = tuple(args.note) if args.note else (
        "// Generated from the actual B03+B04 device candidate; branch-local profile.",
        "// The final joint mainline profile is regenerated after semantic merge.",
    )
    candidate = args.candidate.read_bytes()
    pristine = args.pristine.read_bytes()
    present, rows = stamp(candidate)
    if not present:
        raise SystemExit(f"candidate has no B04 stamp (rows={rows})")
    if sha(pristine) != "efc0701b1d727f1e95136a39b2ade4831aeaae9a97a87e98c14cf3e1d452ccf9":
        raise SystemExit("pristine main is not the pinned device baseline")
    if platform_of(candidate) != args.platform:
        raise SystemExit(f"candidate platform is not {args.platform}")
    ranges = changed_ranges(pristine, candidate)
    runtime = runtime_ranges(candidate, spans)
    # B24: pin the signature-excluded whole-image identity.  The builder writes
    # this header before the final re-sign, and the digest excludes exactly the
    # bytes codesign rewrites, so the pinned value stays valid afterwards.
    _, image_identity_sha = image_identity_digest(args.candidate)
    args.header.write_text(render(candidate, pristine, ranges, runtime,
                                  namespace=args.namespace, profile_name=args.profile_name,
                                  image_identity_sha=image_identity_sha,
                                  note=note))
    args.facts.write_text(json.dumps({
        "candidate_sha256": sha(candidate),
        "pristine_sha256": sha(pristine),
        "platform": args.platform,
        "text_sha256": sha(candidate[section(candidate, b'__text')[0]:
                                section(candidate, b'__text')[0] + section(candidate, b'__text')[1]]),
        "ranges": len(ranges),
        "image_identity_sha256": image_identity_sha,
        "runtime_ranges": len(runtime),
        "stamp_rows": rows,
        "profile_name": args.profile_name,
        "namespace": args.namespace,
    }, indent=2) + "\n")
    print(json.dumps({"ranges": len(ranges), "runtime_ranges": len(runtime)}, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
