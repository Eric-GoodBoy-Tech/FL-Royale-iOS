#!/usr/bin/env python3
"""add_load_dylib.py — insert one LC_LOAD_DYLIB into a thin 64-bit Mach-O.

The frozen NR main executable (`Nulls Royale`) has its load-command region
ending at offset 0x3700 while its first section (__TEXT,__text) begins at
0x4000 — i.e. 0x900 bytes of header padding exist. We write a single
LC_LOAD_DYLIB into that padding and bump `ncmds`/`sizeofcmds`; **no file offset
moves and no section byte changes**. The image is re-signed afterwards by
scripts/build_integrated_bundle.sh.

This gives the real client a second carried dylib (the L7 shell surface)
through the client's own LC_LOAD_DYLIB chain — the carrier the architecture
requires (evidence/shell/report.md §1).

Usage:  add_load_dylib.py <macho> <dylib-install-name> [--dry-run]
"""
import struct
import sys

LC_SEGMENT_64 = 0x19
LC_LOAD_DYLIB = 0xC
MH_MAGIC_64 = 0xFEEDFACF


def first_section_offset(blob: bytes, ncmds: int):
    """Smallest non-zero section file offset (i.e. where real content starts)."""
    off = 32
    best = None
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", blob, off)
        if cmd == LC_SEGMENT_64:
            nsects = struct.unpack_from("<I", blob, off + 64)[0]
            sect = off + 72
            for _s in range(nsects):
                fileoff = struct.unpack_from("<I", blob, sect + 48)[0]
                if fileoff > 0 and (best is None or fileoff < best):
                    best = fileoff
                sect += 80
        off += cmdsize
    return best


def main() -> int:
    positional = [a for a in sys.argv[1:] if not a.startswith("--")]
    dry_run = "--dry-run" in sys.argv
    if len(positional) < 2:
        print(__doc__)
        return 2
    path, install_name = positional[0], positional[1]

    blob = bytearray(open(path, "rb").read())
    magic, _cputype, _cpusub, _filetype, ncmds, sizeofcmds, _flags, _res = \
        struct.unpack_from("<IiiIIIII", blob, 0)
    if magic != MH_MAGIC_64:
        print("FATAL: not a little-endian 64-bit Mach-O")
        return 3

    lc_end = 32 + sizeofcmds
    raw = 24 + len(install_name.encode()) + 1
    cmdsize = (raw + 7) & ~7
    first = first_section_offset(blob, ncmds)
    print(f"ncmds={ncmds} sizeofcmds={sizeofcmds} lc_end=0x{lc_end:x} "
          f"first_section=0x{first:x} new_cmdsize={cmdsize}")
    if first is None or lc_end + cmdsize > first:
        print("FATAL: no header slack for the new load command")
        return 4
    if install_name.encode() in bytes(blob[32:lc_end]):
        print("already present; nothing to do")
        return 0

    name = install_name.encode() + b"\0"
    cmd = bytearray(cmdsize)
    struct.pack_into("<IIIIII", cmd, 0, LC_LOAD_DYLIB, cmdsize, 24, 0, 0x10000, 0x10000)
    cmd[24:24 + len(name)] = name
    blob[lc_end:lc_end + cmdsize] = cmd
    struct.pack_into("<II", blob, 16, ncmds + 1, sizeofcmds + cmdsize)

    if dry_run:
        print("dry-run OK (not written)")
        return 0
    open(path, "wb").write(blob)
    print(f"wrote LC_LOAD_DYLIB '{install_name}' at 0x{lc_end:x} (cmdsize={cmdsize})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
