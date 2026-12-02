#!/usr/bin/env python3
"""One build-time, full-entry native step carrier for the pinned local-resume image.

Only a fresh output is written; the input, pristine executable and old pins are
never edited. The callback slot is RW DATA; no runtime instruction is modified.
"""
from __future__ import annotations
import argparse
import hashlib
import importlib.util
import json
from pathlib import Path
import struct
import sys

ROOT = Path(__file__).resolve().parents[3]
BASE = 0x100000000
INPUT_SHA = '2ffe1021a9dd4ad52dea6072565cba76ba159d24bf80f4c732a2cc93737e7c76'
ENTRY = 0x711bac
CAVE = 0x136a700
SLOT = 0x1609b68
ORIGINAL = 0xa9be4ff4  # stp x20,x19,[sp,#-32]!
SECOND = 0xa9017bfd    # stp x29,x30,[sp,#16]
SIZE = 128


def load(name, relative):
    spec = importlib.util.spec_from_file_location(name, ROOT / relative)
    assert spec and spec.loader
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


def branch(pc, target):
    delta = target - pc
    if delta % 4 or not -(1 << 27) <= delta < (1 << 27):
        raise ValueError('native step B range')
    return 0x14000000 | ((delta >> 2) & 0x3ffffff)


def cave_bytes():
    page_delta = ((SLOT & ~0xfff) - (CAVE & ~0xfff)) >> 12
    if not -(1 << 20) <= page_delta < (1 << 20):
        raise ValueError('native step ADRP range')
    words = [0xd503201f] * 32
    words[0] = 0x90000010 | ((page_delta & 3) << 29) | (((page_delta >> 2) & 0x7ffff) << 5)
    words[1] = 0xf9400210 | (((SLOT & 0xfff) // 8) << 10)  # ldr x16,[x16,#slot]
    words[2] = 0xb4000010 | (6 << 5)  # cbz x16,cave+32 (zero-slot stock fallback)
    words[3] = 0xd61f0200  # br x16: preserve x0, SP, LR and caller return address
    words[8] = ORIGINAL
    words[9] = branch(CAVE + 36, ENTRY + 4)
    return struct.pack('<32I', *words)


def allocations():
    return [dict(name='native-step cave', kind='cave', va=BASE+CAVE, size=SIZE),
            dict(name='native-step slot', kind='slot', va=BASE+SLOT, size=8)]


def transform(data):
    pa = load('native_step_allocations', 'src/probe/tools/patch_app_buildtime.py')
    ring = load('native_step_mapping', 'tools/telemetry-3/scripts/patch_ring3.py')
    # The shared contract already includes the combat kRows table, the B01
    # native-step rows and the B14 runner carriers (each producer is loaded by
    # patch_app_buildtime.patch_allocation_contract), so appending them again
    # would double-book them.
    contract = pa.patch_allocation_contract()
    pa.validate_patch_allocations(contract)
    e = ring.va_to_file_offset(data, BASE+ENTRY, 'native step entry', size=8)
    c = ring.va_to_file_offset(data, BASE+CAVE, 'native step cave', size=SIZE, outside_sections=True)
    s = ring.va_to_file_offset(data, BASE+SLOT, 'native step slot', size=8, writable=True, outside_sections=True)
    if struct.unpack_from('<II', data, e) != (ORIGINAL, SECOND):
        raise ValueError('native step original entry mismatch')
    if any(data[c:c+SIZE]) or any(data[s:s+8]):
        raise ValueError('native step allocation occupied')
    edits = [dict(name='native-step entry', offset=e, before=data[e:e+4].hex(),
                  after=struct.pack('<I', branch(ENTRY, CAVE)).hex()),
             dict(name='native-step cave', offset=c, before=data[c:c+SIZE].hex(),
                  after=cave_bytes().hex())]
    out = bytearray(data)
    for edit in edits:
        value = bytes.fromhex(edit['after'])
        out[edit['offset']:edit['offset']+len(value)] = value
    return bytes(out), edits, contract


def render_native_header(f, profile):
    # Reuse the existing complete executable/disk identity generator; only the
    # namespace and the NEW candidate name differ. The prior pin stays intact.
    text = profile.render(f)
    assert 'namespace crprobe { namespace homebrew_image_pin {' in text
    assert '"homebrew-mac-men2-001"' in text
    return text.replace('namespace crprobe { namespace homebrew_image_pin {',
                        'namespace crprobe { namespace native_step_image_pin {').replace(
                        '"homebrew-mac-men2-001"', '"homebrew-native-step-001"')


def main():
    p = argparse.ArgumentParser(description=__doc__)
    for key in ('input', 'pristine', 'out', 'manifest', 'profile-header'):
        p.add_argument('--'+key, type=Path, required=True)
    a = p.parse_args()
    paths = [a.out, a.manifest, a.profile_header]
    if len({x.resolve() for x in paths}) != len(paths) or any(
            x.exists() or x.resolve() in {a.input.resolve(), a.pristine.resolve()} for x in paths):
        raise ValueError('output exists or aliases an input')
    data, pristine = a.input.read_bytes(), a.pristine.read_bytes()
    profile = load('native_step_profile', 'scripts/verify/generate_homebrew_image_profile.py')
    if hashlib.sha256(data).hexdigest() != INPUT_SHA or hashlib.sha256(pristine).hexdigest() != profile.PRISTINE_SHA:
        raise ValueError('unreviewed input SHA256')
    patched, edits, contract = transform(data)
    facts = profile.describe(patched, pristine)
    manifest = dict(schema='homebrew-native-step.v1', input_sha256=INPUT_SHA,
                    pristine_sha256=profile.PRISTINE_SHA,
                    output_before_sign_sha256=hashlib.sha256(patched).hexdigest(),
                    edits=edits, allocations=contract, profile=facts, runtime_verified=False)
    for path, content in ((a.out, patched),
                          (a.manifest, (json.dumps(manifest, indent=2)+'\n').encode()),
                          (a.profile_header, render_native_header(facts, profile).encode())):
        with path.open('xb') as out:
            out.write(content)
    print(json.dumps(dict(sha256=manifest['output_before_sign_sha256'], edits=len(edits),
                          ranges=len(facts['ranges']), output=str(a.out))))

if __name__ == '__main__':
    main()
