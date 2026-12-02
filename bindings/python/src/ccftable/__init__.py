"""ccftable: a compact, exact, columnar file format for numeric tables."""

from ._file import File, normalize, open_file as open, vocabulary, write
from ._native import ArgumentError, CcfError, DataError, FormatError, SchemaError

__all__ = ["File", "open", "write", "normalize", "vocabulary", "CcfError", "FormatError", "SchemaError", "DataError",
           "ArgumentError"]
