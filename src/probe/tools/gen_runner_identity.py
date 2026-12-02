#!/usr/bin/env python3
"""gen_runner_identity.py -- write/verify the shipped cold-clone runner identity.

Original contract: FL-Royale/baseline/native_runner/probe/cold_clone_adapter.inc
:210-226 compares three *live* digests against three *fixed* expectations
compiled into the shipped product:

    libg identity               the loaded engine module
    content_fingerprint_sha256  res/fingerprint.json
    content_assets_sha256       res/assets.scdb

and admits only when all three are equal.  On Android the expectations are
source constants because the APK carries a libg.so that is not modified after
build.  On iOS the engine is the app's main executable, so the expected values
are a product-install artifact generated from the finished bundle:

    <App>.app/firstlight/runner_identity.json

This tool is that producer.  The consumer is the host boot binder
(``FLHostSessionBindRunnerPins``) and then the probe's ``evaluate_admission``;
neither derives its expectation from the observation it verifies.

Why the engine-image expectation is not the whole-file SHA-256
--------------------------------------------------------------
codesign rewrites the main executable of a bundle: its CodeDirectory carries
special slots for the bundle's ``Info.plist`` and ``CodeResources``.  The record
is a sealed bundle resource, so writing it changes ``CodeResources``, which
changes the executable's signature, which changes its whole-file SHA-256.  A
record that contains the whole-file SHA-256 therefore has to be written after
the file it describes, and writing it changes that file again: measured on the
build fixture, three seal/update rounds produced three different whole-file
hashes (and six on the device product).  There is no fixed point.

The equivalent identity excludes exactly the bytes code signing owns.  For a
Mach-O image it is::

    sha256 over, for every architecture slice in the slice table's own order,
        the slice's bytes from slice start to slice end, with
        - the LC_CODE_SIGNATURE blob [dataoff, dataoff + datasize) omitted
          entirely (not zeroed: its length may change with the signing
          configuration),
        - the LC_CODE_SIGNATURE command's dataoff and datasize fields hashed
          as zero,
        - the __LINKEDIT segment command's vmsize and filesize fields hashed
          as zero.

A thin Mach-O is one slice covering the file; the fat header (fat_arch table
and inter-slice padding) is not hashed, so a slice-layout shift caused only by a
signature-size change is not an identity change.  Everything else is covered -
Mach-O header, every load command, __TEXT/__DATA/__LINKEDIT content, symbol
tables - so a real content mutation changes the digest and fails closed.  This
is the same algorithm the probe implements in
``src/probe/src/probe_image_digest.cpp``; ``tests/host/b14_image_digest_test.cpp``
proves the two agree on signed thin and fat fixtures.

Record::

    {"schema":"firstlight-runner-identity.v1",
     "image_digest_scheme":"macho-signature-excluded-sha256-v1",
     "libg_sha256":"<64 lower hex: the digest above>",
     "content_fingerprint_sha256":"<64 lower hex>",
     "content_assets_sha256":"<64 lower hex>"}

Resolution order is the probe's own (probe_attestation.cpp
``content_directories``/``first_existing_file``)::

    <HOME>/Documents/updated, <HOME>/Documents/updated/res,
    <bundle>/runtime-update, <bundle>/Contents/Resources/runtime-update,
    <bundle>/res, <bundle>/Contents/Resources/res

The per-user overlay is only used when ``--home`` is given. Package
builders use ``--reference-content`` to pin the Android reference update
instead of the older bundled res. The live probe still reads the actual
installed content, including the overlay, for its independent comparison.

Signing order: sign the nested code and the main executable, write this record,
then seal the bundle so the record is covered by CodeResources.  The recorded
digest does not change across that seal (that is the property above).

Failure order: the image is parsed and hashed first, then the two content files
are resolved and hashed, then the record is validated; any failure leaves no
record behind and exits non-zero.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import plistlib
import struct
import sys
from pathlib import Path

SCHEMA = "firstlight-runner-identity.v1"
DIGEST_SCHEME = "macho-signature-excluded-sha256-v1"
RECORD_RELATIVE = Path("firstlight") / "runner_identity.json"
FINGERPRINT_NAME = "fingerprint.json"
ASSETS_NAME = "assets.scdb"
HEX = set("0123456789abcdef")
REFERENCE_CONTENT_PINS = {
    "content_fingerprint_sha256": "e0cb2fb9eb2fdd0df1afcb00df3e3ba61cf25aa8b24e39c17cc391d952a4e339",
    "content_assets_sha256": "4b99bfd5d5fb52fe79bba74cd1990ce08fc4f46064d905c64cb5c281b6474e7b",
}

MH_MAGIC_64 = 0xFEEDFACF
FAT_MAGIC = 0xCAFEBABE
FAT_MAGIC_64 = 0xCAFEBABF
LC_CODE_SIGNATURE = 0x1D
LC_SEGMENT_64 = 0x19
MAX_FAT_ARCH = 64
MAX_COMMAND_BYTES = 1 << 20


class Failure(RuntimeError):
    pass


def require(condition: object, message: str) -> None:
    if not condition:
        raise Failure(message)


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def is_lower_hex(value: object, length: int) -> bool:
    return isinstance(value, str) and len(value) == length and set(value) <= HEX


def _u32le(data: bytes, offset: int) -> int:
    return struct.unpack_from("<I", data, offset)[0]


def _u32be(data: bytes, offset: int) -> int:
    return struct.unpack_from(">I", data, offset)[0]


def _slices(data: bytes) -> list[tuple[int, int]]:
    """Architecture slices in the Mach-O's own table order."""
    require(len(data) >= 8, "image header unreadable")
    magic = _u32be(data, 0)
    if magic not in (FAT_MAGIC, FAT_MAGIC_64):
        require(len(data) >= 32, "image too small")
        require(_u32le(data, 0) == MH_MAGIC_64, "not a 64-bit Mach-O")
        return [(0, len(data))]
    count = _u32be(data, 4)
    require(0 < count <= MAX_FAT_ARCH, "fat arch count invalid")
    entry_size = 20 if magic == FAT_MAGIC else 32
    require(8 + count * entry_size <= len(data), "fat header truncated")
    slices: list[tuple[int, int]] = []
    for index in range(count):
        base = 8 + index * entry_size
        offset = _u32be(data, base + 8)
        size = _u32be(data, base + 12)
        require(size >= 32 and offset + size <= len(data), "fat slice out of range")
        slices.append((offset, size))
    return slices


def _slice_specials(data: bytes, offset: int, size: int) -> list[tuple[int, int, bool]]:
    """(absolute offset, size, zero) for one slice; non-zero entries are omitted."""
    require(_u32le(data, offset) == MH_MAGIC_64, "slice is not a 64-bit Mach-O")
    ncmds = _u32le(data, offset + 16)
    sizeofcmds = _u32le(data, offset + 20)
    require(sizeofcmds <= MAX_COMMAND_BYTES and sizeofcmds <= size - 32, "load commands out of range")
    commands = offset + 32
    specials: list[tuple[int, int, bool]] = []
    have_signature = False
    have_linkedit = False
    cursor = 0
    for _ in range(ncmds):
        require(cursor + 8 <= sizeofcmds, "load command truncated")
        command = _u32le(data, commands + cursor)
        command_size = _u32le(data, commands + cursor + 4)
        require(command_size >= 8 and command_size <= sizeofcmds - cursor, "load command size invalid")
        absolute = commands + cursor
        if command == LC_CODE_SIGNATURE:
            require(not have_signature and command_size >= 16, "code-signature command invalid")
            have_signature = True
            dataoff = _u32le(data, absolute + 8)
            datasize = _u32le(data, absolute + 12)
            require(dataoff + datasize <= size, "code-signature blob out of range")
            if datasize:
                specials.append((offset + dataoff, datasize, False))
            specials.append((absolute + 8, 8, True))
        elif command == LC_SEGMENT_64:
            require(command_size >= 72, "segment command invalid")
            if data[absolute + 8:absolute + 18] == b"__LINKEDIT":
                require(not have_linkedit, "duplicate __LINKEDIT segment")
                have_linkedit = True
                specials.append((absolute + 32, 8, True))  # vmsize
                specials.append((absolute + 48, 8, True))  # filesize
        cursor += command_size
    return specials


def image_identity_digest(path: Path) -> tuple[str, str]:
    """Return (whole-file sha256, signature-excluded identity digest)."""
    data = path.read_bytes()
    raw = hashlib.sha256(data).hexdigest()
    slices = _slices(data)
    specials: list[tuple[int, int, bool]] = []
    for offset, size in slices:
        specials.extend(_slice_specials(data, offset, size))
    specials.sort(key=lambda item: (item[0], item[1]))
    digest = hashlib.sha256()
    cursor = 0
    for offset, size in slices:
        end = offset + size
        position = offset
        while cursor < len(specials) and specials[cursor][0] < end:
            start, length, is_zero = specials[cursor]
            cursor += 1
            require(offset <= start and start + length <= end, "special range outside slice")
            require(position <= start, "special ranges overlap")
            digest.update(data[position:start])
            if is_zero:
                digest.update(b"\x00" * length)
            position = start + length
        digest.update(data[position:end])
    require(cursor == len(specials), "special range outside image")
    return raw, digest.hexdigest()


def bundle_root(executable: str) -> str | None:
    """Port of probe_attestation.cpp bundle_root(): last ".app" path segment."""
    last = None
    start = 0
    while True:
        index = executable.find(".app", start)
        if index < 0:
            break
        following = executable[index + 4:index + 5]
        if following in ("", "/"):
            last = index + 4
        start = index + 1
    return executable[:last] if last is not None else None


def content_directories(bundle: str, home: str | None) -> list[Path]:
    """Same order as probe_attestation.cpp content_directories()."""
    directories: list[Path] = []
    if home:
        directories.append(Path(home) / "Documents" / "updated")
        directories.append(Path(home) / "Documents" / "updated" / "res")
    directories.append(Path(bundle) / "runtime-update")
    directories.append(Path(bundle) / "Contents" / "Resources" / "runtime-update")
    directories.append(Path(bundle) / "res")
    directories.append(Path(bundle) / "Contents" / "Resources" / "res")
    return directories


def readable(path: Path) -> bool:
    try:
        with path.open("rb"):
            return True
    except OSError:
        return False


def first_existing(directories: list[Path], name: str) -> Path | None:
    for directory in directories:
        candidate = directory / name
        if readable(candidate):
            return candidate
    return None


def executable_name(app: Path, override: Path | None) -> Path:
    if override is not None:
        path = override if override.is_absolute() else (app / override)
        require(path.is_file(), f"executable not found: {path}")
        return path
    info = app / "Info.plist"
    require(info.is_file(), f"missing Info.plist: {info}")
    payload = plistlib.loads(info.read_bytes())
    name = payload.get("CFBundleExecutable")
    require(isinstance(name, str) and name, "Info.plist has no CFBundleExecutable")
    for candidate in (app / name, app / "Contents" / "MacOS" / name):
        if candidate.is_file():
            return candidate
    raise Failure(f"CFBundleExecutable not found in bundle: {name}")


def compute(app: Path, executable: Path | None, home: Path | None,
            reference_content: bool = False) -> tuple[dict, dict]:
    require(app.is_dir(), f"app bundle not found: {app}")
    main = executable_name(app, executable)
    root = bundle_root(str(main.resolve()))
    require(root is not None, f"executable is not inside an .app bundle: {main}")
    raw, normalized = image_identity_digest(main)
    if reference_content:
        content = REFERENCE_CONTENT_PINS
        content_facts = {"content_source": "FL-Royale cold_clone_adapter.inc:218-219"}
    else:
        directories = content_directories(root, str(home.resolve()) if home else None)
        fingerprint = first_existing(directories, FINGERPRINT_NAME)
        require(fingerprint is not None,
                "no fingerprint.json in " + ", ".join(str(d) for d in directories))
        assets = first_existing(directories, ASSETS_NAME)
        require(assets is not None,
                "no assets.scdb in " + ", ".join(str(d) for d in directories))
        content = {"content_fingerprint_sha256": sha256_file(fingerprint),
                   "content_assets_sha256": sha256_file(assets)}
        content_facts = {"fingerprint": str(fingerprint), "assets": str(assets)}
    record = {
        "schema": SCHEMA,
        "image_digest_scheme": DIGEST_SCHEME,
        "libg_sha256": normalized,
        **content,
    }
    facts = {"record": record, "app": str(app), "executable": str(main),
             "raw_image_sha256": raw, **content_facts}
    return record, facts


def encode(record: dict) -> str:
    return json.dumps(record, sort_keys=True, separators=(",", ":")) + "\n"


def validate(record: object, source: str) -> dict:
    require(isinstance(record, dict), f"{source}: not a JSON object")
    require(record.get("schema") == SCHEMA, f"{source}: schema != {SCHEMA}")
    require(record.get("image_digest_scheme") == DIGEST_SCHEME,
            f"{source}: image_digest_scheme != {DIGEST_SCHEME}")
    required = ("libg_sha256", "content_fingerprint_sha256", "content_assets_sha256")
    for key in required:
        require(is_lower_hex(record.get(key), 64), f"{source}: {key} is not 64 lower hex")
    extra = sorted(set(record) - {"schema", "image_digest_scheme", *required})
    require(not extra, f"{source}: unexpected keys {extra}")
    return record


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--app", required=True, type=Path, help="finished .app bundle")
    parser.add_argument("--executable", type=Path, default=None,
                        help="main executable (default: CFBundleExecutable)")
    content_source = parser.add_mutually_exclusive_group()
    content_source.add_argument("--home", type=Path, default=None,
                                help="container HOME for runtime overlay resolution (default: bundle only)")
    content_source.add_argument("--reference-content", action="store_true",
                                help="pin the Android reference update for the installed bundle")
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--write", action="store_true", help="write a new record")
    mode.add_argument("--refresh", action="store_true", help="rewrite an existing record")
    mode.add_argument("--verify", action="store_true", help="compare the installed record")
    mode.add_argument("--print", action="store_true", dest="print_only",
                      help="print the computed values, neither read nor write the record")
    parser.add_argument("--json", type=Path, default=None, help="write the computed facts here")
    args = parser.parse_args(argv)

    app = args.app.resolve()
    record, facts = compute(app, args.executable, args.home, args.reference_content)
    target = app / RECORD_RELATIVE
    if args.print_only:
        pass
    elif args.write or args.refresh:
        require(not target.is_symlink(), f"refusing symlink target: {target}")
        if target.exists() and not args.refresh:
            raise Failure(f"record already exists (use --refresh): {target}")
        target.parent.mkdir(parents=True, exist_ok=True)
        temporary = target.with_name(target.name + ".tmp")
        temporary.write_text(encode(record))
        os.replace(temporary, target)
        validate(json.loads(target.read_text()), str(target))
        print(f"RUNNER_IDENTITY_WRITTEN {target}", flush=True)
    else:
        require(target.is_file(), f"record missing: {target}")
        installed = validate(json.loads(target.read_text()), str(target))
        keys = ("libg_sha256", "content_fingerprint_sha256", "content_assets_sha256")
        mismatched = [key for key in keys if installed[key] != record[key]]
        if mismatched:
            for key in mismatched:
                print(f"RUNNER_IDENTITY_DRIFT {key}: recorded={installed[key]} actual={record[key]}",
                      file=sys.stderr)
            raise Failure("installed record does not match the finished bundle")
        print(f"RUNNER_IDENTITY_VERIFIED {target}", flush=True)

    if args.json is not None:
        args.json.parent.mkdir(parents=True, exist_ok=True)
        args.json.write_text(json.dumps(facts, indent=2, sort_keys=True) + "\n")
    for key in ("libg_sha256", "content_fingerprint_sha256", "content_assets_sha256"):
        print(f"{key}={record[key]}", flush=True)
    print(f"raw_image_sha256={facts['raw_image_sha256']}", flush=True)
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Failure as error:
        print(f"RUNNER_IDENTITY_FAILED: {error}", file=sys.stderr)
        sys.exit(1)
