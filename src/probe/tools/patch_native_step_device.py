#!/usr/bin/env python3
"""Install the reviewed full-entry stock-step carrier into the DEVICE product main.

The Catalyst lane keeps its own pinned input/profile (`patch_native_step.py`).
This tool is the platform-2 counterpart:

  * input: the assembled device product main AFTER every build-time patch and
    load-command insertion, BEFORE the final signature (platform 2, 132/14512,
    UUID 106634aa..., text layout equal to the pinned pristine device client);
  * edit: one `b` at ENTRY -> CAVE, one 128-byte cave (zero slot => stock
    fallback), one writable slot published only after runtime verification;
  * gates: the pristine entry words, an empty cave/slot, the presence of the
    generated __crprobe_slots section, and the device text layout. No runtime
    __TEXT write and no probe-stepper substitution.

Two operations:

  patch_native_step_device.py --app NR.app --in-place --emit-manifest M --profile-header H
  patch_native_step_device.py --verify --app NR.app --header H [--manifest M]

`--verify` regenerates the device profile from the final main and requires the
checked-in generated header to match byte-for-byte; it also re-reads the entry
branch, cave body and the (zero) disk slot. Signing does not change __text or
the load-command count, so the profile is the same before and after the final
ad-hoc signature; the runtime verifier uses text/ranges identity for platform 2
and does not require the whole-image signature geometry.
"""
from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
from pathlib import Path
import plistlib
import struct
import sys

ROOT = Path(__file__).resolve().parents[3]
BASE = 0x100000000
PRISTINE_SHA = 'efc0701b1d727f1e95136a39b2ade4831aeaae9a97a87e98c14cf3e1d452ccf9'
UUID = '106634aaa96e4e05946af30a92b1ef84'
DEVICE_GEOMETRY = (2, 132, 14592)

# Known earlier device topology: candidates assembled before the two B11 Home
# sections (__crprobe_home/__crprobe_home2, 2 x 80 bytes) existed carry the same
# platform and command count with 160 fewer load-command bytes. The whole-image
# identity gate below still applies to both.
LEGACY_DEVICE_GEOMETRIES = ((2, 132, 14512), (2, 132, 14352))
PROFILE_NAMESPACE = 'native_step_device_pin'
PROFILE_NAME = 'homebrew-native-step-device-001'
ENTRY = 0x711bac
CAVE = 0x136a700
SLOT = 0x1609b68
SIZE = 128


def load(name, relative):
    spec = importlib.util.spec_from_file_location(name, ROOT / relative)
    assert spec and spec.loader
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


def sha(data):
    return hashlib.sha256(data).hexdigest()


def main_executable(app: Path) -> Path:
    plist = app / 'Info.plist'
    if not plist.is_file():
        raise ValueError(f'missing Info.plist: {plist}')
    name = plistlib.loads(plist.read_bytes())['CFBundleExecutable']
    return app / name


def render_device_header(facts, profile):
    return profile.render(facts, namespace=PROFILE_NAMESPACE, name=PROFILE_NAME, text_identity=True)


def va_to_off(data: bytes, va: int, name: str, *, size: int = 4, outside: bool = False,
              writable: bool = False):
    ring = load('native_step_device_mapping', 'tools/telemetry-3/scripts/patch_ring3.py')
    try:
        return ring.va_to_file_offset(data, BASE + va, name, size=size,
                                      outside_sections=outside, writable=writable)
    except Exception:
        return None


def device_gates(data: bytes, pristine: bytes):
    profile = load('native_step_device_profile', 'scripts/verify/generate_homebrew_image_profile.py')
    facts = profile.layout(data)
    old = profile.layout(pristine)
    platform = DEVICE_GEOMETRY[0]
    if facts['platform'] != platform:
        raise ValueError(f'device platform {facts["platform"]} != {platform}')
    actual = (facts['platform'], facts['load_command_count'], facts['load_command_bytes'])
    if actual != DEVICE_GEOMETRY and actual not in LEGACY_DEVICE_GEOMETRIES:
        raise ValueError('device load-command geometry mismatch '
                         f'({facts["load_command_count"]}/{facts["load_command_bytes"]})')
    if facts['uuid'] != UUID or old['uuid'] != UUID:
        raise ValueError('device UUID mismatch')
    if (facts['text_offset'], facts['text_size']) != (old['text_offset'], old['text_size']):
        raise ValueError('device text layout changed')
    if 'slots' not in facts:
        raise ValueError('device __crprobe_slots section absent')
    return profile, facts


def verify_installed(data: bytes, pristine: bytes, header: Path | None, manifest: Path | None,
                     structural_only: bool = False):
    native = load('native_step_device', 'src/probe/tools/patch_native_step.py')
    profile, _ = device_gates(data, pristine)
    e = va_to_off(pristine, ENTRY, 'device entry', size=8)
    if e is None:
        raise ValueError('entry not mapped')
    c = va_to_off(pristine, CAVE, 'device cave', size=SIZE, outside=True)
    if c is None:
        raise ValueError('cave not mapped')
    if struct.unpack_from('<I', data, e)[0] != native.branch(ENTRY, CAVE):
        raise ValueError('device entry branch missing')
    if data[c:c + SIZE] != native.cave_bytes():
        raise ValueError('device cave body mismatch')
    s = va_to_off(pristine, SLOT, 'device slot', size=8, writable=True, outside=True)
    if s is None or any(data[s:s + 8]):
        raise ValueError('device slot is not empty on disk')
    facts = profile.describe(data, pristine, platform=DEVICE_GEOMETRY[0])
    if not structural_only:
        rendered = render_device_header(facts, profile)
        if header is None or rendered != header.read_text():
            raise ValueError('generated device profile header drift (regenerate intentionally)')
        if manifest is not None:
            record = json.loads(manifest.read_text())
            # output_before_sign_sha256 covers the pre-sign install output; signing
            # rewrites LINKEDIT, so the final file hash differs by design. The
            # stable identity is the text/profile header checked above.
            if record.get('profile_header_sha256') not in (None, sha(header.read_bytes())):
                raise ValueError('device manifest profile-header hash mismatch')
    record = {'verify': 'OK', 'text_sha': facts['text_sha'],
              'ranges': len(facts['ranges']),
              'entry': hex(ENTRY), 'cave': hex(CAVE), 'slot': hex(SLOT)}
    if structural_only:
        record['structural_only'] = True
    else:
        record['profile'] = PROFILE_NAME
    print(json.dumps(record))
    return facts


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--app', type=Path)
    p.add_argument('--main', type=Path)
    p.add_argument('--pristine', type=Path, required=True)
    p.add_argument('--structural-only', action='store_true')
    p.add_argument('--in-place', action='store_true')
    p.add_argument('--emit-manifest', type=Path)
    p.add_argument('--profile-header', type=Path)
    p.add_argument('--verify', action='store_true')
    p.add_argument('--header', type=Path)
    p.add_argument('--manifest', type=Path)
    a = p.parse_args()
    if a.app is None and a.main is None:
        raise SystemExit('--app or --main required')
    pristine = a.pristine.read_bytes()
    if sha(pristine) != PRISTINE_SHA:
        raise ValueError('pristine is not the pinned device client')
    main_path = a.main if a.main is not None else main_executable(a.app)
    data = main_path.read_bytes()

    if a.verify:
        verify_installed(data, pristine, a.header, a.manifest, a.structural_only)
        return 0

    if not a.in_place:
        raise SystemExit('only --in-place installation is supported (no candidate copies)')
    native = load('native_step_device', 'src/probe/tools/patch_native_step.py')
    profile, _ = device_gates(data, pristine)
    patched, edits, contract = native.transform(data)
    device_gates(patched, pristine)
    if a.emit_manifest is None or a.profile_header is None:
        raise SystemExit('--emit-manifest and --profile-header are required for install')
    for path in (a.emit_manifest, a.profile_header):
        if path.exists():
            raise ValueError(f'output exists: {path}')
    facts = profile.describe(patched, pristine, platform=DEVICE_GEOMETRY[0])
    rendered = render_device_header(facts, profile)
    manifest = dict(schema='device-native-step.v1', target='ios-device',
                    input_sha256=sha(data), pristine_sha256=PRISTINE_SHA,
                    output_before_sign_sha256=sha(patched), edits=edits, allocations=contract,
                    profile=facts, profile_header_sha256=sha(rendered.encode()),
                    runtime_verified=False)
    main_path.write_bytes(patched)
    a.emit_manifest.write_text(json.dumps(manifest, indent=2) + '\n')
    a.profile_header.write_text(rendered)
    print(json.dumps({'output_before_sign_sha256': manifest['output_before_sign_sha256'], 'edits': len(edits),
                      'ranges': len(facts['ranges']), 'profile': PROFILE_NAME,
                      'main': str(main_path)}))
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
