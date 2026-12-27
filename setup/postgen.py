#!/usr/bin/env python3
"""Run after tools.recomp. Renames generated functions that src/fg_hooks.c wraps:
the original becomes <name>_orig, and every caller reaches the wrapper instead."""
import glob, re, sys
HOOKS = ["sub_000B6B70", "sub_000FAE71", "sub_0006E2C0", "sub_00085A30", "sub_000734F0", "sub_0006E730", "sub_0008E870", "sub_0005ECB0", "sub_0004B940", "sub_0004B960"]
found = set()
for p in glob.glob("src/recomp/gen/recomp_0*.c"):
    s = o = open(p).read()
    for h in HOOKS:
        s, n = re.subn(r"^void %s\(void\)\s*\{" % h, "void %s_orig(void)\n{" % h, s, flags=re.M)
        if n or ("void %s_orig(void)" % h) in s: found.add(h)
    if s != o: open(p, "w").write(s)
# DirectSound resets an AC'97 channel, samples the reset bit ONCE and spins on the copy. The runtime
# clears the bit with a page trap that can lose a race with another thread. The reset is instant here.
import re as _re
ok = False
for p in glob.glob("src/recomp/gen/recomp_0*.c"):
    s = open(p).read(); i = s.find("\nvoid sub_0010108F(void)")
    if i < 0: continue
    j = s.index("\n}\n", i); body = s[i:j]
    new, n = _re.subn(r"if \([^\n]*\) goto loc_001010C5;[^\n]*", "/* reset complete: no spin */", body)
    ok = n == 1 or "no spin" in body
    if n: open(p, "w").write(s[:i] + new + s[j:])
if not ok: sys.exit("AC97 reset patch did not apply")
# The ink outline (inside sub_0007E590): let fg_hooks.c adjust its opacity and width just before each is used.
ok = 0
for p in glob.glob("src/recomp/gen/recomp_0*.c"):
    s = open(p).read(); i = s.find("0x0007E980u")
    if i < 0: continue
    if "fg_outline_" in s: ok = 2; continue
    for old, new in (("MEMF(esp + 0x118) = (float)fp_top(); fp_pop(); /* fstp */", "{ extern void fg_outline_alpha(uint32_t, uint32_t, uint32_t); fg_outline_alpha(esp + 0x118, edi, MEM32(esp + 0x18 + 12)); }"),
                     ("MEMF(esp + 0x70) = (float)fp_top(); fp_pop(); /* fstp */", "{ extern void fg_outline_width(uint32_t); fg_outline_width(esp + 0x70); }")):
        j = s.find(old, i - 1500)
        if 0 < j < i + 1500: s = s[:j + len(old)] + "\n    " + new + s[j + len(old):]; ok += 1
    open(p, "w").write(s)
if ok != 2: sys.exit("outline patch did not apply")
exec(open("true60.py").read())
miss = set(HOOKS) - found
print("hooked:", sorted(found)); sys.exit("not found: %s" % miss if miss else 0)
