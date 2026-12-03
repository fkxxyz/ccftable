"""A comparison table in Markdown from result files (the README's tables are excerpts of it), the rows ordered by the
size on the first dataset:

    python bench/table.py "1 min=bench/results/1m.jsonl" "1 s=bench/results/1s.jsonl"
"""

import json
import sys


def load(path):
    return {r["codec"]: r for r in map(json.loads, open(path))}


tables = [(label, load(path)) for label, path in (arg.split("=", 1) for arg in sys.argv[1:])]
first = tables[0][1]
print("| Codec | " + " | ".join(f"{label}: bytes a row | ratio | decode ns a row" for label, _ in tables) + " |")
print("| --- |" + " ---: | ---: | ---: |" * len(tables))
for name in sorted(first, key=lambda n: first[n]["bytes"]):
    cells = []
    for _, table in tables:
        r = table.get(name)
        cells += [f"{r['bytes_per_row']:.2f}", f"{r['ratio']:.2f}x", f"{r['dec_ns_per_row']:.1f}"] if r else ["-"] * 3
    print(f"| {name} | " + " | ".join(cells) + " |")
