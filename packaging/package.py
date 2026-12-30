"""Makes the release zip. Needs only Python 3.9+ on 64-bit Windows; no copy of the game.

    python packaging/package.py 1.0.0 [--work=FOLDER] [--jobs=N]

Downloads the compiler, SDL2, Python and capstone from their projects (the addresses and checksums are below), compiles
the parts that don't come from the game, and writes dist/FamilyGuyRecomp-v1.0.0-Windows-x64.zip.
"""
import hashlib, os, re, shutil, subprocess, sys, urllib.request, zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GET = {
    "gcc.zip": ("https://github.com/brechtsanders/winlibs_mingw/releases/download/14.2.0win32-12.0.0-msvcrt-r1/winlibs-x86_64-win32-seh-gcc-14.2.0-mingw-w64msvcrt-12.0.0-r1.zip",
                "6e195c96495c0940d745de5e4430a79da0a0496561abffbeb2e3202ebaaf2aeb"),
    "sdl.zip": ("https://github.com/libsdl-org/SDL/releases/download/release-2.32.10/SDL2-devel-2.32.10-mingw.zip",
                "f15cff5fca62ec9381a016ef1d42a95c638cd72d2f226ba5781c76fe43dbd1ac"),
    "python.zip": ("https://www.python.org/ftp/python/3.13.9/python-3.13.9-embed-amd64.zip",
                   "91d828c2da3a029b41699e918674a0cb379c02cf20dab9c501306885f837402a"),
    "capstone.whl": ("https://files.pythonhosted.org/packages/50/e6/6f06fdb6a9ed32b2f7cd9c036b92d5324112c3ef7080f2c71efc367d40dd/capstone-5.0.9-py3-none-win_amd64.whl", "732cedbbb56d42e723f14d7af6387f1454194a820b4b96b56d1e53f865ef85d0"),
}
# What a build on the player's PC uses of the compiler. The generated code includes only these headers.
V = "x86_64-w64-mingw32"; LIBEXEC = "libexec/gcc/%s/14.2.0/" % V; LIBGCC = "lib/gcc/%s/14.2.0/" % V
HEADERS = "_mingw.h _mingw_mac.h _mingw_secapi.h corecrt.h corecrt_wstdlib.h crtdefs.h errno.h limits.h malloc.h math.h setjmp.h stddef.h stdint.h " \
          "stdlib.h string.h vadefs.h sdks/_mingw_ddk.h sec_api/stdlib_s.h sec_api/string_s.h".split()
GCC_HEADERS = "emmintrin.h limits.h mm_malloc.h mmintrin.h stddef.h stdint.h syslimits.h xmmintrin.h".split()
LIBS = "advapi32 bcrypt comdlg32 d3d11 d3dcompiler dbghelp dxgi dxguid gdi32 imm32 kernel32 m mf mfplat mfreadwrite mfuuid mingw32 mingwex msvcrt ole32 oleaut32 " \
       "setupapi shell32 user32 uuid version winmm winspool xaudio2_8 xinput1_4".split()
GCC_FILES = [("", LIBEXEC, "cc1.exe libgmp-10.dll libisl-23.dll libmpc-3.dll libmpfr-6.dll libgcc_s_seh-1.dll"),
             ("", "bin/", "as.exe ld.exe libiconv-2.dll libintl-8.dll zlib1.dll libzstd.dll"),
             ("include/gcc/", LIBGCC + "include/", " ".join(GCC_HEADERS)), ("include/mingw/", V + "/include/", " ".join(HEADERS)),
             ("lib/", LIBGCC, "crtbegin.o crtend.o libgcc.a libgcc_eh.a"),
             ("lib/", V + "/lib/", "crt2.o " + " ".join("lib%s.a" % n for n in LIBS))]
PYTHON_LEFT_OUT = re.compile(r"(pythonw\.exe|python\.cat|_(asyncio|decimal|elementtree|multiprocessing|overlapped|sqlite3|ssl|uuid|wmi|zoneinfo)\.pyd|"
                             r"(libcrypto|libssl)-3\.dll|sqlite3\.dll|winsound\.pyd|pyexpat\.pyd)$")
TOOLKIT = "tools/__init__.py tools/xbe_parser tools/disasm tools/func_id tools/abi_analysis tools/recomp tools/xiso templates include LICENSE".split()
NAME = "FamilyGuyRecomp"


def digest(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()


def main():
    opt = dict(a[2:].split("=", 1) for a in sys.argv[1:] if a.startswith("--"))
    version = next((a for a in sys.argv[1:] if not a.startswith("--")), "0.0.0").lstrip("v")
    if not re.fullmatch(r"\d+\.\d+\.\d+", version):
        sys.exit("The version is three numbers, like 1.0.0")
    work = os.path.abspath(opt.get("work", os.path.join(ROOT, "build"))); jobs = opt.get("jobs", str(os.cpu_count() or 2))
    cache = os.path.join(work, "downloads"); os.makedirs(cache, exist_ok=True)
    for n, (url, sha) in GET.items():
        p = os.path.join(cache, n)
        if not os.path.exists(p):
            print("downloading", url, flush=True)
            urllib.request.urlretrieve(url, p + ".part"); os.replace(p + ".part", p)
        if digest(p) != sha:
            sys.exit("%s is not the file this was made with. Delete it and try again." % p)
    kit = os.path.join(work, "mingw64")
    if not os.path.exists(os.path.join(kit, "unpacked")):
        print("unpacking the compiler and SDL2", flush=True)
        with zipfile.ZipFile(os.path.join(cache, "gcc.zip")) as z:
            z.extractall(work)
        with zipfile.ZipFile(os.path.join(cache, "sdl.zip")) as z:
            z.extractall(work)
        open(os.path.join(kit, "unpacked"), "w").close()
    sdl = os.path.join(work, "SDL2-2.32.10", V)
    env = dict(os.environ, PATH=os.path.join(kit, "bin") + ";" + os.environ["PATH"])

    def run(*a, **k):
        a = (shutil.which(a[0], path=env["PATH"]),) + a[1:]
        r = subprocess.run(a, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, **k)
        if r.returncode:
            sys.exit(r.stdout.decode("utf-8", "replace")[-6000:] + "\nfailed: " + " ".join(a)[:300])
        return r.stdout.decode("utf-8", "replace")

    # The runtime. No folder of this PC may end up in it: errors would name it.
    print("compiling", flush=True)
    out = os.path.join(work, "runtime"); fwd = ROOT.replace("\\", "/")
    shutil.rmtree(out, ignore_errors=True)
    maps = " ".join("-ffile-prefix-map=%s=." % r for r in (fwd, ROOT.replace("\\", "\\\\"), work.replace("\\", "/")))
    gcc = os.path.join(kit, "bin", "gcc.exe").replace("\\", "/")
    run("cmake", "-S", ROOT, "-B", out, "-G", "Ninja", "-DCMAKE_MAKE_PROGRAM=" + os.path.join(kit, "bin", "ninja.exe").replace("\\", "/"), "-DCMAKE_C_COMPILER=" + gcc,
        "-DCMAKE_BUILD_TYPE=", "-DCMAKE_C_FLAGS=-Wno-error=implicit-function-declaration -Wno-error=incompatible-pointer-types -Wno-error=int-conversion -O2 " + maps,
        "-DFG_RUNTIME_ONLY=ON", "-DSDL2_MINGW=" + sdl.replace("\\", "/"))
    run("ninja", "-C", out, "-j", jobs, "runtime")

    top = os.path.join(work, "%s-v%s" % (NAME, version)); shutil.rmtree(top, ignore_errors=True)
    j = lambda *p: os.path.join(top, *p)
    for d in ("setup", "tools/runtime", "tools/gcc", "tools/toolkit", "tools/python/site", "licenses"):
        os.makedirs(j(d))
    rt = j("tools", "runtime"); link = []

    def add(path, name=None):
        name = name or os.path.basename(path); shutil.copyfile(path, os.path.join(rt, name))
        link.append("runtime/" + name)
    g = os.path.join(out, "CMakeFiles", "glue.dir", "src")
    for f in ("main", "recomp_manual", "fg_hooks", "fg_pad", "fg_controls", "fg_menu", "fg_ach", "fg_prompts"):
        add(os.path.join(g, f + ".c.obj"), f + ".o")
    link.append("@generated@")
    link += "-ld3d11 -ld3dcompiler -ldxgi -ldxguid -lxinput1_4 -lwinmm -ldbghelp".split()
    add(os.path.join(sdl, "lib", "libSDL2.a"))
    link += "-lgdi32 -luser32 -limm32 -lole32 -loleaut32 -lversion -luuid -ladvapi32 -lsetupapi -lshell32 -lwinmm".split()
    add(os.path.join(out, "achievements", "sdk", "librl_achievements.a"))
    lib = lambda d, n: add(os.path.join(out, "xboxrecomp", "src", d, "lib%s.a" % n))
    lib("kernel", "xbox_kernel"); link.append("-lbcrypt"); lib("audio", "xbox_dsound"); lib("usb", "xbox_usb"); lib("apu", "xbox_apu"); link.append("-lxaudio2_8")
    lib("video", "xbox_video"); lib("d3d", "xbox_d3d8"); link += "-ld3d11 -ld3dcompiler -ldxgi -ldxguid".split(); lib("input", "xbox_input"); link.append("-lxinput1_4")
    lib("input/mapping", "xbox_input_map"); link.append("-lm"); lib("nv2a", "xbox_nv2a"); lib("platform", "host_time"); lib("platform", "recomp_exit_hook"); link += "-lkernel32 -lmfplat -lmfreadwrite -lmfuuid -lmf -lwinmm -lole32 -lkernel32 -luser32 -lgdi32 -lwinspool -lshell32 -lole32 -loleaut32 -luuid -lcomdlg32 -ladvapi32".split()
    run("windres", "icon.rc", os.path.join(rt, "icon.o"), cwd=os.path.join(ROOT, "launcher")); link.append("runtime/icon.o")
    for f in os.listdir(rt):
        run("strip", "-g", "-D", os.path.join(rt, f))
    with open(os.path.join(rt, "link.txt"), "w", newline="\n") as f:
        f.write("\n".join(link) + "\n")

    for to, frm, names in GCC_FILES:
        for n in names.split():
            os.makedirs(os.path.dirname(j("tools/gcc", to + n)), exist_ok=True)
            shutil.copyfile(os.path.join(kit, frm + n), j("tools/gcc", to + n))
    with zipfile.ZipFile(os.path.join(cache, "python.zip")) as z:
        for n in z.namelist():
            if not PYTHON_LEFT_OUT.search(n):
                z.extract(n, j("tools/python"))
    with zipfile.ZipFile(os.path.join(cache, "capstone.whl")) as z:
        for n in z.namelist():
            if "/include/" not in n:
                z.extract(n, j("tools/python/site"))
    skip = shutil.ignore_patterns("output", "__pycache__", "test_*", "tests")
    for f in TOOLKIT:
        a, b = os.path.join(ROOT, "xboxrecomp", f), j("tools/toolkit", f)
        os.makedirs(os.path.dirname(b), exist_ok=True)
        shutil.copytree(a, b, ignore=skip) if os.path.isdir(a) else shutil.copyfile(a, b)
    for f in ("prepare.py", "postgen.py", "true60.py", "seeds.json"):
        shutil.copyfile(os.path.join(ROOT, "setup", f), j("setup", f))
    # The build is made again after an update only if something that goes into it changed.
    h = hashlib.sha256()
    for d, dirs, names in os.walk(top):
        dirs.sort()
        for n in sorted(names):
            p = os.path.join(d, n); h.update(os.path.relpath(p, top).replace("\\", "/").encode() + bytes.fromhex(digest(p)))
    with open(j("setup/build_id.txt"), "w") as f:
        f.write(h.hexdigest()[:32])

    res = os.path.join(work, "launcher.o"); src = os.path.join(ROOT, "launcher")
    run("windres", "launcher.rc", res, cwd=src)
    run("gcc", "-municode", "-mwindows", "-O2", "-s", "-static", "-Wall", "-Wl,--no-insert-timestamp", "launcher.c", res, "-o", j(NAME + ".exe"), "-lcomctl32", "-lcomdlg32", cwd=src)
    for f in ("recomplauncher.json", "LICENSE", "THIRD-PARTY.md", "README.md"):
        shutil.copyfile(os.path.join(ROOT, f), j(f))
    shutil.copytree(os.path.join(ROOT, "licenses"), j("licenses"), dirs_exist_ok=True)
    shutil.copyfile(os.path.join(ROOT, "xboxrecomp", "NOTICE"), j("licenses/xboxrecomp-NOTICE.txt"))

    check(top, (work, ROOT, os.path.expanduser("~")))
    dist = os.path.join(ROOT, "dist"); os.makedirs(dist, exist_ok=True)
    name = os.path.join(dist, "%s-v%s-Windows-x64.zip" % (NAME, version))
    with zipfile.ZipFile(name + ".part", "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for d, dirs, names in os.walk(top):
            dirs.sort()
            for n in sorted(names):
                p = os.path.join(d, n); i = zipfile.ZipInfo(os.path.relpath(p, top).replace("\\", "/"), (2026, 1, 1, 0, 0, 0)); i.compress_type = zipfile.ZIP_DEFLATED
                with open(p, "rb") as f:
                    z.writestr(i, f.read())
    os.replace(name + ".part", name)
    print("%s\n%.1f MB, sha256 %s" % (name, os.path.getsize(name) / 1e6, digest(name)))


def check(top, folders):
    """Nothing of the game, and nothing of this PC, in the release."""
    bad = []
    words = [w.lower().encode(c) for f in folders for w in (f, f.replace("\\", "/")) for c in ("utf-8", "utf-16-le")]
    for d, _, names in os.walk(top):
        for n in names:
            p = os.path.join(d, n)
            if re.search(r"\.(xbe|iso|xiso|log|pyc)$|^recomp_\d+|default_analysis", n):
                bad.append(p)
            with open(p, "rb") as f:
                b = f.read().lower()
            bad += ["%s names this PC's folder" % p for w in words if w in b]
    if bad:
        sys.exit("Not packaged:\n" + "\n".join(sorted(set(bad))))


if __name__ == "__main__":
    main()
