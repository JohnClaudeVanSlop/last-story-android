"""Recompile a symbolised Wii executable to C++.

    python -m wiikit.recomp GAME.elf --out build/recomp [--per-file 8000] [--no-comments]
                                     [--hooks extra-hooks.txt]
                                     [--sel STATIC.sel --rso MODULE.rso ...]

Writes, into --out:
    funcs.h          prototypes of every recompiled entry point
    recomp_NNN.cpp   the functions, split by instruction count
    table.cpp        the sorted address -> function table for indirect calls
    hooks.cpp        the replaceable functions (runtime/hooks.txt and --hooks):
                     a slot the runtime can fill, and the recompiled original
    CMakeLists.txt   the library, the link check, and the runtime targets
    report.txt       units, entries, switch tables, anything not handled
    symbols.tsv      the units, named, in wiikit.dol's --symbols format (for
                     wiiboot --symbols: a stripped executable's names in logs)
    rso.cpp          the RSO modules recompiled with the executable (--rso):
                     their names and virtual addresses, for the runtime

Only symbolised images for now (ELF with .symtab): the symbols give function
boundaries and the hook names. The generated code needs wiikit/runtime/ppc.h.
"""
import argparse
import gc
import os
import struct
import time

from .. import cw
from ..dol import Image
from . import emit as E
from .known import by_hand
from .locals import calling, local
from .program import Program
from . import whole as W

RUNTIME = os.path.normpath(os.path.join(os.path.dirname(__file__), "..", "runtime"))


class Out:
    """A generated file, written only if its content changed: a rebuild after
    a small change (a new hook) recompiles only what it touched."""

    def __init__(self, path):
        self.path, self.parts = path, []

    def write(self, s):
        self.parts.append(s)

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        text = "".join(self.parts)
        try:
            with open(self.path, encoding="utf-8", newline="") as f:
                if f.read() == text:
                    return
        except OSError:
            pass
        with open(self.path, "w", encoding="utf-8", newline="") as f:
            f.write(text)


class FnCtx:
    """Control-flow answers for one entry's body."""

    def __init__(self, prog, entry, entries, module=None):
        self.prog, self.entry, self.entries = prog, entry, entries
        self.unit, _ = prog.body(entry)
        self.tables = prog.tables
        self.module = module              # the RSO module (wiikit.rso.Linked) this code is in

    # In a module, the code is linked at a virtual address and runs wherever
    # the game loaded it (wiikit/rso.py): relocated immediates are read from
    # the loaded code, and a run-time code address is made virtual.
    def relocated_half(self, a):
        m = self.module
        if m is None or a not in m.imm_sites:
            return None
        return f"ld16(g_rso_base[{m.index}] + 0x{a + 2 - m.vbase:X}u)"

    def code_address(self, expr):
        m = self.module
        if m is None:
            return expr
        return f"({expr} - g_rso_base[{m.index}] + 0x{m.vbase:08X}u)"

    # A loop that only reads the small-data area (r13, r2: never hardware)
    # and compares can end only when an interrupt handler changes memory, since
    # one guest thread runs at a time: the SDK's idle loop in SelectThread,
    # spinning on RunQueueBits. Its back-edge waits for the interrupt line.
    IDLE_OPS = {"lwz", "lhz", "lha", "lbz", "cmpi", "cmpli", "cmp", "cmpl", "rlwinm", "ori", "bc"}

    def idle_loop(self, t, src):
        if not hasattr(self, "_ins"):
            self._ins = dict(self.unit.ins)
        body = [self._ins.get(a) for a in range(t, src + 4, 4)]
        if not body or len(body) > 8 or any(i is None or i.op not in self.IDLE_OPS for i in body):
            return False
        if body[-1].op != "bc" or any(i.op == "bc" for i in body[:-1]):
            return False
        if any(i.op == "ori" and (i.f["S"] or i.f["A"] or i.f["uimm"]) for i in body):   # only nop
            return False
        loads = [i for i in body if i.op in ("lwz", "lhz", "lha", "lbz")]
        return bool(loads) and all(i.f["A"] in (2, 13) for i in loads)

    def jump(self, t, src):
        if self.entry <= t < self.unit.end:
            # a backward branch closes a loop: the safe point for interrupts
            if t > src:
                return f"goto L_{t:08X};"
            poll = "PPC_IDLE(c);" if self.idle_loop(t, src) else "PPC_POLL(c);"
            return f"{poll} goto L_{t:08X};"
        if t in self.entries:
            return f"{{ {E.fname(t)}(c); return; }}"
        return f'{{ ppc_unimplemented(c, 0x{t:08X}u, "branch to unknown target"); return; }}'

    def call(self, t):
        if t in self.entries:
            return f"{E.fname(t)}(c);"
        return f'ppc_unimplemented(c, 0x{t:08X}u, "call to unknown target");'


HOOKS_HEAD = """// Replaceable functions. Each has a slot the runtime can fill (ppc_hook);
// an empty slot runs the recompiled original, which stays callable. Also the
// data symbols the runtime looks up by name (ppc_symbol).
#include "funcs.h"

"""


def hook_names(img, files, log=print):
    """({addr: name} of hookable functions, [(name, addr)] of data symbols).

    A hook file lists one function name per line; `@name` asks for a data
    symbol's address instead; `#` starts a comment. Names the executable
    lacks are reported and skipped."""
    by_name = {}
    for s in img.symbols:
        if s.name and s.name not in by_name:
            by_name[s.name] = s
    hooks, syms = {}, []
    for path in files:
        with open(path, encoding="utf-8") as f:
            for line in f:
                name = line.split("#")[0].strip()
                if not name:
                    continue
                data = name.startswith("@")
                name = name.lstrip("@")
                s = by_name.get(name)
                if s is None:
                    log(f"  hook: no symbol {name}")
                elif data:
                    syms.append((name, s.addr))
                else:
                    hooks[s.addr] = name
    return hooks, syms


def resumed(prog, entries, hooks, wanted, comments, log=print):
    """Functions that can be entered after any of their calls, for snapshots
    (runtime/snap.cpp): r_XXXXXXXX(c, pc) goes on at pc, the return address of
    a call, and returns as the function would. Copies: the functions
    themselves stay as they are, and as fast. (code, [(pc, function)])"""
    units, code, table = {}, [], []
    for a in wanted:
        u = prog.unit_at(a)
        if u is None:
            log(f"  resume: no function at {a:08X}")
        else:
            units[u.start] = u
    for e in sorted(units):
        unit, body = prog.body(e)
        fn = FnCtx(prog, e, entries)
        labels = prog.labels(e)
        after = {a + 4 for a, i in body if i.f.get("LK") and i.op in ("b", "bc", "bclr", "bcctr")} & {a for a, _ in body}
        lines = [f"// {cw.demangle(unit.name)}", f"static void r_{e:08X}(PPCContext& c, uint32_t pc) {{", "    switch (pc) {"]
        lines += [f"    case 0x{a:08X}u: goto R_{a:08X};" for a in sorted(after)]
        lines += [f'    default: ppc_unimplemented(c, pc, "no way in"); return;', "    }"]
        for a, ins in body:
            if a in labels:
                lines.append(f"L_{a:08X}:")
            if a in after:
                lines.append(f"R_{a:08X}:")
            try:
                got = E.emit(ins, a, fn)
            except E.Unsupported as ex:
                got = [f'ppc_unimplemented(c, 0x{a:08X}u, "{ex}");']
            lines.extend("    " + x for x in got)
        if not body or not E.terminates(body[-1][1]):
            lines.append("    " + fn.jump(unit.end, unit.end) if unit.end in entries else
                         f'    ppc_unimplemented(c, 0x{unit.end:08X}u, "fell off the end"); return;')
        lines.append("}\n")
        code.append("\n".join(lines))
        table += [(a, e) for a in after]
    return code, sorted(table)


def generate(img, out, per_file=8000, comments=True, hook_files=(), modules=(), log=print, resume=(), keep=True, keep_calling=True, keep_whole=True, called=(), savers=()):
    t0 = time.time()
    prog = Program(img, log=log)
    entries = set(prog.entries)
    hooks, syms = hook_names(img, hook_files, log)
    missing = [a for a in hooks if a not in entries]
    for a in missing:
        log(f"  hook: {hooks.pop(a)} at {a:08X} is not a function entry")
    os.makedirs(out, exist_ok=True)
    unsupported, files, n_ins, n_local = {}, [], 0, 0
    n_calling = 0
    buf, count, idx = [], 0, 0

    def flush():
        nonlocal buf, count, idx
        if not buf:
            return
        name = f"recomp_{idx:03d}.cpp"
        with Out(os.path.join(out, name)) as f:
            f.write('#include "funcs.h"\n\n')
            f.write("\n".join(buf))
        files.append(name)
        buf, count, idx = [], 0, idx + 1

    made, quick, same = [], {}, {}
    last_of = {prog.unit_at(e).start: e for e in prog.entries}           # after this entry a unit's instructions are done with,
    again = {u.start for a in resume if (u := prog.unit_at(a))}          # but for those resumed() writes a second time
    for e in prog.entries:
        unit, body = prog.body(e)
        fn = FnCtx(prog, e, entries, next((m for m in modules if m.contains(e)), None))
        labels = prog.labels(e)
        title = unit.name if e == unit.start else f"{unit.name}+0x{e - unit.start:X}"
        cname = f"orig_{e:08X}" if e in hooks else E.fname(e)
        lines = [f"// {cw.demangle(title)}", f"void {cname}(PPCContext& c) {{"]
        for a, ins in body:
            if a in labels:
                lines.append(f"L_{a:08X}:")
            try:
                code = E.emit(ins, a, fn)
            except E.Unsupported as ex:
                unsupported[str(ex)] = unsupported.get(str(ex), 0) + 1
                code = [f'ppc_unimplemented(c, 0x{a:08X}u, "{ex}");']
            note = f"  // {a:08X} {_text(ins, a)}" if comments else ""
            lines.append("    " + code[0] + note)
            lines.extend("    " + x for x in code[1:])
        last = body[-1][1] if body else None
        if last is None or not E.terminates(last):
            lines.append("    " + fn.jump(unit.end, unit.end) if unit.end in entries else
                         f'    ppc_unimplemented(c, 0x{unit.end:08X}u, "fell off the end"); return;')
        lines.append("}\n")
        if keep and (fast := by_hand([_text(ins, a) for a, ins in body])):
            quick[e] = fast
        made.append((e, cname, [same.setdefault(x, x) for x in lines], len(body)))     # (most lines come many times)
        if last_of[unit.start] == e and unit.start not in again:
            unit.ins = []
    same = None
    whole = None
    if keep and keep_calling and keep_whole and not modules:
        data = {w for s in img.segments if not s.text for (w,) in struct.iter_unpack(">I", s.data[:len(s.data) // 4 * 4])}
        lines, whole = W.build([x[:3] for x in made], data, [s.addr for n in W.SAVERS if (s := img.by_name.get(n))] + list(savers), called, log)
        made = [(*x, n[3]) for x, n in zip(lines, made)]
    made.reverse()
    while made:                           # (each let go once it is written)
        e, cname, lines, n = made.pop()
        if keep:
            own = local(cname, lines, whole.at_return(e) if whole else None)
            if own:
                lines, n_local = own, n_local + 1
            elif keep_calling:
                own = calling(cname, lines, whole, e)
                if own:
                    lines, n_calling = own, n_calling + 1
        if e in quick and own:
            at = next(i for i, x in enumerate(lines) if x.startswith("void ")) + 1
            lines = lines[:at] + ["    " + quick[e]] + lines[at:]
        buf.append("\n".join(lines))
        count += n
        n_ins += n
        if count >= per_file:
            flush()
    flush()

    with Out(os.path.join(out, "funcs.h")) as f:
        f.write("#pragma once\n#include \"ppc.h\"\n\n")
        f.write("extern uint32_t g_rso_base[];   // where each RSO module is loaded (rso.cpp)\n\n")
        for e in prog.entries:
            f.write(f"void {E.fname(e)}(PPCContext& c);\n")
    with Out(os.path.join(out, "table.cpp")) as f:
        f.write('#include "funcs.h"\n#include <cstddef>\n\n')
        f.write("extern const PPCFuncEntry g_ppc_funcs[] = {\n")
        for e in prog.entries:
            f.write(f"    {{0x{e:08X}u, {E.fname(e)}}},\n")
        f.write("};\n")
        f.write(f"extern const size_t g_ppc_nfuncs = {len(prog.entries)};\n")
        # whole.py takes it that no call through a pointer reaches these (ppc_call_indirect looks, with WIIKIT_ICALLS)
        rest = [e for e in prog.entries if whole and e not in whole.taken and e != img.entry]       # (the start: the runtime's call)
        f.write("extern const uint32_t g_ppc_untaken[] = {\n" + "".join(f"    0x{e:08X}u,\n" for e in rest) + "    0u};\n")
        f.write(f"extern const size_t g_ppc_nuntaken = {len(rest)};\n")
    if whole:
        with Out(os.path.join(out, "whole.txt")) as f:
            f.write(whole.table())
    with Out(os.path.join(out, "hooks.cpp")) as f:
        f.write(HOOKS_HEAD)
        for a, name in sorted(hooks.items()):
            f.write(f"// {name}\n"
                    f"void orig_{a:08X}(PPCContext& c);\n"
                    f"static PPCFunc hook_{a:08X};\n"
                    f"void {E.fname(a)}(PPCContext& c) {{ if (hook_{a:08X}) hook_{a:08X}(c); "
                    f"else orig_{a:08X}(c); }}\n\n")
        f.write("extern const PPCHook g_ppc_hooks[] = {\n")
        for a, name in sorted(hooks.items()):
            f.write(f'    {{"{name}", 0x{a:08X}u, orig_{a:08X}, &hook_{a:08X}}},\n')
        f.write("    {nullptr, 0, nullptr, nullptr}\n};\n")
        f.write("extern const PPCSymbol g_ppc_symbols[] = {\n")
        for name, a in syms:
            f.write(f'    {{"{name}", 0x{a:08X}u}},\n')
        f.write("    {nullptr, 0}\n};\n")
    ways, table = resumed(prog, entries, hooks, resume, comments, log)
    with Out(os.path.join(out, "resume.cpp")) as f:
        f.write('#include "funcs.h"\n#include <cstddef>\n\n')
        f.write("\n".join(ways))
        f.write("\nextern const PPCResume g_ppc_resumes[] = {\n")
        for a, e in table:
            f.write(f"    {{0x{a:08X}u, r_{e:08X}}},\n")
        f.write("    {0, nullptr}\n};\n")
        f.write(f"extern const size_t g_ppc_nresumes = {len(table)};\n")
    with Out(os.path.join(out, "symbols.tsv")) as f:
        # the units as wiikit.dol --symbols writes them: names for the
        # runtime's logs (wiiboot --symbols), discovery's and the modules' too
        f.write("addr\tsize\tbind\ttype\tsection\tname\tdemangled\n")
        for u in prog.units:
            f.write(f"{u.start:08x}\t{u.end - u.start}\t1\t2\t.text\t{u.name}\t{cw.demangle(u.name)}\n")
    with Out(os.path.join(out, "rso.cpp")) as f:
        f.write('#include "funcs.h"\n#include <cstddef>\n\n'
                "// The RSO modules recompiled with the executable, at their virtual\n"
                "// addresses (wiikit/rso.py); the runtime fills g_rso_base as the game\n"
                "// links them (runtime/rso.cpp).\n")
        f.write("extern const RsoModule g_rso_modules[] = {\n")
        for m in modules:
            name = m.module.name.replace("\\", "\\\\")
            f.write(f'    {{"{name}", 0x{m.vbase:08X}u, 0x{m.size:X}u}},\n')
        f.write("    {nullptr, 0, 0}\n};\n")
        f.write(f"extern const size_t g_rso_nmodules = {len(modules)};\n")
        f.write(f"uint32_t g_rso_base[{max(1, len(modules))}];\n")
    with Out(os.path.join(out, "CMakeLists.txt")) as f:
        rt = RUNTIME.replace("\\", "/")
        srcs = "\n    ".join(files + ["table.cpp", "hooks.cpp", "resume.cpp", "rso.cpp"])
        f.write(f"""cmake_minimum_required(VERSION 3.20)
project(wiikit_recomp CXX)
set(CMAKE_CXX_STANDARD 20)
set(WIIKIT_RUNTIME "{rt}")
add_library(recomp STATIC
    {srcs})
target_include_directories(recomp PUBLIC ${{WIIKIT_RUNTIME}})
target_compile_options(recomp PRIVATE -Wno-unused-label -Wno-unused-variable)
# the runtime: wiikit_core (memory, dispatch, hooks), and either wiikit_stub
# (no hardware: tests) or wiikit_hw (the Wii replaced: boots the game)
include(${{WIIKIT_RUNTIME}}/runtime.cmake)
add_executable(linkcheck ${{WIIKIT_RUNTIME}}/linkcheck.cpp)
target_link_libraries(linkcheck wiikit_core wiikit_stub recomp)
# a project can add its own targets (tests, the game) with -DWIIKIT_EXTRA=file.cmake
if(DEFINED WIIKIT_EXTRA)
  include(${{WIIKIT_EXTRA}})
endif()
""")
    extra = [e for e in prog.entries if prog.unit_at(e).start != e]
    report = [
        f"units            {len(prog.units)} ({sum(1 for u in prog.units if u.name.startswith('unk_'))} gaps)",
        f"entries          {len(prog.entries)} ({len(extra)} inside units)",
        f"instructions     {n_ins}",
        f"on a copy        {n_local} functions, and {n_calling} that call others (locals.py)",
        f"by hand          {len(quick)} functions (known.py)",
        f"switch tables    {len(prog.tables)} resolved, {prog.unresolved_tables} unresolved",
        f"bad targets      {len(prog.bad_targets)}",
        f"hooks            {len(hooks)} functions, {len(syms)} data symbols",
        f"unsupported      {unsupported or 'none'}",
        f"files            {len(files)}",
        f"time             {time.time() - t0:.1f} s",
    ]
    with open(os.path.join(out, "report.txt"), "w", encoding="utf-8") as f:
        f.write("\n".join(report) + "\n")
        for a, t in prog.bad_targets:
            f.write(f"bad target {a:08X} -> {t:08X}\n")
    log("\n".join(report))


def _text(ins, a):
    from .. import ppc
    return ppc.text(ins, a)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("image")
    ap.add_argument("--out", required=True)
    ap.add_argument("--per-file", type=int, default=8000)
    ap.add_argument("--no-comments", action="store_true")
    ap.add_argument("--hooks", action="append", default=[],
                    help="an extra hook list; the runtime's own (runtime/hooks.txt) is always read")
    ap.add_argument("--sel", metavar="SEL",
                    help="the static module's export list, for --rso: the executable's names "
                         "the modules import")
    ap.add_argument("--rso", action="append", default=[], metavar="RSO",
                    help="an RSO module to recompile with the executable (repeatable; the "
                         "order numbers them)")
    ap.add_argument("--symbols", metavar="TSV",
                    help="names for a stripped executable (addr, ..., name); its functions "
                         "are found by discovery (recomp/discover.py)")
    ap.add_argument("--no-whole", action="store_true", help="each function by itself: everything written back at a call or a return (whole.py)")
    ap.add_argument("--savers", metavar="LIST", help="functions that put the whole context into memory for the same thread to have it back (an address a line)")
    ap.add_argument("--called", metavar="LIST", help="functions the runtime or a game layer calls by their address (an address a line)")
    ap.add_argument("--no-call-locals", action="store_true", help="only functions that call nothing work on a copy")
    ap.add_argument("--no-locals", action="store_true",
                    help="every function works on the context itself (locals.py: those that call nothing work on a copy)")
    ap.add_argument("--resume", metavar="LIST",
                    help="functions that snapshots must be able to go on in (an address a line, anywhere "
                         "in the function; wiiboot's WIIKIT_SNAPCOVER writes what is missing)")
    a = ap.parse_args()
    gc.disable()                          # nothing here goes round in circles: looking for that took a third of the time
    resume = []
    if a.resume:
        with open(a.resume, encoding="utf-8") as f:
            resume = [int(x.split("#")[0], 16) for x in f if x.split("#")[0].strip()]
    def addresses(path):
        if not path:
            return []
        with open(path, encoding="utf-8") as f:
            return [int(x.split("#")[0], 16) for x in f if x.split("#")[0].strip()]
    img = Image(a.image)
    modules, module_names = [], {}
    if a.rso:
        from ..rso import attach
        modules, module_names = attach(img, a.rso, a.sel)
    if not img.functions() or modules:
        from .discover import load_names, symbolise
        names = load_names(a.symbols) if a.symbols else {}
        for v, n in module_names.items():
            names.setdefault(v, n)
        symbolise(img, names)
    generate(img, a.out, a.per_file, not a.no_comments,
             [os.path.join(RUNTIME, "hooks.txt")] + a.hooks, modules, resume=resume, keep=not a.no_locals, keep_calling=not a.no_call_locals, keep_whole=not a.no_whole, called=addresses(a.called), savers=addresses(a.savers))


if __name__ == "__main__":
    main()
