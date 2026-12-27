#!/usr/bin/env python3
"""Find function entries the detector missed: addresses that appear as a dword
anywhere in the image (immediates, tables), point into .text, sit just after
padding or a ret, and are not already known. Prints a --seed-functions file."""
import json, struct, sys
from capstone import Cs, CS_ARCH_X86, CS_MODE_32
xbe, funcs, out = sys.argv[1:4]
d = open(xbe, "rb").read(); base = struct.unpack_from("<I", d, 0x104)[0]
n, sh = struct.unpack_from("<II", d, 0x11C); secs = []
for i in range(n):
    o = sh - base + i*56
    fl, va, vs, ra, rs, na = struct.unpack_from("<6I", d, o)
    e = d.index(b"\0", na-base); secs.append((d[na-base:e].decode(), va, vs, ra, rs))
CODE = [x for x in secs if x[0] in (".text", "D3D", "D3DX", "XGRPH", "DSOUND", "XPP", "BINK")]
known = {int(str(f["start"]), 16) for f in (json.load(open(funcs)) if isinstance(json.load(open(funcs)), list) else json.load(open(funcs))["functions"])}
F = json.load(open(funcs)); F = F if isinstance(F, list) else F["functions"]
inside = set()
for f in F:
    a, b = int(str(f["start"]), 16), int(str(f["end"]), 16); inside.update(range(a+1, b))
BAD = {"int3","nop","add","insb","insd","outsb","outsd","sti","cli","lds","les","aaa","aas","daa","das","enter","hlt","int1","ljmp","lcall","popaw","popal","pushal","arpl","bound","in","out","salc","into","retf","iretd"}
md = Cs(CS_ARCH_X86, CS_MODE_32); seeds = {}
def sec(v): return next((c for c in CODE if c[1] <= v < c[1]+c[4]), None)
for name, va, vs, ra, rs in secs:
    if name.startswith("$$") or name in (".XTLID", "DOLBY", "BINKDATA"): continue
    table = name in (".rdata", ".data")     # vtables and callback tables: aligned words
    for o in range(ra, ra+rs-3, 4 if table else 1):
        v = struct.unpack_from("<I", d, o)[0]; c = sec(v)
        if not c or v in known or v in seeds or v in inside: continue
        p = c[3]+v-c[1]; prev = d[p-3:p]
        if not (prev[2] in (0xCC, 0x90, 0xC3) or (prev[0] == 0xC2 and prev[2] == 0)): continue
        if not table and v % 16 and c[0] == ".text": continue
        ins = list(md.disasm(d[p:p+64], v))
        if len(ins) < 2 or any(i.mnemonic in BAD for i in ins[:6]): continue
        seeds[v] = "%s+0x%X" % (name, o-ra+va)
# callbacks confirmed by hand: libpng error handler in D3DX, an atexit destructor
for v in (0xC6023, 0xAEE90):
    if v not in known: seeds.setdefault(v, 'manual')
json.dump([{"start": "0x%08X" % v} for v in sorted(seeds)], open(out, "w"), indent=1)
print(len(known), "known;", len(seeds), "missed")
for v in sorted(seeds)[:400:max(1, len(seeds)//12)]: print("  0x%08X from %s" % (v, seeds[v]))
