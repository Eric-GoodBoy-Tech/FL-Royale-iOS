#!/usr/bin/env python3
"""patch_ring3.py -- 乙 (build-time byte patch) telemetry-3 producer for the iOS Simulator.

Extends the PROVEN telemetry-2 producer (evidence/telemetry-2) from 2 segments to ALL
8 segments: the 16 already-pinned combat+phase sites plus the 19 remaining sites of
visibility / remaining / special-movement / action-movement / character-state /
tower-troop (telemetry-producers/SPEC.md + SPEC2.md).  Same entry+4 jump-stub + cave
design; same slide-invariant adrp scheme; a slightly larger emit cell + the 128-slot ring.

Applies, on the frozen p7-v1 main executable:
  (A) flow-gate patches (門2-門5; the former 門1 entry is the
      GameApp pending-event setter at image 0x18294 and is installed by
      probe-ios/tools/patch_app_buildtime.py as a build-time branch + cave +
      writable slot -- NOT ret-stubbed here.  That is the single install path;
      see build_nr_app.sh / build_nr_app_device.sh stage [3b]).
  (B) 35 event sites.  For each: the SECOND 4 bytes of the pinned function become
      `b cave_i`; the cave replays the displaced instruction (except kAreaDamageEligible,
      whose displaced instruction is a PC-relative `cbz` -- handled explicitly), appends
      a 64-byte record to the ring, bumps the per-site counter, and branches back.
  (C) 35 caves emitted into the __TEXT tail code cave [0x101366000, 0x101368000), stride 0x80.
  (D) CU-000534 body call: cave 27's terminal branch is retargeted to T3-free
      cave 35 (0x101367180); cave 35 saves x0..x4,x8,x30, loads the probe-owned
      adapter pointer from the 8-byte __J_W slot 0x101609AB0, calls
      it, restores and branches to entry+8.  A zero slot skips the call.
  (E) T1+T2 tranche: 15 more T3-free body caves 36..50.  Each selected
      recorder cave's terminal branch is retargeted to its row cave; the
      19-word cave saves x0..x8/x30, loads the row adapter from the __J_W
      slot table 0x101609a30+row*8, calls it, restores and branches to
      entry+8.  A zero slot skips the call (fail-closed).

Emit surface (main-image-relative, slide-invariant via adrp):
  CELL  VA 0x1016099f0 (64 B, __J_W segment-tail padding after __spd; file-backed zeros,
        0 adrp refs at offset >= 0x9f0 -- verified dead):
        +0x00 u64  total_seq             (monotonic across all 8 segments)
        +0x08 35x u8 per-site counts     (byte i = site i, 0..34)
  RING  VA 0x10160a000 .. 0x10160c000 (8192 B, __J_W tail, initprot=rw, file-backed zeros,
        0 adrp + 0 raw-pointer references -- verified dead):
        128 slots x 64 B; slot = ring + (seq & 127) * 64.
          +0x00 u64 sequence
          +0x08 u32 site           (0..34)
          +0x0c u32 segment        (1..8)
          +0x10 u64 x0   (arg0 / this)
          +0x18 u64 x1   (arg1)
          +0x20 u64 x2
          +0x28 u64 x3
          +0x30 u64 x4
          +0x38 u64 x30  (caller return address)

Usage: patch_ring3.py <main-binary> <patch-log.tsv>
"""
import struct
import sys

B = 0x100000000                       # __TEXT vmaddr (VA = base + image offset)

def va_to_file_offset(d, va, what="region", *, size=1, writable=False, outside_sections=False):
    """Map a 64-bit Mach-O VM address to its real byte offset.

    VA - B is only valid for __TEXT (fileoff 0).  The telemetry slot table
    lives in __J_W at VM 0x101609a30 (vmaddr 0x101604000, fileoff
    0x1578000), so the naive VA-B slice runs past EOF on the 0x15c1cf0
    p7 image and makes a zero assertion vacuous.  Refuse unmapped or
    zero-fill ranges instead of returning an empty slice.
    """
    def require(condition, message):
        if not condition:
            raise SystemExit(f"{what}: {message}")

    require(len(d) >= 32, "truncated Mach-O header")
    require(struct.unpack_from('<I', d, 0)[0] == 0xFEEDFACF, "not a 64-bit Mach-O")
    ncmds, sizeofcmds = struct.unpack_from('<II', d, 16)
    table_end = 32 + sizeofcmds
    require(table_end <= len(d), "load command table beyond EOF")
    require(ncmds <= sizeofcmds // 8, "command count exceeds declared table")
    off = 32
    segments = []
    # Validate ALL commands before selecting an owner. An early return could
    # hide a later overlapping segment or broken command/section table.
    for _ in range(ncmds):
        require(off + 8 <= table_end, "command header exceeds declared table")
        cmd, cmdsize = struct.unpack_from('<II', d, off)
        require(cmdsize >= 8 and cmdsize % 8 == 0 and off + cmdsize <= table_end,
                "invalid load command size")
        if cmd == 0x19:
            require(cmdsize >= 72, "short segment command")
            count = struct.unpack_from('<I', d, off + 64)[0]
            require(72 + count * 80 == cmdsize, "section count disagrees with command size")
            vmaddr, vmsize, fileoff, filesize = struct.unpack_from('<QQQQ', d, off + 24)
            require(filesize <= vmsize and vmaddr + vmsize <= 1 << 64,
                    "invalid segment virtual range")
            require(not filesize or fileoff + filesize <= len(d), "segment file range beyond EOF")
            sections = [struct.unpack_from('<QQ', d, off + 72 + index * 80 + 32)
                        for index in range(count)]
            segments.append(dict(vmaddr=vmaddr, vmsize=vmsize, fileoff=fileoff,
                                 filesize=filesize, sections=sections,
                                 initprot=struct.unpack_from('<I', d, off + 60)[0]))
        off += cmdsize
    require(off == table_end, "command count disagrees with declared byte size")
    nonempty = sorted((s for s in segments if s['vmsize']), key=lambda s: s['vmaddr'])
    for left, right in zip(nonempty, nonempty[1:]):
        require(left['vmaddr'] + left['vmsize'] <= right['vmaddr'],
                "overlapping segment VM ranges")
    for segment in nonempty:
        if segment['vmaddr'] <= va < segment['vmaddr'] + segment['vmsize']:
            delta = va - segment['vmaddr']
            require(size > 0 and delta + size <= min(segment['filesize'], segment['vmsize']),
                    "not fully file-backed")
            if writable:
                require(segment['initprot'] & 2, "segment is not writable")
            if outside_sections:
                for start, length in segment['sections']:
                    require(not (va < start + length and start < va + size),
                            "overlaps an existing section")
            return segment['fileoff'] + delta
    raise SystemExit(f"{what}: VA {va:#x} is not inside any segment")

# --- (A) flow gates: men2 side-effect NOP; other legacy entry RETs -----------
# 0x100018294 (former "men1 error-popup dispatcher") is deliberately absent:
# it is the GameApp pending-event setter and is hooked by patch_app_buildtime.py.
FLOW_GATES = [
    ("men2 bad_connection addChild",          0x1000f1500, "EFF33494"),
    ("men3 age-gate decision",                 0x100e5235c, "FFC300D1"),
    ("men4 home header",                       0x1001776b8, "FF0304D1"),
    ("men4 KingRoad popup",                    0x100215a5c, "FF8304D1"),
    ("men5 scHTTPDelegate didReceiveResponse", 0x100febe0c, "23608052"),
    ("men5 scHTTPDelegate didReceiveData",     0x100fec080, "E00313AA"),
    ("men5 scHTTPDelegate didCompleteWithError",0x100fec13c,"E00313AA"),
]

FLOW_PRESERVED = [
    # F1860 consumes root+0x180 from this constructor. Suppress its
    # addChild('bad_connection') side effect at the call site instead.
    ("men2 constructor", 0x1000f132c, "FF0301D1"),
    # CU-000282/CU-000284: slot +0x260 assembles the native Home menu.
    # It creates button_training at menu+0x228, read unconditionally by
    # the stock refresh at 0xfb7bc (Android: menu+0x240 at 0x890f80).
    ("men4 menu assembly", 0x1000fb034, "FF8301D1"),
]
FLOW_GATE_PATCHES = {0x1000f1500: "1F2003D5"}


def flow_gate_patch(va):
    return FLOW_GATE_PATCHES.get(va, "C0035FD6")


# --- (B) event sites: entry bytes pinned by SPEC/SPEC2 (16 from telemetry-2 + 19 new)
# (name, entry VA, expected 16 bytes, site_index, segment)
# segment: 1=combat 2=phase 3=visibility 4=remaining 5=special-movement
#          6=action-movement 7=character-state 8=tower-troop
SITES = [
    ("kCombatDamage",              0x10064d290, "ff0303d1fc6f06a9fa6707a9f85f08a9",  0, 1),
    ("kCombatHeal",                0x10064dc34, "ffc301d1fc6f01a9fa6702a9f85f03a9",  1, 1),
    ("kCombatImpact",              0x10061a0bc, "ff0302d1fc6f02a9fa6703a9f85f04a9",  2, 1),
    ("kCombatTerminal",            0x100619084, "f44fbea9fd7b01a9fd430091f30300aa",  3, 1),
    ("kCombatSpawn",               0x100616e4c, "610900b4ff0301d1f65701a9f44f02a9",  4, 1),
    ("kCombatConsumeCard",         0x100625e1c, "ff8303d1fc6f08a9fa6709a9f85f0aa9",  5, 1),
    ("kCombatRemove",              0x100616f94, "f44fbea9fd7b01a9fd430091f30301aa",  6, 1),
    ("kCombatDeflect",             0x10060994c, "ff0302d1fc6f02a9fa6703a9f85f04a9",  7, 1),
    ("kTargetSet",                 0x10064676c, "fa67bba9f85f01a9f65702a9f44f03a9",  8, 2),
    ("kBuffAdded",                 0x100644748, "f85fbca9f65701a9f44f02a9fd7b03a9",  9, 2),
    ("kMovementScale",             0x1006455a4, "f85fbca9f65701a9f44f02a9fd7b03a9", 10, 2),
    ("kAttackScale",               0x100645684, "f85fbca9f65701a9f44f02a9fd7b03a9", 11, 2),
    ("kMovementDelta",             0x1006510c0, "f85fbca9f65701a9f44f02a9fd7b03a9", 12, 2),
    ("kActionDispatch",            0x100614fbc, "e20100b4f44fbea9fd7b01a9fd430091", 13, 2),
    ("kAttackExecute",             0x1006486e8, "ff8304d1fc6f0ca9fa670da9f85f0ea9", 14, 2),
    ("kEffectiveMovementSpeed",    0x10060fe28, "f657bda9f44f01a9fd7b02a9fd830091", 15, 2),
    # --- 19 remaining sites (this workstream) ---
    ("kBuffRemove",                0x1006448ec, "ff0302d1fc6f02a9fa6703a9f85f04a9", 16, 3),
    ("kResourceFixedDelta",        0x10062827c, "f44fbea9fd7b01a9fd430091f40301aa", 17, 4),
    ("kResourceWholeDelta",        0x100628824, "08e28452217c081b94feff17",         18, 4),
    ("kCharacterSpawnHelper",      0x10060c79c, "ffc304d1fc6f0da9fa670ea9f85f0fa9", 19, 4),
    ("kAreaEffectObjectTick",      0x100607cec, "ff0305d1fc6f0ea9fa670fa9f85f10a9", 20, 4),
    ("kActionSpawnToLocationExecute",0x100597fb0,"ff4303d1fc6f07a9fa6708a9f85f09a9", 21, 4),
    ("kPendingObjectAdd",          0x100616cc0, "02e04139080040f9042140f903008052", 22, 4),
    ("kActionSpawnMode1ChildCreate",0x10061fb3c,"f85fbca9f65701a9f44f02a9fd7b03a9", 23, 4),
    ("kChangeGameObjectDataExecute",0x10057a1e4,"f657bda9f44f01a9fd7b02a9fd830091", 24, 4),
    ("kActionWaitUpdate",          0x100642d1c, "f85fbca9f65701a9f44f02a9fd7b03a9", 25, 4),
    ("kAreaDamageEligible",        0x10060fa1c, "08c040f9680000b400008052c0035fd6", 26, 4),
    ("kExecute",                   0x100649e50, "ffc301d1fc6f01a9fa6702a9f85f03a9", 27, 5),
    ("kGoldenKnightHop",           0x100635264, "fa67bba9f85f01a9f65702a9f44f03a9", 28, 6),
    ("kWarpPositionCommit",        0x10059e4ac, "ffc301d1fc6f01a9fa6702a9f85f03a9", 29, 6),
    ("kStateSetter",               0x10060bb58, "ff0303d1fc6f06a9fa6707a9f85f08a9", 30, 7),
    ("kDaggerInit",                0x10062fc38, "f44fbea9fd7b01a9fd430091f30300aa", 31, 8),
    ("kDaggerTick",                0x10062fc64, "f85fbca9f65701a9f44f02a9fd7b03a9", 32, 8),
    ("kChefInit",                  0x1006333cc, "f44fbea9fd7b01a9fd430091f30300aa", 33, 8),
    ("kChefTick",                  0x100633450, "fc6fbaa9fa6701a9f85f02a9f65703a9", 34, 8),
]

CAVE_BASE_VA = 0x101366000            # inside the __TEXT tail code cave (zeros)
CAVE_STRIDE = 0x80                    # 32 instructions per cave
CELL_VA = 0x1016099f0                 # 64-byte emit cell (__J_W tail padding)
CELL_BYTES = 0x40
RING_VA = 0x10160a000                 # ring base (__J_W tail, rw, dead)
RING_BYTES = 0x2000                   # 8192
SLOT_BYTES = 0x40                     # 64
SLOT_COUNT = RING_BYTES // SLOT_BYTES # 128 (power of two -> index = seq & 127)
SLOT_SHIFT = 6

# ---------------------------------------------------------------- encoders
def adrp(pc, target, rd):
    imm = (((target & ~0xFFF) - (pc & ~0xFFF)) >> 12)
    assert -(1 << 20) <= imm < (1 << 20), (hex(target), hex(pc))
    return 0x90000000 | ((imm & 3) << 29) | (((imm >> 2) & 0x7FFFF) << 5) | rd

def add_x_imm(rd, rn, imm):
    assert 0 <= imm < 0x1000
    return 0x91000000 | (imm << 10) | (rn << 5) | rd

def add_w_imm(rd, rn, imm):
    assert 0 <= imm < 0x1000
    return 0x11000000 | (imm << 10) | (rn << 5) | rd

def add_x_reg(rd, rn, rm):
    return 0x8B000000 | (rm << 16) | (rn << 5) | rd

def ldr_x(rt, rn, off):
    assert off % 8 == 0 and off // 8 < 0x1000
    return 0xF9400000 | ((off // 8) << 10) | (rn << 5) | rt

def str_x(rt, rn, off):
    assert off % 8 == 0 and off // 8 < 0x1000
    return 0xF9000000 | ((off // 8) << 10) | (rn << 5) | rt

def str_w(rt, rn, off):
    assert off % 4 == 0 and off // 4 < 0x1000
    return 0xB9000000 | ((off // 4) << 10) | (rn << 5) | rt

def ldrb_w(rt, rn, off):
    assert 0 <= off < 0x1000
    return 0x39400000 | (off << 10) | (rn << 5) | rt

def strb_w(rt, rn, off):
    assert 0 <= off < 0x1000
    return 0x39000000 | (off << 10) | (rn << 5) | rt

def movz_w(rd, imm16):
    return 0x52800000 | ((imm16 & 0xFFFF) << 5) | rd

def lsl_x_imm(rd, rn, shift):
    assert 0 <= shift < 64
    return 0xD3400000 | (((-shift) % 64) << 16) | ((63 - shift) << 10) | (rn << 5) | rd

def lsr_x_imm(rd, rn, shift):
    assert 0 <= shift < 64
    return 0xD3400000 | (shift << 16) | (63 << 10) | (rn << 5) | rd

def b(pc, target):
    off = (target - pc) >> 2
    assert -(1 << 25) <= off < (1 << 25), (hex(target), hex(pc), hex(target - pc))
    return 0x14000000 | (off & 0x03FFFFFF)

def cbz_x(rt, pc, target):
    off = (target - pc) >> 2
    assert -(1 << 18) <= off < (1 << 18), (hex(target), hex(pc))
    return 0xB4000000 | ((off & 0x7FFFF) << 5) | rt

def stp_x(rt, rt2, rn, imm):
    assert imm % 8 == 0 and -512 <= imm <= 504, (imm,)
    return 0xA9000000 | (((imm // 8) & 0x7F) << 15) | (rt2 << 10) | (rn << 5) | rt

def stp_x_pre(rt, rt2, rn, imm):
    assert imm % 8 == 0 and -512 <= imm <= 504, (imm,)
    return 0xA9800000 | (((imm // 8) & 0x7F) << 15) | (rt2 << 10) | (rn << 5) | rt

def ldp_x(rt, rt2, rn, imm):
    assert imm % 8 == 0 and -512 <= imm <= 504, (imm,)
    return 0xA9400000 | (((imm // 8) & 0x7F) << 15) | (rt2 << 10) | (rn << 5) | rt

def ldp_x_post(rt, rt2, rn, imm):
    assert imm % 8 == 0 and -512 <= imm <= 504, (imm,)
    return 0xA8C00000 | (((imm // 8) & 0x7F) << 15) | (rt2 << 10) | (rn << 5) | rt

def blr_x(rn):
    return 0xD63F0000 | (rn << 5)

# ---------------------------------------------------------------- record appender
def _record_words(C, site, segment):
    """Words that append one 64-byte ring record and bump the per-site counter.

    Clobbers only x9,x10,x11 (scratch) and x16,x17 (IP0/IP1).  Never touches the
    argument registers x0..x4, the result register, or x30.
    """
    page = CELL_VA & ~0xFFF
    lo = CELL_VA & 0xFFF
    rpage = RING_VA & ~0xFFF
    rlo = RING_VA & 0xFFF
    count_off = 8 + site                       # count byte for site in [0..34]
    w = []
    w.append(adrp(C + 0x00, page, 16))         # x16 = &cell page
    w.append(add_x_imm(16, 16, lo))            # x16 = &cell
    w.append(adrp(C + 0x08, rpage, 17))        # x17 = ring page
    w.append(add_x_imm(17, 17, rlo))           # x17 = ring base
    w.append(ldr_x(9, 16, 0))                  # x9  = seq
    w.append(add_x_imm(10, 9, 1))              # x10 = seq+1
    w.append(str_x(10, 16, 0))                 # *seq = seq+1
    w.append(lsl_x_imm(10, 9, 64 - 7))         # x10 = seq << 57
    w.append(lsr_x_imm(10, 10, 64 - 7))        # x10 = seq & 127
    w.append(lsl_x_imm(10, 10, SLOT_SHIFT))    # x10 *= 64
    w.append(add_x_reg(10, 17, 10))            # x10 = ring + off
    w.append(str_x(9, 10, 0))                  # slot.seq = seq
    w.append(movz_w(11, site & 0xFFFF))        # w11 = site
    w.append(str_w(11, 10, 8))                 # slot.site
    w.append(movz_w(11, segment))              # w11 = segment
    w.append(str_w(11, 10, 12))                # slot.segment
    w.append(str_x(0, 10, 16))                 # slot.x0
    w.append(str_x(1, 10, 24))                 # slot.x1
    w.append(str_x(2, 10, 32))                 # slot.x2
    w.append(str_x(3, 10, 40))                 # slot.x3
    w.append(str_x(4, 10, 48))                 # slot.x4
    w.append(str_x(30, 10, 56))                # slot.caller (x30)
    w.append(ldrb_w(11, 16, count_off))        # w11 = count[site]
    w.append(add_w_imm(11, 11, 1))             # w11 += 1
    w.append(strb_w(11, 16, count_off))        # count[site]++
    return w

# ---------------------------------------------------------------- cave builders
def gen_cave(C, orig_instr2, site, segment, entry_va):
    """Standard replay-first cave: replay displaced instr, record, b entry+8."""
    w = [orig_instr2]                          # C+0x00  replay displaced instr
    rec = _record_words(C + 0x04, site, segment)
    w += rec
    w.append(b(C + 4 * len(w), entry_va + 8))  # b entry+8
    assert len(w) <= CAVE_STRIDE // 4, (len(w), site)
    return w

def gen_cave_cbz(C, site, segment, entry_va, cbz_target):
    """kAreaDamageEligible special cave.

    The displaced 2nd instruction is a PC-relative `cbz x8, body` (eligibility leaf).
    We CANNOT replay it raw at the cave.  So: record FIRST (captures every entry, both
    outcomes), then re-issue the identical test with a cave-relative target that
    trampolines to the original body; otherwise fall through to entry+8 (the
    authoritative negative result `mov w0,#0; ret`).  x8 is untouched by the record.
    """
    w = _record_words(C, site, segment)        # record first (x8 preserved)
    n = len(w)
    # cbz x8, <trampoline = the last word>
    tramp = C + 4 * (n + 2)                    # n: cbz, n+1: b entry+8, n+2: b cbz_target
    w.append(cbz_x(8, C + 4 * n, tramp))       # cbz x8, tramp
    w.append(b(C + 4 * (n + 1), entry_va + 8)) # not eligible -> entry+8
    w.append(b(C + 4 * (n + 2), cbz_target))   # eligible -> original body
    assert len(w) <= CAVE_STRIDE // 4, (len(w), site)
    return w

def gen_body_call_cave(C, entry_va, slot_va):
    """CU-000534 pre-snapshot trampoline (14 words, cave 35).

    Cave 27's terminal branch is retargeted here.  The live entry args are
    still in x0..x4; save them (plus x8, which the recorder promises to
    preserve, and x30), load the probe-owned function pointer from the
    reserved writable slot, call it, restore, and continue at entry+8.  A
    zero slot skips the call (fail-closed) and still continues at entry+8.
    """
    w = [
        stp_x_pre(0, 1, 31, -64),              # C+0x00
        stp_x(2, 3, 31, 16),                   # C+0x04
        str_x(4, 31, 32),                      # C+0x08
        stp_x(8, 30, 31, 40),                  # C+0x0c
        adrp(C + 16, slot_va & ~0xFFF, 16),    # C+0x10
        add_x_imm(16, 16, slot_va & 0xFFF),    # C+0x14
        ldr_x(16, 16, 0),                      # C+0x18
        cbz_x(16, C + 28, C + 36),             # C+0x1c  zero -> skip
        blr_x(16),                             # C+0x20
        ldp_x(8, 30, 31, 40),                  # C+0x24
        ldr_x(4, 31, 32),                      # C+0x28
        ldp_x(2, 3, 31, 16),                   # C+0x2c
        ldp_x_post(0, 1, 31, 64),              # C+0x30
        b(C + 52, entry_va + 8),               # C+0x34
    ]
    assert len(w) == BODY_CALL_WORDS, len(w)
    return w

CBZ_SITE = "kAreaDamageEligible"

# --- (D) CU-000534 special-movement body-call trampoline --------------------
# T3-free cave 35 (0x101367180) is allocated to the pre-snapshot adapter.
# Cave 27's terminal branch is retargeted from entry+8 to cave 35; cave 35
# saves the live entry args, calls the dylib adapter through an 8-byte
# __DATA zero-fill slot, then continues at entry+8.  The slot is written by
# the probe at install time; there is no runtime __TEXT write, mprotect,
# RWX mapping or JIT.
BODY_CALL_SITE = "kExecute"
BODY_CALL_SITE_INDEX = 27
BODY_CALL_CAVE_INDEX = 35
BODY_CAVE_VA = CAVE_BASE_VA + BODY_CALL_CAVE_INDEX * CAVE_STRIDE
BODY_SLOT_VA = 0x101609AB0             # __J_W: after PA's BattlePage slot, before RING
BODY_CALL_WORDS = 14

# --- (E) T1+T2 block: per-row body-call caves 36..50 ------------------------
# One 19-word entry-frame trampoline per T1 hook row.  The row's existing
# recorder cave (SITES[n]) keeps its record and its terminal branch is
# retargeted here; this cave saves x0..x8,x30, loads the row adapter from the
# writable telemetry slot table, calls it, restores and continues at entry+8.
# A zero slot skips the call (fail-closed).  (name, site_index, body_cave_index)
BODY_CALL_ROWS = [
    ("kActionDispatch", 13, 36),
    ("kAttackExecute", 14, 37),
    ("kTargetSet", 8, 38),
    ("kBuffAdded", 9, 39),
    ("kMovementScale", 10, 40),
    ("kEffectiveMovementSpeed", 15, 41),
    ("kMovementDelta", 12, 42),
    ("kDaggerInit", 31, 43),
    ("kDaggerTick", 32, 44),
    ("kChefInit", 33, 45),
    ("kChefTick", 34, 46),
    ("kBuffRemove", 16, 47),
    ("kGoldenKnightHop", 28, 48),
    ("kWarpPositionCommit", 29, 49),
    ("kStateSetter", 30, 50),
]
BODY_CALL_ROW_BY_NAME = {name: (index, cave) for name, index, cave in BODY_CALL_ROWS}

# --- (F) B04 exact pre/post call carrier (2026-11-14) --------------------
# B04 exclusive space, owner-verified pristine zero on the pinned IPA:
#   cave  __TEXT 0x101368E80..0x10136A000
#   slots __J_W  0x101609B80..0x101609D80
#   (0x101609B70/B78 stay owned by CU-000396/397 Dagger install)
# The T1 body cave already saves x0..x8/x30 and calls the row adapter.
# For the rows below the B04 install replaces that adapter with an exact
# pre adapter and links the function return (x30) to a B04 post cave.  The
# post cave calls the generic post adapter and then returns to the original
# caller.  This reproduces the Android hook order exactly: pre context ->
# original body (displaced instruction replayed) -> post context.  No
# runtime __TEXT write, mprotect, RWX mapping or JIT is used.
B04_CAVE_VA = 0x101368E80
B04_CAVE_BYTES = 0x1180
B04_SLOT_VA = 0x101609B80
B04_SLOT_BYTES = 0x200
B04_CAVE_STAMP_VA = B04_CAVE_VA + B04_CAVE_BYTES - 0x80
B04_CAVE_MAGIC = b"CRB04CAR"
B04_POST_STRIDE = 0x80
B04_PRE_STRIDE = 0x100

# Rows whose existing T1 body-call cave is linked to a B04 post cave.
# (name, site_index, body_cave_index, t1_row, post_cave_slot_index)
B04_WRAP_ROWS = [
    ("kActionDispatch", 13, 36, 0, 0),
    ("kAttackExecute", 14, 37, 1, 1),
    ("kTargetSet", 8, 38, 2, 2),
    ("kBuffAdded", 9, 39, 3, 3),
    ("kMovementScale", 10, 40, 4, 4),
    ("kEffectiveMovementSpeed", 15, 41, 5, 5),
    ("kMovementDelta", 12, 42, 6, 6),
    ("kBuffRemove", 16, 47, 11, 7),
    ("kGoldenKnightHop", 28, 48, 12, 8),
    ("kWarpPositionCommit", 29, 49, 13, 9),
    ("kStateSetter", 30, 50, 14, 10),
]
# Attack scale has a recorder cave (SITES[11]) but no T1 body row.  B04
# retargets that recorder tail to its own pre cave.
B04_ATTACK_SCALE_NAME = "kAttackScale"
B04_ATTACK_SCALE_SITE_INDEX = 11
B04_PRE_ATTACK_SCALE_VA = B04_CAVE_VA + 0x700
B04_PRE_ACTION_WAIT_VA = B04_CAVE_VA + 0x800
B04_POST_BASE_VA = B04_CAVE_VA
B04_POST_COUNT = 14
B04_SPECIAL_POST_INDEX = 12
B04_ACTION_WAIT_POST_INDEX = 13
B04_ACTION_WAIT_NAME = "kActionWaitUpdate"
B04_ACTION_WAIT_SITE_INDEX = 25

def b04_post_cave_va(index):
    return B04_POST_BASE_VA + index * B04_POST_STRIDE

def b04_post_slot_va(index):
    return B04_SLOT_VA + index * 8

def b04_last_lr_slot_va(index):
    return B04_SLOT_VA + 0x80 + index * 8

B04_ATTACK_SCALE_PRE_SLOT_VA = B04_SLOT_VA + 0x100
B04_SPECIAL_PRE_SLOT_VA = B04_SLOT_VA + 0x108
B04_ACTION_WAIT_PRE_SLOT_VA = B04_SLOT_VA + 0x110

# __J_W zero padding between the CELL (0x1016099f0..0x101609a30) and the
# RING (0x10160a000).  Writable (__J_W initprot=rw), unused, zero in the
# pristine/p7/retained images.  One 8-byte adapter pointer per T1 row.
BODY_SLOT_TABLE_VA = 0x101609a30
BODY_SLOT_STRIDE = 0x08
BODY_CALL_WORDS_EXT = 19

def gen_body_call_cave_ext(C, entry_va, slot_va):
    """Per-row entry-frame trampoline (19 words)."""
    w = [
        stp_x_pre(0, 1, 31, -96),              # C+0x00
        stp_x(2, 3, 31, 16),                   # C+0x04
        str_x(4, 31, 32),                      # C+0x08
        stp_x(5, 6, 31, 40),                   # C+0x0c
        stp_x(7, 8, 31, 56),                   # C+0x10
        str_x(30, 31, 72),                     # C+0x14
        0xAA1E03E5,                            # C+0x18  mov x5, x30 (6th arg)
        adrp(C + 28, slot_va & ~0xFFF, 16),     # C+0x1c
        add_x_imm(16, 16, slot_va & 0xFFF),    # C+0x20
        ldr_x(16, 16, 0),                      # C+0x24
        cbz_x(16, C + 40, C + 48),             # C+0x28  zero -> skip
        blr_x(16),                             # C+0x2c
        ldp_x(7, 8, 31, 56),                   # C+0x30
        ldr_x(30, 31, 72),                     # C+0x34
        ldp_x(5, 6, 31, 40),                   # C+0x38
        ldr_x(4, 31, 32),                      # C+0x3c
        ldp_x(2, 3, 31, 16),                   # C+0x40
        ldp_x_post(0, 1, 31, 96),              # C+0x44
        b(C + 72, entry_va + 8),               # C+0x48
    ]
    assert len(w) == BODY_CALL_WORDS_EXT, len(w)
    return w

def gen_b04_body_call_cave(C, entry_va, slot_va, post_cave_va, post_slot_va):
    """B04 wrapped entry trampoline: pre adapter + x30 post link (30 words).

    The adapter returns 1 when it pushed a one-shot prestate.  The cave stores
    that status in its own frame, restores every argument, and only rewrites
    x30 to the post cave when BOTH the post slot and the status are non-zero.
    An over-deep call therefore leaves the original x30 intact and continues at
    entry+8, which is stock: its return never reaches a post cave and cannot pop
    another call's slot.
    """
    stock = C + 29 * 4
    w = [
        adrp(C + 0, slot_va & ~0xFFF, 16),      # C+0x00
        add_x_imm(16, 16, slot_va & 0xFFF),     # C+0x04
        ldr_x(16, 16, 0),                       # C+0x08  pre adapter
        cbz_x(16, C + 12, stock),               # C+0x0c  uninstalled -> stock
        stp_x_pre(0, 1, 31, -96),               # C+0x10
        stp_x(2, 3, 31, 16),                    # C+0x14
        str_x(4, 31, 32),                       # C+0x18
        stp_x(5, 6, 31, 40),                    # C+0x1c
        stp_x(7, 8, 31, 56),                    # C+0x20
        str_x(30, 31, 72),                      # C+0x24
        adrp(C + 40, post_slot_va & ~0xFFF, 17),# C+0x28
        add_x_imm(17, 17, post_slot_va & 0xFFF),# C+0x2c
        ldr_x(17, 17, 0),                       # C+0x30  post adapter
        str_x(17, 31, 80),                      # C+0x34
        0xAA1E03E5,                             # C+0x38  mov x5, x30
        blr_x(16),                              # C+0x3c  x0 = pushed?
        str_x(0, 31, 88),                       # C+0x40  status
        ldp_x(7, 8, 31, 56),                    # C+0x44
        ldr_x(30, 31, 72),                      # C+0x48
        ldp_x(5, 6, 31, 40),                    # C+0x4c
        ldr_x(4, 31, 32),                       # C+0x50
        ldp_x(2, 3, 31, 16),                    # C+0x54
        ldr_x(17, 31, 80),                      # C+0x58  post adapter
        ldr_x(9, 31, 88),                       # C+0x5c  pushed status
        ldp_x_post(0, 1, 31, 96),               # C+0x60
        cbz_x(17, C + 25 * 4, stock),           # C+0x64  no post -> stock
        cbz_x(9, C + 26 * 4, stock),            # C+0x68  no push -> stock
        adrp(C + 27 * 4, post_cave_va & ~0xFFF, 30),# C+0x6c
        add_x_imm(30, 30, post_cave_va & 0xFFF),# C+0x70
        b(C + 29 * 4, entry_va + 8),            # C+0x74  stock continuation
    ]
    assert len(w) == 30, len(w)
    assert len(w) * 4 <= B04_POST_STRIDE
    return w

def fmov_x_d(rd, rn):
    return 0x9E660000 | (rn << 5) | rd

def mov_x_reg(rd, rm):
    return 0xAA0003E0 | (rm << 16) | rd

def movz_x(rd, imm16):
    return 0xD2800000 | ((imm16 & 0xFFFF) << 5) | rd

def str_d(rt, rn, off):
    assert off % 8 == 0 and off // 8 < 0x1000
    return 0xFD000000 | ((off // 8) << 10) | (rn << 5) | rt

def ldr_d(rt, rn, off):
    assert off % 8 == 0 and off // 8 < 0x1000
    return 0xFD400000 | ((off // 8) << 10) | (rn << 5) | rt

def sub_sp_imm(imm):
    assert 0 < imm < 0x1000 and imm % 16 == 0
    return 0xD10003FF | (imm << 10)

def add_sp_imm(imm):
    assert 0 < imm < 0x1000 and imm % 16 == 0
    return 0x910003FF | (imm << 10)

def br_x(rn):
    return 0xD61F0000 | (rn << 5)

def gen_b04_post_cave(C, row, post_slot_va, last_lr_slot_va):
    """Return-site cave: post adapter -> original caller (20 words)."""
    w = [
        sub_sp_imm(0x20),                       # C+0x00
        str_x(0, 31, 0),                        # C+0x04  result x0
        str_d(0, 31, 8),                        # C+0x08  result d0
        mov_x_reg(1, 0),                        # C+0x0c  x1 = result
        fmov_x_d(2, 0),                         # C+0x10  x2 = vector bits
        movz_x(0, row),                         # C+0x14  x0 = row
        adrp(C + 24, post_slot_va & ~0xFFF, 16),# C+0x18
        add_x_imm(16, 16, post_slot_va & 0xFFF),# C+0x1c
        ldr_x(16, 16, 0),                       # C+0x20
        cbz_x(16, C + 36, C + 56),              # C+0x24  zero -> last-lr
        blr_x(16),                              # C+0x28
        ldr_d(0, 31, 8),                        # C+0x2c
        add_sp_imm(0x20),                       # C+0x30
        br_x(1),                                # C+0x34  return to original caller
        adrp(C + 56, last_lr_slot_va & ~0xFFF, 16),# C+0x38
        add_x_imm(16, 16, last_lr_slot_va & 0xFFF),# C+0x3c
        ldr_x(16, 16, 0),                       # C+0x40
        ldr_d(0, 31, 8),                        # C+0x44
        add_sp_imm(0x20),                       # C+0x48
        br_x(16),                               # C+0x4c
    ]
    assert len(w) == 20, len(w)
    assert len(w) * 4 <= B04_POST_STRIDE
    return w

def fnv1a32(data):
    value = 0x811C9DC5
    for byte in data:
        value ^= byte
        value = (value * 0x01000193) & 0xFFFFFFFF
    return value


# ---------------------------------------------------------------- main
def main():
    path, logpath = sys.argv[1], sys.argv[2]
    d = bytearray(open(path, "rb").read())
    log = []

    special_slot_off = va_to_file_offset(d, BODY_SLOT_VA, "special body slot",
                                        size=8, writable=True, outside_sections=True)
    assert not any(d[special_slot_off:special_slot_off + 8]), "special body slot is not zero"

    # sanity: emit surfaces must be zero padding.  CELL and RING live in __J_W,
    # whose fileoff is not VA-B; use the segment mapping or the slice is empty
    # on the 0x15c1cf0 p7 image and the assertion is vacuous.
    cell_off = va_to_file_offset(d, CELL_VA, "emit cell")
    cell_end = va_to_file_offset(d, CELL_VA + CELL_BYTES - 1, "emit cell end") + 1
    assert cell_end - cell_off == CELL_BYTES, "emit cell crosses a segment boundary"
    assert all(b == 0 for b in d[cell_off:cell_end]), "emit cell is not zero"
    ring_off = va_to_file_offset(d, RING_VA, "ring region")
    ring_end = va_to_file_offset(d, RING_VA + RING_BYTES - 1, "ring region end") + 1
    assert ring_end - ring_off == RING_BYTES, "ring region crosses a segment boundary"
    assert all(b == 0 for b in d[ring_off:ring_end]), "ring region is not zero"
    body_cave_off = BODY_CAVE_VA - B
    assert all(b == 0 for b in d[body_cave_off:body_cave_off + CAVE_STRIDE]), "body cave 35 is not zero"

    # B04 exclusive space: __TEXT cave and __J_W slots must be pristine
    # zero, file-backed and outside every section.  The slot segment must be
    # writable; the probe re-checks it at install.
    b04_cave_off = va_to_file_offset(d, B04_CAVE_VA, "B04 cave", size=B04_CAVE_BYTES)
    b04_slot_off = va_to_file_offset(d, B04_SLOT_VA, "B04 slots", size=B04_SLOT_BYTES,
                                    writable=True, outside_sections=True)
    assert not any(d[b04_cave_off:b04_cave_off + B04_CAVE_BYTES]), "B04 cave is not zero"
    assert not any(d[b04_slot_off:b04_slot_off + B04_SLOT_BYTES]), "B04 slots are not zero"
    slot_table_bytes = BODY_SLOT_STRIDE * len(BODY_CALL_ROWS)
    slot_table_off = va_to_file_offset(d, BODY_SLOT_TABLE_VA, "telemetry slot table")
    slot_table_end = va_to_file_offset(
        d, BODY_SLOT_TABLE_VA + slot_table_bytes - 1, "telemetry slot table end") + 1
    assert slot_table_end - slot_table_off == slot_table_bytes, (
        f"slot table spans {slot_table_end - slot_table_off:#x} bytes, want {slot_table_bytes:#x}")
    assert slot_table_end <= len(d), "slot table ends past EOF"
    assert all(b == 0 for b in d[slot_table_off:slot_table_end]), \
        "telemetry body slot table is not zero"

    for name, va, expected in FLOW_PRESERVED:
        off = va_to_file_offset(d, va, name)
        assert d[off:off + 4].hex().upper() == expected, f"{name}: preserved entry mismatch"
    # (A) declared flow gates: men2 side-effect NOP, remaining legacy RETs.
    for name, va, exp in FLOW_GATES:
        off = va - B
        cur = d[off:off + 4].hex().upper()
        assert cur == exp, f"{name}: pre-byte {cur} != {exp}"
        patched = flow_gate_patch(va)
        d[off:off + 4] = bytes.fromhex(patched)
        log.append(f"FLOW\t{name}\tVA={va:#x}\toff={off:#x}\tpre={exp}\tpatch={patched}")

    # (B)+(C) caves + entry+4 stubs
    for name, va, exp16, idx, seg in SITES:
        off = va - B
        n = len(exp16) // 2
        cur = d[off:off + n].hex()
        assert cur == exp16, f"{name}: entry {n}B {cur} != {exp16}"
        orig2 = struct.unpack_from("<I", d, off + 4)[0]       # displaced 2nd instr
        C = CAVE_BASE_VA + idx * CAVE_STRIDE
        cave_off = C - B
        assert all(b == 0 for b in d[cave_off:cave_off + CAVE_STRIDE]), f"{name}: cave not zero"
        if name == CBZ_SITE:
            # decode the original cbz target: cbz x8 at entry+4
            assert (orig2 & 0xFF000000) == 0xB4000000, f"{name}: displaced instr not CBZ: {orig2:08x}"
            imm19 = (orig2 >> 5) & 0x7FFFF
            imm19 = (imm19 ^ (1 << 18)) - (1 << 18)
            cbz_target = (va + 4) + (imm19 << 2)
            assert cbz_target == va + 0x10, f"{name}: cbz target {cbz_target:#x} != entry+0x10"
            words = gen_cave_cbz(C, idx, seg, va, cbz_target)
        else:
            words = gen_cave(C, orig2, idx, seg, va)
        if name == BODY_CALL_SITE:
            assert idx == BODY_CALL_SITE_INDEX, (name, idx)
            # Chain the recorder cave into the B04 pre/post trampoline.
            words[-1] = b(C + 4 * (len(words) - 1), BODY_CAVE_VA)
        elif name == B04_ATTACK_SCALE_NAME:
            assert idx == B04_ATTACK_SCALE_SITE_INDEX, (name, idx)
            # B04: the attack-scale recorder has no T1 body row.  Its tail
            # enters the B04 pre cave, which links the return to the B04
            # post cave.
            words[-1] = b(C + 4 * (len(words) - 1), B04_PRE_ATTACK_SCALE_VA)
        elif name == B04_ACTION_WAIT_NAME:
            assert idx == B04_ACTION_WAIT_SITE_INDEX, (name, idx)
            # Android's ActionWait update bracket is a real native call; its
            # recorder tail enters the B04 ActionWait pre/post carrier.
            words[-1] = b(C + 4 * (len(words) - 1), B04_PRE_ACTION_WAIT_VA)
        elif name in BODY_CALL_ROW_BY_NAME:
            row_index, row_cave = BODY_CALL_ROW_BY_NAME[name]
            assert row_index == idx, (name, idx, row_index)
            row_cave_va = CAVE_BASE_VA + row_cave * CAVE_STRIDE
            words[-1] = b(C + 4 * (len(words) - 1), row_cave_va)
        for k, wd in enumerate(words):
            struct.pack_into("<I", d, cave_off + 4 * k, wd)
        stub = b(va + 4, C)                                   # entry+4 -> b cave
        struct.pack_into("<I", d, off + 4, stub)
        log.append(
            f"EVENT\t{name}\tentryVA={va:#x}\toff={off:#x}\tentryN={n}\tentry={exp16}\t"
            f"site={idx}\tseg={seg}\tcaveVA={C:#x}\tcaveOff={cave_off:#x}\t"
            f"orig2={orig2:08x}\tstub@entry+4={stub:08x}\twords={len(words)}")

    body_entry_va = next(va for nme, va, _exp, idx, _seg in SITES if nme == BODY_CALL_SITE)
    body_words = gen_b04_body_call_cave(BODY_CAVE_VA, body_entry_va, B04_SPECIAL_PRE_SLOT_VA,
                                        b04_post_cave_va(B04_SPECIAL_POST_INDEX),
                                        b04_post_slot_va(B04_SPECIAL_POST_INDEX))
    for k, wd in enumerate(body_words):
        struct.pack_into("<I", d, body_cave_off + 4 * k, wd)
    log.append(
        f"BODYCAVE\t{BODY_CALL_SITE}\tentryVA={body_entry_va:#x}\t"
        f"caveVA={BODY_CAVE_VA:#x}\tcaveOff={body_cave_off:#x}\tslotVA={B04_SPECIAL_PRE_SLOT_VA:#x}\t"
        f"postCaveVA={b04_post_cave_va(B04_SPECIAL_POST_INDEX):#x}\twords={len(body_words)}")

    # (E) T1+T2 per-row entry-frame caves 36..50.
    for row_index, (name, site_index, cave_index) in enumerate(BODY_CALL_ROWS):
        entry_va = next(va for nme, va, _exp, idx, _seg in SITES
                        if nme == name and idx == site_index)
        cave_va = CAVE_BASE_VA + cave_index * CAVE_STRIDE
        cave_off = cave_va - B
        assert all(b == 0 for b in d[cave_off:cave_off + CAVE_STRIDE]), \
            f"body cave {cave_index} is not zero"
        slot_va = BODY_SLOT_TABLE_VA + row_index * BODY_SLOT_STRIDE
        wrap = next((r for r in B04_WRAP_ROWS if r[0] == name), None)
        if wrap is not None:
            post_index = wrap[4]
            words = gen_b04_body_call_cave(cave_va, entry_va, slot_va,
                                           b04_post_cave_va(post_index), b04_post_slot_va(post_index))
        else:
            words = gen_body_call_cave_ext(cave_va, entry_va, slot_va)
        for k, wd in enumerate(words):
            struct.pack_into("<I", d, cave_off + 4 * k, wd)
        log.append(
            f"BODYCAVE\t{name}\tentryVA={entry_va:#x}\t"
            f"caveVA={cave_va:#x}\tcaveOff={cave_off:#x}\tslotVA={slot_va:#x}\t"
            f"words={len(words)}")

    # (F) B04 post caves, attack-scale pre cave and stamp.
    for row_index in range(B04_POST_COUNT):
        post_va = b04_post_cave_va(row_index)
        post_off = post_va - B
        assert all(b == 0 for b in d[post_off:post_off + B04_POST_STRIDE]), \
            f"B04 post cave {row_index} is not zero"
        post_words = gen_b04_post_cave(post_va, row_index, b04_post_slot_va(row_index),
                                       b04_last_lr_slot_va(row_index))
        for k, wd in enumerate(post_words):
            struct.pack_into("<I", d, post_off + 4 * k, wd)
        log.append(f"B04POST\t{row_index}\tVA={post_va:#x}\twords={len(post_words)}")

    attack_pre_off = B04_PRE_ATTACK_SCALE_VA - B
    assert all(b == 0 for b in d[attack_pre_off:attack_pre_off + B04_PRE_STRIDE]), \
        "B04 attack-scale pre cave is not zero"
    attack_entry_va = next(va for nme, va, _exp, idx, _seg in SITES
                           if nme == B04_ATTACK_SCALE_NAME and idx == B04_ATTACK_SCALE_SITE_INDEX)
    attack_pre_words = gen_b04_body_call_cave(
        B04_PRE_ATTACK_SCALE_VA, attack_entry_va, B04_ATTACK_SCALE_PRE_SLOT_VA,
        b04_post_cave_va(B04_SPECIAL_POST_INDEX - 1), b04_post_slot_va(B04_SPECIAL_POST_INDEX - 1))
    for k, wd in enumerate(attack_pre_words):
        struct.pack_into("<I", d, attack_pre_off + 4 * k, wd)
    log.append(f"B04PRE\t{B04_ATTACK_SCALE_NAME}\tVA={B04_PRE_ATTACK_SCALE_VA:#x}\t"
               f"slotVA={B04_ATTACK_SCALE_PRE_SLOT_VA:#x}\twords={len(attack_pre_words)}")

    action_wait_pre_off = B04_PRE_ACTION_WAIT_VA - B
    assert all(b == 0 for b in d[action_wait_pre_off:action_wait_pre_off + B04_PRE_STRIDE]), \
        "B04 ActionWait pre cave is not zero"
    action_wait_entry_va = next(va for nme, va, _exp, idx, _seg in SITES
                                if nme == B04_ACTION_WAIT_NAME and idx == B04_ACTION_WAIT_SITE_INDEX)
    action_wait_words = gen_b04_body_call_cave(
        B04_PRE_ACTION_WAIT_VA, action_wait_entry_va, B04_ACTION_WAIT_PRE_SLOT_VA,
        b04_post_cave_va(B04_ACTION_WAIT_POST_INDEX), b04_post_slot_va(B04_ACTION_WAIT_POST_INDEX))
    for k, wd in enumerate(action_wait_words):
        struct.pack_into("<I", d, action_wait_pre_off + 4 * k, wd)
    log.append(f"B04PRE\t{B04_ACTION_WAIT_NAME}\tVA={B04_PRE_ACTION_WAIT_VA:#x}\t"
               f"slotVA={B04_ACTION_WAIT_PRE_SLOT_VA:#x}\twords={len(action_wait_words)}")

    stamp_off = B04_CAVE_STAMP_VA - B
    assert all(b == 0 for b in d[stamp_off:stamp_off + 0x80]), "B04 stamp area is not zero"
    d[stamp_off:stamp_off + 8] = B04_CAVE_MAGIC
    struct.pack_into("<I", d, stamp_off + 8, B04_POST_COUNT)
    struct.pack_into("<I", d, stamp_off + 12,
                     fnv1a32(bytes(d[b04_cave_off:stamp_off])))
    log.append(f"B04STAMP\tVA={B04_CAVE_STAMP_VA:#x}\tmagic={B04_CAVE_MAGIC.decode()}")
    open(path, "wb").write(d)
    open(logpath, "w").write("\n".join(log) + "\n")
    print("\n".join(log))

if __name__ == "__main__":
    main()
