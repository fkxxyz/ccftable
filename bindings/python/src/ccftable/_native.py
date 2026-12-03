"""The C library through cffi (ABI mode): the header is the only description of it, and no Python ABI is touched."""

from __future__ import annotations

import os
import re
import sys
from pathlib import Path

import cffi

_HEADER = Path(__file__).with_name("ccf.h")


def _header_text() -> str:
    """The header beside this module (an installed package) or in the source tree's `core/include` (a checkout)."""
    if _HEADER.exists():
        return _HEADER.read_text()
    return (
        Path(__file__).resolve().parents[4] / "core" / "include" / "ccf.h"
    ).read_text()


def _cdef(text: str) -> str:
    """The declarations of the header without its preprocessor lines and its C++ guards."""
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    text = re.sub(r"^\s*#.*$", "", text, flags=re.M)
    text = re.sub(r'extern "C" \{', "", text)
    text = text.replace("CCF_API ", "")
    return text.replace("\n}\n", "\n")


def _library_path() -> str:
    explicit = os.environ.get("CCF_LIBRARY")
    if explicit:
        return explicit
    suffix = {"darwin": ".dylib", "win32": ".dll"}.get(sys.platform, ".so")
    prefix = "" if sys.platform == "win32" else "lib"
    return str(Path(__file__).with_name(f"{prefix}ccf{suffix}"))


ffi = cffi.FFI()
ffi.cdef(_cdef(_header_text()))
lib = ffi.dlopen(_library_path())

if lib.ccf_abi_version() != 1:
    raise ImportError(f"libccf has ABI {lib.ccf_abi_version()}, this package needs 1")


class CcfError(ValueError):
    """A refusal of the library; the subclass is the class of spec/format.md "Errors"."""


class FormatError(CcfError):
    pass


class SchemaError(CcfError):
    pass


class DataError(CcfError):
    pass


class ArgumentError(CcfError):
    pass


_CLASSES = {
    lib.CCF_FORMAT: FormatError,
    lib.CCF_SCHEMA: SchemaError,
    lib.CCF_DATA: DataError,
    lib.CCF_ARGUMENT: ArgumentError,
}


def check(status: int) -> int:
    """A non-negative status is a success; a negative one raises the error of its class with the library's message."""
    if status < 0:
        raise _CLASSES.get(status, CcfError)(ffi.string(lib.ccf_last_error()).decode())
    return status


def text(call, *args) -> str:
    """A text the library writes into the caller's buffer: ask for its length, then fetch it."""
    need = check(call(*args, ffi.NULL, 0))
    buffer = ffi.new("char[]", need + 1)
    check(call(*args, buffer, need + 1))
    return ffi.string(buffer).decode()
