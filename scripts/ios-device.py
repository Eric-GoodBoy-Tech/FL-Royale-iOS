#!/usr/bin/env python3
"""Sign and install an offline iOS product without starting the app."""

import argparse
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path, PurePosixPath
import plistlib
import shutil
import stat
import subprocess
import tarfile
import tempfile
import zipfile


DEV = ('xcrun', 'devicectl', 'device')
MACHO_64 = (b'\xcf\xfa\xed\xfe', b'\xfe\xed\xfa\xcf')


def run(*args, **kwargs):
    return subprocess.run(args, check=True, **kwargs)


def sha256(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def profile_entitlements(path):
    profile = plistlib.loads(subprocess.check_output(['security', 'cms', '-D', '-i', path]))
    expires = profile['ExpirationDate']
    if expires.tzinfo is None:
        expires = expires.replace(tzinfo=timezone.utc)
    if expires <= datetime.now(timezone.utc):
        raise ValueError(f'provisioning profile expired on {expires.isoformat()}')
    entitlement = profile['Entitlements']
    team, _, bundle = entitlement['application-identifier'].partition('.')
    if not bundle or '*' in bundle or team != entitlement.get('com.apple.developer.team-identifier'):
        raise ValueError('use a provisioning profile for an explicit App ID')
    return profile, entitlement, bundle


def stage_app(source, work):
    if source.suffix == '.app' and source.is_dir():
        app = work / 'NR.app'
        run('/usr/bin/ditto', source, app)
        return app
    if source.suffix != '.ipa':
        raise ValueError('input must be an .app directory or .ipa file')
    with zipfile.ZipFile(source) as archive:
        for entry in archive.infolist():
            parts = PurePosixPath(entry.filename).parts
            if entry.filename == 'Payload/' and entry.is_dir():
                continue
            if (parts[:2] != ('Payload', 'NR.app') or '..' in parts or
                    stat.S_ISLNK(entry.external_attr >> 16)):
                raise ValueError(f'unexpected IPA entry: {entry.filename}')
    run('/usr/bin/ditto', '-x', '-k', source, work)
    return work / 'Payload/NR.app'


def sign(args):
    profile, entitlement, bundle = profile_entitlements(args.profile)
    identity = args.identity.upper()
    allowed = {hashlib.sha1(cert).hexdigest().upper() for cert in profile['DeveloperCertificates']}
    if identity not in allowed:
        raise ValueError('signing certificate SHA-1 must match the provisioning profile')
    if args.out.suffix != '.app' or args.out.exists() or args.out.is_symlink():
        raise ValueError('signing output must be a new .app directory')

    with tempfile.TemporaryDirectory(prefix='.ios-sign-', dir=args.out.parent) as work:
        work = Path(work)
        app = stage_app(args.input.resolve(), work)
        run('codesign', '--verify', '--deep', '--strict', app)
        info_path = app / 'Info.plist'
        info = plistlib.loads(info_path.read_bytes())
        main = app / info['CFBundleExecutable']
        run('plutil', '-replace', 'CFBundleIdentifier', '-string', bundle, info_path)
        shutil.copyfile(args.profile, app / 'embedded.mobileprovision')
        entitlement_path = work / 'entitlements.plist'
        entitlement_path.write_bytes(plistlib.dumps(entitlement))

        command = ['codesign', '--force', '--sign', identity, '--timestamp=none',
                   '--generate-entitlement-der']
        frameworks = []
        for path in sorted(app.rglob('*')):
            if path.is_symlink():
                raise ValueError(f'unexpected symlink in app: {path}')
            if path.is_dir() and path.suffix == '.framework':
                frameworks.append(path)
            if path.is_file() and path != main:
                with path.open('rb') as stream:
                    macho = stream.read(4) in MACHO_64
                if macho:
                    run(*command, path)
        for framework in sorted(frameworks, key=lambda path: len(path.parts), reverse=True):
            run(*command, framework)
        for path in (main, app):
            run(*command, '--entitlements', entitlement_path, path)
        run('codesign', '--verify', '--deep', '--strict', app)
        app.rename(args.out)
    print(f'Signed {args.out} as {bundle}')


def stage_runtime(args, work):
    if args.kit is None:
        parent = args.data_root / 'resources/pack'
        pack = parent / 'runtime-update'
        sums = parent / 'runtime-update.SHA256SUMS'
    else:
        runtime = json.loads((args.kit / 'manifest.json').read_text())['runtime']
        paths = []
        for key in ('archive', 'checksums'):
            row = runtime[key]
            path = (args.kit / row['path']).resolve()
            if not path.is_relative_to(args.kit.resolve()) or sha256(path) != row['sha256']:
                raise ValueError(f'install kit runtime checksum mismatch: {key}')
            paths.append(path)
        archive_path, sums = paths
        with tarfile.open(archive_path) as archive:
            archive.extractall(work, filter='data')
        pack = work / 'runtime-update'
    home = work / 'home'
    run('bash', Path(__file__).with_name('install-runtime-home.sh'), home,
        pack, '--delta', '--sums', sums)
    return home / 'Documents/updated'


def readback_matches(device, domain, runtime, destination):
    # A transport failure says nothing about the contents of the container.
    listing = run(*DEV, 'info', 'files', '--device', device, *domain,
                  '--subdirectory', 'Documents', '--no-recurse', '--json-output', '-',
                  stdout=subprocess.PIPE)
    files = json.loads(listing.stdout)['result']['files']
    if not any(item['name'] == 'updated' for item in files):
        return False
    destination.mkdir()
    for name in ('fingerprint.json', 'assets.scdb'):
        path = destination / name
        run(*DEV, 'copy', 'from', '--device', device, *domain,
            '--source', f'Documents/updated/{name}', '--destination', path)
        if sha256(path) != sha256(runtime / name):
            return False
    return True


def install(args):
    app = args.app.resolve()
    profile, _, bundle = profile_entitlements(app / 'embedded.mobileprovision')
    info = plistlib.loads((app / 'Info.plist').read_bytes())
    if bundle != info['CFBundleIdentifier']:
        raise ValueError('app and provisioning profile have different bundle identifiers')
    if args.device.upper() not in {device.upper() for device in profile.get('ProvisionedDevices', ())}:
        raise ValueError('the provisioning profile does not list this device UDID')
    run('codesign', '--verify', '--deep', '--strict', app)
    with tempfile.TemporaryDirectory(prefix='ios-install-') as work:
        work = Path(work)
        runtime = stage_runtime(args, work)
        run(*DEV, 'install', 'app', '--device', args.device, app)
        domain = ['--domain-type', 'appDataContainer', '--domain-identifier', bundle]
        if not readback_matches(args.device, domain, runtime, work / 'before'):
            # In appDataContainer, removal can erase Library and all other
            # app data even with a destination of Documents/updated.
            run(*DEV, 'copy', 'to', '--device', args.device, *domain,
                '--source', runtime, '--destination', 'Documents/updated',
                '--remove-existing-content', 'false')
            if not readback_matches(args.device, domain, runtime, work / 'after'):
                raise ValueError('installed runtime fingerprint or asset index differs')
    print(f'Installed {bundle} with verified runtime fingerprint and asset index')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(required=True)
    signer = commands.add_parser('sign', help='sign an .app or .ipa as a new .app')
    signer.add_argument('input', type=Path)
    signer.add_argument('--profile', type=Path, required=True)
    signer.add_argument('--identity', required=True, help='Apple Development certificate SHA-1')
    signer.add_argument('--out', type=Path, required=True)
    signer.set_defaults(action=sign)
    installer = commands.add_parser('install', help='install a signed .app and stage its runtime')
    installer.add_argument('app', type=Path)
    installer.add_argument('--device', required=True, help='iPhone UDID')
    installer.add_argument('--kit', type=Path, help='extracted install kit directory')
    installer.add_argument('--data-root', type=Path, default=Path.home() / 'fl-royale-ios-data')
    installer.set_defaults(action=install)
    args = parser.parse_args()
    try:
        args.action(args)
    except (OSError, ValueError, KeyError, subprocess.CalledProcessError, tarfile.TarError,
            zipfile.BadZipFile) as error:
        parser.exit(1, f'iOS device: {error}\n')


if __name__ == '__main__':
    main()
