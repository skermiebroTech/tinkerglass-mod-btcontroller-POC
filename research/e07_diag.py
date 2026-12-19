#!/usr/bin/env python3
import re, sys
PATH = sys.argv[1] if len(sys.argv) > 1 else "e07cap.txt"
TRUTH = {"roll": 200, "pitch": 211, "throttle": 222, "yaw": 233, "wheel": 244}
line_re = re.compile(r'(\d+):(\d+):(\d+)\.(\d+)\s')
pay_re = re.compile(r'sendto\(\d+(?:<[^>]*>)?,\s*"((?:\\x[0-9a-f]{2})+)"')
dest_re = re.compile(r'sun_path=@"((?:\\x[0-9a-f]{2})+)"')
def unhex(s): return bytes(int(b,16) for b in re.findall(r'\\x([0-9a-f]{2})', s))
def bits(fr,s,w):
    v=0
    for i in range(w):
        b=s+i
        if b//8>=len(fr): return None
        v|=((fr[b//8]>>(b%8))&1)<<i
    return v
def ts(m):
    h,mi,s,us=(int(x) for x in m.groups()); return ((h*60+mi)*60+s)+int(str(us).ljust(6,'0')[:6])/1e6
ui=[]; e07=[]
for ln in open(PATH,errors='replace'):
    lm=line_re.search(ln); pm=pay_re.search(ln); dm=dest_re.search(ln)
    if not(lm and pm and dm): continue
    dest=unhex(dm.group(1)).split(b'\x00',1)[0].decode('latin1').rsplit('/',1)[-1]
    fr=unhex(pm.group(1)); t=ts(lm)
    if dest=="0x1c00" and len(fr)>=37: ui.append((t,fr))
    elif dest in("0x0e07","0xe07"): e07.append((t,fr))
# decode truth timeline
def dec(fr): return {k:bits(fr,o,11) for k,o in TRUTH.items()}
uidec=[(t,dec(fr)) for t,fr in ui]
uit=[t for t,_ in ui]
def near(t):
    best=min(range(len(uit)), key=lambda i:abs(uit[i]-t)); return best
# find resting e07 (all axes near center/min): pick ui frame with roll,pitch,yaw ~1024 and throttle min
def restscore(d): return abs(d['roll']-1024)+abs(d['pitch']-1024)+abs(d['yaw']-1024)
rest_idx=min(range(len(uidec)), key=lambda i:restscore(uidec[i][1]))
rt,rd=uidec[rest_idx]
# nearest e07 len35 to rest time
e35=[(t,fr) for t,fr in e07 if len(fr)==35]
def near35(t): return min(range(len(e35)), key=lambda i:abs(e35[i][0]-t))
rest_e=e35[near35(rt)][1]
print("REST ui:",{k:rd[k] for k in TRUTH},"  e07:",rest_e.hex())
def show(label, idx):
    t,d=uidec[idx]; e=e35[near35(t)][1]
    diff=[]
    for i in range(min(len(e),len(rest_e))):
        if e[i]!=rest_e[i]: diff.append(f"b{i}:{rest_e[i]:02x}->{e[i]:02x}")
    print(f"\n{label} ui:",{k:d[k] for k in TRUTH})
    print("  e07:",e.hex())
    print("  diff vs rest:"," ".join(diff) if diff else "(none)")
for axis in TRUTH:
    hi=max(range(len(uidec)), key=lambda i:uidec[i][1][axis])
    lo=min(range(len(uidec)), key=lambda i:uidec[i][1][axis])
    show(f"{axis} MAX", hi)
    show(f"{axis} MIN", lo)
