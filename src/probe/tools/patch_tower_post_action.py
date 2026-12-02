#!/usr/bin/env python3
"""Tower (Dagger + Chef) init/tick full-entry continuations.

CU-000396..CU-000399 / CU-000408: the four original ActionRuntime entry points
get a real build-time carrier.  Each entry keeps its existing T3 `entry+4`
recorder; entry[0..4) becomes `b cave`.  The cave publishes the C++ wrapper
through a writable __J_W slot (LDAR acquire), or replays the displaced stock
first word and continues at `entry+4` when the slot is zero.  The C++ wrapper
calls the callable original (cave+32) exactly once, then captures.

The four rows extend `patch_dagger_post_action.py` to the full tower set.  The
new candidate is a distinct pinned profile; the Dagger-only candidate remains
reproducible from its own producer for history.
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
INPUT_SHA = '846073f614d0ec3e509594c133bb38ab87d05a52feb8e86659c4d4996af30170'
DEVICE_GEOMETRY = (2, 132, 14592)

# Known earlier device topology: candidates assembled before the two B11 Home
# sections (__crprobe_home/__crprobe_home2, 2 x 80 bytes) existed carry the same
# platform and command count with 160 fewer load-command bytes. The whole-image
# identity gate below still applies to both.
LEGACY_DEVICE_GEOMETRIES = ((2, 132, 14512), (2, 132, 14352))
DEVICE_PROFILE_NAMESPACE = 'tower_device_pin'
DEVICE_PROFILE_NAME = 'homebrew-tower-device-001'
# (name, entry, displaced first word, existing T3 recorder word, cave, slot)
ROWS = [
    ('dagger-init', 0x62fc38, 0xa9be4ff4, 0x1434dcd1, 0x136a780, 0x1609b70),
    ('dagger-tick', 0x62fc64, 0xa9bc5ff8, 0x1434dce6, 0x136a800, 0x1609b78),
    # B06 leaf ownership (actual leaves, not an envelope): dagger-init A780,
    # dagger-tick A800, chef-init A880, chef-tick A900. B05 was granted the
    # unused tail [0x10136A980,0x10136C000) for its five remaining carriers;
    # this script does not write or own that tail.
    ('chef-init', 0x6333cc, 0xa9be4ff4, 0x1434cf2c, 0x136a880, 0x1609d80),
    ('chef-tick', 0x633450, 0xa9ba6ffc, 0x1434cf2b, 0x136a900, 0x1609d88),
]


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
        raise ValueError('tower B range')
    return 0x14000000 | ((delta >> 2) & 0x3ffffff)


def locations(index):
    _, _, _, _, cave, slot = ROWS[index]
    return cave, slot


def cave_bytes(index):
    _, entry, original, _, cave, slot = ROWS[index]
    page = ((slot & ~4095) - (cave & ~4095)) >> 12
    if not -(1 << 20) <= page < 1 << 20:
        raise ValueError('tower ADRP range')
    words = [0xd503201f] * 32
    words[0] = 0x90000010 | ((page & 3) << 29) | (((page >> 2) & 0x7ffff) << 5)
    words[1] = 0x91000210 | ((slot & 4095) << 10)  # add x16,x16,#slot page offset
    words[2] = 0xc8dffe10  # ldar x16,[x16]: acquire published original/context
    words[3] = 0xb40000b0  # cbz x16,cave+32
    words[4] = 0xd61f0200  # tail BR, preserve SP/LR and argument registers
    words[8] = original
    words[9] = branch(cave + 36, entry + 4)
    return struct.pack('<32I', *words)


def allocations():
    rows = []
    for index, (name, _, _, _, cave, slot) in enumerate(ROWS):
        rows.extend([dict(name='tower-'+name+' cave', kind='cave', va=BASE+cave, size=128),
                     dict(name='tower-'+name+' slot', kind='slot', va=BASE+slot, size=8)])
    return rows


def contract():
    # The shared contract already loads the combat, native-step and B14 runner
    # producer rows; only this tool's own leaves are appended here.
    return load('tower_pa', 'src/probe/tools/patch_app_buildtime.py').patch_allocation_contract() + allocations()


def transform(data):
    pa = load('tower_preflight', 'src/probe/tools/patch_app_buildtime.py')
    ring = load('tower_mapping', 'tools/telemetry-3/scripts/patch_ring3.py')
    ranges = contract()
    pa.validate_patch_allocations(ranges)
    edits = []
    for index, (name, entry, original, recorder, cave, slot) in enumerate(ROWS):
        e = ring.va_to_file_offset(data, BASE+entry, name, size=8)
        c = ring.va_to_file_offset(data, BASE+cave, name+' cave', size=128, outside_sections=True)
        s = ring.va_to_file_offset(data, BASE+slot, name+' slot', size=8, writable=True, outside_sections=True)
        if struct.unpack_from('<II', data, e) != (original, recorder):
            raise ValueError(name+' entry/recorder mismatch')
        if any(data[c:c+128]) or any(data[s:s+8]):
            raise ValueError(name+' allocation occupied')
        edits.extend([dict(name=name+' entry', offset=e, before=data[e:e+4].hex(),
                          after=struct.pack('<I', branch(entry, cave)).hex()),
                      dict(name=name+' cave', offset=c, before=data[c:c+128].hex(),
                           after=cave_bytes(index).hex())])
    out = bytearray(data)
    for edit in edits:
        value = bytes.fromhex(edit['after'])
        out[edit['offset']:edit['offset']+len(value)] = value
    return bytes(out), edits, ranges


def header():
    lines = ['#pragma once', '#include <cstdint>',
             '// Generated by patch_tower_post_action.py; rows 0/1 Dagger, 2/3 Chef.',
             'namespace crprobe { namespace dagger_carrier {',
             'struct Row {std::uint64_t entry,cave,slot;std::uint32_t original,recorder;};',
             'inline constexpr Row kRows[]={']
    for _, entry, word, recorder, cave, slot in ROWS:
        lines.append('{0x%x,0x%x,0x%x,0x%x,0x%x},' % (entry, cave, slot, word, recorder))
    return '\n'.join(lines + ['};', '}}', ''])


def device_profile(data, pristine, patched):
    profile = load('tower_device_profile', 'scripts/verify/generate_homebrew_image_profile.py')
    if hashlib.sha256(pristine).hexdigest() != profile.PRISTINE_SHA:
        raise ValueError('pristine is not the pinned device client')
    facts, old = profile.layout(data), profile.layout(pristine)
    platform = DEVICE_GEOMETRY[0]
    if facts['platform'] != platform:
        raise ValueError(f'device platform {facts["platform"]} != {platform}')
    actual = (facts['platform'], facts['load_command_count'], facts['load_command_bytes'])
    if actual != DEVICE_GEOMETRY and actual not in LEGACY_DEVICE_GEOMETRIES:
        raise ValueError('device load-command geometry mismatch '
                         f'({facts["load_command_count"]}/{facts["load_command_bytes"]})')
    if facts['uuid'] != profile.UUID or old['uuid'] != profile.UUID:
        raise ValueError('device UUID mismatch')
    if (facts['text_offset'], facts['text_size']) != (old['text_offset'], old['text_size']):
        raise ValueError('device text layout changed')
    if 'slots' not in facts:
        raise ValueError('device __crprobe_slots section absent')
    described = profile.describe(patched, pristine, platform=platform)
    rendered = profile.render(described, namespace=DEVICE_PROFILE_NAMESPACE,
                              name=DEVICE_PROFILE_NAME, text_identity=True)
    return profile, described, rendered

def device_verify(data, pristine, header, manifest):
    ring = load('tower_device_mapping', 'tools/telemetry-3/scripts/patch_ring3.py')
    for index, (name, entry, original, recorder, cave, slot) in enumerate(ROWS):
        e = ring.va_to_file_offset(data, BASE+entry, name, size=8)
        c = ring.va_to_file_offset(data, BASE+cave, name+' cave', size=128, outside_sections=True)
        s = ring.va_to_file_offset(data, BASE+slot, name+' slot', size=8, writable=True, outside_sections=True)
        if struct.unpack_from('<I', data, e)[0] != branch(entry, cave):
            raise ValueError(name+' entry branch missing')
        if data[c:c+128] != cave_bytes(index):
            raise ValueError(name+' cave body mismatch')
        if any(data[s:s+8]):
            raise ValueError(name+' slot is not empty on disk')
        if struct.unpack_from('<I', data, e+4)[0] != recorder:
            raise ValueError(name+' recorder word mismatch')
    if manifest is not None:
        record = json.loads(manifest.read_text())
        if record.get('profile_header_sha256') not in (None, hashlib.sha256(header.read_bytes()).hexdigest()):
            raise ValueError('device tower manifest profile-header hash mismatch')
    profile, facts, rendered = device_profile(data, pristine, data)
    if header is None or rendered != header.read_text():
        raise ValueError('generated device tower profile header drift (regenerate intentionally)')
    print(json.dumps({'verify': 'OK', 'text_sha': facts['text_sha'],
                      'ranges': len(facts['ranges']), 'profile': DEVICE_PROFILE_NAME,
                      'entries': len(ROWS), 'geometry': list(DEVICE_GEOMETRY)}))
    return facts

def main():
    p = argparse.ArgumentParser(description=__doc__)
    for key in ('input', 'pristine', 'out', 'manifest', 'header', 'profile-header', 'main'):
        p.add_argument('--'+key, type=Path)
    p.add_argument('--device', action='store_true')
    p.add_argument('--in-place', action='store_true')
    p.add_argument('--verify', action='store_true')
    a = p.parse_args()
    if a.pristine is None:
        raise SystemExit('--pristine is required')
    pristine = a.pristine.read_bytes()
    if a.device:
        if a.main is None:
            raise SystemExit('--main is required for the device lane')
        data = a.main.read_bytes()
        if a.verify:
            if a.header is None:
                raise SystemExit('--header is required for --verify')
            device_verify(data, pristine, a.header, a.manifest)
            return 0
        if not a.in_place or a.manifest is None or a.header is None or a.profile_header is None:
            raise SystemExit('device install requires --in-place --manifest --header --profile-header')
        patched, edits, ranges = transform(data)
        _, facts, rendered = device_profile(patched, pristine, patched)
        manifest = dict(schema='device-tower-post-action.v1', input_sha256=hashlib.sha256(data).hexdigest(),
                        pristine_sha256=hashlib.sha256(pristine).hexdigest(),
                        output_before_sign_sha256=hashlib.sha256(patched).hexdigest(),
                        edits=edits, allocations=ranges, profile=facts,
                        profile_header_sha256=hashlib.sha256(rendered.encode()).hexdigest(),
                        runtime_verified=False)
        carrier = header().encode()
        a.main.write_bytes(patched)
        a.header.write_bytes(carrier)
        a.profile_header.write_text(rendered)
        a.manifest.write_text(json.dumps(manifest, indent=2) + '\n')
        print(json.dumps({'output_before_sign_sha256': manifest['output_before_sign_sha256'],
                          'edits': len(edits), 'ranges': len(facts['ranges']),
                          'profile': DEVICE_PROFILE_NAME, 'geometry': list(DEVICE_GEOMETRY)}))
        return 0
    if a.input is None or a.out is None or a.manifest is None or a.header is None or a.profile_header is None:
        raise SystemExit('--input/--out/--manifest/--header/--profile-header are required')
    paths = [a.out, a.manifest, a.header, a.profile_header]
    if len({x.resolve() for x in paths}) != len(paths) or any(
            x.exists() or x.resolve() in {a.input.resolve(), a.pristine.resolve()} for x in paths):
        raise ValueError('output exists or aliases input')
    data = a.input.read_bytes()
    profile = load('tower_profile', 'scripts/verify/generate_homebrew_image_profile.py')
    if hashlib.sha256(data).hexdigest() != INPUT_SHA or hashlib.sha256(pristine).hexdigest() != profile.PRISTINE_SHA:
        raise ValueError('unreviewed input SHA256')
    patched, edits, ranges = transform(data)
    facts = profile.describe(patched, pristine)
    rendered = profile.render(facts).replace('namespace crprobe { namespace homebrew_image_pin {',
        'namespace crprobe { namespace dagger_image_pin {').replace(
        '"homebrew-mac-men2-001"', '"homebrew-tower-post-action-001"')
    manifest = dict(schema='homebrew-tower-post-action.v1', input_sha256=INPUT_SHA,
                    pristine_sha256=profile.PRISTINE_SHA,
                    output_before_sign_sha256=hashlib.sha256(patched).hexdigest(),
                    edits=edits, allocations=ranges, profile=facts, runtime_verified=False)
    for path, value in [(a.out, patched), (a.header, header().encode()),
                        (a.profile_header, rendered.encode()),
                        (a.manifest, (json.dumps(manifest, indent=2)+'\n').encode())]:
        with path.open('xb') as f:
            f.write(value)
    print(json.dumps(dict(sha256=manifest['output_before_sign_sha256'], edits=len(edits),
                          ranges=len(facts['ranges']))))


if __name__ == '__main__':
    main()
