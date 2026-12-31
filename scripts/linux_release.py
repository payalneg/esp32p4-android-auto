"""Local Linux artifacts only. Never accesses a physical disk or sends files."""
import argparse
import gzip
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess as sp
import sys
import zipfile

from stage_tf811 import ROOT, BASE, ASSET, validate

OUT = ROOT / 'build_linux'
KIT = Path(os.environ.get('TF811_KIT') or 'D:/work/podofo/linux-port/nor-private/release-kit').resolve()
HASHES = {
    'app1.elf': BASE,
    'nor-base.dt': '4fb74797ebfe3aecbc8fe3efa811c99c753d20c8be2ef510768caa260d46c01d',
    'zImage': '29869ce20ac6667fcd3e8f834f9dc2c2f5c0bea8a09a9a6c5b174ccf30b71663',
    'mbr-spl.bin': '2afb03ceb8cfe0a8fc9773739eebd8244a456c57e6a2a43a0f7b5975e63cca1a',
    'ota31.sqfs': '91411210d2d2bbb348a42e1d940187ffe3dc88b0754e6ff538c71da375c583aa',
    'root-ota.sqsh': 'e0b7eebcc6e1b33d44301f4363d2188bc62b5e4e409ce735c105a1a51586eb46',
    'ota.payload': '462f1aa795e2bbc74665607247fc069444336fb3a9b7fef63c5a6a04a805723f',
    'sd-p1-backup.bin': 'db82d84b027b9925792ce52c31b2c47c6ba45b71efd922455525cb36544005db',
}


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def run(step, *args):
    log = OUT / (step + '.log')
    print('Linux:', step, log, flush=True)
    with log.open('wb') as f:
        rc = sp.call(['wsl', '-d', 'Ubuntu', '--', 'bash', 'scripts/linux_release.sh',
                      step, *args], stdout=f, stderr=sp.STDOUT, cwd=ROOT)
    if rc:
        raise SystemExit(log.read_text(errors='replace')[-1600:] + '\nFailed: ' + step)


def put(source, dest):
    dest.parent.mkdir(parents=True, exist_ok=True)
    tmp = dest.with_name(dest.name + '.partial')
    shutil.copyfile(source, tmp)
    if sha(source) != sha(tmp):
        raise SystemExit('Copy failed: ' + str(dest))
    tmp.replace(dest)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('action', choices=['check', 'build', 'verify'])
    parser.add_argument('suffix', nargs='?', default='')
    args = parser.parse_args()
    version = (ROOT / 'version.txt').read_text().strip()
    if not re.fullmatch(r'\d+\.\d+\.\d+', version) or (args.action != 'verify' and not re.fullmatch(r'[\w.-]*', args.suffix)):
        raise SystemExit('Invalid version or branch')
    if args.action == 'verify':
        with zipfile.ZipFile(args.suffix) as z:
            if z.read('assets/flutter_assets/assets/firmware/vesc-display-rpi3a.bin.gz') != (OUT/'pi.bin.gz').read_bytes():
                raise SystemExit('Wrong Raspberry Pi OTA in APK')
        return
    for name, digest in HASHES.items():
        if not (KIT/name).is_file() or sha(KIT/name) != digest:
            raise SystemExit('Missing or changed TF811_KIT component: ' + name)
    sys.path.insert(0, str(ROOT/'tf811/ota'))
    import pack
    key = pack.key()
    public = key.public_key().public_bytes(pack.ser.Encoding.DER, pack.ser.PublicFormat.SubjectPublicKeyInfo)
    header = (ROOT/'tf811/ota/tf811_pub.h').read_text()
    if public != bytes(map(int, header.split('{')[1].split('}')[0].split(','))):
        raise SystemExit('Wrong TF811 signing identity')
    if args.action == 'check':
        print('TF811 kit and signing identity OK')
        return
    OUT.mkdir(exist_ok=True)
    current = OUT/'current.tf811'
    floor = KIT/'last-sequence.txt'
    seq = max([6, int(floor.read_text()) if floor.exists() else 0] +
              [validate(p.read_bytes()) for p in (current, ASSET, ROOT/'tf811/ota/current.tf811') if p.exists()]) + 1
    run('build', str(seq))
    pi = (OUT/'pi.elf').read_bytes()
    if pi[:6]!=b'\x7fELF\x02\x01' or pi[18:20]!=b'\xb7\x00':
        raise SystemExit('Not AArch64')
    (OUT/'pi.bin.gz').write_bytes(gzip.compress(pi, mtime=0))
    target = OUT/'tf.elf'
    candidate = OUT/'signed.tmp'
    sp.run([sys.executable, str(ROOT/'tf811/ota/pack.py'), '--base', KIT/'app1.elf',
            '--target', target, '--seq', str(seq), '--out', candidate], check=True)
    signed = candidate.read_bytes()
    if validate(signed) != seq or signed[52:84].hex()!=sha(target):
        raise SystemExit('TF811 build/hash mismatch')
    # Stage into current.tf811 so images step can embed it, but only advance
    # last-sequence.txt after images + pi succeed so failures never burn a seq.
    candidate.replace(current)
    label = current.with_suffix('.version')
    label.write_text(f'{version}-tf811-{seq} {sha(current)}\n', encoding='ascii')
    run('images', KIT.as_posix())
    run('pi')
    tmp = floor.with_suffix('.tmp')
    tmp.write_text(str(seq))
    tmp.replace(floor)
    # Never stage private system images in the Git-tracked release/ directory.
    dest = OUT/'release'/(version + args.suffix + '-tf' + str(seq))
    artifacts = {'tf.img.xz': f'tf811-sd-{version}-{seq}.img.xz', 'current.tf811': f'tf811-{version}-{seq}.tf811',
                 'pi.img.xz': f'rpi3a-sd-{version}.img.xz', 'pi.bin.gz': f'rpi3a-{version}.bin.gz'}
    lines = []
    for src, name in artifacts.items():
        put(OUT/src, dest/name)
        lines.append(sha(dest/name) + '  ' + name)
    (dest/'SHA256SUMS').write_text('\n'.join(lines)+'\n', encoding='ascii')
    put(OUT/'pi.elf', ROOT/'build_rpi3a/vesc-display')
    put(OUT/'pi.bin.gz', ROOT/'build_rpi3a/vesc-display.gz')
    put(OUT/'pi.bin.gz', ASSET.with_name('vesc-display-rpi3a.bin.gz'))
    put(current, ASSET)
    put(label, ASSET.with_suffix('.version'))
    put(label, dest/f'tf811-{version}-{seq}.version')
    print('Verified SD images and OTA:', dest)


if __name__ == '__main__':
    main()
