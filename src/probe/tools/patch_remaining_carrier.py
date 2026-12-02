#!/usr/bin/env python3
"""Install the five remaining-runtime full-entry carriers into a NEW output file.

The iOS pinned image forbids runtime __TEXT writes (no mprotect/vm_protect/
RWX/JIT), so the five original remaining entries get one 4-byte `b` each into a
zero __TEXT leaf, exactly like the accepted combat/tower carriers:

    adrp x16, slot@PAGE
    add  x16, x16, #slot@PAGEOFF
    ldar x16, [x16]          ; acquire: the probe publishes the callback
    cbz  x16, cave+32
    br   x16                 ; unchanged SP/LR and argument registers
    ...zero padding...
    <displaced first stock word>
    b entry+4

A zero slot replays the displaced stock word and continues at `entry+4`, i.e.
the existing T3 entry+4 recorder, so the stock body is unchanged until the
probe arms the slot.  The callback calls `cave+32` as the original.  This tool
writes only the entry branch and the cave; the probe owns the writable slot.

Allocation (granted to B05): cave `[0x10136A980,0x10136C000)` (0x1680, five
leaves), slot `[0x101609D90,0x10160A000)` (0x270, five 8-byte slots).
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
CAVE_BASE = 0x136a980
CAVE_STRIDE = 0x480
SLOT_BASE = 0x1609d90
SLOT_STRIDE = 0x08
# (name, entry, displaced first stock word, T3 entry+4 recorder word, leaf code bytes)
ROWS = [
    ('remaining-fixed', 0x62827c, 0xa9be4ff4, 0x1434f980, 0x30),
    ('remaining-whole', 0x628824, 0x5284e208, 0x1434f836, 0x30),
    ('remaining-spawn-helper', 0x60c79c, 0xd104c3ff, 0x14356878, 0x30),
    ('remaining-transform', 0x57a1e4, 0xa9bd57f6, 0x1437b286, 0x30),
    ('remaining-eligible', 0x60fa1c, 0xf940c008, 0x14355cb8, 0x30),
]


def load(name, relative):
    spec = importlib.util.spec_from_file_location(name, ROOT / relative)
    assert spec and spec.loader
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


def locations(index):
    return CAVE_BASE + index * CAVE_STRIDE, SLOT_BASE + index * SLOT_STRIDE


def branch(pc, target):
    delta = target - pc
    if delta % 4 or not -(1 << 27) <= delta < (1 << 27):
        raise ValueError('remaining B range')
    return 0x14000000 | ((delta >> 2) & 0x3ffffff)


def cave_bytes(index):
    _name, entry, original, _recorder, _code = ROWS[index]
    cave, slot = locations(index)
    page_delta = ((slot & ~0xfff) - (cave & ~0xfff)) >> 12
    if not -(1 << 20) <= page_delta < 1 << 20:
        raise ValueError('remaining ADRP range')
    words = [0xd503201f] * 32
    words[0] = 0x90000010 | ((page_delta & 3) << 29) | (((page_delta >> 2) & 0x7ffff) << 5)
    words[1] = 0x91000210 | ((slot & 0xfff) << 10)   # add x16,x16,#slot page offset
    words[2] = 0xc8dffe10                            # ldar x16,[x16]
    words[3] = 0xb40000b0                            # cbz x16,cave+32
    words[4] = 0xd61f0200                            # br x16
    words[8] = original
    words[9] = branch(cave + 36, entry + 4)
    return struct.pack('<32I', *words)


def allocations():
    rows = []
    for index, (name, _entry, _original, _recorder, _code) in enumerate(ROWS):
        cave, slot = locations(index)
        rows.extend([dict(name='B05 '+name+' cave', kind='cave', va=BASE + cave, size=CAVE_STRIDE),
                     dict(name='B05 '+name+' slot', kind='slot', va=BASE + slot, size=SLOT_STRIDE)])
    return rows


def contract():
    pa = load('remaining_pa', 'src/probe/tools/patch_app_buildtime.py')
    # The shared contract already loads the combat, native-step and B14 runner
    # producer rows; only this tool's own leaves are appended here.
    return pa.patch_allocation_contract() + allocations()


def transform(data):
    pa = load('remaining_preflight', 'src/probe/tools/patch_app_buildtime.py')
    ring = load('remaining_mapping', 'tools/telemetry-3/scripts/patch_ring3.py')
    ranges = contract()
    pa.validate_patch_allocations(ranges)
    edits = []
    for index, (name, entry, original, recorder, _code) in enumerate(ROWS):
        cave, slot = locations(index)
        e = ring.va_to_file_offset(data, BASE + entry, name, size=8)
        c = ring.va_to_file_offset(data, BASE + cave, name + ' cave', size=CAVE_STRIDE,
                                   outside_sections=True)
        s = ring.va_to_file_offset(data, BASE + slot, name + ' slot', size=SLOT_STRIDE,
                                   writable=True, outside_sections=True)
        if struct.unpack_from('<II', data, e) != (original, recorder):
            raise ValueError(name + ' entry/recorder mismatch')
        if any(data[c:c + CAVE_STRIDE]) or any(data[s:s + SLOT_STRIDE]):
            raise ValueError(name + ' allocation occupied')
        edits.extend([
            dict(name=name + ' entry', offset=e, before=data[e:e + 4].hex(),
                 after=struct.pack('<I', branch(entry, cave)).hex()),
            dict(name=name + ' cave', offset=c, before=data[c:c + 0x80].hex(),
                 after=cave_bytes(index).hex()),
        ])
    out = bytearray(data)
    for edit in edits:
        after = bytes.fromhex(edit['after'])
        out[edit['offset']:edit['offset'] + len(after)] = after
    return bytes(out), edits, ranges


def header():
    lines = ['#pragma once', '#include <cstdint>',
             '// Generated by patch_remaining_carrier.py. Five B05 remaining entries.',
             'namespace crprobe { namespace remaining_carrier {',
             'struct Row {std::uint64_t entry,cave,slot;std::uint32_t original;std::uint32_t recorder;};',
             'inline constexpr Row kRows[]={']
    for index, (_name, entry, original, recorder, _code) in enumerate(ROWS):
        cave, slot = locations(index)
        lines.append('{0x%x,0x%x,0x%x,0x%x,0x%x},' % (entry, cave, slot, original, recorder))
    lines += ['};', '}}', '']
    return '\n'.join(lines)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    for name in ('input', 'pristine', 'out', 'manifest', 'header'):
        p.add_argument('--' + name, type=Path, required=name in ('input', 'pristine'))
    p.add_argument('--device', action='store_true',
                   help='platform-2 device product: structural gates instead of a fixed input SHA')
    p.add_argument('--verify', action='store_true',
                   help='re-read the five entry branches and cave bodies of an installed main')
    a = p.parse_args()
    data, pristine = a.input.read_bytes(), a.pristine.read_bytes()
    profile = load('remaining_profile', 'scripts/verify/generate_homebrew_image_profile.py')
    if a.verify:
        ring = load('remaining_verify_ring', 'tools/telemetry-3/scripts/patch_ring3.py')
        for index, (name, entry, _original, recorder, _code) in enumerate(ROWS):
            cave, slot = locations(index)
            e = ring.va_to_file_offset(data, BASE + entry, name, size=8)
            c = ring.va_to_file_offset(data, BASE + cave, name + ' cave', size=CAVE_STRIDE,
                                       outside_sections=True)
            s = ring.va_to_file_offset(data, BASE + slot, name + ' slot', size=SLOT_STRIDE,
                                       writable=True, outside_sections=True)
            if struct.unpack_from('<I', data, e)[0] != branch(entry, cave):
                raise ValueError(f'{name}: full-entry branch missing')
            if struct.unpack_from('<I', data, e + 4)[0] != recorder:
                raise ValueError(f'{name}: T3 entry+4 recorder changed')
            if data[c:c + 0x80] != cave_bytes(index):
                raise ValueError(f'{name}: full-entry cave mismatch')
            if any(data[s:s + SLOT_STRIDE]):
                raise ValueError(f'{name}: slot is not zero on disk')
        print(json.dumps({'verify': 'OK', 'entries': len(ROWS), 'sha256': hashlib.sha256(data).hexdigest()}))
        return
    if hashlib.sha256(pristine).hexdigest() != profile.PRISTINE_SHA:
        raise ValueError('unreviewed pristine SHA256')
    facts_in = profile.layout(data)
    old = profile.layout(pristine)
    if a.device:
        if facts_in['platform'] != profile.DEVICE_PLATFORM:
            raise ValueError('device remaining carrier: platform is not 2')
        if (facts_in['text_offset'], facts_in['text_size']) != (old['text_offset'], old['text_size']):
            raise ValueError('device remaining carrier: text layout changed')
        schema = 'device-remaining-carrier.v1'
    else:
        raise ValueError('remaining carrier is installed on the device product lane only')
    if a.out is None or a.manifest is None or a.header is None:
        raise SystemExit('--out/--manifest/--header are required for install')
    destinations = [a.out, a.manifest, a.header]
    protected = {a.input.resolve(), a.pristine.resolve()}
    if len({x.resolve() for x in destinations}) != len(destinations):
        raise ValueError('aliased outputs')
    if any(x.exists() or x.resolve() in protected for x in destinations):
        raise ValueError('output exists or aliases input')
    patched, edits, ranges = transform(data)
    manifest = {'schema': schema,
                'input_sha256': hashlib.sha256(data).hexdigest(),
                'output_before_sign_sha256': hashlib.sha256(patched).hexdigest(),
                'edits': edits, 'allocations': ranges, 'runtime_verified': False}
    for path, content in ((a.out, patched), (a.header, header().encode()),
                          (a.manifest, (json.dumps(manifest, indent=2) + '\n').encode())):
        with path.open('xb') as f:
            f.write(content)
    print(json.dumps({'output': str(a.out),
                      'sha256': manifest['output_before_sign_sha256'],
                      'entries': len(ROWS), 'edits': len(edits)}))


if __name__ == '__main__':
    main()
