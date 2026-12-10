"""Seeds for the libFuzzer targets of core/fuzz, made from the conformance corpus.

    CCF_LIBRARY=/path/to/libccf.so python tools/fuzz_seeds.py OUTPUT_DIR

writes OUTPUT_DIR/open (the corpus files), OUTPUT_DIR/container (the corpus containers, and one holding the small files),
OUTPUT_DIR/schema (their schemas as JSON text), OUTPUT_DIR/encode (schema
length, schema, then the stored integers of every column) and OUTPUT_DIR/frames (the decompressed bodies of their frames):
the layouts the targets of core/fuzz read.
"""

from __future__ import annotations

import json
import os
import shutil
import struct
import sys
import tempfile
from pathlib import Path

import numpy as np
import zstandard

ROOT = Path(__file__).resolve().parents[1]
if not os.environ.get("CCF_TEST_INSTALLED"):
    sys.path.insert(0, str(ROOT / "bindings" / "python" / "src"))

import ccftable  # noqa: E402

ROWS = 48


def frames(out: Path, number: int, stem: str, data: bytes) -> None:
    """The decompressed body of every frame of a file, with the three selector bytes of `fuzz_frames` in front."""
    rows, chunk_rows, chunks, columns, section, payload = struct.unpack_from("<QIIIIQ", data, 8)
    if not chunks or number > 255:
        return
    start = 48 + section + chunks * 16
    base = 48 + section + chunks * (16 + 12 * columns)
    for column in range(columns):
        for chunk in range(min(chunks, 3)):
            offset, length = struct.unpack_from("<QI", data, start + (column * chunks + chunk) * 12)
            body = zstandard.ZstdDecompressor().decompress(data[base + offset:base + offset + length])
            (out / f"{stem}-{column}-{chunk}.bin").write_bytes(bytes([number, column, chunk]) + body)


def containers(out: Path, files: list[Path]) -> None:
    """The corpus containers, and a container of the files small enough for a fuzzer's input limit."""
    for path in sorted((ROOT / "spec" / "conformance" / "container").glob("*.ccfc")):
        shutil.copy(path, out / path.name)
    small = [p for p in files if p.stat().st_size < 4000][:8]
    with tempfile.TemporaryDirectory() as work:
        target = Path(work) / "small.ccfc"
        ccftable.create_container(target, len(small) + 2)
        for slot, path in enumerate(small):
            ccftable.put_segment(target, slot, path.read_bytes())
        shutil.copy(target, out / "small.ccfc")


def main(out: Path) -> None:
    for name in ("open", "container", "schema", "encode", "frames"):
        shutil.rmtree(out / name, ignore_errors=True)
        (out / name).mkdir(parents=True)
    files = sorted((ROOT / "spec" / "conformance").glob("*.ccf"))
    containers(out / "container", files)
    for number, path in enumerate(files):
        data = path.read_bytes()
        frames(out / "frames", number, path.stem, data)
        shutil.copy(path, out / "open" / path.name)
        f = ccftable.File(data)
        schema = json.dumps(f.schema, separators=(",", ":")).encode()
        (out / "schema" / f"{path.stem}.json").write_bytes(schema)
        if not f.rows or len(schema) > 0xFFFF:
            continue
        stored = f.read(stored=True, stop=ROWS)
        rows = min(ROWS, f.rows)
        body = bytes([0]) + b"".join(np.ascontiguousarray(stored[n][:rows]).astype("<i8").tobytes() for n in f.names)
        (out / "encode" / f"{path.stem}.bin").write_bytes(struct.pack("<H", len(schema)) + schema + body)


if __name__ == "__main__":
    main(Path(sys.argv[1]))
