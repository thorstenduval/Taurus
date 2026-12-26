# Taurus

A full-system emulator for the **Nokia X3-00** (RM-540, Series 40 6th edition, BB5 platform), written in C++17. It emulates the
ARM926EJ-S core, MMU and the peripherals the firmware needs, and runs the phone's **original firmware** unmodified apart from a
small set of high-level patches (HLE) where hardware is not modelled (modem, SIM, DSP, secure services).

**Status: research prototype.** The firmware boots to the Series 40 UI: first-start date/time screen, home screen and main menu
render correctly (themes, animated wallpaper, fonts and text included), the keypad and clock work, settings and files are kept between
runs, and the preinstalled Java games start (Block'd, Bounce Tales and City Bloxx were tried) with
music and sound effects. Missing: key tones, radio, modem/SIM/network. With the x86-64 JIT it runs in real time on a 2012 laptop; other hosts use the (much slower)
interpreter. See [`docs/progress-log.md`](docs/progress-log.md) for the detailed state and next steps.

> **No firmware is included, and none will be.** Nokia's firmware is copyrighted; you must supply your own legally obtained
> copy. This project is not affiliated with or endorsed by Nokia/HMD. "Nokia" and "Series 40" are trademarks of their owners.

## Build

Requires a C++17 compiler and CMake. SDL2 (found via `sdl2-config`) is optional and enables the window.

```sh
cmake -B build -G Ninja        # or omit -G Ninja for Makefiles
cmake --build build
ctest --test-dir build         # unit tests
```

## Preparing the firmware

The emulator expects these (git-ignored) files, produced from an RM-540 v11.00 product package with the scripts in `tools/`
(`pip install -r tools/requirements.txt`; `capstone` is only needed for the disassembly helpers):

```sh
python3 tools/mcusw.py extract rm540__11.00.mcusw firmware/rm540_11.00/v0     # flash.bin + partitions
python3 tools/mcusw.py merge rm540__11.00.ppm_b firmware/rm540_11.00/v0/flash.bin   # language pack (text, fonts, themes)
python3 tools/cnt_image.py rm540__11.00.image_b_* firmware/rm540_11.00/c_drive.img  # C: drive (FAT16) from the content image
python3 tools/cdrive_lite.py                                                  # optional: c_drive_lite.img without preinstalled Java suites (use with TAURUS_LITEC=1)
```

## Run

```sh
./build/taurus                 # opens a window (SDL2 build), real-time paced
./build/taurus --headless --max-insns 1000000000 --lcd-ppm out.ppm
./build/taurus --help          # all options (scripted key presses, probes, breakpoints, logging)
```

Keys: arrows, Enter/Space = OK (centre), Q/F1 and W/F2 = soft keys, E/F3 = call, R/F4/Esc = end (hold: phone off), digits, `-` = `*`, `=` = `#`.
The first start shows the date/time screen; use the keys to set it and choose Save. It also installs the Java applications, which
takes about half a minute.

The window keeps the phone's memory (C: drive, settings flash, clock) in `./state`; `--state DIR` picks another folder, `--no-state` keeps
nothing, `--factory-reset` starts over. Headless runs keep nothing unless `--state` is given. About 20 s after the last key the phone
switches its display off: the window dims and the picture (clock included) stands still until the next key.

Files (midi, mp3, Java games, pictures, themes) get onto the phone without USB: drop them on the window and press Cmd+R (Ctrl+R) to restart
the phone, or start with `./build/taurus --put song.mid --put game.jar`. They land in the matching Gallery folder or in Apps > Games.

Sound goes to the default output device; `--wav FILE` records it, also in headless runs.

Debugging is driven by `TAURUS_*` environment variables (profiler, ISI/OS message logs, Pearl/I2C logs, ...); they are
documented where they are defined and in the progress log.

## Layout

- `src/cpu` ARM926EJ-S interpreter and x86-64 JIT ([`docs/jit.md`](docs/jit.md)), MMU/TLB, CP15 · `src/mem` bus · `src/hw` OneNAND, interrupt controller, CBUS/Pearl, LCD, keypad
- `src/machine` the RAPS2 SoC model · `src/boot` boot ROM services and firmware patches · `src/debug` firmware hooks · `src/frontend` CLI/SDL
- `tools/` firmware container/image tools, disassembly helpers, and read-only probes for a real phone over USB
- `docs/` reverse-engineering notes (`firmware.md`, `hardware.md`, `kernel.md`, `boot.md`, `cpu.md`) and the progress log
- `tests/` unit and system tests

## License

GPL-3.0-or-later, see [`LICENSE`](LICENSE).
