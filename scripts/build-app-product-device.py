#!/usr/bin/env python3
"""Offline iOS DEVICE product assembler. Static build evidence, not boot certification."""
import argparse
from contextlib import contextmanager
import hashlib
import json
import os
from pathlib import Path
import plistlib
import re
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
DEVICE_MAIN_SHA = 'efc0701b1d727f1e95136a39b2ade4831aeaae9a97a87e98c14cf3e1d452ccf9'
HEADER_SHA = '51685c7369f79a6c589142abb753b487441cf3ce87bddcae2945215ee05d0c33'


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def run(*args, env=None):
    command = [str(x) for x in args]
    print('+', subprocess.list2cmdline(command), flush=True)
    subprocess.run(command, check=True, env=env)


def output(*args):
    return subprocess.check_output([str(x) for x in args], text=True).strip()


def digest(path):
    h = hashlib.sha256()
    with open(path, 'rb') as src:
        for chunk in iter(lambda: src.read(1024 * 1024), b''):
            h.update(chunk)
    return h.hexdigest()


def source_snapshot(root):
    names = subprocess.check_output(['git', '-C', str(root), 'ls-files', '-z',
                                     '--cached', '--others', '--exclude-standard'], text=True).split('\0')
    result = {}
    for name in sorted(set(names)):
        if not (name in ('Makefile', '.python-version') or
                name.startswith(('src/', 'scripts/', 'tools/', 'config/', 'upstream/patches/'))):
            continue
        path = root / name
        if path.is_symlink():
            result[name] = {'type': 'symlink', 'target': os.readlink(path)}
        else:
            require(path.is_file(), f'build source missing: {name}')
            result[name] = {'type': 'file', 'sha256': digest(path)}
    return result


def tree_digest(tree):
    h = hashlib.sha256()
    for path in files(tree):
        if '__pycache__' in path.parts or path.suffix == '.pyc':
            continue  # test imports may create non-source caches after packaging
        h.update(str(path.relative_to(tree)).encode('utf-8') + b'\0')
        h.update(digest(path).encode('ascii') + b'\n')
    return h.hexdigest()


def files(tree):
    return sorted(p for p in tree.rglob('*') if p.is_file() and not p.is_symlink())


def stdlib_sources(runtime):
    xc = runtime / 'Python.xcframework'
    return xc / 'lib/python3.12', xc / 'ios-arm64/lib-arm64/python3.12'


def payload_files(tree):
    return [p for p in files(tree) if p.name != 'mobile_fair.py'
            and '__pycache__' not in p.parts and p.suffix != '.pyc']


def safe_out(path, inputs):
    # lexical AND resolved comparisons: refuse symlink output/ancestor aliases.
    require(path.is_absolute() and not path.is_symlink(), 'absolute non-symlink --out required')
    require(not path.exists(), f'output already exists: {path}')
    resolved = path.resolve()
    protected = [ROOT.resolve(), Path.home().resolve(), Path('/').resolve()]
    protected += [p.resolve() for p in inputs]
    for p in protected:
        require(resolved != p and not p.is_relative_to(resolved),
                f'output overlaps protected source/input: {p}')
    # Never allow a path nested within the repository or the original input.
    require(not resolved.is_relative_to(ROOT.resolve()), 'output inside source repository')
    for p in inputs:
        require(not resolved.is_relative_to(p.resolve()), f'output inside input: {p}')
    require(path.parent.is_dir(), 'output parent must already exist')


@contextmanager
def owned_output(path, inputs):
    safe_out(path, inputs)
    path.mkdir(mode=0o700)  # atomic: only one invocation can own this output
    claimed = path.stat()
    try:
        yield path
    except BaseException:
        try:
            current = path.lstat()
        except FileNotFoundError:
            current = None
        if (current is not None and not path.is_symlink()
                and (current.st_dev, current.st_ino) == (claimed.st_dev, claimed.st_ino)):
            shutil.rmtree(path)
        raise


def pinned(directory, manifest, selected=None, expected=None):
    rows = {}
    for number, line in enumerate(manifest.read_text().splitlines(), 1):
        if not line.strip() or line.lstrip().startswith('#'):
            continue
        match = re.fullmatch(r'([0-9a-f]{64})  (\S+)(?:  #.*)?', line)
        if match is None:
            raise RuntimeError(f'invalid pin record: {manifest}:{number}')
        require(match[2] not in rows, f'duplicate pin: {match[2]}')
        rows[match[2]] = match[1]
    if expected is not None:
        require(rows == expected, 'model manifest differs from baseline')
    if selected is None:
        selected = rows
    for name in selected:
        relative = Path(name)
        require(not relative.is_absolute() and '..' not in relative.parts
                and '\\' not in name and relative.as_posix() == name and name not in ('', '.'),
                f'unsafe pinned input path: {name}')
        require(name in rows, f'not pinned: {name}')
        p = directory / name
        require(p.resolve().is_relative_to(directory.resolve()), f'pinned input escapes root: {name}')
        require(p.is_file() and not p.is_symlink(), f'input missing or symlink: {p}')
        require(digest(p) == rows[name], f'input hash mismatch: {p}')
    return {name: rows[name] for name in selected}


def model_name(name):
    require(isinstance(name, str) and re.fullmatch(r'[A-Za-z0-9_-]+\.onnx', name),
            f'unsafe model basename: {name!r}')
    return name


def model_pins(directory):
    baseline = json.loads((ROOT / 'config/baseline.json').read_bytes())
    expected = {}
    for row in baseline['inputs']:
        if not row['id'].startswith('onnx_'):
            continue
        name = model_name(Path(row['path']).name)
        require(row['path'] == 'evidence/onnx-regen/models/' + name
                and name not in expected, 'invalid model baseline path or duplicate')
        expected[name] = row['sha256']
    require(expected, 'no baseline models configured')
    return pinned(directory, ROOT / 'src/runtime/models/MANIFEST.sha256', expected, expected=expected)


REVIEW_GRAPH = 'v4_everlight_replay_value.onnx'
REVIEW_BINDING = 'binding_everlight_replay_value.json'
REVIEW_SHA = 'db2cf8122b008ba8eb4683cf52a4fb1e04f89d72d4e41932d7100f229d31f484'
REVIEW_BINDING_SHA = 'a1fac1378723ae7c2e7f64109f104845d88898d7c6aa3ad9521f1a0f11471e21'


def spatial_pins(directory):
    table = (ROOT / 'src/runtime/bridge/flort_spatial.inc').read_text()
    rows = dict(re.findall(r'\{"([a-z_]+\.onnx)", "([a-f0-9]{64})"\}', table))
    require(set(rows) == {f'{role}_{part}.onnx' for role in ('play', 'review')
                          for part in ('front', 'spatial', 'attention', 'back')} | {'play_joint.onnx'},
            'incomplete spatial pins')
    for name, sha in rows.items():
        file = directory / 'everlight-spatial' / name
        require(file.is_file() and not file.is_symlink() and digest(file) == sha,
                f'{name} missing or changed, extract the matching models ZIP')
    return rows


def stage_review(directory, app):
    source = directory / 'everlight-replay-strategy'
    for name, sha in ((REVIEW_GRAPH, REVIEW_SHA), (REVIEW_BINDING, REVIEW_BINDING_SHA)):
        path = source / name
        require(not path.is_symlink() and path.resolve().is_relative_to(directory.resolve())
                and digest(path) == sha, f'replay model input mismatch: {name}')
    destination = app / 'firstlight'
    shutil.copy2(source / REVIEW_GRAPH, destination / REVIEW_GRAPH)
    binding = json.loads((source / REVIEW_BINDING).read_bytes())
    binding['sha256'] = REVIEW_SHA
    (destination / REVIEW_BINDING).write_text(json.dumps(binding, indent=2) + '\n')


def stage_models(directory, app, models):
    for name in models:
        model_name(name)
        source = directory / name
        require(source.is_file() and not source.is_symlink()
                and source.resolve().is_relative_to(directory.resolve()),
                f'unsafe model source: {source}')
    require(app.is_dir() and not app.is_symlink(), 'unsafe model app destination')
    destination = app / 'firstlight'
    require(not destination.is_symlink()
            and destination.resolve().is_relative_to(app.resolve()), 'unsafe model destination')
    destination.mkdir()  # fail rather than overwrite an existing payload
    for name, sha in models.items():
        target = destination / name
        require(not target.is_symlink() and target.resolve().parent == destination.resolve(),
                f'unsafe model copy target: {target}')
        shutil.copy2(directory / name, target)
        require(digest(target) == sha, f'copied model hash mismatch: {name}')


def device_xcframework(path, framework, static=False):
    info = plistlib.loads((path / 'Info.plist').read_bytes())
    slices = [x for x in info['AvailableLibraries']
              if x.get('SupportedPlatform') == 'ios'
              and not x.get('SupportedPlatformVariant')
              and x.get('SupportedArchitectures') == ['arm64']]
    require(len(slices) == 1 and slices[0]['LibraryIdentifier'] == 'ios-arm64',
            f'ambiguous device slice: {path}')
    binary = path / slices[0]['LibraryIdentifier'] / framework / framework.removesuffix('.framework')
    require(binary.is_file(), f'missing selected binary: {binary}')
    if static:
        require(output('lipo', '-archs', binary) == 'arm64', f'wrong archive arch: {binary}')
        require('current ar archive' in output('file', binary), f'ORT not a static archive: {binary}')
    else:
        check_macho(binary)
    return binary


def check_macho(binary):
    require(output('lipo', '-archs', binary) == 'arm64', f'not arm64-only: {binary}')
    detail = output('xcrun', 'vtool', '-show-build', binary)
    platforms = re.findall(r'^\s*platform (\S+)\s*$', detail, re.M)
    modern = platforms == ['IOS']
    legacy = detail.count('LC_VERSION_MIN_IPHONEOS') == 1 and not platforms
    require(modern or legacy, f'not device IOS: {binary}: {detail}')
    minimum = (re.findall(r'^\s*minos (\d+(?:\.\d+){0,2})\s*$', detail, re.M) if modern
               else re.findall(r'cmd LC_VERSION_MIN_IPHONEOS\s+cmdsize \d+\s+version (\d+(?:\.\d+){0,2})', detail))
    require(len(minimum) == 1, f'missing or ambiguous minimum OS: {binary}')
    return {'arch': 'arm64', 'platform': 'IOS', 'minos': minimum[0]}


def version_tuple(text):
    require(isinstance(text, str) and re.fullmatch(r'\d+(?:\.\d+){0,2}', text),
            f'invalid deployment version: {text!r}')
    parts = tuple(int(x) for x in text.split('.'))
    return parts + (0,) * (3 - len(parts))


def deployment_requirements(app):
    sdk = output('xcrun', '--sdk', 'iphoneos', '--show-sdk-version')
    version_tuple(sdk)
    requirements = {str(p.relative_to(app)): check_macho(p)['minos']
                    for p in files(app) if macho(p)}
    require(requirements, 'no Mach-O deployment requirements found')
    unusual = {name: value for name, value in requirements.items()
               if version_tuple(value) > version_tuple(sdk)}
    original = plistlib.loads((app / 'Info.plist').read_bytes()).get('MinimumOSVersion')
    if version_tuple(original) > version_tuple(sdk):
        unusual['Info.plist.MinimumOSVersion'] = original
    if unusual:
        print(f'NOTE: inherited deployment metadata above SDK {sdk}; retained for homebrew testing: {unusual}')
    return {'components': requirements, 'sdk': sdk, 'warnings': unusual}


def sync_minimum_os(app):
    path = app / 'Info.plist'
    raw = path.read_bytes()
    info = plistlib.loads(raw)
    original = info.get('MinimumOSVersion')
    version_tuple(original)
    measured = deployment_requirements(app)
    # The owner accepts inherited vendor metadata as a note, not a release
    # gate. Do not rewrite those libraries or promote this App to iOS 100.
    usable = [v for v in measured['components'].values()
              if version_tuple(v) <= version_tuple(measured['sdk'])]
    declared = max([original, *usable], key=version_tuple)
    if declared != original:
        info['MinimumOSVersion'] = declared
        fmt = plistlib.FMT_BINARY if raw.startswith(b'bplist') else plistlib.FMT_XML
        path.write_bytes(plistlib.dumps(info, fmt=fmt, sort_keys=False))
    return {'original': original, 'declared': declared, **measured}


def macho(path):
    with path.open('rb') as f:
        return f.read(4) in (b'\xcf\xfa\xed\xfe', b'\xca\xfe\xba\xbe', b'\xbe\xba\xfe\xca')


def system_path(path):
    # These are target-iOS install names, not files to resolve through the
    # build Mac's Cryptex/shared-cache symlinks.
    normalized = Path(os.path.normpath(str(path)))
    return normalized.is_absolute() and any(normalized.is_relative_to(Path(base))
               for base in ('/usr/lib', '/System/Library'))


def declared_runpaths(commands, binary, app):
    result = []
    for value in re.findall(r'cmd LC_RPATH\s+(?:cmdsize \d+\s+)?path ([^\n]+?) \(offset', commands):
        if value == '@loader_path' or value.startswith('@loader_path/'):
            path = binary.parent / value.removeprefix('@loader_path').lstrip('/')
        elif value == '@executable_path' or value.startswith('@executable_path/'):
            path = app / value.removeprefix('@executable_path').lstrip('/')
        elif value.startswith('/') and system_path(value):
            path = Path(value)
        else:
            raise RuntimeError(f'unsupported external runpath: {value}')
        path = Path(os.path.normpath(str(path))) if system_path(path) else path.resolve()
        require(path.is_relative_to(app.resolve()) or system_path(path),
                f'runpath escapes bundle: {value}')
        result.append(path)
    return result


def resolved_library(target, app):
    require(macho(target), f'dependency is not Mach-O: {target}')
    check_macho(target)
    require('dynamically linked shared library' in output('file', '-b', target),
            f'dependency is not a dylib: {target}')
    # Deployment anomalies are recorded bundle-wide, not a dylib-type veto.
    return str(target.relative_to(app.resolve()))


def dependencies(binary, app, sdk=None, inherited_runpaths=()):
    text = output('otool', '-L', binary)
    lines = text.splitlines()[1:]
    commands = output('otool', '-l', binary)
    runpaths = declared_runpaths(commands, binary, app) + list(inherited_runpaths)
    install = set(re.findall(r'cmd LC_ID_DYLIB\s+cmdsize \d+\s+name (\S+)', commands))
    install.update(re.findall(r'cmd LC_ID_DYLIB\s+name (\S+)', commands))
    weak = set(re.findall(r'cmd LC_LOAD_WEAK_DYLIB\s+cmdsize \d+\s+name (\S+)', commands))
    # The regex also supports compact/synthetic LC output in unit fixtures.
    weak.update(re.findall(r'cmd LC_LOAD_WEAK_DYLIB\s+name (\S+)', commands))
    refs = []
    for line in lines:
        dep = line.strip().split(' (compatibility version')[0]
        require(dep, f'bad dependency line: {line}')
        if dep in install:
            resolved = 'install_name'
        elif dep.startswith('/') and system_path(dep):
            resolved = 'system'
        elif dep.startswith('@rpath/'):
            # Use declared consumer/executable runpaths, not an invented global
            # Frameworks search. Runtime dlopen caller context is still B2.
            leaf = dep[len('@rpath/'):]
            require(leaf and not Path(leaf).is_absolute() and '..' not in Path(leaf).parts,
                    f'invalid escaping @rpath dependency: {dep}')
            targets = [(p / leaf).resolve() for p in runpaths if not system_path(p)]
            require(all(p.is_relative_to(app.resolve()) for p in targets),
                    f'@rpath target escapes bundle: {dep}')
            found = next((p for p in targets if p.is_file()), None)
            if found is not None:
                resolved = resolved_library(found, app)
            elif (sdk is not None and re.fullmatch(r'libswift[A-Za-z0-9_]+\.dylib', leaf)
                  and Path('/usr/lib/swift') in runpaths
                  and (sdk / 'usr/lib/swift' / leaf.replace('.dylib', '.tbd')).is_file()):
                resolved = 'system_sdk_swift'
            elif dep in weak:
                resolved = 'weak_absent'
            else:
                raise RuntimeError(f'unresolved @rpath dependency: {binary}: {dep}')
        elif dep.startswith('@loader_path/'):
            target = (binary.parent / dep[len('@loader_path/'):]).resolve()
            require(target.is_file() and target.is_relative_to(app.resolve()),
                    f'unresolved @loader_path dependency: {binary}: {dep}')
            resolved = resolved_library(target, app)
        elif dep.startswith('@executable_path/'):
            target = (app / dep[len('@executable_path/'):]).resolve()
            require(target.is_file() and target.is_relative_to(app.resolve()),
                    f'unresolved @executable_path dependency: {binary}: {dep}')
            resolved = resolved_library(target, app)
        else:
            raise RuntimeError(f'unexpected unresolved dependency: {binary}: {dep}')
        refs.append({'name': dep, 'resolved': resolved})
    return refs


def require_boot_load(commands):
    matches = re.findall(r'cmd LC_LOAD_DYLIB\s+cmdsize \d+\s+name (\S+)', commands)
    require(matches.count('@loader_path/Frameworks/libflai_boot.dylib') == 1,
            'client must have exactly one strong bootstrap LC_LOAD_DYLIB')


def inventory(app, sdk):
    result = {}
    info = plistlib.loads((app / 'Info.plist').read_bytes())
    main = app / info['CFBundleExecutable']
    runpaths = declared_runpaths(output('otool', '-l', main), main, app)
    for path in files(app):
        rel = str(path.relative_to(app))
        entry = {'sha256': digest(path), 'bytes': path.stat().st_size}
        if macho(path):
            entry.update(check_macho(path))
            entry['dependencies'] = dependencies(path, app, sdk, runpaths)
        result[rel] = entry
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--out', required=True, type=Path)
    parser.add_argument('--data-root', type=Path, default=Path.home() / 'fl-royale-ios-data')
    parser.add_argument('--preflight-only', action='store_true')
    parser.add_argument('--update-pins', action='store_true',
                        help='regenerate the checked-in device step/tower/joint pins from this '
                             'assembled candidate (integration pin-refresh pass); the following '
                             'canonical run without this flag must reproduce them exactly')
    args = parser.parse_args()
    data = args.data_root.resolve()
    app_input = data / 'artifacts/pristine-device/NR.app'
    model_dir = data / 'evidence/onnx-regen/models'
    competitive_dir = data / 'product-data/native_runner/competitive'
    runtime = data / 'ai-ios/runtime'
    ort = data / 'ai-ios/ort'
    packages = data / 'ai-ios/app_packages'
    out = args.out
    protected_inputs = [app_input, model_dir, competitive_dir, runtime, ort, packages]
    safe_out(out, protected_inputs)
    require(digest(ROOT / 'src/probe/src/probe_offsets_generated.h') == HEADER_SHA,
            'fixed offsets header drift')
    require(digest(app_input / 'Nulls Royale') == DEVICE_MAIN_SHA, 'main baseline mismatch')
    models = model_pins(model_dir)
    competitive_data = pinned(competitive_dir, ROOT / 'config/product-competitive-data.sha256')
    spatial = spatial_pins(model_dir)
    pyxc = runtime / 'Python.xcframework'
    pybin = device_xcframework(pyxc, 'Python.framework')
    ortbin = device_xcframework(ort / 'onnxruntime.xcframework', 'onnxruntime.framework', static=True)
    pyrel = str(pybin.relative_to(runtime))
    ortrel = str(ortbin.relative_to(ort))
    pinned_py = pinned(runtime, runtime / 'MANIFEST.sha256', [pyrel])
    pinned_ort = pinned(ort, ort / 'MANIFEST.sha256', [ortrel])
    numpy_rel = 'ios-arm64-iphoneos/numpy/_core/_multiarray_umath.cpython-312-iphoneos.so'
    pinned_np = pinned(packages, packages / 'MANIFEST.sha256', [numpy_rel])
    stdlib, dynload = stdlib_sources(runtime)
    numpy = packages / 'ios-arm64-iphoneos/numpy'
    payload = ROOT / 'src/runtime/python'
    abi = ROOT / 'src/runtime/abi'
    require(stdlib.is_dir() and dynload.is_dir() and numpy.is_dir() and payload.is_dir(),
            'payload/stdlib/device dynload/numpy absent')
    extensions = sorted((dynload / 'lib-dynload').glob('*.so'))
    require(len(extensions) == 66 and len(list(numpy.rglob('*.so'))) == 19,
            'device extension closure incomplete')
    for binary in extensions:
        check_macho(binary)
    for tree in (stdlib, dynload, numpy, payload, abi):
        require(not any(p.is_symlink() for p in tree.rglob('*')), f'symlink input forbidden: {tree}')
    # An APFS CoW app copy may be cheap, but model/runtime copies need actual headroom.
    estimated = sum(p.stat().st_size for tree in (model_dir, competitive_dir, stdlib, dynload, numpy, payload, abi,
                                                    pybin.parent, app_input)
                    for p in files(tree))
    free = shutil.disk_usage(out.parent).free
    require(free > estimated * 2 + 1024**3, f'insufficient free disk: {free} < 2*{estimated}+1GiB')
    print(f'PREFLIGHT_OK device arm64 inputs; available={free} estimated={estimated}', flush=True)
    if args.preflight_only:
        return
    head = output('git', '-C', ROOT, 'rev-parse', 'HEAD')
    dirty = output('git', '-C', ROOT, 'status', '--short').splitlines()
    source_before = source_snapshot(ROOT)
    inputs = {'device_main': DEVICE_MAIN_SHA, 'models': models, 'competitive_data': competitive_data,
              'spatial': spatial, 'review': {REVIEW_GRAPH: REVIEW_SHA, REVIEW_BINDING: REVIEW_BINDING_SHA},
              'python': pinned_py, 'ort_static': pinned_ort, 'numpy': pinned_np,
              'device_dynload': {p.name: digest(p) for p in extensions},
              'source_files': {str(p.relative_to(ROOT)): digest(p)
                               for p in payload_files(payload) + files(abi)},
              'carrier_sources': {str(p.relative_to(ROOT)): digest(p) for p in
                                  (ROOT / 'src/runtime/bridge/flai_ios.c',
                                   ROOT / 'src/runtime/bridge/flort_bridge_c.m',
                                   ROOT / 'src/runtime/bridge/flort_spatial.inc')}}
    protected_trees = {'original_app': app_input, 'python_framework': pybin.parent,
                       'ort_framework': ortbin.parent,
                       'stdlib_pure': stdlib, 'stdlib_device_extensions': dynload,
                       'numpy_device': packages / 'ios-arm64-iphoneos', 'competitive_data': competitive_dir,
                       'python_app': payload, 'abi': abi}
    inputs['tree_sha256_before'] = {name: tree_digest(tree) for name, tree in protected_trees.items()}
    # Read-only platform checks and deployment notes before copying. Preserve
    # inherited vendor declarations; running this personal build is the goal.
    deployment_requirements(app_input)
    with owned_output(out, protected_inputs):
        env = os.environ.copy()
        env['CR_DATA_ROOT'] = str(data)
        diagnostic = out / 'diagnostic-base'
        run('bash', ROOT / 'scripts/build-app-device.sh', '--out', diagnostic, '--device-app', app_input, '--local-app', env=env)
        (diagnostic / 'NR.app').rename(out / 'NR.app')
        app = out / 'NR.app'
        frameworks = app / 'Frameworks'
        build = out / 'product-build'
        build.mkdir()
        sdk = output('xcrun', '--sdk', 'iphoneos', '--show-sdk-path')
        target = 'arm64-apple-ios15.1'
        headers = ortbin.parent / 'Headers'
        pyheaders = pybin.parent / 'Headers'
        src = ROOT / 'src/runtime/bridge'
        carrier = build / 'libflai_ios.dylib'
        for name, extra in [('flai_ios.c', []), ('flort_bridge_c.m', ['-fobjc-arc'])]:
            run('xcrun', '--sdk', 'iphoneos', 'clang', '-target', target, '-isysroot', sdk,
                *extra, '-I', headers, '-I', pyheaders, '-c', src / name,
                '-o', build / (name.rsplit('.', 1)[0] + '.o'))
        run('xcrun', '--sdk', 'iphoneos', 'clang', '-target', target, '-isysroot', sdk,
            '-dynamiclib', '-fobjc-arc', build / 'flai_ios.o', build / 'flort_bridge_c.o',
            '-F', ortbin.parent.parent, '-framework', 'onnxruntime',
            '-F', pybin.parent.parent, '-framework', 'Python', '-lc++',
            *sum((['-framework', f] for f in ('CoreFoundation', 'Foundation', 'Network',
                                           'Security', 'SystemConfiguration', 'UIKit')), []),
            '-weak_framework', 'CoreML', '-Wl,-rpath,@loader_path',
            '-Wl,-install_name,@rpath/libflai_ios.dylib', '-o', carrier)
        check_macho(carrier)
        for binary, symbols in ((carrier, ('_OrtGetApiBase', '_PyInit__flort')),):
            exports = output('nm', '-gU', binary)
            require(all(re.search(r'\bT ' + re.escape(s) + r'\b', exports) for s in symbols),
                    f'missing carrier exports: {binary}')
        env.update({'OUT': str(build / 'native'), 'CARRIER_DEV': str(carrier)})
        run('bash', ROOT / 'src/runtime/bridge/ios/build_platform_runtime_ios.sh', 'device', env=env)
        run('bash', ROOT / 'src/runtime/bridge/ios/build_flai_boot_ios.sh', 'device', env=env)
        native = build / 'native/device'
        for name, source in [('libflai_ios.dylib', carrier),
                             *[(x, native / x) for x in ('lib_flai_runtime.dylib',
                                                          'lib_flai_host.dylib', 'libflai_boot.dylib')]]:
            require(source.is_file(), f'missing newly built native library: {source}')
            check_macho(source)
            shutil.copy2(source, frameworks / name)
        for name, symbol in [('lib_flai_runtime.dylib', '_PyInit__flai_runtime'),
                             ('lib_flai_host.dylib', '_FLHostRegisterBuiltinModules'),
                             ('libflai_boot.dylib', '_flai_boot_')]:
            require(symbol in output('nm', '-gU', frameworks / name), f'export missing: {name}:{symbol}')
        host_exports = output('nm', '-gU', frameworks / 'lib_flai_host.dylib')
        for entry in ('OpenReview', 'ReviewCall', 'CloseReview'):
            require('_FLHost' + entry in host_exports, f'missing replay bridge: {entry}')
        shutil.copytree(pybin.parent, frameworks / 'Python.framework', symlinks=False)
        target_stdlib = app / 'python/lib/python3.12'
        target_stdlib.parent.mkdir(parents=True)
        shutil.copytree(stdlib, target_stdlib, symlinks=False)
        shutil.copytree(dynload / 'lib-dynload', target_stdlib / 'lib-dynload', symlinks=False)
        shutil.copy2(dynload / '_sysconfigdata__ios_arm64-iphoneos.py', target_stdlib)
        shutil.copytree(packages / 'ios-arm64-iphoneos', app / 'app_packages', symlinks=False)
        for p in payload_files(payload):
            target = app / 'app' / p.relative_to(payload)
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(p, target)
        competitive_target = app / 'app/native_runner/data/competitive'
        competitive_target.mkdir(parents=True)
        for name in competitive_data:
            shutil.copy2(competitive_dir / name, competitive_target / name)
        # Signing rewrites Mach-O signatures: compare against pinned source BEFORE
        # signing, then record final signed hashes separately in output inventory.
        require(digest(frameworks / 'Python.framework/Python') == pinned_py[pyrel],
                'copied Python mismatch before signing')
        require(digest(app / 'app_packages/numpy/_core/_multiarray_umath.cpython-312-iphoneos.so')
                == pinned_np[numpy_rel], 'copied NumPy mismatch before signing')
        for name, sha in inputs['device_dynload'].items():
            require(digest(target_stdlib / 'lib-dynload' / name) == sha,
                    f'copied device stdlib extension mismatch: {name}')
        stage_models(model_dir, app, models)
        stage_review(model_dir, app)
        for name in spatial:
            shutil.copy2(model_dir / "everlight-spatial" / name, app / "firstlight" / name)
        for p in files(abi):
            if p.suffix == '.json':
                shutil.copy2(p, app / 'firstlight' / p.name)
        mainexe = app / 'Nulls Royale'
        run('python3', ROOT / 'src/shell/scripts/add_load_dylib.py', mainexe,
            '@loader_path/Frameworks/libflai_boot.dylib')
        # The T3/UC/build-time table describes the pre-carrier patch set; prove it
        # before the two carriers add their own entry+cave edits (different sites).
        run('python3', ROOT / 'scripts/verify/verify_post_patch.py', '--patched', mainexe,
            '--pristine', app_input / 'Nulls Royale', '--json', out / 'post-t3.json')
        # 3c. Full-entry combat carrier and the device stock-step carrier, both
        # after the final LC set and before signing. Each tool re-checks its own
        # candidate bytes; the generated device profile must equal the pin the
        # probe was built with (a pinned candidate, not an auto-learned image).
        combat_out = build / 'main-combat.bin'
        run('python3', ROOT / 'src/probe/tools/patch_combat_carrier.py', '--device',
            '--input', mainexe, '--pristine', app_input / 'Nulls Royale',
            '--out', combat_out, '--manifest', build / 'combat-carrier.json',
            '--header', build / 'combat-carrier.h',
            '--profile-header', build / 'combat-profile.h')
        os.replace(combat_out, mainexe)
        # os.replace drops the source mode; the bundle's main executable must
        # keep its executable bit through the two text carriers and signing.
        os.chmod(mainexe, 0o755)
        run('python3', ROOT / 'src/probe/tools/patch_combat_carrier.py', '--verify',
            '--input', mainexe, '--pristine', app_input / 'Nulls Royale')
        # 3c2. B05 remaining full-entry carriers (five entries in the granted
        # cave/slot band). Same build-time mechanism as combat/tower; the
        # generated header is checked against the compiled one.
        remaining_out = build / 'main-remaining.bin'
        run('python3', ROOT / 'src/probe/tools/patch_remaining_carrier.py', '--device',
            '--input', mainexe, '--pristine', app_input / 'Nulls Royale',
            '--out', remaining_out, '--manifest', build / 'remaining-carrier.json',
            '--header', build / 'remaining-carrier.h')
        os.replace(remaining_out, mainexe)
        os.chmod(mainexe, 0o755)
        run('python3', ROOT / 'src/probe/tools/patch_remaining_carrier.py', '--verify',
            '--input', mainexe, '--pristine', app_input / 'Nulls Royale')
        require(digest(build / 'remaining-carrier.h') ==
                digest(ROOT / 'src/probe/src/probe_remaining_carrier_generated.h'),
                'generated remaining carrier rows differ from the checked-in header')
        device_header = ROOT / 'src/probe/src/probe_native_step_device_pin.h'
        run('python3', ROOT / 'src/probe/tools/patch_native_step_device.py',
            '--main', mainexe, '--pristine', app_input / 'Nulls Royale', '--in-place',
            '--emit-manifest', build / 'native-step.json',
            '--profile-header', build / 'native-step-device.h')
        if args.update_pins:
            shutil.copy2(build / 'native-step-device.h', device_header)
        require(digest(build / 'native-step-device.h') == digest(device_header),
                'generated device step profile differs from the checked-in pin')
        run('python3', ROOT / 'src/probe/tools/patch_native_step_device.py', '--verify',
            '--main', mainexe, '--pristine', app_input / 'Nulls Royale',
            '--header', device_header, '--manifest', build / 'native-step.json')
        # CU-000398/399/408: the four-entry tower carrier is installed by the
        # same canonical device builder, after the final LC set and B03/step
        # carriers. The generated profile must equal the pin the probe was
        # compiled with; the Dagger/Chef carrier rows are also re-generated.
        tower_header = ROOT / 'src/probe/src/probe_tower_device_pin.h'
        run('python3', ROOT / 'src/probe/tools/patch_tower_post_action.py', '--device',
            '--main', mainexe, '--pristine', app_input / 'Nulls Royale', '--in-place',
            '--manifest', build / 'tower-device.json',
            '--header', build / 'tower-carrier.h',
            '--profile-header', build / 'tower-device.h')
        if args.update_pins:
            shutil.copy2(build / 'tower-device.h', tower_header)
            shutil.copy2(build / 'tower-carrier.h', ROOT / 'src/probe/src/probe_dagger_carrier.h')
        require(digest(build / 'tower-device.h') == digest(tower_header),
                'generated device tower profile differs from the checked-in pin')
        require(digest(build / 'tower-carrier.h') == digest(ROOT / 'src/probe/src/probe_dagger_carrier.h'),
                'generated tower carrier rows differ from the checked-in header')
        run('python3', ROOT / 'src/probe/tools/patch_tower_post_action.py', '--device', '--verify',
            '--main', mainexe, '--pristine', app_input / 'Nulls Royale',
            '--header', tower_header, '--manifest', build / 'tower-device.json')
        # Joint B03+B04+B06 profile: the whole final main (T3+B04, combat,
        # native-step and tower carriers) is pinned as one exact image profile.
        # Signing rewrites only LINKEDIT/signature bytes, so the __text/ranges
        # this profile pins are identical before and after signing.  A pin
        # refresh run writes the checked-in header; the next canonical run must
        # reproduce it byte for byte.
        replay_patcher = ROOT / 'src/probe/tools/patch_battle_replay.py'
        run('python3', replay_patcher, '--main', mainexe)
        joint_header = ROOT / 'src/probe/src/probe_joint_device_pin.h'
        run('python3', ROOT / 'tools/telemetry-3/scripts/gen_b04_profile.py',
            '--pristine', app_input / 'Nulls Royale', '--candidate', mainexe,
            '--header', build / 'joint-device.h', '--facts', build / 'joint-device.json',
            '--namespace', 'joint_device_pin', '--profile-name', 'joint-b03-b04-b06-001',
            '--note', '// Generated from the assembled B03+B04+B05+B06+B13+B21 joint device product.',
            '--note', '// Regenerate from the canonical product builder, not by hand.',
            '--runtime', '0x101609A30:0x88', '--runtime', '0x101609B80:0x210',
            # B14-C04 CU-000176 runner-hook carrier slots [0x101582348,0x101582380)
            # (7 x 8) in the exact __DATA __thread_bss/__bss zero-fill gap.
            '--runtime', '0x101582348:0x38',
            # B13 K15 carriers 161/162/164/165/296 own slots [AD8,B00).
            '--runtime', '0x101609AD8:0x28',
            # B05-I01 allocation contract: the five B05 slots end at 0x101609DB8.
            '--runtime', '0x101609D90:0x28',
            # The former 8-byte tail [DB8,DC0) was transferred to B13/CU-000297;
            # the sixth carrier now owns it, and B05 resumes at [DC0,A000).
            '--runtime', '0x101609DB8:0x8', '--runtime', '0x101609DC0:0x240',
            # B21-C01 offline-show slot [0x101512330,0x101512338) (8 bytes) and the
            # B28 CU-000287/288 client_reload slot [0x101512338,0x101512340) (8 bytes)
            # in the __DATA __objc_data/__data zero gap; both stay zero until
            # bootstrap publishes their pointers, so both are runtime ranges.
            '--runtime', '0x101512330:0x8', '--runtime', '0x101512338:0x8')
        if args.update_pins:
            shutil.copy2(build / 'joint-device.h', joint_header)
        require(digest(build / 'joint-device.h') == digest(joint_header),
                'generated joint device profile differs from the checked-in pin')
        deployment = sync_minimum_os(app)
        # Only disposable output is signed. Deep verification is not B2 identity acceptance.
        for binary in [p for p in files(app) if macho(p) and p != mainexe]:
            run('codesign', '--force', '--sign', '-', '--timestamp=none', binary)
        run('codesign', '--force', '--sign', '-', '--timestamp=none', frameworks / 'Python.framework')
        run('codesign', '--force', '--sign', '-', '--timestamp=none', mainexe)
        # B14 / E-B08-1: the shipped cold-clone runner identity. Written after
        # the main image is signed and before the bundle seal, so the record is
        # covered by CodeResources. Its engine-image field is the
        # signature-excluded digest (probe_image_digest.h), which the seal does
        # not change; a whole-file SHA here would have no fixed point. The two
        # content terms pin the reference update over the older bundled res.
        run('python3', ROOT / 'src/probe/tools/gen_runner_identity.py', '--app', app,
            '--reference-content', '--write', '--json', out / 'runner-identity.json')
        run('codesign', '--force', '--sign', '-', '--timestamp=none', app)
        run('codesign', '--verify', '--deep', '--strict', app)
        run('python3', ROOT / 'src/probe/tools/gen_runner_identity.py', '--app', app,
            '--reference-content', '--verify')
        run('codesign', '--force', '--sign', '-', '--timestamp=none', app)
        run('codesign', '--verify', '--deep', '--strict', app)
        # Bootstrap injection and sealing happened after the diagnostic producer's
        # checks. Recheck the whole final image after signing: the T3 table with
        # the reviewed full-entry combat/step/tower carriers, and every
        # carrier's own bytes. Signing changes only LINKEDIT/signature bytes,
        # never __text or ncmds.
        # Signing changes only LINKEDIT/signature bytes, never __text or ncmds.
        run('python3', ROOT / 'scripts/verify/verify_post_patch.py', '--patched', mainexe,
            '--pristine', app_input / 'Nulls Royale', '--full-entry-combat', '--full-entry-tower',
            '--full-entry-remaining', '--json', out / 'post-final.json')
        run('python3', ROOT / 'src/probe/tools/patch_combat_carrier.py', '--verify',
            '--input', mainexe, '--pristine', app_input / 'Nulls Royale')
        run('python3', ROOT / 'src/probe/tools/patch_remaining_carrier.py', '--verify',
            '--input', mainexe, '--pristine', app_input / 'Nulls Royale')
        run('python3', ROOT / 'src/probe/tools/patch_native_step_device.py', '--verify',
            '--main', mainexe, '--pristine', app_input / 'Nulls Royale', '--structural-only')
        # post-final verifies the tower entry, cave and slot bytes. Its
        # full-image tower-stage pin was checked before the replay overlay.
        run('python3', ROOT / 'src/probe/tools/patch_app_buildtime.py', '--verify', '--app', app)
        run('python3', replay_patcher, '--main', mainexe, '--verify')
        require('@loader_path/Frameworks/libflai_boot.dylib' in output('otool', '-L', mainexe),
                'main lacks bootstrap LC_LOAD_DYLIB')
        require_boot_load(output('otool', '-l', mainexe))
        result = inventory(app, Path(sdk))
        require(all(version_tuple(row['minos']) <= version_tuple(deployment['declared'])
                    or version_tuple(row['minos']) > version_tuple(deployment['sdk'])
                    for row in result.values() if 'minos' in row), 'final deployment target drift')
        require({name for name in result if name.endswith('.onnx')}
                == {'firstlight/' + name for name in (*models, *spatial, REVIEW_GRAPH)}, 'bundled models differ from pins')
        for name, sha in {**models, **spatial, REVIEW_GRAPH: REVIEW_SHA}.items():
            require(result['firstlight/' + name]['sha256'] == sha, f'copied model drift: {name}')
        for name, sha in competitive_data.items():
            part = f'app/native_runner/data/competitive/{name}'
            require(result[part]['sha256'] == sha, f'copied competitive data drift: {name}')

        for rel, sha in inputs['source_files'].items():
            base = 'app/' if rel.startswith('src/runtime/python/') else 'firstlight/'
            part = rel.split('src/runtime/python/', 1)[-1] if base == 'app/' else Path(rel).name
            if base == 'firstlight/' and not rel.endswith('.json'):
                continue
            require(result[base + part]['sha256'] == sha, f'payload mismatch: {rel}')
        for text in ('import java', 'from java', 'import jnius', 'from jnius'):
            require(not any(text in p.read_text(errors='replace') for p in files(app / 'app') if p.suffix == '.py'),
                    f'Android import in tracked payload: {text}')
        manifest = {'schema': 'b1.device.bundle.v2', 'target': 'ios-arm64',
                    'runtime_exercised': False, 'B2_identity_verified': False,
                    'source': {'head': head, 'dirty_paths': dirty, 'files': source_before}, 'inputs': inputs,
                    'deployment': deployment,
                    'outputs': result, 'copy_inventory': {
                        'models': sorted((*models, *spatial, REVIEW_GRAPH)), 'python_framework_slice': 'ios-arm64',
                        'stdlib': 'runtime/Python.xcframework/lib/python3.12',
                        'stdlib_extensions': 'runtime/Python.xcframework/ios-arm64/lib-arm64/python3.12',
                        'numpy_slice': 'ios-arm64-iphoneos',
                        'python_app': 'src/runtime/python', 'abi': 'src/runtime/abi',
                        'native_from_candidate': str(native)},
                    'main_load_commands': output('otool', '-L', mainexe).splitlines()[1:]}
        (out / 'product-manifest.json').write_text(json.dumps(manifest, indent=2, sort_keys=True) + '\n')
        require(digest(ROOT / 'src/probe/src/probe_offsets_generated.h') == HEADER_SHA,
                'offsets header modified by build')
        require(digest(app_input / 'Nulls Royale') == DEVICE_MAIN_SHA,
                'original main modified')
        for name, sha in models.items():
            require(digest(model_dir / name) == sha, f'original model modified: {name}')
        require(digest(ortbin) == pinned_ort[ortrel] and digest(pybin) == pinned_py[pyrel]
                and digest(packages / numpy_rel) == pinned_np[numpy_rel],
                'pinned runtime/ORT/NumPy inputs modified during build')
        require({name: tree_digest(tree) for name, tree in protected_trees.items()}
                == inputs['tree_sha256_before'], 'source/input tree changed during build')
        if args.update_pins:
            print('PIN-REFRESH: checked-in device step/tower/joint pins were regenerated from '
                  'this candidate; re-run without --update-pins to verify them.', flush=True)
        else:
            require(source_snapshot(ROOT) == source_before,
                    'build source files changed during assembly')
        print('PRODUCT_STATIC_READY', out / 'NR.app', flush=True)



if __name__ == '__main__':
    try:
        main()
    except (RuntimeError, subprocess.CalledProcessError, OSError) as error:
        print('PRODUCT_FAILED:', error, file=sys.stderr)
        sys.exit(1)
