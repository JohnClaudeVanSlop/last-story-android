"""What each function reads, writes and leaves to be read, over the whole program.

locals.py lets a function work on a copy of its registers, but knows nothing of
the others: at every call and return it writes back whatever may have changed.
Most of that nobody ever reads - the scratch registers a finished function
leaves behind, the flags of its last comparison. Here it is worked out which:

  reads   what a function (with all it calls) may read before it sets it
  may     what it may write;  must: what it surely has written when it returns
  after   what may still be read when it has returned, by any of its callers

A register is written back at a call only if the callee may read it or it may be
read after the call, and at a return only if it is in `after`; after a call only
what the callee may write is read again. Nothing is assumed from the calling
convention: all of it is read off the code itself.

Calls through a pointer may reach every function whose address is in the
image's data or put together by an instruction pair anywhere (`taken`), and only
these: ppc_call_indirect says so if one ever reaches another (table.cpp's
g_ppc_untaken). What the runtime itself needs of a context at any time is KEEP.
A register that is not written back at a call is dead for a snapshot too: the
functions it goes on in (resume.cpp) read only what may be read after that call.
"""
import collections
import re

from . import locals as L

NAMES = ([f"{k}[{i}]" for k in ("r", "f", "ps1", "cr") for i in range(32)] + [f"gqr[{i}]" for i in range(8)]
         + ["lr", "ctr", "xer_so", "xer_ov", "xer_ca", "xer_bc", "fpscr"])
BIT = {n: 1 << i for i, n in enumerate(NAMES)}
ALL = (1 << len(NAMES)) - 1
R1 = BIT["r[1]"]


def bits(names):
    v = 0
    for x in names:
        v |= BIT[x]
    return v


def regs(v):
    return [n for n in NAMES if v & BIT[n]]


KEEP = bits(["r[1]", "r[2]", "r[13]", "lr", "xer_so", "fpscr"] + [f"gqr[{i}]" for i in range(8)])
# a runtime function in a function's place: what arguments come in, and what it gives back
ARGS = KEEP | bits([f"r[{i}]" for i in range(3, 11)] + [f"{k}[{i}]" for k in ("f", "ps1") for i in range(1, 9)])
RESULT = bits(["r[3]", "r[4]", "f[1]", "ps1[1]"])
SAVED = bits([f"r[{i}]" for i in range(14, 32)] + [f"{k}[{i}]" for k in ("f", "ps1") for i in range(14, 32)] + [f"cr[{i}]" for i in range(8, 20)])
# These put the whole context into memory, for the same thread to have it back:
# what is dead when they are called is dead when it comes back.
SAVERS = ("OSSaveContext", "__OSSaveFPUContext", "OSSaveFPUContext")

L_CR = [bits([f"cr[{4 * k + b}]" for b in range(4)]) for k in range(8)]

_DECL = re.compile(r"\b(double|uint32_t) ((?:\w+ = [^,;(){}]+(?:, )?)+);")
_ROT = re.compile(r"^c\.r\[(\d+)\] = rotl32\(c\.r\[(\d+)\], (\d+)\) & 0x([0-9A-F]+)u;")
_MFCR = re.compile(r"^c\.r\[(\d+)\] = mfcr\(c\);$")
_OUT_IF = re.compile(r"^\{ if \(([^{};]*)\) \{ \{ (f_[0-9A-F]{8}\(c\); return;) \} \} \}$")


def _unused(x):
    """Without the operands an instruction names and does not use."""
    if "(void)" not in x and not x.startswith("{ uint32_t a = "):
        return x
    y = re.sub(r"\(void\)\w+; ?", "", x)
    m = _DECL.search(y)
    if not m:
        return x
    rest = y[:m.start()] + y[m.end():]
    keep = [d for d in m[2].split(", ") if re.search(rf"\b{d.split(' ')[0]}\b", rest)]
    return y[:m.start()] + (f"{m[1]} {', '.join(keep)};" if keep else "") + y[m.end():]


def exact(lines, dead=None):
    """The function's lines, reading only what its instructions use: no unused operands, and of the flags
    (mfcr rN; ... rlwinm rN, rN, ...) only those that are kept.
    dead: where to note (statement, N) if they are kept in another register: right only if rN is not read after it."""
    out = list(lines)
    for i in range(2, len(lines) - 1):
        code, mark, note = lines[i].partition("  // ")
        body = code.strip()
        new = _unused(body) if body != "c.r[0] = c.r[0] | 0x0u;" else "/* nop */"
        m = _MFCR.match(body)
        if m:
            q = None
            for k, y in enumerate(lines[i + 1:-1], i - 1):   # the first that looks at it, if nothing jumps before
                y = y.partition("  // ")[0].strip()
                if y.endswith(":") or re.search(r"\b(?:goto|return|switch)\b|_call_indirect|\bf_[0-9A-F]{8}\(|\bmt\w+\(", y):
                    break
                if f"c.r[{m[1]}]" in y:
                    q = _ROT.match(y)
                    break
            if q and q[2] == m[1] != q[1] and dead is not None:
                dead.append((k, int(m[1])))
            if q and q[2] == m[1] and (q[1] == m[1] or dead is not None):
                n, mask = int(q[3]), int(q[4], 16)
                v = (mask >> n | mask << (32 - n)) & 0xFFFFFFFF
                new = f"c.r[{m[1]}] = " + (" | ".join(f"(uint32_t)c.cr[{b}] << {31 - b}" for b in range(32) if v >> (31 - b) & 1) or "0u") + ";"
        if new != body:
            out[i] = code[:len(code) - len(code.lstrip())] + new + mark + note
    return out


def _saved_flags(code):
    """The flags kept on the stack over a function (mfcr rN; stw rN, X(r1) ... lwz rM, X(r1); mtcrf MASK, rM) are not
    read by it, and not written: for its caller they are as they were. (the code to look at, those flags); the function
    itself stores what it always did."""
    out, kept = code, 0
    for i, x in enumerate(code[:-1]):
        m = _MFCR.match(x)
        s = None
        for at in range(i + 1, min(i + 6, len(code))) if m else ():
            s = re.match(rf"^st32\((\(c\.r\[1\] \+ 0x[0-9A-F]+u\)), c\.r\[{m[1]}\]\);$", code[at])
            if s or not re.match(r"^c\.r\[(?!1\])\d+\] = ", code[at]) or f"c.r[{m[1]}]" in code[at]:
                break
        if not s:
            continue
        rest = [k for k, y in enumerate(code) if s[1] in y and k != at]
        mask = 0
        for k in rest:
            g = re.match(r"^c\.r\[(\d+)\] = ld32\(" + re.escape(s[1]) + r"\);$", code[k])
            sets = []
            for y in code[k + 1:]:
                if g and f"c.r[{g[1]}]" in y:
                    t = re.match(rf"^mtcrf\(c, (0x[0-9A-F]+)u?, c\.r\[{g[1]}\]\);$", y)
                    if t:
                        sets.append(int(t[1], 16))
                        continue
                    if not re.match(rf"^c\.r\[{g[1]}\] = (?!.*c\.r\[{g[1]}\])", y):
                        sets = []
                    break
            if not sets:
                break
            for v in sets:
                mask |= sum(L_CR[k] for k in range(8) if v >> (7 - k) & 1)
        else:
            if rest:
                out = list(out)
                out[i] = f"c.r[{m[1]}] = 0u;"
                kept |= mask
    return out, kept


def _simple(x):
    """For looking only: the machine's own registers are nobody else's, a trap does not come back, an idle wait is a safe point."""
    if "ppc_unimplemented(" in x or "ppc_trap(" in x:
        return ["{ return; }"]
    x = re.sub(r"c\.(?:spr|sr)\[[^\]]*\]|c\.msr|c\.reserve|g_ppc_spr\[[^\]]*\]|g_rso_base\[[^\]]*\]", "s", x)
    x = re.sub(r"^(c\.r\[\d+\]) = ([^;]+); cr0_rc\(c, \1\);", r"\1 = \2; cr0_rc(c, 0u);", x)     # compared once it is set
    x = x.replace("PPC_IDLE(c); goto", "PPC_POLL(c); goto")
    x = re.sub(r"ppc_(?:mtmsr|mtdec)\((?:c, )?(.*)\);", r"(\1);", x)
    x = re.sub(r"ppc_syscall\(c, (0x[0-9A-F]+u?)\)", r"(\1)", x)
    x = re.sub(r"ppc_(?:lc_dma|wpar_write|mttb)\(", "(", x)
    x = re.sub(r"^\{ \{ uint32_t t = c\.lr; (c\.lr = 0x[0-9A-F]+u;) ppc_call_indirect\(c, t\); \} \}$", r"{ { \1 ppc_call_indirect(c, c.ctr); } }", x)
    m = _OUT_IF.match(x)
    if m:                                 # out of the function on a condition: around the jump
        return [f"{{ if (!({m[1]})) {{ goto L_around; }} }}", f"{{ {m[2]} }}", "L_around:"]
    return [x]


def build(funcs, *args, **kw):
    """(the functions made exact, the Program): what exact() took for granted is looked up once all is known."""
    sure = set()
    while True:
        noted, out = {}, []
        for a, cname, lines in funcs:
            d = None if a in sure else []
            out.append((a, cname, exact(lines, d)))
            if d:
                noted[a] = d
        p = Program(out, *args, **kw)
        wrong = {a for a, d in noted.items() if a not in p.fs or len(p.fs[a].kind) != len(next(x[2] for x in out if x[0] == a)) - 3
                 or any(p.fs[a].outs[i] >> n & 1 for i, n in d)}
        if not wrong:
            return out, p
        sure |= wrong


class Func:
    __slots__ = ("name", "code", "kind", "use", "put", "kill", "goes", "comes", "callee", "calls", "reads", "may", "must", "after", "live", "outs", "kept")


class Program:
    def __init__(self, funcs, words, saver_addrs=(), called=(), log=print):
        """funcs: [(address, C name, lines)]; words: the entry addresses found in the image's data;
        called: functions the runtime calls by their address."""
        self.fs, self.wild = {}, {}
        self.savers = set(saver_addrs)
        self._names = {}
        memo = {}
        self._same = {}                   # equal numbers and tuples, kept once: there are millions of them
        for a, cname, lines in funcs:
            f = self._read(cname, [x.partition("  // ")[0].strip() for x in lines[2:-1]], memo)
            if f:
                self.fs[a] = f
            else:
                self.wild[a] = lines
        entries = set(self.fs) | set(self.wild)
        self.taken = set(words) & entries
        for a, cname, lines in funcs:
            self.taken |= self._made(lines, entries)
        self.taken |= set(called) & entries
        self.hooked = {a for a, f in self.fs.items() if f.name.startswith("orig_")}
        self.callers = collections.defaultdict(set)
        for a, f in self.fs.items():
            for i in f.calls:
                if f.callee[i] is not None:
                    self.callers[f.callee[i]].add(a)
        self.any_reads = ARGS
        self.any_after = KEEP | RESULT
        self._summaries()
        self._after(called)
        log(f"  registers over calls: {len(self.fs)} functions read, {len(self.wild)} not; {len(self.taken)} may be called through a pointer; "
            f"after such a call never read: {' '.join(regs(ALL & ~self.any_after)) or 'none'}")

    # ---- reading the code
    def _read(self, cname, code, memo):
        ns = []
        code, kept = _saved_flags(code)
        try:
            for i, x in enumerate(code):
                got = memo.get(x)
                if got is None:
                    got = memo[x] = [L._node(y) for y in _simple(x)]
                if len(got) == 3 and got[2].text == "L_around:":
                    a, b, _ = got
                    ns += [L._Node("branch", ("", a.text[1], f"L_a{i}"), a.use, a.put, to=[f"L_a{i}"]), b, L._Node("label", f"L_a{i}:")]
                else:
                    ns += got
        except L._Unknown:
            return None
        at = {x.text[:-1]: i for i, x in enumerate(ns) if x.kind == "label"}
        if not ns or any(t not in at for x in ns for t in x.to) or ns[-1].next:
            return None
        f = Func()
        f.name, f.code = cname, None
        f.kind = [x.kind for x in ns]
        one = self._same.setdefault
        f.use, f.put, f.kill = ([one(v, v) for v in (bits(getattr(x, k)) for x in ns)] for k in ("use", "put", "kill"))
        f.goes = [one(g, g) for g in (tuple(at[t] for t in x.to) + ((i + 1,) if x.next else ()) for i, x in enumerate(ns))]
        comes = [[] for _ in ns]
        for i, g in enumerate(f.goes):
            for k in g:
                comes[k].append(i)
        f.comes = [one(g, g) for g in map(tuple, comes)]
        f.callee = [None] * len(ns)
        for i, x in enumerate(ns):
            c = x.text[1] if x.kind == "call" else x.text if x.kind == "tail" else None
            f.callee[i] = int(c[2:], 16) if c else None
        f.calls = [i for i, k in enumerate(f.kind) if k in ("call", "tail", "switch")]
        f.reads, f.may, f.must, f.after, f.kept = 0, 0, ALL, KEEP, kept
        return f

    @staticmethod
    def _made(lines, entries):
        """Entry addresses an instruction pair in this function could make: any high half with any low one."""
        text = "\n".join(x.partition("  // ")[0] for x in lines[2:-1])
        high = {int(m, 16) for m in re.findall(r"\b0x([0-9A-F]{4}0000)u", text)}
        got = {v for v in (int(m, 16) for m in re.findall(r"\b0x([0-9A-F]{8})u", re.sub(r"c\.lr = 0x[0-9A-F]+u;|case 0x[0-9A-F]+u", "", text))) if v in entries}
        if high:
            for lo in {int(m, 16) for m in re.findall(r"\b0x([0-9A-F]{1,8})u", text)}:
                got |= {v for v in ((h + lo) & 0xFFFFFFFF for h in high) if v in entries}
        return got

    # ---- what a call does
    def summary(self, c):
        """(reads, may write, surely writes) of a call; None: through a pointer."""
        if c is None:
            return self.any_reads, ALL, 0
        if c in self.savers:
            return ARGS | SAVED, ALL, 0
        f = self.fs.get(c)
        if f is None:
            return ALL, ALL, 0
        if c in self.hooked:
            return f.reads | ARGS, ALL, 0
        return f.reads, f.may, f.must

    def _fix(self, look, field, todo=None):
        todo = collections.deque(todo if todo is not None else self.fs)
        waiting = set(todo)
        while todo:
            a = todo.popleft()
            waiting.discard(a)
            f = self.fs[a]
            v = look(f)
            if v != getattr(f, field):
                setattr(f, field, v)
                for c in self.callers[a]:
                    if c not in waiting:
                        waiting.add(c)
                        todo.append(c)

    def _look_may(self, f):
        v = f.may
        for p in f.put:
            v |= p
        for i in f.calls:
            v |= self.summary(f.callee[i])[1]
        return v

    def _look_must(self, f):
        n = len(f.kind)
        got, seen, todo, res = [ALL] * n, [False] * n, [0], ALL
        got[0], seen[0] = 0, True
        while todo:
            i = todo.pop()
            v = got[i] | f.kill[i]
            if f.kind[i] == "call":
                v |= self.summary(f.callee[i])[2]
            for j in f.goes[i]:
                w = got[j] & v if seen[j] else v
                if not seen[j] or w != got[j]:
                    seen[j], got[j] = True, w
                    todo.append(j)
        for i, k in enumerate(f.kind):
            if seen[i]:
                if k in ("return", "leave"):
                    res &= got[i]
                elif k == "tail":
                    res &= got[i] | self.summary(f.callee[i])[2]
                elif k == "switch":
                    res &= got[i]
        return res & ~f.kept

    def _flow(self, f, after):
        """live before each statement, and after it, with `after` read once the function has returned"""
        n = len(f.kind)
        live, outs, todo = [0] * n, [0] * n, list(range(n))
        while todo:
            i = todo.pop()
            k = f.kind[i]
            v = 0
            for j in f.goes[i]:
                v |= live[j]
            outs[i] = v
            if k == "call":
                r, _, m = self.summary(f.callee[i])
                v = ((v & ~m) | r) & ~f.kill[i] | f.use[i]
            elif k in ("tail", "switch"):
                r, _, m = self.summary(f.callee[i])
                v |= r | (after & ~m) | f.use[i]
            elif k == "return":
                v = after
            elif k == "leave":
                v |= after | f.use[i]
            else:
                v = v & ~f.kill[i] | f.use[i]
            if v | live[i] != live[i]:
                live[i] |= v
                todo.extend(f.comes[i])
        return live, outs

    def _summaries(self):
        self._fix(self._look_may, "may")
        self._fix(self._look_must, "must")
        while True:
            self._fix(lambda f: self._flow(f, 0)[0][0], "reads")
            v = self.any_reads
            for a in self.taken:
                v |= self.summary(a)[0]
            if v == self.any_reads:
                return
            self.any_reads = v

    def _after(self, called):
        one = self._same.setdefault
        todo, waiting = collections.deque(self.fs), set(self.fs)

        def again(a):
            if a not in waiting:
                waiting.add(a)
                todo.append(a)

        def give(c, v):
            if c is None:
                if v | self.any_after != self.any_after:
                    self.any_after |= v
                    for a in self.taken:
                        if a in self.fs:
                            give(a, self.any_after)
            elif c in self.fs and self.fs[c].after | v != self.fs[c].after:
                self.fs[c].after |= v
                again(c)

        for a in self.taken:
            give(a, self.any_after)
        for a in self.hooked:
            give(a, KEEP | RESULT | SAVED)
        for lines in self.wild.values():                  # not understood: it may read everything
            for m in re.findall(r"\bf_([0-9A-F]{8})\(", "\n".join(lines)):
                give(int(m, 16), ALL)
            if "ppc_call_indirect" in "\n".join(lines):
                give(None, ALL)
        while todo:
            a = todo.popleft()
            waiting.discard(a)
            f = self.fs[a]
            f.live, f.outs = ([one(v, v) for v in x] for x in self._flow(f, f.after))
            for i in f.calls:
                v = f.outs[i] if f.kind[i] == "call" else f.after
                give(f.callee[i], v)
                if f.callee[i] in self.hooked:            # what is there instead may call others through a pointer
                    give(None, v)

    # ---- for locals.py: names, as it wants them
    KEEP = KEEP

    def names(self, v):
        got = self._names.get(v)
        if got is None:
            got = self._names[v] = frozenset(regs(v))
        return got

    def at_return(self, a):
        f = self.fs.get(a)
        return self.names(f.after) if f else None

    def table(self):
        """A line for each function: address, and what it reads, may write, surely writes and leaves to be read, as
        numbers in the order of NAMES. For the function test (tools/mathtest.cpp)."""
        out = [f"any {self.any_reads:X} {ALL:X} 0 {self.any_after:X}\n"]
        for a in sorted(set(self.fs) | set(self.wild)):
            out.append(f"{a:08X} " + " ".join(f"{v:X}" for v in self.summary(a)) + f" {self.fs[a].after if a in self.fs else ALL:X}\n")
        return "".join(out)
