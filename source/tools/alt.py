# A run with WIIKIT_VKALT: play's seconds, with and without what is tried; the first two after each turn left out.   python alt.py FOLDER...
import re, sys
for d in sys.argv[1:]:
    S = {}; mode = ''; r = {}; last = None; age = 0; playing = False
    for l in open(d + '/log.txt', errors='replace'):
        m = re.match(r'event: mode (\w+)', l)
        if m: mode = m[1]
        if re.match(r'^snap: load .*done', l): mode = 'play'; r = {}; last = None
        m = re.match(r'perf: ([\d.]+) fps.*waiting for the renderer ([\d.]+); renderer ([\d.]+), presenting ([\d.]+)', l)
        if m: r = dict(fps=float(m[1]), gamewaits=float(m[2]), rend=float(m[3]), pres=float(m[4])); continue
        m = re.match(r"vulkan: a second: waited for a free submission ([\d.]+) ms, the screen's ([\d.]+), an image ([\d.]+); (\d+) submissions in ([\d.]+) ms, pictures handed over in ([\d.]+) ms(?:, waited for that [\d.]+)?; the chip worked (\d+) ms, had nothing (\d+) ms; try (\d+)", l)
        if m: r.update(wmain=float(m[1]), wside=float(m[2]), wimage=float(m[3]), subs=float(m[4]), subms=float(m[5]), handms=float(m[6]), busy=float(m[7]), idle=float(m[8])); t = m[9]
        m = re.match(r'pictures: ([\d.]+) new a second \(([\d.]+) frames, ([\d.]+) between.*shown ([\d.]+) ms; GPU a frame: ([\d.]+) ms, between ([\d.]+), presenting ([\d.]+); longest gap ([\d.]+)', l)
        if m: r.update(new=float(m[1]), real=float(m[2]), betw=float(m[3]), delay=float(m[4]), gf=float(m[5]), gb=float(m[6]), gap=float(m[8]))
        m = re.match(r'between: .* (\d+) behind', l)
        if m and 'busy' in r and 'new' in r and 'fps' in r:
            r['behind'] = float(m[1])
            age = age + 1 if t == last else 0; last = t
            if mode == 'play' and age >= 2: S.setdefault(t, []).append(r)
            r = {}
    print(d.replace('\\', '/').split('/')[-1])
    for t in sorted(S):
        P = S[t]; a = lambda k: sum(x[k] for x in P) / len(P)
        print(f"  try {t}: {len(P):3d} s | shown {a('new'):4.1f} ({a('real'):4.1f} + {a('betw'):4.1f}), behind {a('behind'):4.1f} | game {a('fps'):4.1f}, low {min(x['fps'] for x in P):4.1f}, <29: {sum(x['fps'] < 29 for x in P)} | delay {a('delay'):4.1f}, gap {a('gap'):4.1f} | renderer {a('rend'):4.1f} + {a('pres'):3.1f} | waits/s: free {a('wmain'):5.1f} side {a('wside'):5.1f} image {a('wimage'):5.1f}; submit {a('subms'):4.1f} in {a('subs'):3.0f}, hand {a('handms'):4.1f} | chip {a('gf'):4.1f} + {a('gb'):4.1f}, busy {a('busy'):3.0f}, idle {a('idle'):3.0f}")
