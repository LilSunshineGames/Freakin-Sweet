"""Builds the game from the player's own disc image.

    python prepare.py --data=FOLDER [--game=IMAGE.iso | FOLDER | default.xbe]

FOLDER ends up with game_files (the disc's files) and build/familyguy.exe. Without --game it builds again from
the game_files that are already there. Prints "progress 0.4 Text" lines; the reason for a failure comes last.
FamilyGuyRecomp.exe runs this with the Python and the compiler that come in the release.
"""
import ctypes, hashlib, json, os, shutil, subprocess, sys, threading, time
from concurrent.futures import ThreadPoolExecutor

SETUP = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(SETUP)
TOOLS = os.path.join(ROOT, "tools"); GCC = os.path.join(TOOLS, "gcc")
sys.path[:0] = [os.path.join(TOOLS, "toolkit"), os.path.join(TOOLS, "python", "site")]
DISC_FILES, DISC_BYTES = 352, 3340931516
XBE_SHA256 = "7681d3e549f79defed79aaff2ef9b55e364ad81818f50b67d316c43a70ce4f62"
CODE_SECTIONS = ("D3D,D3DX,XGRPH,DSOUND,XPP,BINK,BINK32,BINK32A,BINK16,BINK4444,BINK5551,BINKYUY2,BINKYUY2_2,BINKYUY2_3,"
                 "BINKYUY2_4,BINK16MX,BINK16X2,BINK16M,BINK32MX,BINK32X2,BINK32M")
# What "gcc -O2 -std=gnu11" gives its parts. They are run one by one, because gcc itself makes full paths, which break on
# a folder name with a percent sign or letters from another alphabet.
CFLAGS = ["-quiet", "-U_REENTRANT", "-D", "NOMINMAX", "-D", "WIN32_LEAN_AND_MEAN", "-mtune=generic", "-march=x86-64", "-O2",
          "-Wno-error=implicit-function-declaration", "-Wno-error=incompatible-pointer-types", "-Wno-error=int-conversion", "-w", "-std=gnu11"]
SYSTEM_LIBS = "-lmingw32 -lgcc -lgcc_eh -lmingwex -lmsvcrt -lkernel32".split()
WINDOWS_LIBS = "-lgdi32 -lcomdlg32 -ladvapi32 -lshell32 -luser32 -lkernel32".split()
NO_WINDOW = 0x08000000


class Stop(Exception):
    """A failure with words for the player."""


class WrongCopy(Stop):
    pass


_said = threading.Lock()


def progress(n, text):
    with _said:
        print("progress %.3f %s" % (n, text), flush=True)


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()


def need_space(folder, size):
    free = shutil.disk_usage(folder).free
    if free < size:
        raise Stop("Not enough room: this needs %.1f GB free on the drive with the game's folder, and it has %.1f GB. "
                   "Free some up, then try again." % (size / 1e9, free / 1e9))


def remove(path):
    """Delete something this program made. A virus scanner can hold a new file for a moment."""
    for left in range(20, -1, -1):
        try:
            if os.path.isdir(path):
                shutil.rmtree(path)
            elif os.path.exists(path):
                os.remove(path)
            return
        except OSError:
            if not left:
                raise
            time.sleep(0.25)


def rename(a, b):
    for left in range(40, -1, -1):
        try:
            return os.replace(a, b)
        except PermissionError:
            if not left:
                raise
            time.sleep(0.25)


# ---- the player's copy

class Folder:
    """The disc's files, already in a folder."""

    def __init__(self, path):
        self.path = path
        self.files = {}
        for d, dirs, names in os.walk(path):
            for n in names:
                p = os.path.join(d, n)
                self.files[os.path.relpath(p, path).replace("\\", "/")] = os.path.getsize(p)

    def xbe(self):
        n = next((f for f in self.files if f.lower() == "default.xbe"), None)
        if not n:
            raise WrongCopy("There's no default.xbe in that folder. Choose the disc image (.iso), or the folder with all of the disc's files.")
        with open(os.path.join(self.path, n), "rb") as f:
            return f.read()

    def copy(self, name, dest):
        shutil.copyfile(os.path.join(self.path, name), dest)

    def close(self):
        pass


class Image:
    """An Xbox disc image: the game's part alone, or a whole disc."""

    def __init__(self, path):
        from tools.xiso.xdvdfs import Xiso
        self.iso = None
        try:
            self.iso = Xiso(path)
            self.entries = {(d + "/" + e.name).lstrip("/"): e for d, e in self.iso.walk()}
        except Exception:
            self.close()
            raise WrongCopy("That file isn't an Xbox disc image.")
        for n in self.entries:
            if any(p in ("", ".", "..") or any(c in p for c in '\\:*?"<>|') for p in n.split("/")):
                raise WrongCopy("That disc image has a damaged list of files.")
        self.files = {n: e.size for n, e in self.entries.items()}
        if any(self.iso.base + e.sector * 2048 + e.size > os.path.getsize(path) for e in self.entries.values()):
            raise WrongCopy("That disc image is cut short: part of the disc is missing from it. Copy or make it again.")

    def xbe(self):
        e = next((e for n, e in self.entries.items() if n.lower() == "default.xbe"), None)
        if not e:
            raise WrongCopy("There's no Xbox game on that disc image.")
        return self.iso.read(e)

    def copy(self, name, dest):
        self.iso.extract(self.entries[name], dest)

    def close(self):
        if self.iso:
            self.iso.close()


def open_copy(path):
    if not os.path.exists(path):
        raise WrongCopy("That file isn't there any more: %s" % path)
    if os.path.isdir(path):
        src = Folder(path)
    elif path.lower().endswith(".xbe"):
        src = Folder(os.path.dirname(os.path.abspath(path)))
    else:
        src = Image(path)
    if hashlib.sha256(src.xbe()).hexdigest() != XBE_SHA256:
        src.close()
        raise WrongCopy("That isn't the copy this was made for. It needs Family Guy Video Game! for the original Xbox, the USA/Europe disc, not changed in any way.")
    if isinstance(src, Folder) and (len(src.files) < DISC_FILES or sum(src.files.values()) < DISC_BYTES):
        raise WrongCopy("Some of the disc's files are missing from that folder. Choose the disc image (.iso) if you have it.")
    return src


def same_files(folder, files):
    """Whether the folder holds every one of the disc's files at its full size."""
    for n, size in files.items():
        try:
            if os.path.getsize(os.path.join(folder, *n.split("/"))) != size:
                return False
        except OSError:
            return False
    return True


def unpack(src, data, start, end):
    done, total, tmp = 0, sum(src.files.values()), os.path.join(data, "game_files.tmp")
    need_space(data, total + 700_000_000)
    os.makedirs(tmp)
    last = 0
    for n, size in sorted(src.files.items()):
        dest = os.path.join(tmp, *n.split("/"))
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        try:
            src.copy(n, dest)
        except OSError:
            raise
        except Exception as e:
            raise WrongCopy("The disc image is damaged: %s could not be read (%s)." % (n, e))
        if os.path.getsize(dest) != size:
            raise WrongCopy("The disc image is cut short: %s is not all there." % n)
        done += size
        if time.time() - last > 0.3:
            last = time.time()
            progress(start + (end - start) * done / max(total, 1), "Copying the game's files from your disc image")
    remove(os.path.join(data, "game_files"))
    rename(tmp, os.path.join(data, "game_files"))


# ---- the build

def run(args, cwd, what, env=None, exe=None):
    r = subprocess.run(args, cwd=cwd, env=env, executable=exe, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       creationflags=NO_WINDOW)
    if r.returncode:
        text = r.stdout.decode("utf-8", "replace").strip()
        print("\n".join(text.splitlines()[-25:]), flush=True)
        raise Stop("%s failed (code %d). If a virus scanner stopped it, allow this folder in it, then try again: %s" % (what, r.returncode & 0xFFFFFFFF, ROOT))
    return r.stdout


def translate(xbe, work, start, end):
    """default.xbe -> C, in work/src/recomp/gen."""
    kit = os.path.join(work, "toolkit"); gen = os.path.join(work, "src", "recomp", "gen")
    shutil.copytree(os.path.join(TOOLS, "toolkit"), kit)              # it writes its notes beside itself
    env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1")
    boot = "import sys,runpy; sys.path[:0]=[sys.argv[1],sys.argv[2]]; sys.argv=sys.argv[3:]; runpy.run_module(sys.argv[0],run_name='__main__',alter_sys=True)"
    site = os.path.join(TOOLS, "python", "site")

    def tool(name, *args):
        return run([sys.executable, "-X", "utf8", "-B", "-c", boot, kit, site, "tools." + name] + list(args), kit, "Reading the game's code (%s)" % name, env)
    at = lambda f, text: progress(start + (end - start) * f, text)
    game = os.path.join(work, "game"); os.makedirs(game); os.makedirs(os.path.dirname(gen))
    local = os.path.join(game, "default.xbe"); shutil.copyfile(xbe, local)
    notes = os.path.join(game, "default_analysis.json")
    at(0, "Reading the game's code")
    tool("xbe_parser", local, "--json", notes)
    # Several sections share a name (4x BINKYUY2) and the disassembler looks them up by name: make them unique.
    with open(notes, encoding="utf-8") as f:
        d = json.load(f)
    seen = {}
    for s in d["sections"]:
        n = s["name"]; seen[n] = seen.get(n, 0) + 1
        if seen[n] > 1:
            s["name"] = "%s_%d" % (n, seen[n])
    with open(notes, "w", encoding="utf-8") as f:
        json.dump(d, f, indent=1)
    tool("disasm", local, "--text-only", "--extra-sections", CODE_SECTIONS, "--seed-functions", os.path.join(SETUP, "seeds.json"))
    at(0.55, "Reading the game's code")
    tool("func_id", local); tool("abi_analysis", local)
    at(0.65, "Translating the game's code")
    tool("recomp", local, "--all", "--split", "250", "--gen-dir", gen)
    for f in ("postgen.py", "true60.py"):
        shutil.copyfile(os.path.join(SETUP, f), os.path.join(work, f))
    run([sys.executable, "-X", "utf8", "-B", "postgen.py"], work, "Applying the fixes", env)
    return gen


def free_memory():
    class Status(ctypes.Structure):
        _fields_ = [("size", ctypes.c_uint32), ("load", ctypes.c_uint32)] + [(n, ctypes.c_uint64) for n in "total free tp fp tv fv ev".split()]
    s = Status(); s.size = ctypes.sizeof(s)
    return s.free if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(s)) else 2 << 30


def compile_game(work, start, end):
    """Every path given to the compiler is relative, so no folder name can get in its way."""
    env = dict(os.environ, TMP=".", TEMP=".", TMPDIR=".")
    for k in ("GCC_EXEC_PREFIX", "COMPILER_PATH", "LIBRARY_PATH", "CPATH", "C_INCLUDE_PATH"):
        env.pop(k, None)
    shutil.copytree(os.path.join(TOOLS, "runtime"), os.path.join(work, "runtime"))
    for d in ("include", "lib"):
        shutil.copytree(os.path.join(GCC, d), os.path.join(work, d))

    def part(name, args, what):
        run([name] + args, work, what, env, os.path.join(GCC, name + ".exe"))
    with open(os.path.join(work, "runtime", "link.txt"), encoding="utf-8") as f:
        link = f.read().split()
    gen = sorted(f for f in os.listdir(os.path.join(work, "src", "recomp", "gen")) if f.endswith(".c"))
    jobs = max(1, min(int(os.environ.get("FG_JOBS") or os.cpu_count() or 2), free_memory() // (700 << 20)))
    done, failed = [0], []

    def one(name):
        if failed:
            return
        try:
            what, base = "Building the game (%s)" % name, name[:-2]
            part("cc1", CFLAGS + ["-nostdinc", "-Isrc", "-Isrc/recomp", "-Isrc/recomp/gen", "-isystem", "include/gcc", "-isystem", "include/mingw",
                                  "src/recomp/gen/" + name, "-o", base + ".s"], what)
            part("as", ["-W", "-o", base + ".o", base + ".s"], what)
            remove(os.path.join(work, base + ".s"))
        except Exception as e:
            failed.append(e)
            return
        with _said:
            done[0] += 1; n = done[0]
        progress(start + (end - start) * n / (len(gen) + 1), "Building the game (%d of %d)" % (n, len(gen)))
    progress(start, "Building the game (0 of %d)" % len(gen))
    with ThreadPoolExecutor(jobs) as pool:
        list(pool.map(one, gen))
    if failed:
        raise failed[0]
    i = link.index("@generated@")
    link[i:i + 1] = [f[:-2] + ".o" for f in gen]
    part("ld", ["-m", "i386pep", "--subsystem", "windows", "-Bstatic", "-o", "familyguy.exe", "-s", "lib/crt2.o", "lib/crtbegin.o", "-Llib"] + link +
         SYSTEM_LIBS + WINDOWS_LIBS + SYSTEM_LIBS + ["lib/crtend.o"], "Putting the game together")
    if not os.path.exists(os.path.join(work, "familyguy.exe")):
        raise Stop("The built game disappeared. A virus scanner may have taken it: allow this folder in it, then try again: %s" % ROOT)


def main():
    opt = {}
    for a in sys.argv[1:]:
        k, _, v = a.partition("=")
        opt[k] = v
    data = os.path.abspath(opt["--data"]); game = opt.get("--game")
    os.makedirs(data, exist_ok=True)
    with open(os.path.join(SETUP, "build_id.txt"), encoding="ascii") as f:
        want = f.read().strip()
    build, files = os.path.join(data, "build"), os.path.join(data, "game_files")
    exe, stamp, kept = os.path.join(build, "familyguy.exe"), os.path.join(build, "built.txt"), os.path.join(files, "default.xbe")
    import msvcrt
    lock = open(os.path.join(data, "setup.lock"), "a+b")
    try:
        lock.seek(0); msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
    except OSError:
        raise Stop("The game is already being set up in another window.")
    for left in ("build.tmp", "game_files.tmp"):                      # from a run that was stopped
        remove(os.path.join(data, left))
    src = None
    try:
        if game:
            progress(0, "Checking your copy")
            src = open_copy(game)
            have = same_files(files, src.files) and sha256(kept) == XBE_SHA256
        else:
            have = os.path.exists(kept) and sha256(kept) == XBE_SHA256
            if not have:
                raise Stop("The game's files aren't here. Choose your disc image to set the game up.")
        if have and os.path.exists(exe) and os.path.exists(stamp):
            with open(stamp, encoding="ascii") as f:
                if f.read().split()[:1] == [want]:
                    progress(1, "Already built")
                    return
        if os.path.exists(exe):
            try:
                os.rename(exe, exe)                                   # refused while it runs
                open(exe, "r+b").close()
            except OSError:
                raise Stop("The game is still running. Close it, then try again.")
        remove(stamp)
        at = 0.02
        if not have:
            at = 0.3
            unpack(src, data, 0.02, at)
        need_space(data, 700_000_000)
        work = os.path.join(data, "build.tmp"); os.makedirs(work)
        mid = at + (0.98 - at) * 0.35
        translate(kept, work, at, mid)
        compile_game(work, mid, 0.98)
        os.makedirs(build, exist_ok=True)
        rename(os.path.join(work, "familyguy.exe"), exe)
        if not os.environ.get("FG_KEEP"):                             # keep build.tmp, with the translated code
            remove(work)
        with open(stamp + ".tmp", "w", encoding="ascii") as f:        # last: a build that was cut short never looks finished
            f.write("%s\n" % want)
        rename(stamp + ".tmp", stamp)
        progress(1, "Done")
    finally:
        if src:
            src.close()


if __name__ == "__main__":
    if sys.stdout is None:
        sys.stdout = open(os.devnull, "w")
    else:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    try:
        ctypes.windll.kernel32.SetPriorityClass(ctypes.c_void_p(-1), 0x40 if os.environ.get("FG_IDLE") else 0x4000)  # below normal: the PC stays usable
        main()
    except WrongCopy as e:
        print("wrong-input game %s" % e, flush=True)
        sys.exit(2)
    except Stop as e:
        print(e, flush=True)
        sys.exit(1)
    except OSError as e:
        if getattr(e, "winerror", None) in (39, 112):
            print("The drive is full. Free some room, then try again.", flush=True)
        else:
            print("Windows would not let the setup use a file: %s" % e, flush=True)
        sys.exit(1)
