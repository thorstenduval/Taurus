# Nokia X3-00 (RM-540) hardware reference

Everything we know about the hardware, consolidated, with the evidence behind it. "Confirmed" means read straight
from firmware code or Nokia's schematics. "Inferred" means a strong reading of indirect evidence. "Unknown" is a
to-do. Firmware addresses refer to the v11.00 Euro build unpacked into `firmware/rm540_11.00/v0/` (see
`firmware.md` for how).

## 1. Chips on the board (schematics `RM-540_schematics_v1.0_2wqa_51a.pdf`, board 2wqa_51a, 16.10.2009)

| Ref | Part | Role |
|---|---|---|
| D2800 | RAPS2_V4.1 / 4.11 (Nokia "RAP3GS2v4" family) | main SoC: ARM926EJ-S MCU + DSP + peripherals |
| N2200 | PEARL_V4.0E (pin compatible with GAZOO) | mixed-signal companion: power, audio codec, SIM, MMC, charging, battery measurement |
| (stacked on D2800) | Samsung MuxOneNAND + SDRAM | code/data flash and RAM, probably package-on-package |
| N7501 / N7502 | RF transceiver / front end | GSM radio (quad band, no 3G) |
| page 5 | BT + FM radio combo | Bluetooth, FM receiver |
| N2002 | USB transceiver | full-speed USB (12 Mb/s seen on the real phone) |
| LCD | QVGA 240x320, "SEIKO" module (info sb 0x57) | main display, DMA-fed, tear-effect pin |

## 2. CPU: ARM926EJ-S (confirmed)

- ARMv5TEJ. Evidence: ARMv5TE instructions present (CLZ, BLX register, SMULxy, QADD family), no ARMv6
  (no LDREX/STREX/REV/UXTB), ARM926-only CP15 idioms (test-and-clean D-cache `MRC p15,0,r15,c7,c10,3` /
  `c7,c14,3` loops, wait-for-interrupt `MCR c7,c0,4`, drain write buffer `MCR c7,c10,4`).
- Instruction sets needed: ARM (32-bit) and Thumb-1 (16-bit, incl. BL pairs and BLX). No Thumb-2.
  The code is ~85% Thumb (RVCT compiler, EABI: `__aeabi_*`).
- Jazelle: BXJ must behave as BX (Jazelle "not available" implementation; allowed by the architecture).
- Clock 299.52 MHz (HW config record 0x16 = 0x11DA5000 Hz). DSP 235.2 MHz.
- CP15 registers used by the firmware (from a full scan of MCUSW):
  c0 (ID, cache type), c1 (control), c2 (TTBR), c3 (domains), c5 (fault status, data + prefetch),
  c6 (fault address), c7 (cache/WB ops incl. test-and-clean, WFI), c8 (TLB invalidate all / by MVA, I and D),
  c9 (cache lockdown reads; TCM region regs c9,c1,0/1 not seen written so far), c10 (TLB lockdown),
  c13 (FCSE PID c13,c0,0 and context ID c13,c0,1: both written on context switch), c15 (`MRC p15,7,..,c7,c8,4`
  seen, probably a debug/test op).
  - **FCSE PID is written** (`MCR p15,0,r6,c13,c0,0` in the context-switch code at 0xF0864C54): the MMU must
    apply FCSE address remapping (VA < 32 MB → VA | (PID << 25)).
  - ID register values to return: main ID 0x41069265 (ARM926EJ-S r0p5), cache type 0x1D152152 (16 KB I, 16 KB D;
    unverified for this chip: read what the firmware expects if it checks).
- MMU: ARMv5 page tables (1st level: fault / coarse / section / fine; 2nd level: large 64 KB, small 4 KB with 4
  subpage APs, tiny 1 KB), domains (DACR), AP + S/R bits, alignment checking, high vectors (c1 V bit).
- Exceptions: high vectors at 0xFFFF0000 (see §6).

## 3. Physical memory map

| Physical | Size | What | Status |
|---|---|---|---|
| 0x00000000 | ≥128 KB window | **CS0: Samsung MuxOneNAND** (BootRAM/DataRAM + registers at byte offset 0x1E000) | inferred: loaders use OneNAND register offsets 0x1E440 (command), 0x1E480 (controller status), 0x1FE02 (ECC); kernel identity-maps phys 0 (1 MB) and again at 0xFF100000 |
| 0x04000000 | 1 MB+ | unknown (CS1?) | kernel maps it at 0xFF200000 |
| 0x08000000 | 16 KB | on-chip SRAM, called "PDRAM" | confirmed (HW config record 0x05: 0x4000 at 0x08000000; stacks at 0x08003E00/0x08004000) |
| 0x10000000 | 32 or 64 MB | SDRAM | confirmed base (loader prints "SDRAM at" 0x10000000); size comes from the boot ROM params, unknown: make it configurable, default 64 MB |
| 0x14000000 | 4 KB | probably SDRAM/EMIF controller | inferred (ADA pokes 0x14000000/0x100/0x440 next to memory test patterns; kernel maps it at 0xFFE00000) |
| 0x20020000 | 16 KB | peripherals | confirmed mapped by kernel |
| 0x20030000 | 40 KB | peripherals incl. GENIO pin control (0x20031C00) and reset/clock (0x20039000, 0x20039880) | confirmed |
| 0x20040000 | 12 KB | peripherals | confirmed |
| 0x20050000 | 12 KB | peripherals | confirmed |
| 0x20100000 | 1 MB | second I/O block (0x201FD800 used by loaders and kernel) | confirmed |
| 0x40000000 | 4 KB | interrupt controller | confirmed (§6) |
| 0xFFFF0000 | 64 KB? | boot ROM (inside the SoC; **not in any firmware file**) with ROM jump table at 0xFFFF0800 | confirmed address (HW config record 0x12) |

## 4. Kernel virtual memory (MCUSW)

Fixed I/O mappings (table at MCUSW 0xF0116538, entries `phys, size, virt, attr`):

| Virtual | Physical | Size |
|---|---|---|
| 0x00000000 | 0x00000000 | 1 MB (OneNAND window, identity) |
| 0xFFD20000 | 0x20020000 | 16 KB |
| 0xFFD30000 | 0x20030000 | 40 KB |
| 0xFFD40000 | 0x20040000 | 12 KB |
| 0xFFC00000 | 0x40000000 | 4 KB (interrupt controller) |
| 0xFFB00000 | 0x20100000 | 1 MB |
| 0xFFD50000 | 0x20050000 | 12 KB |
| 0xFFE00000 | 0x14000000 | 4 KB |
| 0xFFFF0400 | 0xFFFF0400 | 63 KB (boot ROM, identity) |
| 0xFF100000 | 0x00000000 | 1 MB |
| 0xFF200000 | 0x04000000 | 1 MB |

Code and data: MCUSW at 0xF0100000 (entry 0xF0100400), MCUSW1 at 0xF3000000, kernel globals at
0xD9500000–0xDA1FFFFF, FIQ code at 0xFE000000 (copied there at run time), exception vectors at 0xFFFF0000
(the first 0x400 bytes are RAM the kernel writes). These come from the page tables the loader and kernel build;
we do not have to know them in advance if the real loader runs (see `boot.md`).

## 5. Peripheral register blocks (offsets from 0x20000000; kernel references in brackets)

Names are guesses until the code touching them is understood. "Loader" means ADA/RAP3NAND touch it physically.

| Address | Seen registers | Notes |
|---|---|---|
| 0x20020700 | (2) | |
| 0x20022600–0x20023BFF | 0x22600 (27), 0x22800, 0x22C00, 0x22D00 (14), 0x23800–0x23B00 | |
| 0x20030300–0x200309FF | 0x30300 (31), 0x30320, 0x30400–0x30600, 0x30900 | |
| 0x20031C00–0x20031EFF | 0x31C00 (52), 0x31C80, 0x31CC0, 0x31D00, 0x31D40, 0x31E00 (15) | **GENIO**: pin mux/config. GENIO_INIT partition is a text table of `address bit value` for regs 0x31C10–0x31D70 |
| 0x20034000 | 0x34000, 0x34100 | |
| 0x20036400–0x200369FF | 0x36400 (32), 0x36600 (28), 0x36640, 0x36700, 0x36900 | loader: 0x36700, 0x36900 |
| 0x20038000–0x20039BFF | many; 0x39800 (20) | loader: 0x38800–0x39B44. 0x20039000: +8 ← 0xF00000, +4 ← 0 before reset; 0x20039880: +0x14 ← 2 = **generate SW reset** (RAP3NAND 0x18D6..0x18EE) |
| 0x20040280–0x200407FF | 0x40280, 0x40300, 0x40380, 0x40780 (20) | loader: 0x40300, 0x40600 |
| 0x20042400–0x20042DFF | 5 regs | |
| 0x20050000 | (2) | loader: 0x20050000 |
| 0x20100000–0x201FFFFF | 0x100000 (60), 0x100800 (31), 0x101000 (30), 0x1E4000 (14), 0x1FD800 (21) | |

Strategy: the emulator logs every access to unknown registers (address, width, value, PC) and returns 0 for
reads; we name and model blocks as the boot log demands.

## 6. Exceptions and interrupt controller (confirmed)

- Vector page: kernel copies a template (MCUSW 0xF0100D68) to 0xFFFF0000: `b .` at reset, `ldr pc,[pc,#0x14]`
  for the others, handlers in slots 0xFFFF0020 + 4*n. Installer `0xF0100AFA(index, handler, 0)`.
  Handlers: undef 0xF0100D38, SWI 0xF0100DC4, prefetch abort 0xF0100CBC, data abort 0xF0100C80,
  IRQ 0xF0705520, FIQ 0xFE000D20.
- Interrupt controller at phys 0x40000000 (virt 0xFFC00000):
  - `+0x08` read: number of the highest-priority pending enabled source, `0xFFFFFFFF` if none. The dispatcher
    loops `while ((n = [+8]) != -1) handlers[n]()`, n < 0xE5 (229 sources). Reading probably acknowledges.
  - `+0x90` read: IRQ entry returns immediately if non-zero (probably "IRQ masked/owned by other side").
  - `+0x80` is referenced right next to it (literal pool 0xFFC00080 beside the handler table).
  - Enable/mask/priority registers: unknown, find them in the driver that writes 0xFFC00000+x.
- Handler table at 0xD9C46398 (kernel RAM).

## 7. Flash: Samsung MuxOneNAND (confirmed type, size unknown)

- Strings: `MuxOneNAND (CS0) detected (Mfr: %04X, Dev: %04X, Rev: %04X)`, driver `RAP3NAND`, Samsung XSR 1.6
  flash stack (BML = block management layer: `BML Init error`, `BML Open error`).
- Page 2 KB ("sd_euro_2048"), block 128 KB (HW config mass memory record block size 0x20000) → 64 pages/block.
- Register interface (Samsung OneNAND, byte offsets in the CS0 window): BootRAM 0x00000, DataRAM 0x00400..,
  registers 0x1E000.. (16-bit): manufacturer ID 0x1E000, device ID 0x1E002, version 0x1E004, data buffer size
  0x1E006, boot buffer size 0x1E008, ..., start address 1..8 0x1E200.., start buffer 0x1E400, command 0x1E440,
  system config 1 0x1E442, controller status 0x1E480, interrupt 0x1E482, ECC status 0x1FE00, ECC results 0x1FE02...
  Exact IDs the loader accepts: unknown, find the ID check in RAP3NAND.
- Content: `flash.bin` from `tools/mcusw.py extract` = offsets 0..0x2B14000 of the code/data area. Block 0 holds a
  TOC (`ADA`, `3RD`), 0x20000 `TOC`, 0xA0000 `SWBL`/`ADA`/`R&D` entries. Language pack (PPM) at 0x01EE0000.
  The user-data image (`.fpsimage`, 176 MB, addresses from 0) belongs to a separate BML volume: placement unknown.

## 8. Boot ROM services (confirmed interface, unknown semantics)

- ROM jump table at 0xFFFF0800 (HW config record 0x12). Loaders call `0xFFFF0809` (Thumb entry at 0xFFFF0808).
- Every call passes r0 = pointer to a 16-byte descriptor: 12-byte UUID `ab0fbd96 af2ac271 d26264af` (also found
  at the start of PASUBTOC's header area) + u16 0 + u16 function number. Seen function numbers:
  0x10, 0x11, 0x14, 0x18, 0x1D, 0x22, 0x27. Some calls pass r2 = pointer to an output word (stub at RAP3NAND
  0x29DA returns `[sp]`).
- These are calls into the BB5 secure environment (protected applications PA_*). The emulator answers them
  (success + plausible outputs) and logs each call.

## 9. Things the real phone told us (for comparison)

Probed phone: firmware V 03.60 (21-10-09), product code <product code>, HW version 2000, platform build
ICPR91_09w39_RC, display "SEIKO". 64 PhoNet resources: 60 on device 0x00 (MCU), 2 on 0x7C, 2 on 0x80.
See `device-probe.md`.

## LCD interface (phys 0x20022600 = kernel 0xFFD22600) — from the kernel driver at 0xF02F97A0..0xF02FC2xx

Panel: 240x320 ("SEIKO" in the real phone; the firmware also knows "SHARP"). Driver functions (MCUSW virtual addresses):

| Function | Role |
|---|---|
| 0xF02F998C `lcd_cmd(byte)` | wait status bit 3, write status = 2 then 1, ctrl (+4) = `(cfg[4]&0x3F)<<18 \| (cfg[0]&0xF)<<20` (write command: 0x07600000 observed), data (+0x10) = command byte |
| 0xF02F99B4 `lcd_read(&byte)` | ctrl (+4) = 0x0BB40000 (read), then reads +0x10 twice; the second read is the answer |
| 0xF02F99CA | status (+8) = 2 |
| 0xF02F98F0 `lcd_write_bytes(buf, n)` | parameter/pixel bytes: ctrl = base \| 1<<18 \| (n-1), then packs 4 bytes per 32-bit word into +0x10 (1 µs delay per word) |
| 0xF02F99D4 `lcd_write_words(buf, nwords)` | same with 32-bit words (n*4 < 0x3FFFF), also writes +0x0C = 0x67 and five words from table 0xD9612684+8 to the command FIFO (+0x14) first |
| 0xF02F9A88 / 0xF02F9AFE | variants with a 5-word descriptor written to +0x14 and a DMA path (+0x3C = length, mode 4/8/9 changes +0x0C: 0x67 / 0x47) |
| 0xF02FB9BC | DMA update ("QVGA LCD DMA TIMEOUT!!!" at 0xF02FBA19) |

Registers: +0x04 control word (direction/length), +0x08 status (bit 3 = ready; 1/2 written as reset/ack), +0x0C mode,
+0x10 data FIFO (32-bit), +0x14 command/descriptor FIFO (5 words), +0x3C DMA length.

Panel identification (0xF02FC0BC..): commands 0xDA/0xDB/0xDC read ID1/ID2/ID3 into 0xD971F6EF.., printed as
`Id1=%x, Id2=%x, Id3=%x`. An answer equal to the command byte, 0x00 or 0xFF counts as "no ID". The panel table at
0xF07D5B34 has 16-byte records {init script A ptr, init script B ptr, ID1, ID2, display code, 0}; the fully specified
pair is ID1=0xE3, ID2=0x91 (display code 0x41); others use 0xFF as wildcard (0x83/0xFF, 0xE3/0xFF, 0xFF/0xFF).
The emulator answers 0xE3 / 0x91 / 0x01 (src/machine/raps2.cpp), so the driver identifies a panel.

Init scripts (e.g. 0xF07D6336 / 0xF07D6304) are u16 streams: high byte = payload, low byte = type: 0x20 = command
(0x11 sleep out, 0x36 memory access control, 0x26 and 0x3A (pixel format) with parameters 0x0140 = 320, 0x0740 ...,
0x29 display on), 0x80 = delay (0x78 = 120 ms), 0x00 = parameter; 0xFFFF ends. Pixels are sent as 3 bytes (R, G, B)
by the panel self-test at 0xF02FA416 (`st_lcd_test`), i.e. 18/24-bit colour.

Status: the framebuffer model (src/hw/lcd.*, `Raps2::lcd`) and SDL window (`--window`, `--lcd-ppm FILE`) exist, but the
register interface is only partially decoded and nothing drives the framebuffer yet; the kernel stalls before the
panel init (boot waits, see STATUS.md).
