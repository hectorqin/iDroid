#!/usr/bin/env python3
"""Stage the pinned Turnip build for a device test, or for build-apk.sh (--apk DIR)."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tarfile
import tempfile

REPO = Path(__file__).resolve().parents[1]
APP = 'dev.idroid.panel'
REMOTE = f'/data/user/0/{APP}/files/dev/turnip-icd'
MIRROR = 'https://packages-cf.termux.dev/apt/termux-main/'
LOCK = REPO / 'gpu/tests/turnip-packages.txt'


def collect(cache, scratch, stage, apk):
    rows = []
    for line in LOCK.read_text().splitlines():
        if not line or line.startswith('#'):
            continue
        digest, path, *libs = line.split()
        if not libs and not apk:
            continue
        deb = cache / Path(path).name
        if not deb.exists() or hashlib.sha256(deb.read_bytes()).hexdigest() != digest:
            download = scratch / 'download.deb'
            subprocess.run(['curl', '-fLsS', '--retry', '2', '-o', download, MIRROR + path], check=True)
            if hashlib.sha256(download.read_bytes()).hexdigest() != digest:
                raise SystemExit(f'Checksum mismatch: {path}')
            download.replace(deb)
        extracted = scratch / deb.stem
        subprocess.run(['dpkg-deb', '-x', deb, extracted], check=True)
        prefix = extracted / 'data/data/com.termux/files/usr'
        for lib in libs:
            # PackageManager extracts only lib*.so. Keep the ELF bytes (and therefore SONAME
            # and DT_NEEDED) intact; the GPU process gets its own search path for these names.
            name = 'libidroid_tu_' + lib.replace('.', '_') + '.so' if apk else lib
            shutil.copyfile(prefix / 'lib' / lib, stage / name)
            (stage / name).chmod(0o755)
            rows.append(f'{lib} {name}')
        if apk:
            docs = prefix / 'share/doc'
            for f in sorted(docs.rglob('*')):
                source = f
                if f.is_symlink() and not f.is_file():
                    # Termux puts common license texts in its separate termux-licenses package.
                    location = f.resolve().relative_to((prefix / 'share/LICENSES').resolve())
                    shared, = scratch.glob('termux-licenses_*/data/data/com.termux/files/usr/share/LICENSES')
                    source = shared / location
                if source.is_file():
                    target = apk / 'assets/gpu/turnip/notices' / f.relative_to(docs)
                    target.parent.mkdir(parents=True, exist_ok=True)
                    shutil.copyfile(source, target)
    if apk:
        assets = apk / 'assets/gpu/turnip'
        assets.mkdir(parents=True, exist_ok=True)
        (assets / 'libraries.txt').write_text('\n'.join(rows) + '\n')
        shutil.copyfile(LOCK, assets / 'sources.txt')
        shutil.copyfile(REPO / 'gpu/notices/mesa-26.3.2.rst', assets / 'notices/mesa-26.3.2.rst')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--apk', type=Path, metavar='DIR', help='populate an APK staging tree without a device')
    apk = parser.parse_args().apk
    if not apk:
        serial = os.environ.get('ANDROID_SERIAL')
        if not serial:
            raise SystemExit('Set ANDROID_SERIAL to the test phone.')
        adb = ['adb', '-s', serial]
        subprocess.run(adb + ['shell', 'run-as', APP, 'id'], check=True)
    cache = REPO / 'build/gpu/turnip-packages'
    cache.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=cache) as scratch:
        root = Path(scratch)
        stage = apk / 'lib/arm64-v8a' if apk else root / 'stage'
        stage.mkdir(parents=True, exist_ok=True)
        collect(cache, root, stage, apk)
        if apk:
            return
        (stage / 'freedreno.json').write_text(json.dumps({'file_format_version': '1.0.0', 'ICD': {
            'api_version': '1.4.363', 'library_path': REMOTE + '/libvulkan_freedreno.so'}}))
        archive = root / 'driver.tar'
        with tarfile.open(archive, 'w') as tar:
            for lib in sorted(stage.iterdir()):
                tar.add(lib, arcname=lib.name)
        subprocess.run(adb + ['shell', 'run-as', APP, 'mkdir', '-p', REMOTE], check=True)
        with archive.open('rb') as data:
            subprocess.run(adb + ['exec-in', 'run-as', APP, 'tar', '-xf', '-', '-C', REMOTE], stdin=data, check=True)
    print('Pass the following environment to the test host (and its shader compiler):')
    print(f'LD_LIBRARY_PATH={REMOTE} VK_DRIVER_FILES={REMOTE}/freedreno.json')


if __name__ == '__main__':
    main()
