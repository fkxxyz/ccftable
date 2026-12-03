"""ccftable: a compact, exact, columnar file format for numeric tables."""

from . import presets, words
from ._file import (
    File,
    Reading,
    Request,
    dumps,
    isa,
    normalize,
    open_file as open,
    read,
    read_many,
    vocabulary,
    write,
)
from ._native import ArgumentError, CcfError, DataError, FormatError, SchemaError
from .infer import infer

__all__ = [
    "File",
    "Reading",
    "Request",
    "open",
    "read",
    "read_many",
    "write",
    "dumps",
    "infer",
    "isa",
    "normalize",
    "vocabulary",
    "words",
    "presets",
    "CcfError",
    "FormatError",
    "SchemaError",
    "DataError",
    "ArgumentError",
]
