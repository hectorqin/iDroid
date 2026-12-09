#!/usr/bin/env python3
"""Stage a pinned, app-private Vulkan loader and Mesa ICD for development tests on Android.

Usage: ANDROID_SERIAL=... scripts/test-turnip-driver.py
Needs adb, curl and dpkg-deb. No Android package is installed or system setting changed.
"""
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


def main():
    serial = os.environ.get('ANDROID_SERIAL')
    if not serial:
        raise SystemExit('Set ANDROID_SERIAL to the test phone.')
    adb = ['adb', '-s', serial]
    subprocess.run(adb + ['shell', 'run-as', APP, 'id'], check=True)
    cache = REPO / 'build/gpu/turnip-packages'
    cache.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=cache) as scratch:
        root = Path(scratch)
        stage = root / 'stage'
        stage.mkdir()
        for line in (REPO / 'gpu/tests/turnip-packages.txt').read_text().splitlines():
            if not line or line.startswith('#'):
                continue
            digest, path, *libs = line.split()
            deb = cache / Path(path).name
            if not deb.exists() or hashlib.sha256(deb.read_bytes()).hexdigest() != digest:
                download = root / 'download.deb'
                subprocess.run(['curl', '-fLsS', '--retry', '2', '-o', download, MIRROR + path], check=True)
                if hashlib.sha256(download.read_bytes()).hexdigest() != digest:
                    raise SystemExit(f'Checksum mismatch: {path}')
                download.replace(deb)
            extracted = root / deb.stem
            subprocess.run(['dpkg-deb', '-x', deb, extracted], check=True)
            for lib in libs:
                shutil.copyfile(extracted / 'data/data/com.termux/files/usr/lib' / lib, stage / lib)
                (stage / lib).chmod(0o755)
        (stage / 'freedreno.json').write_text(json.dumps({'file_format_version': '1.0.0', 'ICD': {
            'api_version': '1.4.363', 'library_path': REMOTE + '/libvulkan_freedreno.so'}}))
        archive = root / 'driver.tar'
        with tarfile.open(archive, 'w') as tar:
            for lib in sorted(stage.iterdir()):
                tar.add(lib, arcname=lib.name)
        subprocess.run(adb + ['shell', 'run-as', APP, 'mkdir', '-p', REMOTE], check=True)
        with archive.open('rb') as data:
            subprocess.run(adb + ['exec-in', 'run-as', APP, 'tar', '-xf', '-', '-C', REMOTE],
                           stdin=data, check=True)
    print('Pass the following environment to the test host (and its shader compiler):')
    print(f'LD_LIBRARY_PATH={REMOTE} VK_DRIVER_FILES={REMOTE}/freedreno.json')


if __name__ == '__main__':
    main()
