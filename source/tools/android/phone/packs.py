"""The player's folder with what they downloaded: the undub patch, a texture pack, or both, as the files came (.7z, .7z.001 and so on). Nothing
has to be unpacked or joined; which is which is seen by what is inside, not by the names.

    SOURCE: a folder; or "@LIST" from the app: LIST holds "SIZE<TAB>NAME" each, and the bytes are asked for on stdout, "want NUMBER FROM LENGTH",
    and come on stdin. (A program started on Android has no right of its own to the files behind a folder the player chose.)
    phone look SOURCE                   -> "found undub", "found hdtex COUNT BYTES", or "wrong: ..."
    phone undub SOURCE GAME OUT         undub.py
    phone hdtex SOURCE OUT              the pictures into OUT/NAME.dds, and last OUT/files.txt: "SIZE<TAB>NAME" each
Each picture is taken once; what is in a patch archive goes before the large one. Broken off, hdtex goes on with what is missing.
"""
import hashlib
import os
import re
import shutil
import sys

from wiikit import sevenz

PICTURE = re.compile(r"(?:^|/)(tex1_[0-9A-Za-z_$]{5,120})\.dds$", re.I)
FEW = 50                                                         # so few are only a patch


def _stop(s):
    raise SystemExit("wrong: " + s)


class Joined:
    """Several pieces as one file. read_at(k, off, n): bytes of piece k."""

    def __init__(self, pieces, read_at):
        self.pieces, self.read_at, self.pos = pieces, read_at, 0     # (key, size) each
        self.size = sum(s for _, s in pieces)
        self.at, self.have = 0, b""

    def seek(self, off, whence=0):
        self.pos = (0, self.pos, self.size)[whence] + off
        return self.pos

    def tell(self):
        return self.pos

    def _one(self, n):
        if not self.at <= self.pos < self.at + len(self.have):
            first = 0
            for key, size in self.pieces:
                if self.pos < first + size:
                    self.at, self.have = self.pos, self.read_at(key, self.pos - first, min(2 << 20, first + size - self.pos))
                    break
                first += size
            else:
                return b""
        k = self.pos - self.at
        x = self.have[k:k + n]
        self.pos += len(x)
        return x

    def read(self, n=-1):
        n = self.size - self.pos if n < 0 else n
        out = []
        while n > 0 and (x := self._one(n)):
            out.append(x)
            n -= len(x)
        return out[0] if len(out) == 1 else b"".join(out)


def _files(source, say):
    """(name, size) of each file, and how to read them"""
    if source.startswith("@"):
        with open(source[1:], encoding="utf-8") as f:
            rows = [x.split("\t", 1) for x in f.read().split("\n") if "\t" in x]
        given = open(0, "rb", buffering=0, closefd=False)

        def read_at(k, off, n):
            say(f"want {k} {off} {n}")
            out = []
            while n and (x := given.read(n)):
                out.append(x)
                n -= len(x)
            if n:
                _stop("a file could not be read")
            return b"".join(out)
        return [(n, int(s)) for s, n in rows], read_at
    one = os.path.isfile(source)
    where = os.path.dirname(source) if one else source
    names = [os.path.basename(source)] if one else sorted(os.listdir(where))
    rows = [(n, os.path.getsize(os.path.join(where, n))) for n in names if os.path.isfile(os.path.join(where, n))]

    def read_at(k, off, n):
        with open(os.path.join(where, rows[k][0]), "rb") as f:
            f.seek(off)
            return f.read(n)
    return rows, read_at


def look(source, say):
    """{"undub": archive, "hdtex": [archives, a patch last]}"""
    rows, read_at = _files(source, say)
    sets, lone = {}, []
    for k, (name, size) in enumerate(rows):
        if m := re.search(r"^(.*\.7z)\.(\d{3})$", name, re.I):
            sets.setdefault(m[1], {})[int(m[2])] = (k, size)
        elif name.lower().endswith(".7z"):
            lone.append((name, [(k, size)]))
    found, bad, png = {}, [], 0
    for name, parts in sets.items():
        gone = [i for i in range(1, max(parts) + 1) if i not in parts]
        if gone:
            bad.append(f"{name}.{gone[0]:03} is missing")
        else:
            lone.append((name, [parts[i] for i in sorted(parts)]))
    for name, pieces in sorted(lone, key=lambda x: (bool(re.search("patch", x[0].rsplit("/", 1)[-1], re.I)), x[0].lower())):
        try:
            a = sevenz.Archive(Joined(pieces, read_at))
        except sevenz.Bad as e:
            bad.append(f"{name}: {e}")
            continue
        if any(re.search(r"(?:^|/)data/UNDUB/files/", f[0], re.I) for f in a.files):
            found.setdefault("undub", a)
        elif any(PICTURE.search(f[0]) for f in a.files):
            found.setdefault("hdtex", []).append(a)
        else:
            png += any(re.search(r"(?:^|/)tex1_[^/]*\.png$", f[0], re.I) for f in a.files)
    if "hdtex" in found and len(pictures(found["hdtex"])) < FEW:
        del found["hdtex"]
        bad.append("of the texture pack only a small part is there: its large files are missing")
    if png and "hdtex" not in found:
        bad.append("the texture pack is the one with PNG files: the one with DDS files is needed")
    return found, bad


def pictures(archives):
    """NAME -> (which archive, its name there, size, sum). A later archive goes before an earlier one; within one the first counts."""
    all_ = {}
    for k, a in enumerate(archives):
        mine = {}
        for f in a.files:
            if (m := PICTURE.search(f[0])) and 128 < f[1] < 512 << 20:
                mine.setdefault(m[1].lower(), (k, f[0], f[1], f[3]))
        all_.update(mine)
    return all_


def hdtex(archives, out, say):
    todo = pictures(archives)
    lst, whose = os.path.join(out, "files.txt"), os.path.join(out, "from.txt")
    stamp = hashlib.sha256(repr(sorted(todo.items())).encode()).hexdigest() + "\n"
    os.makedirs(out, exist_ok=True)
    if os.path.exists(lst):
        os.remove(lst)                                           # from here on it is not whole
    same = False
    if os.path.exists(whose):
        with open(whose, encoding="utf-8") as f:
            same = f.read() == stamp
    for n in os.listdir(out):                                    # of another pack, or half a file: only names made here
        if re.fullmatch(r"tex1_[0-9a-z_$]+\.dds(\.part)?", n) and (not same or n.endswith(".part") or n[:-4] not in todo):
            os.remove(os.path.join(out, n))
    with open(whose, "w", encoding="utf-8", newline="") as f:
        f.write(stamp)
    path = lambda n: os.path.join(out, n + ".dds")
    left = {n: t for n, t in todo.items() if not (os.path.exists(path(n)) and os.path.getsize(path(n)) == t[2])}
    need, free = sum(t[2] for t in left.values()) + (300 << 20), shutil.disk_usage(out).free
    if free < need:
        _stop(f"the HD textures need {need / 1e9:.1f} GB, and {free / 1e9:.1f} GB are free")
    work = [{t[1]: n for n, t in left.items() if t[0] == k} for k in range(len(archives))]
    goal = max(1, sum(s for a, w in zip(archives, work) if w for _, s in a.packs))
    done = told = 0

    def each(n):
        nonlocal done, told
        done += n
        if done - told >= 16 << 20:
            told = done
            say(f"hdtex {min(done, goal)} {goal}")

    name = ""
    try:
        for a, w in zip(archives, work):
            took = set()
            for name, _, pieces in a.read(w.__contains__, each) if w else ():
                if name in took:
                    continue
                took.add(name)
                with open(path(w[name]) + ".part", "wb") as f:
                    for x in pieces:
                        f.write(x)
                os.replace(path(w[name]) + ".part", path(w[name]))
    except sevenz.Bad as e:
        _stop(f"{e} (at {os.path.basename(name) or 'its start'})")
    for n, t in todo.items():
        if not os.path.exists(path(n)) or os.path.getsize(path(n)) != t[2]:
            _stop("the archive ends too early")
    with open(lst + ".part", "w", encoding="utf-8", newline="") as f:
        f.write("".join(f"{t[2]}\t{n}.dds\n" for n, t in sorted(todo.items())))
    os.replace(lst + ".part", lst)
    say(f"hdtex {goal} {goal}")
    return len(todo), sum(t[2] for t in todo.values())


def main(a, say):
    found, bad = look(a[1], say)
    if a[0] == "look":
        if "undub" in found:
            say("found undub")
        if "hdtex" in found:
            p = pictures(found["hdtex"])
            say(f"found hdtex {len(p)} {sum(t[2] for t in p.values())}")
        for b in bad:
            say("odd " + b)
        return
    if a[0] not in found:
        _stop("; ".join(bad) or ("the undub patch" if a[0] == "undub" else "the texture pack") + " is not in this folder")
    if a[0] == "undub":
        import undub
        n, size = undub.undub(found["undub"], a[2], a[3], say)
        say(f"undubbed {n} files, {size >> 20} MB")
    else:
        n, size = hdtex(found["hdtex"], a[2], say)
        say(f"{n} pictures, {size >> 20} MB")
