"""The licences of everything the app without the game carries that is not ours: notices.py DEB_DIR SDL_LICENSE OUT

The texts come out of the packages themselves; a package without one stops the build.
"""
import io
import os
import re
import sys
import tarfile

PARTS = [("Clang, LLD, LLVM, libc++", "libllvm", "LICENSE.TXT", ""),
         ("Python", "python", "LICENSE", ""),
         ("libandroid-support", "libandroid-support", "LICENSE.txt", ""),
         ("libffi", "libffi", "copyright", ""),
         ("libxml2", "libxml2", "copyright", ""),
         ("zlib", "zlib", "copyright", ""),
         ("bzip2", "libbz2", "copyright", ""),
         ("liblzma (XZ Utils)", "liblzma", "COPYING", "Only the library is here, not the programs."),
         ("libiconv", "libiconv", None, "A library of its own file, unchanged, under the GNU Lesser General Public License 2.1 (text at the end). Its source: https://ftp.gnu.org/pub/gnu/libiconv/ ; built by the recipe of https://github.com/termux/termux-packages (packages/libiconv)."),
         ("Zstandard", "zstd", None, "Used under its BSD licence.")]
ZSTD = """Copyright (c) Meta Platforms, Inc. and affiliates. All rights reserved.

Redistribution and use in source and binary forms, with or without modification, are permitted provided that the following conditions are met:

 * Redistributions of source code must retain the above copyright notice, this list of conditions and the following disclaimer.
 * Redistributions in binary form must reproduce the above copyright notice, this list of conditions and the following disclaimer in the documentation and/or other materials provided with the distribution.
 * Neither the name Facebook, nor Meta, nor the names of its contributors may be used to endorse or promote products derived from this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE."""


def package(path):
    b, at, out = open(path, "rb").read(), 8, {}
    while at < len(b):
        name, size = b[at:at + 16].decode().strip().rstrip("/"), int(b[at + 48:at + 58])
        if name.startswith(("control.tar", "data.tar")):
            with tarfile.open(fileobj=io.BytesIO(b[at + 60:at + 60 + size]), mode="r:*") as t:
                for m in t:
                    f = m.name.rsplit("/", 1)[-1]
                    if m.isfile() and (f == "control" or "/share/doc/" in m.name):
                        out[f] = t.extractfile(m).read().decode("utf-8", "replace")
        at += 60 + size + (size & 1)
    return out


def main(debs, sdl, out):
    here = os.path.dirname(os.path.abspath(__file__))
    mit = open(os.path.join(here, "..", "..", "..", "LICENSE"), encoding="utf-8").read()
    s = ["The Last Story port. Not made, supported or approved by Nintendo or Mistwalker. The app holds none of the game's code, pictures, music or text.\n",
         "== The port and wiikit ==\n" + mit.strip(), "== SDL ==\n" + open(sdl, encoding="utf-8").read().strip(),
         "== libadrenotools, liblinkernsbypass ==\nhttps://github.com/bylaws/libadrenotools , https://github.com/bylaws/liblinkernsbypass ; the part that loads a graphics driver of the player's own, changed.\n" + open(os.path.join(here, "..", "driver", "LICENSE"), encoding="utf-8").read().strip(),
         "The parts below are built by the Termux project (https://termux.dev) and taken over unchanged."]
    for title, deb, text, note in PARTS:
        p = package(os.path.join(debs, deb + ".deb"))
        c = p["control"]
        got = lambda k: (re.search(rf"^{k}: (.*)$", c, re.M) or [0, "?"])[1]
        body = p[text] if text else ZSTD if deb == "zstd" else ""
        s.append(f"== {title} {got('Version')} ==\n{got('Homepage')}\n{note}\n{body.strip()}".replace("\n\n\n", "\n\n"))
    apache = package(os.path.join(debs, "libllvm.deb"))["LICENSE.TXT"].split("====\n", 1)[1]
    s.append("== The two system fonts ==\nfont_western.bin and font_japanese.bin, taken over unchanged from the Dolphin emulator, which made them out of Droid Sans.\nCopyright 2006-2014, Google Corporation\n\n" + apache[apache.index(" Apache License\n"):apache.index("END OF TERMS")].strip())
    s.append("== GNU Lesser General Public License 2.1 ==\n" + package(os.path.join(debs, "liblzma.deb"))["COPYING.LGPLv2.1"].strip())
    with open(out, "w", encoding="utf-8", newline="") as f:
        f.write("\n\n\n".join(s) + "\n")


main(*sys.argv[1:4])
