"""Makes the 60-step code from the normal generated code: port/build/recomp -> port/build/recomp60, only the listed instructions changed.

true60/patches.tsv: ADDRESS <tab> KIND <tab> why
  len     a value read is multiplied by the step's length (1 at 30 steps a second, 0.5 at 60)
  amount  a fixed whole-number step counts only on every second step
  amountn:K the same from the count K on: the counts before it are not time but places in a doing, each one step long
  amountc the same, written with the carry (addic, addic.)
  amounth a fixed even number counts at every step, half of it (2 a step: 1 at 60)
  mid     a count slowed by 'amount' that is read as a place on a way: half a count further on the step between
  whole   a fixed float amount added (the constant loaded here) counts only on every second step
  half    a fixed float amount added (the constant loaded here, or the result of this product or quotient) is multiplied by the step's length
  share   a share per step (the constant loaded here) becomes 1 - (1 - k)^length
  sharea  the same, the share worked out before: the first number of 'share x way + old' (fmadds)
  nth     one N-th of what is left, N counted down (amount): the quotient becomes 1 / 2N, on the step between 1 / (2N + 1), N one less by then
  ray     a call that asks how far a way (three numbers at register 6) is free: the way x the length
  vadd:N  a call that adds a stored speed to a place (sum at register 3, the place at register N): the way x the length
  again   the call that sets one of the scripts' variables: raised by a few at every step, it is raised at whole steps only (t60_again, tls.cpp)
  again:OP the same, where OP says which of the commands it is (1 adds, 2 takes away): a number simply put into the variable is no counting
  asks    the scripts' question "is variable N equal to V" begins: what is asked is kept for 'asked'
  asked   its answer: a variable that counts time stands at each number for two steps, and is equal to it only on the first (t60_asked, tls.cpp)
  holdv:N a call that writes a place by chance (three numbers at register 3): the step between gets the one of the whole step before it, kept for the object in register N
  keep    a factor per step (the constant loaded here) becomes k^length
  keepc   the same, for the second number of this product
  rela:K  the first number of this addition goes with a share of K, and is made smaller as that share is
  rate    the steps a second, read where the speeds are kept per 1/30 s: 30 on half steps too
  rel:K   a number that goes with a share of K is made smaller as that share is
  events  a comparison with a number drawn anew at every step ("count < chance: not yet"): on the step between it is smaller, or the draws are twice as many
  eventr  the same for "every N-th count": a remainder that is 0 (sub.)
  x:K     a value read is multiplied by K on half steps only
  suma    an addition's first number (sumb: the second) is multiplied by the step's length: x + rate
  every2  a call made only on every second step (what it does stays at 30)
  effstep a call that moves effects on by one step past the library's own clock; effwhole: one that runs them ahead by whole steps; effrun:N the one or the other, as register N says how many steps (t60.h, t60_eff)
  hold    a random number: the step between uses the one of the whole step before it
  onceA   'is the animation before picture N + 1' (after 'is it at N'): never on the step between, or what happens there would happen twice (onceB: the numbers the other way round)
  mark    a call of the main loop: what it costs is counted (TLS_COST)
  rnd     the random number: who asks is counted (TLS_RAND)
  draw    a model is drawn: the first and the last of a step split its cost into the game and the drawing (TLS_COST)
  unlen   a product whose second number holds the length already, and must not: divided by it
  event   a comparison of a counter with a number: on the step between it is not equal, or what happens at that count would happen twice
At 30 (g_len 1, g_tick on) every one of them gives the very same number as before.
"""
import time, re, sys, os, shutil, collections
HERE = os.path.dirname(os.path.abspath(__file__)); PORT = os.path.normpath(os.path.join(HERE, "..", ".."))
SRC, DST = os.environ.get("T60_SRC") or os.path.join(PORT, "build", "recomp"), os.path.join(PORT, "build", os.environ.get("T60_DST", "recomp60"))
want = {}
TALLY = os.environ.get("T60_TALLY")               # a build only to measure: tls.cpp notes in which steps each slowed count runs (tally.py reads it)
for l in open(os.path.join(HERE, "patches.tsv")):
    p = l.rstrip("\n").split("\t")
    if len(p) >= 2 and re.fullmatch("[0-9A-F]{8}", p[0]):
        if p[0] in want and want[p[0]] != p[1]: sys.exit(f"{p[0]}: two kinds")
        want[p[0]] = p[1]
MORE = set(open(os.path.join(PORT, "build", "true60", "addone.txt")).read().split()) if TALLY == "2" else set()      # every other "stored number + 1 or - 1" of the game (addone.py)
READ = set()
MARKS = set(open(os.path.join(PORT, "build", "true60", "marks.txt")).read().split()) if TALLY == "4" else set()      # marks.py: all of interest, corrected or not
LEAVE = set(os.environ.get("T60_LEAVE", "").split())      # corrections left out, to try the tests themselves
if TALLY == "3":                                 # which of the places found by reading (readlist.py) run at all
    import readlist; READ = set(readlist.read()[0])
os.makedirs(DST, exist_ok=True)
done, bad, changed = collections.Counter(), [], 0
at = re.compile(r"// ([0-9A-F]{8}) (.*)$")
FN = {"whole": "t60_whole", "len": "t60_len", "half": "t60_part", "share": "t60_share", "keep": "t60_keep"}
def put(p, s):
    for n in range(200):                     # the compiler may be reading it
        try: open(p, "w", newline="").write(s); return
        except OSError: time.sleep(0.5)
    sys.exit(p)


names = []
for name in sorted(os.listdir(SRC)):
    s = open(os.path.join(SRC, name), newline="").read()
    if name.startswith("recomp_"):
        out = s.split("\n")
        for n, l in enumerate(out):
            m = at.search(l)
            if m and m.group(1) in MORE and m.group(1) not in want: out[n] = f"    {{ void t60_tally(uint32_t); t60_tally(0x{m.group(1)}u); }}" + l
            if m and TALLY == "4" and m.group(1) == "80395848": out[n] = "    { void t60_place(PPCContext&); t60_place(c); }" + l          # TLS_ENEMY (probe.cpp)
            if m and TALLY == "4" and m.group(1) == "805A5374": out[n] = "    { void t60_figure(PPCContext&); t60_figure(g); }" + l
            if m and TALLY == "4" and m.group(1) == "8020924C": out[n] = "    { uint32_t t60_other(uint32_t, uint32_t); c.r[3] = t60_other(c.r[3], g.r[13]); }" + l
            if m and m.group(1) in MARKS and (m.group(1) not in want or m.group(1) in LEAVE): out[n] = f"    {{ void t60_tally(uint32_t); t60_tally(0x{m.group(1)}u); }}" + l
            if not m or m.group(1) not in want or m.group(1) in LEAVE: continue
            a, kind = m.group(1), want[m.group(1)]
            if kind in FN:
                new = l.replace("double v = (double)as_f32(ld32(ea));", f"double v = {FN[kind]}((double)as_f32(ld32(ea)));")
                if new == l:                     # not a value read: the result of a product, a quotient or a copy
                    new = re.sub(r"fp_single\(c, (\d+), [^;]*\);", lambda r: f"fp_single(c, {r[1]}, {FN[kind]}({r[0][r[0].index(',', 13) + 2:-2]}));", l, count=1)
                    new = re.sub(r"(double b = c\.f\[\d+\]; c\.f\[\d+\] = )b;", rf"\1{FN[kind]}(b);", new, count=1)
            elif kind.startswith("rel:"): new = l.replace("double v = (double)as_f32(ld32(ea));", f"double v = t60_rel((double)as_f32(ld32(ea)), {kind[4:]});")
            elif kind.startswith("x:"): new = l.replace("double v = (double)as_f32(ld32(ea));", f"double v = t60_x((double)as_f32(ld32(ea)), {float(kind[2:])});")
            elif kind == "rate": new = re.sub(r"(c\.r\[\d+\] = )(ld32\(.*\));  //", r"\1t60_rate(\2);  //", l, count=1)
            elif kind == "amount": new = re.sub(r"(c\.r\[\d+\] = c\.r\[\d+\] \+ )(0x[0-9A-F]+u);", r"\1t60_count(\2);", l, count=1)
            elif kind.startswith("amountn:"): new = re.sub(r"c\.r\[(\d+)\] = c\.r\[(\d+)\] \+ (0x[0-9A-F]+u);", rf"c.r[\1] = c.r[\2] + ((int32_t)c.r[\2] >= {int(kind[8:])} ? t60_count(\3) : \3);", l, count=1)
            elif kind.startswith("amountw:"): end, less = kind[8:].split(":"); new = re.sub(r"c\.r\[(\d+)\] = c\.r\[(\d+)\] \+ (0x[0-9A-F]+u);", rf"c.r[\1] = c.r[\2] + (c.r[\2] - (c.r[{end}] - {less}) < 2 ? \3 : t60_count(\3));", l, count=1)      # a clock that waits by being set back: whole steps at its two waiting places
            elif kind in ("suma", "sumb"): v = kind[3]; new = re.sub(rf"([, ]){v} = (c\.f\[\d+\])([,;])", rf"\1{v} = t60_len(\2)\3", l, count=1)
            elif kind == "keepc": new = re.sub(r"cc = (c\.f\[\d+\]);", r"cc = t60_keep(\1);", l, count=1)
            elif kind.startswith("rela:"): new = re.sub(r"a = (c\.f\[\d+\]),", rf"a = t60_rel(\1, {float(kind[5:])}),", l, count=1)
            elif kind == "sharea": new = re.sub(r"a = (c\.f\[\d+\]),", r"a = t60_share(\1),", l, count=1)
            elif kind == "nth": new = re.sub(r"b = (c\.f\[\d+\]);", r"b = t60_nth(\1);", l, count=1)
            elif kind.startswith("vadd:"): new = re.sub(r"(f_[0-9A-F]{8}\(g\);)", rf"{{ t60_vadd v_(c.r[3], c.r[{kind[5:]}]); \1 }}", l, count=1)
            elif kind == "again": new = re.sub(r"(f_([0-9A-F]{8})\(g\);)", lambda r: f"{{ bool t60_again(uint32_t, uint32_t, uint32_t, bool); if (!t60_again(g.r[3], g.r[4], g.r[5], {str(r[2] == '80370320').lower()})) {r[1]} }}", l, count=1)
            elif kind.startswith("again:"): new = re.sub(r"(f_([0-9A-F]{8})\(g\);)", lambda r: f"{{ bool t60_again(uint32_t, uint32_t, uint32_t, bool); void t60_put(uint32_t, uint32_t, uint32_t, bool); const uint32_t op_ = {kind[6:]}, k_ = {int(r[2] == '80370320')}; if ((op_ != 1 && op_ != 2) || !t60_again(g.r[3], g.r[4], g.r[5], k_)) {{ t60_put(g.r[4], g.r[5], op_, k_); {r[1]} }} }}", l, count=1)
            elif kind == "asks": new = "    { void t60_asks(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t); t60_asks(c.r[3], c.r[4], c.r[5], c.r[6], c.r[7], c.r[8], (uint32_t)c.lr); }" + l
            elif kind == "asked": new = re.sub(r"  // " + a, "  { uint32_t t60_asked(uint32_t); c.r[0] = t60_asked(c.r[0]); }  // " + a, l, count=1)
            elif kind == "ray": new = re.sub(r"^(\s*)\{ c\.lr = ", r"\1t60_vec(c.r[6]); { c.lr = ", l, count=1)
            elif kind.startswith("holdv:"): new = re.sub(r"(f_[0-9A-F]{8}\(g\);)", rf"{{ void t60_holdv(uint32_t, uint32_t, uint32_t); const uint32_t p_ = g.r[3]; \1 t60_holdv(0x{a}u, c.r[{kind[6:]}], p_); }}", l, count=1)
            elif kind == "every2": new = re.sub(r"(f_[0-9A-F]{8}\(g\);)", r"if (g_t60_tick) \1", l, count=1)      # only the call itself: the registers are handed over and taken back all the same, the next call counts on it (30 Dec: the sound loader read to a wrong place)
            elif kind in ("effstep", "effwhole"): new = re.sub(r"^(\s*)\{ c\.lr = ", rf"\1{{ t60_eff e_(g, {str(kind == 'effwhole').lower()}); c.lr = ", l, count=1)
            elif kind.startswith("effrun:"): new = re.sub(r"^(\s*)\{ c\.lr = ", rf"\1{{ t60_eff e_(g, c.r[{kind[7:]}] > 1); c.lr = ", l, count=1)
            elif kind == "hold": new = re.sub(r"  // " + a, r"  c.r[3] = t60_hold(0x" + a + r"u, c.r[3]);  // " + a, l, count=1)
            elif kind in ("onceA", "onceB"): new = l.replace(";  // " + a, f"; t60_past(c, 0, {int(kind == 'onceB')});  // {a}", 1)
            elif kind == "mark": new = re.sub(r"^(\s*)\{ c\.lr = ", rf"\1t60_mark(0x{a}u); {{ c.lr = ", l, count=1)
            elif kind == "rnd": new = "    { void t60_rand(uint32_t); t60_rand(g.lr); }" + l
            elif kind == "draw": new = re.sub(r"^(\s*)\{ c\.lr = ", r"\1t60_draw(); { c.lr = ", l, count=1)
            elif kind == "unlen": new = l.replace("a * cc", "a * (cc / g_t60_len)", 1)
            elif kind == "amounth": new = re.sub(r"(c\.r\[\d+\] = c\.r\[\d+\] \+ )(0x[0-9A-F]+u);", r"\1t60_cpart(\2);", l, count=1)
            elif kind == "mid": new = re.sub(r"fp_single\(c, (\d+), (a - b)\);", r"fp_single(c, \1, t60_mid(\2));", l, count=1)
            elif kind == "amountc": new = re.sub(r"(add_ca\(c, c\.r\[\d+\], )(0x[0-9A-F]+u)(, 0\);)", r"\1t60_count(\2)\3", l, count=1)
            elif kind == "eventl": new = re.sub(r"(cr_cmp_[su]\(c, (\d), [^;]*\);)", lambda m: m.group(1) + f" if (!g_t60_tick) {{ c.cr[{int(m.group(2)) * 4}] = 0; c.cr[{int(m.group(2)) * 4 + 1}] = 1; }}", l, count=1)
            elif kind == "events": new = re.sub(r"(cr_cmp_[su]\(c, (\d), [^;]*\);)", lambda m: m.group(1) + f" if (!g_t60_tick) {{ c.cr[{int(m.group(2)) * 4}] = 1; c.cr[{int(m.group(2)) * 4 + 1}] = 0; }}", l, count=1)
            elif kind == "event": new = re.sub(r"(cr_cmp_[su]\(c, (\d), [^;]*\);)", r"\1 t60_event(c, \2);", l, count=1)
            elif kind == "eventr": new = l.replace("cr0_rc(c, r);", "cr0_rc(c, r); t60_event(c, 0);", 1)
            else: sys.exit(f"{a}: {kind}?")
            if new != l and (a in MARKS if TALLY == "4" else a in READ if TALLY == "3" else TALLY and kind in ("amount", "amountc")): new = f"    {{ void t60_tally(uint32_t); t60_tally(0x{a}u); }}" + new
            if new == l: bad.append((a, kind, l.strip()[:150]))
            else: out[n] = new; done[a] += 1
        s = "\n".join(out)
    p = os.path.join(DST, name)
    if not os.path.exists(p) or open(p, newline="").read() != s: put(p, s); changed += 1; names.append(name[:-4])
miss = [a for a in want if a not in done and a not in {b[0] for b in bad}]
print(f"{len(done)} of {len(want)} instructions changed ({sum(done.values())} places), {changed} files written")
if not os.environ.get("T60_SRC"): open(os.path.join(PORT, "build", "true60", "changed.txt"), "a").write(" ".join(names) + " ")
for b in bad: print("not changed:", *b)
if miss: print("not found:", miss)
if os.environ.get("T60_SRC") and (bad or miss): sys.exit("wrong: not every true 60 correction fits")      # on the device (phone.py): all or nothing
