#!/usr/bin/env python3
"""Verify the declared telemetry-3 and uc1 patch ranges in a main executable.

This is not a whole-image/signature attestation or a live runtime check.

It reconstructs the expected post-patch bytes from
  * the PRISTINE device executable (for the displaced instruction / cbz target),
  * the patch_ring3.py spec (re-using its own encoders),
then diffs byte-for-byte against the patched executable.

Unlike verify_byte_truth.py (which checks the PRE-patch expectations against the
pristine image), this tool is the POST-patch proof for the built device artifact.

Usage: verify_post_patch.py --patched P --pristine Q [--spec-dir DIR] [--out TSV] [--json J]
"""
from __future__ import annotations

import argparse
import hashlib
import json
import struct
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(Path(__file__).resolve().parent))
from verify_byte_truth import parse_segments, seg_of, va_to_off  # noqa: E402

B = 0x100000000
UC_VA = 0x100E537E4
UC_PATCH = "2A000014"
CBZ_SITE = "kAreaDamageEligible"


def sha256_file(p):
    h = hashlib.sha256()
    with open(p, "rb") as f:
        for c in iter(lambda: f.read(1 << 20), b""):
            h.update(c)
    return h.hexdigest()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--patched", required=True)
    ap.add_argument("--pristine", required=True)
    ap.add_argument("--spec-dir", default=str(REPO_ROOT / "tools" / "telemetry-3" / "scripts"))
    ap.add_argument("--full-entry-combat", action="store_true",
                    help="the 13 combat sites carry the reviewed full-entry callback carrier")
    ap.add_argument("--full-entry-tower", action="store_true",
                    help="the four tower sites carry the reviewed full-entry callback carrier")
    ap.add_argument("--full-entry-remaining", action="store_true",
                    help="the five B05 remaining sites carry the reviewed full-entry carrier")
    ap.add_argument("--out")
    ap.add_argument("--json")
    args = ap.parse_args()

    sys.path.insert(0, args.spec_dir)
    import patch_ring3 as spec  # noqa: E402
    sys.path.insert(0, str(REPO_ROOT / "src" / "probe" / "tools"))
    import patch_combat_carrier as combat  # noqa: E402
    full_entry = {}
    if args.full_entry_combat:
        for index, (_name, entry, _word) in enumerate(combat.ROWS):
            cave, _slot = combat.locations(index)
            full_entry[entry] = cave
    if args.full_entry_remaining:
        import patch_remaining_carrier as remaining  # noqa: E402
        # The remaining profile also carries the tower leaves; import the
        # module here so a single --full-entry-remaining run does not depend
        # on --full-entry-tower having bound the name first.
        import patch_tower_post_action as tower  # noqa: E402
        for index, (_name, entry, _word, _recorder, _code) in enumerate(remaining.ROWS):
            cave, _slot = remaining.locations(index)
            full_entry[entry] = cave
        for index, (_name, entry, _word) in enumerate(combat.ROWS):
            cave, _slot = combat.locations(index)
            full_entry[entry] = cave
        # The remaining profile also carries the tower/Dagger/Chef leaves; its
        # cave checks below already require them, so a single
        # --full-entry-remaining run needs their full-entry branches too.
        for _name, entry, _word, _recorder, cave, _slot in tower.ROWS:
            full_entry[entry] = cave
    if args.full_entry_tower:
        import patch_tower_post_action as tower  # noqa: E402
        for _name, entry, _word, _recorder, cave, _slot in tower.ROWS:
            full_entry[entry] = cave

    pat = open(args.patched, "rb").read()
    pri = open(args.pristine, "rb").read()
    segs = parse_segments(pat)
    pristine_segs = parse_segments(pri)
    rows = []

    def rec(kind, name, va, expected_hex, actual_hex, note=""):
        ok = expected_hex.upper() == actual_hex.upper()
        rows.append(dict(kind=kind, name=name, va=hex(va), expected=expected_hex.upper(),
                         actual=actual_hex.upper(), verdict="OK" if ok else "MISMATCH",
                         note=note))
        return ok

    def read_va(buf, va, size, *, segments=None, zero_fill=False, writable=False):
        image_segments = segs if segments is None else segments
        fo, how = va_to_off(image_segments, va, size)
        if writable:
            segment = seg_of(image_segments, va)
            if segment is None or not segment["initprot"] & 2:
                raise ValueError(f"callback slot is not writable: {va:#x}")
        if fo is None:
            if zero_fill and how == "zerofill":
                return "00" * size
            raise ValueError(f"range has no file-backed bytes: {va:#x}+{size:#x}")
        if how != "file" or fo + size > len(buf):
            raise ValueError(f"range is not fully file-backed: {va:#x}+{size:#x}")
        return buf[fo:fo + size].hex()

    # (A) declared flow gates plus stock entries that must stay intact.
    for name, va, exp in spec.FLOW_GATES:
        rec("FLOW", name, va, spec.flow_gate_patch(va), read_va(pat, va, 4), "declared gate")
    for name, va, expected in spec.FLOW_PRESERVED:
        rec("FLOW-preserved", name, va, expected, read_va(pat, va, 4), "stock entry retained")

    # (B) event entry+4 -> b cave ; first 4 bytes unchanged ; cave words match.
    # With --full-entry-combat the 13 combat sites instead begin one `b` into
    # the reviewed full-entry cave; the T3 recorder at their +4 stays intact.
    for name, va, exp16, idx, seg in spec.SITES:
        if (va - 0x100000000) in full_entry:
            cave = full_entry[va - 0x100000000]
            rec("EVENT-head", name, va, struct.pack("<I", combat.branch(va - 0x100000000, cave)).hex(),
                read_va(pat, va, 4), f"full-entry site={idx}")
        else:
            rec("EVENT-head", name, va, exp16[:8], read_va(pat, va, 4), f"site={idx}")
        C = spec.CAVE_BASE_VA + idx * spec.CAVE_STRIDE
        orig2 = struct.unpack("<I", bytes.fromhex(
            read_va(pri, va + 4, 4, segments=pristine_segs)))[0]
        stub = spec.b(va + 4, C)
        rec("EVENT-stub", name, va + 4, struct.pack("<I", stub).hex(), read_va(pat, va + 4, 4),
            f"b cave@{C:#x}")
        if name == CBZ_SITE:
            imm19 = (orig2 >> 5) & 0x7FFFF
            imm19 = (imm19 ^ (1 << 18)) - (1 << 18)
            cbz_target = (va + 4) + (imm19 << 2)
            words = spec.gen_cave_cbz(C, idx, seg, va, cbz_target)
        else:
            words = spec.gen_cave(C, orig2, idx, seg, va)
        # Mirror both kinds of recorder -> body-call chains from the producer.
        # A located entry is not the branch-back target after a body is added.
        if name == spec.BODY_CALL_SITE:
            words[-1] = spec.b(C + 4 * (len(words) - 1), spec.BODY_CAVE_VA)
        elif name == spec.B04_ATTACK_SCALE_NAME:
            words[-1] = spec.b(C + 4 * (len(words) - 1), spec.B04_PRE_ATTACK_SCALE_VA)
        elif name == spec.B04_ACTION_WAIT_NAME:
            words[-1] = spec.b(C + 4 * (len(words) - 1), spec.B04_PRE_ACTION_WAIT_VA)
        elif name in spec.BODY_CALL_ROW_BY_NAME:
            row_index, row_cave = spec.BODY_CALL_ROW_BY_NAME[name]
            if row_index != idx:
                raise ValueError(f"body-call site index mismatch for {name}")
            target = spec.CAVE_BASE_VA + row_cave * spec.CAVE_STRIDE
            words[-1] = spec.b(C + 4 * (len(words) - 1), target)
        expected_cave = b"".join(struct.pack("<I", w) for w in words)
        actual_cave = bytes.fromhex(read_va(pat, C, len(words) * 4))
        rec("CAVE", name, C, expected_cave.hex(), actual_cave.hex(),
            f"{len(words)} words site={idx}")

    if args.full_entry_combat or args.full_entry_tower or args.full_entry_remaining:
        base = 0x100000000
        def read_outside(buf, va, size, *, writable=False):
            off = spec.va_to_file_offset(buf, base + va, "full-entry", size=size,
                                         outside_sections=True, writable=writable)
            return buf[off:off + size].hex()
        if args.full_entry_combat:
            for index, (name, entry, _word) in enumerate(combat.ROWS):
                cave, slot = combat.locations(index)
                rec("FULL-ENTRY-CAVE", name, cave, combat.cave_bytes(index).hex(),
                    read_outside(pat, cave, 128), "full-entry callback body")
                rec("FULL-ENTRY-SLOT", name, slot, "00" * 8,
                    read_outside(pat, slot, 8, writable=True), "runtime-published slot starts zero")
        if args.full_entry_tower:
            for index, (name, _entry, _word, _recorder, cave, slot) in enumerate(tower.ROWS):
                rec("FULL-ENTRY-CAVE", "tower-"+name, cave, tower.cave_bytes(index).hex(),
                    read_outside(pat, cave, 128), "full-entry callback body")
                rec("FULL-ENTRY-SLOT", "tower-"+name, slot, "00" * 8,
                    read_outside(pat, slot, 8, writable=True), "runtime-published slot starts zero")
        if args.full_entry_remaining:
            for index, (name, _entry, _word, _recorder, _code) in enumerate(remaining.ROWS):
                cave, slot = remaining.locations(index)
                rec("FULL-ENTRY-CAVE", name, cave, remaining.cave_bytes(index).hex(),
                    read_outside(pat, cave, 128), "B05 remaining full-entry callback body")
                rec("FULL-ENTRY-SLOT", name, slot, "00" * 8,
                    read_outside(pat, slot, 8, writable=True), "runtime-published slot starts zero")
            for index, (name, _entry, _word, _recorder, cave, slot) in enumerate(tower.ROWS):
                rec("FULL-ENTRY-CAVE", "tower-"+name, cave, tower.cave_bytes(index).hex(),
                    read_outside(pat, cave, 128), "full-entry callback body")
                rec("FULL-ENTRY-SLOT", "tower-"+name, slot, "00" * 8,
                    read_outside(pat, slot, 8, writable=True), "runtime-published slot starts zero")

    # Verify the bodies reached by those tails, not merely the recorder jumps.
    # The unused part of each allocated body cave must remain zero as emitted.
    def check_body(name, cave, words, slot):
        code = b"".join(struct.pack("<I", word) for word in words)
        if len(code) > spec.CAVE_STRIDE:
            raise ValueError(f"body cave exceeds its allocation: {name}")
        expected = code.ljust(spec.CAVE_STRIDE, b"\0")
        rec("BODY-CAVE", name, cave, expected.hex(),
            read_va(pat, cave, len(expected)), "body, slot reference and zero padding")
        rec("SLOT", name, slot, "00" * 8,
            read_va(pat, slot, 8, writable=True),
            "unarmed callback slot on disk")

    entries = {name: va for name, va, _, _, _ in spec.SITES}
    b04_wrap = {name: post_index for name, _site, _cave, _row, post_index in spec.B04_WRAP_ROWS}
    # B04 special body cave (cave 35) uses the B04 pre slot and post 12.
    check_body(spec.BODY_CALL_SITE, spec.BODY_CAVE_VA,
               spec.gen_b04_body_call_cave(spec.BODY_CAVE_VA,
                                           entries[spec.BODY_CALL_SITE],
                                           spec.B04_SPECIAL_PRE_SLOT_VA,
                                           spec.b04_post_cave_va(spec.B04_SPECIAL_POST_INDEX),
                                           spec.b04_post_slot_va(spec.B04_SPECIAL_POST_INDEX)),
               spec.B04_SPECIAL_PRE_SLOT_VA)
    for row, (name, _, cave_index) in enumerate(spec.BODY_CALL_ROWS):
        cave = spec.CAVE_BASE_VA + cave_index * spec.CAVE_STRIDE
        slot = spec.BODY_SLOT_TABLE_VA + row * spec.BODY_SLOT_STRIDE
        if name in b04_wrap:
            post_index = b04_wrap[name]
            words = spec.gen_b04_body_call_cave(
                cave, entries[name], slot,
                spec.b04_post_cave_va(post_index), spec.b04_post_slot_va(post_index))
        else:
            words = spec.gen_body_call_cave_ext(cave, entries[name], slot)
        check_body(name, cave, words, slot)

    # B04 post caves, attack-scale pre cave and stamp.
    for index in range(spec.B04_POST_COUNT):
        cave = spec.b04_post_cave_va(index)
        words = spec.gen_b04_post_cave(cave, index, spec.b04_post_slot_va(index),
                                       spec.b04_last_lr_slot_va(index))
        check_body("B04POST%d" % index, cave, words, spec.b04_post_slot_va(index))
        rec("B04-LASTLR-SLOT", "B04POST%d" % index,
            spec.b04_last_lr_slot_va(index), "00" * 8,
            read_va(pat, spec.b04_last_lr_slot_va(index), 8, writable=True),
            "one-shot lr fallback starts zero")
    attack_pre = spec.B04_PRE_ATTACK_SCALE_VA
    check_body(spec.B04_ATTACK_SCALE_NAME, attack_pre,
               spec.gen_b04_body_call_cave(
                   attack_pre, entries[spec.B04_ATTACK_SCALE_NAME],
                   spec.B04_ATTACK_SCALE_PRE_SLOT_VA,
                   spec.b04_post_cave_va(spec.B04_SPECIAL_POST_INDEX - 1),
                   spec.b04_post_slot_va(spec.B04_SPECIAL_POST_INDEX - 1)),
               spec.B04_ATTACK_SCALE_PRE_SLOT_VA)
    action_wait_pre = spec.B04_PRE_ACTION_WAIT_VA
    check_body(spec.B04_ACTION_WAIT_NAME, action_wait_pre,
               spec.gen_b04_body_call_cave(
                   action_wait_pre, entries[spec.B04_ACTION_WAIT_NAME],
                   spec.B04_ACTION_WAIT_PRE_SLOT_VA,
                   spec.b04_post_cave_va(spec.B04_ACTION_WAIT_POST_INDEX),
                   spec.b04_post_slot_va(spec.B04_ACTION_WAIT_POST_INDEX)),
               spec.B04_ACTION_WAIT_PRE_SLOT_VA)
    stamp = spec.B04_CAVE_STAMP_VA
    rec("B04-STAMP", "B04", stamp,
        (spec.B04_CAVE_MAGIC + struct.pack("<I", spec.B04_POST_COUNT)).hex(),
        read_va(pat, stamp, 12), "B04 cave carrier identity")

    # uc1
    rec("UC", "uc1 Usercentrics consent-gate", UC_VA, UC_PATCH, read_va(pat, UC_VA, 4),
        "unconditional b")

    # emit surfaces must still be zero (patch only asserts them)
    rec("CELL", "emit cell", spec.CELL_VA, "00" * spec.CELL_BYTES,
        read_va(pat, spec.CELL_VA, spec.CELL_BYTES), "zero (runtime dest)")
    rec("RING", "ring", spec.RING_VA, "00" * spec.RING_BYTES,
        read_va(pat, spec.RING_VA, spec.RING_BYTES), "zero (runtime dest)")

    total = len(rows)
    ok = sum(1 for r in rows if r["verdict"] == "OK")
    mism = [r for r in rows if r["verdict"] != "OK"]

    def disp(r):
        e, a = r["expected"], r["actual"]
        if len(e) > 64 or len(a) > 64:
            e = (f"ZERO[{len(e)//2}B]" if all(c == "0" for c in e)
                 else "sha256=" + hashlib.sha256(bytes.fromhex(e)).hexdigest())
            a = (f"ZERO[{len(a)//2}B]" if all(c == "0" for c in a)
                 else "sha256=" + hashlib.sha256(bytes.fromhex(a)).hexdigest())
        return e, a

    lines = ["KIND\tNAME\tVA\tEXPECTED\tACTUAL\tVERDICT\tNOTE"]
    for r in rows:
        e, a = disp(r)
        lines.append("\t".join([r["kind"], r["name"], r["va"], e, a, r["verdict"], r["note"]]))
    table = "\n".join(lines) + "\n"
    if args.out:
        open(args.out, "w").write(table)

    summary = dict(patched=args.patched, patched_sha256=sha256_file(args.patched),
                   pristine=args.pristine, pristine_sha256=sha256_file(args.pristine),
                   total=total, ok=ok, mismatches=len(mism),
                   mismatched=[r["name"] for r in mism])
    if args.json:
        open(args.json, "w").write(json.dumps(summary, indent=2))
    print(table)
    print(f"SUMMARY total={total} ok={ok} mismatch={len(mism)}")
    return 0 if not mism else 1


if __name__ == "__main__":
    sys.exit(main())
