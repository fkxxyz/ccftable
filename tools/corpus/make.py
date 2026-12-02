"""Writes the conformance corpus: every case of cases.py encoded by libccf, with the digests a reader must reproduce.

    CCF_LIBRARY=/path/to/libccf.so python tools/corpus/make.py [OUT_DIR]

The files in spec/conformance/ are frozen: this script writes new cases there and refuses to replace an existing file.
"""

from __future__ import annotations

import hashlib
import json
import sys
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "bindings" / "python" / "src"))
sys.path.insert(0, str(Path(__file__).parent))

import ccftable  # noqa: E402
from cases import CASES  # noqa: E402


def digest(array: np.ndarray) -> str:
    return hashlib.sha256(np.ascontiguousarray(array).tobytes()).hexdigest()


def describe(case: dict, data: bytes) -> dict:
    """What a correct reader finds in `data`: the header's numbers and a digest of every column."""
    f = ccftable.File(data)
    stored = f.read(stored=True)
    values = f.read()
    report = []
    for column in f.columns:
        name = column["name"]
        s = stored[name].astype("<i8")
        kind = "i8" if column["value"].kind == "i" else "f8"
        v = s if kind == "i8" else values[name].astype("<f8")
        report.append({"name": name, "word": column["word"], "stored_sha256": digest(s), "value_type": kind,
                       "value_sha256": digest(v), "first": [int(x) for x in s[:4]], "last": [int(x) for x in s[-4:]]})
    coders = sorted({(c.get("code") or {"word": "planes"})["word"] for c in f.schema["columns"]})
    return {"note": case["note"], "rows": f.rows, "chunk_rows": f.chunk_rows, "chunks": f.chunks,
            "index_column": f.index_name, "coders": coders, "columns": report}


def main() -> None:
    out = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "spec" / "conformance"
    out.mkdir(parents=True, exist_ok=True)
    manifest = []
    for case in CASES:
        target = out / f"{case['name']}.ccf"
        data = ccftable.dumps(case["schema"], case["columns"], chunk_rows=case["chunk_rows"], metadata=case["metadata"])
        sidecar = describe(case, data)
        if target.exists():
            print(f"{case['name']}: exists, kept")
            data = target.read_bytes()
        else:
            target.write_bytes(data)
            (out / f"{case['name']}.json").write_text(json.dumps(sidecar, indent=1) + "\n")
        manifest.append({"name": case["name"], "bytes": len(data), "coders": sidecar["coders"]})
        print(f"{case['name']:18} {len(data):7} bytes  {sidecar['rows']} rows  {sidecar['chunks']} chunks  {sidecar['coders']}")
    (out / "manifest.json").write_text(json.dumps(manifest, indent=1) + "\n")


if __name__ == "__main__":
    main()
