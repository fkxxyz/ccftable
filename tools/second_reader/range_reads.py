import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
CONF = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'spec', 'conformance')
import glob, os, numpy as np
import reader
from reader import *
tot = bad = 0
for f in sorted(glob.glob(CONF + "/*.ccf")):
    nm = os.path.basename(f)[:-4]
    c = open_file(f)
    if c.decl.index >= len(c.decl.cols):
        continue  # no index column: a range read is refused
    ic = c.decl.cols[c.decl.index]
    try:
        names = [x.name for x in c.decl.cols if not x.code.name.startswith("tans.")]
        full = c.read(names)
    except CcfError as e:
        print(nm, "skip", e); continue
    if c.rows == 0:
        r = c.read_range(0, 10, names); print(nm, "empty file range ->", {k: len(v[0]) for k, v in r.items()}); continue
    t = full[ic.name][0]
    cr = c.chunk_rows
    ranges = {}
    # inside a chunk
    k = 0; seg = t[:min(cr, len(t))]
    ranges["inside"] = (int(seg[len(seg)//4]), int(seg[(3*len(seg))//4]) )
    # spanning chunks (if >1 chunk)
    if c.chunk_count > 1:
        ranges["spanning"] = (int(t[cr - 3]), int(t[min(cr + 5, len(t) - 1)]) + 1)
        ranges["spanning-all-mid"] = (int(t[1]), int(t[-2]))
    ranges["beyond"] = (int(t[-1]) + 1000, int(t[-1]) + 5000)
    ranges["straddle-end"] = (int(t[-3]), int(t[-1]) + 100)
    ranges["before-start"] = (int(t[0]) - 100, int(t[0]) + 2)
    ranges["empty-start>=stop"] = (int(t[5]), int(t[5]))
    for rn, (a, b) in ranges.items():
        r = c.read_range(a, b, names)
        m = (t >= a) & (t < b)
        ok = all((r[n][0] == full[n][0][m]).all() and r[n][1].tobytes() == full[n][1][m].tobytes() for n in names)
        tot += 1; bad += (not ok)
        print(f"{nm:18s} {rn:18s} [{a},{b}) rows={int(m.sum()):5d} {'PASS' if ok else 'FAIL'}")
print("range reads:", tot, "fail", bad)
# column projection: anchored column only, whole read
c = open_file(CONF + "/anchors.ccf"); full = c.read()
for n in ("p_bias_scale", "p_min_sub", "p_self"):
    r = c.read([n]); print("projection", n, (r[n][0] == full[n][0]).all())
