#!/usr/bin/env python3
"""python3 tools/ksamp-user-sym.py LOG [PID]: names the user samples ("ksamp: up") by pid and image.
The cache slide comes from the "ustacks: ... shared cache slide 0x..." line (boot with ustacks=backboardd ustacks_at=N)."""
import bisect, os, re, sys
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "dsc"))
import dsc
log = sys.argv[1]; want = int(sys.argv[2]) if len(sys.argv) > 2 else None
text = open(log, errors="replace").read()
m = re.search(r"shared cache slide (0x[0-9a-f]+)", text)
if not m: raise SystemExit("no slide: boot with ustacks=backboardd ustacks_at=70")
slide = int(m.group(1), 16)
cache = dsc.Cache(); bases = sorted((a, n) for n, a in cache.images.items()); addrs = [a for a, _ in bases]
tot = {}; img = {}
for mm in re.finditer(r"ksamp: up (\d+) (0x[0-9a-f]+)", text):
    n = int(mm.group(1)); k = int(mm.group(2), 16)
    pid = (k >> 40) & 0xfffff; addr = ((k & ((1 << 40) - 1)) << 12) + 0x800
    if want is not None and pid != want: continue
    u = addr - slide; i = bisect.bisect_right(addrs, u) - 1
    name = os.path.basename(bases[i][1]) if i >= 0 and u - addrs[i] < 0x8000000 else "(own code / heap)"
    tot[pid] = tot.get(pid, 0) + n; img[(pid, name)] = img.get((pid, name), 0) + n
for pid in sorted(tot, key=lambda p: -tot[p]):
    print("pid %d: %d samples" % (pid, tot[pid]))
    for (p, nm), n in sorted(img.items(), key=lambda x: -x[1]):
        if p == pid: print("   %6d  %s" % (n, nm))
