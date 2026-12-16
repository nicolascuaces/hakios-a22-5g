#!/usr/bin/env python3
"""python3 tools/ksamp-user-sym2.py LOG PID [IMAGE...]: the hottest pages of a process, with the symbols in and just before each page."""
import bisect, os, re, sys
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "dsc"))
import dsc
log, want = sys.argv[1], int(sys.argv[2]); only = sys.argv[3:]
text = open(log, errors="replace").read()
slide = int(re.search(r"shared cache slide (0x[0-9a-f]+)", text).group(1), 16)
cache = dsc.Cache(); bases = sorted((a, n) for n, a in cache.images.items()); addrs = [a for a, _ in bases]
tabs = {}
def table(name):
    if name not in tabs:
        t = {}
        try:
            im = dsc.Image(cache, name)
            for fn in (lambda: {a: s for s, a in im.export_list().items()}, im.local_symbols):
                try: t.update(fn())
                except Exception: pass
        except Exception: pass
        tabs[name] = (t, sorted(t))
    return tabs[name]
rows = []
for mm in re.finditer(r"ksamp: up (\d+) (0x[0-9a-f]+)", text):
    n = int(mm.group(1)); k = int(mm.group(2), 16)
    if ((k >> 40) & 0xfffff) != want: continue
    page = (k & ((1 << 40) - 1)) << 12; u = page - slide
    i = bisect.bisect_right(addrs, u) - 1
    if i < 0: continue
    name = bases[i][1]
    if only and not any(o in name for o in only): continue
    t, keys = table(name)
    j = bisect.bisect_right(keys, u + 4095)
    inpage = [t[x] for x in keys[max(0, bisect.bisect_right(keys, u) - 1):j]][:6]
    rows.append((n, os.path.basename(name), u - bases[i][0], inpage))
for n, img, off, syms in sorted(rows, reverse=True)[:30]:
    print("%6d  %s+%#x  %s" % (n, img, off, " | ".join(syms)))
