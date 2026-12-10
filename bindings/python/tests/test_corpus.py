"""Gates 1 and 2 of docs/design.md through the Python binding.

Gate 1: every frozen file in spec/conformance decodes to the digests its sidecar states, and every frozen container
reads as its sidecar states.
Gate 2: every case of tools/corpus/cases.py, encoded now, decodes to the same digests (the bytes may differ between
releases; the values may not).
"""

from __future__ import annotations

import hashlib
import json
import sys
from pathlib import Path

import numpy as np
import pytest

ROOT = Path(__file__).resolve().parents[3]
CORPUS = ROOT / "spec" / "conformance"
sys.path.insert(0, str(ROOT / "tools" / "corpus"))

import ccftable  # noqa: E402
from cases import CASES  # noqa: E402


def digest(array) -> str:
    return hashlib.sha256(np.ascontiguousarray(array).tobytes()).hexdigest()


def check(data: bytes, sidecar: dict) -> None:
    f = ccftable.File(data)
    assert (f.rows, f.chunk_rows, f.chunks) == (
        sidecar["rows"],
        sidecar["chunk_rows"],
        sidecar["chunks"],
    )
    assert f.index_name == sidecar["index_column"]
    f.verify()
    stored, values = f.read(stored=True), f.read()
    assert [c["name"] for c in f.columns] == [c["name"] for c in sidecar["columns"]]
    for column in sidecar["columns"]:
        name = column["name"]
        s = stored[name].astype("<i8")
        assert digest(s) == column["stored_sha256"], name
        v = s if column["value_type"] == "i8" else values[name].astype("<f8")
        assert digest(v) == column["value_sha256"], name


@pytest.mark.parametrize("name", [p.stem for p in sorted(CORPUS.glob("*.ccf"))])
def test_frozen_file_decodes(name):
    check(
        (CORPUS / f"{name}.ccf").read_bytes(),
        json.loads((CORPUS / f"{name}.json").read_text()),
    )


@pytest.mark.parametrize("case", CASES, ids=[c["name"] for c in CASES])
def test_case_round_trips(case):
    sidecar = json.loads((CORPUS / f"{case['name']}.json").read_text())
    check(
        ccftable.dumps(
            case["schema"],
            case["columns"],
            chunk_rows=case["chunk_rows"],
            metadata=case["metadata"],
        ),
        sidecar,
    )


@pytest.mark.parametrize("name", [p.stem for p in sorted((CORPUS / "container").glob("*.ccfc"))])
def test_frozen_container_reads_as_its_sidecar_states(name):
    side = json.loads((CORPUS / "container" / f"{name}.json").read_text())
    with ccftable.Container((CORPUS / "container" / f"{name}.ccfc").read_bytes()) as container:
        assert container.slots == side["slot_count"]
        for k in range(container.slots):
            want = side["slots"].get(str(k), {"state": "empty"})
            assert container.state(k) == want["state"]
            if want["state"] == "filled":
                assert bytes(container.segment(k)) == (CORPUS / f"{want['file']}.ccf").read_bytes()
        if side["verify"] == "ok":
            assert container.verify()._asdict() == side["report"]
        else:
            with pytest.raises(ccftable.FormatError):
                container.verify()


def test_vocabulary_reference_is_fresh():
    import subprocess

    done = subprocess.run(
        [sys.executable, str(ROOT / "tools" / "gen_vocabulary.py"), "--check"],
        capture_output=True,
        text=True,
    )
    assert done.returncode == 0, done.stderr
