#!/usr/bin/env python3
import sys, math
PATH = sys.argv[1] if len(sys.argv) > 1 else "sweep.txt"
TRUTH = {"roll":200,"pitch":211,"throttle":222,"yaw":233,"wheel":244}
def bits(fr,s,w):
    v=0
    for i in range(w):
        b=s+i
        if b//8>=len(fr): return None
        v|=((fr[b//8]>>(b%8))&1)<<i
    return v
U=[]; T=[]
for ln in open(PATH,errors='replace'):
    p=ln.split()
    if len(p)<4: continue
    if p[0]=="U" and p[2].startswith("ep"):
        t=float(p[1]); fr=bytes.fromhex(p[4]); U.append((t,fr))
    elif p[0]=="T":
        t=float(p[1]); fr=bytes.fromhex(p[3]); T.append((t,fr))
T.sort(); U.sort()
Tt=[t for t,_ in T]
def nearT(t):
    import bisect
    i=bisect.bisect_left(Tt,t)
    c=[x for x in (i-1,i) if 0<=x<len(Tt)]
    return min(c,key=lambda j:abs(Tt[j]-t)) if c else None
def pear(a,b):
    m=[i for i in range(len(a)) if a[i] is not None and b[i] is not None]
    if len(m)<10: return 0.0
    xa=[a[i] for i in m];xb=[b[i] for i in m]
    ma=sum(xa)/len(xa);mb=sum(xb)/len(xb)
    va=sum((x-ma)**2 for x in xa);vb=sum((x-mb)**2 for x in xb)
    if va==0 or vb==0: return 0.0
    return sum((xa[i]-ma)*(xb[i]-mb) for i in range(len(m)))/math.sqrt(va*vb)
# group U by length
from collections import defaultdict
byL=defaultdict(list)
for t,fr in U: byL[len(fr)].append((t,fr))
print("ground-truth T:",len(T)," USB U:",len(U))
for L in sorted(byL,key=lambda x:-len(byL[x])):
    rows=byL[L]
    if len(rows)<25: continue
    truth={k:[] for k in TRUTH}; cols11={}; cols16={}
    for t,fr in rows:
        j=nearT(t)
        if j is None or abs(Tt[j]-t)>0.05: continue
        uf=T[j][1]
        for k,o in TRUTH.items(): truth[k].append(bits(uf,o,11))
        for s in range(0,L*8-11): cols11.setdefault(s,[]).append(bits(fr,s,11))
        for bi in range(0,L-1): cols16.setdefault(bi,[]).append(fr[bi]|(fr[bi+1]<<8))
    n=len(truth['roll'])
    print(f"\n=== ep05 len {L}  (n={n} paired of {len(rows)}) ===")
    if n<20: print("  too few"); continue
    for k in TRUTH:
        b11=max(((abs(pear(truth[k],c)),pear(truth[k],c),'11b',s) for s,c in cols11.items()),default=(0,0,'',0))
        b16=max(((abs(pear(truth[k],c)),pear(truth[k],c),'16LE',s) for s,c in cols16.items()),default=(0,0,'',0))
        best=max(b11,b16)
        ar,r,kind,s=best
        col=(cols11 if kind=='11b' else cols16)[s]
        col=[v for v in col if v is not None]
        rng=f"{min(col)}..{max(col)}" if col else ""
        where=f"bit{s}(B{s//8}.{s%8})" if kind=='11b' else f"B{s}-{s+1}"
        print(f"  {k:9s} r={r:+.3f} {kind} {where} [{rng}]")
