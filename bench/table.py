"""The comparison table of the README, from the result files: python bench/table.py results/1m.jsonl results/1s.jsonl"""

import json
import sys


def load(path):
    return {r["codec"]: r for r in map(json.loads, open(path))}


first, second = load(sys.argv[1]), load(sys.argv[2])
names = sorted(first, key=lambda n: first[n]["bytes"])
print("| Codec | 1 min: bytes a bar | ratio | decode ns a bar | 1 s: bytes a bar | ratio | decode ns a bar |")
print("| --- | ---: | ---: | ---: | ---: | ---: | ---: |")
for name in names:
    cells = []
    for table in (first, second):
        r = table.get(name)
        cells += [f"{r['bytes_per_bar']:.2f}", f"{r['ratio']:.2f}x", f"{r['dec_ns_per_bar']:.1f}"] if r else ["-"] * 3
    print(f"| {name} | " + " | ".join(cells) + " |")
