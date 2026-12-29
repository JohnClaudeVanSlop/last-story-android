"""Functions that call nothing keep their registers in locals.

In recompiled code every register lives in the PPCContext, and a compiler must
write each one back before any store to the guest's memory and read it again
after: the store might have changed it. A function that calls nothing can work
on a copy instead, of the registers it names, and write back what it may have
changed: the compiler then keeps them in the processor's own registers.

Two things still see the real context while such a function runs. At a loop's
safe point an interrupt may be taken: the copy is written back before and read
again after. And a store to the hardware may take one (a full FIFO): the
handler builds its stack frame below r1, so r1 is always written through.
"""
import re

# what else touches the context or needs it: such a function stays as it is
_KNOWN = {"cr_set", "cr_cmp_s", "cr_cmp_u", "cr0_rc", "cr1_rc", "mfcr", "mtcrf", "mfxer", "mtxer", "add_ca", "set_ov",
          "sraw", "fp_single", "fcmp", "fctiw_bits", "mtfsf", "psq_load", "psq_store", "ps_set", "PPC_POLL"}
_NEVER = re.compile(r"\bppc_(?!dcbz\b|timebase\b)\w+\(|g_ppc_spr|g_rso_base|PPC_IDLE|c\.(?:sr|spr|msr|reserve)\b|\b(?:f|orig)_[0-9A-F]{8}\(")
_HELPER = re.compile(r"\b(\w+)\(c[,)]")
_XER = re.compile(r"c\.xer|\b(?:cr_cmp_[su]|cr0_rc|add_ca|sraw|set_ov|mfxer|mtxer)\(c")
_XER_SET = re.compile(r"c\.xer_\w+ = |\b(?:add_ca|sraw|set_ov|mtxer)\(c")
_FPSCR = re.compile(r"c\.fpscr|\b(?:fcmp|cr1_rc|mtfsf|fctiw_bits)\(c")


def local(cname, lines, after=None):
    """The function's lines (its head, statements, "}") on a copy of its registers, or None.
    after: the registers that may be read when it has returned (whole.py), if that is known."""
    head, code = lines[1], [x.split("  // ")[0] for x in lines[2:-1]]
    text = "\n".join(code)
    if len(code) < 6 or _NEVER.search(text) or not set(_HELPER.findall(text)) <= _KNOWN:
        return None
    use = {(k, int(n)) for k, n in re.findall(r"c\.(r|f|ps1|cr|gqr)\[(\d+)\]", text)}
    put = {(k, int(n)) for k, n in re.findall(r"c\.(r|f|ps1|cr|gqr)\[(\d+)\] = ", text)}
    if len(re.findall(r"c\.(?:r|f|ps1|cr|gqr)\[", text)) != len(re.findall(r"c\.(?:r|f|ps1|cr|gqr)\[\d+\]", text)):
        return None                       # a register by a number known only at run time
    for name, n in re.findall(r"\b(fp_single|psq_load|psq_store|ps_set)\(c, (\d+)", text):
        both = {("f", int(n)), ("ps1", int(n))}
        use |= both
        if name != "psq_store":
            put |= both
    n_psq = len(re.findall(r"\bpsq_(?:load|store)\(c", text))
    gqr = re.findall(r"\bpsq_(?:load|store)\(c, \d+, ea, \d+, (\d+)\)", text)
    if len(gqr) != n_psq:
        return None
    use |= {("gqr", int(n)) for n in gqr}
    fields = {int(n) for n in re.findall(r"\b(?:cr_set|cr_cmp_s|cr_cmp_u|fcmp)\(c, (\d+)", text)}
    if len(re.findall(r"\b(?:cr_set|cr_cmp_s|cr_cmp_u|fcmp)\(c, ", text)) != len(re.findall(r"\b(?:cr_set|cr_cmp_s|cr_cmp_u|fcmp)\(c, \d+", text)):
        return None
    if "cr0_rc(c" in text:
        fields.add(0)
    if "cr1_rc(c" in text:
        fields.add(1)
    if re.search(r"\bmfcr\(c|\bmtcrf\(c", text):
        fields |= set(range(8))
    for k in fields:
        use |= {("cr", 4 * k + b) for b in range(4)}
        put |= {("cr", 4 * k + b) for b in range(4)}
    use |= put
    names = lambda s: [f"{k}[{n}]" for k, n in sorted(s)]
    whole_in, whole_out = [], []
    for reg in ("lr", "ctr"):
        if re.search(rf"c\.{reg}\b", text):
            whole_in.append(reg)
            if re.search(rf"c\.{reg}(?: = |--)", text):
                whole_out.append(reg)
    if _XER.search(text):
        whole_in += ["xer_so", "xer_ov", "xer_ca", "xer_bc"]
        if _XER_SET.search(text):
            whole_out += ["xer_so", "xer_ov", "xer_ca", "xer_bc"]
    if _FPSCR.search(text):
        whole_in.append("fpscr")
        whole_out.append("fpscr")
    tag = cname.replace("orig_", "o_")
    copy = lambda a, b, regs: " ".join(f"{a}.{x} = {b}.{x};" for x in regs)
    left = "".join(f"g.{x} = c.{x}; " for x in names(put) + whole_out if after is None or x in after)
    body = []
    for x in lines[2:-1]:
        x = re.sub(r"(c\.r\[1\] = [^;]+;)", r"\1 g.r[1] = c.r[1];", x)
        x = x.replace("return;", f"{{ out_{tag}(c, g); return; }}" if after is None else f"{{ {left}return; }}")
        body.append(x.replace("PPC_POLL(c);", f"PPC_POLL_LOCAL(out_{tag}(c, g), g, in_{tag}(c, g));"))
    # (the statements stay in the function itself: a recorded run, -fprofile-instr-use, knows it by its shape)
    return [lines[0],
            f"static PPC_INLINE void in_{tag}(PPCContext& c, const PPCContext& g) {{ {copy('c', 'g', names(use) + whole_in)} }}",
            f"static PPC_INLINE void out_{tag}(const PPCContext& c, PPCContext& g) {{ {copy('g', 'c', names(put) + whole_out)} }}",
            head.replace("PPCContext& c", "PPCContext& g"), f"    PPCContext c; in_{tag}(c, g);"] + body + ["}\n"]

# ---- functions that call others ----------------------------------------------------------------
#
# These work on a copy too. The context itself must hold what it always held
# whenever somebody else may look: at a call, at a safe point that is taken,
# and at a return. There every register that may have changed since it was
# last written back is written back; after a call, and after a safe point,
# the registers still needed are read again (all of them, also those a callee
# keeps by convention: nothing is assumed about the callee, and what is known of
# it, whole.py has read off its code). Which these are
# comes from the function's own flow, worked out here statement by statement:
#
#   dirty  forwards: may have changed since the context was last up to date
#   live   backwards: may be read before it is set; being written back counts
#          as read, so nothing is ever written back that was not read or set
#
# A statement of a kind not known here: the function stays as it is.

_CR = lambda k: {f"cr[{4 * k + b}]" for b in range(4)}
_XERS = {"xer_so", "xer_ov", "xer_ca", "xer_bc"}
_FIELD = re.compile(r"\bc\.(?:(r|f|ps1|cr|gqr)\[(\d+)\]|(lr|ctr|xer_so|xer_ov|xer_ca|xer_bc|fpscr)\b)( [|&]?= |--)?")
_CALLS = re.compile(r"\b(\w+)\(c([,)])(?: (?:(\d+)|(0x[0-9A-F]+)u?)\b)?")
_GOTO = re.compile(r"^goto (L_\w+);$")
_POLL = re.compile(r"^PPC_POLL\(c\); goto (L_\w+);$")
_BRANCH = re.compile(r"^\{ (c\.ctr--; )?if \(([^{};]*)\) \{ (PPC_POLL\(c\); )?goto (L_\w+); \} \}$")
_LEAVE = re.compile(r"^\{ (c\.ctr--; )?if \(([^{};]*)\) return; \}$")
_CALL = re.compile(r"^(c\.lr = 0x[0-9A-F]+u;) (f_[0-9A-F]{8})\(c\);$")
_ICALL = re.compile(r"^\{ \{ (c\.lr = 0x[0-9A-F]+u;) ppc_call_indirect\(c, c\.ctr\); \} \}$")
_TAIL = re.compile(r"^\{ (f_[0-9A-F]{8})\(c\); return; \}$")
_ITAIL = re.compile(r"^\{ \{ ppc_call_indirect\(c, c\.ctr\); return; \} \}$")
_SWITCH = re.compile(r"^switch \(c\.ctr\) \{ ((?:case 0x[0-9A-F]+u: goto L_\w+; )+)default: ppc_call_indirect\(c, c\.ctr\); return; \}$")
_LABEL = re.compile(r"^(L_\w+):$")
_CONTROL = re.compile(r"\b(?:goto|return|switch|case|for|while|do|PPC_\w+|(?:f|orig|h|r)_[0-9A-F]{8})\b(?!\()|\bPPC_(?:POLL|IDLE)|\b(?:f|orig|h|r)_[0-9A-F]{8}\(")
_OK = re.compile(r"\bppc_(?!dcbz\b|timebase\b|mfdec\b)\w+|g_ppc_spr|g_rso_base")


class _Unknown(Exception):
    pass


def _touched(text):
    """(read, set, surely set) of a statement without calls or jumps."""
    use, put, plain = set(), set(), set()
    n = 0
    for m in _FIELD.finditer(text):
        n += 1
        x = f"{m[1]}[{int(m[2])}]" if m[1] else m[3]
        if m[4] == " = ":
            put.add(x); plain.add(x)
        elif m[4]:
            use.add(x); put.add(x)
        else:
            use.add(x)
    if n != len(re.findall(r"\bc\.", text)):
        raise _Unknown(text)              # a register by a number known only at run time, or one of the machine's
    seen = 0
    for m in _CALLS.finditer(text):
        seen += 1
        name, k = m[1], int(m[3]) if m[3] else None
        sure, maybe = set(), set()
        if name in ("cr_set", "cr_cmp_s", "cr_cmp_u", "fcmp", "fp_single", "ps_set", "psq_load", "psq_store") and k is None:
            raise _Unknown(text)
        if name == "cr_set":
            sure = _CR(k)
        elif name in ("cr_cmp_s", "cr_cmp_u"):
            use.add("xer_so"); sure = _CR(k)
        elif name == "cr0_rc":
            use.add("xer_so"); sure = _CR(0)
        elif name == "cr1_rc":
            use.add("fpscr"); sure = _CR(1)
        elif name == "mfcr":
            for f in range(8):
                use |= _CR(f)
        elif name == "mtcrf":
            for f in range(8):
                maybe |= _CR(f)
        elif name == "mfxer":
            use |= _XERS
        elif name == "mtxer":
            sure = _XERS
        elif name in ("add_ca", "sraw"):
            sure = {"xer_ca"}
        elif name == "set_ov":
            maybe = {"xer_ov", "xer_so"}
        elif name == "fcmp":
            use.add("fpscr"); sure = _CR(k) | {"fpscr"}
        elif name == "fctiw_bits":
            use.add("fpscr")
        elif name == "mtfsf":
            use.add("fpscr"); sure = {"fpscr"}
        elif name in ("fp_single", "ps_set"):
            sure = {f"f[{k}]", f"ps1[{k}]"}
        elif name in ("psq_load", "psq_store"):
            g = re.search(rf"\b{name}\(c, {k}, ea, \d+, (\d+)\)", text)
            if not g or len(re.findall(rf"\b{name}\(c", text)) != 1:
                raise _Unknown(text)
            use.add(f"gqr[{int(g[1])}]")
            if name == "psq_load":
                sure = {f"f[{k}]", f"ps1[{k}]"}
            else:
                use |= {f"f[{k}]", f"ps1[{k}]"}
        else:
            raise _Unknown(text)
        put |= sure | maybe
        plain |= sure
    if seen != len(re.findall(r"\bc\b(?!\.)", text)):
        raise _Unknown(text)              # the context handed on in some other way
    if "if (" in text:
        plain = set()
    if "r[1]" in put and not re.search(r"c\.r\[1\] = [^;]+;", text):
        raise _Unknown(text)
    return use, put, plain


class _Node:
    __slots__ = ("kind", "text", "use", "put", "kill", "to", "next", "dirty", "live", "out")

    def __init__(self, kind, text, use=(), put=(), kill=(), to=(), falls=True):
        self.kind, self.text, self.use, self.put, self.kill = kind, text, set(use), set(put), set(kill)
        self.to, self.next = list(to), falls      # labels it may jump to; whether it goes on with the next statement
        self.dirty, self.live, self.out = set(), set(), set()


def _node(x):
    m = _LABEL.match(x)
    if m:
        return _Node("label", x)
    if x == "{ return; }":
        return _Node("return", x, falls=False)
    m = _CALL.match(x) or _ICALL.match(x)
    if m:
        ind = x[0] == "{"
        return _Node("call", (m[1], None if ind else m[2]), {"ctr"} if ind else (), {"lr"}, {"lr"})
    m = _TAIL.match(x)
    if m or _ITAIL.match(x):
        return _Node("tail", m[1] if m else None, () if m else {"ctr"}, falls=False)
    m = _GOTO.match(x)
    if m:
        return _Node("goto", x, to=[m[1]], falls=False)
    m = _POLL.match(x)
    if m:
        return _Node("poll", ("", None, m[1]), to=[m[1]], falls=False)
    m = _BRANCH.match(x) or _LEAVE.match(x)
    if m:
        use, put, _ = _touched((m[1] or "") + m[2])
        if put - {"ctr"}:
            raise _Unknown(x)
        if len(m.groups()) == 2:
            return _Node("leave", (m[1] or "", m[2]), use, put)
        return _Node("poll" if m[3] else "branch", (m[1] or "", m[2], m[4]), use, put, to=[m[4]])
    m = _SWITCH.match(x)
    if m:
        return _Node("switch", m[1], {"ctr"}, to=re.findall(r"goto (L_\w+);", m[1]), falls=False)
    if _CONTROL.search(x) or _OK.search(x):
        raise _Unknown(x)
    return _Node("plain", x, *_touched(x))


def _order(names):
    return sorted(names, key=lambda x: (re.sub(r"\[.*", "", x), int(re.search(r"\[(\d+)", x)[1]) if "[" in x else 0))


def calling(cname, lines, whole=None, addr=None):
    """The same for a function that calls others, or None. whole: what the others read and write (whole.py); without it
    everything is written back at a call or a return, and read again."""
    code = [x.split("  // ")[0].strip() for x in lines[2:-1]]
    if len(code) < 6:
        return None
    try:
        nodes = [_node(x) for x in code]
    except _Unknown:
        return None
    at = {x.text[:-1]: i for i, x in enumerate(nodes) if x.kind == "label"}
    n = len(nodes)
    if any(t not in at for x in nodes for t in x.to) or nodes[-1].next:
        return None
    goes = [[at[t] for t in x.to] + ([i + 1] if x.next else []) for i, x in enumerate(nodes)]
    # what a call, a jump out and a return need written back, and what may be other after a call
    own = whole.fs.get(addr) if whole else None
    if own and len(own.kind) != n:
        own = None
    names = whole.names if own else None
    need, may = [None] * n, [None] * n
    for i, x in enumerate(nodes):
        if not own:
            continue
        if x.kind == "call":
            r, w, _ = whole.summary(own.callee[i])
            need[i], may[i] = names(r | own.outs[i] | whole.KEEP), names(w)
        elif x.kind in ("tail", "switch"):
            r, _, m = whole.summary(own.callee[i])
            need[i] = names(r | own.after & ~m | whole.KEEP)
        elif x.kind in ("return", "leave"):
            need[i] = names(own.after)
    # dirty: what may differ from the context when a statement begins (r1 is always written through)
    todo = list(range(n))
    reached = [False] * n
    reached[0] = True
    todo = [0]
    while todo:
        i = todo.pop()
        x = nodes[i]
        after = set() if x.kind == "call" else x.dirty | (x.put - {"r[1]"})
        for k in goes[i]:
            if not reached[k] or not after <= nodes[k].dirty:
                reached[k] = True
                nodes[k].dirty |= after
                todo.append(k)
    # live: what must be in the copy when a statement begins; out: when it is over (the taken branch's, at a safe point)
    comes = [[] for _ in range(n)]
    for i in range(n):
        for k in goes[i]:
            comes[k].append(i)
    todo = list(range(n))
    while todo:
        i = todo.pop()
        x = nodes[i]
        out = set().union(*(nodes[k].live for k in goes[i]))
        back = x.dirty | (x.put - {"r[1]"}) if x.kind in ("call", "tail", "poll", "return", "leave", "switch") else set()
        if need[i] is not None:
            back = back & need[i]
        if x.kind == "call":
            live = ((back | (out - may[i] if may[i] is not None else set())) - x.kill) | x.use
        else:
            live = ((out | back) - x.kill) | x.use
        x.out = out
        if not live <= x.live:
            x.live |= live
            todo.extend(comes[i])
    put = lambda names: "".join(f"g.{x} = c.{x}; " for x in _order(names))
    get = lambda names: "".join(f"c.{x} = g.{x}; " for x in _order(names))
    body = []
    for i, x in enumerate(nodes):
        dirty = x.dirty | (x.put - {"r[1]"})
        if need[i] is not None:
            dirty = dirty & need[i]
        if x.kind == "plain":
            s = re.sub(r"(c\.r\[1\] = [^;]+;)", r"\1 g.r[1] = c.r[1];", x.text)
        elif x.kind == "return":
            s = f"{{ {put(dirty)}return; }}"
        elif x.kind == "leave":
            s = f"{{ {x.text[0]}if ({x.text[1]}) {{ {put(dirty)}return; }} }}"
        elif x.kind == "call":
            call = f"{x.text[1]}(g);" if x.text[1] else "ppc_call_indirect(g, c.ctr);"
            s = f"{{ {x.text[0]} {put(dirty)}{call} {get(x.out if may[i] is None else x.out & may[i])}}}"
        elif x.kind == "tail":
            s = f"{{ {put(dirty)}{x.text + '(g);' if x.text else 'ppc_call_indirect(g, c.ctr);'} return; }}"
        elif x.kind == "switch":
            s = f"switch (c.ctr) {{ {x.text}default: {put(dirty)}ppc_call_indirect(g, c.ctr); return; }}"
        elif x.kind == "poll":
            pre, cond, label = x.text
            poll = f"PPC_POLL_LOCAL({put(dirty)}, g, {get(nodes[at[label]].live)}); goto {label};"
            s = f"{{ {pre}if ({cond}) {{ {poll} }} }}" if cond else poll
        elif x.kind == "branch":
            s = f"{{ {x.text[0]}if ({x.text[1]}) {{ goto {x.text[2]}; }} }}"
        else:
            s = x.text
        note = lines[2 + i].split("  // ")
        body.append("    " * (x.kind != "label") + s + (f"  // {note[1]}" if len(note) > 1 else ""))
    first = get(nodes[0].live)
    return [lines[0], lines[1].replace("PPCContext& c", "PPCContext& g"), f"    PPCContext c; {first}".rstrip()] + body + ["}\n"]
