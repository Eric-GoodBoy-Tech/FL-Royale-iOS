#!/usr/bin/env python3
"""Reproduce the exact personal-homebrew Mac candidate pin, not platform attestation.

Only the reviewed candidate and pristine hashes below are admitted by the CLI.
No auto-learning of a running image, offset changes, or runtime patch exceptions.
"""
from __future__ import annotations
import argparse
import hashlib
import json
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from verify_byte_truth import parse_segments

CANDIDATE_SHA = 'fca0fafeb6c94585ea6d48cb8c8248c4c6d115ad94b330b2d90fba3507e4fec1'
PRISTINE_SHA = 'efc0701b1d727f1e95136a39b2ade4831aeaae9a97a87e98c14cf3e1d452ccf9'
UUID = '106634aaa96e4e05946af30a92b1ef84'
HOMEBREW_PLATFORM = 6
DEVICE_PLATFORM = 2


def sha(data):
    return hashlib.sha256(data).hexdigest()


def layout(data):
    segments = parse_segments(data)
    if struct.unpack_from('<II', data, 4)[0] != 0x100000c or struct.unpack_from('<I', data, 12)[0] != 2:
        raise ValueError('expected arm64 executable')
    ncmds, command_bytes = struct.unpack_from('<II', data, 16)
    result = {'load_command_count': ncmds, 'load_command_bytes': command_bytes, 'segments': segments}
    pos = 32
    seen = set()
    for _ in range(ncmds):
        cmd, size = struct.unpack_from('<II', data, pos)
        if cmd in (0x1b, 0x32, 0x1d):
            if cmd in seen:
                raise ValueError('duplicate identity command')
            seen.add(cmd)
        if cmd == 0x1b:
            if size != 24: raise ValueError('invalid UUID command')
            result['uuid'] = data[pos+8:pos+24].hex()
        elif cmd == 0x32:
            if size < 24: raise ValueError('invalid platform command')
            result['platform'] = struct.unpack_from('<I', data, pos+8)[0]
        elif cmd == 0x1d:
            if size != 16: raise ValueError('invalid signature command')
            offset, length = struct.unpack_from('<II', data, pos+8)
            if offset < 32+command_bytes or offset+length != len(data) or length == 0:
                raise ValueError('invalid signature bounds')
            result.update(signature_command=pos, prefix_bytes=offset)
        elif cmd == 0x19:
            name = data[pos+8:pos+24].split(b'\0')[0]
            if name == b'__LINKEDIT':
                if 'linkedit_command' in result: raise ValueError('duplicate LINKEDIT')
                vm, vs, fo, fs = struct.unpack_from('<QQQQ', data, pos+24)
                if fo+fs != len(data): raise ValueError('invalid LINKEDIT end')
                result.update(linkedit_command=pos, linkedit_vmaddr=vm,
                              linkedit_vmsize=vs, linkedit_fileoffset=fo)
            count = struct.unpack_from('<I', data, pos+64)[0]
            for i in range(count):
                q = pos+72+80*i
                section = data[q:q+16].split(b'\0')[0]
                addr, length, offset = struct.unpack_from('<QQI', data, q+32)
                if name == b'__TEXT' and section == b'__text':
                    if 'text_offset' in result: raise ValueError('duplicate text section')
                    vm, vs, fo, fs = struct.unpack_from('<QQQQ', data, pos+24)
                    if not length or offset < 32+command_bytes or offset+length > fo+fs or addr-vm != offset-fo:
                        raise ValueError('invalid text section')
                    result.update(text_offset=offset, text_size=length)
                if name == b'__DATA' and section == b'__crprobe_slots':
                    if 'slots' in result: raise ValueError('duplicate callback slots')
                    if offset != 0 or struct.unpack_from('<I', data, q+64)[0] & 0xff != 1:
                        raise ValueError('expected zerofill callback slots')
                    result['slots'] = [addr, length]
        pos += size
    for key in ('uuid','platform','signature_command','linkedit_command','text_offset'):
        if key not in result: raise ValueError('missing '+key)
    return result


def describe(candidate, pristine, platform=HOMEBREW_PLATFORM):
    f, old = layout(candidate), layout(pristine)
    # Same NR client build family: the UUID is unchanged; the platform selects
    # the target lane (6 = personal macCatalyst, 2 = device product).
    if f['uuid'] != old['uuid'] or f['platform'] != platform:
        raise ValueError('candidate UUID/platform mismatch')
    start, size = f['text_offset'], f['text_size']
    if (start, size) != (old['text_offset'], old['text_size']):
        raise ValueError('text layout changed')
    f['text_sha'] = sha(candidate[start:start+size])
    f['original_text_sha'] = sha(pristine[start:start+size])
    prefix = bytearray(candidate[:f['prefix_bytes']])
    f['normalized_ranges'] = [[f['signature_command']+8, 8], [f['linkedit_command']+48, 8]]
    for offset, length in f['normalized_ranges']:
        prefix[offset:offset+length] = bytes(length)
    f['normalized_sha'] = sha(prefix)
    ranges = []
    for seg in f['segments']:
        if not seg['initprot'] & 4: continue
        # Reject changed mappings; this generator is not a relocation engine.
        matches = [s for s in old['segments'] if s['segname'] == seg['segname']]
        if len(matches) != 1 or any(seg[k] != matches[0][k] for k in ('vmaddr','fileoff','filesize')):
            raise ValueError('executable segment mapping changed')
        lo, end = max(start, seg['fileoff']), seg['fileoff']+seg['filesize']
        for off in range(lo, end, 128):
            n = min(128, end-off)
            after, before = candidate[off:off+n], pristine[off:off+n]
            if after == before: continue
            ranges.append(dict(rva=seg['vmaddr']-0x100000000+off-seg['fileoff'],
                               file_offset=off, size=n, after=after.hex(), before=before.hex()))
    f['ranges'] = ranges
    f['candidate_sha256'], f['pristine_sha256'] = sha(candidate), sha(pristine)
    return f


def render(f, namespace='homebrew_image_pin', name='homebrew-mac-men2-001', text_identity=False):
    if f['uuid'] != UUID or not f['ranges'] or 'slots' not in f:
        raise ValueError('incomplete homebrew profile')
    # This candidate has three slots, not the historical two-slot profile.
    addr, size = f['slots']
    if size != 24: raise ValueError('unexpected callback slot span')
    def array(h): return '{'+','.join('0x'+h[i:i+2] for i in range(0,len(h),2))+'}'
    lines = ['#pragma once', '// Generated from pinned homebrew bytes; NOT original-platform attestation.',
             '#include "probe_eta_image_pin_v2.h"', '#include "probe_disk_macho_pin_v2.h"',
             'namespace crprobe { namespace ' + namespace + ' {',
             'inline constexpr eta_image_pin::Range kRanges[]={']
    for r in f['ranges']:
        lines.append('{%d,%d,%d,%s,%s},' % (r['rva'],r['file_offset'],r['size'],array(r['after']),array(r['before'])))
    lines += ['};', 'inline constexpr eta_image_pin::Profile kProfile={',
              '"%s","%s","%s",' % (name,f['text_sha'],f['original_text_sha']),
              '%d,%d,%d,%d,' % (f['text_offset'],f['text_size'],f['load_command_count'],f['load_command_bytes']),
              '{{kRanges,sizeof(kRanges)/sizeof(kRanges[0])}},1,{{nullptr,0}},0,',
              # Cave code is checked byte-for-byte in kRanges. Slots checked separately.
              'false,0,0,0,0,nullptr,0,0,0,0};',
              'inline constexpr std::uint64_t kSlotAddress=%d,kSlotSize=%d;' % (addr,size)]
    if text_identity:
        # Platform-2 device product: signing rewrites only LINKEDIT/signature
        # bytes, so the header must be identical before and after the final
        # signature. The verifier uses the full __text hash + ranges + slots and
        # deliberately does not consume these whole-image geometry fields.
        lines += ['inline constexpr disk_macho_pin::Range kNormalizedRanges[]={{0,0}};',
                  'inline constexpr disk_macho_pin::Geometry kGeometry={0,0,0,0,0,0,"",kNormalizedRanges,0};']
    else:
        lines += ['inline constexpr disk_macho_pin::Range kNormalizedRanges[]={%s};' % ','.join('{%d,%d}'%tuple(r) for r in f['normalized_ranges']),
                  'inline constexpr disk_macho_pin::Geometry kGeometry={',
                  '%d,%d,%d,%d,%d,%d,"%s",kNormalizedRanges,2};' % tuple(f[k] for k in ('signature_command','linkedit_command','prefix_bytes','linkedit_vmaddr','linkedit_vmsize','linkedit_fileoffset','normalized_sha'))]
    lines += ['}}', '']
    return '\n'.join(lines)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--candidate', type=Path, required=True)
    p.add_argument('--pristine', type=Path, required=True)
    p.add_argument('--header', type=Path, required=True)
    p.add_argument('--facts', type=Path, required=True)
    a = p.parse_args()
    candidate, pristine = a.candidate.read_bytes(), a.pristine.read_bytes()
    if sha(candidate) != CANDIDATE_SHA or sha(pristine) != PRISTINE_SHA:
        raise ValueError('unreviewed input SHA256; refusing to learn new image')
    f = describe(candidate, pristine)
    header = render(f)
    a.header.write_text(header)
    a.facts.write_text(json.dumps(f, indent=2)+'\n')
    print(json.dumps({k:v for k,v in f.items() if k not in ('ranges','segments')}, indent=2))


if __name__ == '__main__':
    main()
