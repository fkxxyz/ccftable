"""Writes spec/vocabulary.md from the vocabulary the library states (`ccf_vocabulary`).

    CCF_LIBRARY=/path/to/libccf.so python tools/gen_vocabulary.py [--check]

`--check` exits 1 when the committed file is not what the library says. The document is generated, never edited.
"""

from __future__ import annotations

import os
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
if not os.environ.get("CCF_TEST_INSTALLED"):
    sys.path.insert(0, str(ROOT / "bindings" / "python" / "src"))

import ccftable  # noqa: E402

TARGET = ROOT / "spec" / "vocabulary.md"
HEADING = {"value": "What the stored integers are", "predict": "What a row is a step from",
           "code": "How the steps become bytes", "feature": "What a modelled coder conditions on"}


def span(low: int, high: int) -> str:
    return str(low) if low == high else f"{low} to {high}"


def describe(param: dict) -> str:
    kind = param["type"]
    if kind == "flag":
        shape = "`true` or `false`"
    elif "choices" in param:
        shape = " or ".join(f"`{c}`" for c in param["choices"])
    elif "ranges" in param:
        shape = ", ".join(span(*r) for r in param["ranges"])
        if "alias" in param:
            shape += f"; `{param['alias']['name']}` for {param['alias']['value']}"
    elif kind == "column":
        shape = "a column" + (", possibly this one" if param.get("may_name_itself") else "")
    else:
        shape = kind
    tail = "required" if param["required"] else f"default `{str(param['default']).lower()}`" if "default" in param else "optional"
    return f"`{param['name']}` ({kind}): {shape}; {tail}"


def render(vocabulary: dict) -> str:
    out = ["# CCF vocabulary", "",
           "**Generated from the library's own table by `tools/gen_vocabulary.py`; do not edit.** The meaning of every word "
           "is in [declaration.md](declaration.md) and [tans.md](tans.md); this page lists what a declaration may say. "
           f"Layout {vocabulary['layout']}.", ""]
    for slot in vocabulary["slots"]:
        out += [f"## `{slot['slot']}`: {HEADING[slot['slot']]}", ""]
        for word in slot["words"]:
            default = " (the default)" if word.get("default_word") else ""
            out += [f"### `{word['name']}`{default}", "", word["summary"], ""]
            if word["params"]:
                out += [f"- {describe(p)}" for p in word["params"]] + [""]
            if word["rules"]:
                out += ["Rules:", ""] + [f"- {('rule ' + r['rule'] + ': ') if 'rule' in r else ''}{r['text']}" for r in word["rules"]] + [""]
        if slot["slot"] == "feature":
            out += ["### Fields of every feature", "", "Beside its word's parameters, a feature states:", ""]
            for f in vocabulary["feature_fields"]:
                if f["type"] == "column":
                    out.append(f"- `{f['name']}` (column): a column that is this one or an earlier one; default the column itself")
                else:
                    out.append(f"- `{f['name']}` (int): {span(*f['range'])}; default `{f['default']}`")
            out.append("")
    return "\n".join(out).rstrip() + "\n"


def main() -> None:
    text = render(ccftable.vocabulary())
    if "--check" in sys.argv:
        if not TARGET.exists() or TARGET.read_text() != text:
            sys.exit(f"{TARGET} is stale: run tools/gen_vocabulary.py")
        return
    TARGET.write_text(text)


if __name__ == "__main__":
    main()
