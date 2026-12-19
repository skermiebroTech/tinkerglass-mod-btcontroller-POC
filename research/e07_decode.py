#!/usr/bin/env python3
# Decode the dji_wlm control stream (dest 0x0e07) stick bit offsets.
#
# Input: an strace -xx -tt capture of dji_sys sendto (from e07_capture.sh).
# Ground truth: the 0x1c00 (UI) frames, whose 37-byte layout is known.
# Each input frame makes dji_sys emit to 0x1c00 AND 0x0e07 within ~ms, so we
# pair each 0xe07 send with the nearest 0x1c00 send in time, decode the known
# axes from 0x1c00, then scan every 11-bit LSB-first window of 0xe07 for the
# window whose value tracks each axis (max |Pearson r|).
import re, sys, math

PATH = sys.argv[1] if len(sys.argv) > 1 else "e07cap.txt"

# known 0x1c00 / 0x1c01 layout: 11-bit LSB-first axes
TRUTH = {"roll": 200, "pitch": 211, "throttle": 222, "yaw": 233, "wheel": 244}

line_re = re.compile(r'(\d+):(\d+):(\d+)\.(\d+)\s')
# payload: the "..." buffer after the fd arg of sendto
pay_re = re.compile(r'sendto\(\d+(?:<[^>]*>)?,\s*"((?:\\x[0-9a-f]{2})+)"')
# dest id appears as /duss/mb/0x.... encoded in the sockaddr bytes
dest_re = re.compile(r'\\x2f\\x64\\x75\\x73\\x73\\x2f\\x6d\\x62\\x2f'
                     r'((?:\\x[0-9a-f]{2})+)')

def unhex(s):
    return bytes(int(b, 16) for b in re.findall(r'\\x([0-9a-f]{2})', s))

def bits(fr, start, width):
    v = 0
    for i in range(width):
        b = start + i
        if b // 8 >= len(fr):
            return None
        v |= ((fr[b // 8] >> (b % 8)) & 1) << i
    return v

def ts(m):
    h, mi, s, us = (int(x) for x in m.groups())
    return ((h * 60 + mi) * 60 + s) + int(str(us).ljust(6, '0')[:6]) / 1e6

ui = []      # (t, frame)  dest 0x1c00
e07 = []     # (t, frame)  dest 0x0e07
destcount = {}

with open(PATH, errors='replace') as f:
    for ln in f:
        lm = line_re.search(ln)
        pm = pay_re.search(ln)
        dm = dest_re.search(ln)
        if not (lm and pm and dm):
            continue
        dest = unhex(dm.group(1)).split(b'\x00', 1)[0].decode('latin1')
        destcount[dest] = destcount.get(dest, 0) + 1
        fr = unhex(pm.group(1))
        t = ts(lm)
        if dest == "0x1c00" and len(fr) >= 37:
            ui.append((t, fr))
        elif dest in ("0x0e07", "0xe07"):
            e07.append((t, fr))

print("dest counts:", dict(sorted(destcount.items(), key=lambda x: -x[1])))
print(f"ui(0x1c00) samples={len(ui)}  e07 samples={len(e07)}")
if not ui or not e07:
    print("need both streams; capture longer / check filter")
    sys.exit(0)

e07_lens = {}
for _, fr in e07:
    e07_lens[len(fr)] = e07_lens.get(len(fr), 0) + 1
print("e07 frame lengths:", dict(sorted(e07_lens.items(), key=lambda x: -x[1])))
LEN = max(e07_lens, key=e07_lens.get)

# pair each e07 with nearest-in-time ui frame
uit = [t for t, _ in ui]
def nearest_ui(t):
    lo, hi = 0, len(uit) - 1
    best = 0
    while lo <= hi:
        mid = (lo + hi) // 2
        if uit[mid] < t:
            best = mid; lo = mid + 1
        else:
            hi = mid - 1
    c = [best, min(best + 1, len(uit) - 1)]
    return min(c, key=lambda i: abs(uit[i] - t))

truth = {k: [] for k in TRUTH}
cols = {}   # bit offset -> list of e07 window values
for t, fr in e07:
    if len(fr) != LEN:
        continue
    j = nearest_ui(t)
    ut, uf = ui[j]
    if abs(ut - t) > 0.05:   # 50 ms guard
        continue
    for k, off in TRUTH.items():
        truth[k].append(bits(uf, off, 11))
    for s in range(0, LEN * 8 - 11):
        cols.setdefault(s, []).append(bits(fr, s, 11))

n = len(next(iter(truth.values())))
print(f"paired samples={n}")
if n < 30:
    print("too few paired samples; capture longer")
    sys.exit(0)

def pearson(a, b):
    m = [i for i in range(len(a)) if a[i] is not None and b[i] is not None]
    if len(m) < 10:
        return 0.0
    xa = [a[i] for i in m]; xb = [b[i] for i in m]
    ma = sum(xa) / len(xa); mb = sum(xb) / len(xb)
    va = sum((x - ma) ** 2 for x in xa); vb = sum((x - mb) ** 2 for x in xb)
    if va == 0 or vb == 0:
        return 0.0
    cov = sum((xa[i] - ma) * (xb[i] - mb) for i in range(len(m)))
    return cov / math.sqrt(va * vb)

print("\nbest 11-bit LSB-first window per axis (offset, r, min..max on e07):")
for k in TRUTH:
    scored = []
    for s, col in cols.items():
        r = pearson(truth[k], col)
        scored.append((abs(r), r, s))
    scored.sort(reverse=True)
    best = scored[:4]
    print(f"\n {k:9s} truth {min(v for v in truth[k] if v is not None)}.."
          f"{max(v for v in truth[k] if v is not None)}")
    for ar, r, s in best:
        col = [v for v in cols[s] if v is not None]
        print(f"   bit{s:3d} (byte{s//8}.{s%8})  r={r:+.3f}  "
              f"{min(col)}..{max(col)}")
