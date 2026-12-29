"""The functions `mathtest ... calls` can call: all but those that can come back to themselves
(made-up inputs might never end that), and those that need the processor's own state.

    python tools/calllist.py build/recomp > build/calllist.txt
"""
import glob
import re
import sys

calls, barred = {}, set()
for path in glob.glob(sys.argv[1] + "/recomp_*.cpp"):
    text = open(path, encoding="utf-8").read()
    for m in re.finditer(r"^void (?:f|orig)_([0-9A-F]{8})\(PPCContext& \w\) \{\n(.*?)^\}", text, re.S | re.M):
        a, body = int(m[1], 16), m[2]
        calls[a] = {int(x, 16) for x in re.findall(r"\bf_([0-9A-F]{8})\(\w\)", body)}
        if re.search(r"ppc_syscall|ppc_unimplemented|PPC_IDLE|ppc_lc_dma|ppc_mtmsr|g_ppc_spr|g_rso_base", body):
            barred.add(a)

# in a circle of calls: Tarjan's strongly connected components, without recursion
index, low, on, stack, circle = {}, {}, set(), [], set()
for root in calls:
    if root in index:
        continue
    work = [(root, iter(calls[root]))]
    index[root] = low[root] = len(index)
    stack.append(root); on.add(root)
    while work:
        a, it = work[-1]
        for b in it:
            if b not in calls:
                continue
            if b not in index:
                index[b] = low[b] = len(index)
                stack.append(b); on.add(b)
                work.append((b, iter(calls[b])))
                break
            if b in on:
                low[a] = min(low[a], index[b])
        else:
            work.pop()
            if work:
                low[work[-1][0]] = min(low[work[-1][0]], low[a])
            if low[a] == index[a]:
                part = []
                while True:
                    b = stack.pop(); on.discard(b); part.append(b)
                    if b == a:
                        break
                if len(part) > 1 or a in calls[a]:
                    circle.update(part)
bad = barred | circle
while True:                                # and all that reach one of them
    more = {a for a in calls if a not in bad and calls[a] & bad}
    if not more:
        break
    bad |= more
out = sorted(a for a in calls if a not in bad)
print("\n".join(f"{a:08X}" for a in out))
print(f"{len(calls)} functions, {len(out)} can be called alone; {sum(1 for a in out if calls[a])} of them call others", file=sys.stderr)
