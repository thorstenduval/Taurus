# Taurus status

Research stage plus the M1 CPU core (`src/`). Findings: `docs/device-probe.md` (the real phone), `docs/firmware.md`
(firmware layout, memory map, boot chain, interrupts). Schematics: `docs/RM-540_schematics_v1.0_2wqa_51a.pdf`
(local only, git-ignored).

## Known

- Hardware: RAPS2 v4.1 (RAP3GS2v4 family) with an **ARM926EJ-S** (ARMv5TE) and a DSP; PEARL companion ASIC;
  MuxOneNAND flash; SDRAM; QVGA LCD over DMA.
- Firmware v11.00 (Euro) unpacked: `python3 tools/mcusw.py extract <file>.mcusw firmware/rm540_11.00/v0 0`.
  Not encrypted. Main images: MCUSW at 0xF0100000, MCUSW1 at 0xF3000000 (virtual).
- Memory: on-chip SRAM 16 KB at 0x08000000; SDRAM at 0x10000000 (confirmed); MCU ~300 MHz, DSP 235.2 MHz; peripherals 0x20020000–0x20052FFF and
  0x20100000; interrupt controller 0x40000000; boot ROM at 0 (not in the firmware: must be faked).
- Boot: ROM → ADA → RAP3NAND (builds the HW config block) → MCUSW entry 0xF0100400.

## Plan

Design: `docs/design.md`. Hardware reference: `docs/hardware.md`. Boot path and HLE boot ROM: `docs/boot.md`.
Milestones M1 (CPU) → M2 (machine + HLE ROM, ADA runs) → M3 (OneNAND, loaders run) → M4 (kernel runs) →
M5 (first LCD frame) → M6 (input).

## Progress

- Research done: see docs.
- M1 (CPU core): implemented and tested, see `docs/cpu.md`. Build: `cmake -S . -B build -G Ninja && cmake --build build`;
  tests: `ctest --test-dir build`; differential fuzzer: `.venv/bin/python tools/cpu_diff.py`.

## Where it stands (2026-12-04, session paused)

- M1 CPU core: done (unit tests + 48k Unicorn fuzz cases, 0 divergences).
- M2/M3: done. HLE boot ROM → real ADA → real RAP3NAND (OneNAND model, CBUS stub, printf hooks show the
  loaders' own logs) → MCUSW authenticated and entered at 0xF0100400. Run:
  `./build/taurus --flash firmware/rm540_11.00/v0/flash.bin --max-insns 30000000`
- M4 in progress: kernel runs ~30M instructions, then spins in delay loop 0xF0310BC2 polling the free-running
  counter at 0x2003948C (stubbed as a constant). Next: model the timer block at 0x20039480 (tick rate from
  0xF0310BC2), find the OS tick IRQ, wire src/hw/intc.cpp (new, uncommitted-then-WIP) per docs/kernel.md.
