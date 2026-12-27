# The game's own 60 steps a second (FG_TRUE60=1): its 30 is a number in the main loop.
import glob, sys
D = "{ extern int fg_true60(void); if (fg_true60()) %s }"
def edit(fn, old, new, count=1):
    for p in glob.glob("src/recomp/gen/recomp_0*.c"):
        s = open(p).read(); i = s.find("\nvoid %s(void)\n{" % fn)
        if i < 0: continue
        j = s.index("\n}\n", i); b = s[i:j]
        if new in b: return
        if b.count(old) != count: sys.exit("true60: %s: %r found %d times" % (fn, old, b.count(old)))
        open(p, "w").write(s[:i] + b.replace(old, new) + s[j:]); return
    sys.exit("true60: no " + fn)
def after(fn, old, code, count=1): edit(fn, old, old + "\n    " + D % code, count)
after("sub_0006ECB0", "    esi = esi + 0x19;", "esi *= 2;")                       # steps a second: 30 -> 60
after("sub_00028100", "    eax = MEM32(0x15DAE8);", "eax = eax ? 2 : 0;")          # a step is due at every refresh, not every other; and never two at once: a step takes in all the time that has passed, so a second would be an empty one
after("sub_00034F80", "    fp_top() = RECOMP_FP_PC(fp_top() * MEMF(0x11B148)); /* fmul dword ptr [0x11b148] */", "fp_top() *= 0.5;", 2)
after("sub_0006C230", "    ecx = MEM32(0x137420);", "ecx /= 2;")                   # a clock made from the number of steps
edit("sub_0005D160", "RECOMP_FCMP(fp_top(), MEMF(0x11B148))", "RECOMP_FCMP(fp_top(), fg_true60() ? 0.025f : MEMF(0x11B148))")
after("sub_0005D160", "loc_0005D160: ;", ";")
# The level scripts: a look at each of their lines before it is run (see fg_script60)
for p in glob.glob("src/recomp/gen/recomp_0*.c"):
    s = open(p).read(); a = "\nloc_00056C30: ;\n"; b = a + "    { extern uint32_t fg_script60(uint32_t, uint32_t); ebp = fg_script60(ebp, esp); }\n"
    if a not in s or b in s: continue
    if s.count(a) != 2: sys.exit("true60: script loop found %d times" % s.count(a))
    open(p, "w").write(s.replace(a, b)); break
