"""How much `ccftable.infer` saves over the naive schema (every column plain byte planes, floats as bit patterns).

    python bench/infer_vs_planes.py FILE.npz...        # npz of named columns, e.g. from `python -m ccftable export -o x.npz`

The figures in docs/design.md come from four tables of the application this format was extracted from: a month of 60 s
bars, a day of stock ticks, a month of 1 s market columns and an hour of trade events (values as float64 and time stamps
as int64). Those files are not published; `docs/roadmap.md` says when a public recipe replaces them.
"""

import sys
import time

import numpy as np

import ccftable


def naive(table):
    columns = []
    for name, a in table.items():
        word = {"word": "bits"} if a.dtype.kind == "f" else {"word": "int", "bytes": a.dtype.itemsize, "signed": a.dtype.kind == "i" or a.dtype.itemsize == 8}
        columns.append({"name": name, "value": word, "code": {"word": "planes", "zigzag": bool(a.dtype.kind in "if" and (a < 0).any())}})
    return {"columns": columns}


for path in sys.argv[1:]:
    table = dict(np.load(path))
    a, b = len(ccftable.dumps(naive(table), table)), None
    started = time.perf_counter()
    schema = ccftable.infer(table)
    spent = time.perf_counter() - started
    b = len(ccftable.dumps(schema, table))
    raw = sum(x.nbytes for x in table.values())
    print(f"{path}: {len(next(iter(table.values())))} rows, raw {raw}, naive {a} ({a / raw:.3f}), infer {b} ({b / raw:.3f}), "
          f"infer is {b / a:.3f} of naive, {spent:.2f}s to infer")
