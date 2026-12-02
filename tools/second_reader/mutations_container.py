import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
CONF = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'spec', 'conformance')
import struct, zlib, copy, sys, os, glob
import numpy as np
import zstandard as zstd
import reader
from reader import *

OUT = CONF
rd = lambda n: open(f"{OUT}/{n}.ccf", "rb").read()

# ------------------------------------------------------------------ container surgery
def split(b):
    h = list(HDR.unpack_from(b))
    sec_len, pay_len, ncol, cc = h[7], h[8], h[6], h[5]
    sec = b[48:48 + sec_len]
    il = cc * (16 + 12 * ncol)
    idx = b[48 + sec_len:48 + sec_len + il]
    pay = b[48 + sec_len + il:]
    return h, sec, idx, pay

def blobs(sec):
    out, i = [], 0
    for _ in range(3):
        n = struct.unpack_from("<I", sec, i)[0]; out.append(sec[i + 4:i + 4 + n]); i += 4 + n
    return out

def unblobs(bl):
    return b"".join(struct.pack("<I", len(x)) + x for x in bl)

def build(h, sec, idx, pay, resign=True, fix_lengths=True):
    h = list(h)
    if fix_lengths:
        h[7], h[8] = len(sec), len(pay)
    h[9] = 0
    head = HDR.pack(*h)
    if resign:
        h[9] = zlib.crc32(head + sec + idx) & 0xFFFFFFFF
        head = HDR.pack(*h)
    return head + sec + idx + pay

def zc(data, checksum=True, size=True):
    return zstd.ZstdCompressor(write_checksum=checksum, write_content_size=size).compress(data)

def with_decl(b, newraw=None, fn=None):
    h, sec, idx, pay = split(b)
    bl = blobs(sec)
    raw = zstd.ZstdDecompressor().decompress(bl[0])
    if fn:
        d = parse_declaration(raw, h[6]); fn(d); raw = ser_decl(d)
    if newraw is not None:
        raw = newraw(raw)
    bl[0] = zc(raw, checksum=False)
    return build(h, unblobs(bl), idx, pay)

def with_meta(b, f):
    h, sec, idx, pay = split(b); bl = blobs(sec); bl[2] = f(bl[2]); return build(h, unblobs(bl), idx, pay)

def replace_frame(b, ci, k, frame):
    h, sec, idx, pay = split(b)
    cc = h[5]; pos = 16 * cc + 12 * (ci * cc + k)
    idx = bytearray(idx); idx[pos:pos + 12] = struct.pack("<QI", len(pay), len(frame))
    return build(h, sec, bytes(idx), pay + frame)

def get_frame(b, ci, k):
    h, sec, idx, pay = split(b); cc = h[5]; pos = 16 * cc + 12 * (ci * cc + k)
    o, l = struct.unpack_from("<QI", idx, pos); return pay[o:o + l]

def frame_body(b, ci, k):
    return bytearray(zstd.ZstdDecompressor().decompress(get_frame(b, ci, k)))

# ------------------------------------------------------------------ declaration serializer
def st(s):
    r = s.encode(); return bytes([len(r)]) + r

def ser_word(w, table, mode=""):
    spec = table[w.name]
    items = []
    for k, v in w.p.items():
        t, req, dflt, _ = spec[k]
        if "defaults" not in mode and not req and dflt is not None and v == dflt:
            continue
        items.append((k, v))
    items.sort(key=lambda kv: kv[0].encode(), reverse=("reorder" in mode))
    out = st(w.name) + bytes([len(items)])
    for k, v in items:
        t = spec[k][0]
        out += st(k) + bytes([t]) + (struct.pack("<q", v) if t == 0 else st(v))
    return out

def ser_decl(d, mode=""):
    out = bytes([len(d.cols), d.index])
    for c in d.cols:
        out += st(c.name) + ser_word(c.value, VALUE, mode) + ser_word(c.predict, PREDICT, mode) + ser_word(c.code, CODE, mode)
        out += bytes([len(c.features)])
        for f in c.features:
            out += st(f.w.name) + st(f.source) + bytes([f.offset]) + struct.pack("<b", f.lag)
            sp = FEATURE[f.w.name]; items = [(k, v) for k, v in f.w.p.items() if not (not sp[k][1] and sp[k][2] is not None and v == sp[k][2] and "defaults" not in mode)]
            out += bytes([len(items)])
            for k, v in sorted(items):
                out += st(k) + bytes([0]) + struct.pack("<q", v)
    return out

# ------------------------------------------------------------------ test harness
results = []
def T(name, data, expect_cls, note="", must_refuse=True):
    try:
        reader.Ccf(data)
        got = "ACCEPTED"; msg = ""
    except CcfError as e:
        got = e.cls; msg = str(e)
    except Exception as e:
        got = "CRASH"; msg = repr(e)
    ok = (got == expect_cls)
    results.append((ok, name, expect_cls, got, msg))
    print(("ok   " if ok else "DIFF ") + f"{name:55s} expect={expect_cls:7s} got={got:8s} {msg[:110]}")

def TF(name, data, expect_cls, ci=1, k=0):
    """Refusal expected at frame decode (column ci chunk k, with the earlier columns' deps)."""
    try:
        c = reader.Ccf(data); c.decode_chunk(k, [c.decl.cols[ci].name]); got, msg = "ACCEPTED", ""
    except CcfError as e:
        got, msg = e.cls, str(e)
    except Exception as e:
        got, msg = "CRASH", repr(e)
    ok = got == expect_cls
    results.append((ok, name, expect_cls, got, msg))
    print(("ok   " if ok else "DIFF ") + f"{name:55s} expect={expect_cls:7s} got={got:8s} {msg[:110]}")

def main():
    # sanity: serializer round-trips every declaration byte-exactly (canonical form)
    for f in sorted(glob.glob(OUT + "/*.ccf")):
        b = open(f, "rb").read(); h, sec, idx, pay = split(b)
        raw = zstd.ZstdDecompressor().decompress(blobs(sec)[0]); d = parse_declaration(raw, h[6])
        assert ser_decl(d) == raw, f
    print("declaration serializer round-trips all 15 corpus declarations")

    base = rd("anchors"); meta = rd("metadata"); tb = rd("tans-size-class"); td = rd("tans-direct"); tbook = rd("tans-book")
    h0, sec0, idx0, pay0 = split(base)

    # ---------------- header
    def hdr(**kw):
        h = list(h0)
        names = ["magic", "version", "required", "rows", "chunk_rows", "chunk_count", "ncol", "sec", "pay", "crc", "rsv"]
        for k, v in kw.items(): h[names.index(k)] = v
        return h
    T("magic flipped (resigned)", build(hdr(magic=b"CCG\0"), sec0, idx0, pay0, fix_lengths=False), "format")
    T("magic flipped (not resigned)", build(hdr(magic=b"CCG\0"), sec0, idx0, pay0, resign=False, fix_lengths=False), "format")
    T("version 2 (resigned)", build(hdr(version=2), sec0, idx0, pay0, fix_lengths=False), "format")
    T("version 2 (not resigned)", build(hdr(version=2), sec0, idx0, pay0, resign=False, fix_lengths=False), "format")
    T("version 0", build(hdr(version=0), sec0, idx0, pay0, fix_lengths=False), "format")
    T("required bit 0", build(hdr(required=1), sec0, idx0, pay0, fix_lengths=False), "format")
    T("required bit 15 (resigned)", build(hdr(required=0x8000), sec0, idx0, pay0, fix_lengths=False), "format")
    T("required bit 3 (not resigned)", build(hdr(required=8), sec0, idx0, pay0, resign=False, fix_lengths=False), "format")
    T("reserved nonzero (resigned)", build(hdr(rsv=1), sec0, idx0, pay0, fix_lengths=False), "format")
    T("reserved nonzero (not resigned)", build(hdr(rsv=1), sec0, idx0, pay0, resign=False, fix_lengths=False), "format")
    T("chunk_rows 0", build(hdr(chunk_rows=0), sec0, idx0, pay0, fix_lengths=False), "format")
    T("chunk_rows 2^24+1", build(hdr(chunk_rows=(1 << 24) + 1), sec0, idx0, pay0, fix_lengths=False), "format")
    T("column_count 0", build(hdr(ncol=0), sec0, idx0, pay0, fix_lengths=False), "format")
    T("column_count 256", build(hdr(ncol=256), sec0, idx0, pay0, fix_lengths=False), "format")
    T("chunk_count wrong", build(hdr(chunk_count=6), sec0, idx0, pay0, fix_lengths=False), "format")
    T("rows 0 but chunk_count>0", build(hdr(rows=0), sec0, idx0, pay0, fix_lengths=False), "format")
    T("section_length 2^26+1", build(hdr(sec=(1 << 26) + 1), sec0, idx0, pay0, fix_lengths=False), "format")
    T("huge payload_length (no alloc)", build(hdr(pay=1 << 62), sec0, idx0, pay0, fix_lengths=False), "format")
    T("header decl column_count differs (header ncol=11)", build(hdr(ncol=11), sec0, idx0, pay0, fix_lengths=False), "format")
    # lengths
    T("file longer by 1", base + b"\0", "format")
    T("file shorter by 1", base[:-1], "format")
    T("file shorter than header", base[:20], "format")
    T("empty file", b"", "format")
    T("section_length +1 only (resigned)", build(hdr(sec=h0[7] + 1), sec0, idx0, pay0, fix_lengths=False), "format")
    def shifted(delta):
        h = hdr(sec=h0[7] + delta, pay=h0[8] - delta); h[9] = 0
        body = HDR.pack(*h) + sec0 + idx0 + pay0
        end = 48 + h0[7] + delta + len(idx0)
        h[9] = zlib.crc32(body[:end]) & 0xFFFFFFFF
        return HDR.pack(*h) + sec0 + idx0 + pay0
    T("section_length +1, payload_length -1 (CRC valid over shifted range): blob sum", shifted(1), "format")
    T("section_length -1, payload_length +1 (CRC valid over shifted range)", shifted(-1), "format")
    # CRC bit flips: every byte of header (except the crc field), section, index flipped one bit, NOT resigned
    bad = 0; n = 0
    for i in range(0, 48 + len(sec0) + len(idx0)):
        b = bytearray(base); b[i] ^= 0x10; n += 1
        try: reader.Ccf(bytes(b)); bad += 1; print("   byte", i, "bit flip accepted")
        except CcfError: pass
    results.append((bad == 0, "bit flip in every header/section/index byte (not resigned)", "refused", f"{n - bad}/{n} refused", ""))
    print(f"{'ok  ' if not bad else 'DIFF'} one bit flipped in each of {n} header/section/index bytes: {n - bad} refused")
    # frame flips: every payload byte of a small file
    for nm in ("ordinal-index", "metadata"):
        b0 = rd(nm); h, s, ix, py = split(b0); acc = 0; classes = {}
        for i in range(len(py)):
            b = bytearray(b0); b[48 + len(s) + len(ix) + i] ^= 0x01
            try:
                c = reader.Ccf(bytes(b)); r = c.read(); r0 = reader.Ccf(b0).read()
                same = all((r[k][0] == r0[k][0]).all() for k in r0)
                if not same: acc += 1
                print("   payload byte", i, "flip accepted; decoded values", "IDENTICAL" if same else "DIFFERENT")
            except CcfError as e:
                classes[e.cls] = classes.get(e.cls, 0) + 1
        print(f"{'ok  ' if not acc else 'DIFF'} {nm}: one bit flipped in each of {len(py)} payload bytes: accepted={acc} classes={classes}")
        results.append((acc == 0, f"payload bit flips {nm}", "refused", f"accepted={acc}", ""))
    # frame content checksum wrong
    f = bytearray(get_frame(base, 1, 0)); f[-1] ^= 1
    TF("frame content checksum wrong", replace_frame(base, 1, 0, bytes(f)), "format")
    TF("frame without checksum", replace_frame(base, 1, 0, zc(bytes(frame_body(base, 1, 0)), checksum=False)), "format")
    TF("frame without content size", replace_frame(base, 1, 0, zc(bytes(frame_body(base, 1, 0)), size=False)), "format")
    fr = bytearray(get_frame(base, 1, 0)); fcs = fr[4] >> 6; print("   frame FHD", hex(fr[4]), "single-segment" if fr[4] & 0x20 else "windowed")
    TF("frame skippable", replace_frame(base, 1, 0, (0x184D2A50).to_bytes(4, "little") + struct.pack("<I", 4) + b"abcd"), "format")
    TF("frame truncated", replace_frame(base, 1, 0, bytes(fr[:-6])), "format")
    TF("frame + trailing byte", replace_frame(base, 1, 0, bytes(fr) + b"\0"), "format")
    TF("frame zero length", replace_frame(base, 1, 0, b""), "format")
    # frame declared content size wrong (patch the 1-byte FCS in a single-segment frame)
    if fr[4] & 0x20 and (fr[4] >> 6) == 0:
        g = bytearray(fr); g[5] += 1; TF("frame declared content size +1", replace_frame(base, 1, 0, bytes(g)), "format")
    else:
        body = bytes(frame_body(base, 1, 0)); g = bytearray(zc(body)); print("   FHD", hex(g[4])); 
    # frame head / body problems
    def body_variant(fn, **kw):
        bd = frame_body(base, 1, 0); fn(bd); return replace_frame(base, 1, 0, zc(bytes(bd)))
    TF("frame head reserved byte nonzero", body_variant(lambda b: b.__setitem__(3, 1)), "format")
    TF("frame head form 3 (unknown)", body_variant(lambda b: b.__setitem__(2, 3)), "format")
    TF("frame head form 1 in planes column", body_variant(lambda b: b.__setitem__(2, 1)), "format")
    TF("frame grid != declared (grid 0 col gets 1)", body_variant(lambda b: b.__setitem__(0, 1)), "format")
    TF("frame width 0 in form 0", body_variant(lambda b: b.__setitem__(1, 0)), "format")
    TF("frame width 9", body_variant(lambda b: b.__setitem__(1, 9)), "format")
    TF("frame body 1 byte longer", body_variant(lambda b: b.extend(b"\0")), "format")
    TF("frame body 1 byte shorter", body_variant(lambda b: b.pop()), "format")
    TF("frame body huge (content size over bound)", body_variant(lambda b: b.extend(b"\0" * 100000)), "format")
    TF("frame step form in non-step... (form 2, width 0, 20 bytes)", replace_frame(base, 1, 0, zc(bytes([0, 0, 2, 0]) + struct.pack("<qq", 5, 1))), "ACCEPTED")
    TF("step frame with width 1", replace_frame(base, 1, 0, zc(bytes([0, 1, 2, 0]) + struct.pack("<qq", 5, 1))), "format")
    TF("step frame body 21 bytes", replace_frame(base, 1, 0, zc(bytes([0, 0, 2, 0]) + struct.pack("<qq", 5, 1) + b"\0")), "format")
    # tans column frame not form 1
    TF("tans column with form 0 frame", replace_frame(tb, 3, 0, zc(bytes([0, 1, 0, 0]) + struct.pack("<q", 0) + b"\0" * 512)), "format", ci=3)
    TF("grid 255 head grid 13", replace_frame(rd("int-grids"), 5, 0, zc(bytes([13, 1, 0, 0]) + struct.pack("<q", 0) + b"\0" * 250)), "format", ci=5)
    TF("u1 stored integer 256 (width 2)", replace_frame(rd("int-widths"), 2, 0, zc(bytes([0, 2, 0, 0]) + struct.pack("<q", 0) + b"\0" * 200 + b"\1" * 200)), "format", ci=2)
    # offset+length beyond payload
    h, s, ix, py = split(base); ix2 = bytearray(ix); pos = 16 * 5; o, l = struct.unpack_from("<QI", ix2, pos)
    ix2[pos + 8:pos + 12] = struct.pack("<I", len(py) + 1)
    T("frame offset+length beyond payload", build(h, s, bytes(ix2), py), "format")
    ix2 = bytearray(ix); ix2[pos:pos + 8] = struct.pack("<Q", 1 << 63)
    T("frame offset 2^63", build(h, s, bytes(ix2), py), "format")
    # index bounds
    def setb(k, f, l, src=base):
        h, s, ix, py = split(src); ix = bytearray(ix); ix[16 * k:16 * k + 16] = struct.pack("<qq", f, l); return build(h, s, bytes(ix), py)
    fb = [struct.unpack_from("<qq", idx0, 16 * k) for k in range(5)]
    T("index first > last", setb(2, fb[2][1], fb[2][0]), "format")
    T("index chunk first below previous last", setb(2, fb[1][1] - 1, fb[2][1]), "format")
    T("index first/last in range but not the real values (open)", setb(2, fb[2][0] + 1, fb[2][1]), "ACCEPTED")
    TF("index first/last in range but not the real values (decode)", setb(2, fb[2][0] + 1, fb[2][1]), "format", ci=0, k=2)
    # bounds nonzero with no index column
    nb = with_decl(base, fn=lambda d: setattr(d, "index", 255))
    T("no index column, bounds nonzero (resigned)", nb, "format")
    # ---------------- section & metadata
    mb = blobs(split(meta)[1])[2]
    def entries(m):
        c = struct.unpack_from("<I", m)[0]; i = 4; out = []
        for _ in range(c):
            kl = m[i]; key = m[i + 1:i + 1 + kl]; vl = struct.unpack_from("<I", m, i + 1 + kl)[0]
            out.append(m[i:i + 1 + kl + 4 + vl]); i += 1 + kl + 4 + vl
        return c, out
    c, es = entries(mb)
    T("metadata keys swapped (first two entries)", with_meta(meta, lambda m: struct.pack("<I", c) + es[1] + es[0] + b"".join(es[2:])), "format")
    T("metadata duplicate key", with_meta(meta, lambda m: struct.pack("<I", c) + es[0] + es[0] + b"".join(es[2:])), "format")
    T("metadata trailing byte", with_meta(meta, lambda m: m + b"\0"), "format")
    T("metadata count 256", with_meta(meta, lambda m: struct.pack("<I", 256) + m[4:]), "format")
    T("metadata key uppercase", with_meta(meta, lambda m: m.replace(b"test.coverage", b"Test.coverage")), "format")
    T("metadata key length 0", with_meta(meta, lambda m: struct.pack("<I", 1) + b"\0" + struct.pack("<I", 0)), "format")
    T("metadata key length 65", with_meta(meta, lambda m: struct.pack("<I", 1) + bytes([65]) + b"a" * 65 + struct.pack("<I", 0)), "format")
    T("metadata value_len overruns", with_meta(meta, lambda m: struct.pack("<I", 1) + b"\1a" + struct.pack("<I", 1000)), "format")
    T("metadata value_len 2^24+1", with_meta(meta, lambda m: struct.pack("<I", 1) + b"\1a" + struct.pack("<I", (1 << 24) + 1) + b"\0" * ((1 << 24) + 1)), "format")
    T("metadata empty (count 0) accepted", with_meta(meta, lambda m: struct.pack("<I", 0)), "ACCEPTED")
    # model blob
    h, s, ix, py = split(tb); bl = blobs(s); sv = bl[1]
    bl[1] = b""; T("tans file with empty model", build(h, unblobs(bl), ix, py), "format")
    h, s, ix, py = split(base); bl = blobs(s); bl[1] = zc(b"abc"); T("non-tans file with model", build(h, unblobs(bl), ix, py), "format")
    h, s, ix, py = split(tb); bl = blobs(s); bl[1] = zc(b"x" * ((4 << 20) + 1)); T("model content size 4MiB+1", build(h, unblobs(bl), ix, py), "format")
    h, s, ix, py = split(tb); bl = blobs(s); bl[1] = zc(b"abc", size=False); T("model without content size", build(h, unblobs(bl), ix, py), "format")
    h, s, ix, py = split(base); bl = blobs(s); bl[0] = zc(b"\0" * 65537); T("declaration content size 65537", build(h, unblobs(bl), ix, py), "format")
    bl = blobs(s); bl[0] = zc(zstd.ZstdDecompressor().decompress(bl[0]), size=False); T("declaration without content size", build(h, unblobs(bl), ix, py), "format")
    bl = blobs(s); bl[0] = bl[0][:-3]; T("declaration frame truncated", build(h, unblobs(bl), ix, py), "format")
    # ---------------- declaration canonical form
    T("decl: params in descending order", with_decl(base, newraw=None, fn=None) and build(*[split(base)[0]]+[unblobs([zc(ser_decl(parse_declaration(zstd.ZstdDecompressor().decompress(blobs(split(base)[1])[0]), 12), "reorder"), checksum=False)] + blobs(split(base)[1])[1:])] + list(split(base)[2:])), "format")
    def mk(mode, src=base, nc=None):
        h, s, ix, py = split(src); bl = blobs(s)
        d = parse_declaration(zstd.ZstdDecompressor().decompress(bl[0]), h[6]); bl[0] = zc(ser_decl(d, mode), checksum=False)
        return build(h, unblobs(bl), ix, py)
    T("decl: defaults written explicitly", mk("defaults"), "format")
    T("decl: defaults explicit (tans file, features)", mk("defaults", tb), "format")
    T("decl: tans params descending order", mk("reorder", tb), "format")
    T("decl: trailing byte", with_decl(base, newraw=lambda r: r + b"\0"), "format")
    T("decl: ends early (last byte cut)", with_decl(base, newraw=lambda r: r[:-1]), "format")
    T("decl: column_count byte != header", with_decl(base, newraw=lambda r: bytes([11]) + r[1:]), "format")
    T("decl: empty column name", with_decl(base, fn=lambda d: setattr(d.cols[1], "name", "")), "format")
    T("decl: invalid UTF-8 name", with_decl(base, newraw=lambda r: r.replace(b"\x04high", b"\x04hi\xff\xfe", 1)), "format")
    T("decl: unknown value word", with_decl(base, newraw=lambda r: r.replace(b"\x07instant", b"\x07instanx", 1)), "format")
    def wset(fn, src=base):
        return with_decl(src, fn=fn)
    # params / words crafted through objects (serializer takes spec from tables, so unknown things via raw bytes)
    T("decl: unknown param on int", with_decl(rd("int-grids"), newraw=lambda r: r.replace(b"\x04grid", b"\x04hrid", 1)), "format")
    # ---------------- combination rules (schema)
    def A(i): return lambda d: d.cols[i]
    def anchor(c, **p):
        q = dict(of=c.name, kind="value", lag=1, sign=1, bias=0, scale=1); q.update(p); c.predict = Word("anchor", q)
    def S(name, fn, src=base, cls="schema"): T("rule: " + name, wset(fn, src), cls)
    S("1 duplicate column name", lambda d: setattr(d.cols[2], "name", "low"))
    S("1 anchor of names no column", lambda d: anchor(d.cols[5], of="nosuch"))
    S("1 anchor other names no column", lambda d: anchor(d.cols[9], kind="max", of="low", other="nosuch", lag=0))
    S("2 anchor of a later column", lambda d: anchor(d.cols[3], of="p_bias_scale"))
    S("2 anchor other a later column", lambda d: anchor(d.cols[9], kind="max", of="low", other="p_min_sub", lag=0))
    S("2 anchor of self, lag 0", lambda d: anchor(d.cols[5], lag=0))
    S("2 anchor of self, kind max", lambda d: anchor(d.cols[5], kind="max", other="low"))
    S("2 anchor of self, kind value lag 1 (allowed)", lambda d: anchor(d.cols[3], of="p_none"), cls="ACCEPTED")
    S("2 anchor other == self", lambda d: anchor(d.cols[9], kind="max", of="low", other="p_max", lag=0))
    S("3 feature source later", lambda d: d.cols.__getitem__(3).features.append(Feature(Word("value", {"radix": 2}), "p_self", 0, 0)) or d.cols[3].code.p.update(), tb)
    def tsrc(d):
        d.cols[3].features = [Feature(Word("value", {"radix": 2}), "x", 0, 1)]
    S("3 feature source = own name (passes rule 3; the model does not match the feature, M6)", tsrc, tb, cls="format")
    S("3 feature source names no column", lambda d: setattr(d.cols[3], "features", [Feature(Word("value", {"radix": 2}), "zz", 0, 0)]), tb)
    S("3 same() on own column (empty source)", lambda d: setattr(d.cols[3], "features", [Feature(Word("same", {}), "", 0, 0)]), tb)
    S("3 same() on own column (named source)", lambda d: setattr(d.cols[3], "features", [Feature(Word("same", {}), "x", 0, 0)]), tb)
    S("4 lag 0 with bias", lambda d: anchor(d.cols[8], lag=0, bias=5, of="low"))
    S("4 lag 0 with scale", lambda d: anchor(d.cols[8], lag=0, scale=2, of="low"))
    S("5 index column is int", lambda d: setattr(d, "index", 1))
    S("5 index column number out of range", lambda d: setattr(d, "index", 77))
    def bitsidx(d): d.cols[1].value = Word("bits", {}); d.index = 1
    S("6 bits as index", bitsidx, rd("bits"), cls="schema") if False else None
    def b6(d): d.index = 1
    S("5/6 bits as index column", b6, rd("bits"))
    def b6b(d): d.cols[2].predict = Word("anchor", dict(of="x", kind="value", lag=1, sign=1, bias=0, scale=3))
    S("6 bits anchor with scale 3", b6b, rd("bits"))
    def b6c(d): d.cols[3 - 1].code = Word("tans.size-class", dict(mantissa=2, state_bits=10, zigzag=0))
    S("6 bits with tans", lambda d: (setattr(d.cols[1], "code", Word("tans.size-class", dict(mantissa=2, state_bits=10, zigzag=0))), setattr(d.cols[1], "predict", Word("none", {}))), rd("bits"))
    S("7 grid 255 with tans", lambda d: setattr(d.cols[3], "value", Word("int", dict(bytes=8, signed=1, grid=255))), tb)
    S("8 planes with a feature", lambda d: setattr(d.cols[1], "features", [Feature(Word("value", {"radix": 2}), "t", 0, 0)]), tb)
    S("9 book with planes", lambda d: setattr(d.cols[3], "code", Word("planes", {"zigzag": 1})), tbook)
    S("9 book with tans.direct", lambda d: setattr(d.cols[3], "code", Word("tans.direct", dict(group=1, state_bits=10))), tbook)
    S("9 book of self", lambda d: setattr(d.cols[3], "predict", Word("book", dict(of="x", recent=2, bias=0))), tbook)
    S("9 book of unknown column", lambda d: setattr(d.cols[3], "predict", Word("book", dict(of="nosuch", recent=2, bias=0))), tbook)
    S("10 tans.direct with anchor predict", lambda d: setattr(d.cols[3], "predict", Word("anchor", dict(of="low", kind="value", lag=1, sign=1, bias=0, scale=1))), td)
    S("10 tans.direct with book predict", lambda d: setattr(d.cols[3], "predict", Word("book", dict(of="low", recent=1, bias=0))), td)
    def d10(d):
        d.cols[0].code = Word("tans.direct", dict(group=8, state_bits=10))
    S("10 tans.direct as index column", d10, td)
    S("11 radices multiply over 65536", lambda d: setattr(d.cols[3], "features", [Feature(Word("value", {"radix": 256}), "low", 0, 0), Feature(Word("value", {"radix": 256}), "high", 0, 0), Feature(Word("value", {"radix": 2}), "low", 0, 0)]), tb)
    S("11 radices multiply to exactly 65536 (passes rule 11; the model is too short, M7)", lambda d: setattr(d.cols[3], "features", [Feature(Word("value", {"radix": 256}), "low", 0, 0), Feature(Word("value", {"radix": 256}), "high", 0, 0)]), tb, cls="format")
    S("11 same() x16 radix assumption (9 features: limit 8)", lambda d: setattr(d.cols[3], "features", [Feature(Word("value", {"radix": 2}), "low", 0, 0)] * 9), tb, cls="format")
    S("-  int 8 bytes unsigned", lambda d: setattr(d.cols[1], "value", Word("int", dict(bytes=8, signed=0, grid=0))))
    S("-  int bytes 3", lambda d: setattr(d.cols[1], "value", Word("int", dict(bytes=3, signed=1, grid=0))), cls="format")
    S("-  int grid 13", lambda d: setattr(d.cols[1], "value", Word("int", dict(bytes=8, signed=1, grid=13))), cls="format")
    S("-  instant unit 'h'", lambda d: setattr(d.cols[0], "value", Word("instant", dict(unit="h"))), cls="format")
    S("-  anchor kind max without other", lambda d: anchor(d.cols[9], kind="max", of="low", lag=0, **{}) or d.cols[9].predict.p.pop("other", None))
    S("-  anchor kind value with other", lambda d: anchor(d.cols[9], kind="value", of="low", other="high", lag=0))
    S("-  anchor scale 0", lambda d: anchor(d.cols[5], scale=0), cls="format")
    S("-  anchor sign 0", lambda d: anchor(d.cols[5], sign=0), cls="format")
    S("-  anchor lag 2", lambda d: anchor(d.cols[5], lag=2), cls="format")
    S("-  planes zigzag 2", lambda d: setattr(d.cols[1], "code", Word("planes", {"zigzag": 2})), cls="format")
    S("-  tans mantissa 9", lambda d: setattr(d.cols[3], "code", Word("tans.size-class", dict(mantissa=9, state_bits=10, zigzag=0))), tb, cls="format")
    S("-  tans state_bits 13", lambda d: setattr(d.cols[3], "code", Word("tans.size-class", dict(mantissa=2, state_bits=13, zigzag=0))), tb, cls="format")
    S("-  tans.direct group 9", lambda d: setattr(d.cols[3], "code", Word("tans.direct", dict(group=9, state_bits=10))), td, cls="format")
    S("-  feature radix 1", lambda d: setattr(d.cols[3], "features", [Feature(Word("value", {"radix": 1}), "low", 0, 0)]), tb, cls="format")
    S("-  feature radix 4097", lambda d: setattr(d.cols[3], "features", [Feature(Word("value", {"radix": 4097}), "low", 0, 0)]), tb, cls="format")
    S("-  feature lag 3", lambda d: setattr(d.cols[3], "features", [Feature(Word("value", {"radix": 2}), "low", 0, 3)]), tb, cls="format")
    S("-  feature offset 9 on direct group 8", lambda d: setattr(d.cols[3], "features", [Feature(Word("value", {"radix": 2}), "low", 9, 0)]), td, cls="format")
    S("-  feature class divisor 65", lambda d: setattr(d.cols[3], "features", [Feature(Word("class", {"radix": 2, "divisor": 65}), "low", 0, 0)]), tb, cls="format")
    S("-  index_column byte 255 with no index (allowed)", lambda d: setattr(d, "index", 255), cls="format")  # bounds nonzero -> format
    # group: chunk_rows multiple
    S("chunk_rows not a multiple of group (group 7)", lambda d: setattr(d.cols[3], "code", Word("tans.direct", dict(group=7, state_bits=10))), td, cls="schema")
    print()
    bad = [r for r in results if not r[0]]
    print(f"{len(results)} mutation tests, {len(results) - len(bad)} as expected, {len(bad)} DIFF")

if __name__ == "__main__":
    main()
