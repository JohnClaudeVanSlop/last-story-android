"""The Japanese voices, out of the player's own copy of the undub patch ("UNDUB patch v1.2" by swosho), a .7z as it was downloaded.

    phone undub SOURCE GAME OUT         SOURCE: packs.py. GAME: the game's unpacked files. OUT: a new folder

Nothing of the archive is ever run: its program PatchIt! and its tools are not even unpacked. Taken are only
    data/UNDUB/files/...                the files that replace one of the game's
    data/movie_xdelta/X.xdelta          differences to movie/X
    data/pack_xdelta/EU/X.xdelta        differences to pack/X   (EU: the European version, the only one this port is for)
    data/preload_xdelta/EU/X.xdelta     differences to preload/X
GAME stays as it is. OUT gets files/... and, last of all, files.txt: "SIZE<TAB>NAME" each, which disc.cpp reads. Without that list
OUT counts as not there. Broken off, it begins anew.
"""
import io
import os
import re
import shutil

from wiikit import sevenz, vcdiff

WHOLE = re.compile(r"(?:^|/)data/UNDUB/files/(.+)$", re.I)
DIFF = re.compile(r"(?:^|/)data/(movie|pack|preload)_xdelta/(?:EU/)?([^/]+)\.xdelta$", re.I)
SAMPLE = ("sound/lastworld.brsar", "sound/LastWorld.rsid.csv", "pack/filesystem.pk", "pack/filesystem.pkh", "preload/boot.pk", "preload/boot.pkh")       # without these it is not that patch


def _stop(s):
    raise SystemExit("wrong: " + s)


def undub(image, game, out, say):
    files = os.path.join(game, "files")
    ours = {}                                                    # as the game writes them, whatever letters the archive uses
    for d, _, fs in os.walk(files):
        rel = os.path.relpath(d, files).replace(os.sep, "/")
        for f in fs:
            n = f if rel == "." else f"{rel}/{f}"
            ours[n.lower()] = n
    try:
        a = image if isinstance(image, sevenz.Archive) else sevenz.Archive(open(image, "rb"))
    except sevenz.Bad as e:
        _stop(str(e))

    def what(name):
        """(the game's file, is it a difference?) or None"""
        if m := WHOLE.search(name):
            return m[1], False
        if (m := DIFF.search(name)) and (m[1].lower() == "movie") == ("/eu/" not in name.lower()) and "/na/" not in name.lower():
            return f"{m[1].lower()}/{m[2]}", True
        return None

    todo, size = {}, {}
    for name, n, _, _ in a.files:
        if w := what(name):
            if w[0].lower() not in ours:
                _stop(f"the patch has a file that this game does not ({w[0][:80]}): it is for another version")
            todo[name] = (ours[w[0].lower()], w[1])
            size[name] = n
    have = {t[0] for t in todo.values()}
    if not todo or any(ours.get(s.lower()) not in have for s in SAMPLE):
        _stop("this is not the undub patch for The Last Story (UNDUB patch v1.2, the .7z as it was downloaded)")
    if len(have) != len(todo):
        _stop("the patch names a file twice")

    # room: the new files are about as long as the old ones
    need = sum(os.path.getsize(os.path.join(files, *t.split("/"))) if x else size[n] for n, (t, x) in todo.items())
    os.makedirs(out, exist_ok=True)
    there = sum(os.path.getsize(os.path.join(d, x)) for d, _, fs in os.walk(out) for x in fs)
    free = shutil.disk_usage(out).free + there
    if free < need * 1.05 + (200 << 20):
        _stop(f"the Japanese voices need {(need * 1.05 + (200 << 20)) / 1e9:.1f} GB, and {free / 1e9:.1f} GB are free")

    lst = os.path.join(out, "files.txt")
    if os.path.exists(lst):
        os.remove(lst)                                           # from here on it is not whole
    goal = sum(s for _, s in a.packs) + need                     # packed bytes read and bytes made, roughly
    done = told = 0

    def each(n):
        nonlocal done, told
        done += n
        if done - told >= 8 << 20:
            told = done
            say(f"undub {min(done, goal)} {goal}")

    made, name = {}, ""
    try:
        for name, n, pieces in a.read(todo.__contains__, each):
            rel, diff = todo[name]
            path = os.path.join(out, "files", *rel.split("/"))
            os.makedirs(os.path.dirname(path), exist_ok=True)
            part = path + ".part" if diff or n > 1 << 20 else path
            if diff:
                if n > 1 << 28:
                    _stop(f"{name[:80]} is too large")
                with open(os.path.join(files, *rel.split("/")), "rb") as old, open(part, "w+b") as new:
                    made[rel] = vcdiff.apply(old, io.BytesIO(b"".join(pieces)), new, each)
            else:
                with open(part, "wb") as new:
                    for x in pieces:
                        new.write(x)
                        each(len(x))
                made[rel] = n
            if part != path:
                os.replace(part, path)
    except (sevenz.Bad, vcdiff.Bad) as e:
        _stop(f"{e} (at {os.path.basename(name) or 'its start'})")
    if len(made) != len(todo):
        _stop("the archive ends too early")
    with open(lst + ".part", "w", encoding="utf-8", newline="") as f:
        f.write("".join(f"{s}\t{n}\n" for n, s in sorted(made.items())))
    os.replace(lst + ".part", lst)
    say(f"undub {goal} {goal}")
    return len(made), sum(made.values())
