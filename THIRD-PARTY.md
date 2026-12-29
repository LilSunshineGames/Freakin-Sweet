# Other people's work in this project

The licence texts are in `licenses/`.

| What | Where in the release | Licence | Source |
|---|---|---|---|
| [xboxrecomp](https://github.com/sp00nznet/xboxrecomp), changed (see `xboxrecomp/CHANGES.md` in the repository) | `tools/toolkit`, `tools/runtime` | MIT | `xboxrecomp/` in this repository |
| Sound and graphics chip code in it, from [xemu](https://github.com/xemu-project/xemu); `apu_core.c` changed | `tools/runtime/libxbox_apu.a`, `libxbox_nv2a.a` | LGPL 2.1 or later | `xboxrecomp/src/apu`, `xboxrecomp/src/nv2a`; the list of files is in `licenses/xboxrecomp-NOTICE.txt` |
| [Recomp Achievements](https://github.com/elripalda/RecompAchievements), the library, without the parts not used here | `tools/runtime/librl_achievements.a` | its own, free for any game | `achievements/` in this repository |
| [rcheevos](https://github.com/RetroAchievements/rcheevos) and [cJSON](https://github.com/DaveGamble/cJSON), in it | the same file | MIT | `achievements/sdk/third_party/` in this repository |
| [SDL](https://libsdl.org) 2.32.10 | `tools/runtime/libSDL2.a` | zlib | https://github.com/libsdl-org/SDL/releases/tag/release-2.32.10 |
| [Python](https://www.python.org) 3.13.9 | `tools/python` | PSF | https://www.python.org/downloads/release/python-3139/ |
| [Capstone](https://www.capstone-engine.org) 5.0.9 | `tools/python/site/capstone` | BSD | https://github.com/capstone-engine/capstone/tree/5.0.9 |
| GCC 14.2.0 | `tools/gcc` (`cc1.exe`, `libgcc*`, `crtbegin.o`, `crtend.o`, `include/gcc`) | GPL 3 or later, with the GCC Runtime Library Exception for what ends up in the game | https://ftp.gnu.org/gnu/gcc/gcc-14.2.0/gcc-14.2.0.tar.xz |
| GNU Binutils 2.43.1 | `tools/gcc/as.exe`, `ld.exe` | GPL 3 or later | https://ftp.gnu.org/gnu/binutils/binutils-2.43.1.tar.xz |
| MinGW-w64 12.0.0 | `tools/gcc/include/mingw`, `tools/gcc/lib` | its own, permissive | https://github.com/mingw-w64/mingw-w64/tree/v12.0.0 |
| GMP, MPFR, MPC | `tools/gcc/libgmp-10.dll`, `libmpfr-6.dll`, `libmpc-3.dll` | LGPL 3 or later | https://ftp.gnu.org/gnu/gmp/, https://ftp.gnu.org/gnu/mpfr/, https://ftp.gnu.org/gnu/mpc/ |
| libiconv, gettext's libintl | `tools/gcc/libiconv-2.dll`, `libintl-8.dll` | LGPL 2.1 or later | https://ftp.gnu.org/gnu/libiconv/, https://ftp.gnu.org/gnu/gettext/ |
| isl, zlib, Zstandard | `tools/gcc/libisl-23.dll`, `zlib1.dll`, `libzstd.dll` | MIT, zlib, BSD | https://libisl.sourceforge.io, https://zlib.net, https://github.com/facebook/zstd |

The compiler files are unchanged copies from the [winlibs](https://winlibs.com) build
[14.2.0win32-12.0.0-msvcrt-r1](https://github.com/brechtsanders/winlibs_mingw/releases/tag/14.2.0win32-12.0.0-msvcrt-r1), whose
author publishes how it is built at https://github.com/brechtsanders/winlibs_recipes. They run as separate programs.

The game is linked on the player's PC from `tools/runtime`, so a changed version of an LGPL part can be put in its place there:
build it from this repository with `packaging/package.py`.
