"""Offline dependency staging for the original TF811 only; no boot or radio changes."""
from pathlib import Path
import re,sys,subprocess,shutil,hashlib
import argparse
ap=argparse.ArgumentParser(description=__doc__)
ap.add_argument("stock",type=Path)
ap.add_argument("out",type=Path)
ap.add_argument("--session",action="store_true",help="also stage OEM session owner and P2P tools for isolated analysis only")
args=ap.parse_args()
stock=args.stock.resolve()
out=args.out.resolve()
out.mkdir(mode=0o700,parents=True,exist_ok=False)
for d in ('lib','bin'): (out/d).mkdir()
queue=['z-link','gocsdk','mdnsd','libzlink.so','libzlink-main.so','libzbt-main.so',
       'libAirPlay.so','libAirPlaySupport.so','libAudioStream.so','libCoreUtils.so',
       'libScreenStream.so','libdns_sd.so']
extra={}
if args.session:
    # S01app runs sdvcam and zlink.sh in parallel. The latter is not a
    # stand-alone session initializer. Do not copy or execute boot scripts.
    extra={"sdvcam":"usr/bin","wpa_cli":"usr/sbin","wpa_supplicant":"usr/sbin",
           "udhcpd":"usr/sbin"}
    queue.extend(extra)
    queue.extend(["libssl.so","libcrypto.so"])
done=set()
manifest=[]
while queue:
    name=queue.pop(0)
    if name in done or name in ('libc.so','libgcc_s.so.1'):continue
    assert re.fullmatch('[a-zA-Z0-9._+-]+',name)
    done.add(name)
    dirs=['usr/lib/eyesee-mpp','usr/lib','lib'] if name.startswith('lib') else ['usr/bin']
    if name in extra: dirs=[extra[name]]
    f=next((stock/d/name for d in dirs if (stock/d/name).is_file()),None)
    if not f or stock not in f.resolve().parents:raise SystemExit('Missing OEM dependency: '+name)
    header=f.read_bytes()[:20]
    if header[:6]!=b'\x7fELF\x01\x01' or header[18:20]!=b'\x28\x00':
        raise SystemExit('Not ARM32 little endian ELF: '+name)
    deps=subprocess.check_output(['readelf','-d',str(f)],text=True)
    queue.extend(re.findall(r'NEEDED.*?\[([^\]]+)\]',deps))
    dest=out/('lib' if name.startswith('lib') else 'bin')/name
    if name in extra:
        dest=out/extra[name]/name
        dest.parent.mkdir(parents=True,exist_ok=True)
    if args.session and name in ('libssl.so','libcrypto.so'):
        versioned=f.with_name(name+'.1.1')
        if stock not in versioned.resolve().parents or f.read_bytes()!=versioned.read_bytes():
            raise SystemExit('Unexpected OEM alias: '+name)
        queue.append(versioned.name)
        dest.symlink_to(versioned.name)
        continue
    shutil.copyfile(f,dest);dest.chmod(0o755)
    manifest.append(hashlib.sha256(dest.read_bytes()).hexdigest()+'  '+str(dest.relative_to(out)))
if args.session:
    for name in ['rtlbt/rtl8733bs_fw','rtlbt/rtl8733bs_config','p2p_udhcpd.conf']:
        rel=Path('etc/firmware')/name
        src=stock/rel
        if stock not in src.resolve().parents or not src.is_file():raise SystemExit('Missing '+name)
        dest=out/rel
        dest.parent.mkdir(parents=True,exist_ok=True)
        shutil.copyfile(src,dest)
        manifest.append(hashlib.sha256(dest.read_bytes()).hexdigest()+'  '+str(rel))
    for alias in ['libssl.so','libcrypto.so']:
        dest=out/'lib'/alias
        manifest.append(hashlib.sha256(dest.read_bytes()).hexdigest()+'  lib/'+alias)
(out/'SHA256SUMS').write_text('\n'.join(manifest)+'\n')
print(len(done),'ELFs',sum(f.stat().st_size for f in out.rglob('*') if f.is_file() and not f.is_symlink()),'bytes')
