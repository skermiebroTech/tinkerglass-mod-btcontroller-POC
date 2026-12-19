#!/usr/bin/env python3
# Per-length correlation of 0xe07 against 0x1c00 ground truth.
import re, sys, math
PATH = sys.argv[1] if len(sys.argv) > 1 else "e07cap.txt"
TRUTH = {"roll":200,"pitch":211,"throttle":222,"yaw":233,"wheel":244}
line_re=re.compile(r'(\d+):(\d+):(\d+)\.(\d+)\s')
pay_re=re.compile(r'sendto\(\d+(?:<[^>]*>)?,\s*"((?:\\x[0-9a-f]{2})+)"')
dest_re=re.compile(r'sun_path=@"((?:\\x[0-9a-f]{2})+)"')
def unhex(s): return bytes(int(b,16) for b in re.findall(r'\\x([0-9a-f]{2})',s))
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
uit=[t for t,_ in ui]
def near(t):
    lo,hi,best=0,len(uit)-1,0
    while lo<=hi:
        mid=(lo+hi)//2
        if uit[mid]<t: best=mid; lo=mid+1
        else: hi=mid-1
    c=[best,min(best+1,len(uit)-1)]; return min(c,key=lambda i:abs(uit[i]-t))
def pear(a,b):
    m=[i for i in range(len(a)) if a[i] is not None and b[i] is not None]
    if len(m)<10: return 0.0
    xa=[a[i] for i in m]; xb=[b[i] for i in m]
    ma=sum(xa)/len(xa); mb=sum(xb)/len(xb)
    va=sum((x-ma)**2 for x in xa); vb=sum((x-mb)**2 for x in xb)
    if va==0 or vb==0: return 0.0
    return sum((xa[i]-ma)*(xb[i]-mb) for i in range(len(m)))/math.sqrt(va*vb)
lens={}
for t,fr in e07: lens[len(fr)]=lens.get(len(fr),0)+1
print("e07 lengths:",dict(sorted(lens.items(),key=lambda x:-x[1])))
for L in sorted(lens, key=lambda x:-lens[x]):
    if lens[L]<40: continue
    rows=[(t,fr) for t,fr in e07 if len(fr)==L]
    truth={k:[] for k in TRUTH}; cols={}
    for t,fr in rows:
        j=near(t); ut,uf=ui[j]
        if abs(ut-t)>0.05: continue
        for k,o in TRUTH.items(): truth[k].append(bits(uf,o,11))
        for s in range(0,L*8-11): cols.setdefault(s,[]).append(bits(fr,s,11))
    n=len(truth['roll'])
    print(f"\n=== len {L} (n={n} paired) ===")
    if n<30: print("  too few"); continue
    for k in TRUTH:
        best=max(((abs(pear(truth[k],c)),pear(truth[k],c),s) for s,c in cols.items()),default=(0,0,0))
        ar,r,s=best
        col=[v for v in cols[s] if v is not None] if cols else []
        rng=f"{min(col)}..{max(col)}" if col else ""
        print(f"  {k:9s} best bit{s:3d}(byte{s//8}.{s%8}) r={r:+.3f} [{rng}]")
