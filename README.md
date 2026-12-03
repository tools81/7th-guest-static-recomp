# The 7th Guest (CD-i): static recompilation

This project turns the Philips CD-i release of *The 7th Guest* (USA, disc 1)
into a native Windows program. The game's 68000 code is translated ahead of
time into C. A runtime provides the parts of the CD-i the code expects:

* the CD-RTOS (OS-9) kernel and the CD file manager;
* the video decoder, with a Direct3D 11 presenter;
* the ADPCM audio processor;
* the **Digital Video cartridge**: MPEG-1 video and audio, decoded with the
  vendored [pl_mpeg](https://github.com/phoboslab/pl_mpeg) (MIT).

The disc image is not included. You need your own copy.

## Building and running

Requirements: Windows 10+, Visual Studio 2022 (C compiler), CMake 3.19+ and
Python 3.8+.

1. Put the disc image in `rom/` (raw 2352-byte sectors):
   `rom/7th Guest, The (USA) (Disc 1) (The Game).bin` and `.cue`.
   Any name works as long as there is one `.cue`/`.bin` pair. You can also pass
   the path as an argument.
2. Run `build.bat`. It extracts the program modules, recompiles them into
   `gen/`, builds with MSVC and copies `t7g.exe` to the project root.
3. Run `t7g.exe`.

The build links the C runtime statically and needs nothing besides Windows 10
or later, so `t7g.exe` runs on its own.

After changing only the runtime, a quicker rebuild is
`cmake --build build\cmake --config Release --target game`, then copy
`build\cmake\Release\t7g.exe` to the root. After changing `tools/` or
`discovered.txt`, run `python tools\gen.py` first.

### Controls

| Input | Action |
|-------|--------|
| Arrow keys (Shift = faster), left stick, d-pad | Move the hand cursor |
| Z, Space, A / pad A | Button 1 (select) |
| X, Ctrl, S / pad B or Y | Button 2 |
| C, Enter / pad X or Start | Both buttons |
| F2 / F3 / F4 | Quicksave / next slot (1–10) / quickload |
| F7 | Run-ahead on/off |
| F8 | Motion smoothing on/off |
| F9 / F10 / F11 (or Alt+Enter) | Aspect mode / filter / fullscreen |
| Tab (hold) | Run without frame pacing |
| Esc | Quit |

Filters (F10): sharp, smooth (bicubic), CRT, nearest, **Cartoon HD** and
**Cartoon HD+**. Cartoon HD is an edge-adaptive upscale: where neighbouring
pixels differ strongly the blend between them is squeezed into a narrow ramp,
so edges stay crisp at any size while gradients stay smooth, and a small
bilateral filter flattens noise and dithering inside areas of similar colour.
Cartoon HD+ adds soft brightness banding, a little extra colour and dark
outlines where the brightness changes sharply.

Saved games and the CD-i NVRAM go to `saves/` (`nvr_7th_guest` holds the
game's save slots). Settings (`saves/settings.ini`) are remembered between
runs.

The game shows the storybook introduction only when `nvr_7th_guest` doesn't
exist yet, which on a CD-i means the first time it is played. After that it
starts in the house. To see the introduction again, move that file out of
`saves/` (this also sets aside your saved games) and put it back afterwards.

### Quicksaves, run-ahead and motion smoothing

* **Quicksaves** (F2/F4, ten slots chosen with F3) capture the whole machine
  and are written to `saves/quicksave_NN.sav`, so they survive restarts. They
  do not include the game's own NVRAM saves: loading a quicksave leaves those
  as they are. A quicksave only loads in the build that made it.
* **Run-ahead** (on by default) cuts the input lag by one field (about 17 ms).
  After each field the machine state is saved, one more field is run with the
  same input and shown, and then the state is put back. Speculative fields
  are muted and write nothing to disk, and the real fields, which are never
  shown, are not drawn.
  Headless runs leave it off unless `--runahead 1` is given.
* **Motion smoothing** (on by default). The display already runs at 60 fields
  a second, and the only sprite, the hand cursor, moves every field. The
  movies, though, run at 25 pictures a second. With smoothing on, each field
  shows the newest picture blended with the previous one in proportion to
  where the field falls between them, so movie motion changes every field.
  This is display-only (the game's timing and events are unchanged) and
  delays each picture by up to one picture period (40 ms).

How the save states work (`runtime/snapshot.h`): every piece of machine state
is either a static variable of an emulation module, which `EMU_STATE_BEGIN`
places in the `.emd`/`.emb` linker sections, or a block of the emulation
heap, a fixed-address arena that also holds the 68000 address space. A
snapshot copies those sections and the arena. The program is linked at a
fixed base, so pointers inside a snapshot stay valid from run to run. Host
state (window, GPU, audio device, settings) lives outside both. Run-ahead
copies only the arena pages that Windows' write watch reports as changed.
Snapshots are taken only where no translated code is on the host stack: the
dispatcher hands each finished field to the host (`host_frame`), and
`F$Sleep` unwinds back to the dispatcher after every field and is re-entered
at its own address.

## Installing and distributing

`package.bat` (or `tools\package.ps1`) builds the game, then writes to `dist\`:

* `T7G-Recomp-<version>-portable.zip`: unzip and run. The first start asks for
  the folder with the disc image and records it in `t7g.ini`.
* `T7G-Recomp-<version>-setup.exe`, if [Inno Setup 6](https://jrsoftware.org/isinfo.php)
  is installed (`installer\t7g.iss`). It installs per user without
  administrator rights, by default to `C:\Games\The 7th Guest CD-i Recomp`,
  and asks for the disc image folder.

Neither contains the disc image. The program is portable: saves, quicksaves,
settings, the log and downloaded updates stay in its own folder (`saves\`,
`t7g.ini`), never in AppData or the registry. No command-line switch is
needed for that; `--portable` is accepted and does nothing.

`t7g.ini`, next to the program:

| Key | Meaning |
|-----|---------|
| `rom=` | Folder, `.cue` or `.bin` of the disc image |
| `update_check=0` | Don't look for new versions |

### Updates

At start-up the game asks the GitHub API for the latest release of
`UPDATE_REPO` (set in `CMakeLists.txt`). If its tag is a newer version than
the running build and it has a `*-portable.zip` asset, the game offers to
install it. The zip is downloaded to `saves\update\`, and a PowerShell
script waits for the game to exit, copies the new files over the program
folder (leaving `saves\`, `rom\` and `*.ini` alone) and starts the game
again. `--no-update` skips the check; `--update-yes` installs without asking.

### Making a release

1. Set the new version in `CMakeLists.txt` (`project(... VERSION x.y.z)`).
2. Run `package.bat`.
3. Create a GitHub release tagged `vx.y.z` and attach both files from `dist\`.
   The updater needs the `-portable.zip` asset.

## What works

These were checked in headless runs (frame dumps and logs):

* the Philips logo, the title sequence and both intro storybook movies, with
  MPEG video and audio;
* the house: walking between rooms (MPEG transition movies), looping
  background music and sound effects;
* the Ouija-board game menu and the quit path (copyright credits, then the
  program exits);
* random-input runs (`--fuzz`) of 15 minutes each with several seeds, which
  ended without errors.

Not yet checked in detail: the individual puzzles, Stauf's ghost scenes in
every room, saving and loading through the menu, and the end of the game. The
CD-i release spans two discs. Only disc 1 is set up here.

## How it differs from the CD-i template

* **FMV.** `runtime/fmv.c` implements the `/mv` and `/ma` drivers. CDFM plays
  hand the same one-sector PCL lists to the MPEG drivers, which demultiplex
  each sector as it arrives (see `docs/CDI_NOTES.md`). The picture replaces the
  backdrop when the ICM external-video bit is set.
* **Code discovery.** cdi_t7g calls most routines through `jsr d16(a6)` into a
  table of `jmp abs.l` stubs. `tools/analyze.py` resolves these, along with
  several heuristics for unreferenced functions. Addresses found only at run
  time are listed in `discovered.txt`. Any that the runtime still meets are
  interpreted and appended to `saves/undiscovered.txt`, which the next
  `gen.py` picks up.
* **Timing.** Emulated time counts approximate 68000 clocks per instruction,
  not instructions. The game starts using data a few sectors after the CD
  signal that announced it, so it only works if the CPU is about as slow as
  the real one. The default effective rate is 10 MHz (`--cpu-mhz`). At 25 MHz
  and above, scripts run into memory that hasn't been loaded yet and the game
  crashes.

## Layout

| Path | Contents |
|------|----------|
| `game.json` | Modules to recompile: `cdi_loader` (boot) and `cdi_t7g` (the game, chained to at start-up) |
| `discovered.txt` | Extra entry points that static analysis can't find |
| `tools/cdi_extract.py` | Green Book filesystem reader. It skips the 624 MB `green` stream file unless `--all` is given. |
| `tools/m68k.py` | MC68000 decoder and the instruction clock model |
| `tools/analyze.py` | Code discovery |
| `tools/gen.py` | 68000→C generator |
| `runtime/os9.c` | OS-9 kernel: processes (fork/chain/exit), signals, alarms, paths, NVRAM, CSD, system globals |
| `runtime/cdfm.c` | CD file manager: reads and real-time SS_Play |
| `runtime/fmv.c` | Digital Video cartridge: MPEG video (`/mv`) and audio (`/ma`) |
| `runtime/third_party/pl_mpeg.h` | MPEG-1 decoder (MIT), with one local change marked `[recomp change]` |
| `runtime/video.c` | Display control (FCT/LCT), plane renderer, FMV compositing, cursor |
| `runtime/snapshot.c` | Save states: the emulation heap and machine snapshots |
| `runtime/frame.c` | Each frame on the host side: present, input, run-ahead, quicksaves, on-screen messages |
| `runtime/update_win32.c` | Update check and installer |
| `runtime/render_d3d11.c` | Direct3D 11 presenter and filters |
| `installer/` | Inno Setup script and the files shipped with the game |
| `tools/package.ps1` | Builds the portable zip and the installer |
| `runtime/audio.c` | ADPCM sound maps and attenuation, plus mixing in MPEG audio |
| `runtime/host_win32.c` | Window, input, audio output, pacing, scripted and fuzz input |
| `docs/CDI_NOTES.md` | CD-i facts and API codes, including the DV cartridge calls |

## Debugging

* `saves/recomp.log` lists unimplemented calls. Fatal errors add a register
  dump, a stack backtrace and `saves/ramdump.bin`.
* Options:
  * `--trace` / `--trace3` log system calls, signals, CD plays and FMV events.
  * `--headless --frames N --dump K` runs without a window and writes every
    Kth field as a BMP.
  * `--script "field:key:dur,..."` scripts input (keys `1 2 L R U D`).
  * `--fuzz SEED` drives the game with random input.
  * `--wav out.wav` records the audio.
  * `--cpu-mhz N` sets the effective CPU clock.
  * `--runahead 0|1` overrides the run-ahead setting.
  * `--no-update`, `--update-yes`: skip the update check, or install an update
    without asking.
  * `--gpu-shot N` saves the GPU's output for presented frame N as
    `gpu_shot.bmp` (to check the filters).
  * `--saves DIR` uses another folder for saves, settings, logs and dumps.
    Use it for test runs so they don't create the game's save file in
    `saves/`, which would skip the introduction.
  * `--interp` executes everything in the interpreter.
* Headless runs are deterministic, so a failure found with `--fuzz` can be
  replayed exactly.
