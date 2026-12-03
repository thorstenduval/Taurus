# Taurus status

Research stage. No emulator code yet. Findings: `docs/device-probe.md` (the real phone), `docs/firmware.md`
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

## Next

1. HW config layout: done (docs/firmware.md). Still open: how its pointer reaches MCUSW (r0–r3 / fixed address) and the loader's MMU setup.
2. Find the users of the ROM jump table (0xFFFF0800, inside the boot ROM) in MCUSW: what the firmware expects from the boot ROM.
3. Minimal harness (Unicorn or a QEMU machine, decide): load MCUSW/MCUSW1, fake the HW config, enter at
   0xF0100400, log every unmapped I/O access. That log becomes the peripheral to-do list.
4. Name the peripheral blocks (timer, UART/XTI, DMA, LCD, NAND, clocks) from the code that touches them.
5. DSP core: identify the architecture of DSP0.
