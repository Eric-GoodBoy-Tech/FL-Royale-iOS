#!/usr/bin/env python3
"""platform_of.py — report the target platform of a 64-bit Mach-O, covering BOTH
declaration styles:

  * LC_BUILD_VERSION      (modern: platform field 1=macOS 2=iOS 6=macCatalyst 7=iOS-sim)
  * LC_VERSION_MIN_*      (legacy: 0x24=macOS 0x25=iOS 0x2f=tvOS 0x30=watchOS)

`vtool -show-build` prints NOTHING for the legacy LC_VERSION_MIN_* style, which
makes it unusable as the sole platform gate for a device bundle (the frozen NR
client carries 4 legacy-declared frameworks: libswift_Concurrency, HelpshiftX,
RecaptchaInterop, SnowplowTracker).

Usage: platform_of.py [--number|--long] <macho>
  default  -> short name: IOS | MACCATALYST | IOSSIMULATOR | MACOS | TVOS | WATCHOS | NONE
  --number -> the numeric platform (2 for LC_VERSION_MIN_IPHONEOS)
  --long   -> name plus the declaring command, e.g. IOS/LC_VERSION_MIN(0x25)
"""
import struct
import sys

MH_MAGIC_64 = 0xFEEDFACF
LC_BUILD_VERSION = 0x32
LC_VERSION_MIN_NAMES = {0x24: "MACOS", 0x25: "IOS", 0x2F: "TVOS", 0x30: "WATCHOS"}
BUILD_PLATFORM_NAMES = {1: "MACOS", 2: "IOS", 3: "TVOS", 4: "WATCHOS",
                        6: "MACCATALYST", 7: "IOSSIMULATOR", 9: "DRIVERKIT", 10: "VISIONOS"}
LEGACY_NUMBER = {"IOS": 2, "MACOS": 1, "TVOS": 3, "WATCHOS": 4}


def main():
    args = [a for a in sys.argv[1:] if a.startswith("--")]
    pos = [a for a in sys.argv[1:] if not a.startswith("--")]
    if not pos:
        print(__doc__)
        return 2
    path = pos[0]
    d = open(path, "rb").read()
    if len(d) < 32 or struct.unpack_from("<I", d, 0)[0] != MH_MAGIC_64:
        print("NOT64")
        return 0
    ncmds = struct.unpack_from("<I", d, 16)[0]
    off = 32
    build_plat = None
    legacy_cmd = None
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", d, off)
        if cmd == LC_BUILD_VERSION:
            build_plat = struct.unpack_from("<I", d, off + 8)[0]
        elif cmd in LC_VERSION_MIN_NAMES and legacy_cmd is None:
            legacy_cmd = cmd
        if cmdsize == 0:
            break
        off += cmdsize

    if build_plat is not None:
        name = BUILD_PLATFORM_NAMES.get(build_plat, "UNKNOWN(%d)" % build_plat)
        if "--number" in args:
            print(build_plat)
        elif "--long" in args:
            print(f"{name}/LC_BUILD_VERSION")
        else:
            print(name)
        return 0
    if legacy_cmd is not None:
        name = LC_VERSION_MIN_NAMES[legacy_cmd]
        if "--number" in args:
            print(LEGACY_NUMBER.get(name, -1))
        elif "--long" in args:
            print(f"{name}/LC_VERSION_MIN(0x{legacy_cmd:x})")
        else:
            print(name)
        return 0
    print("NONE")
    return 0


if __name__ == "__main__":
    sys.exit(main())
