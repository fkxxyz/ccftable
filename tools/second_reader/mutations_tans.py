import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
CONF = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'spec', 'conformance')
import sys, struct, zlib, copy
import zstandard as zstd
import reader
from reader import *



def zc(b, checksum=True):
    return zstd.ZstdCompressor(level=3, write_content_size=True, write_checksum=checksum).compress(b)


def varint(v):
    out = bytearray()
    while True:
        b = v & 0x7F
        v >>= 7
        if v:
            out.append(b | 0x80)
        else:
            out.append(b)
            return bytes(out)


class Parts:
    """A file taken apart: decompressed declaration, model, metadata blob, bounds, decompressed frame bodies."""

    def __init__(self, path):
        data = open(path, "rb").read()
        f = reader.Ccf(data)
        self.hdr = dict(zip(("magic", "ver", "req", "rows", "chunk_rows", "chunk_count", "ncol", "sec", "pay", "crc", "rsv"), HDR.unpack_from(data)))
        sec = data[48 : 48 + f.section_length]
        cur = Cur(sec, "s")
        bl = [cur.take(struct.unpack("<I", cur.take(4))[0]) for _ in range(3)]
        self.decl = zstd.ZstdDecompressor().decompress(bl[0])
        self.model = zstd.ZstdDecompressor().decompress(bl[1]) if bl[1] else b""
        self.meta = bl[2]
        self.bounds = f.bounds
        self.frames = [[zstd.ZstdDecompressor().decompress(data[f.payload_off + o : f.payload_off + o + l]) for (o, l) in row] for row in f.frames]
        self.f = f
        self.raw_decl = bl[0]
        self.raw_model = bl[1]
        self.checksum_frames = True

    def build(self, raw_frames=None, raw_model=None, raw_decl=None):
        """raw_frames[(col, chunk)] = already compressed bytes, to bypass recompression."""
        h = dict(self.hdr)
        bl_decl = raw_decl if raw_decl is not None else zc(self.decl)
        bl_model = raw_model if raw_model is not None else (zc(self.model) if self.model or self.raw_model else b"")
        sec = struct.pack("<I", len(bl_decl)) + bl_decl + struct.pack("<I", len(bl_model)) + bl_model + struct.pack("<I", len(self.meta)) + self.meta
        payload = bytearray()
        index = bytearray()
        for k, (a, b) in enumerate(self.bounds):
            index += struct.pack("<qq", a, b)
        for ci, row in enumerate(self.frames):
            for k, body in enumerate(row):
                z = (raw_frames or {}).get((ci, k)) or zc(body)
                index += struct.pack("<QI", len(payload), len(z))
                payload += z
        h["sec"], h["pay"] = len(sec), len(payload)
        hdr = bytearray(HDR.pack(h["magic"], h["ver"], h["req"], h["rows"], h["chunk_rows"], h["chunk_count"], h["ncol"], h["sec"], h["pay"], 0, h["rsv"]))
        crc = zlib.crc32(bytes(hdr) + sec + bytes(index)) & 0xFFFFFFFF
        hdr[40:44] = struct.pack("<I", crc)
        return bytes(hdr) + sec + bytes(index) + bytes(payload)


def decl_bytes(d):
    def text(s):
        b = s.encode()
        return bytes([len(b)]) + b

    def word(w, spec):
        items = []
        for k in sorted(w.p, key=lambda x: x.encode()):
            ptype, req, default, _ = spec[k]
            if not req and w.p[k] == default:
                continue
            if ptype == 0:
                items.append(text(k) + b"\0" + struct.pack("<q", w.p[k]))
            else:
                items.append(text(k) + b"\1" + text(w.p[k]))
        return text(w.name) + bytes([len(items)]) + b"".join(items)

    out = bytearray([len(d.cols), d.index])
    for c in d.cols:
        out += text(c.name) + word(c.value, VALUE[c.value.name]) + word(c.predict, PREDICT[c.predict.name]) + word(c.code, CODE[c.code.name])
        out.append(len(c.features))
        for f in c.features:
            out += text(f.w.name) + text(f.source) + bytes([f.offset]) + struct.pack("<b", f.lag) + word(f.w, FEATURE[f.w.name])[len(text(f.w.name)):]
    return bytes(out)


def model_bytes(tm, d):
    out = bytearray()
    cols = [tm[c.name] for c in d.cols if c.code.name.startswith("tans.")]
    for t in cols:
        if t.kind == "rank":
            out += struct.pack("<I", len(t.D))
            prev = 0
            for v in t.D:
                delta = wrap64(v - prev)
                out += varint(((delta << 1) ^ (delta >> 63)) & MASK)
                prev = wrap64(v)
    for t in cols:
        for f in t.freq:
            if f is None:
                out += varint(0)
                continue
            out += varint(len(f))
            s = -1
            for sym in sorted(f):
                out += varint(sym - s - 1) + varint(f[sym] - 1)
                s = sym
    return bytes(out)


def try_open(blob, read=True):
    try:
        f = reader.Ccf(blob)
        if read:
            f.read()
        return "ACCEPTED"
    except reader.CcfError as e:
        return str(e)
    except Exception as e:
        return f"CRASH {type(e).__name__}: {e}"


results = []


def report(name, expect, blob):
    r = try_open(blob)
    print(f"{name:55s} -> {r[:170]}")
    print(f"{'':55s}    expected: {expect}")


if __name__ == "__main__":
    # --- roundtrip sanity
    for n in ["size-class", "rank", "direct", "book", "anchored"]:
        p = Parts(f"{CONF}/tans-{n}.ccf")
        assert try_open(p.build()) == "ACCEPTED", n
        d = p.f.decl
        assert decl_bytes(d) == p.decl, (n, "decl roundtrip")
        assert model_bytes(p.f.tmodel, d) == p.model, (n, "model roundtrip (canonical varints)")
    print("rebuild / declaration / model round-trips: identical bytes")

    sc = lambda: Parts(f"{CONF}/tans-size-class.ccf")
    X = 3  # column index of x in every tans file

    # 1 lane lengths
    p = sc(); b = bytearray(p.frames[X][0]); l = list(struct.unpack_from("<3I", b, 4)); l[0] += 1000; struct.pack_into("<3I", b, 4, *l); p.frames[X][0] = bytes(b)
    report("lane_len[0] +1000 (sum over body)", "F3 refuse", p.build())
    p = sc(); b = bytearray(p.frames[X][0]); struct.pack_into("<3I", b, 4, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF); p.frames[X][0] = bytes(b)
    report("lane_len all 0xFFFFFFFF (32-bit sum would wrap)", "F3 refuse (64-bit sum)", p.build())
    p = sc(); b = bytearray(p.frames[X][0]); l = list(struct.unpack_from("<3I", b, 4)); l[2] = 3; struct.pack_into("<3I", b, 4, *l); p.frames[X][0] = bytes(b)
    report("lane_len[2] shortened to 3 (lane runs out)", "F4 refuse", p.build())
    p = sc(); b = bytearray(p.frames[X][0]); l = list(struct.unpack_from("<3I", b, 4)); l[1] = 0; struct.pack_into("<3I", b, 4, *l); p.frames[X][0] = bytes(b)
    report("lane_len[1] = 0 with steps in the lane", "F3 or F4 refuse", p.build())
    p = sc(); b = bytearray(p.frames[X][0]); b += b"\x55" * 50; p.frames[X][0] = bytes(b)
    report("50 extra bytes after the last lane", "F3 refuse (the body is exactly 40 + sum(lane_len))", p.build())

    # 2 model contexts not summing to slots
    p = sc(); tm = copy.deepcopy(p.f.tmodel); t = tm["x"]
    ctx = next(i for i, f in enumerate(t.freq) if f); s0 = sorted(t.freq[ctx])[0]; t.freq[ctx][s0] += 1
    p.model = model_bytes(tm, p.f.decl)
    report("context sum = slots+1", "M5 refuse", p.build())
    p = sc(); tm = copy.deepcopy(p.f.tmodel); t = tm["x"]
    t.freq[ctx][s0] -= 1 if t.freq[ctx][s0] > 1 else 0
    t.freq[ctx][sorted(t.freq[ctx])[-1]] -= 1
    p.model = model_bytes(tm, p.f.decl)
    report("context sum = slots-2", "M5 refuse", p.build())
    p = sc(); tm = copy.deepcopy(p.f.tmodel); t = tm["x"]; t.freq[ctx] = {s0: 1 << 10 | 1}
    p.model = model_bytes(tm, p.f.decl)
    report("single symbol with f = slots+1", "M5 refuse (f > slots)", p.build())
    p = sc(); tm = copy.deepcopy(p.f.tmodel); t = tm["x"]; used = [i for i, f in enumerate(t.freq) if f]; t.freq[used[0]] = None
    p.model = model_bytes(tm, p.f.decl)
    report("a used context emptied (P=0)", "F6 refuse", p.build())

    # 3 truncated varint
    p = sc(); p.model = p.model[:-1] + bytes([p.model[-1] | 0x80]); report("last model byte gets a continuation bit", "M3 refuse (truncated varint)", p.build())
    p = sc(); p.model = p.model[:-1]; report("model one byte short", "M3/M6 refuse", p.build())
    p = sc(); p.model = p.model + b"\0"; report("model one byte long", "M6 refuse", p.build())
    p = sc(); p.model = b"\x80" * 11 + p.model; report("11-byte varint at start", "M3 refuse", p.build())
    p = sc(); p.model = b"\xff" * 9 + b"\x02" + p.model[1:]; report("10-byte varint with value >= 2^64", "M3 refuse", p.build())

    # 4 symbol outside alphabet
    p = sc(); tm = copy.deepcopy(p.f.tmodel); t = tm["x"]; t.alpha += 5
    t.freq[ctx] = {s: f for s, f in t.freq[ctx].items()}; big = max(t.freq[ctx]); fl = t.freq[ctx]; fl[268 + 2] = 1; fl[big] -= 1
    p.model = model_bytes(tm, p.f.decl); report("symbol 270 in an alphabet of 268", "M2 refuse", p.build())
    p = sc(); tm = copy.deepcopy(p.f.tmodel); t = tm["x"]; fl = t.freq[ctx]; fl[267] = 1; fl[max(k for k in fl if k != 267)] -= 1
    p.model = model_bytes(tm, p.f.decl); report("symbol 267 (last, 61 extra bits) with f=1", "M4 refuse (nt > 57)", p.build())
    p = sc(); tm = copy.deepcopy(p.f.tmodel); t = tm["x"]; t.freq[ctx] = {i: 1 for i in range(269)}
    p.model = model_bytes(tm, p.f.decl); report("P = 269 > alpha 268", "M2 refuse", p.build())
    # a symbol in a frame outside the model's decoding reach cannot occur: every decoded symbol is < alpha by construction

    # 5 body shorter than 40
    for ln in (39, 4, 0):
        p = sc(); p.frames[X][0] = p.frames[X][0][:ln]
        report(f"x chunk 0 body cut to {ln} bytes", "F1 refuse (<4: format.md head)", p.build())
    p = sc(); p.frames[X][0] = bytes([0, 0, 1, 0]) + b"\0" * 35; report("body of 39 bytes, head form 1", "F1 refuse", p.build())
    p = sc(); p.frames[X][0] = bytes([0, 0, 1, 0]) + b"\0" * 36; report("body of exactly 40 bytes, all lanes empty but steps>0", "F4 refuse (lanes 0 bytes)", p.build())

    # 6 form byte
    p = sc(); b = bytearray(p.frames[X][0]); b[2] = 0; p.frames[X][0] = bytes(b); report("tans column frame, form byte 0", "refuse: form disagrees", p.build())
    p = sc(); b = bytearray(p.frames[X][0]); b[2] = 2; p.frames[X][0] = bytes(b); report("tans column frame, form byte 2", "refuse: form disagrees", p.build())
    p = sc(); b = bytearray(p.frames[1][0]); b[2] = 1; p.frames[1][0] = bytes(b); report("planes column frame, form byte 1", "refuse: form disagrees", p.build())
    p = sc(); b = bytearray(p.frames[X][0]); b[3] = 7; p.frames[X][0] = bytes(b); report("tans frame reserved byte 3 = 7", "format.md: MUST be zero; tans.md: ignored", p.build())
    p = sc(); b = bytearray(p.frames[X][0]); b[1] = 5; p.frames[X][0] = bytes(b); report("tans frame width byte 5", "tans.md: ignored", p.build())
    p = sc(); b = bytearray(p.frames[X][0]); b[0] = 3; p.frames[X][0] = bytes(b); report("tans frame grid 3 for grid-0 column", "format: grid must equal", p.build())

    # 7 declared content size
    n = p.f.chunk_n(0); steps = n
    p = sc(); p.frames[X][0] = p.frames[X][0] + b"\0" * (72 + 8 * steps - len(p.frames[X][0]) + 1)
    report(f"x chunk 0 body padded to 72+8*{steps}+1 bytes", "F2 refuse", p.build())
    p = sc(); p.frames[X][0] = p.frames[X][0] + b"\0" * (72 + 8 * steps - len(p.frames[X][0]))
    report(f"x chunk 0 body padded to exactly 72+8*{steps}", "F3 refuse (padded body)", p.build())
    p = sc(); p.frames[X][0] = p.frames[X][0] + b"\0" * (1 << 30)
    report("x chunk 0 declared 1 GiB (compressed zeros)", "F2 refuse before decompressing", p.build())
    p = sc(); p.model = p.model + b"\0" * ((4 << 20) + 1 - len(p.model)); report("model declared 4 MiB + 1", "format: refuse over 4 MiB", p.build())
    p = sc(); raw = zc(p.frames[X][0], checksum=False); report("x frame without content checksum", "format: refuse", p.build(raw_frames={(X, 0): raw}))

    # 8 declaration-driven limits
    def with_decl(mod, nm="size-class"):
        p = Parts(f"{CONF}/tans-{nm}.ccf"); d = copy.deepcopy(p.f.decl); mod(d); p.decl = decl_bytes(d); return p

    def setf(i, **kw):
        def m(d):
            f = d.cols[X].features[i]
            for k, v in kw.items():
                if k in ("offset", "lag", "source"):
                    setattr(f, k, v)
                else:
                    f.w.p[k] = v
        return m
    report("D5: external value radix 300", "D5 refuse", with_decl(setf(1, radix=300)).build())
    report("D4: carried feature lag 0", "D4 refuse", with_decl(setf(0, lag=0)).build())
    report("D4: carried feature lag 2 (legal)", "model mismatch, but parses; frames may fail", with_decl(setf(0, lag=2)).build())
    report("D1: feature offset 9", "D1 refuse", with_decl(setf(1, offset=9)).build())
    report("D1: feature lag 3", "D1 refuse", with_decl(setf(1, lag=3)).build())
    def mant(d): d.cols[X].code.p["mantissa"] = 4
    report("D2: mantissa 4", "D2 refuse", with_decl(mant).build())
    def big(d):
        c = d.cols[X]; c.features[0].w.p["radix"] = 256; c.features[1].w.p["radix"] = 256
    report("M7: 65536 contexts, model has 8 contexts' bytes", "M7 refuse (contexts > model bytes left)", with_decl(big).build())
    def big2(d):
        c = d.cols[X]; c.features[0].w.p["radix"] = 4096; c.features[1].w.p["radix"] = 256
    report("D3: radices multiply to 2^20", "D3 refuse", with_decl(big2).build())
    def sb(d): d.cols[X].code.p["state_bits"] = 13
    report("D1: state_bits 13", "D1 refuse", with_decl(sb).build())
    def nf(d):
        c = d.cols[X]; c.features = c.features + [copy.deepcopy(c.features[0]) for _ in range(7)]
    report("D1: 9 features", "D1 refuse", with_decl(nf).build())
    # model that needs > 2^28 cells in total: two columns of 65536 contexts at 12 bits
    def bookbad(d):
        c = d.cols[X]; c.predict.p["of"] = "x"
    report("D6: book keyed by itself", "refuse (rule 2)", with_decl(bookbad, "book").build())
    def bookrank(d): d.cols[X].predict.p["recent"] = 3
    report("D6: book recent 3", "refuse", with_decl(bookrank, "book").build())
    def dg(d): d.cols[X].code.p["group"] = 9
    report("D1: direct group 9", "refuse", with_decl(dg, "direct").build())
    # chunk_rows not multiple of group
    p = Parts(f"{CONF}/tans-direct.ccf"); 
    def g3(d): d.cols[X].code.p["group"] = 3
    q = with_decl(g3, "direct"); report("chunk_rows 512 % group 3 != 0", "schema refuse", q.build())

    # book / rank specifics
    pb = Parts(f"{CONF}/tans-book.ccf"); b = bytearray(pb.frames[X][0]); struct.pack_into("<3I", b, 4, 0, 0, 0); pb.frames[X][0] = bytes(b)
    report("book: all lane_len 0", "F4 refuse", pb.build())
    pr = Parts(f"{CONF}/tans-rank.ccf"); tm = copy.deepcopy(pr.f.tmodel); tm["x"].D = []
    pr.model = struct.pack("<I", 0) + model_bytes(tm, pr.f.decl)[4:] if False else struct.pack("<I", 0) + pr.model[4:]
    report("rank dictionary n_D = 0", "M1 refuse", pr.build())
    pr = Parts(f"{CONF}/tans-rank.ccf"); pr.model = struct.pack("<I", 1025) + pr.model[4:]
    report("rank dictionary n_D = 1025", "M1 refuse", pr.build())
    pr = Parts(f"{CONF}/tans-rank.ccf"); pr.model = struct.pack("<I", 0xFFFFFFFF) + pr.model[4:]
    report("rank dictionary n_D = 2^32-1", "M1 refuse", pr.build())
    pr = Parts(f"{CONF}/tans-rank.ccf"); pr.model = b""; report("model blob empty with tans columns", "refuse", pr.build(raw_model=b""))
    # tans model present but no tans column
    pp = Parts(f"{CONF}/bars-contiguous.ccf"); pp.model = b"\0"; report("model non-empty with no tans column", "refuse", pp.build())
