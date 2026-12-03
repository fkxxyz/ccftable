"""The words of the schema language as functions, generated from the library's own vocabulary at import.

    words.value.int(bytes=8, signed=True, grid=2)      ->  {"word": "int", "bytes": 8, "signed": True, "grid": 2}
    words.predict.anchor("close")                      ->  {"word": "anchor", "of": "close"}
    words.code.tans_size_class(mantissa=3, zigzag=True)
    words.feature.class_(radix=5, divisor=2)

A word's name is its slot's attribute (`.` becomes `_`, a Python keyword gets a trailing `_`). A function checks that the
parameters exist and the required ones are given; the ranges and the combinations are the library's to check when the
schema is used. Defaults are omitted, so the result is the canonical form."""

from __future__ import annotations

import keyword
from types import SimpleNamespace

from ._file import vocabulary


def _attribute(name: str) -> str:
    name = name.replace(".", "_").replace("-", "_")
    return name + "_" if keyword.iskeyword(name) else name


def _make(entry: dict, fields: list[dict]):
    params = {p["name"]: {"required": False, **p} for p in [*entry["params"], *fields]}
    required = [name for name, p in params.items() if p["required"]]

    def build(*args, **given):
        if len(args) > len(required):
            raise TypeError(
                f"{entry['name']} takes its required parameters {required} positionally, nothing more"
            )
        given = {**dict(zip(required, args)), **given}
        unknown = sorted(set(given) - set(params))
        if unknown:
            raise TypeError(
                f"{entry['name']} has no parameter {unknown[0]!r}; it has {sorted(params)}"
            )
        missing = [name for name in required if name not in given]
        if missing:
            raise TypeError(f"{entry['name']} needs {missing[0]!r}")
        return {
            "word": entry["name"],
            **{
                k: v
                for k, v in given.items()
                if "default" not in params[k] or v != params[k]["default"]
            },
        }

    build.__name__ = _attribute(entry["name"])
    lines = [entry["summary"], ""] + [
        f"{p['name']} ({p['type']}{', required' if p['required'] else ''})"
        for p in params.values()
    ]
    build.__doc__ = "\n".join(lines)
    return build


def _build() -> dict[str, SimpleNamespace]:
    slots = {}
    vocab = vocabulary()
    for slot in vocab["slots"]:
        fields = vocab["feature_fields"] if slot["slot"] == "feature" else []
        slots[slot["slot"]] = SimpleNamespace(
            **{_attribute(w["name"]): _make(w, fields) for w in slot["words"]}
        )
    return slots


_SLOTS = _build()
value, predict, code, feature = (
    _SLOTS["value"],
    _SLOTS["predict"],
    _SLOTS["code"],
    _SLOTS["feature"],
)


def column(
    name: str,
    value: dict,
    predict: dict | None = None,
    code: dict | None = None,
    features=(),
) -> dict:
    """A column of a schema; a slot left out takes its default (`predict` none, `code` planes)."""
    out = {"name": name, "value": value}
    if predict:
        out["predict"] = predict
    if code:
        out["code"] = code
    if features:
        out["features"] = list(features)
    return out


def schema(columns, index: str | None = None) -> dict:
    """A schema from columns, in the order they are decoded (a column may be anchored only on an earlier one)."""
    out = {"columns": list(columns)}
    if index is not None:
        out["index"] = index
    return out
