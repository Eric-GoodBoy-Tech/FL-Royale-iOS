"""Build-time adapters for the offline command queue and native Battle Log."""

from pathlib import Path
import argparse
import struct


BASE = 0x100000000
CAVE = BASE + 0x1369700
CAVE_SIZE = 0x180
SLOTS = BASE + 0x1609FA8
SLOT_COUNT = 11
PRESENT = BASE + 0x40CFE0
SCENE_LOOKUP = BASE + 0x40D860
AFTER_PRESENT = BASE + 0x40D014
REPLAY_SUCCESS = BASE + 0x489EBC
SOURCE = BASE + 0x1C3484
SORT = BASE + 0x1C3568
DESTRUCTOR = BASE + 0x1C2BBC
REQUEST_ADMISSION = BASE + 0x38420C
REQUEST_SOURCE = BASE + 0x3843DC
COMMAND_SUCCESS = BASE + 0x48A2D0
HUD_READY = BASE + 0x12543C
HUD_PANE_DESTROY = BASE + 0x12F90C
CAMERA_STEP = BASE + 0x366230
CAMERA_TARGET = BASE + 0x3636C8
# Keep the native table, selectors and restore path. The forward selector
# adds half the supplied interval; the backward selector subtracts 20 ticks.
SKIP_TICKS = 10 * 20
TIMING = (
    ("replay checkpoint seconds", 0x4F27E0, 0x9400A123, 0x52800020),  # mov w0, #1
    ("replay back target", 0x1284C4, 0xAA1403E1, 0x51000281 | ((SKIP_TICKS - 20) << 10)),
    ("replay forward interval", 0x1287E0, 0x940B98C4, 0x52800000 | ((2 * SKIP_TICKS) << 5)),
)
NATIVE_WATCH = (
    (0x1C10EC, 0x0A170288), (0x1C1230, 0x0A340108), (0x1C20D4, 0x97FFFCF3),
    # Frame deltas at dispatch, presenter entry and camera call.
    (0x40D008, 0x1E204140), (0x40D00C, 0x1E204121),
    (0x365650, 0x1E204029), (0x365654, 0x1E204008), (0x36622C, 0x1E204100),
)


def allocations():
    return [
        dict(owner="replay", kind="site", name=name, va=va, size=size)
        for name, va, size in (
            ("battle-log records", SOURCE, 16),
            ("battle-log ordering", SORT, 4),
            ("battle-log destruction", DESTRUCTOR, 4),
            ("local replay request admission", REQUEST_ADMISSION, 4),
            ("replay response source", REQUEST_SOURCE, 4),
            ("replay command success", REPLAY_SUCCESS, 4),
            ("local command success", COMMAND_SUCCESS, 4),
            ("replay HUD ready", HUD_READY, 4),
            ("replay HUD pane destruction", HUD_PANE_DESTROY, 4),
            ("battle presentation", PRESENT, 4),
            ("replay camera step", CAMERA_STEP, 4),
            ("replay camera target", CAMERA_TARGET, 4),
            *((name, BASE + offset, 4) for name, offset, _, _ in TIMING),
        )
    ] + [
        dict(owner="replay", kind="cave", name="battle replay", va=CAVE, size=CAVE_SIZE),
        dict(owner="replay", kind="slot", name="battle replay", va=SLOTS, size=SLOT_COUNT * 8),
    ]


def layout(a):
    def load(stub, slot, absent):
        addr = SLOTS + slot * 8
        return (a.enc_adrp(16, stub, addr & ~0xFFF), a.enc_ldr_u64(16, 16, addr & 0xFFF),
                a.enc_cbz_x(16, stub + 8, absent))

    def branch_if_zero(reg, at, to):
        return a.enc_cbz_x(reg, at, to) & ~0x80000000

    cave = bytearray(CAVE_SIZE)

    def add(offset, words):
        struct.pack_into(f"<{len(words)}I", cave, offset, *words)
        return CAVE + offset

    # The three native callers keep their normal row, display and teardown logic.
    supply = add(0, (*load(CAVE, 0, CAVE + 0x10), a.enc_br(16),
                     a.enc_adrp(8, CAVE + 0x10, BASE + 0x15BF000),
                     a.enc_ldr_u64(0, 8, 0x2D8), a.enc_ret()))
    cleanup = add(0x20, (*load(CAVE + 0x20, 1, CAVE + 0x30), a.enc_br(16),
                         0xD503245F, 0xA9BD57F6, a.enc_b(CAVE + 0x38, DESTRUCTOR + 4)))
    # Return the native request's failure before the row starts waiting.
    admission = add(0x40, (*load(CAVE + 0x40, 2, CAVE + 0x64),
                           0xA9BF7BE0, a.enc_mov_x(1, 22), a.enc_blr(16),
                           a.enc_mov_x(8, 0), 0xA8C17BE0,
                           branch_if_zero(8, CAVE + 0x60, CAVE + 0x68),
                           a.enc_b(CAVE + 0x64, BASE + 0x7147C8),
                           a.enc_b(CAVE + 0x68, BASE + 0x3842C0)))
    # This request has installed the native summary. A local response completes
    # the dispatch without building a network message.
    source = add(0x80, (*load(CAVE + 0x80, 3, CAVE + 0xAC), 0xA9BF7BE0,
                        a.enc_mov_x(0, 20), a.enc_mov_x(1, 21), a.enc_blr(16),
                        a.enc_mov_x(8, 0), 0xA8C17BE0,
                        branch_if_zero(8, CAVE + 0xA4, CAVE + 0xAC),
                        a.enc_b(CAVE + 0xA8, BASE + 0x384C64),
                        a.enc_b(CAVE + 0xAC, BASE + 0x89390)))
    # The BL at the original BLR site sets the same link register. Move the
    # queue and original target into the extra C arguments before tail-branching.
    command = add(0xD0, (*load(CAVE + 0xD0, 4, CAVE + 0xE8),
                         a.enc_mov_x(2, 19), a.enc_mov_x(3, 8), a.enc_br(16), a.enc_br(8)))
    # Replay calls the recordable predicate after a successful execution.
    replay = add(0xB0, (*load(CAVE + 0xB0, 8, CAVE + 0xC8),
                       a.enc_mov_x(1, 19), a.enc_mov_x(2, 8), a.enc_br(16), a.enc_br(8)))
    sort = add(0xF0, (*load(CAVE + 0xF0, 0, CAVE + 0x100), a.enc_ret(),
                      a.enc_b(CAVE + 0x100, SORT + ((0x03FA0928 - 0x04000000) * 4))))
    hud = add(0x104, (*load(CAVE + 0x104, 5, CAVE + 0x114), a.enc_br(16),
                      a.enc_b(CAVE + 0x114, BASE + 0x1275A0)))
    pane_destroy = add(0x118, (*load(CAVE + 0x118, 6, CAVE + 0x128), a.enc_br(16),
                               a.enc_b(CAVE + 0x128, BASE + 0x12F990)))
    camera = add(0x12C, (*load(CAVE + 0x12C, 7, CAVE + 0x13C), a.enc_br(16),
                         a.enc_b(CAVE + 0x13C, BASE + 0x3677CC)))

    # s0 holds battle seconds. Pass the presenter's unscaled frame delta in s1.
    step = add(0x140, (*load(CAVE + 0x140, 9, CAVE + 0x154),
                       0x1E204121,  # fmov s1, s9
                       a.enc_br(16), a.enc_b(CAVE + 0x154, BASE + 0x363578)))

    # The clock may have stopped this branch after s10 was scaled. Gate
    # both presentation calls, before scene lookup and presenter dispatch.
    # x0 = controller. Preserve the original BL return and controller across
    # the predicate. s9..s11 and x19..x21 are callee-saved. Resume at the
    # native no-presentation path so owner updates and input stay live.
    present = add(0x158, (*load(CAVE + 0x158, 10, CAVE + 0x178),
                          0xA9BF7BE0, a.enc_blr(16), a.enc_mov_x(8, 0), 0xA8C17BE0,
                          a.enc_cbnz_w(8, CAVE + 0x174, CAVE + 0x17C),
                          a.enc_b(CAVE + 0x178, SCENE_LOOKUP),
                          a.enc_b(CAVE + 0x17C, AFTER_PRESENT)))

    def word(value):
        return struct.pack("<I", value)

    return [
        (CAVE, bytes(CAVE_SIZE), cave),
        *((BASE + offset, word(old), word(new)) for _, offset, old, new in TIMING),
        (SOURCE, bytes.fromhex("e89f009008610b91160140f9e00316aa"),
         struct.pack("<4I", a.enc_mov_x(0, 19), a.enc_bl(SOURCE + 4, supply),
                     a.enc_cbz_x(0, SOURCE + 8, BASE + 0x1C3530), a.enc_mov_x(22, 0))),
        (SORT, word(0x97FA0928), word(a.enc_bl(SORT, sort))),
        (DESTRUCTOR, word(0xA9BD57F6), word(a.enc_b(DESTRUCTOR, cleanup))),
        (REQUEST_ADMISSION, word(a.enc_bl(REQUEST_ADMISSION, BASE + 0x7147C8)),
         word(a.enc_bl(REQUEST_ADMISSION, admission))),
        (REQUEST_SOURCE, word(a.enc_bl(REQUEST_SOURCE, BASE + 0x89390)),
         word(a.enc_bl(REQUEST_SOURCE, source))),
        (REPLAY_SUCCESS, word(0xD63F0100), word(a.enc_bl(REPLAY_SUCCESS, replay))),
        (COMMAND_SUCCESS, word(0xD63F0100), word(a.enc_bl(COMMAND_SUCCESS, command))),
        (HUD_READY, word(a.enc_bl(HUD_READY, BASE + 0x1275A0)), word(a.enc_bl(HUD_READY, hud))),
        (HUD_PANE_DESTROY, word(a.enc_bl(HUD_PANE_DESTROY, BASE + 0x12F990)),
         word(a.enc_bl(HUD_PANE_DESTROY, pane_destroy))),
        (PRESENT, word(a.enc_bl(PRESENT, SCENE_LOOKUP)), word(a.enc_bl(PRESENT, present))),
        (CAMERA_STEP, word(a.enc_bl(CAMERA_STEP, BASE + 0x363578)),
         word(a.enc_bl(CAMERA_STEP, step))),
        (CAMERA_TARGET, word(a.enc_bl(CAMERA_TARGET, BASE + 0x3677CC)),
         word(a.enc_bl(CAMERA_TARGET, camera))),
    ]


def slot_offset(native, image):
    for segment in image.segments:
        if segment.vmaddr <= SLOTS and SLOTS + SLOT_COUNT * 8 <= segment.vmaddr + segment.filesize:
            if not segment.initprot & 2:
                break
            return segment.fileoff + SLOTS - segment.vmaddr
    native.fail("battle replay slots are not backed by a writable segment")


def install(native, raw, image):
    native.expect_site(raw, slot_offset(native, image), bytes(SLOT_COUNT * 8))
    for address, before, after in layout(native):
        offset = address - BASE
        native.expect_site(raw, offset, before)
        raw[offset:offset + len(after)] = after


def verify(native, raw, image):
    if any(struct.unpack_from('<I', raw, pc)[0] != word for pc, word in NATIVE_WATCH):
        return False
    offset = slot_offset(native, image)
    return raw[offset:offset + SLOT_COUNT * 8] == bytes(SLOT_COUNT * 8) and all(
        raw[address - BASE:address - BASE + len(after)] == after
        for address, _, after in layout(native)
    )


def header(native):
    cave, *sites = layout(native)
    rows = "".join(
        f"  {{0x{address - BASE + i:x}, 0x{struct.unpack_from('<I', code, i)[0]:08x}}},\n"
        for address, _, code in sites for i in range(0, len(code), 4)
    )
    return (
        "// Generated by patch_battle_replay.py.\n#pragma once\n#include <cstddef>\n#include <cstdint>\n"
        "namespace crprobe::replay::carrier {\n"
        f"inline constexpr std::uintptr_t slots = 0x{SLOTS - BASE:x};\n"
        f"inline constexpr std::size_t slot_count = {SLOT_COUNT};\n"
        f"inline constexpr std::uintptr_t cave = 0x{CAVE - BASE:x};\n"
        f"inline constexpr std::size_t cave_size = 0x{CAVE_SIZE:x};\n"
        f"inline constexpr std::uint32_t cave_hash = 0x{native.fnv1a32(cave[2]):08x};\n"
        "struct Site { std::uintptr_t offset; std::uint32_t word; };\n"
        f"inline constexpr Site sites[] = {{\n{rows}}};\n"
        "}\n"
    )


if __name__ == "__main__":
    import patch_app_buildtime as native
    import patch_remaining_carrier as remaining
    import patch_tower_post_action as tower

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--main", type=Path, required=True)
    parser.add_argument("--verify", action="store_true")
    args = parser.parse_args()
    checked_header = Path(__file__).resolve().parents[1] / "src/probe_replay_carrier.h"
    if checked_header.read_text() != header(native):
        parser.exit(1, "battle replay carrier header disagrees with the patch layout\n")
    try:
        native.validate_patch_allocations(
            native.patch_allocation_contract() + remaining.allocations() + tower.allocations() + allocations())
        binary = bytearray(args.main.read_bytes())
        image = native.parse_macho(binary)
        if image.segment("__TEXT").vmaddr != BASE or image.segment("__TEXT").fileoff != 0:
            native.fail("unexpected Mach-O layout for battle replay")
        if not args.verify:
            install(native, binary, image)
        if not verify(native, binary, image):
            native.fail("battle replay sites, cave or slots differ")
        if not args.verify:
            args.main.write_bytes(binary)
    except native.PatchError as error:
        parser.exit(1, f"{error}\n")
    print("battle replay: command, log, Watch and review HUD carriers verified")
