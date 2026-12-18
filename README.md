# Commandos: Behind Enemy Lines — static recompilation

Commandos: Behind Enemy Lines (Pyro Studios / Eidos, 1998), **statically
recompiled to C** and run natively on modern Windows: in a scalable window or
borderless full screen, at the original 4:3, with the full-length FMV videos.

The toolkit is [sp00nznet/pcrecomp](https://github.com/sp00nznet/pcrecomp)
(MIT), kept in `pcrecomp/` with the fixes listed below. Its `LICENSE` and
`NOTICE` files are kept there.

> **No game files are included, and none are downloaded for you.** You need your
> own copy of Commandos. The recompiled C is generated on your machine from your
> copy, and it stays on your machine: it is gitignored, like the game itself.

| Main menu | In game |
|---|---|
| ![Main menu of the recompiled game](screenshots/1.png) | ![Gameplay in the recompiled game](screenshots/2.png) |

## What works

| | Status |
|---|---|
| Intro and mission videos | Play in the window (DirectShow) with sound |
| Menus, briefings, missions | Work, tested into the first missions |
| Saving and loading | Works with the 2009 release (see below) |
| Window | Scalable window or borderless full screen (**F11**), 4:3 kept, sharp or smooth scaling |
| Mouse | Mapped to the scaled picture, in a window and in full screen |
| Speed | The game's own timing; the picture is drawn on its own thread |
| CD music (red-book audio tracks) | Not yet |
| Multiplayer | Not tested |

### Added here (on top of pcrecomp)

- **Windowed DirectDraw.** Commandos is an exclusive full-screen 640x480x16
  game. Its DirectDraw calls are now served in a window: the display-mode
  change is only recorded, the primary surface is an offscreen stand-in, and
  the game's surfaces get the 16-bit format it expects. Each frame is
  converted (through a 65,536-entry table) and shown by the presenter on the
  GPU, scaled to the window.
- **Speed.** Showing a frame on the game's own thread waited for the display
  and slowed the game almost to a stop. Frames are now handed to a separate
  presenter thread, so the game never waits for the screen.
- **The window.** The game believes it owns a 640x480 screen: the pointer,
  screen metrics and its own window size and moves are translated, so F11 and
  resizing work, and the title bar stays.
- **Focus.** The game paused and rebuilt every surface when it lost focus,
  which is right for exclusive full screen but not for a window. It is kept
  active.
- **Registry and CD.** The game's install key (`HKLM\SOFTWARE\Pyro\Commandos`)
  lives in a private registry file, not in Windows'. A folder can stand in as
  the CD drive (`--cd DIR`), for versions that check for the disc.
- **Registry functions** `RegQueryInfoKeyA` and `RegEnumValueA` were added to
  native32's private registry.

## Which version of the game

Use the **2009 digital re-release** (the one installed as `comandos.exe`
with `WARGAME.DIR`, `MSS32.DLL` and the `DATOS`, `VIDEO` and `OUTPUT`
folders). It has the full-length videos and saving works. Saves and settings go
to `Documents\Pyro Studios\Commandos\OUTPUT`.

The project was started on a rare 1998 CD. Its `Comandos.exe` turned out to be
a **pre-release build** (its own text says multiplayer is "available in the
final version"), and saving is disabled in it, also in the original
full-screen mode. It still runs with this project: its copy protection reads
four decoy `.AFP` files from the CD, which `tools/make_afp.py` rebuilds from
the disc image as sparse files.
It also plays a quarter faster than the release: it holds each frame to 40 ms
(25 a second), the release to 50 ms (20 a second).

## On a Mac

`pcrecomp/tools/macport/macport.py` builds a native `.app` for Apple silicon
from the same lifted code, with the GOG copy of the 2009 release as the game.
See [pcrecomp/docs/MACOS.md](pcrecomp/docs/MACOS.md).

## Layout

```
pcrecomp/           the recompiler toolkit and the native32 runtime
commandos-recomp/   the Commandos project: lifting scripts, the Windows host
screenshots/        the pictures above
```

Keep the two folders side by side: the build looks for `..\pcrecomp`.

---

## 1. Build

You need Windows 10/11 and about 3 GB of free space:
- **Python 3.10+** with `pefile` and `capstone`;
- **Visual Studio 2022** or its free *Build Tools*, with the
  *Desktop development with C++* workload (it includes CMake and Ninja).

From `commandos-recomp\`:

```powershell
py -3 -m pip install --user pefile capstone
```

Link your game folder (the one with `comandos.exe`) as `game`:

```powershell
cmd /c mklink /J game "D:\Games\Commandos"
```

Recompile it to C (about two minutes):

```powershell
py -3 tools\rebase.py; py -3 tools\catalog.py; py -3 run_lift.py
```

Build `build\commandos.exe` (several minutes; the generated C is large):

```powershell
.\build.cmd
```

`rebase.py` warns that the exe is not the one it was written for: the 2009
exe is a different build from the 1998 one. That is expected.

## 2. Play

From `commandos-recomp\`:

```powershell
.\build\commandos.exe --run
```

| Key | Effect |
|---|---|
| **F11** or **Alt+Enter** | Borderless full screen / window |
| **F12** | Scaling: sharp or smooth |
| **F10** | Window settings |
| **F9** | Colour |

The window's place, size and settings are kept in `build\commandos.ini`.

To keep a log (useful if something breaks):

```powershell
.\build\commandos.exe --run 2>&1 | Tee-Object -FilePath play.txt
```

If the game crashes, the report is at the end of the log, with the
recompiled source line.

## 3. Options

| Option | Effect |
|---|---|
| `--classic` | The original exclusive full screen (640x480), no window. Add `--bpp 16` |
| `--fps N` | Limit frames a second (default: no limit; the game times itself) |
| `--vsync 0/1` | Wait for the display (default on; it runs on its own thread) |
| `--cd DIR` | A folder to act as the CD drive (default: the game folder's parent) |
| `--watchdog S` | Report where the game is after S seconds, then quit |
| `--profile S N` | Sample for N seconds from S: busiest functions, frames a second |
| `--key S VK` | Send key VK to the game at S seconds (for tests) |

## Credits and licence

- Recompilation toolkit: **sp00nz**
  ([pcrecomp](https://github.com/sp00nznet/pcrecomp)), MIT. See
  `pcrecomp/NOTICE` and `pcrecomp/LICENSES/`.
- The Commandos project and the additions in this repository are under the
  same MIT licence.
- Commandos: Behind Enemy Lines is © Pyro Studios / Eidos Interactive. This
  repository contains none of its code or data.
