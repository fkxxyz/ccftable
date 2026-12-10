"""python -m ccftable info | verify | export | pack (info and verify also take a container)"""

from __future__ import annotations

import argparse
import csv
import json
import sys

import numpy as np

from . import CcfError, infer, open as open_file, open_container, write


def _is_container(path: str) -> bool:
    with open(path, "rb") as f:
        return f.read(4) == b"CCFC"


def _info_container(path: str) -> None:
    with open_container(path) as c:
        filled = c.filled()
        print(f"{path}: container of {c.slots} slots, {len(filled)} filled, {c.nbytes} bytes")
        for k in filled:
            with c.open(k) as f:
                print(f"  slot {k}: {f.rows} rows in {f.chunks} chunks, {f.nbytes} bytes, index {f.index_name or 'none'}")


def _info(args) -> int:
    for path in args.files:
        if _is_container(path):
            _info_container(path)
            continue
        f = open_file(path)
        print(
            f"{path}: {f.rows} rows in {f.chunks} chunks of {f.chunk_rows}, {f.nbytes} bytes, format version {f.version}"
        )
        if args.schema:
            print(json.dumps(f.schema, indent=1))
            continue
        print(f"  index: {f.index_name or 'none'}")
        for c in f.columns:
            grid = (
                ""
                if c["grid"] == 0 and c["word"] != "int"
                else (", grid per chunk" if c["grid"] == 255 else f", grid {c['grid']}")
            )
            unit = f" ({c['unit']})" if c["unit"] else ""
            print(f"  {c['name']}: {c['word']}{unit}{grid}")
        for key, value in f.metadata.items():
            print(f"  metadata {key}: {len(value)} bytes")
    return 0


def _verify(args) -> int:
    failed = 0
    for path in args.files:
        try:
            if _is_container(path):
                with open_container(path) as c:
                    report = c.verify()
                print(
                    f"{path}: ok, {report.filled} segments, {report.dead} dead ({report.dead_bytes} bytes), "
                    f"{report.tail_bytes} bytes of unfinished append"
                )
            else:
                open_file(path).verify()
                print(f"{path}: ok")
        except (CcfError, OSError) as error:
            failed += 1
            print(f"{path}: {type(error).__name__}: {error}", file=sys.stderr)
    return 1 if failed else 0


def _export(args) -> int:
    f = open_file(args.file)
    names = args.columns.split(",") if args.columns else f.names
    table = f.read(names, args.start, args.stop, stored=args.stored)
    if args.output and args.output.endswith(".npz"):
        np.savez(args.output, **table)
        return 0
    out = open(args.output, "w", newline="") if args.output else sys.stdout
    try:
        writer = csv.writer(out)
        writer.writerow(names)
        columns = [table[n] for n in names]
        for lo in range(0, len(columns[0]) if columns else 0, 100_000):
            writer.writerows(zip(*(c[lo : lo + 100_000].tolist() for c in columns)))
    finally:
        if args.output:
            out.close()
    return 0


def _parse(strings: list[str]) -> np.ndarray:
    """The narrowest of int64, float64 and datetime64 that reads every string of a CSV column."""
    for dtype in ("i8", "f8"):
        try:
            return np.array(strings, dtype=dtype)
        except ValueError:
            pass
    return np.array(strings, dtype="datetime64")


def _pack(args) -> int:
    with open(args.input, newline="") as f:
        rows = csv.reader(f)
        names = next(rows)
        strings = list(zip(*rows)) if names else []
    table = {name: _parse(list(values)) for name, values in zip(names, strings)}
    if args.schema:
        with open(args.schema) as f:
            schema = json.load(f)
    else:
        schema = infer(table, index=args.index)
    size = write(args.output, schema, table, chunk_rows=args.chunk_rows)
    print(f"{args.output}: {len(next(iter(table.values())))} rows, {size} bytes")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        prog="ccftable", description="Inspect, check, export and create .ccf files."
    )
    sub = parser.add_subparsers(dest="command", required=True)
    p = sub.add_parser("info", help="what a file or a container holds (no row is decoded)")
    p.add_argument("files", nargs="+")
    p.add_argument("--schema", action="store_true", help="print the schema as JSON")
    p.set_defaults(run=_info)
    p = sub.add_parser(
        "verify",
        help="decode every frame and check every chunk (and, for a container, every slot and the walk); exit 1 when a file is bad",
    )
    p.add_argument("files", nargs="+")
    p.set_defaults(run=_verify)
    p = sub.add_parser(
        "export",
        help="values as CSV (stdout or -o file.csv) or as a numpy archive (-o file.npz)",
    )
    p.add_argument("file")
    p.add_argument("-c", "--columns", help="comma-separated column names")
    p.add_argument("--start", type=int, default=0)
    p.add_argument("--stop", type=int)
    p.add_argument(
        "--stored",
        action="store_true",
        help="the stored integers instead of the values",
    )
    p.add_argument("-o", "--output")
    p.set_defaults(run=_export)
    p = sub.add_parser(
        "pack",
        help="a CSV with a header row into a file, with a schema from --schema or inferred",
    )
    p.add_argument("input")
    p.add_argument("output")
    p.add_argument("--schema", help="a JSON schema file")
    p.add_argument("--index", help="the index column when inferring")
    p.add_argument("--chunk-rows", type=int, default=0)
    p.set_defaults(run=_pack)
    args = parser.parse_args(argv)
    try:
        return args.run(args)
    except (CcfError, OSError, KeyError, ValueError) as error:
        print(f"ccftable: {type(error).__name__}: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
