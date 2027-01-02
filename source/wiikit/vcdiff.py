"""VCDIFF differences (RFC 3284) as xdelta3 writes them: old file + difference -> new file.

xdelta3's own additions are read too: a sum (Adler-32) of each window, which is checked, so a wrong old file or a fault here is
found out; its header's text; sections packed with LZMA. Not read: sections packed with DJW or FGK, other code tables.
"""
import lzma
import zlib


class Bad(Exception):
    pass


NOOP, ADD, RUN, COPY = range(4)
NEAR, SAME = 4, 3


def _table():
    """The standard's table: 256 x two instructions of (kind, size, mode); size 0: it follows in the difference."""
    t = [((RUN, 0, 0), None)]
    t += [((ADD, s, 0), None) for s in range(18)]
    for m in range(9):
        t += [((COPY, s, m), None) for s in (0, *range(4, 19))]
    for m in range(6):
        t += [((ADD, a, 0), (COPY, c, m)) for a in range(1, 5) for c in range(4, 7)]
    for m in range(6, 9):
        t += [((ADD, a, 0), (COPY, 4, m)) for a in range(1, 5)]
    t += [((COPY, 4, m), (ADD, 1, 0)) for m in range(9)]
    assert len(t) == 256
    return t


TABLE = _table()


class In:
    """A file, a number or some bytes at a time."""

    def __init__(self, f):
        self.f = f

    def take(self, n):
        b = self.f.read(n)
        if len(b) != n:
            raise Bad("the difference ends too early")
        return b

    def num(self):
        v = 0
        for _ in range(10):
            b = self.take(1)[0]
            v = v << 7 | b & 127
            if b < 128:
                return v
        raise Bad("the difference is damaged")


def _num(b, p):
    v = 0
    while True:
        c = b[p]
        p += 1
        v = v << 7 | c & 127
        if c < 128:
            return v, p


def apply(old, diff, out, told=None, most=1 << 27):
    """old: read and seek; diff: read; out: write, and read and seek if the difference copies from what is already written.
    Gives the new file's size. told(n): n more bytes are written."""
    d = In(diff)
    if d.take(3) != b"\xd6\xc3\xc4" or d.take(1)[0] != 0:
        raise Bad("this is not a VCDIFF difference")
    h = d.take(1)[0]
    second = d.take(1)[0] if h & 1 else 0
    if h & 2 or h & ~7:
        raise Bad("a difference with a code table of its own is not read")
    if second not in (0, 2):
        raise Bad(f"this difference is packed in a way that is not read ({second})")
    if h & 4:
        d.take(d.num())
    unpack = [None] * 3                                          # xdelta3: one LZMA stream for each kind of section, over all windows
    done = 0
    while True:
        first = diff.read(1)
        if not first:
            return done
        win = first[0]
        if win & ~7 or win & 3 == 3:
            raise Bad("the difference is damaged")
        slen, spos = (d.num(), d.num()) if win & 3 else (0, 0)
        d.num()                                                  # the length of all that follows
        tlen, packed = d.num(), d.take(1)[0]
        lens = [d.num() for _ in range(3)]
        want = int.from_bytes(d.take(4), "big") if win & 4 else None
        if tlen > most or max(lens) > most or packed & ~7:
            raise Bad("the difference is damaged")
        sec = []
        for i, n in enumerate(lens):
            b = d.take(n)
            if packed >> i & 1:
                if not second:
                    raise Bad("the difference is damaged")
                size, p = _num(b, 0)
                if size > most:
                    raise Bad("the difference is damaged")
                if unpack[i] is None:
                    unpack[i] = lzma.LZMADecompressor(lzma.FORMAT_XZ)
                try:
                    b = unpack[i].decompress(b[p:], size) if size else b""
                    while len(b) < size and not unpack[i].needs_input:
                        x = unpack[i].decompress(b"", size - len(b))
                        if not x:
                            break
                        b += x
                except (lzma.LZMAError, EOFError) as e:
                    raise Bad("the difference is damaged") from e
                if len(b) != size:
                    raise Bad("the difference is damaged")
            sec.append(b)
        src = out if win & 2 else old
        try:
            t = _window(src if win & 3 else None, spos, slen, tlen, *sec)
        except IndexError as e:
            raise Bad("the difference is damaged") from e
        if want is not None and zlib.adler32(t) != want:
            raise Bad("the result's sum is wrong: this difference is for another file")
        if win & 2:
            out.seek(done)
        out.write(t)
        done += tlen
        if told:
            told(tlen)


def _window(src, spos, slen, tlen, data, inst, addr):
    t = bytearray()
    near, same, turn = [0] * NEAR, [0] * (SAME * 256), 0
    dp = ip = ap = 0
    table = TABLE
    while ip < len(inst):
        pair = table[inst[ip]]
        ip += 1
        for one in pair:
            if one is None:
                break
            kind, size, mode = one
            if not size:
                size, ip = _num(inst, ip)
            if size > tlen - len(t):
                raise Bad("the difference is damaged")
            if kind == ADD:
                if dp + size > len(data):
                    raise Bad("the difference is damaged")
                t += data[dp:dp + size]
                dp += size
            elif kind == RUN:
                t += data[dp:dp + 1] * size
                if dp >= len(data):
                    raise Bad("the difference is damaged")
                dp += 1
            else:
                here = slen + len(t)
                if mode >= 2 + NEAR:
                    a = same[(mode - 2 - NEAR) * 256 + addr[ap]]
                    ap += 1
                else:
                    a, ap = _num(addr, ap)
                    if mode == 1:
                        a = here - a
                    elif mode >= 2:
                        a += near[mode - 2]
                near[turn] = a
                turn = (turn + 1) % NEAR
                same[a % (SAME * 256)] = a
                if not 0 <= a < here:
                    raise Bad("the difference is damaged")
                if a < slen:
                    n = min(size, slen - a)                      # xdelta3 never runs over the source's end; the standard lets it
                    src.seek(spos + a)
                    x = src.read(n)
                    if len(x) != n:
                        raise Bad("the old file is too short: this difference is for another file")
                    t += x
                    a, size = a + n, size - n
                if size:
                    a -= slen
                    while size > 0:                              # it may reach into what it writes itself
                        x = t[a:a + size]
                        t += x
                        size -= len(x)
    if len(t) != tlen:
        raise Bad("the difference is damaged")
    return bytes(t)
