#!/usr/bin/env python3
"""Migrate the debuggable arm64 iDroid app across signing keys, without installing or uninstalling any APK.

backup DIR stops iDroid and saves the old APK and persistent app data to a NEW directory on the computer.
verify DIR checks the local backup without a device. restore DIR requires a fresh installation on the same phone.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shlex
import subprocess as sp
import sys
import tarfile
import tempfile

REPO = Path(__file__).resolve().parents[1]
APP = 'dev.idroid.panel'
ARCHIVE = 'app.tar.zst'
REMOTE = 'cache/idroid-migration-tools'
ROOTS = {'files', 'shared_prefs', 'databases', 'no_backup'}
EXCLUDES = ['files/dev', 'files/.ikernel-shm', 'files/gpu', 'files/gpu-host.log', 'files/gpu-probe.log', 'files/ikernel.log']
TAR_FLAGS = ['--xattrs', '--xattrs-include=user.*']


def checksum(path):
    h = hashlib.sha256()
    with path.open('rb') as f:
        for chunk in iter(lambda: f.read(4 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


def checked_pipe(left, right, output=None):
    with sp.Popen(left, stdout=sp.PIPE) as upstream:
        try:
            with sp.Popen(right, stdin=upstream.stdout, stdout=output) as downstream:
                upstream.stdout.close()
                if downstream.wait():
                    raise RuntimeError(f'{right[0]} failed')
        finally:
            upstream.stdout.close()
        if upstream.wait():
            raise RuntimeError(f'{left[0]} failed')


def inspect(backup):
    # Read all frames; archive offsets skip sparse holes without expanding them.
    needed = {'files/root/sbin/launchd', 'files/disks/disk0s1'}
    count = 0
    has_sparse_disk = False
    with sp.Popen(['zstd', '-dcq', '--', backup / ARCHIVE], stdout=sp.PIPE) as proc:
        try:
            with tarfile.open(fileobj=proc.stdout, mode='r|') as tar:
                for entry in tar:
                    name = entry.name.rstrip('/')
                    if name.split('/')[0] not in ROOTS or '..' in name.split('/'):
                        raise RuntimeError('Unexpected path in archive')
                    if name == 'files/disks/disk0s1' and entry.isreg() and entry.size > 0 and entry.sparse:
                        has_sparse_disk = True
                    if entry.islnk() and name == 'files/root/sbin/launchd' and entry.linkname.startswith('files/root/'):
                        needed.discard(name)
                    if entry.isreg() and entry.size > 0:
                        needed.discard(name)
                    count += 1
            while proc.stdout.read(1 << 20):
                pass
        finally:
            proc.stdout.close()
        if proc.wait() or needed or not has_sparse_disk:
            raise RuntimeError(f'Archive incomplete, or disk not sparse: {sorted(needed)}')
    return count


def validate(backup):
    m = json.loads((backup / 'verified.json').read_text())
    if m['package'] != APP or m['version'] != 1:
        raise RuntimeError('Wrong package or backup format')
    for name in [ARCHIVE, 'original.apk']:
        if checksum(backup / name) != m['sha256'][name]:
            raise RuntimeError(f'Checksum mismatch: {name}')
    if inspect(backup) != m['entries']:
        raise RuntimeError('Archive entry count mismatch')
    print('Backup verified:', backup, flush=True)
    return m


class Device:
    def __init__(self):
        self.serial = sp.check_output(['adb', 'get-serialno'], text=True).strip()
        self.adb = ['adb', '-s', self.serial]
        abi = self.text('getprop ro.product.cpu.abi')
        if abi != 'arm64-v8a':
            raise RuntimeError(f'Expected arm64-v8a, got {abi}')
        self.text('id -u', app=True)

    def shell(self, cmd, app=False):
        if app:
            cmd = f'run-as {APP} sh -c ' + shlex.quote(cmd)
        return self.adb + ['shell', '-T', '-e', 'none', cmd]

    def text(self, cmd, app=False):
        return sp.check_output(self.shell(cmd, app), stdin=sp.DEVNULL, text=True).strip()

    def tools(self):
        cache = REPO / 'build/migration-tools'; cache.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=cache) as tmp:
            tmp = Path(tmp)
            with tarfile.open(tmp / 'tools.tar', 'w') as tools:
                for line in (REPO / 'tools/migration/packages.txt').read_text().splitlines():
                    digest, path, member = line.split()
                    deb = cache / Path(path).name
                    if not deb.exists() or checksum(deb) != digest:
                        sp.run(['curl', '-fsSL', '--retry', '2', '-o', tmp / 'download',
                                'https://packages-cf.termux.dev/apt/termux-main/' + path], check=True)
                        if checksum(tmp / 'download') != digest:
                            raise RuntimeError(f'Wrong digest: {path}')
                        (tmp / 'download').replace(deb)
                    out = tmp / deb.stem
                    sp.run(['dpkg-deb', '-x', deb, out], check=True)
                    f = (out / 'data/data/com.termux/files/usr' / member).resolve(strict=True)
                    tools.add(f, arcname=Path(member).name)
            self.text(f'mkdir -p {REMOTE}', True)
            with (tmp / 'tools.tar').open('rb') as stream:
                sp.run(self.shell(f'tar -xf - -C {REMOTE} && chmod 700 {REMOTE}/tar', True), stdin=stream, check=True)
        private = self.text('pwd', True) + '/' + REMOTE
        self.tar = f'env LD_LIBRARY_PATH={shlex.quote(private)} {shlex.quote(private + "/tar")}'
        if 'GNU tar' not in self.text(self.tar + ' --version', True):
            raise RuntimeError('GNU tar required on device')

    def stop(self):
        self.text(f'am force-stop {APP}')
        # The developer-launched guest from a previous test can outlive the activity. Stop
        # only binaries running from this package's own developer directory, and recheck.
        self.text('''set -eu
home=$(pwd -P)
for pass in 1 2 3 check; do
 for pid in $(ps -o pid= -u "$(id -u)"); do
  exe=$(readlink "/proc/$pid/exe" 2>/dev/null) || continue
  case "$exe" in "$home"/files/dev/*) [ "$pass" != check ] || exit 1; kill -KILL "$pid" 2>/dev/null || :;; esac
 done
done
''', True)


def backup_to(dest):
    d = Device()  # never create an empty 'backup' when no phone is connected
    if dest.exists():
        raise RuntimeError('Backup directory already exists. Choose a new one.')
    d.text('test -s files/root/sbin/launchd && test -s files/disks/disk0s1', True)
    d.tools()
    # Confirm GNU tar and this filesystem actually support holes before touching the guest.
    d.text(f'''set -eu
cd {REMOTE}
t=$(mktemp -d check.XXXXXX)
trap 'rm -rf "$t"' EXIT
truncate -s 16777216 "$t/disk"
printf x | dd of="$t/disk" bs=1 seek=16777215 conv=notrunc 2>/dev/null
{d.tar} --format=pax --sparse --hole-detection=seek --xattrs -cf "$t/check.tar" -C "$t" disk
[ "$(stat -c %s "$t/check.tar")" -lt 1048576 ] || {{ echo "Sparse backup unavailable" >&2; exit 1; }}''', True)
    paths = d.text(f'pm path {APP}').splitlines()
    if len(paths) != 1 or not paths[0].startswith('package:'):
        raise RuntimeError('Expected a single original APK')
    dest.mkdir(parents=True, mode=0o700)
    sp.run(d.adb + ['pull', paths[0][8:], dest / 'original.apk'], check=True)
    d.stop()
    roots = d.text('for p in files shared_prefs databases no_backup; do if [ -d "$p" ]; then echo "$p"; fi; done', True).splitlines()
    cmd = d.tar + ' ' + shlex.join(['--format=pax', '--sparse', '--hole-detection=seek', *TAR_FLAGS] + ['--exclude='+p for p in EXCLUDES] + ['-cf', '-', '--', *roots])
    print('Saving firmware and data. Keep iDroid closed and USB connected.', flush=True)
    with (dest / (ARCHIVE + '.part')).open('xb') as out:
        checked_pipe(d.shell(cmd, True), ['zstd', '-q', '-1', '-T2', '-c'], out)
    (dest / (ARCHIVE + '.part')).rename(dest / ARCHIVE)
    entries = inspect(dest)
    manifest = {'version': 1, 'package': APP, 'serial': d.serial, 'entries': entries,
                'sha256': {n: checksum(dest / n) for n in (ARCHIVE, 'original.apk')}}
    (dest / 'verified.tmp').write_text(json.dumps(manifest, indent=2) + '\n')
    (dest / 'verified.tmp').rename(dest / 'verified.json')
    print(f'Backup verified: {dest} ({entries} entries). Old app is still installed.')


def restore_from(src):
    m = validate(src)
    d = Device()
    if d.serial != m['serial']:
        raise RuntimeError('Connect the phone saved in this backup')
    # Fail before stopping a working iOS installation. Never merge or overwrite guest data.
    empty = 'for p in files shared_prefs databases no_backup; do [ ! -e "$p" ] || { [ -d "$p" ] && [ -z "$(ls -A "$p")" ]; } || { echo "not empty: $p" >&2; exit 1; }; done'
    d.text(empty, True)
    d.tools(); d.stop()
    stage = '.idroid-restore'
    d.text(f'{empty}; mkdir -m 700 {stage}', True)
    cmd = d.tar + ' ' + shlex.join([*TAR_FLAGS, '--no-same-owner', '--same-permissions', '--delay-directory-restore', '-xf', '-', '-C', stage])
    checked_pipe(['zstd', '-dcq', '--', src / ARCHIVE], d.shell(cmd, True))
    d.text(f'''set -eu
{empty}
test -s {stage}/files/root/sbin/launchd && test -s {stage}/files/disks/disk0s1
for p in shared_prefs databases no_backup files; do
 [ -d {stage}/"$p" ] || continue
 [ ! -d "$p" ] || rmdir "$p"
 mv {stage}/"$p" "$p"
done
rmdir {stage}''', True)
    print('Restore complete. Open iDroid on the phone.')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action', choices=['backup', 'verify', 'restore'])
    parser.add_argument('directory', type=Path)
    args = parser.parse_args()
    os.umask(0o077)
    try:
        {'backup': backup_to, 'verify': validate, 'restore': restore_from}[args.action](args.directory.expanduser().resolve())
    except (OSError, RuntimeError, ValueError, KeyError, tarfile.TarError, sp.SubprocessError) as error:
        sys.exit(f'Migration stopped: {error}')
