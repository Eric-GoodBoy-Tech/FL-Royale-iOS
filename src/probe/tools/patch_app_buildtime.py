#!/usr/bin/env python3
"""patch_app_buildtime.py -- install the cold-scene authority and offline-error
setter code points into a COPY of the app Mach-O at BUILD time.

Why build time: the iOS device kernel refuses runtime __TEXT writes (no
mprotect/vm_protect/RWX/JIT).  The probe therefore never patches code on iOS;
it only publishes function pointers into the writable __DATA slot sections
that this tool reserves (__crprobe_slots for the authority/setter pair and
__crprobe_local for the S-D local-engine dispatcher).

What this tool edits (all offsets are static evidence of the pinned app):

  1. __DATA load command (LC_SEGMENT_64)
       nsects      16 -> 18
       cmdsize     72+80*16 -> 72+80*18      (+160 bytes)
       header.sizeofcmds  increases by 160 (still far below the 0x4000 __text
       file offset; no other byte of the header/section table moves)
     New section at the end of __DATA's zero-fill tail (the 24 unused bytes
     after __common, before the segment end):
       segment  __DATA, sectname __crprobe_slots
       addr     0x101603FE8, size 24, offset 0, align 3, flags 0x1 (S_ZEROFILL)
       slots    [0] 0x101603FE8  authority function pointer (8 bytes)
                [1] 0x101603FF0  offline-error setter function pointer (8)
                [2] 0x101603FF8  cold-home update function pointer (8)
     Second new section in the __bss/__common alignment gap:
       __DATA, __crprobe_local, addr 0x1015BF260, size 8, S_ZEROFILL
       [0] 0x1015BF260  local-engine dispatcher function pointer (8)

  2. __TEXT code cave in the alignment padding after __oslogstring
     (0x101368000 + 0xCE .. 0x10136C000, 4-byte aligned at 0x1013680D0):
       +0x00 authority admission trampoline (11 instructions, 44 bytes)
       +0x30 offline-error setter trampoline (10 instructions, 40 bytes)
       +0x60 stamp: "CRPATCH1", u32 schema, u32 FNV-1a-32 of bytes [0,0x60)
     Every byte of that range is verified to be 0x00 in the input and to lie
     outside every declared section.

  3. Entry patches (4-byte PC-relative `b`, both in range of the cave):
       0x712968 -> 0x13680D0   (stock local-authority predicate)
       0x18294  -> 0x1368100   (GameApp pending-event setter)
     Only 4 bytes per site change; the rest of each stock prologue (which the
     cave replays before continuing) stays byte-identical on disk.

Trampoline semantics (fail-closed, never silently disabling):

  authority:
      adrp x16, slot@PAGE ; add x16,x16,#slot@PAGEOFF ; ldr x17,[x16]
      cbz x17, stock        ; br x17        <- probe function if armed
    stock:
      ldr x8,[x0,#0xa8]     ; the original first instruction
      cbz  x8, 0x71299c     ; original branch, retargeted by a local thunk
      ldr  w9,[x8,#0x18] ; cmp w9,#3
      b 0x712978            ; original continuation
    0x71299c: b 0x71299c     ; original zero path (long branch thunk)

  setter:
      adrp x16, slot@PAGE ; add x16,x16,#slot@PAGEOFF ; ldr x17,[x16]
      cbz x17, stock        ; br x17
    stock:
      sub sp,sp,#0xd0 ; stp x24,x23,[sp,#0x90]
      stp x22,x21,[sp,#0xa0] ; stp x20,x19,[sp,#0xb0]
      b 0x182a4             ; original continuation

  A null slot therefore executes the stock body, i.e. the code point is simply
  not armed -- never a fabricated local authority and never a dropped setter.

Outputs:
  * the patched .app copy (optionally ad-hoc re-signed, --sign)
  * --emit-header   generated C++ constants consumed by the probe
  * --emit-manifest JSON with every edit, byte range and sha256

  4. S-D local-engine carrier (__crprobe_local slot + second __TEXT cave)
     The 10 Android local_home_navigation.inc / local_ai_deck_button.inc
     entries that have a located iOS twin get one 4-byte `b` each, at
     0x101368160 + 0x100*index, replaying the displaced first stock word and
     continuing at site+4. A zero slot runs the stock word and continuation;
     a non-zero slot calls crprobe_local_engine_dispatch(site, x0, x1, x2,
     context). The stamp at +0xA00 is "CRLOCAL1", schema 1 and the FNV-1a-32
     of bytes [0,0xA00). There is NO stock-replay trampoline: the Android AI
     deck body replaces the availability gate at 0xc6e9f8 and never executes
     it, so kLocalTrampolineOffset is 0 by design.

Install path (single source of truth):
  The canonical build scripts (porting/scripts/build-app-sim.sh and
  build_nr_app_device.sh) invoke this tool with --in-place after the
  telemetry/ring3 and UC/BF byte edits and before signing.  0x18294 is
  therefore installed ONLY here (branch + cave + writable slot);
  patch_ring3.py no longer carries the former "men1" ret stub at that
  address.  No runtime __TEXT write, mprotect, RWX mapping or JIT is used.

The tool is fail-closed: every structural assumption is asserted against the
input binary before a single byte is written.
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
from dataclasses import dataclass
from pathlib import Path

# --------------------------------------------------------------------------
# Static anchors of the pinned app (all verified against the input below).
# --------------------------------------------------------------------------
IMAGE_BASE = 0x100000000

AUTHORITY_SITE = 0x712968          # file offset == vmaddr - IMAGE_BASE
AUTHORITY_CONTINUATION = 0x712978  # 5th stock instruction
AUTHORITY_ZERO_TARGET = 0x71299C   # stock CBZ taken target at site+4
AUTHORITY_PROLOGUE = bytes.fromhex("085440f9880100b4091940b93f0d0071")

SETTER_SITE = 0x18294
SETTER_CONTINUATION = 0x182A4      # 5th stock instruction
SETTER_PROLOGUE = bytes.fromhex("ff4303d1f85f09a9f6570aa9f44f0ba9")

# __DATA zero-fill tail: 0x101604000 - 0x18 .. 0x101604000
DATA_TAIL_START = 0x101603FE8
SLOT_SIZE = 24
SLOT_AUTHORITY = DATA_TAIL_START
SLOT_SETTER = DATA_TAIL_START + 8
SLOT_COLD_HOME = DATA_TAIL_START + 16
NEW_SECTION_NAME = "__crprobe_slots"

# __TEXT padding after __oslogstring (0x101368000 + 0xCE .. 0x10136C000)
CAVE_VMADDR = 0x1013680D0
CAVE_OFFSET = CAVE_VMADDR - IMAGE_BASE
CAVE_AUTHORITY_OFF = 0x00
CAVE_SETTER_OFF = 0x30
CAVE_STAMP_OFF = 0x60
CAVE_CODE_SIZE = 0x60
CAVE_SIZE = 0x80
CAVE_MAGIC = b"CRPATCH1"
PATCH_SCHEMA = 1

# S-D local-engine install: one writable dispatch slot + one __TEXT cave.
# The slot lives in the 0x30-byte alignment gap between __bss (ends
# 0x1015BF250) and __common (starts 0x1015BF280); it is not covered by any
# section and no symbol is defined there (xcrun nm -n, 2026-10-23).
LOCAL_SLOT_VMADDR = 0x1015BF260
LOCAL_SLOT_SIZE = 8
LOCAL_SECTION_NAME = "__crprobe_local"

# __TEXT padding after the existing CRPATCH1 cave (0x101368150) and before
# the 0x10136C000 page boundary. Ten 0x100-byte stubs + stamp.
LOCAL_CAVE_VMADDR = 0x101368160
LOCAL_CAVE_OFFSET = LOCAL_CAVE_VMADDR - IMAGE_BASE
LOCAL_STUB_SIZE = 0x100
# 10 stubs x 0x100, then the stamp. There is deliberately NO stock-replay
# trampoline: the Android AI-deck body replaces the availability gate and never
# executes it (local_ai_deck_button.inc:53-62).
LOCAL_TRAMPOLINE_OFF = 0  # no trampoline (kLocalTrampolineOffset == 0)
LOCAL_CAVE_STAMP_OFF = 0xA00
LOCAL_CAVE_CODE_SIZE = 0xA00
LOCAL_CAVE_SIZE = 0xA80
LOCAL_CAVE_MAGIC = b"CRLOCAL1"
LOCAL_PATCH_SCHEMA = 1

# Entry -> (site id, expected stock first word). The first word is read from
# the pinned input and asserted verbatim; the cave replays it before the
# stock continuation, so no stock instruction is lost. The site ids are the
# probe's LocalEngineSite order in probe_engine_hooks.h.
LOCAL_SITES = (
    ("ai_deck_refresh", 0x3FA0CC, 0xF940F808),
    ("ai_deck_click", 0x3FAC0C, 0xD10143FF),
    ("home_select", 0x1C7010, 0xD10103FF),
    ("home_position", 0x1C7624, 0xA9BE4FF4),
    ("header_click", 0x3AF268, 0xD101C3FF),
    ("arena_click", 0x2AD674, 0xD102C3FF),
    ("settings_click", 0x245450, 0xD10203FF),
    ("menu_click", 0x0FB95C, 0xD101C3FF),
    ("card_max", 0x554D1C, 0xF9405000),
    ("billing", 0x04303C, 0xA9BE4FF4),
)
# --------------------------------------------------------------------------
# B11-C01 Home / clan carriers (CU-000272/273/274/275/252/253).
#
# Android installs these bodies inline from local_home_navigation.inc:152-176
# (support defaults 0xfc64d4, support click 0xa54c6c, emote equip 0xbffff0,
# card info 0xa4b22c) and local_app_scene.inc:18-22 (clan text setter
# 0x88a1b8). The iOS twins are proven in docs/evidence/b11/home-entry-anchors.md
# and build/oc/B11/re2/verify.py (RESULT: ALL PASS). Each carrier is the same
# full-entry shape as CROWNER1: a 4-byte `b` at the site, a slot-loading stub
# that also forwards the original x30, a separate stock-replay trampoline and a
# magic/schema/FNV stamp. The adapter calls the trampoline when the original
# body forwards to stock; a zero slot branches straight to the trampoline.
#
# Allocation (leader decision in build/oc/B11/c01): five 0x80 caves at
# [0x101367C80,0x101367F00) (after B13's authorized range, before
# __oslogstring) and five 8-byte slots in the __DATA zero-fill gap:
#   0x1015BF250/0x1015BF258 -> [0x1015BF250,0x1015BF260)
#   0x1015BF268/0x1015BF270/0x1015BF278 -> [0x1015BF268,0x1015BF280)
# 0x1015BF260 remains the existing S-D __crprobe_local slot.
# --------------------------------------------------------------------------
HOME_CARRIER_BASE_VMADDR = 0x101367C80
HOME_STUB_OFF = 0x00
HOME_STOCK_TRAMPOLINE_OFF = 0x30
HOME_CAVE_STAMP_OFF = 0x40
HOME_CAVE_CODE_SIZE = 0x3C
HOME_CAVE_SIZE = 0x80
HOME_SECTIONS = (
    ("__crprobe_home", 0x1015BF250, 0x10),
    ("__crprobe_home2", 0x1015BF268, 0x18),
)


def home_carrier(name, prefix, site, displaced_word, continuation_word, slot, cave, magic):
    return {
        "name": name,
        "prefix": prefix,
        "site": site,
        "continuation": site + 4,
        "displaced_word": displaced_word,
        "continuation_word": continuation_word,
        "slot": slot,
        "slot_offset": slot - IMAGE_BASE,
        "cave_vmaddr": cave,
        "cave_offset": cave - IMAGE_BASE,
        "magic": magic,
        "stub_off": HOME_STUB_OFF,
        "trampoline_off": HOME_STOCK_TRAMPOLINE_OFF,
        "stamp_off": HOME_CAVE_STAMP_OFF,
        "code_size": HOME_CAVE_CODE_SIZE,
        "size": HOME_CAVE_SIZE,
    }


HOME_CARRIERS = (
    home_carrier("local_support_defaults", "LocalSupportDefaults", 0x696C14,
                 0xD101C3FF, 0xA9035FF8, 0x1015BF250, 0x101367C80, b"CRHOME01"),
    home_carrier("local_support_click", "LocalSupportClick", 0x25AA20,
                 0xD10203FF, 0xA9045FF8, 0x1015BF258, 0x101367D00, b"CRHOME02"),
    home_carrier("local_emote_equip_click", "LocalEmoteEquipClick", 0x3A6390,
                 0xA9BE4FF4, 0xA9017BFD, 0x1015BF268, 0x101367D80, b"CRHOME03"),
    home_carrier("local_card_info_refresh", "LocalCardInfoRefresh", 0x2523CC,
                 0xD10303FF, 0xA9066FFC, 0x1015BF270, 0x101367E00, b"CRHOME04"),
    home_carrier("local_clan_text_set", "LocalClanTextSet", 0xF5568,
                 0xA9BD57F6, 0xA9014FF4, 0x1015BF278, 0x101367E80, b"CRHOME05"),
)

# --------------------------------------------------------------------------
# EXTRA BattlePage click carrier (H-B, CU-000295 / CU-000208 / CU-000214).
#
# The BattlePage click function entry is 0x383848 (kMainBattlePageClickOffset).
# The carrier writes a 4-byte `b` at entry+4, so entry+0 (`sub sp, sp, #0x50`)
# still runs; the cave replays the displaced instruction at entry+4 and
# continues at entry+8.  This is the T3 `entry+4` shape, not a full-entry
# inline hook (runtime __TEXT writes are forbidden on iOS).
#
# Cave 51 is a T3-free cave in the same __TEXT tail as telemetry-3
# (0x101366000 + 51 * 0x80).  Slot 0x101609AA8 is the next 8-byte zero
# slot after the 15 T1/T2 body slots (0x101609A30..0x101609AA8) in the
# writable __J_W tail.  Neither is referenced by patch_ring3.py.
# --------------------------------------------------------------------------
BATTLE_SITE = 0x383848
BATTLE_STUB_SITE = BATTLE_SITE + 4
BATTLE_CONTINUATION = BATTLE_SITE + 8
BATTLE_PROLOGUE = bytes.fromhex("ff4301d1f85f01a9f65702a9f44f03a9")
BATTLE_DISPLACED_WORD = 0xA9015FF8  # stp x24, x23, [sp, #0x10]

BATTLE_CAVE_VMADDR = 0x101367980   # cave 51 = 0x101366000 + 51 * 0x80
BATTLE_CAVE_OFFSET = BATTLE_CAVE_VMADDR - IMAGE_BASE
# The stamp is written at an EXPLICIT offset (0x70).  It is deliberately NOT
# derived from BATTLE_CAVE_CODE_SIZE: the runtime must read the same absolute
# offset the patcher wrote, otherwise a cave whose code grows silently makes
# publish_buildtime_carrier() read padding and fail with
# `battle-cave-magic-mismatch` (the H-B B1 defect).
BATTLE_CAVE_CODE_SIZE = 0x44  # 17 words: test w0 right after the adapter blr
BATTLE_CAVE_SIZE = 0x80
BATTLE_CAVE_STAMP_OFF = 0x70
BATTLE_CAVE_MAGIC = b"CRPBATL1"
BATTLE_SLOT = 0x101609AA8

# --------------------------------------------------------------------------
# Cold-home update carrier (C03-B: CU-000259/261-265/267/268).
#
# iOS twin of the Android cold_home_scene.inc:36-44 inline hook target
# libg+0xbbda68.  Evidence (route_batches/C03/B/attest_cold_home_site.py):
#   * 0x36EBC8 is slot 317 of a 335-entry vtable whose run is byte-for-byte
#     the same shape as the Android 0xBBDA68 vtable (0x185F6F8, 335 slots,
#     same index);
#   * its body replays the Android body: the scene timer accumulate, the
#     manager/scene-stack getters, vtable +0x268/+0x250/+0x1a0 calls and
#     the 0x9b/0xaf/0xe0/0xe7 kind tests all match, with a uniform -0x10
#     field shift (iOS 0x350/0x454/0x460 vs Android 0x360/0x464/0x470);
#   * its constructor is the same factory branch that builds the Android
#     0x4D0 object (iOS 0x4B8 at 0x36D130), and the scene manager calls
#     it as `ldr x0,[x19,#0x50]; ldr x8,[x0]; ldr x8,[x8,#0x9e8]; blr`
#     (iOS 0x40D000/0x40D004), i.e. the current scene's per-frame update.
#
# The 4-byte entry is `sub sp, sp, #0x170`; the stub forwards to the
# stock trampoline (unarmed) or calls the published slot (armed).  The
# trampoline replays the displaced word and branches to site+4; site+4 is
# a CONTINUATION, never the binding target (A4).
# --------------------------------------------------------------------------
COLD_HOME_SITE = 0x36EBC8
COLD_HOME_CONTINUATION = COLD_HOME_SITE + 4
COLD_HOME_DISPLACED_WORD = 0xD105C3FF  # sub sp, sp, #0x170
COLD_HOME_REPLAY = bytes.fromhex("ffc305d1")

# Third 8-byte slot in the existing __crprobe_slots zero-fill tail
# (A3: grow the existing section record 16->24; no new section record).
COLD_HOME_SLOT = SLOT_COLD_HOME

# __TEXT tail, immediately after the S-D local cave (0x101368160+0xA80).
COLD_HOME_CAVE_VMADDR = 0x101368BE0
COLD_HOME_CAVE_OFFSET = COLD_HOME_CAVE_VMADDR - IMAGE_BASE
COLD_HOME_STUB_OFF = 0x00
COLD_HOME_STOCK_TRAMPOLINE_OFF = 0x30
COLD_HOME_CAVE_STAMP_OFF = 0x40
COLD_HOME_CAVE_CODE_SIZE = 0x40
COLD_HOME_CAVE_SIZE = 0x80
COLD_HOME_CAVE_MAGIC = b"CRCOLD01"

# --------------------------------------------------------------------------
# Owner-update carrier (B01: CU-000227/228).
#
# iOS twin of the Android cold_clone_adapter.inc:283-301 inline-hook target
# libg+0xc8da38. Static evidence (build/oc/B01/owner-site-facts.md and
# docs/evidence/b01-owner-update/REPORT.md):
#   * 0x4113D0 is the module-update singleton tick reached by the only `bl`
#     at 0x17B98 (module update = vtable slot 5, Android 0x759CE8);
#   * its first word 0x6DBC23E9 is `stp d9,d8,[sp,#-0x40]!`, byte-identical
#     to the Android entry, and site+4 is 0xA90157F6 (`stp x22,x21,...`);
#   * ABI is void(void*, float): x0 = *(0x15C08C0), s0 = the gated dt.
# The entry is a 4-byte `b`; the stock trampoline replays the displaced word
# and continues at site+4. The slot is the zero tail of __J_W after the T3
# battle slot (0x101609AA8) and BODY_SLOT_VA (0x101609AB0).
OWNER_SITE = 0x4113D0
OWNER_CONTINUATION = OWNER_SITE + 4
OWNER_CONTINUATION_WORD = 0xA90157F6  # stp x22, x21, [sp, #0x10]
OWNER_DISPLACED_WORD = 0x6DBC23E9     # stp d9, d8, [sp, #-0x40]!
OWNER_REPLAY = bytes.fromhex("e923bc6d")
# The unique client call site of the entry (module-update tail).
OWNER_CALLER_SITE = 0x17B98
OWNER_CALLER_BL = 0x940FE60E          # bl 0x4113D0
OWNER_SLOT = 0x101609AB8              # __J_W tail after BODY_SLOT_VA
OWNER_CAVE_VMADDR = 0x101368C60       # __TEXT tail right after CRCOLD01
OWNER_CAVE_OFFSET = OWNER_CAVE_VMADDR - IMAGE_BASE
OWNER_STUB_OFF = 0x00
OWNER_STOCK_TRAMPOLINE_OFF = 0x30
OWNER_CAVE_STAMP_OFF = 0x40
OWNER_CAVE_CODE_SIZE = 0x40
OWNER_CAVE_SIZE = 0x80
OWNER_CAVE_MAGIC = b"CROWNER1"

# --------------------------------------------------------------------------
# Offline-indicator show-site carrier (B21-C01: CU-000289/290).
#
# Android local_runtime_bridge.inc:38-42 installs local_bad_connection_show
# on the stock offline-indicator show entry (libg+0x887510). The pinned iOS
# twin is the 28-byte show leaf 0x1000F38A8, reached by exactly one direct
# `bl` at 0x100017E0C (word 0x94036EA7). This carrier keeps that call
# instruction a `bl` so x30 is still the stock return address 0x100017E10,
# and redirects it to a stub that publishes the probe body from a writable
# slot. A zero slot branches to the byte-verified stock leaf (fail-closed);
# an armed slot tail-calls the probe body with the leaf's own ABI
# void(*)(void* root), so the body's `ret` returns to 0x100017E10.
#
# The stub does not replay a displaced word: the hook target is the whole
# leaf, so site+4 stays the stock continuation and no trampoline is needed.
# Resources (independent review, docs/evidence/b21/c01/resources.md):
#   cave  0x101367F80..0x101368000  __TEXT zero padding immediately before
#         __oslogstring; exactly after the B13 sixth cave; no section.
#   slot  0x101512330..0x101512338  the 0x10 zero gap between __objc_data
#         and __data in __DATA; no section and no chained-fixup location.
OFFLINE_SHOW_SITE = 0x17E0C
OFFLINE_SHOW_STOCK_WORD = 0x94036EA7    # bl 0x1000F38A8 (the only caller)
OFFLINE_SHOW_STOCK_TARGET = 0x0F38A8
OFFLINE_SHOW_SLOT = 0x101512330
OFFLINE_SHOW_CAVE_VMADDR = 0x101367F80 # __TEXT padding before __oslogstring
OFFLINE_SHOW_CAVE_OFFSET = OFFLINE_SHOW_CAVE_VMADDR - IMAGE_BASE
OFFLINE_SHOW_STUB_OFF = 0x00
OFFLINE_SHOW_CAVE_STAMP_OFF = 0x40
OFFLINE_SHOW_CAVE_CODE_SIZE = 0x18
OFFLINE_SHOW_CAVE_SIZE = 0x80
OFFLINE_SHOW_CAVE_MAGIC = b"CROFFSH1"
# --------------------------------------------------------------------------
# Local resume/reload guard carrier (B28: CU-000287/288).
#
# Android local_lifecycle.inc:14-17 installs local_client_reload on the
# stock resume/login-content reload entry libg+0x75a214. The pinned iOS
# twin is the function at __TEXT 0x17E14 (fileoff 0x17E14):
#   * entry word 0xD10143FF (`sub sp,sp,#0x50`); site+4 is 0xA9015FF8
#     (`stp x24,x23,[sp,#0x10]`);
#   * it clears [app+0x233] at 0x17F04, exactly the byte the module-update
#     tick 0x17948 tests at 0x17A50 before calling the entry at 0x17A60;
#     Android clears app+0x243 and tests it in the 0x759CE8 tick, i.e. the
#     whole App layout is shifted by -0x10 on iOS;
#   * the only other caller is the 0x19D28 tail branch to the same entry.
# The entry is a 4-byte `b`; the slot stub tail-calls the probe body, and a
# separate trampoline replays the displaced word and continues at site+4.
# Resources: cave [0x101365F80,0x101366000) is the remaining 0x80 __TEXT
# zero band after the seven CU-000176 runner caves and before the T3 base;
# slot 0x101512338 is the free half of the 0x10 gap between __objc_data and
# __data (0x101512330 is B21's offline-show slot).
RELOAD_SITE = 0x17E14
RELOAD_DISPLACED_WORD = 0xD10143FF      # sub sp, sp, #0x50
RELOAD_CONTINUATION_WORD = 0xA9015FF8   # stp x24, x23, [sp, #0x10]
RELOAD_SLOT = 0x101512338
RELOAD_CAVE_VMADDR = 0x101365F80
RELOAD_CAVE_MAGIC = b"CRRELOAD"
# --------------------------------------------------------------------------
# Command-lifecycle carriers (B03: CU-000254/255/256/257/258).
#
# Android local_app_scene.inc:71-76 installs two inline hooks on the stock
# command execute entries (libg+0xd30a00 card, libg+0xd32a08 ability), and
# cr_replay_probe.cpp:9254-9258 installs the normal-start submit body hook
# (libg+0xc893d8). The iOS twins are proven by C02-A
# (docs/campaign/_gapfill/route_batches/C02/anchors/evidence.json):
#   * card execute 0x48ADE8 = `sub sp,sp,#0x90`; ABI
#     int(void *command, void *manager, int phase, int feedback); phase&2
#     witnesses at 0x48B054/0x48B178; card id command+0x50; account
#     command+0x14/+0x18; prediction getter 0x100629D0C (player+0x248).
#   * ability execute 0x48CBCC = `stp x28,x27,[sp,#-0x60]!`; same ABI;
#     phase&2 at 0x48CC34; ability id command+0x34; due command+0xc.
#   * submit body start 0x40D4A4 = `sub sp,sp,#0x50`; the callable entry is
#     0x40D49C (ldr x8,[x1]; cbz), and 288 direct BL callers + 1 tail b all
#     target it. Android hooks the body (0xC893D8), so the iOS hook site is
#     the body start, not the entry: the null-owner gate keeps running.
#
# Each carrier is the same full-entry shape as CROWNER1: a 4-byte `b` at
# the site, a slot-loading stub, and a separate stock-replay trampoline.
# Stub layout (0x00..0x28), trampoline (0x30..0x3C), stamp (0x40). A zero
# slot runs the stock body through the trampoline.
#
# Allocation: __TEXT tail after CROWNER1 (it ends 0x101368CE0), one 0x80
# cave each; __J_W zero padding after the owner slot (0x101609AB8), one
# 8-byte slot each before the T3 ring at 0x10160A000.
CARD_SITE = 0x48ADE8
CARD_CONTINUATION = CARD_SITE + 4
CARD_DISPLACED_WORD = 0xD10243FF     # sub sp, sp, #0x90
CARD_CONTINUATION_WORD = 0xA9036FFC  # stp x28, x27, [sp, #0x30]
CARD_SLOT = 0x101609AC0
CARD_CAVE_VMADDR = 0x101368CE0
CARD_CAVE_MAGIC = b"CRCMDEX1"

ABILITY_SITE = 0x48CBCC
ABILITY_CONTINUATION = ABILITY_SITE + 4
ABILITY_DISPLACED_WORD = 0xA9BA6FFC     # stp x28, x27, [sp, #-0x60]!
ABILITY_CONTINUATION_WORD = 0xA90167FA  # stp x26, x25, [sp, #0x10]
ABILITY_SLOT = 0x101609AC8
ABILITY_CAVE_VMADDR = 0x101368D60
ABILITY_CAVE_MAGIC = b"CRCMDAB1"

SUBMIT_SITE = 0x40D4A4                  # body start; entry 0x40D49C
SUBMIT_CONTINUATION = SUBMIT_SITE + 4
SUBMIT_DISPLACED_WORD = 0xD10143FF     # sub sp, sp, #0x50
SUBMIT_CONTINUATION_WORD = 0xA9015FF8  # stp x24, x23, [sp, #0x10]
SUBMIT_SLOT = 0x101609AD0
SUBMIT_CAVE_VMADDR = 0x101368DE0
SUBMIT_CAVE_MAGIC = b"CRSUBMT1"

CMD_STUB_OFF = 0x00
CMD_STOCK_TRAMPOLINE_OFF = 0x30
CMD_CAVE_STAMP_OFF = 0x40
CMD_CAVE_CODE_SIZE = 0x40
CMD_CAVE_SIZE = 0x80


def command_carrier(name, prefix, site, displaced_word, continuation_word,
                    slot, cave_vmaddr, magic, tail_stub=False, pass_x19=False,
                    cu="B03 CU-000254/255/256/257/258"):
    return {
        "name": name,
        "prefix": prefix,
        "cu": cu,
        "site": site,
        "continuation": site + 4,
        "displaced_word": displaced_word,
        "continuation_word": continuation_word,
        "slot": slot,
        "slot_offset": slot - IMAGE_BASE,
        "cave_vmaddr": cave_vmaddr,
        "cave_offset": cave_vmaddr - IMAGE_BASE,
        "magic": magic,
        "stub_off": CMD_STUB_OFF,
        "trampoline_off": CMD_STOCK_TRAMPOLINE_OFF,
        "stamp_off": CMD_CAVE_STAMP_OFF,
        "code_size": CMD_CAVE_CODE_SIZE,
        "size": CMD_CAVE_SIZE,
        "tail_stub": tail_stub,
        "pass_x19": pass_x19,
    }


B03_COMMAND_CARRIERS = (
    command_carrier("local_card_execute", "LocalCardExecute", CARD_SITE,
                    CARD_DISPLACED_WORD, CARD_CONTINUATION_WORD, CARD_SLOT,
                    CARD_CAVE_VMADDR, CARD_CAVE_MAGIC),
    command_carrier("local_ability_execute", "LocalAbilityExecute", ABILITY_SITE,
                    ABILITY_DISPLACED_WORD, ABILITY_CONTINUATION_WORD, ABILITY_SLOT,
                    ABILITY_CAVE_VMADDR, ABILITY_CAVE_MAGIC),
    command_carrier("local_touch_submit", "LocalTouchSubmit", SUBMIT_SITE,
                    SUBMIT_DISPLACED_WORD, SUBMIT_CONTINUATION_WORD, SUBMIT_SLOT,
                    SUBMIT_CAVE_VMADDR, SUBMIT_CAVE_MAGIC),
)

# B13 K15 normal-start/26349/mode-4 entry carriers
# (CU-000161/162/164/165/296/297).
#
# These sites are stock function entries reached by `bl` from the
# client, not body starts reached by fallthrough. The stub therefore must
# preserve the entry's own SP and x0-x7/stack arguments and return straight
# to the caller: slot==0 is a plain `b` to the trampoline, slot!=0 is
# `br x17` to the real C adapter. A framed `blr` stub would move the ninth
# argument (CU-000165) and the adapter's return address; neither is allowed.
#
# The first five 0x80 caves occupy T3-free caves 52..56
# (0x101367A00..0x101367C80). The sixth cave is the leader-transferred leaf
# 0x101367F00..0x101367F80 (after B11's 0x101367C80..0x101367F00).
# The first five 8-byte slots occupy __J_W [0x101609AD8,0x101609B00),
# immediately after the B03 submit slot and before the combat kRows table;
# the sixth slot is 0x101609DB8, the B05-unused slot transferred to CU-000297.
K15_CAVE_BASE = 0x101367A00
K15_SLOT_BASE = 0x101609AD8
K15_297_CAVE_VMADDR = 0x101367F00
K15_297_SLOT = 0x101609DB8
# CU-000160 storage slot read by the dispatcher at 0x1002C0FFC:
# adrp/add 0x1015C0378; ldr x8,[x28]; ldr w9,[x8,#8] -- one hop to the
# login state. Stored as the RELATIVE offset (vmaddr - kImageBase) like
# every other generated *Offset: the reader adds the runtime image base, so
# the accessed address is 0x1015C0378 + slide. The absolute VA previously
# stored here was added to the base a second time (R02 defect).
LOGIN_STATE_ROOT = 0x1015C0378 - IMAGE_BASE  # 0x15C0378

K15_161_SITE = 0xE63460                  # ByteStream::assign entry
K15_161_DISPLACED_WORD = 0xA9BE4FF4     # stp x20, x19, [sp, #-0x20]!
K15_161_CONTINUATION_WORD = 0xA9017BFD  # stp x29, x30, [sp, #0x10]
K15_161_CAVE_MAGIC = b"CRN16101"

K15_162_SITE = 0x2C0FC0                  # normal-start inbound dispatcher
K15_162_DISPLACED_WORD = 0xD10503FF     # sub sp, sp, #0x140
K15_162_CONTINUATION_WORD = 0xA90E6FFC  # stp x28, x27, [sp, #0xe0]
K15_162_CAVE_MAGIC = b"CRN16201"

K15_164_SITE = 0x411680                  # controller transition
K15_164_DISPLACED_WORD = 0xA9BD57F6     # stp x22, x21, [sp, #-0x30]!
K15_164_CONTINUATION_WORD = 0xA9014FF4  # stp x20, x19, [sp, #0x10]
K15_164_CAVE_MAGIC = b"CRN16401"

K15_165_SITE = 0x411964                  # battle-setup candidate (9 args)
K15_165_DISPLACED_WORD = 0xA9BB67FA     # stp x26, x25, [sp, #-0x50]!
K15_165_CONTINUATION_WORD = 0xA9015FF8  # stp x24, x23, [sp, #0x10]
K15_165_CAVE_MAGIC = b"CRN16501"

K15_296_SITE = 0x2C6134                  # 26349 transition handler
K15_296_DISPLACED_WORD = 0xD10143FF     # sub sp, sp, #0x50
K15_296_CONTINUATION_WORD = 0x6D0123E9  # stp d9, d8, [sp, #0x10]
K15_296_CAVE_MAGIC = b"CRN29601"

K15_297_SITE = 0x411B54                  # replay state 1 (Android 0xC8E2C4 twin)
K15_297_DISPLACED_WORD = 0xA9BE4FF4     # stp x20, x19, [sp, #-0x20]!
K15_297_CONTINUATION_WORD = 0xA9017BFD  # stp x29, x30, [sp, #0x10]
K15_297_CAVE_MAGIC = b"CRN29701"

K15_CARRIERS = (
    command_carrier("normal_start_decoded_bytes_assign", "K15DecodedAssign", K15_161_SITE,
                    K15_161_DISPLACED_WORD, K15_161_CONTINUATION_WORD,
                    K15_SLOT_BASE + 0 * 8, K15_CAVE_BASE + 0 * 0x80,
                    K15_161_CAVE_MAGIC, tail_stub=True, pass_x19=True,
                    cu="K15 CU-000161"),
    command_carrier("normal_start_inbound_dispatch", "K15InboundDispatch", K15_162_SITE,
                    K15_162_DISPLACED_WORD, K15_162_CONTINUATION_WORD,
                    K15_SLOT_BASE + 1 * 8, K15_CAVE_BASE + 1 * 0x80,
                    K15_162_CAVE_MAGIC, tail_stub=True, cu="K15 CU-000162"),
    command_carrier("normal_start_controller_transition", "K15ControllerTransition", K15_164_SITE,
                    K15_164_DISPLACED_WORD, K15_164_CONTINUATION_WORD,
                    K15_SLOT_BASE + 2 * 8, K15_CAVE_BASE + 2 * 0x80,
                    K15_164_CAVE_MAGIC, tail_stub=True, cu="K15 CU-000164"),
    command_carrier("normal_start_battle_setup", "K15BattleSetup", K15_165_SITE,
                    K15_165_DISPLACED_WORD, K15_165_CONTINUATION_WORD,
                    K15_SLOT_BASE + 3 * 8, K15_CAVE_BASE + 3 * 0x80,
                    K15_165_CAVE_MAGIC, tail_stub=True, cu="K15 CU-000165"),
    command_carrier("normal_26349_transition", "K15Normal26349", K15_296_SITE,
                    K15_296_DISPLACED_WORD, K15_296_CONTINUATION_WORD,
                    K15_SLOT_BASE + 4 * 8, K15_CAVE_BASE + 4 * 0x80,
                    K15_296_CAVE_MAGIC, tail_stub=True, cu="K15 CU-000296"),
    command_carrier("normal_mode4_origin", "K15NormalMode4Origin", K15_297_SITE,
                    K15_297_DISPLACED_WORD, K15_297_CONTINUATION_WORD,
                    K15_297_SLOT, K15_297_CAVE_VMADDR,
                    K15_297_CAVE_MAGIC, tail_stub=True, cu="K15 CU-000297"),
)

RELOAD_CARRIER = command_carrier(
    "client_reload", "LocalClientReload", RELOAD_SITE,
    RELOAD_DISPLACED_WORD, RELOAD_CONTINUATION_WORD, RELOAD_SLOT,
    RELOAD_CAVE_VMADDR, RELOAD_CAVE_MAGIC, tail_stub=True,
    cu="B28 CU-000287/288")

COMMAND_CARRIERS = B03_COMMAND_CARRIERS + K15_CARRIERS + (RELOAD_CARRIER,)

# B14-C04 CU-000176 runner-hook carriers (Android cr_replay_probe.cpp:9194-9219
# runner_hooks, installed at :9220). Entries 1,2,4,5,6,7,8 of that nine-entry
# table have no carrier on the pinned device image; entry 3 (0x18294) is the
# build-time setter slot above and entry 9 (0x711BAC) is the B01 native-step
# carrier. The Leader granted the only unowned contiguous space that fits:
#   cave [0x101365C00,0x101365F80) - 7 x 0x80 inside __TEXT, 0x80-aligned,
#        after __eh_frame end 0x101365BD8 and before the T3 base 0x101366000;
#   slot [0x101582348,0x101582380) - 7 x 8, the exact __DATA zero-fill gap
#        between __thread_bss end and __bss start.
# The rejected request 0x10136A000/0x101609B00 is the accepted combat table.
RUNNER_CAVE_BASE = 0x101365C00
RUNNER_SLOT_BASE = 0x101582348
RUNNER_CAVE_SIZE = 0x80
RUNNER_CAVE_CODE_SIZE = 0x60
RUNNER_CAVE_STAMP_OFF = 0x60
RUNNER_SECTION_NAME = "__crprobe_runner"
RUNNER_STUB_OFF = 0x00
RUNNER_STOCK_TRAMPOLINE_OFF = 0x30


def runner_carrier(name, prefix, entry, hook, site, displaced_word, continuation_word,
                   index, magic):
    """One full-entry runner carrier (same shape as the K15 entries).

    The stock entry is reached by `bl`, so the stub tail-calls the C adapter
    (x0-x7/SP/LR preserved) and the cave trampoline replays the displaced
    prologue word and continues at site+4. A zero slot is a plain `b` to the
    trampoline, so an unpatched/stale image keeps the stock body.
    """
    return {
        "name": name,
        "prefix": prefix,
        "cu": "B14 CU-000176",
        "entry": entry,
        "hook": hook,
        "site": site,
        "continuation": site + 4,
        "displaced_word": displaced_word,
        "continuation_word": continuation_word,
        "slot": RUNNER_SLOT_BASE + index * 8,
        "slot_offset": RUNNER_SLOT_BASE + index * 8 - IMAGE_BASE,
        "cave_vmaddr": RUNNER_CAVE_BASE + index * RUNNER_CAVE_SIZE,
        "cave_offset": RUNNER_CAVE_BASE + index * RUNNER_CAVE_SIZE - IMAGE_BASE,
        "magic": magic,
        "stub_off": RUNNER_STUB_OFF,
        "trampoline_off": RUNNER_STOCK_TRAMPOLINE_OFF,
        "stamp_off": RUNNER_CAVE_STAMP_OFF,
        "code_size": RUNNER_CAVE_CODE_SIZE,
        "size": RUNNER_CAVE_SIZE,
        "tail_stub": True,
    }


RUNNER_CARRIERS = (
    runner_carrier("native_replay_runner", "RunnerNativeReplay", 1,
                   "native_replay_runner", 0x40C3D4, 0xD101C3FF, 0xA9035FF8, 0, b"CRRUNR01"),
    runner_carrier("replay_json_setter", "RunnerReplayJsonSetter", 2,
                   "replay_json_setter", 0x41179C, 0xA9BF7BFD, 0x910003FD, 1, b"CRRUNR02"),
    runner_carrier("controller_lifecycle", "RunnerControllerLifecycle", 4,
                   "replay_battle_controller_lifecycle", 0x40BC6C, 0xD10343FF, 0xA9095FF8, 2,
                   b"CRRUNR03"),
    runner_carrier("controller_full_update", "RunnerControllerFullUpdate", 5,
                   "replay_battle_controller_full_update", 0x40CDB8, 0xD101C3FF, 0x6D022BEB, 3,
                   b"CRRUNR04"),
    runner_carrier("controller_clock", "RunnerControllerClock", 6,
                   "replay_battle_controller_clock", 0x40D200, 0xD10383FF, 0x6D0823E9, 4,
                   b"CRRUNR05"),
    runner_carrier("controller_alternate_update", "RunnerControllerAlternateUpdate", 7,
                   "replay_battle_controller_alternate_update", 0x40DA00, 0x6DBD23E9, 0xA9014FF4,
                   5, b"CRRUNR06"),
    runner_carrier("game_state_load", "RunnerGameStateLoad", 8,
                   "game_state_load", 0x711808, 0xD10143FF, 0xA9015FF8, 6, b"CRRUNR07"),
)



B_ALIGN = 4
B_RANGE = 1 << 27  # +/-128 MiB


class PatchError(RuntimeError):
    pass


def fail(message: str) -> None:
    raise PatchError(message)


# --------------------------------------------------------------------------
# ARM64 encoders (little-endian words)
# --------------------------------------------------------------------------
def enc_adrp(rd: int, pc: int, target: int) -> int:
    if (pc & 3) or (target & 3):
        fail("adrp requires 4-byte aligned pc/target")
    delta_pages = (target >> 12) - (pc >> 12)
    if not (-(1 << 20) <= delta_pages < (1 << 20)):
        fail(f"adrp out of range: {delta_pages} pages")
    imm = delta_pages & ((1 << 21) - 1)
    immlo = imm & 0x3
    immhi = (imm >> 2) & 0x7FFFF
    return 0x90000000 | (immlo << 29) | (immhi << 5) | (rd & 0x1F)


def enc_add_imm64(rd: int, rn: int, imm12: int) -> int:
    if not (0 <= imm12 < 0x1000):
        fail(f"add immediate out of range: {imm12:#x}")
    return 0x91000000 | (imm12 << 10) | ((rn & 0x1F) << 5) | (rd & 0x1F)


def enc_ldr_u64(rt: int, rn: int, byte_offset: int) -> int:
    if byte_offset % 8 or not (0 <= byte_offset < 0x8000):
        fail(f"ldr offset out of range: {byte_offset:#x}")
    return 0xF9400000 | ((byte_offset // 8) << 10) | ((rn & 0x1F) << 5) | (rt & 0x1F)


def enc_cbz_x(rt: int, pc: int, target: int) -> int:
    delta = target - pc
    if delta % 4:
        fail("cbz target not 4-byte aligned")
    imm19 = delta // 4
    if not (-(1 << 18) <= imm19 < (1 << 18)):
        fail(f"cbz out of range: {delta}")
    return 0xB4000000 | ((imm19 & 0x7FFFF) << 5) | (rt & 0x1F)


def enc_cbnz_x(rt: int, pc: int, target: int) -> int:
    delta = target - pc
    if delta % 4:
        fail("cbnz target not 4-byte aligned")
    imm19 = delta // 4
    if not (-(1 << 18) <= imm19 < (1 << 18)):
        fail(f"cbnz out of range: {delta}")
    return 0xB5000000 | ((imm19 & 0x7FFFF) << 5) | (rt & 0x1F)


def enc_br(rn: int) -> int:
    return 0xD61F0000 | ((rn & 0x1F) << 5)


def enc_b(pc: int, target: int) -> int:
    delta = target - pc
    if delta % 4:
        fail("b target not 4-byte aligned")
    if not (-B_RANGE <= delta < B_RANGE):
        fail(f"b out of range: {delta} bytes (site {pc:#x} -> {target:#x})")
    return 0x14000000 | ((delta >> 2) & 0x3FFFFFF)


def enc_bl(pc: int, target: int) -> int:
    # Kept as a BL on purpose: the stock call site's x30 must stay site+4,
    # so the probe body's own `ret` returns to the stock continuation.
    delta = target - pc
    if delta % 4:
        fail("bl target not 4-byte aligned")
    if not (-B_RANGE <= delta < B_RANGE):
        fail(f"bl out of range: {delta} bytes (site {pc:#x} -> {target:#x})")
    return 0x94000000 | ((delta >> 2) & 0x3FFFFFF)


def enc_sub_sp(imm: int) -> int:
    if imm % 16 or not (0 < imm < 0x1000):
        fail(f"sub sp immediate must be 16-byte aligned: {imm:#x}")
    return 0xD1000000 | (imm << 10) | (31 << 5) | 31


def enc_stp_u64(rt: int, rt2: int, rn: int, byte_offset: int) -> int:
    if byte_offset % 8 or not (0 <= byte_offset < 0x800):
        fail(f"stp offset out of range: {byte_offset:#x}")
    return (0xA9000000 | (((byte_offset // 8) & 0x7F) << 15) | ((rt2 & 0x1F) << 10) |
            ((rn & 0x1F) << 5) | (rt & 0x1F))


def enc_ldp_u64(rt: int, rt2: int, rn: int, byte_offset: int) -> int:
    if byte_offset % 8 or not (0 <= byte_offset < 0x800):
        fail(f"ldp offset out of range: {byte_offset:#x}")
    return (0xA9400000 | (((byte_offset // 8) & 0x7F) << 15) | ((rt2 & 0x1F) << 10) |
            ((rn & 0x1F) << 5) | (rt & 0x1F))


def enc_str_u64(rt: int, rn: int, byte_offset: int) -> int:
    if byte_offset % 8 or not (0 <= byte_offset < 0x8000):
        fail(f"str offset out of range: {byte_offset:#x}")
    return 0xF9000000 | ((byte_offset // 8) << 10) | ((rn & 0x1F) << 5) | (rt & 0x1F)


def enc_mov_x(rd: int, rm: int) -> int:
    return 0xAA0003E0 | ((rm & 0x1F) << 16) | (rd & 0x1F)


def enc_movz_x(rd: int, imm16: int) -> int:
    if not (0 <= imm16 < (1 << 16)):
        fail(f"movz immediate out of range: {imm16:#x}")
    return 0xD2800000 | (imm16 << 5) | (rd & 0x1F)


def enc_blr(rn: int) -> int:
    return 0xD63F0000 | ((rn & 0x1F) << 5)


def enc_ret() -> int:
    return 0xD65F03C0
def enc_cbnz_w(rt: int, pc: int, target: int) -> int:
    delta = target - pc
    if delta % 4:
        fail("cbnz target not 4-byte aligned")
    imm19 = delta // 4
    if not (-(1 << 18) <= imm19 < (1 << 18)):
        fail(f"cbnz out of range: {delta}")
    return 0x35000000 | ((imm19 & 0x7FFFF) << 5) | (rt & 0x1F)


def fnv1a32(data: bytes) -> int:
    value = 0x811C9DC5
    for byte in data:
        value ^= byte
        value = (value * 0x01000193) & 0xFFFFFFFF
    return value


# --------------------------------------------------------------------------
# Mach-O parsing
# --------------------------------------------------------------------------
MH_MAGIC_64 = 0xFEEDFACF
LC_SEGMENT_64 = 0x19
CPU_TYPE_ARM64 = 0x0100000C
MH_EXECUTE = 0x2
S_ZEROFILL = 0x1


@dataclass
class Section:
    index: int
    sectname: bytes
    segname: bytes
    addr: int
    size: int
    offset: int
    align: int
    reloff: int
    nreloc: int
    flags: int
    reserved: tuple[int, int, int]
    file_pos: int  # offset of the section_64 struct inside the load-command area

    def contains(self, vmaddr: int, size: int = 1) -> bool:
        return self.addr <= vmaddr and vmaddr + size <= self.addr + self.size

    def as_record(self) -> dict:
        return {
            "sectname": self.sectname.decode().rstrip("\0"),
            "segname": self.segname.decode().rstrip("\0"),
            "addr": self.addr,
            "size": self.size,
            "offset": self.offset,
            "align": self.align,
            "reloff": self.reloff,
            "nreloc": self.nreloc,
            "flags": self.flags,
            "file_pos": self.file_pos,
        }


@dataclass
class Segment:
    index: int
    segname: bytes
    vmaddr: int
    vmsize: int
    fileoff: int
    filesize: int
    maxprot: int
    initprot: int
    nsects: int
    flags: int
    file_pos: int  # offset of the segment_command_64 struct
    cmdsize: int
    sections: list[Section]

    def contains_vm(self, vmaddr: int, size: int = 1) -> bool:
        return self.vmaddr <= vmaddr and vmaddr + size <= self.vmaddr + self.vmsize


@dataclass
class MachO:
    raw: bytearray
    ncmds: int
    sizeofcmds: int
    flags: int
    segments: list[Segment]
    commands: list[tuple[int, int, int]]  # (cmd, cmdsize, file_pos)

    def segment(self, name: str) -> Segment:
        for segment in self.segments:
            if segment.segname.rstrip(b"\0").decode() == name:
                return segment
        fail(f"segment {name} not found")

    def section(self, segname: str, sectname: str) -> Section | None:
        for segment in self.segments:
            if segment.segname.rstrip(b"\0").decode() != segname:
                continue
            for section in segment.sections:
                if section.sectname.rstrip(b"\0").decode() == sectname:
                    return section
        return None


def parse_macho(raw: bytes | bytearray) -> MachO:
    if len(raw) < 32:
        fail("file shorter than a mach_header_64")
    magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds, flags, _reserved = struct.unpack_from(
        "<IiiIIIII", raw, 0
    )
    if magic != MH_MAGIC_64:
        fail(f"not a 64-bit little-endian Mach-O (magic {magic:#x})")
    if cputype != CPU_TYPE_ARM64:
        fail(f"not arm64 (cputype {cputype:#x})")
    if filetype != MH_EXECUTE:
        fail(f"not MH_EXECUTE (filetype {filetype})")
    commands = []
    segments: list[Segment] = []
    pos = 32
    header_end = 32 + sizeofcmds
    for index in range(ncmds):
        if pos + 8 > header_end:
            fail("load command table overruns sizeofcmds")
        cmd, cmdsize = struct.unpack_from("<II", raw, pos)
        if cmdsize < 8 or cmdsize % 8 or pos + cmdsize > header_end:
            fail(f"bad load command {index}: cmd={cmd:#x} cmdsize={cmdsize}")
        commands.append((cmd, cmdsize, pos))
        if cmd == LC_SEGMENT_64:
            if cmdsize < 72:
                fail("segment command too small")
            segname, vmaddr, vmsize, fileoff, filesize, maxprot, initprot, nsects, sflags = struct.unpack_from(
                "<16sQQQQiiII", raw, pos + 8
            )
            if 72 + nsects * 80 > cmdsize:
                fail("segment sections overrun cmdsize")
            sections = []
            spos = pos + 72
            for sindex in range(nsects):
                (
                    sectname,
                    segn,
                    addr,
                    size,
                    offset,
                    align,
                    reloff,
                    nreloc,
                    secflags,
                    r1,
                    r2,
                    r3,
                ) = struct.unpack_from("<16s16sQQIIIIIIII", raw, spos)
                sections.append(
                    Section(sindex, sectname, segn, addr, size, offset, align, reloff, nreloc,
                            secflags, (r1, r2, r3), spos)
                )
                spos += 80
            segments.append(
                Segment(index, segname, vmaddr, vmsize, fileoff, filesize, maxprot, initprot,
                        nsects, sflags, pos, cmdsize, sections)
            )
        pos += cmdsize
    if pos != header_end:
        fail(f"load commands end at {pos:#x}, sizeofcmds says {header_end:#x}")
    return MachO(bytearray(raw), ncmds, sizeofcmds, flags, segments, commands)


# --------------------------------------------------------------------------
# Stub construction
# --------------------------------------------------------------------------
def build_cave(vmaddr: int) -> bytes:
    a = vmaddr + CAVE_AUTHORITY_OFF
    b = vmaddr + CAVE_SETTER_OFF
    slot_a_page = SLOT_AUTHORITY & ~0xFFF
    slot_b_page = SLOT_SETTER & ~0xFFF

    words: list[tuple[int, int]] = []  # (vmaddr, word)

    words.append((a + 0x00, enc_adrp(16, a + 0x00, slot_a_page)))
    words.append((a + 0x04, enc_add_imm64(16, 16, SLOT_AUTHORITY & 0xFFF)))
    words.append((a + 0x08, enc_ldr_u64(17, 16, 0)))
    words.append((a + 0x0C, enc_cbz_x(17, a + 0x0C, a + 0x14)))
    words.append((a + 0x10, enc_br(17)))
    # stock prologue replay (authority)
    words.append((a + 0x14, 0xF9405408))  # ldr x8, [x0, #0xa8]
    words.append((a + 0x18, enc_cbz_x(8, a + 0x18, a + 0x28)))
    words.append((a + 0x1C, 0xB9401909))  # ldr w9, [x8, #0x18]
    words.append((a + 0x20, 0x71000D3F))  # cmp w9, #3
    words.append((a + 0x24, enc_b(a + 0x24, IMAGE_BASE + AUTHORITY_CONTINUATION)))
    words.append((a + 0x28, enc_b(a + 0x28, IMAGE_BASE + AUTHORITY_ZERO_TARGET)))

    words.append((b + 0x00, enc_adrp(16, b + 0x00, slot_b_page)))
    words.append((b + 0x04, enc_add_imm64(16, 16, SLOT_SETTER & 0xFFF)))
    words.append((b + 0x08, enc_ldr_u64(17, 16, 0)))
    words.append((b + 0x0C, enc_cbz_x(17, b + 0x0C, b + 0x14)))
    words.append((b + 0x10, enc_br(17)))
    # stock prologue replay (setter) -- all SP-relative, verbatim
    words.append((b + 0x14, 0xD10343FF))  # sub sp, sp, #0xd0
    words.append((b + 0x18, 0xA9095FF8))  # stp x24, x23, [sp, #0x90]
    words.append((b + 0x1C, 0xA90A57F6))  # stp x22, x21, [sp, #0xa0]
    words.append((b + 0x20, 0xA90B4FF4))  # stp x20, x19, [sp, #0xb0]
    words.append((b + 0x24, enc_b(b + 0x24, IMAGE_BASE + SETTER_CONTINUATION)))

    cave = bytearray(CAVE_SIZE)
    for where, word in words:
        offset = where - vmaddr
        if not (0 <= offset <= CAVE_CODE_SIZE - 4):
            fail(f"stub word outside code area: {where:#x}")
        struct.pack_into("<I", cave, offset, word)
    if any(cave[CAVE_CODE_SIZE:]):
        fail("cave padding is not zero")
    crc = fnv1a32(bytes(cave[:CAVE_CODE_SIZE]))
    struct.pack_into("<8sII", cave, CAVE_STAMP_OFF, CAVE_MAGIC, PATCH_SCHEMA, crc)
    return bytes(cave)


def build_local_cave(vmaddr: int) -> bytes:
    slot_page = LOCAL_SLOT_VMADDR & ~0xFFF
    slot_off = LOCAL_SLOT_VMADDR & 0xFFF
    cave = bytearray(LOCAL_CAVE_SIZE)
    for index, (name, site, first_word) in enumerate(LOCAL_SITES):
        del name
        s = vmaddr + index * LOCAL_STUB_SIZE
        continuation = IMAGE_BASE + site + 4
        run_stock = s + 0x70
        handled = s + 0x9C
        words = [
            (s + 0x00, enc_sub_sp(0x80)),
            (s + 0x04, enc_stp_u64(0, 1, 31, 0x00)),
            (s + 0x08, enc_stp_u64(2, 3, 31, 0x10)),
            (s + 0x0C, enc_stp_u64(4, 5, 31, 0x20)),
            (s + 0x10, enc_stp_u64(6, 7, 31, 0x30)),
            (s + 0x14, enc_str_u64(8, 31, 0x40)),
            (s + 0x18, enc_str_u64(30, 31, 0x48)),
            (s + 0x1C, enc_add_imm64(9, 31, 0x50)),
            (s + 0x20, enc_str_u64(31, 9, 0x00)),
            (s + 0x24, enc_str_u64(0, 9, 0x08)),
            (s + 0x28, enc_str_u64(1, 9, 0x10)),
            (s + 0x2C, enc_adrp(10, s + 0x2C, slot_page)),
            (s + 0x30, enc_add_imm64(10, 10, slot_off)),
            (s + 0x34, enc_ldr_u64(10, 10, 0)),
            (s + 0x38, enc_cbz_x(10, s + 0x38, run_stock)),
            (s + 0x3C, enc_mov_x(2, 1)),
            (s + 0x40, enc_mov_x(1, 0)),
            (s + 0x44, enc_movz_x(0, index)),
            (s + 0x48, enc_mov_x(3, 31)),
            (s + 0x4C, enc_mov_x(4, 9)),
            (s + 0x50, enc_blr(10)),
            (s + 0x54, enc_add_imm64(9, 31, 0x50)),
            (s + 0x58, enc_ldr_u64(10, 9, 0x00)),
            (s + 0x5C, enc_cbz_x(10, s + 0x5C, run_stock)),
            (s + 0x60, enc_ldr_u64(0, 9, 0x18)),
            (s + 0x64, enc_ldr_u64(1, 9, 0x20)),
            (s + 0x68, enc_b(s + 0x68, handled)),
            (s + 0x6C, 0xD503201F),  # nop
            (s + 0x70, enc_ldr_u64(0, 9, 0x08)),
            (s + 0x74, enc_ldr_u64(1, 9, 0x10)),
            (s + 0x78, enc_ldp_u64(2, 3, 31, 0x10)),
            (s + 0x7C, enc_ldp_u64(4, 5, 31, 0x20)),
            (s + 0x80, enc_ldp_u64(6, 7, 31, 0x30)),
            (s + 0x84, enc_ldr_u64(8, 31, 0x40)),
            (s + 0x88, enc_ldr_u64(30, 31, 0x48)),
            (s + 0x8C, enc_add_imm64(31, 31, 0x80)),
            (s + 0x90, first_word),
            (s + 0x94, enc_b(s + 0x94, continuation)),
            (s + 0x98, 0xD503201F),  # nop
            (s + 0x9C, enc_ldp_u64(2, 3, 31, 0x10)),
            (s + 0xA0, enc_ldp_u64(4, 5, 31, 0x20)),
            (s + 0xA4, enc_ldp_u64(6, 7, 31, 0x30)),
            (s + 0xA8, enc_ldr_u64(8, 31, 0x40)),
            (s + 0xAC, enc_ldr_u64(30, 31, 0x48)),
            (s + 0xB0, enc_add_imm64(31, 31, 0x80)),
            (s + 0xB4, enc_ret()),
        ]
        code_limit = s + LOCAL_STUB_SIZE
        for where, word in words:
            if not (s <= where < code_limit):
                fail(f"local stub word outside its 0x100 slot: {where:#x}")
            struct.pack_into("<I", cave, where - vmaddr, word)
    # No stock-replay trampoline: the AI-deck body replaces the stock
    # availability gate and must not execute it (Android :53-62).
    if LOCAL_TRAMPOLINE_OFF != 0:
        fail("LOCAL_TRAMPOLINE_OFF must be 0: the AI gate is replaced, not replayed")
    if any(cave[LOCAL_CAVE_CODE_SIZE:]):
        fail("local cave padding is not zero")
    crc = fnv1a32(bytes(cave[:LOCAL_CAVE_CODE_SIZE]))
    struct.pack_into("<8sII", cave, LOCAL_CAVE_STAMP_OFF, LOCAL_CAVE_MAGIC,
                     LOCAL_PATCH_SCHEMA, crc)
    return bytes(cave)


def build_battle_cave(vmaddr: int) -> bytes:
    """Cave 51: the EXTRA BattlePage click carrier."""
    slot_page = BATTLE_SLOT & ~0xFFF

    # entry+0 already ran `sub sp, sp, #0x50`; this cave is entered because
    # entry+4 (the displaced `stp x24, x23, [sp, #0x10]`) is a `b` to here.
    # Save the caller LR/page/clicked in the function's not-yet-written frame
    # slots, call the adapter without moving SP (so the displaced store keeps
    # its original SP-relative address), then decide on the adapter's return
    # value BEFORE touching x0/x1:
    #
    #   w0 != 0 -> handled (picker requested): restore x30/sp, ret;
    #   w0 == 0 -> not our click: restore x0/x1/x30, replay the displaced
    #              stp, b entry+8 so the stock body runs exactly once.
    #
    # B2: the `cbnz w0` MUST immediately follow `blr x16`.  The previous
    # order restored x0 from [sp,#8] first, so `cbnz w0` tested the page
    # pointer (always non-null) and every click took the return path.
    words: list[tuple[int, int]] = [
        (0x00, enc_str_u64(30, 31, 0x00)),   # str x30, [sp, #0x00]
        (0x04, enc_str_u64(0, 31, 0x08)),    # str x0,  [sp, #0x08]
        (0x08, enc_str_u64(1, 31, 0x10)),    # str x1,  [sp, #0x10]
        (0x0C, enc_adrp(16, vmaddr + 0x0C, slot_page)),
        (0x10, enc_add_imm64(16, 16, BATTLE_SLOT & 0xFFF)),
        (0x14, enc_ldr_u64(16, 16, 0)),      # ldr x16, [slot]
        (0x18, enc_cbz_x(16, vmaddr + 0x18, vmaddr + 0x24)),  # unarmed -> forward
        (0x1C, enc_blr(16)),                 # adapter(page, clicked) -> w0
        (0x20, enc_cbnz_w(0, vmaddr + 0x20, vmaddr + 0x38)),  # adapter w0 -> handled
        # forward (w0 == 0): restore the live arguments, THEN the displaced word
        (0x24, enc_ldr_u64(0, 31, 0x08)),    # ldr x0,  [sp, #0x08]
        (0x28, enc_ldr_u64(1, 31, 0x10)),    # ldr x1,  [sp, #0x10]
        (0x2C, enc_ldr_u64(30, 31, 0x00)),   # ldr x30, [sp, #0x00]
        (0x30, BATTLE_DISPLACED_WORD),       # replay stp x24, x23, [sp, #0x10]
        (0x34, enc_b(vmaddr + 0x34, IMAGE_BASE + BATTLE_CONTINUATION)),
        # handled (w0 != 0): the blr clobbered x30, so restore it before ret
        (0x38, enc_ldr_u64(30, 31, 0x00)),   # ldr x30, [sp, #0x00]
        (0x3C, enc_add_imm64(31, 31, 0x50)), # add sp, sp, #0x50
        (0x40, 0xD65F03C0),                  # ret
    ]

    cave = bytearray(BATTLE_CAVE_SIZE)
    for offset, word in words:
        if not (0 <= offset <= BATTLE_CAVE_CODE_SIZE - 4):
            fail(f"battle stub word outside code area: {offset:#x}")
        struct.pack_into("<I", cave, offset, word)
    if any(cave[BATTLE_CAVE_CODE_SIZE:BATTLE_CAVE_STAMP_OFF]):
        fail("battle cave padding before stamp is not zero")
    crc = fnv1a32(bytes(cave[:BATTLE_CAVE_CODE_SIZE]))
    struct.pack_into("<8sII", cave, BATTLE_CAVE_STAMP_OFF, BATTLE_CAVE_MAGIC, PATCH_SCHEMA, crc)
    if any(cave[BATTLE_CAVE_STAMP_OFF + 16:]):
        fail("battle cave padding after stamp is not zero")
    return bytes(cave)


def build_cold_home_cave(vmaddr: int) -> bytes:
    """Cold-home update carrier: stub + stock-replay trampoline."""
    slot_page = COLD_HOME_SLOT & ~0xFFF
    stub = vmaddr + COLD_HOME_STUB_OFF
    trampoline = vmaddr + COLD_HOME_STOCK_TRAMPOLINE_OFF
    armed = stub + 0x14

    # Arm path contract (A4): the entry is a plain `b`, so LR still holds the
    # caller's return address.  The stub preserves x0/s0/s1, allocates a
    # 16-byte aligned frame only for x29/x30, calls the published pointer with
    # `blr` (no x0/s0/s1 change), restores and returns without running the
    # stock body -- cold_home_update itself calls the stock trampoline.
    #   slot == 0 -> plain `b` to the trampoline (no frame, LR untouched).
    # The trampoline is the indirect-call landing site, so it starts with
    # `bti c` (a HINT/NOP when BTI is off), replays the displaced entry word
    # verbatim and branches to site+4 (kColdHomeUpdateContinueOffset).
    words: list[tuple[int, int]] = [
        (stub + 0x00, enc_adrp(16, stub + 0x00, slot_page)),
        (stub + 0x04, enc_add_imm64(16, 16, COLD_HOME_SLOT & 0xFFF)),
        (stub + 0x08, enc_ldr_u64(16, 16, 0)),
        (stub + 0x0C, enc_cbnz_x(16, stub + 0x0C, armed)),
        (stub + 0x10, enc_b(stub + 0x10, trampoline)),
        (stub + 0x14, enc_sub_sp(0x10)),
        (stub + 0x18, enc_stp_u64(29, 30, 31, 0x00)),
        (stub + 0x1C, enc_blr(16)),
        (stub + 0x20, enc_ldp_u64(29, 30, 31, 0x00)),
        (stub + 0x24, enc_add_imm64(31, 31, 0x10)),
        (stub + 0x28, enc_ret()),
        (trampoline + 0x00, 0xD503245F),  # bti c
        (trampoline + 0x04, COLD_HOME_DISPLACED_WORD),
        (trampoline + 0x08, enc_b(trampoline + 0x08, IMAGE_BASE + COLD_HOME_CONTINUATION)),
    ]

    cave = bytearray(COLD_HOME_CAVE_SIZE)
    for where, word in words:
        offset = where - vmaddr
        if not (0 <= offset <= COLD_HOME_CAVE_CODE_SIZE - 4):
            fail(f"cold-home stub word outside code area: {where:#x}")
        struct.pack_into("<I", cave, offset, word)
    if any(cave[COLD_HOME_CAVE_CODE_SIZE:COLD_HOME_CAVE_STAMP_OFF]):
        fail("cold-home cave padding before stamp is not zero")
    crc = fnv1a32(bytes(cave[:COLD_HOME_CAVE_CODE_SIZE]))
    struct.pack_into("<8sII", cave, COLD_HOME_CAVE_STAMP_OFF, COLD_HOME_CAVE_MAGIC,
                     PATCH_SCHEMA, crc)
    if any(cave[COLD_HOME_CAVE_STAMP_OFF + 16:]):
        fail("cold-home cave padding after stamp is not zero")
    return bytes(cave)


def build_owner_cave(vmaddr: int) -> bytes:
    """Owner-update carrier: slot stub + stock-replay trampoline.

    The stub leaves x0/s0 (the singleton and the frame dt) untouched: the
    slot address is formed in x16 and the armed path only allocates the
    16-byte x29/x30 frame, so the C adapter receives the entry's own
    arguments. A zero slot is a plain `b` to the trampoline, which replays
    the displaced entry word and continues at site+4, so the client body
    runs exactly once.
    """
    slot_page = OWNER_SLOT & ~0xFFF
    stub = vmaddr + OWNER_STUB_OFF
    trampoline = vmaddr + OWNER_STOCK_TRAMPOLINE_OFF
    armed = stub + 0x14

    words: list[tuple[int, int]] = [
        (stub + 0x00, enc_adrp(16, stub + 0x00, slot_page)),
        (stub + 0x04, enc_add_imm64(16, 16, OWNER_SLOT & 0xFFF)),
        (stub + 0x08, enc_ldr_u64(16, 16, 0)),
        (stub + 0x0C, enc_cbnz_x(16, stub + 0x0C, armed)),
        (stub + 0x10, enc_b(stub + 0x10, trampoline)),
        (stub + 0x14, enc_sub_sp(0x10)),
        (stub + 0x18, enc_stp_u64(29, 30, 31, 0x00)),
        (stub + 0x1C, enc_blr(16)),
        (stub + 0x20, enc_ldp_u64(29, 30, 31, 0x00)),
        (stub + 0x24, enc_add_imm64(31, 31, 0x10)),
        (stub + 0x28, enc_ret()),
        (trampoline + 0x00, 0xD503245F),  # bti c
        (trampoline + 0x04, OWNER_DISPLACED_WORD),
        (trampoline + 0x08, enc_b(trampoline + 0x08, IMAGE_BASE + OWNER_CONTINUATION)),
    ]

    cave = bytearray(OWNER_CAVE_SIZE)
    for where, word in words:
        offset = where - vmaddr
        if not (0 <= offset <= OWNER_CAVE_CODE_SIZE - 4):
            fail(f"owner-update stub word outside code area: {where:#x}")
        struct.pack_into("<I", cave, offset, word)
    if any(cave[OWNER_CAVE_CODE_SIZE:OWNER_CAVE_STAMP_OFF]):
        fail("owner-update cave padding before stamp is not zero")
    crc = fnv1a32(bytes(cave[:OWNER_CAVE_CODE_SIZE]))
    struct.pack_into("<8sII", cave, OWNER_CAVE_STAMP_OFF, OWNER_CAVE_MAGIC,
                     PATCH_SCHEMA, crc)
    if any(cave[OWNER_CAVE_STAMP_OFF + 16:]):
        fail("owner-update cave padding after stamp is not zero")
    return bytes(cave)


def build_offline_show_cave(vmaddr: int) -> bytes:
    """Offline-indicator show-site carrier: slot stub, no replay trampoline.

    The site stays a `bl`, so x30 is the stock return address site+4. The stub
    loads the published probe body from the writable slot; a zero slot is a
    plain branch to the stock show leaf (exactly the original body), and an
    armed slot tail-calls the body with x0=root. Both paths return to site+4
    with no stub frame and no displaced-word replay.
    """
    slot_page = OFFLINE_SHOW_SLOT & ~0xFFF
    stub = vmaddr + OFFLINE_SHOW_STUB_OFF
    armed = stub + 0x14
    stock = IMAGE_BASE + OFFLINE_SHOW_STOCK_TARGET
    words: list[tuple[int, int]] = [
        (stub + 0x00, enc_adrp(16, stub + 0x00, slot_page)),
        (stub + 0x04, enc_add_imm64(16, 16, OFFLINE_SHOW_SLOT & 0xFFF)),
        (stub + 0x08, enc_ldr_u64(17, 16, 0)),
        (stub + 0x0C, enc_cbnz_x(17, stub + 0x0C, armed)),
        (stub + 0x10, enc_b(stub + 0x10, stock)),
        (stub + 0x14, enc_br(17)),
    ]
    cave = bytearray(OFFLINE_SHOW_CAVE_SIZE)
    for where, word in words:
        offset = where - vmaddr
        if not (0 <= offset <= OFFLINE_SHOW_CAVE_CODE_SIZE - 4):
            fail(f"offline-show stub word outside code area: {where:#x}")
        struct.pack_into("<I", cave, offset, word)
    if any(cave[OFFLINE_SHOW_CAVE_CODE_SIZE:OFFLINE_SHOW_CAVE_STAMP_OFF]):
        fail("offline-show cave padding before stamp is not zero")
    crc = fnv1a32(bytes(cave[:OFFLINE_SHOW_CAVE_CODE_SIZE]))
    struct.pack_into("<8sII", cave, OFFLINE_SHOW_CAVE_STAMP_OFF,
                     OFFLINE_SHOW_CAVE_MAGIC, PATCH_SCHEMA, crc)
    if any(cave[OFFLINE_SHOW_CAVE_STAMP_OFF + 16:]):
        fail("offline-show cave padding after stamp is not zero")
    return bytes(cave)


def build_command_cave(carrier: dict) -> bytes:
    """Command-lifecycle carrier: slot stub + stock-replay trampoline.

    The entry is a plain `b`, so LR still holds the caller's return address
    (card/ability are virtual-dispatch targets, submit is reached by
    fallthrough from its own entry). The stub forms the slot address in
    x16, calls the published C dispatcher with the entry's own arguments and
    returns its w0 directly; the dispatcher calls this cave's trampoline for
    the authoritative stock body. A zero slot is a plain `b` to the
    trampoline, which replays the displaced entry word and continues at
    site+4, so the client body runs exactly once.
    """
    vmaddr = carrier["cave_vmaddr"]
    slot = carrier["slot"]
    slot_page = slot & ~0xFFF
    stub = vmaddr + carrier["stub_off"]
    trampoline = vmaddr + carrier["trampoline_off"]

    if carrier.get("tail_stub"):
        # Full-entry hook: preserve SP/x0-x7/stack arguments and the caller's
        # LR. `br x17` enters the C adapter as a tail call, so the adapter's
        # own `ret` returns to the stock caller and `__builtin_return_address(0)`
        # is the stock BL return address (the Android callerRva contract).
        # CU-000161 additionally forwards the stock entry's live x19 (the
        # caller's outer message on the stack-ByteStream callsite) in x3, the
        # fourth C argument. The stock 3-argument ABI and x0-x2 are untouched.
        # The cbnz target and the br position are separate labels: the armed
        # path must run every instruction between them. CU-000161's mov x3,x19
        # therefore sits at +0x14 and is the cbnz target itself, while its br
        # stays at +0x18 so the mov is not skipped.
        cbnz_target = stub + 0x14
        br_at = stub + (0x18 if carrier.get("pass_x19") else 0x14)
        words: list[tuple[int, int]] = [
            (stub + 0x00, enc_adrp(16, stub + 0x00, slot_page)),
            (stub + 0x04, enc_add_imm64(16, 16, slot & 0xFFF)),
            (stub + 0x08, enc_ldr_u64(17, 16, 0)),
            (stub + 0x0C, enc_cbnz_x(17, stub + 0x0C, cbnz_target)),
            (stub + 0x10, enc_b(stub + 0x10, trampoline)),
        ]
        if carrier.get("pass_x19"):
            words.append((cbnz_target, enc_mov_x(3, 19)))
        words.extend([
            (br_at, enc_br(17)),
            (trampoline + 0x00, 0xD503245F),  # bti c
            (trampoline + 0x04, carrier["displaced_word"]),
            (trampoline + 0x08, enc_b(trampoline + 0x08,
                                     IMAGE_BASE + carrier["continuation"])),
        ])
    else:
        armed = stub + 0x14
        words = [
            (stub + 0x00, enc_adrp(16, stub + 0x00, slot_page)),
            (stub + 0x04, enc_add_imm64(16, 16, slot & 0xFFF)),
            (stub + 0x08, enc_ldr_u64(16, 16, 0)),
            (stub + 0x0C, enc_cbnz_x(16, stub + 0x0C, armed)),
            (stub + 0x10, enc_b(stub + 0x10, trampoline)),
            (stub + 0x14, enc_sub_sp(0x10)),
            (stub + 0x18, enc_stp_u64(29, 30, 31, 0x00)),
            (stub + 0x1C, enc_blr(16)),
            (stub + 0x20, enc_ldp_u64(29, 30, 31, 0x00)),
            (stub + 0x24, enc_add_imm64(31, 31, 0x10)),
            (stub + 0x28, enc_ret()),
            (trampoline + 0x00, 0xD503245F),  # bti c
            (trampoline + 0x04, carrier["displaced_word"]),
            (trampoline + 0x08, enc_b(trampoline + 0x08,
                                     IMAGE_BASE + carrier["continuation"])),
        ]

    cave = bytearray(carrier["size"])
    for where, word in words:
        offset = where - vmaddr
        if not (0 <= offset <= carrier["code_size"] - 4):
            fail(f"{carrier['name']} stub word outside code area: {where:#x}")
        struct.pack_into("<I", cave, offset, word)
    if any(cave[carrier["code_size"]:carrier["stamp_off"]]):
        fail(f"{carrier['name']} cave padding before stamp is not zero")
    crc = fnv1a32(bytes(cave[:carrier["code_size"]]))
    struct.pack_into("<8sII", cave, carrier["stamp_off"], carrier["magic"],
                     PATCH_SCHEMA, crc)
    if any(cave[carrier["stamp_off"] + 16:]):
        fail(f"{carrier['name']} cave padding after stamp is not zero")
    return bytes(cave)


def build_home_cave(carrier: dict) -> bytes:
    """Home/clan carrier: slot stub + stock-replay trampoline.

    The entry is a plain `b`, so x30 still holds the caller's return address
    when the stub runs. The stub saves it, forwards it to the adapter in x3
    (CU-000252/253's caller identity), and calls the published adapter. The
    adapter may call this cave's trampoline for the authoritative stock body;
    a zero slot is a plain `b` to the trampoline.
    """
    vmaddr = carrier["cave_vmaddr"]
    slot = carrier["slot"]
    slot_page = slot & ~0xFFF
    stub = vmaddr + carrier["stub_off"]
    trampoline = vmaddr + carrier["trampoline_off"]
    armed = stub + 0x14

    words: list[tuple[int, int]] = [
        (stub + 0x00, enc_adrp(16, stub + 0x00, slot_page)),
        (stub + 0x04, enc_add_imm64(16, 16, slot & 0xFFF)),
        (stub + 0x08, enc_ldr_u64(16, 16, 0)),
        (stub + 0x0C, enc_cbnz_x(16, stub + 0x0C, armed)),
        (stub + 0x10, enc_b(stub + 0x10, trampoline)),
        (stub + 0x14, enc_sub_sp(0x10)),
        (stub + 0x18, enc_stp_u64(29, 30, 31, 0x00)),
        (stub + 0x1C, enc_mov_x(3, 30)),
        (stub + 0x20, enc_blr(16)),
        (stub + 0x24, enc_ldp_u64(29, 30, 31, 0x00)),
        (stub + 0x28, enc_add_imm64(31, 31, 0x10)),
        (stub + 0x2C, enc_ret()),
        (trampoline + 0x00, 0xD503245F),  # bti c
        (trampoline + 0x04, carrier["displaced_word"]),
        (trampoline + 0x08, enc_b(trampoline + 0x08,
                                 IMAGE_BASE + carrier["continuation"])),
    ]

    cave = bytearray(carrier["size"])
    for where, word in words:
        offset = where - vmaddr
        if not (0 <= offset <= carrier["code_size"] - 4):
            fail(f"{carrier['name']} stub word outside code area: {where:#x}")
        struct.pack_into("<I", cave, offset, word)
    if any(cave[carrier["code_size"]:carrier["stamp_off"]]):
        fail(f"{carrier['name']} cave padding before stamp is not zero")
    crc = fnv1a32(bytes(cave[:carrier["code_size"]]))
    struct.pack_into("<8sII", cave, carrier["stamp_off"], carrier["magic"],
                     PATCH_SCHEMA, crc)
    if any(cave[carrier["stamp_off"] + 16:]):
        fail(f"{carrier['name']} cave padding after stamp is not zero")
    return bytes(cave)


def expect_site(raw: bytes, offset: int, expected: bytes) -> None:
    actual = bytes(raw[offset:offset + len(expected)])
    if actual != expected:
        fail(
            f"unexpected bytes at image offset {offset:#x}: "
            f"{actual.hex(' ')} (expected {expected.hex(' ')})"
        )


# --------------------------------------------------------------------------
# Manifest / header emitters
# --------------------------------------------------------------------------
def emit_header(path: Path, info: dict) -> None:
    command_lines: list[str] = []
    for carrier in info["command_carriers"]:
        prefix = carrier["prefix"]
        cave = carrier["cave"]
        magic = ",".join("'" + char + "'" for char in cave["magic"])
        continue_offset = int(carrier["continuation"], 16) - IMAGE_BASE
        command_lines += [
            (f"// B03 command carrier: {carrier['name']} (CU-000254/255/256/257/258)."
             if str(carrier["cu"]).startswith("B03")
             else f"// {carrier['cu']} build-time carrier: {carrier['name']}."),
            f"inline constexpr std::uint64_t k{prefix}SiteOffset = 0x{carrier['site_offset']:x}ull;",
            f"inline constexpr std::uint32_t k{prefix}SiteWord = 0x{int(carrier['patched_word'], 16):08x}u;",
            f"inline constexpr std::uint32_t k{prefix}DisplacedWord = 0x{int(carrier['displaced_word'], 16):08x}u;",
            f"inline constexpr std::uint32_t k{prefix}ContinuationWord = 0x{int(carrier['continuation_word'], 16):08x}u;",
            f"inline constexpr std::uint64_t k{prefix}StubOffset = 0x{cave['file_offset'] + cave['stub_offset']:x}ull;",
            f"inline constexpr std::uint64_t k{prefix}StockTrampolineOffset = 0x{cave['file_offset'] + cave['stock_trampoline_offset']:x}ull;",
            f"inline constexpr std::uint64_t k{prefix}ContinueOffset = 0x{continue_offset:x}ull;",
            f"inline constexpr std::uint64_t k{prefix}SlotOffset = 0x{carrier['slot']['probe_offset']:x}ull;",
            f"inline constexpr std::uint64_t k{prefix}CaveOffset = 0x{cave['file_offset']:x}ull;",
            f"inline constexpr std::uint64_t k{prefix}CaveCodeSize = 0x{cave['code_size']:x}ull;",
            f"inline constexpr std::uint64_t k{prefix}CaveSize = 0x{cave['size']:x}ull;",
            f"inline constexpr std::uint64_t k{prefix}CaveStampOffset = 0x{cave['stamp_offset']:x}ull;",
            f"inline constexpr std::uint32_t k{prefix}CaveCodeFnv1a32 = 0x{cave['crc_fnv1a32']:08x}u;",
            f"inline constexpr char k{prefix}CaveMagic[8] = {{{magic}}};",
            f"static_assert(k{prefix}StockTrampolineOffset != k{prefix}ContinueOffset,",
            f"              \"{carrier['name']} binding target is the cave trampoline, not site+4\");",
            "",
        ]
    home_lines: list[str] = []
    for carrier in info["home_carriers"]:
        prefix = carrier["prefix"]
        cave = carrier["cave"]
        magic = ",".join("'" + char + "'" for char in cave["magic"])
        continue_offset = int(carrier["continuation"], 16) - IMAGE_BASE
        home_lines += [
            f"// B11-C01 Home/clan carrier: {carrier['name']}.",
            f"inline constexpr std::uint64_t k{prefix}SiteOffset = 0x{carrier['site_offset']:x}ull;",
            f"inline constexpr std::uint32_t k{prefix}SiteWord = 0x{int(carrier['patched_word'], 16):08x}u;",
            f"inline constexpr std::uint32_t k{prefix}DisplacedWord = 0x{int(carrier['displaced_word'], 16):08x}u;",
            f"inline constexpr std::uint32_t k{prefix}ContinuationWord = 0x{int(carrier['continuation_word'], 16):08x}u;",
            f"inline constexpr std::uint64_t k{prefix}StubOffset = 0x{cave['file_offset'] + cave['stub_offset']:x}ull;",
            f"inline constexpr std::uint64_t k{prefix}StockTrampolineOffset = 0x{cave['file_offset'] + cave['stock_trampoline_offset']:x}ull;",
            f"inline constexpr std::uint64_t k{prefix}ContinueOffset = 0x{continue_offset:x}ull;",
            f"inline constexpr std::uint64_t k{prefix}SlotOffset = 0x{carrier['slot']['probe_offset']:x}ull;",
            f"inline constexpr std::uint64_t k{prefix}CaveOffset = 0x{cave['file_offset']:x}ull;",
            f"inline constexpr std::uint64_t k{prefix}CaveCodeSize = 0x{cave['code_size']:x}ull;",
            f"inline constexpr std::uint64_t k{prefix}CaveSize = 0x{cave['size']:x}ull;",
            f"inline constexpr std::uint64_t k{prefix}CaveStampOffset = 0x{cave['stamp_offset']:x}ull;",
            f"inline constexpr std::uint32_t k{prefix}CaveCodeFnv1a32 = 0x{cave['crc_fnv1a32']:08x}u;",
            f"inline constexpr char k{prefix}CaveMagic[8] = {{{magic}}};",
            f"static_assert(k{prefix}StockTrampolineOffset != k{prefix}ContinueOffset,",
            f"              \"{carrier['name']} binding target is the cave trampoline, not site+4\");",
            "",
        ]
    def runner_table_row(carrier: dict) -> str:
        magic = ",".join("'" + char + "'" for char in carrier["cave"]["magic"])
        return (
            '    {"' + carrier["name"] + '", "' + carrier["hook"] + '", '
            + f'{carrier["entry"]}u, 0x{carrier["site_offset"]:x}ull, '
            + f'0x{carrier["cave"]["file_offset"]:x}ull, '
            + f'0x{carrier["slot"]["probe_offset"]:x}ull, '
            + f'0x{int(carrier["patched_word"], 16):08x}u, '
            + f'0x{int(carrier["displaced_word"], 16):08x}u, '
            + f'0x{int(carrier["continuation_word"], 16):08x}u, '
            + f'0x{carrier["cave"]["crc_fnv1a32"]:08x}u, '
            + "{" + magic + "}},"
        )
    runner_lines: list[str] = []
    for carrier in info["runner_carriers"]:
        prefix = carrier["prefix"]
        cave = carrier["cave"]
        magic = ",".join("'" + char + "'" for char in cave["magic"])
        continue_offset = int(carrier["continuation"], 16) - IMAGE_BASE
        runner_lines += [
            f"// CU-000176 runner hook entry {carrier['entry']}: {carrier['hook']} "
            f"(B14-C04 full-entry build-time carrier).",
            f"inline constexpr std::uint64_t k{prefix}SiteOffset = 0x{carrier['site_offset']:x}ull;",
            f"inline constexpr std::uint32_t k{prefix}SiteWord = 0x{int(carrier['patched_word'], 16):08x}u;",
            f"inline constexpr std::uint32_t k{prefix}DisplacedWord = 0x{int(carrier['displaced_word'], 16):08x}u;",
            f"inline constexpr std::uint32_t k{prefix}ContinuationWord = 0x{int(carrier['continuation_word'], 16):08x}u;",
            f"inline constexpr std::uint64_t k{prefix}StubOffset = 0x{cave['file_offset'] + cave['stub_offset']:x}ull;",
            f"inline constexpr std::uint64_t k{prefix}StockTrampolineOffset = 0x{cave['file_offset'] + cave['stock_trampoline_offset']:x}ull;",
            f"inline constexpr std::uint64_t k{prefix}ContinueOffset = 0x{continue_offset:x}ull;",
            f"inline constexpr std::uint64_t k{prefix}SlotOffset = 0x{carrier['slot']['probe_offset']:x}ull;",
            f"inline constexpr std::uint64_t k{prefix}CaveOffset = 0x{cave['file_offset']:x}ull;",
            f"inline constexpr std::uint64_t k{prefix}CaveCodeSize = 0x{cave['code_size']:x}ull;",
            f"inline constexpr std::uint64_t k{prefix}CaveSize = 0x{cave['size']:x}ull;",
            f"inline constexpr std::uint64_t k{prefix}CaveStampOffset = 0x{cave['stamp_offset']:x}ull;",
            f"inline constexpr std::uint32_t k{prefix}CaveCodeFnv1a32 = 0x{cave['crc_fnv1a32']:08x}u;",
            f"inline constexpr char k{prefix}CaveMagic[8] = {{{magic}}};",
            f"static_assert(k{prefix}StockTrampolineOffset != k{prefix}ContinueOffset,",
            f"              \"{carrier['name']} binding target is the cave trampoline, not site+4\");",
            "",
        ]
    lines = [
        "// Generated by porting/src/probe/tools/patch_app_buildtime.py -- DO NOT EDIT.",
        "//",
        "// Static evidence of the build-time app patch: the probe never writes code,",
        "// it only publishes function pointers into the __crprobe_slots and",
        "// __crprobe_local __DATA sections, plus the __J_W tail slot reserved by",
        "// this tool. Regenerate by re-running the tool against the same input app;",
        "// the values are asserted at runtime before any slot is written (site word",
        "// + cave stamp + FNV-1a code hash).",
        "//",
        "// H-B adds the EXTRA BattlePage click carrier: site 0x383848 (stub at",
        "// entry+4), cave 51 0x101367980, slot 0x101609AA8. The first two",
        "// carriers remain the authority/setter pair described above.",
        "#pragma once",
        "",
        "#include <cstdint>",
        "",
        "namespace crprobe {",
        "namespace buildtime_patch {",
        "",
        f"inline constexpr std::uint32_t kSchema = {info['schema']}u;",
        f"inline constexpr std::uint64_t kImageBase = 0x{IMAGE_BASE:x}ull;",
        f"inline constexpr std::uint64_t kNormalStartLoginStateRootOffset = 0x{LOGIN_STATE_ROOT:x}ull;",
        "",
        "// Entry patches (4-byte PC-relative b into the __TEXT code cave).",
        f"inline constexpr std::uint64_t kAuthoritySiteOffset = 0x{AUTHORITY_SITE:x}ull;",
        f"inline constexpr std::uint32_t kAuthoritySiteWord = 0x{info['authority_site_word']:08x}u;",
        f"inline constexpr std::uint64_t kAuthorityStubOffset = 0x{CAVE_OFFSET + CAVE_AUTHORITY_OFF:x}ull;",
        f"inline constexpr std::uint64_t kAuthoritySlotOffset = 0x{SLOT_AUTHORITY - IMAGE_BASE:x}ull;",
        f"inline constexpr std::uint64_t kAuthorityContinuationOffset = 0x{AUTHORITY_CONTINUATION:x}ull;",
        f"inline constexpr std::uint64_t kAuthorityZeroTargetOffset = 0x{AUTHORITY_ZERO_TARGET:x}ull;",
        f"inline constexpr std::uint64_t kSetterSiteOffset = 0x{SETTER_SITE:x}ull;",
        f"inline constexpr std::uint32_t kSetterSiteWord = 0x{info['setter_site_word']:08x}u;",
        f"inline constexpr std::uint64_t kSetterStubOffset = 0x{CAVE_OFFSET + CAVE_SETTER_OFF:x}ull;",
        f"inline constexpr std::uint64_t kSetterSlotOffset = 0x{SLOT_SETTER - IMAGE_BASE:x}ull;",
        f"inline constexpr std::uint64_t kSetterContinuationOffset = 0x{SETTER_CONTINUATION:x}ull;",
        f"inline constexpr std::uint64_t kBattleSiteOffset = 0x{BATTLE_SITE:x}ull;",
        f"inline constexpr std::uint64_t kBattleStubSiteOffset = 0x{BATTLE_STUB_SITE:x}ull;",
        f"inline constexpr std::uint32_t kBattleSiteWord = 0x{info['battle_site_word']:08x}u;",
        f"inline constexpr std::uint64_t kBattleStubOffset = 0x{BATTLE_CAVE_OFFSET:x}ull;",
        f"inline constexpr std::uint64_t kBattleSlotOffset = 0x{BATTLE_SLOT - IMAGE_BASE:x}ull;",
        f"inline constexpr std::uint64_t kBattleContinuationOffset = 0x{BATTLE_CONTINUATION:x}ull;",
        f"inline constexpr std::uint32_t kBattleDisplacedWord = 0x{BATTLE_DISPLACED_WORD:08x}u;",
        "",
        "// Cold-home update carrier (C03-B): site 0x36EBC8, its own cave and the",
        "// third __crprobe_slots entry.  Binding target and continuation are",
        "// SEPARATE: bind kColdHomeUpdateStockTrampolineOffset, never site+4.",
        f"inline constexpr std::uint64_t kColdHomeUpdateSiteOffset = 0x{COLD_HOME_SITE:x}ull;",
        f"inline constexpr std::uint32_t kColdHomeUpdateSiteWord = 0x{info['cold_home_site_word']:08x}u;",
        f"inline constexpr std::uint32_t kColdHomeUpdateDisplacedWord = 0x{COLD_HOME_DISPLACED_WORD:08x}u;",
        f"inline constexpr std::uint64_t kColdHomeUpdateStubOffset = 0x{COLD_HOME_CAVE_OFFSET + COLD_HOME_STUB_OFF:x}ull;",
        f"inline constexpr std::uint64_t kColdHomeUpdateStockTrampolineOffset = 0x{COLD_HOME_CAVE_OFFSET + COLD_HOME_STOCK_TRAMPOLINE_OFF:x}ull;",
        f"inline constexpr std::uint64_t kColdHomeUpdateContinueOffset = 0x{COLD_HOME_CONTINUATION:x}ull;",
        f"inline constexpr std::uint64_t kColdHomeUpdateSlotOffset = 0x{SLOT_COLD_HOME - IMAGE_BASE:x}ull;",
        "",
        "// Code cave (__TEXT alignment padding after __oslogstring).",
        f"inline constexpr std::uint64_t kCaveOffset = 0x{CAVE_OFFSET:x}ull;",
        f"inline constexpr std::uint64_t kCaveCodeSize = 0x{CAVE_CODE_SIZE:x}ull;",
        f"inline constexpr std::uint64_t kCaveSize = 0x{CAVE_SIZE:x}ull;",
        f"inline constexpr std::uint32_t kCaveCodeFnv1a32 = 0x{info['cave_crc']:08x}u;",
        "inline constexpr char kCaveMagic[8] = {'C','R','P','A','T','C','H','1'};",
        "// EXTRA BattlePage click carrier cave (cave 51, __TEXT tail).",
        f"inline constexpr std::uint64_t kBattleCaveOffset = 0x{BATTLE_CAVE_OFFSET:x}ull;",
        f"inline constexpr std::uint64_t kBattleCaveCodeSize = 0x{BATTLE_CAVE_CODE_SIZE:x}ull;",
        f"inline constexpr std::uint64_t kBattleCaveSize = 0x{BATTLE_CAVE_SIZE:x}ull;",
        "// The stamp lives at an EXPLICIT offset. Never derive it from",
        "// kBattleCaveCodeSize: the two are independent, and deriving it made",
        "// the runtime read cave padding (H-B B1).",
        f"inline constexpr std::uint64_t kBattleCaveStampOffset = 0x{BATTLE_CAVE_STAMP_OFF:x}ull;",
        f"inline constexpr std::uint32_t kBattleCaveCodeFnv1a32 = 0x{info['battle_cave_crc']:08x}u;",
        "inline constexpr char kBattleCaveMagic[8] = {'C','R','P','B','A','T','L','1'};",
        "// Cold-home update carrier cave (__TEXT tail after the S-D local cave).",
        f"inline constexpr std::uint64_t kColdHomeCaveOffset = 0x{COLD_HOME_CAVE_OFFSET:x}ull;",
        f"inline constexpr std::uint64_t kColdHomeCaveCodeSize = 0x{COLD_HOME_CAVE_CODE_SIZE:x}ull;",
        f"inline constexpr std::uint64_t kColdHomeCaveSize = 0x{COLD_HOME_CAVE_SIZE:x}ull;",
        f"inline constexpr std::uint64_t kColdHomeCaveStampOffset = 0x{COLD_HOME_CAVE_STAMP_OFF:x}ull;",
        f"inline constexpr std::uint32_t kColdHomeCaveCodeFnv1a32 = 0x{info['cold_home_cave_crc']:08x}u;",
        "inline constexpr char kColdHomeCaveMagic[8] = {'C','R','C','O','L','D','0','1'};",
        "// Binding target and continuation must never be confused.",
        "static_assert(kColdHomeUpdateStockTrampolineOffset != kColdHomeUpdateContinueOffset,",
        "              \"cold-home binding target is the cave trampoline, not site+4\");",
        "",
        "// Owner-update carrier (B01 CU-000227/228): the only client `bl` target",
        "// from the module-update tail (0x17b98 -> 0x4113d0), its own cave and the",
        "// __J_W slot after the BattlePage slot. Bind the stock trampoline; site+4",
        "// is only the continuation.",
        f"inline constexpr std::uint64_t kOwnerUpdateSiteOffset = 0x{OWNER_SITE:x}ull;",
        f"inline constexpr std::uint32_t kOwnerUpdateSiteWord = 0x{info['owner_site_word']:08x}u;",
        f"inline constexpr std::uint32_t kOwnerUpdateDisplacedWord = 0x{OWNER_DISPLACED_WORD:08x}u;",
        f"inline constexpr std::uint32_t kOwnerUpdateContinuationWord = 0x{OWNER_CONTINUATION_WORD:08x}u;",
        f"inline constexpr std::uint64_t kOwnerUpdateStubOffset = 0x{OWNER_CAVE_OFFSET + OWNER_STUB_OFF:x}ull;",
        f"inline constexpr std::uint64_t kOwnerUpdateStockTrampolineOffset = 0x{OWNER_CAVE_OFFSET + OWNER_STOCK_TRAMPOLINE_OFF:x}ull;",
        f"inline constexpr std::uint64_t kOwnerUpdateContinueOffset = 0x{OWNER_CONTINUATION:x}ull;",
        f"inline constexpr std::uint64_t kOwnerUpdateSlotOffset = 0x{OWNER_SLOT - IMAGE_BASE:x}ull;",
        f"inline constexpr std::uint64_t kOwnerUpdateCallerOffset = 0x{OWNER_CALLER_SITE:x}ull;",
        "// Owner-update cave (__TEXT tail after CRCOLD01).",
        f"inline constexpr std::uint64_t kOwnerUpdateCaveOffset = 0x{OWNER_CAVE_OFFSET:x}ull;",
        f"inline constexpr std::uint64_t kOwnerUpdateCaveCodeSize = 0x{OWNER_CAVE_CODE_SIZE:x}ull;",
        f"inline constexpr std::uint64_t kOwnerUpdateCaveSize = 0x{OWNER_CAVE_SIZE:x}ull;",
        f"inline constexpr std::uint64_t kOwnerUpdateCaveStampOffset = 0x{OWNER_CAVE_STAMP_OFF:x}ull;",
        f"inline constexpr std::uint32_t kOwnerUpdateCaveCodeFnv1a32 = 0x{info['owner_cave_crc']:08x}u;",
        "inline constexpr char kOwnerUpdateCaveMagic[8] = {'C','R','O','W','N','E','R','1'};",
        "static_assert(kOwnerUpdateStockTrampolineOffset != kOwnerUpdateContinueOffset,",
        "              \"owner-update binding target is the cave trampoline, not site+4\");",
        "",
        "// Offline-indicator show-site carrier (B21-C01 CU-000289/290): the one",
        "// direct `bl` to the stock show leaf is retargeted to its own cave. The",
        "// site stays a BL so x30 remains site+4; a zero slot runs the stock",
        "// leaf, an armed slot tail-calls the probe body with x0=root.",
        f"inline constexpr std::uint64_t kOfflineShowSiteOffset = 0x{OFFLINE_SHOW_SITE:x}ull;",
        f"inline constexpr std::uint32_t kOfflineShowSiteWord = 0x{info['offline_show_site_word']:08x}u;",
        f"inline constexpr std::uint32_t kOfflineShowStockBlWord = 0x{OFFLINE_SHOW_STOCK_WORD:08x}u;",
        f"inline constexpr std::uint64_t kOfflineShowStockTargetOffset = 0x{OFFLINE_SHOW_STOCK_TARGET:x}ull;",
        f"inline constexpr std::uint64_t kOfflineShowStubOffset = 0x{OFFLINE_SHOW_CAVE_OFFSET + OFFLINE_SHOW_STUB_OFF:x}ull;",
        f"inline constexpr std::uint64_t kOfflineShowSlotOffset = 0x{OFFLINE_SHOW_SLOT - IMAGE_BASE:x}ull;",
        f"inline constexpr std::uint64_t kOfflineShowCaveOffset = 0x{OFFLINE_SHOW_CAVE_OFFSET:x}ull;",
        f"inline constexpr std::uint64_t kOfflineShowCaveCodeSize = 0x{OFFLINE_SHOW_CAVE_CODE_SIZE:x}ull;",
        f"inline constexpr std::uint64_t kOfflineShowCaveSize = 0x{OFFLINE_SHOW_CAVE_SIZE:x}ull;",
        f"inline constexpr std::uint64_t kOfflineShowCaveStampOffset = 0x{OFFLINE_SHOW_CAVE_STAMP_OFF:x}ull;",
        f"inline constexpr std::uint32_t kOfflineShowCaveCodeFnv1a32 = 0x{info['offline_show_cave']['crc_fnv1a32']:08x}u;",
        "inline constexpr char kOfflineShowCaveMagic[8] = {'C','R','O','F','F','S','H','1'};",
        "static_assert(kOfflineShowStubOffset != kOfflineShowSiteOffset,",
        "              \"offline-show binding target is the cave stub, not the site\");",
        *command_lines,
        *home_lines,
        *runner_lines,
        "// CU-000176 runner hook table (Android cr_replay_probe.cpp:9194-9219).",
        "// Entries 1,2,4,5,6,7,8 are these seven build-time carriers; entry 3 is",
        "// kSetterSiteOffset and entry 9 is the B01 native-step carrier.",
        f"inline constexpr std::uint64_t kRunnerCaveBase = 0x{RUNNER_CAVE_BASE:x}ull;",
        f"inline constexpr std::uint64_t kRunnerSlotBase = 0x{RUNNER_SLOT_BASE:x}ull;",
        f"inline constexpr std::uint32_t kRunnerCarrierCount = {len(RUNNER_CARRIERS)}u;",
        f"inline constexpr std::uint64_t kRunnerCaveCodeSize = 0x{RUNNER_CAVE_CODE_SIZE:x}ull;",
        f"inline constexpr std::uint64_t kRunnerCaveStampOffset = 0x{RUNNER_CAVE_STAMP_OFF:x}ull;",
        f"inline constexpr std::uint64_t kRunnerStockTrampolineOffset = 0x{RUNNER_STOCK_TRAMPOLINE_OFF:x}ull;",
        "struct RunnerHookCarrier {",
        "  const char *name;",
        "  const char *hook;",
        "  std::uint32_t entry;",
        "  std::uint64_t site_offset;",
        "  std::uint64_t cave_offset;",
        "  std::uint64_t slot_offset;",
        "  std::uint32_t site_word;",
        "  std::uint32_t displaced_word;",
        "  std::uint32_t continuation_word;",
        "  std::uint32_t cave_code_fnv1a32;",
        "  char magic[8];",
        "};",
        "inline constexpr RunnerHookCarrier kRunnerHookCarriers[] = {",
        *[runner_table_row(carrier) for carrier in info["runner_carriers"]],
        "};",
        "",
        "",
        "",
        "// S-D local-engine install: one writable dispatch slot and one cave.",
        f"inline constexpr std::uint64_t kLocalSlotOffset = 0x{LOCAL_SLOT_VMADDR - IMAGE_BASE:x}ull;",
        f"inline constexpr std::uint64_t kLocalCaveOffset = 0x{LOCAL_CAVE_OFFSET:x}ull;",
        f"inline constexpr std::uint64_t kLocalCaveCodeSize = 0x{LOCAL_CAVE_CODE_SIZE:x}ull;",
        f"inline constexpr std::uint64_t kLocalCaveSize = 0x{LOCAL_CAVE_SIZE:x}ull;",
        "// 0 = no stock-replay trampoline: the AI deck body replaces the gate.",
        f"inline constexpr std::uint64_t kLocalTrampolineOffset = 0x{LOCAL_TRAMPOLINE_OFF:x}ull;",
        f"inline constexpr std::uint32_t kLocalCaveCodeFnv1a32 = 0x{info['local_cave_crc']:08x}u;",
        "inline constexpr char kLocalCaveMagic[8] = {'C','R','L','O','C','A','L','1'};",
        "",
        "struct LocalEngineSite {",
        "  const char *name;",
        "  std::uint64_t offset;",
        "  std::uint32_t word;",
        "};",
        f"inline constexpr std::uint32_t kLocalSiteCount = {len(LOCAL_SITES)}u;",
        "inline constexpr LocalEngineSite kLocalSites[] = {",
        *[
            f'    {{"{name}", 0x{site:x}ull, 0x{word:08x}u}},'
            for name, site, word in LOCAL_SITES
        ],
        "};",
        "",
        "// Input identity of the pinned app this table was generated from.",
        f'inline constexpr char kInputSha256[] = "{info["input_sha256"]}";',
        f'inline constexpr char kPatchedSha256[] = "{info["patched_sha256"]}";',
        "",
        "}  // namespace buildtime_patch",
        "}  // namespace crprobe",
        "",
    ]
    path.write_text("\n".join(lines))


def emit_manifest(path: Path, info: dict) -> None:
    path.write_text(json.dumps(info, indent=2, sort_keys=True) + "\n")


# --------------------------------------------------------------------------
# Patching
# --------------------------------------------------------------------------
def validate_patch_allocations(records: list[dict]) -> None:
    """Reject ambiguous ownership; section/table containers are not leaves.

    A producer row appended by more than one consumer is the same reservation,
    not a double booking: identical (kind, name, va, size) rows collapse before
    the overlap scan even when the owner label differs. Distinct rows covering
    the same bytes still fail.
    """
    unique: list[dict] = []
    seen = set()
    for row in records:
        key = (row.get("kind"), row.get("name"), row["va"], row["size"])
        if key in seen:
            continue
        seen.add(key)
        unique.append(row)
    ordered = sorted(unique, key=lambda row: row["va"])
    for row in ordered:
        if row["size"] <= 0 or row["va"] < 0 or row["va"] + row["size"] > 1 << 64:
            fail(f"invalid allocation: {row['name']}")
    for left, right in zip(ordered, ordered[1:]):
        if left["va"] + left["size"] > right["va"]:
            fail(f"allocation overlap: {left['name']} / {right['name']}")


def patch_allocation_contract() -> list[dict]:
    """Shared PA/T3/tool-owned reservation contract in this tool's manifest.

    A reservation is not evidence that its patch was applied or its hook ran.
    Derive all intervals from the producers, never a parallel address ledger.
    The combat kRows table (patch_combat_carrier.py) and the B01 native-step
    carrier (patch_native_step.py) are existing tool-owned ranges: they are
    loaded from those producers so a new carrier cannot silently reuse them
    (the C03 request checked only coordination.json exclusive_va_ranges and
    missed exactly this table).
    """
    import importlib.util

    def load_tool(module_name: str, relative: str):
        path = Path(__file__).resolve().parents[3] / relative
        spec = importlib.util.spec_from_file_location(module_name, path)
        if spec is None or spec.loader is None:
            raise SystemExit(f"cannot load allocation source: {relative}")
        module = importlib.util.module_from_spec(spec)
        sys.modules[spec.name] = module
        spec.loader.exec_module(module)
        return module

    ring = load_tool("crprobe_allocation_telemetry", "tools/telemetry-3/scripts/patch_ring3.py")
    combat = load_tool("crprobe_allocation_combat", "src/probe/tools/patch_combat_carrier.py")
    native_step = load_tool("crprobe_allocation_native_step",
                            "src/probe/tools/patch_native_step.py")
    records = []
    seen = set()

    def add(owner, kind, name, va, size):
        key = (owner, kind, name, va, size)
        if key in seen:
            return
        seen.add(key)
        records.append(dict(owner=owner, kind=kind, name=name, va=va, size=size))

    for name, va, size in [("authority", SLOT_AUTHORITY, 8), ("setter", SLOT_SETTER, 8),
                           ("cold-home", SLOT_COLD_HOME, 8),
                           ("owner-update", OWNER_SLOT, 8),
                           ("local gate", LOCAL_SLOT_VMADDR, LOCAL_SLOT_SIZE),
                           ("BattlePage", BATTLE_SLOT, 8),
                           *[(carrier["name"], carrier["slot"], 8)
                             for carrier in COMMAND_CARRIERS],
                           *[(carrier["name"] + " home", carrier["slot"], 8)
                             for carrier in HOME_CARRIERS]]:
        add("PA", "slot", name, va, size)
    for name, va, size in [("authority/setter", CAVE_VMADDR, CAVE_SIZE),
                           ("local gate", LOCAL_CAVE_VMADDR, LOCAL_CAVE_SIZE),
                           ("BattlePage", BATTLE_CAVE_VMADDR, BATTLE_CAVE_SIZE),
                           ("cold-home", COLD_HOME_CAVE_VMADDR, COLD_HOME_CAVE_SIZE),
                           ("owner-update", OWNER_CAVE_VMADDR, OWNER_CAVE_SIZE),
                           *[(carrier["name"], carrier["cave_vmaddr"], carrier["size"])
                             for carrier in COMMAND_CARRIERS],
                           *[(carrier["name"] + " home", carrier["cave_vmaddr"], carrier["size"])
                             for carrier in HOME_CARRIERS]]:
        add("PA", "cave", name, va, size)
    for name, site in [("authority", AUTHORITY_SITE), ("setter", SETTER_SITE),
                       ("cold-home", COLD_HOME_SITE), ("BattlePage", BATTLE_STUB_SITE),
                       ("owner-update", OWNER_SITE),
                       *[(carrier["name"], carrier["site"])
                         for carrier in COMMAND_CARRIERS],
                       *[(carrier["name"] + " home", carrier["site"])
                         for carrier in HOME_CARRIERS]]:
        add("PA", "site", name, IMAGE_BASE + site, 4)
    for name, site, _ in LOCAL_SITES:
        add("PA", "site", name, IMAGE_BASE + site, 4)
    for carrier in RUNNER_CARRIERS:
        add("PA", "slot", carrier["name"], carrier["slot"], 8)
        add("PA", "cave", carrier["name"], carrier["cave_vmaddr"], carrier["size"])
        add("PA", "site", carrier["name"], IMAGE_BASE + carrier["site"], 4)
    # B21-C01 (CU-000289/290): the offline-indicator show site's own carrier.
    # One new leaf, one new 8-byte slot and the 4-byte call-site word. The
    # owner label is the batch that owns the new reservation; the range is
    # checked against PA/tool/T3 rows by validate_patch_allocations().
    add("B21", "slot", "offline-show", OFFLINE_SHOW_SLOT, 8)
    add("B21", "cave", "offline-show", OFFLINE_SHOW_CAVE_VMADDR, OFFLINE_SHOW_CAVE_SIZE)
    add("B21", "site", "offline-show", IMAGE_BASE + OFFLINE_SHOW_SITE, 4)
    # Existing tool-owned ranges: the accepted combat kRows table and the B01
    # native-step carrier. They are not in coordination.json exclusive_va_ranges;
    # the C03 request therefore double-booked combat rows 0..7.
    for row in combat.allocations():
        records.append(dict(owner="tool", kind=row["kind"], name=row["name"],
                            va=row["va"], size=row["size"]))
    for row in native_step.allocations():
        records.append(dict(owner="tool", kind=row["kind"], name=row["name"],
                            va=row["va"], size=row["size"]))
    add("T3", "slot", "special movement", ring.BODY_SLOT_VA, 8)
    add("T3", "cell", "emit cell", ring.CELL_VA, ring.CELL_BYTES)
    add("T3", "ring", "event ring", ring.RING_VA, ring.RING_BYTES)
    add("T3", "cave", "special body", ring.BODY_CAVE_VA, ring.CAVE_STRIDE)
    for row, (name, _, cave) in enumerate(ring.BODY_CALL_ROWS):
        add("T3", "slot", name, ring.BODY_SLOT_TABLE_VA + row * ring.BODY_SLOT_STRIDE, ring.BODY_SLOT_STRIDE)
        add("T3", "cave", name + " body", ring.CAVE_BASE_VA + cave * ring.CAVE_STRIDE, ring.CAVE_STRIDE)
    for name, va, _, index, _ in ring.SITES:
        add("T3", "site", name, va + 4, 4)
        add("T3", "cave", name + " recorder", ring.CAVE_BASE_VA + index * ring.CAVE_STRIDE, ring.CAVE_STRIDE)
    for name, va, _ in ring.FLOW_GATES:
        add("T3", "site", name, va, 4)
    validate_patch_allocations(records)
    return records


def patch_binary(source: bytes, *, app_path: str) -> tuple[bytes, dict]:
    allocation_contract = patch_allocation_contract()
    macho = parse_macho(source)
    text = macho.segment("__TEXT")
    data = macho.segment("__DATA")

    if text.vmaddr != IMAGE_BASE:
        fail(f"__TEXT vmaddr {text.vmaddr:#x} != {IMAGE_BASE:#x}")
    if text.fileoff != 0:
        fail(f"__TEXT fileoff {text.fileoff:#x} != 0 (image offsets would not equal file offsets)")
    if text.initprot & 0x4 == 0:
        fail("__TEXT is not executable")

    # 1) site bytes must be the stock prologues (static evidence)
    expect_site(source, AUTHORITY_SITE, AUTHORITY_PROLOGUE)
    expect_site(source, SETTER_SITE, SETTER_PROLOGUE)
    if struct.unpack_from("<I", source, AUTHORITY_SITE)[0] != struct.unpack_from("<I", AUTHORITY_PROLOGUE, 0)[0]:
        fail("authority site word mismatch")
    authority_cbz = struct.unpack_from("<I", source, AUTHORITY_SITE + 4)[0]
    if (authority_cbz & 0xFF000000) != 0xB4000000:
        fail(f"authority site+4 is not CBZ: {authority_cbz:#x}")
    cbz_delta = ((authority_cbz >> 5) & 0x7FFFF)
    if cbz_delta & (1 << 18):
        cbz_delta -= 1 << 19
    cbz_target = (AUTHORITY_SITE + 4) + cbz_delta * 4
    if cbz_target != AUTHORITY_ZERO_TARGET:
        fail(f"authority CBZ target {cbz_target:#x} != {AUTHORITY_ZERO_TARGET:#x}")

    # 1b) S-D local-engine entries: the first stock word is asserted verbatim.
    for name, site, first_word in LOCAL_SITES:
        actual = struct.unpack_from("<I", source, site)[0]
        if actual != first_word:
            fail(f"{name} site 0x{site:x} first word {actual:#010x} != {first_word:#010x}")
        if site % 4:
            fail(f"{name} site is not 4-byte aligned")
    # 1b-home) B11-C01 Home/clan carriers: entry word, site+4 and all fixed
    # allocation boundaries are asserted before any byte is written.
    for carrier in HOME_CARRIERS:
        name = carrier["name"]
        site = carrier["site"]
        if site % 4:
            fail(f"{name} site is not 4-byte aligned")
        actual = struct.unpack_from("<I", source, site)[0]
        if actual != carrier["displaced_word"]:
            fail(f"{name} site 0x{site:x} word {actual:#010x} "
                 f"!= {carrier['displaced_word']:#010x}")
        continuation_word = struct.unpack_from("<I", source, carrier["continuation"])[0]
        if continuation_word != carrier["continuation_word"]:
            fail(f"{name} site+4 0x{carrier['continuation']:x} word "
                 f"{continuation_word:#010x} != {carrier['continuation_word']:#010x}")
        if carrier["cave_vmaddr"] % 4:
            fail(f"{name} cave is not 4-byte aligned")
    for other_start, other_size, other_name in (
        (CAVE_VMADDR, CAVE_SIZE, "authority/setter cave"),
        (LOCAL_CAVE_VMADDR, LOCAL_CAVE_SIZE, "local cave"),
        (BATTLE_CAVE_VMADDR, BATTLE_CAVE_SIZE, "battle cave 51"),
        (COLD_HOME_CAVE_VMADDR, COLD_HOME_CAVE_SIZE, "cold-home cave"),
        (OWNER_CAVE_VMADDR, OWNER_CAVE_SIZE, "owner-update cave"),
        *[(carrier["cave_vmaddr"], carrier["size"], carrier["name"])
          for carrier in COMMAND_CARRIERS],
    ):
        if not (HOME_CARRIER_BASE_VMADDR + len(HOME_CARRIERS) * HOME_CAVE_SIZE <= other_start
                or HOME_CARRIER_BASE_VMADDR >= other_start + other_size):
            fail(f"home carrier cave range overlaps the {other_name}")

    # 1b) EXTRA BattlePage click carrier: entry prologue + displaced word
    expect_site(source, BATTLE_SITE, BATTLE_PROLOGUE)
    displaced = struct.unpack_from("<I", source, BATTLE_STUB_SITE)[0]
    if displaced != BATTLE_DISPLACED_WORD:
        fail(f"battle site+4 is not the expected stp: {displaced:#x} "
             f"(expected {BATTLE_DISPLACED_WORD:#x})")

    # 1c) Cold-home update carrier: one 4-byte entry word, replayed verbatim.
    expect_site(source, COLD_HOME_SITE, COLD_HOME_REPLAY)
    cold_home_word = struct.unpack_from("<I", source, COLD_HOME_SITE)[0]
    if cold_home_word != COLD_HOME_DISPLACED_WORD:
        fail(f"cold-home site 0x{COLD_HOME_SITE:x} word {cold_home_word:#010x} "
             f"!= {COLD_HOME_DISPLACED_WORD:#010x}")
    if COLD_HOME_SITE % 4:
        fail("cold-home site is not 4-byte aligned")
    # site+4 must be a real instruction in the same function (it is the
    # trampoline's `b` target, never a binding target).
    if struct.unpack_from("<I", source, COLD_HOME_CONTINUATION)[0] == 0:
        fail("cold-home site+4 is zero; the continuation is not code")

    # 1d) Owner-update carrier: the client entry word, its continuation and the
    # unique client call site are asserted verbatim before any byte is written.
    expect_site(source, OWNER_SITE, OWNER_REPLAY)
    if struct.unpack_from("<I", source, OWNER_SITE)[0] != OWNER_DISPLACED_WORD:
        fail("owner-update site word is not the pinned entry")
    if OWNER_SITE % 4:
        fail("owner-update site is not 4-byte aligned")
    if struct.unpack_from("<I", source, OWNER_CONTINUATION)[0] != OWNER_CONTINUATION_WORD:
        fail("owner-update site+4 is not the pinned stock instruction")
    caller_word = struct.unpack_from("<I", source, OWNER_CALLER_SITE)[0]
    if caller_word != OWNER_CALLER_BL:
        fail(f"owner-update caller 0x{OWNER_CALLER_SITE:x} word {caller_word:#010x} "
             f"!= {OWNER_CALLER_BL:#010x}")
    caller_target = IMAGE_BASE + OWNER_CALLER_SITE + (
        (((caller_word & 0x03FFFFFF) ^ 0x02000000) - 0x02000000) * 4)
    if caller_target != IMAGE_BASE + OWNER_SITE:
        fail(f"owner-update caller targets 0x{caller_target:x}, not 0x{IMAGE_BASE + OWNER_SITE:x}")

    # 1d2) Offline-indicator show site (B21-C01 CU-000289/290): the pinned
    # 28-byte show leaf is reached by exactly one direct BL. The word and its
    # target are asserted before the BL is retargeted to this carrier's cave.
    show_word = struct.unpack_from("<I", source, OFFLINE_SHOW_SITE)[0]
    if show_word != OFFLINE_SHOW_STOCK_WORD:
        fail(f"offline-show site 0x{OFFLINE_SHOW_SITE:x} word {show_word:#010x} "
             f"!= {OFFLINE_SHOW_STOCK_WORD:#010x}")
    if (show_word >> 26) != 0x25:
        fail(f"offline-show site is not a BL: {show_word:#010x}")
    if OFFLINE_SHOW_SITE % 4:
        fail("offline-show site is not 4-byte aligned")
    show_target = IMAGE_BASE + OFFLINE_SHOW_SITE + (
        (((show_word & 0x03FFFFFF) ^ 0x02000000) - 0x02000000) * 4)
    if show_target != IMAGE_BASE + OFFLINE_SHOW_STOCK_TARGET:
        fail(f"offline-show site targets 0x{show_target:x}, "
             f"not 0x{IMAGE_BASE + OFFLINE_SHOW_STOCK_TARGET:x}")

    # 1e) Command-lifecycle carriers (B03): the entry/body word, site+4 and
    # the slot/cave reservations are asserted verbatim against the pinned
    # input before a single byte is written. Card/ability are the stock
    # virtual-dispatch entries; submit is the body start after the entry's
    # null-owner gate.
    for carrier in COMMAND_CARRIERS:
        name = carrier["name"]
        site = carrier["site"]
        if site % 4:
            fail(f"{name} site is not 4-byte aligned")
        actual = struct.unpack_from("<I", source, site)[0]
        if actual != carrier["displaced_word"]:
            fail(f"{name} site 0x{site:x} word {actual:#010x} "
                 f"!= {carrier['displaced_word']:#010x}")
        continuation_word = struct.unpack_from("<I", source, carrier["continuation"])[0]
        if continuation_word != carrier["continuation_word"]:
            fail(f"{name} site+4 0x{carrier['continuation']:x} word "
                 f"{continuation_word:#010x} != {carrier['continuation_word']:#010x}")

    # 2) cave must be inside __TEXT, outside every section, and all zero
    if not text.contains_vm(CAVE_VMADDR, CAVE_SIZE):
        fail("code cave is outside __TEXT")
    for segment in macho.segments:
        for section in segment.sections:
            if section.contains(CAVE_VMADDR, CAVE_SIZE):
                fail(f"code cave overlaps {section.segname.decode()},{section.sectname.decode()}")
    cave_span = source[CAVE_OFFSET:CAVE_OFFSET + CAVE_SIZE]
    if any(cave_span):
        fail("code cave is not zero-filled in the input")

    # 2b) S-D local cave: same padding page, outside every section, all zero.
    if not text.contains_vm(LOCAL_CAVE_VMADDR, LOCAL_CAVE_SIZE):
        fail("local code cave is outside __TEXT")
    for segment in macho.segments:
        for section in segment.sections:
            if section.contains(LOCAL_CAVE_VMADDR, LOCAL_CAVE_SIZE):
                fail(f"local cave overlaps {section.segname.decode()},{section.sectname.decode()}")
    local_cave_span = source[LOCAL_CAVE_OFFSET:LOCAL_CAVE_OFFSET + LOCAL_CAVE_SIZE]
    if any(local_cave_span):
        fail("local code cave is not zero-filled in the input")

    # 2c) S-D dispatch slot: an unused zero-fill gap between __bss and __common.
    if not data.contains_vm(LOCAL_SLOT_VMADDR, LOCAL_SLOT_SIZE):
        fail("local slot range is outside __DATA")
    for section in data.sections:
        if section.contains(LOCAL_SLOT_VMADDR, LOCAL_SLOT_SIZE):
            fail(f"local slot overlaps {section.sectname.decode()}")
    if macho.section("__DATA", LOCAL_SECTION_NAME) is not None:
        fail(f"{LOCAL_SECTION_NAME} already exists; input is already patched")
    if data.filesize >= (LOCAL_SLOT_VMADDR - data.vmaddr):
        fail("local slot range is file-backed, expected a zero-fill tail")

    # 2d) B11-C01 Home/clan caves and slots: inside the right segments, outside
    # every declared section, zero-filled (caves) or zero-fill tails (slots).
    for carrier in HOME_CARRIERS:
        start = carrier["cave_vmaddr"]
        if not text.contains_vm(start, carrier["size"]):
            fail(f"{carrier['name']} cave is outside __TEXT")
        for segment in macho.segments:
            for section in segment.sections:
                if section.contains(start, carrier["size"]):
                    fail(f"{carrier['name']} cave overlaps "
                         f"{section.segname.decode()},{section.sectname.decode()}")
        span = source[carrier["cave_offset"]:carrier["cave_offset"] + carrier["size"]]
        if any(span):
            fail(f"{carrier['name']} cave is not zero-filled in the input")
    for name, addr, size in HOME_SECTIONS:
        if not data.contains_vm(addr, size):
            fail(f"{name} range is outside __DATA")
        for section in data.sections:
            if section.contains(addr, size):
                fail(f"{name} range overlaps {section.sectname.decode()}")
        if macho.section("__DATA", name) is not None:
            fail(f"{name} already exists; input is already patched")
        if data.filesize >= (addr - data.vmaddr):
            fail(f"{name} range is file-backed, expected a zero-fill tail")
        if size % 8 or addr % 8:
            fail(f"{name} must be 8-byte aligned")
    if [carrier["slot"] for carrier in HOME_CARRIERS] != [
            0x1015BF250, 0x1015BF258, 0x1015BF268, 0x1015BF270, 0x1015BF278]:
        fail("home carrier slot order does not match the leader allocation")

    # 3) slot section must fit the zero-fill tail of __DATA without overlap
    if not data.contains_vm(DATA_TAIL_START, SLOT_SIZE):
        fail("slot range is outside __DATA")
    if data.vmaddr + data.vmsize - (DATA_TAIL_START + SLOT_SIZE) < 0:
        fail("slot range overruns __DATA")
    for section in data.sections:
        if section.contains(DATA_TAIL_START, SLOT_SIZE):
            fail(f"slot range overlaps {section.sectname.decode()}")
    if DATA_TAIL_START + SLOT_SIZE > data.vmaddr + data.vmsize:
        fail("slot range exceeds __DATA vmsize")
    if macho.section("__DATA", NEW_SECTION_NAME) is not None:
        fail(f"{NEW_SECTION_NAME} already exists; input is already patched")
    if data.filesize >= (DATA_TAIL_START - data.vmaddr):
        fail("slot range is file-backed, expected a zero-fill tail")
    # A3: the third slot is the existing section's zero-fill tail.  It is the
    # 8 bytes at 0x101603FF8..0x101604000, all zero in the pinned input and
    # outside every declared section (asserted above over the whole 24 bytes).
    if SLOT_COLD_HOME + 8 != DATA_TAIL_START + SLOT_SIZE:
        fail("cold-home slot is not the last 8 bytes of __crprobe_slots")
    cold_home_slot_delta = SLOT_COLD_HOME - data.vmaddr
    if cold_home_slot_delta < data.filesize:
        fail("cold-home slot is file-backed, expected the __DATA zero-fill tail")

    # 3b) EXTRA BattlePage cave 51: inside __TEXT, outside every section, all
    # zero, and disjoint from patch_ring3's used caves 0..34 and the PA cave.
    if not text.contains_vm(BATTLE_CAVE_VMADDR, BATTLE_CAVE_SIZE):
        fail("battle cave is outside __TEXT")
    if BATTLE_CAVE_VMADDR < 0x101367180:
        fail("battle cave overlaps the used telemetry-3 caves 0..34")
    if not (BATTLE_CAVE_VMADDR + BATTLE_CAVE_SIZE <= CAVE_VMADDR
            or BATTLE_CAVE_VMADDR >= CAVE_VMADDR + CAVE_SIZE):
        fail("battle cave overlaps the authority/setter cave")
    for segment in macho.segments:
        for section in segment.sections:
            if section.contains(BATTLE_CAVE_VMADDR, BATTLE_CAVE_SIZE):
                fail(f"battle cave overlaps {section.segname.decode()},{section.sectname.decode()}")
    battle_cave_span = source[BATTLE_CAVE_OFFSET:BATTLE_CAVE_OFFSET + BATTLE_CAVE_SIZE]
    if any(battle_cave_span):
        fail("battle cave is not zero-filled in the input")

    # 3c) EXTRA BattlePage slot: writable segment, outside every section, zero.
    battle_slot_segment = None
    for segment in macho.segments:
        if segment.contains_vm(BATTLE_SLOT, 8):
            battle_slot_segment = segment
            break
    if battle_slot_segment is None:
        fail("battle slot is outside every segment")
    if battle_slot_segment.initprot & 0x2 == 0:
        fail("battle slot segment is not writable")
    for segment in macho.segments:
        for section in segment.sections:
            if section.contains(BATTLE_SLOT, 8):
                fail(f"battle slot overlaps {section.segname.decode()},{section.sectname.decode()}")
    battle_slot_delta = BATTLE_SLOT - battle_slot_segment.vmaddr
    if battle_slot_delta >= battle_slot_segment.filesize:
        fail("battle slot is not file-backed; a runtime write needs a real zero tail")
    battle_slot_file = battle_slot_segment.fileoff + battle_slot_delta
    if any(source[battle_slot_file:battle_slot_file + 8]):
        fail("battle slot is not zero in the input")

    # 3d) Cold-home cave: inside __TEXT tail, outside every section, all zero,
    # and disjoint from the authority/setter cave, the local cave and cave 51.
    if not text.contains_vm(COLD_HOME_CAVE_VMADDR, COLD_HOME_CAVE_SIZE):
        fail("cold-home cave is outside __TEXT")
    for other_start, other_size, other_name in (
        (CAVE_VMADDR, CAVE_SIZE, "authority/setter cave"),
        (LOCAL_CAVE_VMADDR, LOCAL_CAVE_SIZE, "local cave"),
        (BATTLE_CAVE_VMADDR, BATTLE_CAVE_SIZE, "battle cave 51"),
    ):
        if not (COLD_HOME_CAVE_VMADDR + COLD_HOME_CAVE_SIZE <= other_start
                or COLD_HOME_CAVE_VMADDR >= other_start + other_size):
            fail(f"cold-home cave overlaps the {other_name}")
    for segment in macho.segments:
        for section in segment.sections:
            if section.contains(COLD_HOME_CAVE_VMADDR, COLD_HOME_CAVE_SIZE):
                fail(f"cold-home cave overlaps {section.segname.decode()},{section.sectname.decode()}")
    cold_home_span = source[COLD_HOME_CAVE_OFFSET:COLD_HOME_CAVE_OFFSET + COLD_HOME_CAVE_SIZE]
    if any(cold_home_span):
        fail("cold-home cave is not zero-filled in the input")

    # 3e) Owner-update cave: the __TEXT tail immediately after the cold-home
    # cave. Same gates: inside __TEXT, outside every section, zero, and
    # disjoint from every carrier already reserved by this tool.
    if not text.contains_vm(OWNER_CAVE_VMADDR, OWNER_CAVE_SIZE):
        fail("owner-update cave is outside __TEXT")
    for other_start, other_size, other_name in (
        (CAVE_VMADDR, CAVE_SIZE, "authority/setter cave"),
        (LOCAL_CAVE_VMADDR, LOCAL_CAVE_SIZE, "local cave"),
        (BATTLE_CAVE_VMADDR, BATTLE_CAVE_SIZE, "battle cave 51"),
        (COLD_HOME_CAVE_VMADDR, COLD_HOME_CAVE_SIZE, "cold-home cave"),
    ):
        if not (OWNER_CAVE_VMADDR + OWNER_CAVE_SIZE <= other_start
                or OWNER_CAVE_VMADDR >= other_start + other_size):
            fail(f"owner-update cave overlaps the {other_name}")
    for segment in macho.segments:
        for section in segment.sections:
            if section.contains(OWNER_CAVE_VMADDR, OWNER_CAVE_SIZE):
                fail(f"owner-update cave overlaps {section.segname.decode()},{section.sectname.decode()}")
    owner_cave_span = source[OWNER_CAVE_OFFSET:OWNER_CAVE_OFFSET + OWNER_CAVE_SIZE]
    if any(owner_cave_span):
        fail("owner-update cave is not zero-filled in the input")

    # 3f) Owner-update slot: the zero tail of __J_W after the T3 battle slot
    # and BODY_SLOT_VA. Writable, outside every section, file-backed and zero.
    owner_slot_segment = None
    for segment in macho.segments:
        if segment.contains_vm(OWNER_SLOT, 8):
            owner_slot_segment = segment
            break
    if owner_slot_segment is None:
        fail("owner-update slot is outside every segment")
    if owner_slot_segment.initprot & 0x2 == 0:
        fail("owner-update slot segment is not writable")
    for segment in macho.segments:
        for section in segment.sections:
            if section.contains(OWNER_SLOT, 8):
                fail(f"owner-update slot overlaps {section.segname.decode()},{section.sectname.decode()}")
    owner_slot_delta = OWNER_SLOT - owner_slot_segment.vmaddr
    if owner_slot_delta >= owner_slot_segment.filesize:
        fail("owner-update slot is not file-backed")
    owner_slot_file = owner_slot_segment.fileoff + owner_slot_delta
    if any(source[owner_slot_file:owner_slot_file + 8]):
        fail("owner-update slot is not zero in the input")

    # 3f2) B21-C01 offline-show cave and slot. The cave sits in the __TEXT
    # zero padding immediately before __oslogstring and immediately after the
    # B13 sixth cave. The slot is the 0x10 gap between __objc_data and __data
    # (outside every section, no chained-fixup location, file-backed, zero).
    if not text.contains_vm(OFFLINE_SHOW_CAVE_VMADDR, OFFLINE_SHOW_CAVE_SIZE):
        fail("offline-show cave is outside __TEXT")
    for other_start, other_size, other_name in (
        (CAVE_VMADDR, CAVE_SIZE, "authority/setter cave"),
        (LOCAL_CAVE_VMADDR, LOCAL_CAVE_SIZE, "local cave"),
        (BATTLE_CAVE_VMADDR, BATTLE_CAVE_SIZE, "battle cave 51"),
        (COLD_HOME_CAVE_VMADDR, COLD_HOME_CAVE_SIZE, "cold-home cave"),
        (OWNER_CAVE_VMADDR, OWNER_CAVE_SIZE, "owner-update cave"),
        *[(carrier["cave_vmaddr"], carrier["size"], carrier["name"] + " cave")
          for carrier in COMMAND_CARRIERS + HOME_CARRIERS + RUNNER_CARRIERS],
    ):
        if not (OFFLINE_SHOW_CAVE_VMADDR + OFFLINE_SHOW_CAVE_SIZE <= other_start
                or OFFLINE_SHOW_CAVE_VMADDR >= other_start + other_size):
            fail(f"offline-show cave overlaps the {other_name}")
    for segment in macho.segments:
        for section in segment.sections:
            if section.contains(OFFLINE_SHOW_CAVE_VMADDR, OFFLINE_SHOW_CAVE_SIZE):
                fail(f"offline-show cave overlaps {section.segname.decode()},{section.sectname.decode()}")
    offline_cave_span = source[OFFLINE_SHOW_CAVE_OFFSET:OFFLINE_SHOW_CAVE_OFFSET + OFFLINE_SHOW_CAVE_SIZE]
    if any(offline_cave_span):
        fail("offline-show cave is not zero-filled in the input")

    offline_slot_segment = None
    for segment in macho.segments:
        if segment.contains_vm(OFFLINE_SHOW_SLOT, 8):
            offline_slot_segment = segment
            break
    if offline_slot_segment is None:
        fail("offline-show slot is outside every segment")
    if offline_slot_segment.initprot & 0x2 == 0:
        fail("offline-show slot segment is not writable")
    if OFFLINE_SHOW_SLOT % 8:
        fail("offline-show slot is not 8-byte aligned")
    for segment in macho.segments:
        for section in segment.sections:
            if section.contains(OFFLINE_SHOW_SLOT, 8):
                fail(f"offline-show slot overlaps {section.segname.decode()},{section.sectname.decode()}")
    offline_slot_delta = OFFLINE_SHOW_SLOT - offline_slot_segment.vmaddr
    if offline_slot_delta >= offline_slot_segment.filesize:
        fail("offline-show slot is not file-backed")
    offline_slot_file = offline_slot_segment.fileoff + offline_slot_delta
    if any(source[offline_slot_file:offline_slot_file + 8]):
        fail("offline-show slot is not zero in the input")

    # 3g) Command-lifecycle caves/slots: __TEXT tail after CROWNER1 and
    # __J_W zero padding after the owner slot. Each cave is inside __TEXT,
    # outside every section, zero-filled and disjoint from every carrier
    # this tool already reserves; each slot is writable, outside every
    # section, file-backed and zero. The T3 ring begins at 0x10160A000.
    command_cave_spans = [
        (carrier["cave_vmaddr"], carrier["size"], carrier["name"] + " cave")
        for carrier in COMMAND_CARRIERS
    ]
    command_slot_files: dict[str, int] = {}
    command_slot_segments: dict[str, str] = {}
    for carrier in COMMAND_CARRIERS:
        name = carrier["name"]
        cave_start = carrier["cave_vmaddr"]
        cave_size = carrier["size"]
        if not text.contains_vm(cave_start, cave_size):
            fail(f"{name} cave is outside __TEXT")
        for other_start, other_size, other_name in (
            (CAVE_VMADDR, CAVE_SIZE, "authority/setter cave"),
            (LOCAL_CAVE_VMADDR, LOCAL_CAVE_SIZE, "local cave"),
            (BATTLE_CAVE_VMADDR, BATTLE_CAVE_SIZE, "battle cave 51"),
            (COLD_HOME_CAVE_VMADDR, COLD_HOME_CAVE_SIZE, "cold-home cave"),
            (OWNER_CAVE_VMADDR, OWNER_CAVE_SIZE, "owner-update cave"),
            *[span for span in command_cave_spans if span[2] != name + " cave"],
        ):
            if not (cave_start + cave_size <= other_start
                    or cave_start >= other_start + other_size):
                fail(f"{name} cave overlaps the {other_name}")
        for segment in macho.segments:
            for section in segment.sections:
                if section.contains(cave_start, cave_size):
                    fail(f"{name} cave overlaps "
                         f"{section.segname.decode()},{section.sectname.decode()}")
        cave_offset = carrier["cave_offset"]
        if any(source[cave_offset:cave_offset + cave_size]):
            fail(f"{name} cave is not zero-filled in the input")

        slot = carrier["slot"]
        slot_segment = None
        for segment in macho.segments:
            if segment.contains_vm(slot, 8):
                slot_segment = segment
                break
        if slot_segment is None:
            fail(f"{name} slot is outside every segment")
        if slot_segment.initprot & 0x2 == 0:
            fail(f"{name} slot segment is not writable")
        for segment in macho.segments:
            for section in segment.sections:
                if section.contains(slot, 8):
                    fail(f"{name} slot overlaps "
                         f"{section.segname.decode()},{section.sectname.decode()}")
        slot_delta = slot - slot_segment.vmaddr
        if slot_delta >= slot_segment.filesize:
            fail(f"{name} slot is not file-backed")
        slot_file = slot_segment.fileoff + slot_delta
        if any(source[slot_file:slot_file + 8]):
            fail(f"{name} slot is not zero in the input")
        command_slot_files[name] = slot_file
        command_slot_segments[name] = slot_segment.segname.rstrip(b"\0").decode()

    # 3h) CU-000176 runner-hook carriers: seven full-entry sites, their cave band
    # and the slot band. Each site word and site+4 word is asserted verbatim,
    # each cave is inside __TEXT, outside every section and zero-filled, and
    # each slot is the __DATA zero-fill gap (not file-backed) outside every
    # section. Ownership against the accepted combat/native-step tool ranges is
    # enforced by patch_allocation_contract() (below).
    runner_slot_segments = {}
    for carrier in RUNNER_CARRIERS:
        name = carrier["name"]
        site = carrier["site"]
        if site % 4:
            fail(f"{name} site is not 4-byte aligned")
        actual = struct.unpack_from("<I", source, site)[0]
        if actual != carrier["displaced_word"]:
            fail(f"{name} site 0x{site:x} word {actual:#010x} "
                 f"!= {carrier['displaced_word']:#010x}")
        continuation_word = struct.unpack_from("<I", source, carrier["continuation"])[0]
        if continuation_word != carrier["continuation_word"]:
            fail(f"{name} site+4 0x{carrier['continuation']:x} word "
                 f"{continuation_word:#010x} != {carrier['continuation_word']:#010x}")
        cave_start = carrier["cave_vmaddr"]
        cave_size = carrier["size"]
        if cave_start % RUNNER_CAVE_SIZE:
            fail(f"{name} cave is not 0x{RUNNER_CAVE_SIZE:x}-aligned")
        if not text.contains_vm(cave_start, cave_size):
            fail(f"{name} cave is outside __TEXT")
        for other_start, other_size, other_name in (
            (CAVE_VMADDR, CAVE_SIZE, "authority/setter cave"),
            (LOCAL_CAVE_VMADDR, LOCAL_CAVE_SIZE, "local cave"),
            (BATTLE_CAVE_VMADDR, BATTLE_CAVE_SIZE, "battle cave 51"),
            (COLD_HOME_CAVE_VMADDR, COLD_HOME_CAVE_SIZE, "cold-home cave"),
            (OWNER_CAVE_VMADDR, OWNER_CAVE_SIZE, "owner-update cave"),
            *[(c["cave_vmaddr"], c["size"], c["name"] + " cave")
              for c in RUNNER_CARRIERS if c["name"] != name],
        ):
            if not (cave_start + cave_size <= other_start
                    or cave_start >= other_start + other_size):
                fail(f"{name} cave overlaps the {other_name}")
        for segment in macho.segments:
            for section in segment.sections:
                if section.contains(cave_start, cave_size):
                    fail(f"{name} cave overlaps "
                         f"{section.segname.decode()},{section.sectname.decode()}")
        if any(source[carrier["cave_offset"]:carrier["cave_offset"] + cave_size]):
            fail(f"{name} cave is not zero-filled in the input")
        slot = carrier["slot"]
        if slot % 8:
            fail(f"{name} slot is not 8-byte aligned")
        if not data.contains_vm(slot, 8):
            fail(f"{name} slot range is outside __DATA")
        for section in data.sections:
            if section.contains(slot, 8):
                fail(f"{name} slot overlaps __DATA,{section.sectname.decode()}")
        if slot - data.vmaddr < data.filesize:
            fail(f"{name} slot is file-backed, expected the __thread_bss/__bss zero gap")
        runner_slot_segments[name] = "__DATA"
    if macho.section("__DATA", RUNNER_SECTION_NAME) is not None:
        fail(f"{RUNNER_SECTION_NAME} already exists; input is already patched")
    runner_section_size = len(RUNNER_CARRIERS) * 8
    if RUNNER_SLOT_BASE + runner_section_size > data.vmaddr + data.vmsize:
        fail("runner slot band overruns __DATA")
    if RUNNER_CAVE_BASE + len(RUNNER_CARRIERS) * RUNNER_CAVE_SIZE > IMAGE_BASE + text.filesize:
        fail("runner cave band is outside the __TEXT file bytes")

    cave = build_cave(CAVE_VMADDR)
    local_cave = build_local_cave(LOCAL_CAVE_VMADDR)
    battle_cave = build_battle_cave(BATTLE_CAVE_VMADDR)
    cold_home_cave = build_cold_home_cave(COLD_HOME_CAVE_VMADDR)
    owner_cave = build_owner_cave(OWNER_CAVE_VMADDR)
    offline_show_cave = build_offline_show_cave(OFFLINE_SHOW_CAVE_VMADDR)
    command_caves = [build_command_cave(carrier) for carrier in COMMAND_CARRIERS]
    home_caves = [build_home_cave(carrier) for carrier in HOME_CARRIERS]
    runner_caves = [build_command_cave(carrier) for carrier in RUNNER_CARRIERS]
    home_caves = [build_home_cave(carrier) for carrier in HOME_CARRIERS]
    authority_word = enc_b(IMAGE_BASE + AUTHORITY_SITE, CAVE_VMADDR + CAVE_AUTHORITY_OFF)
    setter_word = enc_b(IMAGE_BASE + SETTER_SITE, CAVE_VMADDR + CAVE_SETTER_OFF)
    battle_word = enc_b(IMAGE_BASE + BATTLE_STUB_SITE, BATTLE_CAVE_VMADDR)
    cold_home_word = enc_b(IMAGE_BASE + COLD_HOME_SITE,
                           COLD_HOME_CAVE_VMADDR + COLD_HOME_STUB_OFF)
    owner_word = enc_b(IMAGE_BASE + OWNER_SITE, OWNER_CAVE_VMADDR + OWNER_STUB_OFF)
    offline_show_word = enc_bl(IMAGE_BASE + OFFLINE_SHOW_SITE,
                               OFFLINE_SHOW_CAVE_VMADDR + OFFLINE_SHOW_STUB_OFF)
    command_words = [
        enc_b(IMAGE_BASE + carrier["site"],
              carrier["cave_vmaddr"] + carrier["stub_off"])
        for carrier in COMMAND_CARRIERS
    ]
    home_words = [
        enc_b(IMAGE_BASE + carrier["site"],
              carrier["cave_vmaddr"] + carrier["stub_off"])
        for carrier in HOME_CARRIERS
    ]
    runner_words = [
        enc_b(IMAGE_BASE + carrier["site"],
              carrier["cave_vmaddr"] + carrier["stub_off"])
        for carrier in RUNNER_CARRIERS
    ]
    local_words = [
        enc_b(IMAGE_BASE + site, LOCAL_CAVE_VMADDR + index * LOCAL_STUB_SIZE)
        for index, (_name, site, _word) in enumerate(LOCAL_SITES)
    ]

    patched = bytearray(source)

    def section_record(name: str, addr: int, size: int, align: int) -> bytes:
        return struct.pack(
            "<16s16sQQIIIIIIII",
            name.encode().ljust(16, b"\0"),
            b"__DATA".ljust(16, b"\0"),
            addr,
            size,
            0,               # offset (S_ZEROFILL -> no file bytes)
            align,
            0,               # reloff
            0,               # nreloc
            S_ZEROFILL,      # flags
            0, 0, 0,
        )

    # 4) grow the __DATA segment command by the zero-fill section records
    new_sections = [
        section_record(NEW_SECTION_NAME, DATA_TAIL_START, SLOT_SIZE, 3),
        section_record(LOCAL_SECTION_NAME, LOCAL_SLOT_VMADDR, LOCAL_SLOT_SIZE, 3),
        section_record(RUNNER_SECTION_NAME, RUNNER_SLOT_BASE, runner_section_size, 3),
        *[section_record(name, addr, size, 3) for name, addr, size in HOME_SECTIONS],
    ]
    added_bytes = sum(len(record) for record in new_sections)
    if any(len(record) != 80 for record in new_sections):
        fail("internal: section record is not 80 bytes")

    new_segment = bytearray(source[data.file_pos:data.file_pos + data.cmdsize])
    if len(new_segment) != 72 + 80 * data.nsects:
        fail("internal: unexpected __DATA command size")
    new_cmdsize = data.cmdsize + added_bytes
    struct.pack_into("<I", new_segment, 4, new_cmdsize)
    struct.pack_into("<I", new_segment, 64, data.nsects + len(new_sections))
    rebuilt = bytes(new_segment) + b"".join(new_sections)

    header_end_old = 32 + macho.sizeofcmds
    header_end_new = header_end_old + added_bytes
    first_section_file_offset = min(
        section.offset for segment in macho.segments for section in segment.sections if section.offset
    )
    if header_end_new > first_section_file_offset:
        fail(
            f"no room for the extra load commands "
            f"({header_end_new:#x} > first section file offset {first_section_file_offset:#x})"
        )

    head = bytearray(source[32:header_end_old])
    out = bytearray()
    consumed = 0
    for cmd, cmdsize, pos in macho.commands:
        rel = pos - 32
        if consumed < rel:
            out += head[consumed:rel]
            consumed = rel
        if pos == data.file_pos:
            out += rebuilt
        else:
            out += head[rel:rel + cmdsize]
        consumed = rel + cmdsize
    out += head[consumed:]
    if len(out) != macho.sizeofcmds + added_bytes:
        fail(f"internal: rebuilt load-command table is {len(out)} bytes")
    patched[32:header_end_old + added_bytes] = out
    struct.pack_into("<I", patched, 20, macho.sizeofcmds + added_bytes)

    # 5) code caves + entry branches
    patched[CAVE_OFFSET:CAVE_OFFSET + CAVE_SIZE] = cave
    patched[LOCAL_CAVE_OFFSET:LOCAL_CAVE_OFFSET + LOCAL_CAVE_SIZE] = local_cave
    struct.pack_into("<I", patched, AUTHORITY_SITE, authority_word)
    struct.pack_into("<I", patched, SETTER_SITE, setter_word)
    for (_name, site, _word), branch in zip(LOCAL_SITES, local_words):
        struct.pack_into("<I", patched, site, branch)

    patched[BATTLE_CAVE_OFFSET:BATTLE_CAVE_OFFSET + BATTLE_CAVE_SIZE] = battle_cave
    struct.pack_into("<I", patched, BATTLE_STUB_SITE, battle_word)
    patched[COLD_HOME_CAVE_OFFSET:COLD_HOME_CAVE_OFFSET + COLD_HOME_CAVE_SIZE] = cold_home_cave
    struct.pack_into("<I", patched, COLD_HOME_SITE, cold_home_word)
    patched[OWNER_CAVE_OFFSET:OWNER_CAVE_OFFSET + OWNER_CAVE_SIZE] = owner_cave
    struct.pack_into("<I", patched, OWNER_SITE, owner_word)
    patched[OFFLINE_SHOW_CAVE_OFFSET:OFFLINE_SHOW_CAVE_OFFSET + OFFLINE_SHOW_CAVE_SIZE] = offline_show_cave
    struct.pack_into("<I", patched, OFFLINE_SHOW_SITE, offline_show_word)
    for carrier, cave_bytes, branch in zip(COMMAND_CARRIERS, command_caves,
                                           command_words):
        start = carrier["cave_offset"]
        patched[start:start + carrier["size"]] = cave_bytes
        struct.pack_into("<I", patched, carrier["site"], branch)
    for carrier, cave_bytes, branch in zip(HOME_CARRIERS, home_caves, home_words):
        start = carrier["cave_offset"]
        patched[start:start + carrier["size"]] = cave_bytes
        struct.pack_into("<I", patched, carrier["site"], branch)
    for carrier, cave_bytes, branch in zip(RUNNER_CARRIERS, runner_caves,
                                           runner_words):
        start = carrier["cave_offset"]
        patched[start:start + carrier["size"]] = cave_bytes
        struct.pack_into("<I", patched, carrier["site"], branch)

    # 6) re-parse the result and assert the edit landed exactly as intended
    check = parse_macho(bytes(patched))
    if check.ncmds != macho.ncmds:
        fail("resulting ncmds changed")
    if check.sizeofcmds != macho.sizeofcmds + added_bytes:
        fail("resulting sizeofcmds is not +%d" % added_bytes)
    check_data = check.segment("__DATA")
    if check_data.nsects != data.nsects + len(new_sections):
        fail("resulting __DATA nsects is not +%d" % len(new_sections))
    added = check.section("__DATA", NEW_SECTION_NAME)
    if added is None:
        fail("new __DATA section missing from the result")
    if (added.addr, added.size, added.offset, added.align, added.flags) != (
            DATA_TAIL_START, SLOT_SIZE, 0, 3, S_ZEROFILL):
        fail(f"new __DATA section fields are wrong: {added}")
    local_added = check.section("__DATA", LOCAL_SECTION_NAME)
    if local_added is None:
        fail("local __DATA section missing from the result")
    if (local_added.addr, local_added.size, local_added.offset, local_added.align,
            local_added.flags) != (LOCAL_SLOT_VMADDR, LOCAL_SLOT_SIZE, 0, 3, S_ZEROFILL):
        fail(f"local __DATA section fields are wrong: {local_added}")
    for name, addr, size in HOME_SECTIONS:
        home_added = check.section("__DATA", name)
        if home_added is None:
            fail(f"{name} missing from the result")
        if (home_added.addr, home_added.size, home_added.offset, home_added.align,
                home_added.flags) != (addr, size, 0, 3, S_ZEROFILL):
            fail(f"{name} fields are wrong: {home_added}")
    if check.segment("__DATA").vmsize != data.vmsize or check.segment("__DATA").filesize != data.filesize:
        fail("__DATA vmsize/filesize changed")
    if bytes(patched[CAVE_OFFSET:CAVE_OFFSET + CAVE_SIZE]) != cave:
        fail("cave write did not survive reparse")
    if bytes(patched[LOCAL_CAVE_OFFSET:LOCAL_CAVE_OFFSET + LOCAL_CAVE_SIZE]) != local_cave:
        fail("local cave write did not survive reparse")
    if bytes(patched[BATTLE_CAVE_OFFSET:BATTLE_CAVE_OFFSET + BATTLE_CAVE_SIZE]) != battle_cave:
        fail("battle cave write did not survive reparse")
    if struct.unpack_from("<I", patched, AUTHORITY_SITE)[0] != authority_word:
        fail("authority site write did not survive reparse")
    if struct.unpack_from("<I", patched, SETTER_SITE)[0] != setter_word:
        fail("setter site write did not survive reparse")
    for (_name, site, _word), branch in zip(LOCAL_SITES, local_words):
        if struct.unpack_from("<I", patched, site)[0] != branch:
            fail(f"local site 0x{site:x} write did not survive reparse")
    if struct.unpack_from("<I", patched, BATTLE_STUB_SITE)[0] != battle_word:
        fail("battle site write did not survive reparse")
    if bytes(patched[COLD_HOME_CAVE_OFFSET:COLD_HOME_CAVE_OFFSET + COLD_HOME_CAVE_SIZE]) != cold_home_cave:
        fail("cold-home cave write did not survive reparse")
    if struct.unpack_from("<I", patched, COLD_HOME_SITE)[0] != cold_home_word:
        fail("cold-home site write did not survive reparse")
    if bytes(patched[OWNER_CAVE_OFFSET:OWNER_CAVE_OFFSET + OWNER_CAVE_SIZE]) != owner_cave:
        fail("owner-update cave write did not survive reparse")
    if struct.unpack_from("<I", patched, OWNER_SITE)[0] != owner_word:
        fail("owner-update site write did not survive reparse")
    if bytes(patched[OFFLINE_SHOW_CAVE_OFFSET:OFFLINE_SHOW_CAVE_OFFSET + OFFLINE_SHOW_CAVE_SIZE]) != offline_show_cave:
        fail("offline-show cave write did not survive reparse")
    if struct.unpack_from("<I", patched, OFFLINE_SHOW_SITE)[0] != offline_show_word:
        fail("offline-show site write did not survive reparse")
    for carrier, cave_bytes, branch in zip(COMMAND_CARRIERS, command_caves,
                                           command_words):
        start = carrier["cave_offset"]
        if bytes(patched[start:start + carrier["size"]]) != cave_bytes:
            fail(f"{carrier['name']} cave write did not survive reparse")
        if struct.unpack_from("<I", patched, carrier["site"])[0] != branch:
            fail(f"{carrier['name']} site write did not survive reparse")
    for carrier, cave_bytes, branch in zip(HOME_CARRIERS, home_caves, home_words):
        start = carrier["cave_offset"]
        if bytes(patched[start:start + carrier["size"]]) != cave_bytes:
            fail(f"{carrier['name']} cave write did not survive reparse")
        if struct.unpack_from("<I", patched, carrier["site"])[0] != branch:
            fail(f"{carrier['name']} site write did not survive reparse")
    for carrier, cave_bytes, branch in zip(RUNNER_CARRIERS, runner_caves,
                                           runner_words):
        start = carrier["cave_offset"]
        if bytes(patched[start:start + carrier["size"]]) != cave_bytes:
            fail(f"{carrier['name']} cave write did not survive reparse")
        if struct.unpack_from("<I", patched, carrier["site"])[0] != branch:
            fail(f"{carrier['name']} site write did not survive reparse")

    # 7) exactly the declared ranges differ (nothing else moved)
    changed = [i for i in range(len(source)) if source[i] != patched[i]]
    allowed = set(range(CAVE_OFFSET, CAVE_OFFSET + CAVE_SIZE))
    allowed.update(range(LOCAL_CAVE_OFFSET, LOCAL_CAVE_OFFSET + LOCAL_CAVE_SIZE))
    allowed.update(range(AUTHORITY_SITE, AUTHORITY_SITE + 4))
    allowed.update(range(SETTER_SITE, SETTER_SITE + 4))
    for _name, site, _word in LOCAL_SITES:
        allowed.update(range(site, site + 4))
    allowed.update(range(32, 32 + macho.sizeofcmds + added_bytes))
    allowed.update(range(BATTLE_CAVE_OFFSET, BATTLE_CAVE_OFFSET + BATTLE_CAVE_SIZE))
    allowed.update(range(BATTLE_STUB_SITE, BATTLE_STUB_SITE + 4))
    allowed.update(range(COLD_HOME_CAVE_OFFSET, COLD_HOME_CAVE_OFFSET + COLD_HOME_CAVE_SIZE))
    allowed.update(range(COLD_HOME_SITE, COLD_HOME_SITE + 4))
    allowed.update(range(OWNER_CAVE_OFFSET, OWNER_CAVE_OFFSET + OWNER_CAVE_SIZE))
    allowed.update(range(OFFLINE_SHOW_CAVE_OFFSET,
                       OFFLINE_SHOW_CAVE_OFFSET + OFFLINE_SHOW_CAVE_SIZE))
    allowed.update(range(OFFLINE_SHOW_SITE, OFFLINE_SHOW_SITE + 4))
    for carrier in COMMAND_CARRIERS:
        allowed.update(range(carrier["cave_offset"],
                             carrier["cave_offset"] + carrier["size"]))
        allowed.update(range(carrier["site"], carrier["site"] + 4))
    for carrier in HOME_CARRIERS:
        allowed.update(range(carrier["cave_offset"],
                             carrier["cave_offset"] + carrier["size"]))
        allowed.update(range(carrier["site"], carrier["site"] + 4))
    for carrier in RUNNER_CARRIERS:
        allowed.update(range(carrier["cave_offset"],
                             carrier["cave_offset"] + carrier["size"]))
        allowed.update(range(carrier["site"], carrier["site"] + 4))
    allowed.update(range(OWNER_SITE, OWNER_SITE + 4))
    allowed.update(range(20, 24))  # mach_header_64.sizeofcmds (ncmds unchanged)
    stray = [i for i in changed if i not in allowed]
    if stray:
        fail(f"{len(stray)} unexpected bytes changed (first {stray[0]:#x})")
    if bytes(patched[0:20]) != bytes(source[0:20]) or bytes(patched[24:32]) != bytes(source[24:32]):
        fail("mach_header_64 fields other than sizeofcmds changed")
    if struct.unpack_from("<I", patched, 16)[0] != macho.ncmds:
        fail("mach_header_64.ncmds changed")

    info = {
        "allocation_contract": allocation_contract,
        "schema": PATCH_SCHEMA,
        "tool": "porting/src/probe/tools/patch_app_buildtime.py",
        "input_app": app_path,
        "input_sha256": hashlib.sha256(source).hexdigest(),
        "patched_sha256": hashlib.sha256(bytes(patched)).hexdigest(),
        "file_bytes": len(source),
        "image_base": IMAGE_BASE,
        "segments": {
            "TEXT": {"vmaddr": text.vmaddr, "vmsize": text.vmsize, "fileoff": text.fileoff,
                     "filesize": text.filesize, "initprot": text.initprot, "maxprot": text.maxprot},
            "DATA": {"vmaddr": data.vmaddr, "vmsize": data.vmsize, "fileoff": data.fileoff,
                     "filesize": data.filesize, "initprot": data.initprot, "maxprot": data.maxprot},
        },
        "header_edit": {
            "ncmds": macho.ncmds,
            "sizeofcmds_before": macho.sizeofcmds,
            "sizeofcmds_after": macho.sizeofcmds + added_bytes,
            "delta": added_bytes,
            "segment_command": "__DATA (LC_SEGMENT_64)",
            "segment_cmdsize_before": data.cmdsize,
            "segment_cmdsize_after": new_cmdsize,
            "nsects_before": data.nsects,
            "nsects_after": data.nsects + len(new_sections),
            "new_section": {
                "sectname": NEW_SECTION_NAME,
                "segname": "__DATA",
                "addr": DATA_TAIL_START,
                "addr_hex": f"0x{DATA_TAIL_START:x}",
                "size": SLOT_SIZE,
                "offset": 0,
                "align": 3,
                "flags": S_ZEROFILL,
                "kind": "S_ZEROFILL (no file bytes; zero-filled at map time)",
                "region": "unused tail of __DATA (after __common, before segment end)",
                "slots": {
                    "authority": {"addr": SLOT_AUTHORITY, "addr_hex": f"0x{SLOT_AUTHORITY:x}",
                                  "probe_offset": SLOT_AUTHORITY - IMAGE_BASE},
                    "setter": {"addr": SLOT_SETTER, "addr_hex": f"0x{SLOT_SETTER:x}",
                               "probe_offset": SLOT_SETTER - IMAGE_BASE},
                    "cold_home_update": {"addr": SLOT_COLD_HOME,
                                         "addr_hex": f"0x{SLOT_COLD_HOME:x}",
                                         "probe_offset": SLOT_COLD_HOME - IMAGE_BASE},
                },
            },
        },
        "local_section": {
            "sectname": LOCAL_SECTION_NAME,
            "segname": "__DATA",
            "addr": LOCAL_SLOT_VMADDR,
            "addr_hex": f"0x{LOCAL_SLOT_VMADDR:x}",
            "size": LOCAL_SLOT_SIZE,
            "offset": 0,
            "align": 3,
            "flags": S_ZEROFILL,
            "kind": "S_ZEROFILL (no file bytes; zero-filled at map time)",
            "region": "__bss/__common alignment gap 0x1015BF250..0x1015BF280",
            "slot": {"addr": LOCAL_SLOT_VMADDR,
                     "addr_hex": f"0x{LOCAL_SLOT_VMADDR:x}",
                     "probe_offset": LOCAL_SLOT_VMADDR - IMAGE_BASE},
        },
        "runner_section": {
            "sectname": RUNNER_SECTION_NAME,
            "segname": "__DATA",
            "addr": RUNNER_SLOT_BASE,
            "addr_hex": f"0x{RUNNER_SLOT_BASE:x}",
            "size": runner_section_size,
            "offset": 0,
            "align": 3,
            "flags": S_ZEROFILL,
            "kind": "S_ZEROFILL (no file bytes; zero-filled at map time)",
            "region": "exact __DATA zero-fill gap between __thread_bss end "
                      "0x101582348 and __bss start 0x101582380",
            "slots": [
                {"entry": carrier["entry"], "hook": carrier["hook"],
                 "addr": carrier["slot"], "addr_hex": f"0x{carrier['slot']:x}",
                 "probe_offset": carrier["slot_offset"]}
                for carrier in RUNNER_CARRIERS
            ],
        },
        "cave": {
            "vmaddr": CAVE_VMADDR,
            "vmaddr_hex": f"0x{CAVE_VMADDR:x}",
            "file_offset": CAVE_OFFSET,
            "size": CAVE_SIZE,
            "code_size": CAVE_CODE_SIZE,
            "stamp_offset": CAVE_STAMP_OFF,
            "magic": CAVE_MAGIC.decode(),
            "crc_fnv1a32": fnv1a32(cave[:CAVE_CODE_SIZE]),
            "region": "__TEXT alignment padding 0x1013680CE..0x10136C000 (after __oslogstring)",
            "authority_stub": {"offset": CAVE_OFFSET,
                               "vmaddr": CAVE_VMADDR,
                               "bytes": cave[CAVE_AUTHORITY_OFF:CAVE_AUTHORITY_OFF + 0x2C].hex()},
            "setter_stub": {"offset": CAVE_OFFSET + CAVE_SETTER_OFF,
                            "vmaddr": CAVE_VMADDR + CAVE_SETTER_OFF,
                            "bytes": cave[CAVE_SETTER_OFF:CAVE_SETTER_OFF + 0x28].hex()},
            "deny_legal": "4-byte b into the cave: the remaining stock bytes are untouched",
        },
        "local_cave": {
            "vmaddr": LOCAL_CAVE_VMADDR,
            "vmaddr_hex": f"0x{LOCAL_CAVE_VMADDR:x}",
            "file_offset": LOCAL_CAVE_OFFSET,
            "size": LOCAL_CAVE_SIZE,
            "code_size": LOCAL_CAVE_CODE_SIZE,
            "stamp_offset": LOCAL_CAVE_STAMP_OFF,
            "magic": LOCAL_CAVE_MAGIC.decode(),
            "crc_fnv1a32": fnv1a32(local_cave[:LOCAL_CAVE_CODE_SIZE]),
            "stub_size": LOCAL_STUB_SIZE,
            "deny_legal": "4-byte b into the local cave; the displaced first stock word is replayed",
        },
        "sites": {
            "authority": {
                "name": "stock local-authority predicate",
                "file_offset": AUTHORITY_SITE,
                "vmaddr": IMAGE_BASE + AUTHORITY_SITE,
                "original_16_bytes": AUTHORITY_PROLOGUE.hex(),
                "patched_word": f"0x{authority_word:08x}",
                "patched_word_le": struct.pack("<I", authority_word).hex(),
                "branches_to": f"0x{CAVE_VMADDR + CAVE_AUTHORITY_OFF:x}",
                "continuation": f"0x{IMAGE_BASE + AUTHORITY_CONTINUATION:x}",
                "zero_target": f"0x{IMAGE_BASE + AUTHORITY_ZERO_TARGET:x}",
            },
            "setter": {
                "name": "GameApp pending-event setter",
                "file_offset": SETTER_SITE,
                "vmaddr": IMAGE_BASE + SETTER_SITE,
                "original_16_bytes": SETTER_PROLOGUE.hex(),
                "patched_word": f"0x{setter_word:08x}",
                "patched_word_le": struct.pack("<I", setter_word).hex(),
                "branches_to": f"0x{CAVE_VMADDR + CAVE_SETTER_OFF:x}",
                "continuation": f"0x{IMAGE_BASE + SETTER_CONTINUATION:x}",
            },
            "battle_page_click": {
                "name": "BattlePage click (kMainBattlePageClickOffset)",
                "entry_offset": BATTLE_SITE,
                "entry_vmaddr": f"0x{IMAGE_BASE + BATTLE_SITE:x}",
                "site_offset": BATTLE_STUB_SITE,
                "site_vmaddr": f"0x{IMAGE_BASE + BATTLE_STUB_SITE:x}",
                "original_16_bytes": BATTLE_PROLOGUE.hex(),
                "displaced_word": f"0x{BATTLE_DISPLACED_WORD:08x}",
                "patched_word": f"0x{battle_word:08x}",
                "patched_word_le": struct.pack("<I", battle_word).hex(),
                "branches_to": f"0x{BATTLE_CAVE_VMADDR:x}",
                "continuation": f"0x{IMAGE_BASE + BATTLE_CONTINUATION:x}",
                "slot": {"addr": BATTLE_SLOT, "addr_hex": f"0x{BATTLE_SLOT:x}",
                         "probe_offset": BATTLE_SLOT - IMAGE_BASE,
                         "segment": battle_slot_segment.segname.rstrip(b"\0").decode(),
                         "file_offset": battle_slot_file},
            },
            "cold_home_update": {
                "name": "cold-home scene update (iOS twin of Android libg+0xbbda68)",
                "site_offset": COLD_HOME_SITE,
                "site_vmaddr": f"0x{IMAGE_BASE + COLD_HOME_SITE:x}",
                "displaced_word": f"0x{COLD_HOME_DISPLACED_WORD:08x}",
                "patched_word": f"0x{cold_home_word:08x}",
                "patched_word_le": struct.pack("<I", cold_home_word).hex(),
                "branches_to": f"0x{COLD_HOME_CAVE_VMADDR + COLD_HOME_STUB_OFF:x}",
                "continuation": f"0x{IMAGE_BASE + COLD_HOME_CONTINUATION:x}",
                "stock_trampoline": f"0x{COLD_HOME_CAVE_VMADDR + COLD_HOME_STOCK_TRAMPOLINE_OFF:x}",
                "slot": {"addr": SLOT_COLD_HOME, "addr_hex": f"0x{SLOT_COLD_HOME:x}",
                         "probe_offset": SLOT_COLD_HOME - IMAGE_BASE,
                         "segment": "__DATA", "file_backed": False},
            },
            "owner_update": {
                "name": "owner update (iOS twin of Android libg+0xc8da38)",
                "site_offset": OWNER_SITE,
                "site_vmaddr": f"0x{IMAGE_BASE + OWNER_SITE:x}",
                "displaced_word": f"0x{OWNER_DISPLACED_WORD:08x}",
                "continuation_word": f"0x{OWNER_CONTINUATION_WORD:08x}",
                "patched_word": f"0x{owner_word:08x}",
                "patched_word_le": struct.pack("<I", owner_word).hex(),
                "branches_to": f"0x{OWNER_CAVE_VMADDR + OWNER_STUB_OFF:x}",
                "continuation": f"0x{IMAGE_BASE + OWNER_CONTINUATION:x}",
                "stock_trampoline": f"0x{OWNER_CAVE_VMADDR + OWNER_STOCK_TRAMPOLINE_OFF:x}",
                "client_caller": {"site_offset": OWNER_CALLER_SITE,
                                  "site_vmaddr": f"0x{IMAGE_BASE + OWNER_CALLER_SITE:x}",
                                  "word": f"0x{OWNER_CALLER_BL:08x}"},
                "slot": {"addr": OWNER_SLOT, "addr_hex": f"0x{OWNER_SLOT:x}",
                         "probe_offset": OWNER_SLOT - IMAGE_BASE,
                         "segment": owner_slot_segment.segname.rstrip(b"\0").decode(),
                         "file_offset": owner_slot_file, "file_backed": True},
            },
            "offline_show": {
                "name": "offline-indicator show leaf (iOS twin of Android libg+0x887510)",
                "site_offset": OFFLINE_SHOW_SITE,
                "site_vmaddr": f"0x{IMAGE_BASE + OFFLINE_SHOW_SITE:x}",
                "stock_word": f"0x{OFFLINE_SHOW_STOCK_WORD:08x}",
                "stock_target": f"0x{IMAGE_BASE + OFFLINE_SHOW_STOCK_TARGET:x}",
                "patched_word": f"0x{offline_show_word:08x}",
                "patched_word_le": struct.pack("<I", offline_show_word).hex(),
                "branches_to": f"0x{OFFLINE_SHOW_CAVE_VMADDR + OFFLINE_SHOW_STUB_OFF:x}",
                "continuation": f"0x{IMAGE_BASE + OFFLINE_SHOW_SITE + 4:x}",
                "slot": {"addr": OFFLINE_SHOW_SLOT,
                         "addr_hex": f"0x{OFFLINE_SHOW_SLOT:x}",
                         "probe_offset": OFFLINE_SHOW_SLOT - IMAGE_BASE,
                         "segment": offline_slot_segment.segname.rstrip(b"\0").decode(),
                         "file_offset": offline_slot_file, "file_backed": True},
            },
        },
        "authority_site_word": authority_word,
        "setter_site_word": setter_word,
        "cave_crc": fnv1a32(cave[:CAVE_CODE_SIZE]),
        "cave_bytes": cave.hex(),
        "local_slot_offset": LOCAL_SLOT_VMADDR - IMAGE_BASE,
        "local_trampoline_offset": LOCAL_TRAMPOLINE_OFF,
        "local_cave_crc": fnv1a32(local_cave[:LOCAL_CAVE_CODE_SIZE]),
        "local_cave_bytes": local_cave.hex(),
        "local_sites": [
            {
                "name": name,
                "id": index,
                "file_offset": site,
                "vmaddr": IMAGE_BASE + site,
                "original_first_word": f"0x{word:08x}",
                "patched_word": f"0x{branch:08x}",
                "patched_word_le": struct.pack("<I", branch).hex(),
                "branches_to": f"0x{LOCAL_CAVE_VMADDR + index * LOCAL_STUB_SIZE:x}",
                "continuation": f"0x{IMAGE_BASE + site + 4:x}",
            }
            for index, ((name, site, word), branch) in enumerate(zip(LOCAL_SITES, local_words))
        ],
        "battle_site_word": battle_word,
        "cold_home_site_word": cold_home_word,
        "cold_home_slot_offset": SLOT_COLD_HOME - IMAGE_BASE,
        "cold_home_continuation_offset": COLD_HOME_CONTINUATION,
        "cold_home_cave_crc": fnv1a32(cold_home_cave[:COLD_HOME_CAVE_CODE_SIZE]),
        "cold_home_cave_bytes": cold_home_cave.hex(),
        "owner_site_word": owner_word,
        "owner_slot_offset": OWNER_SLOT - IMAGE_BASE,
        "owner_continuation_offset": OWNER_CONTINUATION,
        "owner_caller_site_offset": OWNER_CALLER_SITE,
        "owner_caller_word": f"0x{OWNER_CALLER_BL:08x}",
        "owner_cave_crc": fnv1a32(owner_cave[:OWNER_CAVE_CODE_SIZE]),
        "owner_cave_bytes": owner_cave.hex(),
        "offline_show_site_word": offline_show_word,
        "offline_show_slot_offset": OFFLINE_SHOW_SLOT - IMAGE_BASE,
        "offline_show_cave": {
            "vmaddr": OFFLINE_SHOW_CAVE_VMADDR,
            "vmaddr_hex": f"0x{OFFLINE_SHOW_CAVE_VMADDR:x}",
            "file_offset": OFFLINE_SHOW_CAVE_OFFSET,
            "size": OFFLINE_SHOW_CAVE_SIZE,
            "code_size": OFFLINE_SHOW_CAVE_CODE_SIZE,
            "stub_offset": OFFLINE_SHOW_STUB_OFF,
            "stamp_offset": OFFLINE_SHOW_CAVE_STAMP_OFF,
            "magic": OFFLINE_SHOW_CAVE_MAGIC.decode(),
            "crc_fnv1a32": fnv1a32(offline_show_cave[:OFFLINE_SHOW_CAVE_CODE_SIZE]),
            "region": "__TEXT padding 0x101367F80..0x101368000, between the B13 sixth cave and __oslogstring",
            "stock_target": f"0x{IMAGE_BASE + OFFLINE_SHOW_STOCK_TARGET:x}",
            "continuation": f"0x{IMAGE_BASE + OFFLINE_SHOW_SITE + 4:x}",
        },
        "offline_show_cave_bytes": offline_show_cave.hex(),
        "command_carriers": [
            {
                "name": carrier["name"],
                "prefix": carrier["prefix"],
                "cu": carrier["cu"],
                "tail_stub": carrier.get("tail_stub", False),
                "site_offset": carrier["site"],
                "site_vmaddr": f"0x{IMAGE_BASE + carrier['site']:x}",
                "displaced_word": f"0x{carrier['displaced_word']:08x}",
                "continuation_word": f"0x{carrier['continuation_word']:08x}",
                "patched_word": f"0x{branch:08x}",
                "patched_word_le": struct.pack("<I", branch).hex(),
                "branches_to": f"0x{carrier['cave_vmaddr'] + carrier['stub_off']:x}",
                "continuation": f"0x{IMAGE_BASE + carrier['continuation']:x}",
                "stock_trampoline": f"0x{carrier['cave_vmaddr'] + carrier['trampoline_off']:x}",
                "cave": {
                    "vmaddr": carrier["cave_vmaddr"],
                    "vmaddr_hex": f"0x{carrier['cave_vmaddr']:x}",
                    "file_offset": carrier["cave_offset"],
                    "size": carrier["size"],
                    "code_size": carrier["code_size"],
                    "stub_offset": carrier["stub_off"],
                    "stock_trampoline_offset": carrier["trampoline_off"],
                    "stamp_offset": carrier["stamp_off"],
                    "magic": carrier["magic"].decode(),
                    "crc_fnv1a32": fnv1a32(cave_bytes[:carrier["code_size"]]),
                    "binding_target": f"0x{carrier['cave_vmaddr'] + carrier['trampoline_off']:x}",
                },
                "cave_bytes": cave_bytes.hex(),
                "slot": {
                    "addr": carrier["slot"],
                    "addr_hex": f"0x{carrier['slot']:x}",
                    "probe_offset": carrier["slot_offset"],
                    "segment": command_slot_segments[carrier["name"]],
                    "file_offset": command_slot_files[carrier["name"]],
                    "file_backed": True,
                },
            }
            for carrier, cave_bytes, branch in zip(COMMAND_CARRIERS, command_caves,
                                                   command_words)
        ],
        "home_carriers": [
            {
                "name": carrier["name"],
                "prefix": carrier["prefix"],
                "site_offset": carrier["site"],
                "site_vmaddr": f"0x{IMAGE_BASE + carrier['site']:x}",
                "displaced_word": f"0x{carrier['displaced_word']:08x}",
                "continuation_word": f"0x{carrier['continuation_word']:08x}",
                "patched_word": f"0x{branch:08x}",
                "patched_word_le": struct.pack("<I", branch).hex(),
                "branches_to": f"0x{carrier['cave_vmaddr'] + carrier['stub_off']:x}",
                "continuation": f"0x{IMAGE_BASE + carrier['continuation']:x}",
                "stock_trampoline": f"0x{carrier['cave_vmaddr'] + carrier['trampoline_off']:x}",
                "passes_original_x30": True,
                "cave": {
                    "vmaddr": carrier["cave_vmaddr"],
                    "vmaddr_hex": f"0x{carrier['cave_vmaddr']:x}",
                    "file_offset": carrier["cave_offset"],
                    "size": carrier["size"],
                    "code_size": carrier["code_size"],
                    "stub_offset": carrier["stub_off"],
                    "stock_trampoline_offset": carrier["trampoline_off"],
                    "stamp_offset": carrier["stamp_off"],
                    "magic": carrier["magic"].decode(),
                    "crc_fnv1a32": fnv1a32(cave_bytes[:carrier["code_size"]]),
                    "binding_target": f"0x{carrier['cave_vmaddr'] + carrier['trampoline_off']:x}",
                },
                "cave_bytes": cave_bytes.hex(),
                "slot": {
                    "addr": carrier["slot"],
                    "addr_hex": f"0x{carrier['slot']:x}",
                    "probe_offset": carrier["slot_offset"],
                    "segment": "__DATA",
                    "file_backed": False,
                },
            }
            for carrier, cave_bytes, branch in zip(HOME_CARRIERS, home_caves, home_words)
        ],
        "runner_carriers": [
            {
                "name": carrier["name"],
                "prefix": carrier["prefix"],
                "cu": carrier["cu"],
                "entry": carrier["entry"],
                "hook": carrier["hook"],
                "tail_stub": True,
                "site_offset": carrier["site"],
                "site_vmaddr": f"0x{IMAGE_BASE + carrier['site']:x}",
                "displaced_word": f"0x{carrier['displaced_word']:08x}",
                "continuation_word": f"0x{carrier['continuation_word']:08x}",
                "patched_word": f"0x{branch:08x}",
                "patched_word_le": struct.pack("<I", branch).hex(),
                "branches_to": f"0x{carrier['cave_vmaddr'] + carrier['stub_off']:x}",
                "continuation": f"0x{IMAGE_BASE + carrier['continuation']:x}",
                "stock_trampoline": f"0x{carrier['cave_vmaddr'] + carrier['trampoline_off']:x}",
                "cave": {
                    "vmaddr": carrier["cave_vmaddr"],
                    "vmaddr_hex": f"0x{carrier['cave_vmaddr']:x}",
                    "file_offset": carrier["cave_offset"],
                    "size": carrier["size"],
                    "code_size": carrier["code_size"],
                    "stub_offset": carrier["stub_off"],
                    "stock_trampoline_offset": carrier["trampoline_off"],
                    "stamp_offset": carrier["stamp_off"],
                    "magic": carrier["magic"].decode(),
                    "crc_fnv1a32": fnv1a32(cave_bytes[:carrier["code_size"]]),
                    "binding_target": f"0x{carrier['cave_vmaddr'] + carrier['trampoline_off']:x}",
                },
                "cave_bytes": cave_bytes.hex(),
                "slot": {
                    "addr": carrier["slot"],
                    "addr_hex": f"0x{carrier['slot']:x}",
                    "probe_offset": carrier["slot_offset"],
                    "segment": runner_slot_segments[carrier["name"]],
                    "file_backed": False,
                },
            }
            for carrier, cave_bytes, branch in zip(RUNNER_CARRIERS, runner_caves,
                                                   runner_words)
        ],
        "home_sections": [
            {"sectname": name, "segname": "__DATA", "addr": addr,
             "addr_hex": f"0x{addr:x}", "size": size, "offset": 0, "align": 3,
             "flags": S_ZEROFILL,
             "kind": "S_ZEROFILL (no file bytes; zero-filled at map time)"}
            for name, addr, size in HOME_SECTIONS
        ],
        "battle_cave": {
            "vmaddr": BATTLE_CAVE_VMADDR,
            "vmaddr_hex": f"0x{BATTLE_CAVE_VMADDR:x}",
            "file_offset": BATTLE_CAVE_OFFSET,
            "size": BATTLE_CAVE_SIZE,
            "code_size": BATTLE_CAVE_CODE_SIZE,
            "stamp_offset": BATTLE_CAVE_STAMP_OFF,
            "magic": BATTLE_CAVE_MAGIC.decode(),
            "crc_fnv1a32": fnv1a32(battle_cave[:BATTLE_CAVE_CODE_SIZE]),
            "region": "cave 51 in the __TEXT tail (T3-free 0x101366000+51*0x80)",
        },
        "battle_cave_crc": fnv1a32(battle_cave[:BATTLE_CAVE_CODE_SIZE]),
        "battle_cave_bytes": battle_cave.hex(),
        "cold_home_cave": {
            "vmaddr": COLD_HOME_CAVE_VMADDR,
            "vmaddr_hex": f"0x{COLD_HOME_CAVE_VMADDR:x}",
            "file_offset": COLD_HOME_CAVE_OFFSET,
            "size": COLD_HOME_CAVE_SIZE,
            "code_size": COLD_HOME_CAVE_CODE_SIZE,
            "stub_offset": COLD_HOME_STUB_OFF,
            "stock_trampoline_offset": COLD_HOME_STOCK_TRAMPOLINE_OFF,
            "stamp_offset": COLD_HOME_CAVE_STAMP_OFF,
            "magic": COLD_HOME_CAVE_MAGIC.decode(),
            "crc_fnv1a32": fnv1a32(cold_home_cave[:COLD_HOME_CAVE_CODE_SIZE]),
            "region": "__TEXT tail after the S-D local cave (0x101368BE0..0x101368C60)",
            "binding_target": f"0x{COLD_HOME_CAVE_VMADDR + COLD_HOME_STOCK_TRAMPOLINE_OFF:x}",
            "continuation": f"0x{IMAGE_BASE + COLD_HOME_CONTINUATION:x}",
        },
        "owner_cave": {
            "vmaddr": OWNER_CAVE_VMADDR,
            "vmaddr_hex": f"0x{OWNER_CAVE_VMADDR:x}",
            "file_offset": OWNER_CAVE_OFFSET,
            "size": OWNER_CAVE_SIZE,
            "code_size": OWNER_CAVE_CODE_SIZE,
            "stub_offset": OWNER_STUB_OFF,
            "stock_trampoline_offset": OWNER_STOCK_TRAMPOLINE_OFF,
            "stamp_offset": OWNER_CAVE_STAMP_OFF,
            "magic": OWNER_CAVE_MAGIC.decode(),
            "crc_fnv1a32": fnv1a32(owner_cave[:OWNER_CAVE_CODE_SIZE]),
            "region": "__TEXT tail after the cold-home cave (0x101368C60..0x101368CE0)",
            "binding_target": f"0x{OWNER_CAVE_VMADDR + OWNER_STOCK_TRAMPOLINE_OFF:x}",
            "continuation": f"0x{IMAGE_BASE + OWNER_CONTINUATION:x}",
        },
        "changed_byte_ranges": [
            [32, 32 + macho.sizeofcmds + added_bytes],
            [AUTHORITY_SITE, AUTHORITY_SITE + 4],
            [SETTER_SITE, SETTER_SITE + 4],
            [CAVE_OFFSET, CAVE_OFFSET + CAVE_SIZE],
            [LOCAL_CAVE_OFFSET, LOCAL_CAVE_OFFSET + LOCAL_CAVE_SIZE],
            *[[carrier["cave_offset"], carrier["cave_offset"] + carrier["size"]]
              for carrier in HOME_CARRIERS],
            *[[carrier["site"], carrier["site"] + 4] for carrier in HOME_CARRIERS],
            *[[site, site + 4] for _name, site, _word in LOCAL_SITES],
            [BATTLE_CAVE_OFFSET, BATTLE_CAVE_OFFSET + BATTLE_CAVE_SIZE],
            [BATTLE_STUB_SITE, BATTLE_STUB_SITE + 4],
            [OWNER_CAVE_OFFSET, OWNER_CAVE_OFFSET + OWNER_CAVE_SIZE],
            [OWNER_SITE, OWNER_SITE + 4],
            [OFFLINE_SHOW_CAVE_OFFSET, OFFLINE_SHOW_CAVE_OFFSET + OFFLINE_SHOW_CAVE_SIZE],
            [OFFLINE_SHOW_SITE, OFFLINE_SHOW_SITE + 4],
            *[[carrier["cave_offset"], carrier["cave_offset"] + carrier["size"]]
              for carrier in COMMAND_CARRIERS],
            *[[carrier["site"], carrier["site"] + 4] for carrier in COMMAND_CARRIERS],
            *[[carrier["cave_offset"], carrier["cave_offset"] + carrier["size"]]
              for carrier in RUNNER_CARRIERS],
            *[[carrier["site"], carrier["site"] + 4] for carrier in RUNNER_CARRIERS],
        ],
        "attestation_note": (
            "probe_eta_image_pin_v2.h pins the STOCK binary (uuid/ncmds/sizeofcmds, "
            "disk __text sha 7e19daef.., kRuntimeRanges disk==before). This copy is a "
            "different binary on purpose, so eta-verify-image / eta-combat-arm fail "
            "closed with text-hash-mismatch or image-identity-mismatch. That pin was "
            "not modified (out of scope); update it deliberately if the patched copy "
            "must be attested."
        ),
    }
    return bytes(patched), info


# --------------------------------------------------------------------------
# CLI
# --------------------------------------------------------------------------
def sign_app(app: Path) -> dict:
    result = {}
    sign = subprocess.run(
        ["/usr/bin/codesign", "--force", "--deep", "--sign", "-", "--timestamp=none", str(app)],
        capture_output=True, text=True,
    )
    result["codesign_rc"] = sign.returncode
    result["codesign_stdout"] = sign.stdout.strip()
    result["codesign_stderr"] = sign.stderr.strip()
    verify = subprocess.run(
        ["/usr/bin/codesign", "--verify", "--deep", "--strict", "--verbose=2", str(app)],
        capture_output=True, text=True,
    )
    result["verify_rc"] = verify.returncode
    result["verify_stdout"] = verify.stdout.strip()
    result["verify_stderr"] = verify.stderr.strip()
    return result


def verify_patched(app_bin: Path, manifest_path: Path | None) -> int:
    """Static re-verification of a patched copy. No execution, no signing."""
    failures: list[str] = []
    passes: list[str] = []

    def check(condition: bool, label: str) -> None:
        (passes if condition else failures).append(label)

    def branch_target(word: int, pc: int) -> int:
        delta = ((word & 0x03FFFFFF) ^ 0x02000000) - 0x02000000
        return pc + delta * 4

    def cond_target(word: int, pc: int) -> int:
        imm19 = (word >> 5) & 0x7FFFF
        if imm19 & (1 << 18):
            imm19 -= 1 << 19
        return pc + imm19 * 4

    manifest = None
    if manifest_path is not None:
        manifest = json.loads(manifest_path.read_text())
    allocation_contract = patch_allocation_contract()
    if manifest is not None:
        check(manifest.get("allocation_contract") == allocation_contract,
              "manifest PA/T3 allocation contract agrees (reservations, not installed proof)")

    raw = app_bin.read_bytes()
    macho = parse_macho(raw)
    text = macho.segment("__TEXT")
    data = macho.segment("__DATA")

    check(text.vmaddr == IMAGE_BASE and text.fileoff == 0, "__TEXT vmaddr/fileoff (image offset == file offset)")
    check(bool(text.initprot & 0x4), "__TEXT executable")
    check(bool(data.initprot & 0x2), "__DATA writable")

    # header + new __DATA section.  The expected load-command counts come from
    # the recorded manifest when one is supplied: an in-place build patch can
    # follow other load-command edits (e.g. an embedded LC_LOAD_DYLIB), so the
    # count must never be hardcoded here.
    if manifest is not None:
        expected_ncmds = manifest["header_edit"]["ncmds"]
        expected_sizeofcmds = manifest["header_edit"]["sizeofcmds_after"]
    else:
        expected_ncmds = macho.ncmds
        expected_sizeofcmds = macho.sizeofcmds
    check(macho.ncmds == expected_ncmds, f"ncmds == {expected_ncmds} (got {macho.ncmds})")
    check(macho.sizeofcmds == expected_sizeofcmds,
          f"sizeofcmds == {expected_sizeofcmds} (got {macho.sizeofcmds})")
    added = macho.section("__DATA", NEW_SECTION_NAME)
    if added is None:
        failures.append("__DATA,__crprobe_slots present")
    else:
        check(added.addr == DATA_TAIL_START, f"slot section addr == 0x{DATA_TAIL_START:x}")
        check(added.size == SLOT_SIZE, "slot section size == 24 (authority+setter+cold-home)")
        check(added.offset == 0, "slot section has no file bytes (S_ZEROFILL)")
        check(added.flags == S_ZEROFILL, "slot section flags == S_ZEROFILL")
        check(data.vmsize == 0x158000 and data.filesize == 0xCC000, "__DATA vmsize/filesize unchanged")
        check(DATA_TAIL_START >= data.vmaddr + data.filesize, "slot range is beyond __DATA file bytes")
        for section in data.sections:
            if section is not added:
                check(not section.contains(DATA_TAIL_START, SLOT_SIZE),
                      f"slot range does not overlap __DATA,{section.sectname.decode()}")

    local_added = macho.section("__DATA", LOCAL_SECTION_NAME)
    if local_added is None:
        failures.append("__DATA,__crprobe_local present")
    else:
        check(local_added.addr == LOCAL_SLOT_VMADDR,
              f"local slot section addr == 0x{LOCAL_SLOT_VMADDR:x}")
        check(local_added.size == LOCAL_SLOT_SIZE, "local slot section size == 8")
        check(local_added.offset == 0, "local slot section has no file bytes (S_ZEROFILL)")
        check(local_added.flags == S_ZEROFILL, "local slot section flags == S_ZEROFILL")
        for section in data.sections:
            if section is not local_added:
                check(not section.contains(LOCAL_SLOT_VMADDR, LOCAL_SLOT_SIZE),
                      f"local slot does not overlap __DATA,{section.sectname.decode()}")

    # sites
    authority_word = struct.unpack_from("<I", raw, AUTHORITY_SITE)[0]
    setter_word = struct.unpack_from("<I", raw, SETTER_SITE)[0]
    battle_word = struct.unpack_from("<I", raw, BATTLE_STUB_SITE)[0]
    check((authority_word & 0xFC000000) == 0x14000000, "authority site is a B instruction")
    check((setter_word & 0xFC000000) == 0x14000000, "setter site is a B instruction")
    check((battle_word & 0xFC000000) == 0x14000000, "battle site is a B instruction")
    for label, word, site, stub in (
        ("authority", authority_word, AUTHORITY_SITE, CAVE_VMADDR + CAVE_AUTHORITY_OFF),
        ("setter", setter_word, SETTER_SITE, CAVE_VMADDR + CAVE_SETTER_OFF),
        ("battle", battle_word, BATTLE_STUB_SITE, BATTLE_CAVE_VMADDR),
    ):
        delta = ((word & 0x03FFFFFF) ^ 0x02000000) - 0x02000000
        target = IMAGE_BASE + site + delta * 4
        check(target == stub, f"{label} branch target 0x{target:x} == stub 0x{stub:x}")

    # cave
    cave = raw[CAVE_OFFSET:CAVE_OFFSET + CAVE_SIZE]
    if text.contains_vm(CAVE_VMADDR, CAVE_SIZE):
        passes.append("cave inside __TEXT")
    else:
        failures.append("cave inside __TEXT")
    for segment in macho.segments:
        for section in segment.sections:
            if section.contains(CAVE_VMADDR, CAVE_SIZE):
                failures.append(f"cave overlaps {section.segname.decode()},{section.sectname.decode()}")
    check(cave[CAVE_STAMP_OFF:CAVE_STAMP_OFF + 8] == CAVE_MAGIC, "cave stamp magic == CRPATCH1")
    schema, crc = struct.unpack_from("<II", cave, CAVE_STAMP_OFF + 8)
    check(schema == PATCH_SCHEMA, "cave stamp schema == 1")
    check(crc == fnv1a32(bytes(cave[:CAVE_CODE_SIZE])), "cave stamp FNV-1a-32 matches code bytes")
    check(all(byte == 0 for byte in cave[CAVE_CODE_SIZE:CAVE_STAMP_OFF]), "cave padding between code and stamp is zero")
    check(all(byte == 0 for byte in cave[CAVE_STAMP_OFF + 24:]), "cave padding after stamp is zero")

    # stub instruction spot checks (decoded, not just bytes)
    words = struct.unpack_from("<11I", raw, CAVE_OFFSET)
    check((words[0] & 0x9F00001F) == 0x90000010, "authority stub[0] is adrp x16")
    check(words[1] == 0x913FA210, "authority stub[1] is add x16,x16,#0xfe8")
    check(words[2] == 0xF9400211, "authority stub[2] is ldr x17,[x16]")
    check(words[3] == 0xB4000051, "authority stub[3] is cbz x17,+0x14")
    check(words[4] == 0xD61F0220, "authority stub[4] is br x17")
    check(words[5] == 0xF9405408, "authority stock[0] replays ldr x8,[x0,#0xa8]")
    check(words[6] == 0xB4000088, "authority stock[1] cbz x8 -> zero-path thunk")
    check(words[7] == 0xB9401909, "authority stock[2] replays ldr w9,[x8,#0x18]")
    check(words[8] == 0x71000D3F, "authority stock[3] replays cmp w9,#3")
    setter_words = struct.unpack_from("<10I", raw, CAVE_OFFSET + CAVE_SETTER_OFF)
    check((setter_words[0] & 0x9F00001F) == 0x90000010, "setter stub[0] is adrp x16")
    check(setter_words[1] == 0x913FC210, "setter stub[1] is add x16,x16,#0xff0")
    check(setter_words[3] == 0xB4000051, "setter stub[3] is cbz x17,+0x14")
    check(setter_words[5] == 0xD10343FF, "setter stock[0] replays sub sp,sp,#0xd0")
    check(setter_words[8] == 0xA90B4FF4, "setter stock[3] replays stp x20,x19,[sp,#0xb0]")
    battle_cave = raw[BATTLE_CAVE_OFFSET:BATTLE_CAVE_OFFSET + BATTLE_CAVE_SIZE]
    check(text.contains_vm(BATTLE_CAVE_VMADDR, BATTLE_CAVE_SIZE), "battle cave inside __TEXT")
    for segment in macho.segments:
        for section in segment.sections:
            if section.contains(BATTLE_CAVE_VMADDR, BATTLE_CAVE_SIZE):
                failures.append(f"battle cave overlaps {section.segname.decode()},{section.sectname.decode()}")
    # --- B1: the stamp offset is EXPLICIT, never derived from code size ---
    check(BATTLE_CAVE_STAMP_OFF == 0x70, "battle cave stamp offset is the explicit 0x70")
    check(BATTLE_CAVE_STAMP_OFF != BATTLE_CAVE_CODE_SIZE,
          "battle cave stamp offset != code size (stamp is not derived)")
    check(battle_cave[BATTLE_CAVE_STAMP_OFF:BATTLE_CAVE_STAMP_OFF + 8] == BATTLE_CAVE_MAGIC,
          "battle cave stamp magic == CRPBATL1 at +0x70")
    check(battle_cave[BATTLE_CAVE_CODE_SIZE:BATTLE_CAVE_CODE_SIZE + 8] != BATTLE_CAVE_MAGIC,
          "no stamp magic at the code-size boundary (a derived stamp would read zero)")
    battle_schema, battle_crc = struct.unpack_from("<II", battle_cave, BATTLE_CAVE_STAMP_OFF + 8)
    check(battle_schema == PATCH_SCHEMA, "battle cave stamp schema == 1 at +0x78")
    check(battle_crc == fnv1a32(bytes(battle_cave[:BATTLE_CAVE_CODE_SIZE])),
          "battle cave stamp FNV-1a-32 matches code bytes")
    check(all(byte == 0 for byte in battle_cave[BATTLE_CAVE_CODE_SIZE:BATTLE_CAVE_STAMP_OFF]),
          "battle cave padding between code and stamp is zero")
    check(all(byte == 0 for byte in battle_cave[BATTLE_CAVE_STAMP_OFF + 16:]),
          "battle cave padding after stamp is zero")
    # --- B2: cbnz w0 must consume the adapter return straight after blr ---
    battle_words = struct.unpack_from("<17I", raw, BATTLE_CAVE_OFFSET)
    check(battle_words[0] == 0xF90003FE, "battle stub[0] saves x30 to [sp,#0]")
    check(battle_words[1] == 0xF90007E0, "battle stub[1] saves x0 to [sp,#8]")
    check(battle_words[2] == 0xF9000BE1, "battle stub[2] saves x1 to [sp,#0x10]")
    check((battle_words[3] & 0x9F00001F) == 0x90000010, "battle stub[3] is adrp x16")
    check(battle_words[5] == 0xF9400210, "battle stub[5] is ldr x16,[x16]")
    check(battle_words[7] == 0xD63F0200, "battle stub[7] is blr x16 (adapter call)")
    check(battle_words[8] == 0x350000C0,
          "battle stub[8] is cbnz w0,taken immediately after blr")
    check((battle_words[8] & 0xFF000000) == 0x35000000, "battle stub[8] is a 32-bit CBNZ")
    check((battle_words[8] & 0x1F) == 0,
          "battle stub[8] tests w0 (adapter return), not the page pointer")
    check(all(word not in (0xF94007E0, 0xF9400BE1) for word in battle_words[:9]),
          "no x0/x1 restore before the cbnz w0 test")
    check(battle_words[9] == 0xF94007E0, "battle forward[9] restores x0 after the test")
    check(battle_words[10] == 0xF9400BE1, "battle forward[10] restores x1 after the test")
    check(battle_words[11] == 0xF94003FE, "battle forward[11] restores x30 after the test")
    check(battle_words[12] == BATTLE_DISPLACED_WORD, "battle forward[12] replays entry+4")
    check(branch_target(battle_words[13], BATTLE_CAVE_VMADDR + 0x34)
          == IMAGE_BASE + BATTLE_CONTINUATION,
          "battle forward[13] branches to entry+8")
    check(battle_words[14] == 0xF94003FE, "battle handled[14] restores x30 (blr clobbered it)")
    check(battle_words[15] == 0x910143FF, "battle handled[15] restores sp")
    check(battle_words[16] == 0xD65F03C0, "battle handled[16] is ret")
    check(cond_target(battle_words[6], BATTLE_CAVE_VMADDR + 0x18)
          == BATTLE_CAVE_VMADDR + 0x24,
          "battle stub[6] cbz target is the forward path")
    check(cond_target(battle_words[8], BATTLE_CAVE_VMADDR + 0x20)
          == BATTLE_CAVE_VMADDR + 0x38,
          "battle stub[8] cbnz target is the handled return path")
    adrp_imm = (((battle_words[3] >> 5) & 0x7FFFF) << 2) | ((battle_words[3] >> 29) & 0x3)
    if adrp_imm & (1 << 20):
        adrp_imm -= 1 << 21
    check((((BATTLE_CAVE_VMADDR + 0x0C) & ~0xFFF) + (adrp_imm << 12))
          == (BATTLE_SLOT & ~0xFFF),
          "battle stub[3] adrp targets the slot page")
    check(((battle_words[4] >> 10) & 0xFFF) == (BATTLE_SLOT & 0xFFF),
          "battle stub[4] adds the slot page offset")

    # S-D local cave / sites
    local_cave = raw[LOCAL_CAVE_OFFSET:LOCAL_CAVE_OFFSET + LOCAL_CAVE_SIZE]
    if text.contains_vm(LOCAL_CAVE_VMADDR, LOCAL_CAVE_SIZE):
        passes.append("local cave inside __TEXT")
    else:
        failures.append("local cave inside __TEXT")
    for segment in macho.segments:
        for section in segment.sections:
            if section.contains(LOCAL_CAVE_VMADDR, LOCAL_CAVE_SIZE):
                failures.append(f"local cave overlaps {section.segname.decode()},{section.sectname.decode()}")
    check(local_cave[LOCAL_CAVE_STAMP_OFF:LOCAL_CAVE_STAMP_OFF + 8] == LOCAL_CAVE_MAGIC,
          "local cave stamp magic == CRLOCAL1")
    local_schema, local_crc = struct.unpack_from("<II", local_cave, LOCAL_CAVE_STAMP_OFF + 8)
    check(local_schema == LOCAL_PATCH_SCHEMA, "local cave stamp schema == 1")
    check(local_crc == fnv1a32(bytes(local_cave[:LOCAL_CAVE_CODE_SIZE])),
          "local cave stamp FNV-1a-32 matches code bytes")
    check(all(byte == 0 for byte in local_cave[LOCAL_CAVE_CODE_SIZE:LOCAL_CAVE_STAMP_OFF]),
          "local cave padding between code and stamp is zero")
    check(LOCAL_TRAMPOLINE_OFF == 0, "no local stock-replay trampoline (AI gate is replaced)")
    for index, (_name, site, _word) in enumerate(LOCAL_SITES):
        word = struct.unpack_from("<I", raw, site)[0]
        check((word & 0xFC000000) == 0x14000000, f"local site {index} is a B instruction")
        delta = ((word & 0x03FFFFFF) ^ 0x02000000) - 0x02000000
        target = IMAGE_BASE + site + delta * 4
        stub = LOCAL_CAVE_VMADDR + index * LOCAL_STUB_SIZE
        check(target == stub, f"local site {index} branch target 0x{target:x} == stub 0x{stub:x}")
        stub_words = struct.unpack_from("<4I", raw, LOCAL_CAVE_OFFSET + index * LOCAL_STUB_SIZE)
        check(stub_words[0] == 0xD10203FF, f"local stub {index} starts with sub sp,sp,#0x80")
        check(stub_words[1] == 0xA90007E0, f"local stub {index} saves x0/x1")

    # cold-home update carrier
    cold_home_cave = raw[COLD_HOME_CAVE_OFFSET:COLD_HOME_CAVE_OFFSET + COLD_HOME_CAVE_SIZE]
    cold_home_word = struct.unpack_from("<I", raw, COLD_HOME_SITE)[0]
    check((cold_home_word & 0xFC000000) == 0x14000000, "cold-home site is a B instruction")
    delta = ((cold_home_word & 0x03FFFFFF) ^ 0x02000000) - 0x02000000
    target = IMAGE_BASE + COLD_HOME_SITE + delta * 4
    check(target == COLD_HOME_CAVE_VMADDR + COLD_HOME_STUB_OFF,
          "cold-home branch target is its cave stub")
    if text.contains_vm(COLD_HOME_CAVE_VMADDR, COLD_HOME_CAVE_SIZE):
        passes.append("cold-home cave inside __TEXT")
    else:
        failures.append("cold-home cave inside __TEXT")
    for segment in macho.segments:
        for section in segment.sections:
            if section.contains(COLD_HOME_CAVE_VMADDR, COLD_HOME_CAVE_SIZE):
                failures.append(
                    f"cold-home cave overlaps {section.segname.decode()},{section.sectname.decode()}")
    check(cold_home_cave[COLD_HOME_CAVE_STAMP_OFF:COLD_HOME_CAVE_STAMP_OFF + 8] == COLD_HOME_CAVE_MAGIC,
          "cold-home cave stamp magic == CRCOLD01")
    cold_schema, cold_crc = struct.unpack_from("<II", cold_home_cave, COLD_HOME_CAVE_STAMP_OFF + 8)
    check(cold_schema == PATCH_SCHEMA, "cold-home cave stamp schema == 1")
    check(cold_crc == fnv1a32(bytes(cold_home_cave[:COLD_HOME_CAVE_CODE_SIZE])),
          "cold-home cave stamp FNV-1a-32 matches code bytes")
    check(all(byte == 0 for byte in cold_home_cave[COLD_HOME_CAVE_CODE_SIZE:COLD_HOME_CAVE_STAMP_OFF]),
          "cold-home cave padding between code and stamp is zero")
    check(all(byte == 0 for byte in cold_home_cave[COLD_HOME_CAVE_STAMP_OFF + 16:]),
          "cold-home cave padding after stamp is zero")
    cold_words = struct.unpack_from("<15I", raw, COLD_HOME_CAVE_OFFSET)
    check((cold_words[0] & 0x9F00001F) == 0x90000010, "cold-home stub[0] is adrp x16")
    check(cold_words[2] == 0xF9400210, "cold-home stub[2] is ldr x16,[x16]")
    check((cold_words[3] & 0xFF000000) == 0xB5000000, "cold-home stub[3] is cbnz x16")
    check(cond_target(cold_words[3], COLD_HOME_CAVE_VMADDR + 0x0C)
          == COLD_HOME_CAVE_VMADDR + 0x14,
          "cold-home cbnz target is the armed frame")
    check(branch_target(cold_words[4], COLD_HOME_CAVE_VMADDR + 0x10)
          == COLD_HOME_CAVE_VMADDR + COLD_HOME_STOCK_TRAMPOLINE_OFF,
          "cold-home unarmed path is a plain b to the stock trampoline")
    check(cold_words[5] == 0xD10043FF, "cold-home armed[5] is sub sp,sp,#0x10")
    check(cold_words[6] == 0xA9007BFD, "cold-home armed[6] saves x29/x30 (16-byte frame)")
    check(cold_words[7] == 0xD63F0200, "cold-home armed[7] is blr x16")
    check(cold_words[8] == 0xA9407BFD, "cold-home armed[8] restores x29/x30")
    check(cold_words[9] == 0x910043FF, "cold-home armed[9] restores sp")
    check(cold_words[10] == 0xD65F03C0, "cold-home armed[10] is ret")
    check(cold_words[12] == 0xD503245F, "cold-home trampoline[0] is bti c")
    check(cold_words[13] == COLD_HOME_DISPLACED_WORD,
          "cold-home trampoline[1] replays the displaced entry word")
    check(branch_target(cold_words[14], COLD_HOME_CAVE_VMADDR + 0x38)
          == IMAGE_BASE + COLD_HOME_CONTINUATION,
          "cold-home trampoline[2] branches to site+4 (continuation)")
    check(COLD_HOME_CAVE_VMADDR + COLD_HOME_STOCK_TRAMPOLINE_OFF
          != IMAGE_BASE + COLD_HOME_CONTINUATION,
          "cold-home binding target is not the continuation")

    # owner-update carrier
    owner_cave = raw[OWNER_CAVE_OFFSET:OWNER_CAVE_OFFSET + OWNER_CAVE_SIZE]
    owner_word = struct.unpack_from("<I", raw, OWNER_SITE)[0]
    check((owner_word & 0xFC000000) == 0x14000000, "owner-update site is a B instruction")
    delta = ((owner_word & 0x03FFFFFF) ^ 0x02000000) - 0x02000000
    target = IMAGE_BASE + OWNER_SITE + delta * 4
    check(target == OWNER_CAVE_VMADDR + OWNER_STUB_OFF,
          "owner-update branch target is its cave stub")
    caller_word = struct.unpack_from("<I", raw, OWNER_CALLER_SITE)[0]
    check(caller_word == OWNER_CALLER_BL, "owner-update client call site is the pinned bl")
    caller_delta = ((caller_word & 0x03FFFFFF) ^ 0x02000000) - 0x02000000
    check(IMAGE_BASE + OWNER_CALLER_SITE + caller_delta * 4 == IMAGE_BASE + OWNER_SITE,
          "owner-update client call targets the entry")
    check(struct.unpack_from("<I", raw, OWNER_CONTINUATION)[0] == OWNER_CONTINUATION_WORD,
          "owner-update site+4 is the pinned continuation word")
    if text.contains_vm(OWNER_CAVE_VMADDR, OWNER_CAVE_SIZE):
        passes.append("owner-update cave inside __TEXT")
    else:
        failures.append("owner-update cave inside __TEXT")
    for segment in macho.segments:
        for section in segment.sections:
            if section.contains(OWNER_CAVE_VMADDR, OWNER_CAVE_SIZE):
                failures.append(f"owner-update cave overlaps {section.segname.decode()},{section.sectname.decode()}")
    check(owner_cave[OWNER_CAVE_STAMP_OFF:OWNER_CAVE_STAMP_OFF + 8] == OWNER_CAVE_MAGIC,
          "owner-update cave stamp magic == CROWNER1")
    owner_schema, owner_crc = struct.unpack_from("<II", owner_cave, OWNER_CAVE_STAMP_OFF + 8)
    check(owner_schema == PATCH_SCHEMA, "owner-update cave stamp schema == 1")
    check(owner_crc == fnv1a32(bytes(owner_cave[:OWNER_CAVE_CODE_SIZE])),
          "owner-update cave stamp FNV-1a-32 matches code bytes")
    check(all(byte == 0 for byte in owner_cave[OWNER_CAVE_CODE_SIZE:OWNER_CAVE_STAMP_OFF]),
          "owner-update cave padding between code and stamp is zero")
    check(all(byte == 0 for byte in owner_cave[OWNER_CAVE_STAMP_OFF + 16:]),
          "owner-update cave padding after stamp is zero")
    owner_words = struct.unpack_from("<15I", raw, OWNER_CAVE_OFFSET)
    check((owner_words[0] & 0x9F00001F) == 0x90000010, "owner-update stub[0] is adrp x16")
    check(owner_words[2] == 0xF9400210, "owner-update stub[2] is ldr x16,[x16]")
    check((owner_words[3] & 0xFF000000) == 0xB5000000, "owner-update stub[3] is cbnz x16")
    check(cond_target(owner_words[3], OWNER_CAVE_VMADDR + 0x0C) == OWNER_CAVE_VMADDR + 0x14,
          "owner-update cbnz target is the armed frame")
    check(branch_target(owner_words[4], OWNER_CAVE_VMADDR + 0x10)
          == OWNER_CAVE_VMADDR + OWNER_STOCK_TRAMPOLINE_OFF,
          "owner-update unarmed path is a plain b to the stock trampoline")
    check(owner_words[5] == 0xD10043FF, "owner-update armed[5] is sub sp,sp,#0x10")
    check(owner_words[6] == 0xA9007BFD, "owner-update armed[6] saves x29/x30")
    check(owner_words[7] == 0xD63F0200, "owner-update armed[7] is blr x16")
    check(owner_words[8] == 0xA9407BFD, "owner-update armed[8] restores x29/x30")
    check(owner_words[9] == 0x910043FF, "owner-update armed[9] restores sp")
    check(owner_words[10] == 0xD65F03C0, "owner-update armed[10] is ret")
    check(owner_words[12] == 0xD503245F, "owner-update trampoline[0] is bti c")
    check(owner_words[13] == OWNER_DISPLACED_WORD,
          "owner-update trampoline[1] replays the displaced entry word")
    check(branch_target(owner_words[14], OWNER_CAVE_VMADDR + 0x38)
          == IMAGE_BASE + OWNER_CONTINUATION,
          "owner-update trampoline[2] branches to site+4 (continuation)")
    check(OWNER_CAVE_VMADDR + OWNER_STOCK_TRAMPOLINE_OFF != IMAGE_BASE + OWNER_CONTINUATION,
          "owner-update binding target is not the continuation")
    owner_slot_segment = None
    for segment in macho.segments:
        if segment.contains_vm(OWNER_SLOT, 8):
            owner_slot_segment = segment
            break
    if owner_slot_segment is None:
        failures.append("owner-update slot inside a segment")
    else:
        check(bool(owner_slot_segment.initprot & 0x2), "owner-update slot segment is writable")
        check(OWNER_SLOT % 8 == 0, "owner-update slot is 8-byte aligned")
        for section in owner_slot_segment.sections:
            check(not section.contains(OWNER_SLOT, 8),
                  f"owner-update slot does not overlap {section.sectname.decode()}")

    # B21-C01 offline-indicator show-site carrier: BL word/target, cave stamp and
    # code shape, and the slot in a writable, section-free, file-backed range.
    offline_cave = raw[OFFLINE_SHOW_CAVE_OFFSET:OFFLINE_SHOW_CAVE_OFFSET + OFFLINE_SHOW_CAVE_SIZE]
    offline_word = struct.unpack_from("<I", raw, OFFLINE_SHOW_SITE)[0]
    check((offline_word >> 26) == 0x25, "offline-show site is a BL instruction")
    offline_delta = ((offline_word & 0x03FFFFFF) ^ 0x02000000) - 0x02000000
    check(IMAGE_BASE + OFFLINE_SHOW_SITE + offline_delta * 4
          == OFFLINE_SHOW_CAVE_VMADDR + OFFLINE_SHOW_STUB_OFF,
          "offline-show BL target is its cave stub")
    if manifest is not None:
        check(manifest["sites"]["offline_show"]["patched_word"] == f"0x{offline_word:08x}",
              "manifest offline-show word agrees with the binary")
        check(manifest["sites"]["offline_show"]["stock_target"]
              == f"0x{IMAGE_BASE + OFFLINE_SHOW_STOCK_TARGET:x}",
              "manifest offline-show stock target agrees")
    if text.contains_vm(OFFLINE_SHOW_CAVE_VMADDR, OFFLINE_SHOW_CAVE_SIZE):
        passes.append("offline-show cave inside __TEXT")
    else:
        failures.append("offline-show cave inside __TEXT")
    for segment in macho.segments:
        for section in segment.sections:
            if section.contains(OFFLINE_SHOW_CAVE_VMADDR, OFFLINE_SHOW_CAVE_SIZE):
                failures.append(f"offline-show cave overlaps {section.segname.decode()},{section.sectname.decode()}")
    check(offline_cave[OFFLINE_SHOW_CAVE_STAMP_OFF:OFFLINE_SHOW_CAVE_STAMP_OFF + 8] == OFFLINE_SHOW_CAVE_MAGIC,
          "offline-show cave stamp magic == CROFFSH1")
    offline_schema, offline_crc = struct.unpack_from("<II", offline_cave, OFFLINE_SHOW_CAVE_STAMP_OFF + 8)
    check(offline_schema == PATCH_SCHEMA, "offline-show cave stamp schema == 1")
    check(offline_crc == fnv1a32(bytes(offline_cave[:OFFLINE_SHOW_CAVE_CODE_SIZE])),
          "offline-show cave stamp FNV-1a-32 matches code bytes")
    check(all(byte == 0 for byte in offline_cave[OFFLINE_SHOW_CAVE_CODE_SIZE:OFFLINE_SHOW_CAVE_STAMP_OFF]),
          "offline-show cave padding between code and stamp is zero")
    check(all(byte == 0 for byte in offline_cave[OFFLINE_SHOW_CAVE_STAMP_OFF + 16:]),
          "offline-show cave padding after stamp is zero")
    offline_words = struct.unpack_from("<6I", raw, OFFLINE_SHOW_CAVE_OFFSET)
    check((offline_words[0] & 0x9F00001F) == 0x90000010, "offline-show stub[0] is adrp x16")
    check(offline_words[2] == 0xF9400211, "offline-show stub[2] is ldr x17,[x16]")
    check((offline_words[3] & 0xFF000000) == 0xB5000000, "offline-show stub[3] is cbnz x17")
    check(cond_target(offline_words[3], OFFLINE_SHOW_CAVE_VMADDR + 0x0C)
          == OFFLINE_SHOW_CAVE_VMADDR + 0x14,
          "offline-show cbnz target is the armed br")
    check(branch_target(offline_words[4], OFFLINE_SHOW_CAVE_VMADDR + 0x10)
          == IMAGE_BASE + OFFLINE_SHOW_STOCK_TARGET,
          "offline-show unarmed path branches to the stock leaf")
    check(offline_words[5] == 0xD61F0220, "offline-show armed path is br x17 (tail call)")
    offline_slot_segment = None
    for segment in macho.segments:
        if segment.contains_vm(OFFLINE_SHOW_SLOT, 8):
            offline_slot_segment = segment
            break
    if offline_slot_segment is None:
        failures.append("offline-show slot inside a segment")
    else:
        check(bool(offline_slot_segment.initprot & 0x2), "offline-show slot segment is writable")
        check(OFFLINE_SHOW_SLOT % 8 == 0, "offline-show slot is 8-byte aligned")
        for section in offline_slot_segment.sections:
            check(not section.contains(OFFLINE_SHOW_SLOT, 8),
                  f"offline-show slot does not overlap {section.sectname.decode()}")

    # B03 command-lifecycle carriers: site/trampoline/stamp/slot per carrier.
    for carrier in COMMAND_CARRIERS:
        name = carrier["name"]
        site = carrier["site"]
        word = struct.unpack_from("<I", raw, site)[0]
        check((word & 0xFC000000) == 0x14000000, f"{name} site is a B instruction")
        check(branch_target(word, IMAGE_BASE + site)
              == carrier["cave_vmaddr"] + carrier["stub_off"],
              f"{name} branch target is its cave stub")
        check(struct.unpack_from("<I", raw, carrier["continuation"])[0]
              == carrier["continuation_word"],
              f"{name} site+4 is the pinned continuation word")
        start = carrier["cave_offset"]
        command_cave = raw[start:start + carrier["size"]]
        if text.contains_vm(carrier["cave_vmaddr"], carrier["size"]):
            passes.append(f"{name} cave inside __TEXT")
        else:
            failures.append(f"{name} cave inside __TEXT")
        for segment in macho.segments:
            for section in segment.sections:
                if section.contains(carrier["cave_vmaddr"], carrier["size"]):
                    failures.append(f"{name} cave overlaps "
                                     f"{section.segname.decode()},{section.sectname.decode()}")
        check(command_cave[carrier["stamp_off"]:carrier["stamp_off"] + 8] == carrier["magic"],
              f"{name} cave stamp magic == {carrier['magic'].decode()}")
        schema, carrier_crc = struct.unpack_from("<II", command_cave, carrier["stamp_off"] + 8)
        check(schema == PATCH_SCHEMA, f"{name} cave stamp schema == 1")
        check(carrier_crc == fnv1a32(bytes(command_cave[:carrier["code_size"]])),
              f"{name} cave stamp FNV-1a-32 matches code bytes")
        check(all(byte == 0 for byte
                  in command_cave[carrier["code_size"]:carrier["stamp_off"]]),
              f"{name} cave padding between code and stamp is zero")
        check(all(byte == 0 for byte in command_cave[carrier["stamp_off"] + 16:]),
              f"{name} cave padding after stamp is zero")
        words = struct.unpack_from("<15I", raw, start)
        stub = carrier["cave_vmaddr"] + carrier["stub_off"]
        trampoline = carrier["cave_vmaddr"] + carrier["trampoline_off"]
        if carrier.get("tail_stub"):
            check((words[0] & 0x9F00001F) == 0x90000010, f"{name} stub[0] is adrp x16")
            check(words[2] == 0xF9400211, f"{name} stub[2] is ldr x17,[x16]")
            check((words[3] & 0xFF000000) == 0xB5000000, f"{name} stub[3] is cbnz x17")
            cbnz_target = stub + 0x14
            br_at = stub + (0x18 if carrier.get("pass_x19") else 0x14)
            check(cond_target(words[3], stub + 0x0C) == cbnz_target,
                  f"{name} cbnz target is the first armed-path word")
            check(branch_target(words[4], stub + 0x10) == trampoline,
                  f"{name} unarmed path is a plain b to the stock trampoline")
            if carrier.get("pass_x19"):
                # Armed reachability: the cbnz target is the mov itself, the
                # next word is the br, and the unarmed b never reaches either.
                check(cbnz_target == stub + 0x14 and words[5] == 0xAA1303E3,
                      f"{name} armed path reaches mov x3,x19 at +0x14")
                check(br_at == stub + 0x18 and words[6] == 0xD61F0220,
                      f"{name} armed path falls through the mov into br x17 at +0x18")
                check(branch_target(words[4], stub + 0x10) != cbnz_target,
                      f"{name} unarmed path skips the adapter mov")
            else:
                check(words[5] == 0xD61F0220, f"{name} armed path is br x17 (no frame)")
        else:
            check((words[0] & 0x9F00001F) == 0x90000010, f"{name} stub[0] is adrp x16")
            check(words[2] == 0xF9400210, f"{name} stub[2] is ldr x16,[x16]")
            check((words[3] & 0xFF000000) == 0xB5000000, f"{name} stub[3] is cbnz x16")
            check(cond_target(words[3], stub + 0x0C) == stub + 0x14,
                  f"{name} cbnz target is the armed frame")
            check(branch_target(words[4], stub + 0x10) == trampoline,
                  f"{name} unarmed path is a plain b to the stock trampoline")
            check(words[5] == 0xD10043FF, f"{name} armed[5] is sub sp,sp,#0x10")
            check(words[6] == 0xA9007BFD, f"{name} armed[6] saves x29/x30")
            check(words[7] == 0xD63F0200, f"{name} armed[7] is blr x16")
            check(words[8] == 0xA9407BFD, f"{name} armed[8] restores x29/x30")
            check(words[9] == 0x910043FF, f"{name} armed[9] restores sp")
            check(words[10] == 0xD65F03C0, f"{name} armed[10] is ret")
        check(words[12] == 0xD503245F, f"{name} trampoline[0] is bti c")
        check(words[13] == carrier["displaced_word"],
              f"{name} trampoline[1] replays the displaced word")
        check(branch_target(words[14], trampoline + 0x08)
              == IMAGE_BASE + carrier["continuation"],
              f"{name} trampoline[2] branches to site+4")
        check(trampoline != IMAGE_BASE + carrier["continuation"],
              f"{name} binding target is not the continuation")
        slot = carrier["slot"]
        slot_segment = None
        for segment in macho.segments:
            if segment.contains_vm(slot, 8):
                slot_segment = segment
                break
        if slot_segment is None:
            failures.append(f"{name} slot inside a segment")
        else:
            check(bool(slot_segment.initprot & 0x2), f"{name} slot segment is writable")
            check(slot % 8 == 0, f"{name} slot is 8-byte aligned")
            for section in slot_segment.sections:
                check(not section.contains(slot, 8),
                      f"{name} slot does not overlap {section.sectname.decode()}")
        if manifest is not None:
            record = next((row for row in manifest.get("command_carriers", [])
                           if row["name"] == name), None)
            check(record is not None, f"manifest records the {name} carrier")
            if record is not None:
                check(record["site_offset"] == site, f"manifest {name} site agrees")
                check(record["patched_word"] == f"0x{word:08x}",
                      f"manifest {name} word agrees")
                check(record["cave"]["crc_fnv1a32"] == carrier_crc,
                      f"manifest {name} cave crc agrees")
                check(bytes.fromhex(record["cave_bytes"]) == bytes(command_cave),
                      f"manifest {name} cave bytes agree")
                check(record["slot"]["probe_offset"] == slot - IMAGE_BASE,
                      f"manifest {name} slot offset agrees")
                check(record["continuation"] == f"0x{IMAGE_BASE + carrier['continuation']:x}",
                      f"manifest {name} continuation agrees")

    # B11-C01 Home/clan carriers: site/trampoline/stamp/slot and the x30 move.
    for carrier in HOME_CARRIERS:
        name = carrier["name"]
        site = carrier["site"]
        word = struct.unpack_from("<I", raw, site)[0]
        check((word & 0xFC000000) == 0x14000000, f"{name} site is a B instruction")
        check(branch_target(word, IMAGE_BASE + site)
              == carrier["cave_vmaddr"] + carrier["stub_off"],
              f"{name} branch target is its cave stub")
        check(struct.unpack_from("<I", raw, carrier["continuation"])[0]
              == carrier["continuation_word"],
              f"{name} site+4 is the pinned continuation word")
        start = carrier["cave_offset"]
        home_cave = raw[start:start + carrier["size"]]
        if text.contains_vm(carrier["cave_vmaddr"], carrier["size"]):
            passes.append(f"{name} cave inside __TEXT")
        else:
            failures.append(f"{name} cave inside __TEXT")
        for segment in macho.segments:
            for section in segment.sections:
                if section.contains(carrier["cave_vmaddr"], carrier["size"]):
                    failures.append(f"{name} cave overlaps "
                                     f"{section.segname.decode()},{section.sectname.decode()}")
        check(home_cave[carrier["stamp_off"]:carrier["stamp_off"] + 8] == carrier["magic"],
              f"{name} cave stamp magic == {carrier['magic'].decode()}")
        schema, carrier_crc = struct.unpack_from("<II", home_cave, carrier["stamp_off"] + 8)
        check(schema == PATCH_SCHEMA, f"{name} cave stamp schema == 1")
        check(carrier_crc == fnv1a32(bytes(home_cave[:carrier["code_size"]])),
              f"{name} cave stamp FNV-1a-32 matches code bytes")
        check(all(byte == 0 for byte
                  in home_cave[carrier["code_size"]:carrier["stamp_off"]]),
              f"{name} cave padding between code and stamp is zero")
        check(all(byte == 0 for byte in home_cave[carrier["stamp_off"] + 16:]),
              f"{name} cave padding after stamp is zero")
        words = struct.unpack_from("<15I", raw, start)
        stub = carrier["cave_vmaddr"] + carrier["stub_off"]
        trampoline = carrier["cave_vmaddr"] + carrier["trampoline_off"]
        check((words[0] & 0x9F00001F) == 0x90000010, f"{name} stub[0] is adrp x16")
        check(words[2] == 0xF9400210, f"{name} stub[2] is ldr x16,[x16]")
        check((words[3] & 0xFF000000) == 0xB5000000, f"{name} stub[3] is cbnz x16")
        check(cond_target(words[3], stub + 0x0C) == stub + 0x14,
              f"{name} cbnz target is the armed frame")
        check(branch_target(words[4], stub + 0x10) == trampoline,
              f"{name} unarmed path is a plain b to the stock trampoline")
        check(words[5] == 0xD10043FF, f"{name} armed[5] is sub sp,sp,#0x10")
        check(words[6] == 0xA9007BFD, f"{name} armed[6] saves x29/x30")
        check(words[7] == 0xAA1E03E3, f"{name} armed[7] forwards the original x30 in x3")
        check(words[8] == 0xD63F0200, f"{name} armed[8] is blr x16")
        check(words[9] == 0xA9407BFD, f"{name} armed[9] restores x29/x30")
        check(words[10] == 0x910043FF, f"{name} armed[10] restores sp")
        check(words[11] == 0xD65F03C0, f"{name} armed[11] is ret")
        check(words[12] == 0xD503245F, f"{name} trampoline[0] is bti c")
        check(words[13] == carrier["displaced_word"],
              f"{name} trampoline[1] replays the displaced word")
        check(branch_target(words[14], trampoline + 0x08)
              == IMAGE_BASE + carrier["continuation"],
              f"{name} trampoline[2] branches to site+4")
        check(trampoline != IMAGE_BASE + carrier["continuation"],
              f"{name} binding target is not the continuation")
        slot = carrier["slot"]
        slot_segment = None
        for segment in macho.segments:
            if segment.contains_vm(slot, 8):
                slot_segment = segment
                break
        if slot_segment is None:
            failures.append(f"{name} slot inside a segment")
        else:
            check(bool(slot_segment.initprot & 0x2), f"{name} slot segment is writable")
            check(slot % 8 == 0, f"{name} slot is 8-byte aligned")
            for section in slot_segment.sections:
                if section.sectname.rstrip(b"\0") in (b"__crprobe_home", b"__crprobe_home2"):
                    continue  # the slot is a leaf inside its own S_ZEROFILL section
                check(not section.contains(slot, 8),
                      f"{name} slot does not overlap {section.sectname.decode()}")
        if manifest is not None:
            record = next((row for row in manifest.get("home_carriers", [])
                           if row["name"] == name), None)
            check(record is not None, f"manifest records the {name} carrier")
            if record is not None:
                check(record["site_offset"] == site, f"manifest {name} site agrees")
                check(record["patched_word"] == f"0x{word:08x}",
                      f"manifest {name} word agrees")
                check(record["cave"]["crc_fnv1a32"] == carrier_crc,
                      f"manifest {name} cave crc agrees")
                check(bytes.fromhex(record["cave_bytes"]) == bytes(home_cave),
                      f"manifest {name} cave bytes agree")
                check(record["slot"]["probe_offset"] == slot - IMAGE_BASE,
                      f"manifest {name} slot offset agrees")
                check(record["continuation"] == f"0x{IMAGE_BASE + carrier['continuation']:x}",
                      f"manifest {name} continuation agrees")
    for name, addr, size in HOME_SECTIONS:
        section = macho.section("__DATA", name)
        check(section is not None, f"{name} section present")
        if section is not None:
            check((section.addr, section.size, section.offset, section.align,
                   section.flags) == (addr, size, 0, 3, S_ZEROFILL),
                  f"{name} section fields agree")
    runner_section = macho.section("__DATA", RUNNER_SECTION_NAME)
    check(runner_section is not None, f"{RUNNER_SECTION_NAME} section present")
    if runner_section is not None:
        check((runner_section.addr, runner_section.size, runner_section.offset,
               runner_section.align, runner_section.flags)
              == (RUNNER_SLOT_BASE, len(RUNNER_CARRIERS) * 8, 0, 3, S_ZEROFILL),
              f"{RUNNER_SECTION_NAME} section fields agree")
        check(RUNNER_SLOT_BASE - data.vmaddr >= data.filesize,
              "runner slot band is beyond __DATA file bytes (S_ZEROFILL)")

    # B14-C04 CU-000176 runner-hook carriers: seven full-entry branches,
    # their caves (stub + stock trampoline + stamp) and the slot band.
    for carrier in RUNNER_CARRIERS:
        name = carrier["name"]
        site = carrier["site"]
        word = struct.unpack_from("<I", raw, site)[0]
        check((word & 0xFC000000) == 0x14000000, f"{name} site is a B instruction")
        check(branch_target(word, IMAGE_BASE + site)
              == carrier["cave_vmaddr"] + carrier["stub_off"],
              f"{name} branch target is its cave stub")
        check(struct.unpack_from("<I", raw, carrier["continuation"])[0]
              == carrier["continuation_word"],
              f"{name} site+4 is the pinned continuation word")
        start = carrier["cave_offset"]
        runner_cave = raw[start:start + carrier["size"]]
        check(text.contains_vm(carrier["cave_vmaddr"], carrier["size"]),
              f"{name} cave inside __TEXT")
        check(runner_cave[carrier["stamp_off"]:carrier["stamp_off"] + 8] == carrier["magic"],
              f"{name} cave stamp magic == {carrier['magic'].decode()}")
        schema, carrier_crc = struct.unpack_from("<II", runner_cave, carrier["stamp_off"] + 8)
        check(schema == PATCH_SCHEMA, f"{name} cave stamp schema == 1")
        check(carrier_crc == fnv1a32(bytes(runner_cave[:carrier["code_size"]])),
              f"{name} cave stamp FNV-1a-32 matches code bytes")
        check(all(byte == 0 for byte
                  in runner_cave[carrier["code_size"]:carrier["stamp_off"]]),
              f"{name} cave padding between code and stamp is zero")
        check(all(byte == 0 for byte in runner_cave[carrier["stamp_off"] + 16:]),
              f"{name} cave padding after stamp is zero")
        words = struct.unpack_from("<15I", raw, start)
        stub = carrier["cave_vmaddr"] + carrier["stub_off"]
        trampoline = carrier["cave_vmaddr"] + carrier["trampoline_off"]
        check((words[0] & 0x9F00001F) == 0x90000010, f"{name} stub[0] is adrp x16")
        check(words[2] == 0xF9400211, f"{name} stub[2] is ldr x17,[x16] (tail call)")
        # R03-F07: assert the Rt register too, not only the opcode bits.
        check((words[3] & 0xFF00001F) == 0xB5000011, f"{name} stub[3] is cbnz x17")
        check(cond_target(words[3], stub + 0x0C) == stub + 0x14,
              f"{name} cbnz target is the armed tail call")
        check(branch_target(words[4], stub + 0x10) == trampoline,
              f"{name} unarmed path is a plain b to the stock trampoline")
        check(words[5] == 0xD61F0220, f"{name} armed path is br x17 (tail call)")
        check(words[12] == 0xD503245F, f"{name} trampoline[0] is bti c")
        check(words[13] == carrier["displaced_word"],
              f"{name} trampoline[1] replays the displaced word")
        check(branch_target(words[14], trampoline + 0x08)
              == IMAGE_BASE + carrier["continuation"],
              f"{name} trampoline[2] branches to site+4")
        check(trampoline != IMAGE_BASE + carrier["continuation"],
              f"{name} binding target is not the continuation")
        slot = carrier["slot"]
        check(slot % 8 == 0, f"{name} slot is 8-byte aligned")
        check(data.contains_vm(slot, 8), f"{name} slot inside __DATA")
        check(bool(data.initprot & 0x2), f"{name} slot segment is writable")
        if manifest is not None:
            record = next((row for row in manifest.get("runner_carriers", [])
                           if row["name"] == name), None)
            check(record is not None, f"manifest records the {name} carrier")
            if record is not None:
                check(record["site_offset"] == site, f"manifest {name} site agrees")
                check(record["patched_word"] == f"0x{word:08x}",
                      f"manifest {name} word agrees")
                check(record["cave"]["crc_fnv1a32"] == carrier_crc,
                      f"manifest {name} cave crc agrees")
                check(bytes.fromhex(record["cave_bytes"]) == bytes(runner_cave),
                      f"manifest {name} cave bytes agree")
                check(record["slot"]["probe_offset"] == slot - IMAGE_BASE,
                      f"manifest {name} slot offset agrees")
                check(record["continuation"] == f"0x{IMAGE_BASE + carrier['continuation']:x}",
                      f"manifest {name} continuation agrees")

    # manifest agreement
    if manifest is not None:
        check(manifest["sites"]["authority"]["patched_word"] == f"0x{authority_word:08x}",
              "manifest authority word agrees with the binary")
        check(manifest["sites"]["setter"]["patched_word"] == f"0x{setter_word:08x}",
              "manifest setter word agrees with the binary")
        check(manifest["sites"]["battle_page_click"]["patched_word"] == f"0x{battle_word:08x}",
              "manifest battle word agrees with the binary")
        check(manifest["sites"]["cold_home_update"]["patched_word"] == f"0x{cold_home_word:08x}",
              "manifest cold-home word agrees with the binary")
        check(manifest["cold_home_cave"]["crc_fnv1a32"] == cold_crc,
              "manifest cold-home cave crc agrees")
        check(manifest["cold_home_cave"]["stock_trampoline_offset"]
              == COLD_HOME_STOCK_TRAMPOLINE_OFF,
              "manifest cold-home trampoline offset agrees")
        check(manifest["cold_home_cave"]["stamp_offset"] == COLD_HOME_CAVE_STAMP_OFF,
              "manifest cold-home cave stamp offset agrees")
        check(bytes.fromhex(manifest["cold_home_cave_bytes"]) == bytes(cold_home_cave),
              "manifest cold-home cave bytes agree")
        check(manifest["cold_home_slot_offset"] == SLOT_COLD_HOME - IMAGE_BASE,
              "manifest cold-home slot offset agrees")
        check(manifest["cold_home_continuation_offset"] == COLD_HOME_CONTINUATION,
              "manifest cold-home continuation offset agrees")
        check(manifest["sites"]["owner_update"]["patched_word"] == f"0x{owner_word:08x}",
              "manifest owner-update word agrees with the binary")
        check(manifest["owner_cave"]["crc_fnv1a32"] == owner_crc,
              "manifest owner-update cave crc agrees")
        check(manifest["owner_cave"]["stock_trampoline_offset"] == OWNER_STOCK_TRAMPOLINE_OFF,
              "manifest owner-update trampoline offset agrees")
        check(manifest["owner_cave"]["stamp_offset"] == OWNER_CAVE_STAMP_OFF,
              "manifest owner-update cave stamp offset agrees")
        check(bytes.fromhex(manifest["owner_cave_bytes"]) == bytes(owner_cave),
              "manifest owner-update cave bytes agree")
        check(manifest["owner_slot_offset"] == OWNER_SLOT - IMAGE_BASE,
              "manifest owner-update slot offset agrees")
        check(manifest["owner_continuation_offset"] == OWNER_CONTINUATION,
              "manifest owner-update continuation offset agrees")
        check(manifest["owner_caller_site_offset"] == OWNER_CALLER_SITE,
              "manifest owner-update caller offset agrees")
        check(manifest["owner_caller_word"] == f"0x{caller_word:08x}",
              "manifest owner-update caller word agrees")
        check(manifest["offline_show_site_word"] == offline_word,
              "manifest offline-show site word agrees with the binary")
        check(manifest["offline_show_slot_offset"] == OFFLINE_SHOW_SLOT - IMAGE_BASE,
              "manifest offline-show slot offset agrees")
        check(manifest["offline_show_cave"]["crc_fnv1a32"] == offline_crc,
              "manifest offline-show cave crc agrees")
        check(manifest["offline_show_cave"]["stamp_offset"] == OFFLINE_SHOW_CAVE_STAMP_OFF,
              "manifest offline-show cave stamp offset agrees")
        check(bytes.fromhex(manifest["offline_show_cave_bytes"]) == bytes(offline_cave),
              "manifest offline-show cave bytes agree")
        check(manifest["offline_show_cave"]["continuation"]
              == f"0x{IMAGE_BASE + OFFLINE_SHOW_SITE + 4:x}",
              "manifest offline-show continuation agrees")
        check(manifest["battle_cave"]["vmaddr"] == BATTLE_CAVE_VMADDR, "manifest battle cave vmaddr agrees")
        check(manifest["battle_cave_crc"] == battle_crc, "manifest battle cave crc agrees")
        check(manifest["battle_cave"]["stamp_offset"] == BATTLE_CAVE_STAMP_OFF,
              "manifest battle cave stamp_offset agrees with the explicit constant")
        check(manifest["battle_cave"]["code_size"] == BATTLE_CAVE_CODE_SIZE,
              "manifest battle cave code_size agrees")
        check(bytes.fromhex(manifest["battle_cave_bytes"]) == bytes(battle_cave),
              "manifest battle cave bytes agree")
        check(manifest["cave"]["vmaddr"] == CAVE_VMADDR, "manifest cave vmaddr agrees")
        check(manifest["cave"]["crc_fnv1a32"] == crc, "manifest cave crc agrees")
        check(bytes.fromhex(manifest["cave_bytes"]) == bytes(cave), "manifest cave bytes agree")
        check(manifest["header_edit"]["sizeofcmds_after"] == macho.sizeofcmds,
              "manifest sizeofcmds_after agrees")
        check(manifest["local_cave"]["vmaddr"] == LOCAL_CAVE_VMADDR, "manifest local cave vmaddr agrees")
        check(manifest["local_cave"]["crc_fnv1a32"] == local_crc, "manifest local cave crc agrees")
        check(bytes.fromhex(manifest["local_cave_bytes"]) == bytes(local_cave),
              "manifest local cave bytes agree")
        check(len(manifest.get("local_sites", [])) == len(LOCAL_SITES),
              "manifest local site count agrees")
        for index, (_name, site, _word) in enumerate(LOCAL_SITES):
            check(manifest["local_sites"][index]["file_offset"] == site,
                  f"manifest local site {index} offset agrees")
            check(manifest["local_sites"][index]["patched_word"] ==
                  f"0x{struct.unpack_from('<I', raw, site)[0]:08x}",
                  f"manifest local site {index} word agrees")
        signed = hashlib.sha256(raw).hexdigest() != manifest.get("patched_sha256")
        note = " (binary was re-signed after patching: __LINKEDIT changed)" if signed else ""
        passes.append(f"patched sha256 recorded pre-signing{note}")

    for line in passes:
        print(f"PASS  {line}")
    for line in failures:
        print(f"FAIL  {line}")
    print(f"verify: {len(passes)} passed, {len(failures)} failed")
    return 0 if not failures else 1


def read_header_constants(path: Path) -> tuple[dict[str, int], list[dict]]:
    """Parse the generated header's local-engine constants and site table."""
    import re

    text = path.read_text()

    def const(name: str) -> int | None:
        match = re.search(rf'{name}\s*=\s*(0x[0-9a-fA-F]+|\d+)[uUlL]*\s*;', text)
        return int(match.group(1), 0) if match else None

    constants = {
        "kLocalSlotOffset": const("kLocalSlotOffset"),
        "kLocalCaveOffset": const("kLocalCaveOffset"),
        "kLocalCaveSize": const("kLocalCaveSize"),
        "kLocalCaveCodeSize": const("kLocalCaveCodeSize"),
        "kLocalCaveCodeFnv1a32": const("kLocalCaveCodeFnv1a32"),
        "kLocalTrampolineOffset": const("kLocalTrampolineOffset"),
        "kLocalSiteCount": const("kLocalSiteCount"),
        "kColdHomeUpdateSiteOffset": const("kColdHomeUpdateSiteOffset"),
        "kColdHomeUpdateSiteWord": const("kColdHomeUpdateSiteWord"),
        "kColdHomeUpdateSlotOffset": const("kColdHomeUpdateSlotOffset"),
        "kColdHomeUpdateStockTrampolineOffset": const("kColdHomeUpdateStockTrampolineOffset"),
        "kColdHomeUpdateContinueOffset": const("kColdHomeUpdateContinueOffset"),
        "kColdHomeCaveCodeFnv1a32": const("kColdHomeCaveCodeFnv1a32"),
        "kOwnerUpdateSiteOffset": const("kOwnerUpdateSiteOffset"),
        "kOwnerUpdateSiteWord": const("kOwnerUpdateSiteWord"),
        "kOwnerUpdateSlotOffset": const("kOwnerUpdateSlotOffset"),
        "kOwnerUpdateStockTrampolineOffset": const("kOwnerUpdateStockTrampolineOffset"),
        "kOwnerUpdateContinueOffset": const("kOwnerUpdateContinueOffset"),
        "kOwnerUpdateCaveCodeFnv1a32": const("kOwnerUpdateCaveCodeFnv1a32"),
        "kOfflineShowSiteOffset": const("kOfflineShowSiteOffset"),
        "kOfflineShowSiteWord": const("kOfflineShowSiteWord"),
        "kOfflineShowStockBlWord": const("kOfflineShowStockBlWord"),
        "kOfflineShowStockTargetOffset": const("kOfflineShowStockTargetOffset"),
        "kOfflineShowStubOffset": const("kOfflineShowStubOffset"),
        "kOfflineShowSlotOffset": const("kOfflineShowSlotOffset"),
        "kOfflineShowCaveOffset": const("kOfflineShowCaveOffset"),
        "kOfflineShowCaveCodeSize": const("kOfflineShowCaveCodeSize"),
        "kOfflineShowCaveSize": const("kOfflineShowCaveSize"),
        "kOfflineShowCaveStampOffset": const("kOfflineShowCaveStampOffset"),
        "kOfflineShowCaveCodeFnv1a32": const("kOfflineShowCaveCodeFnv1a32"),
    }
    sites = [
        {"name": name, "offset": int(offset, 16), "word": int(word, 16)}
        for name, offset, word in re.findall(
            r'\{"([^"]+)",\s*0x([0-9a-fA-F]+)ull,\s*0x([0-9a-fA-F]+)u\}', text)
    ]
    return constants, sites


def check_header(header: Path, manifest_path: Path) -> int:
    """Assert every S-D local constant/site in the header matches the manifest.

    This is the [3b] drift check for the local carrier: the canonical build
    scripts' drift check only covers the authority/setter constants, and the
    S-D constants are new, so they are asserted here (tool-level, no shell
    edit). Every value is compared, never inferred.
    """
    constants, sites = read_header_constants(header)
    manifest = json.loads(manifest_path.read_text())
    local_cave = manifest["local_cave"]
    manifest_sites = manifest.get("local_sites", [])
    checks: list[tuple[str, bool, str]] = [
        ("kLocalSlotOffset", constants["kLocalSlotOffset"] == manifest["local_slot_offset"],
         f'{constants["kLocalSlotOffset"]} vs {manifest["local_slot_offset"]}'),
        ("kLocalCaveOffset", constants["kLocalCaveOffset"] == local_cave["file_offset"],
         f'{constants["kLocalCaveOffset"]} vs {local_cave["file_offset"]}'),
        ("kLocalCaveSize", constants["kLocalCaveSize"] == local_cave["size"],
         f'{constants["kLocalCaveSize"]} vs {local_cave["size"]}'),
        ("kLocalCaveCodeSize", constants["kLocalCaveCodeSize"] == local_cave["code_size"],
         f'{constants["kLocalCaveCodeSize"]} vs {local_cave["code_size"]}'),
        ("kLocalCaveCodeFnv1a32", constants["kLocalCaveCodeFnv1a32"] == local_cave["crc_fnv1a32"],
         f'{constants["kLocalCaveCodeFnv1a32"]} vs {local_cave["crc_fnv1a32"]}'),
        ("kLocalTrampolineOffset", constants["kLocalTrampolineOffset"] == manifest.get("local_trampoline_offset"),
         f'{constants["kLocalTrampolineOffset"]} vs {manifest.get("local_trampoline_offset")}'),
        ("kLocalSiteCount", constants["kLocalSiteCount"] == len(manifest_sites),
         f'{constants["kLocalSiteCount"]} vs {len(manifest_sites)}'),
        ("kColdHomeUpdateSiteOffset",
         constants["kColdHomeUpdateSiteOffset"] == manifest["sites"]["cold_home_update"]["site_offset"],
         f'{constants["kColdHomeUpdateSiteOffset"]}'),
        ("kColdHomeUpdateSiteWord",
         constants["kColdHomeUpdateSiteWord"] == manifest["cold_home_site_word"],
         f'{constants["kColdHomeUpdateSiteWord"]}'),
        ("kColdHomeUpdateSlotOffset",
         constants["kColdHomeUpdateSlotOffset"] == manifest["cold_home_slot_offset"],
         f'{constants["kColdHomeUpdateSlotOffset"]}'),
        ("kColdHomeUpdateContinueOffset",
         constants["kColdHomeUpdateContinueOffset"] == manifest["cold_home_continuation_offset"],
         f'{constants["kColdHomeUpdateContinueOffset"]}'),
        ("kColdHomeUpdateStockTrampolineOffset",
         constants["kColdHomeUpdateStockTrampolineOffset"]
         == manifest["cold_home_cave"]["file_offset"]
         + manifest["cold_home_cave"]["stock_trampoline_offset"],
         f'{constants["kColdHomeUpdateStockTrampolineOffset"]}'),
        ("kColdHomeCaveCodeFnv1a32",
         constants["kColdHomeCaveCodeFnv1a32"] == manifest["cold_home_cave"]["crc_fnv1a32"],
         f'{constants["kColdHomeCaveCodeFnv1a32"]}'),
        ("kOwnerUpdateSiteOffset",
         constants["kOwnerUpdateSiteOffset"] == manifest["sites"]["owner_update"]["site_offset"],
         f'{constants["kOwnerUpdateSiteOffset"]}'),
        ("kOwnerUpdateSiteWord",
         constants["kOwnerUpdateSiteWord"] == manifest["owner_site_word"],
         f'{constants["kOwnerUpdateSiteWord"]}'),
        ("kOwnerUpdateSlotOffset",
         constants["kOwnerUpdateSlotOffset"] == manifest["owner_slot_offset"],
         f'{constants["kOwnerUpdateSlotOffset"]}'),
        ("kOwnerUpdateContinueOffset",
         constants["kOwnerUpdateContinueOffset"] == manifest["owner_continuation_offset"],
         f'{constants["kOwnerUpdateContinueOffset"]}'),
        ("kOwnerUpdateStockTrampolineOffset",
         constants["kOwnerUpdateStockTrampolineOffset"]
         == manifest["owner_cave"]["file_offset"] + manifest["owner_cave"]["stock_trampoline_offset"],
         f'{constants["kOwnerUpdateStockTrampolineOffset"]}'),
        ("kOwnerUpdateCaveCodeFnv1a32",
         constants["kOwnerUpdateCaveCodeFnv1a32"] == manifest["owner_cave"]["crc_fnv1a32"],
         f'{constants["kOwnerUpdateCaveCodeFnv1a32"]}'),
        ("kOfflineShowSiteOffset",
         constants["kOfflineShowSiteOffset"] == manifest["sites"]["offline_show"]["site_offset"],
         f'{constants["kOfflineShowSiteOffset"]}'),
        ("kOfflineShowSiteWord",
         constants["kOfflineShowSiteWord"] == manifest["offline_show_site_word"],
         f'{constants["kOfflineShowSiteWord"]}'),
        ("kOfflineShowStockBlWord",
         constants["kOfflineShowStockBlWord"] == OFFLINE_SHOW_STOCK_WORD,
         f'{constants["kOfflineShowStockBlWord"]}'),
        ("kOfflineShowStockTargetOffset",
         constants["kOfflineShowStockTargetOffset"] == OFFLINE_SHOW_STOCK_TARGET,
         f'{constants["kOfflineShowStockTargetOffset"]}'),
        ("kOfflineShowStubOffset",
         constants["kOfflineShowStubOffset"]
         == manifest["offline_show_cave"]["file_offset"] + manifest["offline_show_cave"]["stub_offset"],
         f'{constants["kOfflineShowStubOffset"]}'),
        ("kOfflineShowSlotOffset",
         constants["kOfflineShowSlotOffset"] == manifest["offline_show_slot_offset"],
         f'{constants["kOfflineShowSlotOffset"]}'),
        ("kOfflineShowCaveCodeSize",
         constants["kOfflineShowCaveCodeSize"] == manifest["offline_show_cave"]["code_size"],
         f'{constants["kOfflineShowCaveCodeSize"]}'),
        ("kOfflineShowCaveSize",
         constants["kOfflineShowCaveSize"] == manifest["offline_show_cave"]["size"],
         f'{constants["kOfflineShowCaveSize"]}'),
        ("kOfflineShowCaveStampOffset",
         constants["kOfflineShowCaveStampOffset"] == manifest["offline_show_cave"]["stamp_offset"],
         f'{constants["kOfflineShowCaveStampOffset"]}'),
        ("kOfflineShowCaveCodeFnv1a32",
         constants["kOfflineShowCaveCodeFnv1a32"] == manifest["offline_show_cave"]["crc_fnv1a32"],
         f'{constants["kOfflineShowCaveCodeFnv1a32"]}'),
    ]
    for index, site in enumerate(manifest_sites):
        header_site = sites[index] if index < len(sites) else None
        checks.append((f"kLocalSites[{index}].offset",
                       header_site is not None and header_site["offset"] == site["file_offset"],
                       f'{header_site["offset"] if header_site else None} vs {site["file_offset"]}'))
        checks.append((f"kLocalSites[{index}].word",
                       header_site is not None and header_site["word"] == int(site["original_first_word"], 16),
                       f'{header_site["word"] if header_site else None} vs {site["original_first_word"]}'))
    # B03 command carriers: every emitted constant must agree with the manifest.
    import re
    header_text = header.read_text()
    def command_const(name: str) -> int | None:
        match = re.search(rf'{name}\s*=\s*(0x[0-9a-fA-F]+|\d+)[uUlL]*\s*;', header_text)
        return int(match.group(1), 0) if match else None
    for record in manifest.get("command_carriers", []):
        prefix = record["prefix"]
        cave = record["cave"]
        pairs = [
            (f"k{prefix}SiteOffset", record["site_offset"]),
            (f"k{prefix}SiteWord", int(record["patched_word"], 16)),
            (f"k{prefix}DisplacedWord", int(record["displaced_word"], 16)),
            (f"k{prefix}ContinuationWord", int(record["continuation_word"], 16)),
            (f"k{prefix}StubOffset", cave["file_offset"] + cave["stub_offset"]),
            (f"k{prefix}StockTrampolineOffset",
             cave["file_offset"] + cave["stock_trampoline_offset"]),
            (f"k{prefix}ContinueOffset",
             int(record["continuation"], 16) - manifest["image_base"]),
            (f"k{prefix}SlotOffset", record["slot"]["probe_offset"]),
            (f"k{prefix}CaveOffset", cave["file_offset"]),
            (f"k{prefix}CaveCodeSize", cave["code_size"]),
            (f"k{prefix}CaveSize", cave["size"]),
            (f"k{prefix}CaveStampOffset", cave["stamp_offset"]),
            (f"k{prefix}CaveCodeFnv1a32", cave["crc_fnv1a32"]),
        ]
        for name, expected in pairs:
            value = command_const(name)
            checks.append((name, value == expected, f"{value} vs {expected}"))
    # B14-C04 runner carriers: the same constant-by-constant drift check.
    for record in manifest.get("runner_carriers", []):
        prefix = record["prefix"]
        cave = record["cave"]
        pairs = [
            (f"k{prefix}SiteOffset", record["site_offset"]),
            (f"k{prefix}SiteWord", int(record["patched_word"], 16)),
            (f"k{prefix}DisplacedWord", int(record["displaced_word"], 16)),
            (f"k{prefix}ContinuationWord", int(record["continuation_word"], 16)),
            (f"k{prefix}StubOffset", cave["file_offset"] + cave["stub_offset"]),
            (f"k{prefix}StockTrampolineOffset",
             cave["file_offset"] + cave["stock_trampoline_offset"]),
            (f"k{prefix}ContinueOffset",
             int(record["continuation"], 16) - manifest["image_base"]),
            (f"k{prefix}SlotOffset", record["slot"]["probe_offset"]),
            (f"k{prefix}CaveOffset", cave["file_offset"]),
            (f"k{prefix}CaveCodeSize", cave["code_size"]),
            (f"k{prefix}CaveSize", cave["size"]),
            (f"k{prefix}CaveStampOffset", cave["stamp_offset"]),
            (f"k{prefix}CaveCodeFnv1a32", cave["crc_fnv1a32"]),
        ]
        for name, expected in pairs:
            value = command_const(name)
            checks.append((name, value == expected, f"{value} vs {expected}"))
    failures = [(name, detail) for name, ok, detail in checks if not ok]
    for name, ok, detail in checks:
        print(f'{"PASS" if ok else "FAIL"}  {name} ({detail})')
    print(f"header-check: {len(checks) - len(failures)} passed, {len(failures)} failed")
    return 0 if not failures else 1


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--app", help="input .app bundle (never modified) or --verify target")
    parser.add_argument("--out-app", help="output .app bundle (created/replaced)")
    parser.add_argument("--emit-header", help="write the generated C++ constants here")
    parser.add_argument("--emit-manifest", help="write (or, with --verify, read) the JSON manifest")
    parser.add_argument("--executable-name", default="Nulls Royale", help="main executable name")
    parser.add_argument("--sign", action="store_true", help="ad-hoc re-sign the output bundle")
    parser.add_argument("--force", action="store_true", help="replace --out-app if it exists")
    parser.add_argument("--in-place", action="store_true",
                        help="patch --app's executable in place (no bundle copy); used by the "
                             "canonical build scripts after the other byte patches")
    parser.add_argument("--verify", action="store_true",
                        help="statically re-verify an already patched --app (no writes, no execution)")
    parser.add_argument("--check-header",
                        help="assert the generated C++ local constants/sites match --emit-manifest")
    args = parser.parse_args(argv)

    if args.check_header:
        if not args.emit_manifest:
            print("patch_app_buildtime: --check-header needs --emit-manifest", file=sys.stderr)
            return 2
        return check_header(Path(args.check_header).resolve(), Path(args.emit_manifest).resolve())

    if not args.app:
        print("patch_app_buildtime: --app is required (except --check-header)", file=sys.stderr)
        return 2

    if args.verify:
        target_bin = Path(args.app).resolve() / args.executable_name
        if not target_bin.is_file():
            print(f"patch_app_buildtime: {target_bin} not found", file=sys.stderr)
            return 2
        manifest = Path(args.emit_manifest).resolve() if args.emit_manifest else None
        return verify_patched(target_bin, manifest)

    if args.in_place and args.out_app:
        print("patch_app_buildtime: --in-place and --out-app are mutually exclusive", file=sys.stderr)
        return 2
    if not args.in_place and not args.out_app:
        print("patch_app_buildtime: --out-app is required unless --verify or --in-place",
              file=sys.stderr)
        return 2

    source_app = Path(args.app).resolve()
    source_bin = source_app / args.executable_name
    if not source_bin.is_file():
        print(f"patch_app_buildtime: {source_bin} not found", file=sys.stderr)
        return 2

    before_stat = source_bin.stat()
    source = source_bin.read_bytes()
    try:
        patched, info = patch_binary(source, app_path=str(source_bin))
    except PatchError as error:
        print(f"patch_app_buildtime: FAIL-CLOSED: {error}", file=sys.stderr)
        return 1

    if args.in_place:
        out_app = source_app
        out_bin = source_bin
        out_bin.write_bytes(patched)
        os.chmod(out_bin, before_stat.st_mode)
        info["mode"] = "in-place"
    else:
        out_app = Path(args.out_app).resolve()
        if out_app.exists():
            if not args.force:
                print(f"patch_app_buildtime: {out_app} exists (use --force)", file=sys.stderr)
                return 2
            shutil.rmtree(out_app)
        shutil.copytree(source_app, out_app, symlinks=True)
        out_bin = out_app / args.executable_name
        out_bin.write_bytes(patched)
        os.chmod(out_bin, before_stat.st_mode)
        info["mode"] = "copy"

    info["output_app"] = str(out_app)
    info["output_executable"] = str(out_bin)
    if args.sign:
        info["signing"] = sign_app(out_app)

    if args.emit_header:
        emit_header(Path(args.emit_header), info)
    if args.emit_manifest:
        emit_manifest(Path(args.emit_manifest), info)

    print(f"patch_app_buildtime: wrote {out_bin}")
    print(f"patch_app_buildtime: input  sha256 {info['input_sha256']}")
    print(f"patch_app_buildtime: output sha256 {info['patched_sha256']}")
    print(f"patch_app_buildtime: authority site 0x{AUTHORITY_SITE:x} -> 0x{info['authority_site_word']:08x} "
          f"(stub 0x{CAVE_VMADDR + CAVE_AUTHORITY_OFF:x}, slot 0x{SLOT_AUTHORITY:x})")
    print(f"patch_app_buildtime: setter    site 0x{SETTER_SITE:x} -> 0x{info['setter_site_word']:08x} "
          f"(stub 0x{CAVE_VMADDR + CAVE_SETTER_OFF:x}, slot 0x{SLOT_SETTER:x})")
    print(f"patch_app_buildtime: local     slot 0x{LOCAL_SLOT_VMADDR:x} cave 0x{LOCAL_CAVE_VMADDR:x} "
          f"sites={len(LOCAL_SITES)}")
    for site in info["local_sites"]:
        print(f"patch_app_buildtime: local     {site['id']:2d} {site['name']:16s} "
              f"site 0x{site['file_offset']:x} -> {site['patched_word']} "
              f"(stub {site['branches_to']})")
    print(f"patch_app_buildtime: battle    site 0x{BATTLE_STUB_SITE:x} -> 0x{info['battle_site_word']:08x} "
          f"(entry 0x{BATTLE_SITE:x}, stub 0x{BATTLE_CAVE_VMADDR:x}, slot 0x{BATTLE_SLOT:x})")
    print(f"patch_app_buildtime: cold-home site 0x{COLD_HOME_SITE:x} -> 0x{info['cold_home_site_word']:08x} "
          f"(stub 0x{COLD_HOME_CAVE_VMADDR + COLD_HOME_STUB_OFF:x}, "
          f"trampoline 0x{COLD_HOME_CAVE_VMADDR + COLD_HOME_STOCK_TRAMPOLINE_OFF:x}, "
          f"continue 0x{IMAGE_BASE + COLD_HOME_CONTINUATION:x}, slot 0x{SLOT_COLD_HOME:x})")
    print(f"patch_app_buildtime: owner     site 0x{OWNER_SITE:x} -> 0x{info['owner_site_word']:08x} "
          f"(caller 0x{OWNER_CALLER_SITE:x}, stub 0x{OWNER_CAVE_VMADDR + OWNER_STUB_OFF:x}, "
          f"trampoline 0x{OWNER_CAVE_VMADDR + OWNER_STOCK_TRAMPOLINE_OFF:x}, "
          f"continue 0x{IMAGE_BASE + OWNER_CONTINUATION:x}, slot 0x{OWNER_SLOT:x})")
    print(f"patch_app_buildtime: offline   site 0x{OFFLINE_SHOW_SITE:x} -> 0x{info['offline_show_site_word']:08x} "
          f"(stock bl 0x{OFFLINE_SHOW_STOCK_WORD:08x} -> 0x{IMAGE_BASE + OFFLINE_SHOW_STOCK_TARGET:x}, "
          f"stub 0x{OFFLINE_SHOW_CAVE_VMADDR + OFFLINE_SHOW_STUB_OFF:x}, "
          f"continue 0x{IMAGE_BASE + OFFLINE_SHOW_SITE + 4:x}, slot 0x{OFFLINE_SHOW_SLOT:x})")
    for carrier in info["command_carriers"]:
        print(f"patch_app_buildtime: {carrier['name']:15s} site 0x{carrier['site_offset']:x} "
              f"-> {carrier['patched_word']} (stub {carrier['branches_to']}, "
              f"trampoline {carrier['stock_trampoline']}, "
              f"continue {carrier['continuation']}, slot {carrier['slot']['addr_hex']})")
    if args.sign:
        signing = info.get("signing", {})
        print(f"patch_app_buildtime: codesign rc={signing.get('codesign_rc')} verify rc={signing.get('verify_rc')}")
        if signing.get("verify_rc") != 0:
            print(signing.get("verify_stderr", ""), file=sys.stderr)
            return 3
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
