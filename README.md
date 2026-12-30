# Family Guy Video Game! recompiled for PC

<a href="https://recomplauncher.com"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

The original Xbox version of *Family Guy Video Game!* (2006), running on Windows as a normal program. It isn't an
emulator: the game's code is translated to C and compiled for your PC.

**No part of the game is included.** You need your own copy, and the game is built from it on your PC.

## How to play

You need 64-bit Windows 10 or 11, about 4 GB of free space, and a disc image (`.iso`) you made from your own Xbox disc,
**USA/Europe version**. A folder with all of the disc's files works too.

1. Download `FamilyGuyRecomp-v…-Windows-x64.zip` from the [Releases page](https://github.com/LilSunshineGames/Freakin-Sweet/releases) and unpack it. Don't put it in Program Files.
2. Start `FamilyGuyRecomp.exe` and choose your disc image.
3. Wait a few minutes while the game is built. It starts by itself, and starts straight away from then on.

After the first time the disc image isn't needed. Everything the game makes, saves included, is in the `recompdata`
folder. To update, unpack the new version over the old one.

In [RecompLauncher](https://recomplauncher.com) the same steps are done for you.

## What's different from the Xbox

- Any resolution up to 4K, widescreen, smooth edges and sharper textures
- If you choose it: 60 pictures a second, up to 180, or the game itself at 60 (experimental)
- Things no longer vanish at the edges of the screen, and ink outlines stay thin and solid far away
- Xbox, PlayStation and Switch controllers, by USB or Bluetooth, with rumble
- The buttons shown in the game are those of what you play with: Xbox, PlayStation or Switch buttons, or keys and the
  mouse. They follow your own choices of buttons, and *Controls*, *Button pictures* can keep to one kind
- Choose what every button and key does, and use the mouse
- Skip the logos at the start, if you like (off until you choose it)

**F1, or Back (- on a Switch controller), opens the settings** in the game.

These are the keys to begin with. All but the F keys and Alt+Enter can be changed under *Controls*, *Buttons and keys*.

| Key | |
|---|---|
| F1 | settings |
| Alt+Enter or F11 | full screen |
| F9 | in-between pictures on or off, with a *smoothed* frame rate |
| F12 | screenshot |
| W A S D | move |
| I J K L, or the mouse | camera |
| Space | A |
| X, or left click | B |
| C, or right click | X |
| Shift | Y |
| Q E | left and right trigger |
| 1 2 | White, Black |
| Arrows | D-pad |
| Enter | Start |
| V, Ctrl | left and right stick press |

Click the game to use the mouse in it; F1 or Alt+Tab lets it go. It moves the camera the same way
the right stick does, which is only a little to each side.

### Frame rate

**30 (original)** is the default: the game as it was made. The others are there to try, each with a catch:

- **60 to 180 (smoothed) add input lag.** The game still moves its world 30 times a second, and extra pictures are drawn in
  between, so buttons react about 17 ms later.
- **60 (real) is experimental.** The game itself runs at 60, without that lag. Things it counts in steps instead of time were
  corrected for it, but not every level was checked: if something acts up, go back to 30.

## Known limits

- Not every level has been played through.
- Only tested on Windows 10. Linux, Proton and the Steam Deck are untested.
- Only the USA/Europe disc works.

If it crashes, the logs of the last three runs are in `recompdata/logs`. They can contain folder names
from your PC, so read them before posting them.

## How it works

`FamilyGuyRecomp.exe` (`launcher/`) runs `setup/prepare.py`, which copies the files from your disc image, translates
`default.xbe` to C with the [xboxrecomp](https://github.com/sp00nznet/xboxrecomp) toolkit, applies this project's fixes
(`setup/postgen.py`, `setup/true60.py`), compiles the result with the small compiler that comes in the release, and links
it with the parts that were compiled beforehand (`src/`, `xboxrecomp/src/`).

| Folder | |
|---|---|
| `launcher/` | the program players start |
| `setup/` | what builds the game on the player's PC |
| `src/` | the game's fixes, controllers, settings menu |
| `xboxrecomp/` | the toolkit, with this project's changes ([CHANGES.md](xboxrecomp/CHANGES.md)) |
| `achievements/` | the achievements (`list.json`) and the library that tells RecompLauncher about them |
| `packaging/` | makes the release zip |

### Building a release

On 64-bit Windows with Python 3.9 or newer, from a folder with a short path:

```
python packaging/package.py 1.0.0
```

It downloads the compiler, SDL2, Python and capstone, checks their checksums, and writes the zip to `dist`. It doesn't need the
game. Set `FG_KEEP=1` before starting the unpacked release to keep the translated code, in `recompdata/build.tmp`.
**Never post that folder or anything else from `recompdata`: it's the game.**

To add the recomp to RecompLauncher, `recomplauncher.json` goes in every release. The script puts it there.

## Licence

This project's code is under the [MIT licence](LICENSE). It comes with other people's work under their own licences, listed in
[THIRD-PARTY.md](THIRD-PARTY.md). Not affiliated with or endorsed by the game's makers or publishers, or the owners of Family Guy.
