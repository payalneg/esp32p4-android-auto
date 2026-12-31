#!/usr/bin/env python3
# Passive BlueZ D-Bus monitor analysis, reassembles VESC frames across
# GATT notifications; no device access or traffic generation.
import argparse, re, binascii, collections, statistics
from pathlib import Path
ap=argparse.ArgumentParser()
ap.add_argument("logs", nargs="+", type=Path)
ap.add_argument("--peer",default="0C:8B:95:C0:A9:AE")
a=ap.parse_args()
def describe(v):
    if not v: return "-"
    q=sorted(v)
    return f"min {min(v):.1f}, median {statistics.median(v):.1f}, mean {statistics.mean(v):.1f}, p95 {q[min(len(q)-1,int(.95*len(q)))]:.1f}, max {max(v):.1f}"
for path in a.logs:
    txt=path.read_text()
    groups=re.split(r"(?m)^(?=(?:signal|method call) time=)",txt)
    tss=[]; stats=collections.defaultdict(list); pending=collections.defaultdict(collections.deque)
    counts=collections.Counter(); data_bytes=collections.Counter(); sizes=collections.defaultdict(list); sends=collections.defaultdict(list)
    invalid=0; buf={"tx":bytearray(),"rx":bytearray()}
    for g in groups:
        h=g.splitlines()[0] if g.splitlines() else ""
        if "dev_"+a.peer.replace(":","_") not in h:continue
        tm=re.search(r"time=(\d+\.\d+)",h)
        if not tm:continue
        t=float(tm.group(1)); d="tx" if h.startswith("method call") else "rx"
        m=re.search(r"array of bytes \[([^\]]+)\]",g)
        if not m:continue
        frame=bytes.fromhex(m.group(1)); tss.append(t)
        data_bytes[d]+=len(frame); sizes[d].append(len(frame)); b=buf[d]; b.extend(frame)
        while len(b)>=6:
            if b[0] not in (2,3): del b[0]; invalid+=1; continue
            off=b[0]; n=int.from_bytes(b[1:off],"big")
            if n==0 or n>2048: del b[0]; invalid+=1; continue
            total=off+n+3
            if len(b)<total: break
            if b[total-1]!=3 or binascii.crc_hqx(b[off:off+n],0)!=int.from_bytes(b[off+n:off+n+2],"big"): del b[0]; invalid+=1; continue
            data=bytes(b[off:off+n]); del b[:total]
            if data[0]==34 and len(data)>2: data=data[2:]
            if data[0]==51: k="telemetry"
            elif data[0]==36 and data[1:3]==b"VP" and len(data)>3: k={4:"LISP dashboard",132:"LISP dashboard",1:"LISP UI",129:"LISP UI",3:"LISP state",130:"LISP state"}.get(data[3],"other VP")
            else: k="other"
            counts[(d,k)]+=1
            if d=="tx": sends[k].append(t); pending[k].append(t)
            elif pending[k]: stats[k].append((t-pending[k].popleft())*1000)
    if len(tss)<2: print(path.name, "Insufficient capture"); continue
    duration=max(tss)-min(tss)
    print(path.name)
    print(f"Duration {duration:.3f}s; valid frames {sum(counts.values())}; discarded bytes {invalid}, remainder { {d:len(b) for d,b in buf.items()} }")
    for (d,k),v in counts.items(): print(d,k,v, f"{v/duration:.2f} Hz")
    for k,v in stats.items():
        print(k,"matched",len(v),"RTT ms:",describe(v)); print("  send intervals ms:",describe([(b-a)*1000 for a,b in zip(sends[k],sends[k][1:])]))
    for k,n in data_bytes.items(): print(k,n,"bytes",f"{n/duration:.0f} B/s",f"max notification/write {max(sizes[k])}")
