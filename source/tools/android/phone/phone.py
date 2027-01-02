"""What the device does with the player's disc copy before the compiler's turn (Maker.java runs it).

    IMAGE: a .rvz or .wia of the European disc; "-": what stdin is open on (the app hands it over so: no path to it is needed)
    phone check IMAGE                    is it the right disc?  -> "disc SLSP01 0" or a line "wrong: ..."
    phone unpack IMAGE OUT PART OF       the game's files, one PART of OF by size (several at a time: they do not meet)
    phone translate OUT SRC              OUT/sys/main.dol -> the C++ files
    phone look, undub, hdtex             the player's downloads: the undub patch and a texture pack (packs.py)

Lines for the app go to stdout; a file that is there with its full size is not written again: broken off, it goes on.
"""
import hashlib
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))


# On Android this Python writes into the system's log, as it is no program of its own: the app never heard how far we are or what is wrong (to 0.5.0)
if os.environ.get("KIT"):
    sys.stdout = open(1, "w", buffering=1, encoding="utf-8", errors="replace", closefd=False)
    sys.stderr = open(2, "w", buffering=1, encoding="utf-8", errors="replace", closefd=False)


def say(s):
    print(s, flush=True)


class Given:
    """The file behind stdin. Several of us have it open as one: so nobody moves its place, each reads where it wants."""

    def __init__(self):
        self.pos, self.size = 0, os.fstat(0).st_size

    def seek(self, off, whence=0):
        self.pos = (0, self.pos, self.size)[whence] + off
        return self.pos

    def tell(self):
        return self.pos

    def read(self, n=-1):
        n, out = self.size - self.pos if n < 0 else n, []
        while n > 0 and (x := os.pread(0, min(n, 1 << 24), self.pos)):
            out.append(x)
            self.pos += len(x)
            n -= len(x)
        return b"".join(out)

    def close(self):
        pass

    def __enter__(self):
        return self

    def __exit__(self, *_):
        pass


def opened(image):
    from wiikit import disc, rvz
    if image == "-":
        disc.open = rvz.open = lambda path, mode: Given()
    d = disc.open_disc(image)
    h = disc.header(d)
    if not h["wii"] or h["game_id"] != "SLSP01":
        raise SystemExit(f"wrong: this is not the European disc SLSP01 ({h['game_id']!r})")
    return disc.open_partition(image)


def program(p):
    b = p.boot()
    data = p.read(b["dol"], p.dol_size(b["dol"]))
    with open(os.path.join(HERE, "maindol.sha256")) as f:
        if hashlib.sha256(data).hexdigest() != f.read().strip():
            raise SystemExit("wrong: the game's program on this copy is another one: a changed or damaged copy")
    return b, data


def put(path, blocks, size, each=None):
    if size <= 1 << 20:
        # a small one: at once under its name, as renaming is what an SD card takes longest for; what an earlier try left is looked into, not only measured
        x = b"".join(blocks)
        if len(x) != size:
            raise SystemExit(f"wrong: the copy ends too early at {os.path.basename(path)}")
        same = False
        if os.path.exists(path) and os.path.getsize(path) == size:
            with open(path, "rb") as f:
                same = f.read() == x
        if not same:
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "wb") as f:
                f.write(x)
        if each:
            each(size)
        return
    if os.path.exists(path) and os.path.getsize(path) == size:
        if each:
            each(size)
        return
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path + ".part", "wb") as f:
        for x in blocks:
            f.write(x)
            if each:
                each(len(x))
        if f.tell() != size:
            raise SystemExit(f"wrong: the copy ends too early at {os.path.basename(path)}")
    os.replace(path + ".part", path)


def unpack(image, out, part, of):
    d, p = opened(image)
    if part == 0:
        b, dol = program(p)
        for name, x in (("boot.bin", b["raw"]), ("bi2.bin", p.read(0x440, 0x2000)), ("fst.bin", p.read(b["fst"], b["fst_size"])), ("main.dol", dol)):
            put(os.path.join(out, "sys", name), [x], len(x))
        app = p.read(0x2440, 0x20)
        app = p.read(0x2440, 0x20 + int.from_bytes(app[0x14:0x18], "big") + int.from_bytes(app[0x18:0x1C], "big"))
        d.seek(0)
        head = d.read(0x100)
        d.seek(0x4E000)
        few = {"sys/apploader.img": app, "disc/header.bin": head, "disc/region.bin": d.read(0x20), "ticket.bin": p.ticket, "tmd.bin": p.tmd}
        for n, x in few.items():
            put(os.path.join(out, *n.split("/")), [x], len(x))
        # what must be there, for the app to look at before each start
        todo = os.path.join(out, "..", "game-files.txt")
        with open(todo + ".part", "w", encoding="utf-8", newline="") as f:
            name = os.path.basename(os.path.normpath(out))
            f.write("".join(f"{os.path.getsize(os.path.join(out, *n.split(chr(47))))}\t{name}/{n}\n" for n in ("sys/boot.bin", "sys/bi2.bin", "sys/fst.bin", "sys/main.dol", *few)))
            f.write("".join(f"{size}\t{name}/files/{rel}\n" for rel, _, size in sorted(p.files())))
        os.replace(todo + ".part", todo)
    files = sorted(p.files(), key=lambda f: f[1])             # as they lie on the disc: each piece is unpacked once
    EACH = 400000                                             # each of the 12,900 files counts for some bytes more: a card takes long for the tiny ones
    total = sum(f[2] + EACH for f in files)
    lo, hi, at, mine = total * part // of, total * (part + 1) // of, 0, []
    for f in files:
        if lo <= at < hi or (at == total and part == of - 1):
            mine.append(f)
        at += f[2] + EACH
    # how far it is, also within a film of hundreds of MB
    goal, done, told = sum(f[2] + EACH for f in mine), 0, 0

    def each(n):
        nonlocal done, told
        done += n
        if done - told >= 16 << 20:
            told = done
            say(f"unpacked {part} {done} {goal}")

    for rel, off, size in mine:
        if rel.startswith("/") or ".." in rel.split("/"):
            raise SystemExit("wrong: a file name that leads out of the folder")
        step = 1 << 20
        put(os.path.join(out, "files", *rel.split("/")), (p.read(off + k, min(step, size - k)) for k in range(0, size, step)), size, each)
        each(EACH)
    say(f"unpacked {part} {goal} {goal}")


def translate(out, src):
    from wiikit.recomp import __main__ as m
    k = lambda n: os.path.join(HERE, n)
    sys.argv = ["recomp", os.path.join(out, "sys", "main.dol"), "--out", src, "--symbols", k("names.tsv"), "--hooks", k("tls-hooks.txt"),
                "--resume", k("resume.txt"), "--called", k("called.txt"), "--savers", k("savers.txt")]
    m.main()
    # true 60: the listed instructions changed in what was just written (off, they give the same numbers)
    import runpy
    os.environ["T60_SRC"] = os.environ["T60_DST"] = os.path.abspath(src)
    sys.argv = ["patch60"]
    runpy.run_path(k("true60/patch60.py"), run_name="__main__")


def main():
    a = sys.argv[1:]
    if a[:1] == ["check"]:
        d, p = opened(a[1])
        program(p)
        say("disc SLSP01 0")
    elif a[:1] == ["unpack"]:
        unpack(a[1], a[2], int(a[3]), int(a[4]))
    elif a[:1] in (["look"], ["undub"], ["hdtex"]):
        import packs
        packs.main(a, say)
    elif a[:1] == ["translate"]:
        translate(a[1], a[2])
    else:
        raise SystemExit(__doc__)


if __name__ == "__main__":
    main()
