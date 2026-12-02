"""Independent CCF layout-1 reader, written from spec/format.md and spec/declaration.md only."""
import struct
import zlib
import hashlib

import numpy as np
import zstandard as zstd

np.seterr(all="ignore")

MASK = (1 << 64) - 1
ZSTD_MAGIC = 0xFD2FB528


class CcfError(Exception):
    cls = "?"

    def __str__(self):
        return f"[{self.cls}] {self.args[0]}"


class FormatError(CcfError):
    cls = "format"


class SchemaError(CcfError):
    cls = "schema"


class Unsupported(CcfError):
    cls = "unsupported"


# --------------------------------------------------------------------------- zstd
def zstd_frame(data, what, max_size, require_checksum=False, size_check=None):
    """Validate a single standard zstd frame that declares its content size; return decompressed bytes.
    size_check(content_size) -> raise before decompression if the size is not allowed."""
    if len(data) < 4:
        raise FormatError(f"{what}: too short for a zstd frame")
    magic = struct.unpack_from("<I", data)[0]
    if 0x184D2A50 <= magic <= 0x184D2A5F:
        raise FormatError(f"{what}: skippable zstd frame")
    if magic != ZSTD_MAGIC:
        raise FormatError(f"{what}: not a zstd frame (magic {magic:#x})")
    try:
        fp = zstd.get_frame_parameters(data)
    except zstd.ZstdError as e:
        raise FormatError(f"{what}: bad zstd frame header: {e}")
    size = fp.content_size
    if size == MASK or size < 0:
        raise FormatError(f"{what}: zstd frame does not declare its content size")
    if size > max_size:
        raise FormatError(f"{what}: declared content size {size} over the limit {max_size}")
    if fp.dict_id:
        raise FormatError(f"{what}: zstd frame uses dictionary {fp.dict_id}")
    if require_checksum and not fp.has_checksum:
        raise FormatError(f"{what}: zstd frame carries no content checksum")
    if size_check:
        size_check(size)
    d = zstd.ZstdDecompressor().decompressobj()
    try:
        out = d.decompress(data)
    except zstd.ZstdError as e:
        msg = str(e)
        if "checksum" in msg:
            raise FormatError(f"{what}: content checksum mismatch")
        raise FormatError(f"{what}: zstd error: {msg}")
    if not d.eof:
        raise FormatError(f"{what}: truncated zstd frame")
    if d.unused_data:
        raise FormatError(f"{what}: {len(d.unused_data)} bytes after the zstd frame")
    if len(out) != size:
        raise FormatError(f"{what}: decompressed {len(out)} bytes, frame declares {size}")
    return out


# --------------------------------------------------------------------------- cursor
class Cur:
    def __init__(self, b, what):
        self.b, self.i, self.what = b, 0, what

    def take(self, n):
        if self.i + n > len(self.b):
            raise FormatError(f"{self.what}: ends early (need {n} bytes at {self.i} of {len(self.b)})")
        v = self.b[self.i : self.i + n]
        self.i += n
        return v

    def u8(self):
        return self.take(1)[0]

    def i8(self):
        return struct.unpack("<b", self.take(1))[0]

    def i64(self):
        return struct.unpack("<q", self.take(8))[0]

    def text(self):
        n = self.u8()
        raw = self.take(n)
        try:
            return raw.decode("utf-8")
        except UnicodeDecodeError:
            raise FormatError(f"{self.what}: text is not UTF-8")

    def done(self):
        if self.i != len(self.b):
            raise FormatError(f"{self.what}: {len(self.b) - self.i} bytes left over")


# --------------------------------------------------------------------------- vocabulary
# spec: name -> (type, required, default, check)   type 0 int, 1 text
def _in(*vals):
    return lambda v: v in vals


def _rng(a, b):
    return lambda v: a <= v <= b


VALUE = {
    "int": {
        "bytes": (0, True, None, _in(1, 2, 4, 8)),
        "signed": (0, False, 0, _in(0, 1)),
        "grid": (0, False, 0, lambda v: 0 <= v <= 12 or v == 255),
    },
    "bits": {},
    "instant": {"unit": (1, True, None, _in("s", "ms", "us", "ns"))},
    "ordinal": {},
}
PREDICT = {
    "none": {},
    "anchor": {
        "of": (1, True, None, lambda v: True),
        "kind": (1, False, "value", _in("value", "max", "min")),
        "other": (1, False, None, lambda v: True),  # required for max/min, forbidden for value
        "lag": (0, False, 1, _in(0, 1)),
        "sign": (0, False, 1, _in(-1, 1)),
        "bias": (0, False, 0, lambda v: True),
        "scale": (0, False, 1, lambda v: v >= 1),
    },
    "book": {
        "of": (1, True, None, lambda v: True),
        "recent": (0, False, 1, _in(1, 2, 4, 8)),
        "bias": (0, False, 0, lambda v: True),
    },
}
_TANS = {
    "mantissa": (0, True, None, _rng(0, 8)),
    "state_bits": (0, False, 10, _rng(1, 12)),
    "zigzag": (0, False, 0, _in(0, 1)),
}
CODE = {
    "planes": {"zigzag": (0, False, 0, _in(0, 1))},
    "tans.size-class": _TANS,
    "tans.rank": _TANS,
    "tans.direct": {
        "group": (0, True, None, _rng(1, 8)),
        "state_bits": (0, False, 10, _rng(1, 12)),
    },
}
FEATURE = {
    "value": {"radix": (0, True, None, _rng(2, 4096))},
    "same": {},
    "class": {
        "radix": (0, True, None, _rng(2, 4096)),
        "divisor": (0, False, 1, _rng(1, 64)),
    },
}


class Word:
    def __init__(self, name, params):
        self.name, self.p = name, params

    def get(self, k, default=None):
        return self.p.get(k, default)


def parse_word(cur, table, slot, col, pre=None):
    if pre is None:
        name = cur.text()
        n = cur.u8()
    else:
        name, n = pre
    if name not in table:
        raise FormatError(f"column {col!r}: unknown {slot} word {name!r}")
    spec = table[name]
    params, prev = {}, None
    for _ in range(n):
        pname = cur.text()
        t = cur.u8()
        if t == 0:
            val = cur.i64()
        elif t == 1:
            l = cur.u8()
            if l < 1:
                raise FormatError(f"column {col!r}: {slot} {name}: empty text parameter {pname!r}")
            raw = cur.take(l)
            try:
                val = raw.decode("utf-8")
            except UnicodeDecodeError:
                raise FormatError(f"column {col!r}: parameter text not UTF-8")
        else:
            raise FormatError(f"column {col!r}: {slot} {name}: parameter {pname!r} has unknown type {t}")
        pb = pname.encode()
        if prev is not None and pb <= prev:
            raise FormatError(
                f"column {col!r}: {slot} {name}: parameters not in ascending order / duplicate ({pname!r}) (non-canonical)"
            )
        prev = pb
        if pname not in spec:
            raise FormatError(f"column {col!r}: {slot} {name}: unknown parameter {pname!r}")
        ptype, req, default, check = spec[pname]
        if ptype != t:
            raise FormatError(f"column {col!r}: {slot} {name}: parameter {pname!r} has type {t}, expected {ptype}")
        if not req and default is not None and val == default:
            raise FormatError(
                f"column {col!r}: {slot} {name}: parameter {pname!r} states its default {default!r} (non-canonical)"
            )
        if not check(val):
            raise FormatError(f"column {col!r}: {slot} {name}: parameter {pname!r} value {val!r} out of range")
        params[pname] = val
    for pname, (ptype, req, default, check) in spec.items():
        if pname not in params:
            if req:
                raise SchemaError(f"column {col!r}: {slot} {name}: required parameter {pname!r} missing")
            if default is not None:
                params[pname] = default
    return Word(name, params)


class Feature:
    def __init__(self, w, source, offset, lag):
        self.w, self.source, self.offset, self.lag = w, source, offset, lag

    @property
    def radix(self):
        # `same()` has no parameters; its radix is not stated. ASSUMED 2.
        return self.w.get("radix", 2)


class Column:
    pass


class Declaration:
    pass


def parse_declaration(buf, header_cols):
    cur = Cur(buf, "declaration")
    ncol = cur.u8()
    if ncol < 1:
        raise SchemaError("declaration: column_count 0")
    if ncol != header_cols:
        raise FormatError(f"declaration column_count {ncol} differs from header {header_cols}")
    index = cur.u8()
    cols = []
    for ci in range(ncol):
        c = Column()
        c.i = ci
        c.name = cur.text()
        if not c.name:
            raise FormatError(f"column {ci}: empty name")
        c.value = parse_word(cur, VALUE, "value", c.name)
        c.predict = parse_word(cur, PREDICT, "predict", c.name)
        c.code = parse_word(cur, CODE, "code", c.name)
        fc = cur.u8()
        if fc > 8:
            raise FormatError(f"column {c.name!r}: {fc} features, limit 8")
        c.features = []
        for _ in range(fc):
            fname = cur.text()
            source = cur.text()
            offset = cur.u8()
            lag = cur.i8()
            pc = cur.u8()
            w = parse_word(cur, FEATURE, "feature", c.name, pre=(fname, pc))
            c.features.append(Feature(w, source, offset, lag))
        cols.append(c)
    cur.done()
    d = Declaration()
    d.cols, d.index = cols, index
    d.by_name = {}
    for c in cols:
        if c.name in d.by_name:
            raise SchemaError(f"column name {c.name!r} is not unique")
        d.by_name[c.name] = c
    check_rules(d)
    return d


def check_rules(d):
    cols, by = d.cols, d.by_name
    ncol = len(cols)
    if d.index != 255 and d.index >= ncol:
        raise SchemaError(f"index_column {d.index} is not a column (count {ncol})")
    for c in cols:
        v, p, k = c.value, c.predict, c.code
        n = c.name
        if v.name == "int" and v.p["bytes"] == 8 and not v.p["signed"]:
            raise SchemaError(f"column {n!r}: int with 8 bytes must be signed")
        # rule 1/2
        if p.name == "anchor":
            kind = p.p["kind"]
            for key in ("of", "other"):
                if key in p.p and p.p[key] not in by:
                    raise SchemaError(f"column {n!r}: anchor {key} {p.p[key]!r} names no column")
            if kind == "value" and "other" in p.p:
                raise SchemaError(f"column {n!r}: anchor kind value forbids other")
            if kind in ("max", "min") and "other" not in p.p:
                raise SchemaError(f"column {n!r}: anchor kind {kind} requires other")
            of = p.p["of"]
            if by[of].i >= c.i and not (of == n and kind == "value" and p.p["lag"] == 1):
                raise SchemaError(f"column {n!r}: anchor of {of!r} is not declared before it")
            if "other" in p.p and by[p.p["other"]].i >= c.i:
                raise SchemaError(f"column {n!r}: anchor other {p.p['other']!r} is not declared before it")
            if p.p["lag"] == 0 and (p.p["bias"] != 0 or p.p["scale"] != 1):
                raise SchemaError(f"column {n!r}: lag 0 requires bias 0 and scale 1")
        if p.name == "book":
            if p.p["of"] not in by:
                raise SchemaError(f"column {n!r}: book of {p.p['of']!r} names no column")
            if by[p.p["of"]].i >= c.i:
                raise SchemaError(f"column {n!r}: book of {p.p['of']!r} is not declared before it")
            if k.name not in ("tans.size-class", "tans.rank"):
                raise SchemaError(f"column {n!r}: book requires tans.size-class or tans.rank")
        # features
        prod = 1
        group = k.p.get("group", 1)  # ASSUMED: group is 1 for non-direct words
        for f in c.features:
            if f.source:
                if f.source not in by:
                    raise SchemaError(f"column {n!r}: feature source {f.source!r} names no column")
                if by[f.source].i > c.i:
                    raise SchemaError(f"column {n!r}: feature source {f.source!r} declared later")
            if f.w.name == "same" and (f.source == "" or f.source == n):
                raise SchemaError(f"column {n!r}: same() used on the column itself")
            if not -2 <= f.lag <= 2:
                raise FormatError(f"column {n!r}: feature lag {f.lag} outside -2..2")
            if f.offset > 8:
                raise FormatError(f"column {n!r}: feature offset {f.offset} above 8")
            own = f.source in ("", n)
            if own and k.name.startswith("tans.") and f.lag not in (1, 2):
                raise SchemaError(f"column {n!r}: carried feature has lag {f.lag}, must be 1 or 2 (D4)")
            if (not own) and f.w.name == "value" and f.w.get("radix") > 256:
                raise SchemaError(f"column {n!r}: external value feature radix {f.w.get('radix')} above 256 (D5)")
            prod *= f.radix
            if prod > 65536:
                raise SchemaError(f"column {n!r}: feature radices multiply to {prod} > 65536 (D3)")
        if prod > 65536:
            raise SchemaError(f"column {n!r}: feature radices multiply to {prod} > 65536")
        if k.name == "planes" and c.features:
            raise SchemaError(f"column {n!r}: planes has no features")
        if d.index != 255 and c.i == d.index and v.name not in ("instant", "ordinal"):
            raise SchemaError(f"index column {n!r} must be instant or ordinal")
        if v.name == "bits":
            if k.name != "planes":
                raise SchemaError(f"column {n!r}: bits requires planes")
            if p.name == "anchor" and p.p["scale"] != 1:
                raise SchemaError(f"column {n!r}: bits anchor must have scale 1")
            if d.index == c.i:
                raise SchemaError(f"column {n!r}: bits cannot be the index column")
        if v.name == "int" and v.p["grid"] == 255 and k.name != "planes":
            raise SchemaError(f"column {n!r}: grid 255 requires planes")
        if k.name == "tans.size-class" and k.p["mantissa"] > 3:
            raise SchemaError(f"column {n!r}: tans.size-class mantissa {k.p['mantissa']} gives an alphabet over 1,024 (D2)")
        if k.name == "tans.rank" and k.p["mantissa"] > 3:
            raise SchemaError(f"column {n!r}: tans.rank mantissa {k.p['mantissa']} gives an alphabet over 1,024 (D2)")
        if k.name == "tans.direct":
            if p.name != "none":
                raise SchemaError(f"column {n!r}: tans.direct requires predict none")
            if d.index == c.i:
                raise SchemaError(f"column {n!r}: tans.direct cannot be the index column")


# --------------------------------------------------------------------------- file
HDR = struct.Struct("<4sHHQIIIIQII")  # 48 bytes
assert HDR.size == 48


class Ccf:
    def __init__(self, data):
        self.data = data = bytes(data)
        if len(data) < 48:
            raise FormatError(f"file of {len(data)} bytes is shorter than the 48-byte header")
        (magic, ver, req, rows, chunk_rows, chunk_count, ncol, sec_len, pay_len, crc, rsv) = HDR.unpack_from(data)
        if magic != b"CCF\x00":
            raise FormatError(f"bad magic {magic!r}")
        if ver != 1:
            raise FormatError(f"unsupported version {ver}")
        if req:
            bit = (req & -req).bit_length() - 1
            raise FormatError(f"required bit {bit} is set and not understood")
        if rsv != 0:
            raise FormatError(f"reserved header field is {rsv}, must be zero")
        if chunk_rows == 0 or chunk_rows > 1 << 24:
            raise FormatError(f"chunk_rows {chunk_rows} out of range")
        if ncol == 0 or ncol > 255:
            raise FormatError(f"column_count {ncol} out of range")
        if chunk_count != -(-rows // chunk_rows):
            raise FormatError(f"chunk_count {chunk_count} != ceil({rows}/{chunk_rows})")
        if sec_len > 1 << 26:
            raise FormatError(f"section_length {sec_len} above 2^26")
        self.rows, self.chunk_rows, self.chunk_count, self.ncol = rows, chunk_rows, chunk_count, ncol
        self.section_length, self.payload_length = sec_len, pay_len
        idx_len = chunk_count * (16 + 12 * ncol)
        want = 48 + sec_len + idx_len + pay_len
        if len(data) != want:
            raise FormatError(f"file length {len(data)} != 48 + {sec_len} + {idx_len} + {pay_len} = {want}")
        z = bytearray(data[: 48 + sec_len + idx_len])
        z[40:44] = b"\0\0\0\0"
        if zlib.crc32(bytes(z)) & 0xFFFFFFFF != crc:
            raise FormatError("metadata_crc mismatch")
        # section
        sec = data[48 : 48 + sec_len]
        cur = Cur(sec, "section")
        blobs = []
        for nm in ("declaration", "model", "metadata"):
            ln = struct.unpack("<I", cur.take(4))[0]
            if ln > len(sec) - cur.i:
                raise FormatError(f"section: {nm} blob length {ln} overruns the section")
            blobs.append(cur.take(ln))
        if cur.i != sec_len:  # ASSUMED: the 4-byte prefixes count in section_length
            raise FormatError(f"section: blobs cover {cur.i} of {sec_len} bytes")
        decl_raw = zstd_frame(blobs[0], "declaration frame", 65536)
        self.decl = parse_declaration(decl_raw, ncol)
        d = self.decl
        group = max([c.code.p.get("group", 1) for c in d.cols])
        if chunk_rows % group:
            raise SchemaError(f"chunk_rows {chunk_rows} is not a multiple of group {group}")
        tans = [c for c in d.cols if c.code.name.startswith("tans.")]
        if tans:
            if not blobs[1]:
                raise FormatError("model blob is empty but a column is coded by tans")
            self.model = zstd_frame(blobs[1], "model frame", 4 << 20)
            self.tmodel = parse_model(d, self.model)
        else:
            if blobs[1]:
                raise FormatError("model blob is not empty but no column is coded by tans")
            self.model = b""
            self.tmodel = None
        self.metadata = parse_metadata(blobs[2])
        # index
        ioff = 48 + sec_len
        self.bounds = [struct.unpack_from("<qq", data, ioff + 16 * k) for k in range(chunk_count)]
        foff = ioff + 16 * chunk_count
        self.frames = []  # [col][chunk] -> (off, len)
        for ci in range(ncol):
            row = []
            for k in range(chunk_count):
                o, l = struct.unpack_from("<QI", data, foff + 12 * (ci * chunk_count + k))
                if o + l > pay_len:
                    raise FormatError(f"frame (column {ci}, chunk {k}) offset {o} + length {l} exceeds payload {pay_len}")
                row.append((o, l))
            self.frames.append(row)
        self.payload_off = ioff + idx_len
        prev_last = None
        for k, (f, l) in enumerate(self.bounds):
            if d.index == 255 and (f or l):
                raise FormatError(f"chunk {k}: bounds non-zero but there is no index column")
            if f > l:
                raise FormatError(f"chunk {k}: bounds first {f} > last {l}")
            if prev_last is not None and f < prev_last:
                raise FormatError(f"chunk {k}: first {f} below previous last {prev_last}")
            prev_last = l

    # -- geometry
    def chunk_n(self, k):
        if k < self.chunk_count - 1:
            return self.chunk_rows
        return self.rows - self.chunk_rows * (self.chunk_count - 1)

    # -- one frame
    def decode_frame(self, col, k, deps):
        """deps: name -> stored int64 array of this chunk for earlier columns. Returns (stored int64, grid)."""
        c = col
        n = self.chunk_n(k)
        o, l = self.frames[c.i][k]
        raw = self.data[self.payload_off + o : self.payload_off + o + l]
        istans = c.code.name.startswith("tans.")
        what = f"column {c.name!r} chunk {k}"

        def size_ok(sz):
            if sz < 4:
                raise FormatError(f"{what}: frame content size {sz} below the 4-byte head")
            if istans:
                g = c.code.p.get("group", 1)
                steps = -(-n // g)
                if sz > 72 + 8 * steps:
                    raise FormatError(f"{what}: frame content size {sz} exceeds {72 + 8 * steps} allowed for {steps} steps (F2)")
                return
            lim = max(12 + 8 * n, 20)  # form not yet known before decompression: bound by the code word
            if sz > lim:
                raise FormatError(f"{what}: frame content size {sz} exceeds {lim} allowed for {n} rows")

        body = zstd_frame(raw, what, 1 << 40, require_checksum=True, size_check=size_ok)
        grid, width, form, rsv = body[0], body[1], body[2], body[3]
        if rsv:
            raise FormatError(f"{what}: frame head reserved byte is {rsv}")
        if form not in (0, 1, 2):
            raise FormatError(f"{what}: unknown frame form {form}")
        if istans != (form == 1):
            raise FormatError(f"{what}: frame form {form} does not agree with code word {c.code.name}")
        # grid rule
        v = c.value
        if v.name == "int":
            dg = v.p["grid"]
            if dg == 255:
                if grid > 12:
                    raise FormatError(f"{what}: frame grid {grid} above 12")
            elif grid != dg:
                raise FormatError(f"{what}: frame grid {grid} != declared {dg}")
        elif grid != 0:
            raise FormatError(f"{what}: frame grid {grid} must be 0 for {v.name}")
        if form == 1:
            if len(body) < 40:
                raise FormatError(f"{what}: tans frame body is {len(body)} bytes, below 40 (F1)")
            C = decode_tans(self, c, body, n, deps, what)
        elif form == 0:
            if not 1 <= width <= 8:
                raise FormatError(f"{what}: plane width {width} outside 1..8")
            if len(body) != 12 + width * n:
                raise FormatError(f"{what}: body is {len(body)} bytes, expected {12 + width * n}")
            base = struct.unpack_from("<q", body, 4)[0]
            M = np.zeros(n, dtype=np.uint64)
            for b in range(width):
                pl = np.frombuffer(body, dtype=np.uint8, count=n, offset=12 + b * n)
                M |= pl.astype(np.uint64) << np.uint64(8 * b)
            if c.code.p["zigzag"]:
                S = (M >> np.uint64(1)) ^ (np.uint64(0) - (M & np.uint64(1)))
            else:
                S = M
            C = self._predict(c, S, base, deps, n, what)
        else:
            if width != 0:
                raise FormatError(f"{what}: step frame with plane width {width}")
            if len(body) != 20:
                raise FormatError(f"{what}: step frame body is {len(body)} bytes, expected 20")
            if c.code.name != "planes":
                raise FormatError(f"{what}: step frame in a non-planes column")
            base, step = struct.unpack_from("<qq", body, 4)
            C = np.uint64(base & MASK) + np.uint64(step & MASK) * np.arange(n, dtype=np.uint64)
        C = C.view(np.int64) if C.dtype == np.uint64 else C
        if v.name == "int" and v.p["bytes"] < 8:
            bits = 8 * v.p["bytes"]
            lo, hi = (-(1 << (bits - 1)), (1 << (bits - 1)) - 1) if v.p["signed"] else (0, (1 << bits) - 1)
            if n and (C.min() < lo or C.max() > hi):
                raise FormatError(f"{what}: stored integer outside {bits}-bit {'signed' if v.p['signed'] else 'unsigned'}")
        return C, grid

    def _predict(self, c, S, base, deps, n, what):
        p = c.predict
        if p.name == "none":
            return S
        if p.name != "anchor":
            raise Unsupported(f"{what}: predict {p.name} not supported")
        kind, lag = p.p["kind"], p.p["lag"]
        mult = (p.p["sign"] * p.p["scale"]) & MASK
        bias = p.p["bias"] & MASK
        d = S * np.uint64(mult) + np.uint64(bias)
        if p.p["of"] == c.name:  # self anchor, kind value, lag 1
            return np.uint64(base & MASK) + np.cumsum(d, dtype=np.uint64)
        A = deps[p.p["of"]]
        if kind != "value":
            B = deps[p.p["other"]]
            A = np.maximum(A, B) if kind == "max" else np.minimum(A, B)  # signed int64 comparison
        if lag == 0:
            anc = A.view(np.uint64)
        else:
            anc = np.empty(n, dtype=np.uint64)
            if n:
                anc[0] = base & MASK
                anc[1:] = A[: n - 1].view(np.uint64)
        return anc + d

    # -- chunk
    def needed(self, names):
        d = self.decl
        need = set(names)
        for c in reversed(d.cols):
            if c.name in need:
                if c.predict.name in ("anchor", "book"):
                    need.add(c.predict.p["of"])
                    if "other" in c.predict.p:
                        need.add(c.predict.p["other"])
                for f in c.features:
                    need.add(f.source or c.name)
        return need

    def decode_chunk(self, k, names):
        """Decode `names` (and what they need) for chunk k; returns name -> (stored, grid)."""
        d = self.decl
        need = self.needed(names)
        out = {}
        for c in d.cols:
            if c.name in need:
                deps = {nm: out[nm][0] for nm in out}
                out[c.name] = self.decode_frame(c, k, deps)
                if c.i == d.index:
                    a = out[c.name][0]
                    if len(a) and (int(a[0]) != self.bounds[k][0] or int(a[-1]) != self.bounds[k][1]):
                        raise FormatError(f"chunk {k}: index bounds {self.bounds[k]} differ from decoded first/last")
                    if len(a) > 1 and (a[1:] < a[:-1]).any():
                        raise FormatError(f"chunk {k}: index column decreases")
        return out

    def values(self, c, stored, grids):
        """stored: concatenated int64; grids: per-chunk grid list aligned with chunk_n."""
        v = c.value
        if v.name == "bits":
            return stored.view(np.float64)
        if v.name in ("instant", "ordinal"):
            return stored
        parts, pos = [], 0
        for k, g in enumerate(grids):
            n = self.chunk_n(k)
            seg = stored[pos : pos + n]
            pos += n
            parts.append(seg.astype(np.float64) / np.float64(10.0**g))
        return np.concatenate(parts) if parts else np.empty(0, np.float64)

    # -- reads
    def _assemble(self, chunks, names, trim=None):
        d = self.decl
        res = {}
        for nm in names:
            c = d.by_name[nm]
            parts = [ch[nm][0] for _, ch in chunks]
            gr = [ch[nm][1] for _, ch in chunks]
            res[nm] = (parts, gr)
        return res

    def read(self, names=None):
        d = self.decl
        names = list(names) if names is not None else [c.name for c in d.cols]
        for nm in names:
            if nm not in d.by_name:
                raise SchemaError(f"no column {nm!r}")
        chunks = [(k, self.decode_chunk(k, names)) for k in range(self.chunk_count)]
        out = {}
        for nm in names:
            c = d.by_name[nm]
            parts = [ch[nm][0] for _, ch in chunks]
            grids = [ch[nm][1] for _, ch in chunks]
            st = np.concatenate(parts) if parts else np.empty(0, np.int64)
            out[nm] = (st, self.values(c, st, grids))
        return out

    def read_range(self, start, stop, names=None):
        d = self.decl
        if d.index == 255:
            raise SchemaError("range read of a file with no index column")
        names = list(names) if names is not None else [c.name for c in d.cols]
        ic = d.cols[d.index]
        sel = [k for k, (f, l) in enumerate(self.bounds) if f < stop and l >= start]
        if start >= stop or not sel:
            return {nm: (np.empty(0, np.int64), np.empty(0, np.int64 if d.by_name[nm].value.name in ("instant", "ordinal") else np.float64)) for nm in names}
        k0, k1 = sel[0], sel[-1]
        # decode the index column of the first and last selected chunk to find the exact rows
        i0 = self.decode_chunk(k0, [ic.name])[ic.name][0]
        lo = int(np.searchsorted(i0, start, side="left"))
        if k1 == k0:
            hi = int(np.searchsorted(i0, stop, side="left"))
        else:
            i1 = self.decode_chunk(k1, [ic.name])[ic.name][0]
            hi = int(np.searchsorted(i1, stop, side="left"))
        out_parts = {nm: ([], []) for nm in names}
        for k in sel:
            ch = self.decode_chunk(k, names)
            n = self.chunk_n(k)
            a = lo if k == k0 else 0
            b = hi if k == k1 else n
            if k0 == k1:
                a, b = lo, hi
            for nm in names:
                st, g = ch[nm]
                out_parts[nm][0].append(st[a:b])
                out_parts[nm][1].append(g)
        res = {}
        for nm in names:
            c = d.by_name[nm]
            st = np.concatenate(out_parts[nm][0])
            # values: all chunks' grids may differ; compute per piece
            vparts = []
            for seg, g in zip(*out_parts[nm]):
                v = c.value
                if v.name == "bits":
                    vparts.append(seg.view(np.float64))
                elif v.name == "int":
                    vparts.append(seg.astype(np.float64) / np.float64(10.0**g))
                else:
                    vparts.append(seg)
            res[nm] = (st, np.concatenate(vparts))
        return res


def parse_metadata(b):
    cur = Cur(b, "metadata")
    count = struct.unpack("<I", cur.take(4))[0]
    if count > 255:
        raise FormatError(f"metadata: {count} entries, limit 255")
    out, prev = [], None
    for _ in range(count):
        kl = cur.u8()
        if not 1 <= kl <= 64:
            raise FormatError(f"metadata: key length {kl} outside 1..64")
        key = cur.take(kl)
        if any(not (97 <= ch <= 122 or 48 <= ch <= 57 or ch in b"._-") for ch in key):
            raise FormatError(f"metadata: key {key!r} has a byte outside [a-z0-9._-]")
        if prev is not None and key <= prev:
            raise FormatError(f"metadata: key {key!r} not strictly ascending after {prev!r}")
        prev = key
        vl = struct.unpack("<I", cur.take(4))[0]
        if vl > 1 << 24:
            raise FormatError(f"metadata: value length {vl} above 2^24")
        out.append((key.decode(), cur.take(vl)))
    cur.done()
    return out


def open_file(path):
    with open(path, "rb") as f:
        return Ccf(f.read())


# =========================================================================== tans (tans.md)
SLOT_CELLS_LIMIT = 1 << 28
MAXNT = 57


def bit_length(x):
    return x.bit_length()


def wrap64(x):
    x &= MASK
    return x - (1 << 64) if x >> 63 else x


def unzigzag(m):
    return wrap64((m >> 1) ^ -(m & 1))


def token_set(m):
    """T(m): (alpha_T, base[], extra[])"""
    L = 1 << (m + 3)
    alpha = L + (61 - m) * (1 << m)
    base, extra = [], []
    for s in range(alpha):
        if s < L:
            base.append(s)
            extra.append(0)
        else:
            q = (s - L) >> m
            r = (s - L) & ((1 << m) - 1)
            bits = q + m + 4
            e = bits - 1 - m
            base.append((1 << (bits - 1)) | (r << e))
            extra.append(e)
    return alpha, base, extra


def symbol_of(x, m):
    L = 1 << (m + 3)
    if x < L:
        return x
    bits = bit_length(x)
    e = bits - 1 - m
    return L + (bits - (m + 4)) * (1 << m) + ((x >> e) & ((1 << m) - 1))


class TCol:
    """Per-column geometry of a modelled column (from the declaration and, for rank, the dictionary)."""

    def __init__(self, c):
        self.c = c
        k = c.code
        self.kind = k.name.split(".", 1)[1]  # size-class | rank | direct
        self.R = k.p["state_bits"]
        self.slots = 1 << self.R
        self.group = k.p.get("group", 1)
        self.mantissa = k.p.get("mantissa", 1)
        self.zigzag = bool(k.p.get("zigzag", 0))
        self.radices = [f.radix for f in c.features]
        self.shifts = []
        sh = 1
        for r in reversed(self.radices):
            self.shifts.append(sh)
            sh *= r
        self.shifts.reverse()
        self.contexts = sh
        if self.kind == "direct":
            self.alpha_T, self.Tbase, self.Textra = 1 << self.group, None, None
            self.alpha = 1 << self.group
            self.R_sym = 0
        else:
            self.alpha_T, self.Tbase, self.Textra = token_set(self.mantissa)
            self.R_sym = 0
            self.alpha = self.alpha_T
        self.D = None
        self.freq = None  # per context: dict s -> f, or None (unused)
        self.cells = {}  # lazy cell cache

    def set_dict(self, D):
        self.D = D
        nD = len(D)
        self.R_sym = symbol_of(nD - 1, self.mantissa) + 1
        self.alpha = self.R_sym + self.alpha_T
        if self.alpha > 1024:
            raise FormatError(f"column {self.c.name!r}: rank alphabet {self.alpha} above 1,024 (D2)")

    def extra(self, s):
        if self.kind == "direct":
            return 0
        if self.kind == "size-class":
            return self.Textra[s]
        return self.Textra[s] if s < self.R_sym else self.Textra[s - self.R_sym]

    def cell_table(self, ctx):
        t = self.cells.get(ctx)
        if t is not None:
            return t
        f = self.freq[ctx]
        slots, R = self.slots, self.R
        step = ((slots >> 1) + (slots >> 3) + 3) | 1
        mask = slots - 1
        spread = [0] * slots
        pos = 0
        for s in range(self.alpha):
            for _ in range(f.get(s, 0)):
                spread[pos] = s
                pos = (pos + step) & mask
        nxt = {s: v for s, v in f.items()}
        cell = []
        for i in range(slots):
            s = spread[i]
            k = nxt[s]
            nxt[s] = k + 1
            nb = R - (bit_length(k) - 1)
            base = (k << nb) - slots
            cell.append((s, nb, nb + self.extra(s), base))
        self.cells[ctx] = cell
        return cell


def read_varint(cur, what):
    v, shift = 0, 0
    for i in range(10):
        if cur.i >= len(cur.b):
            raise FormatError(f"{what}: varint truncated at the end of the model (M3)")
        b = cur.b[cur.i]
        cur.i += 1
        if i == 9 and b > 1:
            raise FormatError(f"{what}: varint of 10 bytes with value 2^64 or more (M3)")
        v |= (b & 0x7F) << shift
        shift += 7
        if not b & 0x80:
            return v
    raise FormatError(f"{what}: varint longer than 10 bytes (M3)")


def parse_model(d, blob):
    cols = [TCol(c) for c in d.cols if c.code.name.startswith("tans.")]
    cur = Cur(blob, "model")
    # dictionaries
    for t in cols:
        if t.kind != "rank":
            continue
        what = f"model dictionary of column {t.c.name!r}"
        nD = struct.unpack("<I", cur.take(4))[0]
        if not 1 <= nD <= 1024:
            raise FormatError(f"{what}: n_D {nD} outside 1..1024 (M1)")
        if nD > len(blob) - cur.i:
            raise FormatError(f"{what}: n_D {nD} varints cannot fit in the {len(blob) - cur.i} bytes left (M3)")
        prev, D = 0, []
        for _ in range(nD):
            prev = wrap64(prev + unzigzag(read_varint(cur, what)))
            D.append(prev & MASK)
        t.set_dict(D)
    total_cells = 0
    for t in cols:
        what = f"model table of column {t.c.name!r}"
        left = len(blob) - cur.i
        if t.contexts > left:
            raise FormatError(f"{what}: {t.contexts} contexts but only {left} model bytes left (M7)")
        total_cells += t.contexts * t.slots
        if total_cells > SLOT_CELLS_LIMIT:
            raise FormatError(f"{what}: model needs {total_cells} cells, limit 2^28 (M7)")
        t.freq = []
        for ctx in range(t.contexts):
            cw = f"{what} context {ctx}"
            P = read_varint(cur, cw)
            if P > t.alpha:
                raise FormatError(f"{cw}: P {P} above the alphabet {t.alpha} (M2)")
            if P == 0:
                t.freq.append(None)
                continue
            f, s, tot = {}, -1, 0
            for _ in range(P):
                gap = read_varint(cur, cw)
                fm1 = read_varint(cur, cw)
                s = s + gap + 1
                if s >= t.alpha:
                    raise FormatError(f"{cw}: symbol {s} not below the alphabet {t.alpha} (M2)")
                fr = fm1 + 1
                if fr > t.slots:
                    raise FormatError(f"{cw}: frequency {fr} of symbol {s} above slots {t.slots} (M5)")
                nb_max = t.R - (bit_length(fr) - 1)
                if nb_max + t.extra(s) > MAXNT:
                    raise FormatError(f"{cw}: symbol {s} needs {nb_max + t.extra(s)} bits per step, above {MAXNT} (M4)")
                f[s] = fr
                tot += fr
            if tot != t.slots:
                raise FormatError(f"{cw}: frequencies sum to {tot}, not slots {t.slots} (M5)")
            t.freq.append(f)
    if cur.i != len(blob):
        raise FormatError(f"model: {len(blob) - cur.i} bytes left over (M6)")
    return {t.c.name: t for t in cols}


class BitReader:
    def __init__(self, data):
        self.b, self.pos = data, 0

    def read(self, w):
        if w == 0:
            return 0
        i = self.pos >> 3
        chunk = self.b[i : i + ((self.pos & 7) + w + 7) // 8]
        chunk = chunk + b"\0" * (((self.pos & 7) + w + 7) // 8 - len(chunk))
        v = (int.from_bytes(chunk, "little") >> (self.pos & 7)) & ((1 << w) - 1)
        self.pos += w
        return v


def ig(t, S):
    if t.kind == "direct":
        return (S >> (t.group - 1)) & 1
    if t.kind == "size-class":
        return t.Tbase[S]
    return t.Tbase[S] if S < t.R_sym else t.Tbase[S - t.R_sym]


def digit(reading, v, radix, divisor):
    if reading == "value":
        return 0 if v < 0 else min(v, radix - 1)
    if reading == "class":
        mag = (-v) & MASK if v < 0 else v
        return min(bit_length(mag) // divisor, radix - 1)
    raise AssertionError(reading)


def decode_tans(ccf, c, body, n, deps, what, strict=True):
    t = ccf.tmodel[c.name]
    lane_len = struct.unpack_from("<3I", body, 4)
    lane_base = struct.unpack_from("<3q", body, 16)
    if sum(lane_len) != len(body) - 40:
        raise FormatError(f"{what}: lane lengths {lane_len} sum to {sum(lane_len)}, and the body needs exactly {len(body) - 40} (F3)")
    group = t.group
    steps = -(-n // group)
    book = c.predict.name == "book"
    lane_size = steps if book else -(-steps // 3)
    for l in range(3):
        if l * lane_size >= steps and (lane_len[l] != 0 or lane_base[l] != 0):
            raise FormatError(f"{what}: lane {l} has no step and a non-zero length or base (F3)")
    p = c.predict
    V = [0] * n  # stored integers of this column
    # external feature sources
    feats = []
    for f in c.features:
        own = f.source in ("", c.name)
        src = None if own else deps.get(f.source)
        if not own and src is None:
            raise FormatError(f"{what}: feature source {f.source!r} not decoded for this chunk (D9)")
        feats.append((f, own, src))
    anchor_of = anchor_other = None
    own_anchor = False
    if p.name == "anchor":
        if p.p["of"] == c.name:
            own_anchor = True
        else:
            anchor_of = deps.get(p.p["of"])
            anchor_other = deps.get(p.p["other"]) if "other" in p.p else None
            if anchor_of is None or ("other" in p.p and anchor_other is None):
                raise FormatError(f"{what}: anchor column not decoded for this chunk (D9)")
    if book:
        keys = deps.get(p.p["of"])
        if keys is None:
            raise FormatError(f"{what}: book key column not decoded for this chunk (D9)")
        N = p.p["recent"]
        bias = p.p["bias"]
        held_map = {}

    def ext_val(X, r):
        return int(X[r]) if 0 <= r < n else 0

    off = 40
    for l in range(3):
        lo, hi = l * lane_size, min((l + 1) * lane_size, steps)
        ln = lane_len[l]
        data = body[off : off + ln]
        off += ln
        if lo >= hi:
            continue
        br = BitReader(data)
        x = br.read(t.R)
        S1 = S2 = 0
        prev_val = lane_base[l]  # own anchor
        for j in range(lo, hi):
            ctx = 0
            for fi, (f, own, src) in enumerate(feats):
                if own:
                    sym = S1 if f.lag == 1 else S2
                    v = ig(t, sym)
                    dg = digit(f.w.name, v, f.radix, f.w.get("divisor", 1))
                else:
                    r = j * group + f.offset - f.lag
                    if f.w.name == "same":
                        dg = 1 if ext_val(src, r) == ext_val(src, r - 1) else 0
                    else:
                        dg = digit(f.w.name, ext_val(src, r), f.radix, f.w.get("divisor", 1))
                ctx += dg * t.shifts[fi]
            if t.freq[ctx] is None:
                raise FormatError(f"{what}: step {j} lands in unused context {ctx} (F6)")
            s, nb, nt, base = t.cell_table(ctx)[x]
            x = base + br.read(nb)
            xb = br.read(nt - nb)
            if br.pos > 8 * ln:
                raise FormatError(f"{what}: lane {l} reads {br.pos} bits, lane has {8 * ln} (F4)")
            S2, S1 = S1, s
            if t.kind == "direct":
                for i in range(group):
                    row = j * group + i
                    if row < n:
                        V[row] = (s >> i) & 1
                continue
            if t.kind == "size-class":
                m = t.Tbase[s] | xb
            elif s < t.R_sym:
                idx = (t.Tbase[s] | xb) & ((1 << (len(t.D) - 1).bit_length()) - 1)  # P - 1
                m = t.D[idx] if idx < len(t.D) else 0  # padded zero
            else:
                m = t.Tbase[s - t.R_sym] | xb
            if book:
                key = int(keys[j])
                held = held_map.get(key, [])
                newest = held[0] if held else 0
                if m < N and m < len(held):
                    hit, value = True, wrap64(held[m] + bias)
                else:
                    hit = False
                    e = (m - N + 1) & MASK
                    step = unzigzag(e) if t.zigzag else wrap64(e)
                    value = wrap64(newest + step + bias)
                held = list(held)
                if value in held:
                    held.remove(value)
                    held.insert(0, value)
                elif hit:
                    del held[m]
                    held.insert(0, value)
                elif len(held) < N:
                    held.insert(0, value)
                else:
                    held.pop()
                    held.insert(0, value)
                held_map[key] = held
                V[j] = value
                continue
            sg = unzigzag(m) if t.zigzag else wrap64(m)
            if p.name == "none":
                val = sg
            else:
                mult = p.p["scale"] * p.p["sign"]
                if own_anchor:
                    b = prev_val
                else:
                    rr = j - p.p["lag"]
                    if rr >= 0:
                        a = int(anchor_of[rr])
                        if p.p["kind"] == "max":
                            a = max(a, int(anchor_other[rr]))
                        elif p.p["kind"] == "min":
                            a = min(a, int(anchor_other[rr]))
                        b = a
                    else:
                        b = lane_base[0]
                val = wrap64(b + p.p["bias"] + sg * mult)
            V[j] = val
            prev_val = val
        if strict:
            if x != 0:
                raise FormatError(f"{what}: lane {l} ends in state {x}, not 0 (section 6)")
            if br.pos > 8 * ln - 64:
                raise FormatError(f"{what}: lane {l} consumed {br.pos} bits, above 8*{ln}-64 (section 6 slack)")
    return np.array(V, dtype=np.int64)
