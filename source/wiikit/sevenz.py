"""7z archives, read-only, as a stream from front to back: what the lzma module decodes (LZMA, LZMA2, also with the x86 or delta
filter in an LZMA2 folder), bzip2, deflate, and stored files. Every file's CRC is checked.

    python -m wiikit.sevenz FILE.7z          # names, sizes, compression

Format: 7zFormat.txt of the LZMA SDK. An archive is a row of packed streams, then a header (often packed itself) that names
"folders" (one chain of decoders each) and the files which lie one after another in each folder's unpacked bytes.
"""
import bz2
import io
import lzma
import struct
import sys
import zlib

COPY, LZMA1, LZMA2, BCJ, DELTA, BZIP2, DEFLATE = b"\0", b"\3\1\1", b"\x21", b"\3\3\1\3", b"\3", b"\4\2\2", b"\4\1\x08"
NAMES = {COPY: "stored", LZMA1: "LZMA", LZMA2: "LZMA2", BCJ: "x86", b"\3\3\1\x1b": "BCJ2", DELTA: "delta", BZIP2: "bzip2", DEFLATE: "deflate", b"\3\4\1": "PPMd", b"\6\xf1\7\1": "AES"}
STEP = 1 << 20


class Bad(Exception):
    pass


class Bytes:
    def __init__(self, b):
        self.b, self.p = b, 0

    def take(self, n):
        if n < 0 or n > len(self.b) - self.p:
            raise Bad("the archive's list is damaged")
        self.p += n
        return self.b[self.p - n:self.p]

    def byte(self):
        return self.take(1)[0]

    def num(self):
        first, v = self.byte(), 0
        for i in range(8):
            if not first & 0x80 >> i:
                return v | (first & (0x80 >> i) - 1) << 8 * i
            v |= self.byte() << 8 * i
        return v

    def count(self):
        n = self.num()
        if n > 4000000:
            raise Bad("the archive's list is damaged")
        return n

    def bits(self, n):
        b = self.take((n + 7) // 8)
        return [bool(b[i >> 3] & 0x80 >> (i & 7)) for i in range(n)]

    def some(self, n):
        return [True] * n if self.byte() else self.bits(n)

    def crcs(self, n):
        return [struct.unpack("<I", self.take(4))[0] if d else None for d in self.some(n)]


class Folder:
    def __init__(self):
        self.coders, self.pairs, self.packed, self.sizes, self.crc = [], [], [], [], None

    def size(self):
        bound = {o for _, o in self.pairs}
        return next(s for i, s in enumerate(self.sizes) if i not in bound)

    def chain(self):
        """The decoders from the packed stream on; only a plain chain is read."""
        if len(self.packed) != 1 or any(c[1:3] != (1, 1) for c in self.coders):
            raise Bad("a compression this reader does not know: " + "+".join(NAMES.get(c[0], c[0].hex()) for c in self.coders))
        nxt, i, out = {o: i for i, o in self.pairs}, self.packed[0], []
        for _ in self.coders:
            out.append((self.coders[i][0], self.coders[i][3], self.sizes[i]))
            if i not in nxt:
                return out
            i = nxt[i]
        raise Bad("the archive's list is damaged")


class Archive:
    """f: a file to read and seek in. files: (name, size, folder) in their order; read() goes through them once."""

    def __init__(self, f):
        self.f = f
        f.seek(0)
        h = f.read(32)
        if len(h) < 32 or h[:6] != b"7z\xbc\xaf\x27\x1c":
            raise Bad("this is not a 7z archive")
        off, size, crc = struct.unpack("<QQI", h[12:32])
        if zlib.crc32(h[12:32]) != struct.unpack("<I", h[8:12])[0] or size > 1 << 28:
            raise Bad("the archive's start is damaged")
        self.packs, self.folders, self.files = [], [], []
        if not size:
            return
        f.seek(32 + off)
        b = f.read(size)
        if len(b) != size or zlib.crc32(b) != crc:
            raise Bad("the archive is not whole: a download that stopped half-way?")
        r = Bytes(b)
        kind = r.byte()
        for _ in range(4):
            if kind != 0x17:
                break
            packs, folders, _ = self._streams(r)
            if len(folders) != 1 or folders[0].size() > 1 << 28:
                raise Bad("the archive's list is damaged")
            b = b"".join(self._unpacked(folders[0], packs[0]))
            if folders[0].crc is not None and zlib.crc32(b) != folders[0].crc:
                raise Bad("the archive's list is damaged")
            r = Bytes(b)
            kind = r.byte()
        if kind != 1:
            raise Bad("the archive's list is damaged")
        self._header(r)

    def _streams(self, r):
        packs, folders, subs = [], [], None
        while (k := r.byte()) != 0:
            if k == 6:                                   # the packed streams
                at, n, sizes = 32 + r.num(), r.count(), []
                while (t := r.byte()) != 0:
                    if t == 9:
                        sizes = [r.num() for _ in range(n)]
                    elif t == 10:
                        r.crcs(n)
                    else:
                        raise Bad("the archive's list is damaged")
                for s in sizes:
                    packs.append((at, s))
                    at += s
            elif k == 7:                                 # the folders
                if r.byte() != 11:
                    raise Bad("the archive's list is damaged")
                n = r.count()
                if r.byte():
                    raise Bad("the archive's list lies elsewhere: not read")
                folders = [self._folder(r) for _ in range(n)]
                if r.byte() != 12:
                    raise Bad("the archive's list is damaged")
                for d in folders:
                    d.sizes = [r.num() for c in d.coders for _ in range(c[2])]
                while (t := r.byte()) != 0:
                    if t != 10:
                        raise Bad("the archive's list is damaged")
                    for d, c in zip(folders, r.crcs(n)):
                        d.crc = c
            elif k == 8:                                 # the files within the folders
                each, t = [1] * len(folders), r.byte()
                if t == 13:
                    each, t = [r.count() for _ in folders], r.byte()
                sizes = []
                for d, n in zip(folders, each):
                    s = [r.num() for _ in range(n - 1)] if t == 9 else []
                    if n:
                        s.append(d.size() - sum(s))
                    if len(s) != n or any(x < 0 for x in s):
                        raise Bad("the archive's list is damaged")
                    sizes.append(s)
                if t == 9:
                    t = r.byte()
                crcs = [[d.crc] if n == 1 and d.crc is not None else [None] * n for d, n in zip(folders, each)]
                while t != 0:
                    if t == 10:
                        want = [(i, j) for i, c in enumerate(crcs) for j in range(len(c)) if c[j] is None]
                        for (i, j), c in zip(want, r.crcs(len(want))):
                            crcs[i][j] = c
                    else:
                        raise Bad("the archive's list is damaged")
                    t = r.byte()
                subs = [list(zip(s, c)) for s, c in zip(sizes, crcs)]
            else:
                raise Bad("the archive's list is damaged")
        if subs is None:
            subs = [[(d.size(), d.crc)] for d in folders]
        return packs, folders, subs

    def _folder(self, r):
        d, ins, outs = Folder(), 0, 0
        for _ in range(r.count()):
            b = r.byte()
            if b & 0xC0:
                raise Bad("the archive's list is damaged")
            code = r.take(b & 15)
            i, o = (r.count(), r.count()) if b & 16 else (1, 1)
            d.coders.append((code, i, o, r.take(r.num()) if b & 32 else b""))
            ins, outs = ins + i, outs + o
        d.pairs = [(r.num(), r.num()) for _ in range(outs - 1)]
        n = ins - len(d.pairs)
        bound = {i for i, _ in d.pairs}
        d.packed = [i for i in range(ins) if i not in bound] if n == 1 else [r.num() for _ in range(n)]
        if not d.coders or not d.packed:
            raise Bad("the archive's list is damaged")
        return d

    def _header(self, r):
        subs = []
        while (k := r.byte()) != 0:
            if k == 4:
                self.packs, self.folders, subs = self._streams(r)
            elif k == 5:
                n = r.count()
                names, empty, plain = [""] * n, [False] * n, []
                while (t := r.byte()) != 0:
                    x = Bytes(r.take(r.num()))
                    if t == 14:
                        empty = x.bits(n)
                    elif t == 15:
                        plain = x.bits(sum(empty))
                    elif t == 17:
                        if x.byte():
                            raise Bad("the archive's names lie elsewhere: not read")
                        names = x.b[1:].decode("utf-16-le", "replace").split("\0")[:n]
                # the files with contents, in turn, are the folders' pieces
                flat = [(i, s, c) for i, p in enumerate(subs) for s, c in p]
                if len(names) != n or len(flat) != empty.count(False):
                    raise Bad("the archive's list is damaged")
                flat, plain = iter(flat), iter(plain)
                for name, e in zip(names, empty):
                    if e:
                        if next(plain, False):
                            self.files.append((name.replace("\\", "/"), 0, None, None))
                    else:
                        i, s, c = next(flat)
                        self.files.append((name.replace("\\", "/"), s, i, c))
            elif k == 2:                                 # properties of the archive: none is known
                while (t := r.byte()) != 0:
                    r.take(r.num())
            else:
                raise Bad("the archive's list is damaged")

    def _unpacked(self, folder, pack, told=None):
        """The folder's bytes, in pieces."""
        ch = folder.chain()
        ids = [c[0] for c in ch]
        want = folder.size()
        if ids == [COPY]:
            turn = lambda data, room: data
        elif ids == [BZIP2] or ids == [DEFLATE] or ids[0] in (LZMA1, LZMA2):
            if ids == [BZIP2]:
                z = bz2.BZ2Decompressor()
            elif ids == [DEFLATE]:
                z = None
                q = zlib.decompressobj(-15)
            else:
                filters = []
                for code, props, _ in reversed(ch):
                    what = {LZMA1: lzma.FILTER_LZMA1, LZMA2: lzma.FILTER_LZMA2, BCJ: lzma.FILTER_X86, DELTA: lzma.FILTER_DELTA}.get(code)
                    if what is None or (len(ch) > 1 and ids[0] == LZMA1):
                        raise Bad("a compression this reader does not know: " + "+".join(NAMES.get(i, i.hex()) for i in ids))
                    try:
                        filters.append(lzma._decode_filter_properties(what, props))
                    except lzma.LZMAError as e:
                        raise Bad("the archive's list is damaged") from e
                if any(f.get("dict_size", 0) > 1 << 30 for f in filters):
                    raise Bad("this archive needs more memory than a device has")
                z = lzma.LZMADecompressor(lzma.FORMAT_RAW, filters=filters)
            if z is None:
                turn = lambda data, room: q.decompress(q.unconsumed_tail + data, room)
            else:
                turn = lambda data, room: b"" if z.eof else z.decompress(data, room)
        else:
            raise Bad("a compression this reader does not know: " + "+".join(NAMES.get(i, i.hex()) for i in ids))
        at, left = pack
        stuck = 0
        while want:
            # the decoder keeps what it has not used yet: new bytes only when it asks for them
            hungry = ids == [COPY] or (not q.unconsumed_tail if ids == [DEFLATE] else z.needs_input)
            data = b""
            if hungry and left:
                self.f.seek(at)
                data = self.f.read(min(left, STEP // 4))
                if not data:
                    raise Bad("the archive ends too early: a download that stopped half-way?")
                at, left = at + len(data), left - len(data)
            try:
                out = turn(data, min(want, STEP))
            except (lzma.LZMAError, zlib.error, OSError) as e:
                raise Bad("the archive is damaged") from e
            stuck = 0 if out or data else stuck + 1
            if stuck > 2:
                raise Bad("the archive ends too early")
            out = out[:want]
            want -= len(out)
            if out:
                yield out
            if told and data:
                told(len(data))

    def read(self, wanted, told=None):
        """Yields (name, size, pieces) for each file that wanted(name) says yes to. The pieces must be used before the next file.
        Folders without such a file are not unpacked. told(n): n more packed bytes were read."""
        at = 0
        firsts = []
        for d in self.folders:
            firsts.append(at)
            at += len(d.packed)
        for i, d in enumerate(self.folders):
            mine = [(n, s, c) for n, s, k, c in self.files if k == i]
            last = max((j for j, m in enumerate(mine) if wanted(m[0])), default=-1)
            if last < 0:
                continue
            if firsts[i] >= len(self.packs):
                raise Bad("the archive's list is damaged")
            src, rest = self._unpacked(d, self.packs[firsts[i]], told), b""

            def pieces(size, crc):
                nonlocal rest
                sum_ = 0
                while size:
                    x = rest or next(src, b"")
                    if not x:
                        raise Bad("the archive ends too early")
                    x, rest = x[:size], x[size:]
                    size -= len(x)
                    sum_ = zlib.crc32(x, sum_)
                    yield x
                if crc is not None and sum_ != crc:
                    raise Bad("the archive is damaged: a file's sum is wrong")

            for name, size, crc in mine[:last + 1]:
                p = pieces(size, crc)
                if wanted(name):
                    yield name, size, p
                for _ in p:                                  # what was not asked for, or not used up
                    pass
        for name, size, k, _ in self.files:
            if k is None and wanted(name):
                yield name, 0, iter(())


def main():
    with open(sys.argv[1], "rb") as f:
        a = Archive(f)
        for i, d in enumerate(a.folders):
            print(f"folder {i}: {'+'.join(NAMES.get(c[0], c[0].hex()) for c in d.coders)}, {d.size()} bytes")
        for name, size, k, _ in a.files:
            print(f"{size:12} {'-' if k is None else k} {name}")


if __name__ == "__main__":
    main()
