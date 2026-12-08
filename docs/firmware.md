# Firmware

## Source

The firmware is **not** distributed with this repository and has to be obtained separately by the user (it is Nokia's copyright).
Development used the RM-540 v**11.00** (Euro) product package, kept in `firmware/` (git-ignored). The probed phone ran 03.60.

| File | Size | What |
|---|---|---|
| `rm540__11.00.mcusw` | 27 MB | main firmware (MCU SW): bootloaders + S40 + ISA cellular stack |
| `rm540__11.00.ppm_b` | 6 MB | language pack (PPM) |
| `rm540__11.00.image_b_0581201_009` | 18 MB | content (CNT) image |
| `rm540__11.00_sd_euro_2048.fpsimage` | 176 MB | user/content file system image |
| `*.dcp`, `*.vpl`, `*.spr`, `*_signature.bin`, `*.bin` | small | product config, flashing list, signatures, simlock |

## The MCU file is NOT encrypted

- Container format: parsed by `tools/mcusw.py` (see "Container format" below). Unpacked to
  `firmware/rm540_11.00/v0/` (flash.bin + one .hdr/.bin pair per partition).
- 64k readable strings. Little-endian ARM, mostly Thumb (17.6k `bx lr` Thumb vs 2.9k ARM). RVCT/EABI (`__aeabi_*`).
- Platform build `ICPR91_10w21` (the probed 03.60 phone reports `ICPR91_09w39`).

## CPU core: ARMv5TE, almost certainly ARM926EJ-S

- ARMv5TE instructions present (CLZ 147, BLX reg 89, SMULxy 1336); ARMv6 ones absent (LDREX/STREX 0, REV 0).
- CP15 usage is ARM926-style: `MRC p15,0,rX,c7,c10,3` (test-and-clean D-cache loop), `MCR c7,c14,1`,
  `MCR c7,c0,4` (wait for interrupt), `MCR c7,c10,4` (drain write buffer). QEMU has an arm926 CPU model.

## Hardware named by the boot strings

- Flash: **MuxOneNAND** on CS0 (`MuxOneNAND (CS0) detected (Mfr: %04X, Dev: %04X, Rev: %04X)`), NAND driver `RAP3NAND`.
- RAM: SDRAM / DDR (`%cDR %d MB (%dbit) configured (%d kHz)`, `No SDRAM found`).
- Boot chain: SWBL → `Naloext` (copied to SDRAM, then authenticated: `Naloext authentication failed`), TOC with
  `PASUBTOC`, `PAPUBKEYS` (signature checks to stub in an emulator).
- `Set MCU/DSP speed: %d kHz/%d kHz`, `Set Gazoo VCore (%d uV)`: a DSP alongside the MCU; the companion ASIC
  driver is shared with GAZOO.
- `XTI enabled`, `XTI pipe cleaner`: XTI trace port (Nokia's debug trace).
- Display: `QVGA LCD DMA TIMEOUT!!!`, LCD tear pin detection, optional secondary LCD probing.

## Container format (`tools/mcusw.py`)

- File header: `0xB2`, u32 BE header length, u32 BE record count, then records `tag, len, value`
  (tag `0xEE` has a 16-bit length). Records include `BB5`, `XSR 1.6`, flash geometry, `Elf2flash` versions,
  and NPC/CCC/HWC names.
- Then blocks: `type, 0x01, subtype, sublen, sub[sublen], header-checksum byte, data`.
  - type `0x54` sub `0x17` (plain, 14-byte sub): `00 03 00, u16 csum, 1 byte, u32 len, u32 flash addr`.
  - type `0x5D` sub `0x27`/`0x28` (named): `4 bytes variant id, 16-byte hash, 12-byte name, 00 03 00, u16 csum,
    u32 len, u32 flash addr, [extra]`.
- Every named block appears twice with different variant ids (`7b045400`, `38f31275`) and different content:
  probably one signed set per chip revision (schematic: `RAPS2_V4.1/4.11`). `extract FILE OUT 0|1` picks one.
- Addresses are OneNAND flash offsets. 136 blocks, 0x1a20400 data bytes, flash image 0x2b14000 bytes.

## Flash layout (v11.00, variant 0)

| Flash offset | Partition | Size | What |
|---|---|---|---|
| 0x00000 | (TOC) | 0x400 | block 0: entries `ADA`, `3RD` |
| 0x20000 | (TOC) | 0x200 | `TOC` |
| 0xa0000 | (TOC) | 0x400 | `SWBL`, `ADA`, `R&D` entries |
| 0xa0800 | KEYS | 0x600 | public keys |
| 0xa0e00 | ADA | 0x400 hdr + 0x1e00 | **1st-stage loader**: reads TOC, copies "Naloext" to SDRAM, authenticates it |
| 0xa3400 | PRIMAPP | 0x200 + 0x400 | small stub |
| 0xa4000 | RAP3NAND | 0x400 + 0x10600 | **2nd-stage loader** ("Loader extension", Mar 17 2011): boot mode, copy + authenticate + zlib-decompress images, build HW config |
| 0xc0000 | PASUBTOC | 0xd600 | 12 protected applications: PA_ESN, PA_SD, PA_OTI, PA_SIMLOC30, PA_SWD, PA_DIV, PA_DRM, PA_CCC, PA_CRYPT, PA_ECCKP, PA_RSAKP, PA_FOTA |
| 0xdf000 | PAPUBKEYS | 0x600 | keys for the PAs |
| 0xe0000 | UPDAPP | 0x400 + 0x6fc00 | firmware update agent (loads at 0xF0100400 instead of MCUSW) |
| 0x3e0000 | DSP0 | 0x400 + 0x1ff600 | DSP code, 32-bit words byte-reversed. Test names `ST_CDSP_*`, `SKYWORKS` |
| 0x5e0000 | MCUSW | 0x400 + 0x7bfc00 | **kernel + core**, loads at **0xF0100000** (code at 0xF0100400) |
| 0x10e0000 | MCUSW1 | 0x400 + 0xc68600 | **S40 UI + apps**, loads at **0xF3000000** (code at 0xF3000400) |
| 0x1ec0000 | GENIO_INIT | 0x400 + 0x1a00 | text table of pin config: `addr bit value`, regs 0x00031C10..0x00031D70 |
| 0x27c0000 | ISA+DYNSW | 0x400 + 0x353c00 | 8 ELF shared libs: libc, libdl, libsystem, libosb, libxml2, libwebkits40, libwks40platform, libs40dc/sa |

Load addresses from string-pointer voting (`tools/findbase.py`): MCUSW 3016 hits vs 358 runner-up; MCUSW1 7973 vs 552.
ADA and RAP3NAND are position-independent (no absolute string pointers).

## Memory map so far

| Address | What | Evidence |
|---|---|---|
| 0x08000000–0x08004000 | 16 KB on-chip SRAM | loaders: stack 0x08003E00, boot ROM params saved at 0x08003EF0; MCUSW entry sets SP = 0x08004000 |
| 0x10000000– | SDRAM (physical, probably) | RAP3NAND globals at 0x10008000–0x1000C000; `hw_conf: SDRAM: %d MB at %08X` |
| 0x14000000 | probably SDRAM controller | ADA writes 0x14000000/0x100/0x440 next to memory test patterns |
| 0x20000000– | peripherals | ADA uses 0x20031C80/0x20031CC0 = GENIO_INIT regs + 0x20000000; also 0x20036xxx, 0x20038xxx–0x20039xxx, 0x20040xxx, 0x20050000, 0x20100000, 0x201FD800 |
| 0xF0100000 | MCUSW (virtual; MMU on when it starts) | entry code runs at 0xF01004xx |
| 0xF3000000 | MCUSW1 (virtual) | |
| 0xD9500000–0xDA1FFFFF | kernel globals (virtual) | >20k literal refs from MCUSW |
| 0xFFD00000–0xFFDFFFFF | **virtual window onto physical 0x20000000** | same register offsets as the loaders' physical ones (table below) |
| 0xFFB00000–0xFFBFFFFF | **virtual window onto physical 0x20100000** | loaders use 0x201FD800, kernel 0xFFBFD800 |

### Peripheral blocks (offsets inside the 0x20000000 window; kernel refs in brackets)

Names are unknown yet; identify by the code that touches them.

| Offset | Registers seen | Notes |
|---|---|---|
| 0x20700 | 0x20700 (2) | |
| 0x22600–0x23B00 | 0x22600 (27), 0x22800, 0x22C00, 0x22D00 (14), 0x23800–0x23B00 | |
| 0x30300–0x30900 | 0x30300 (31), 0x30320, 0x30400–0x30600, 0x30900 | |
| 0x31C00–0x31E00 | 0x31C00 (52), 0x31C80, 0x31CC0, 0x31D00, 0x31D40, 0x31E00 (15) | **GENIO / pin config** (GENIO_INIT regs 0x31C10–0x31D70) |
| 0x34000 | 0x34000, 0x34100 | |
| 0x36400–0x36900 | 0x36400 (32), 0x36600 (28), 0x36640, 0x36700, 0x36900 | ADA touches 0x36700/0x36900 |
| 0x38000–0x39B40 | 0x38000…0x38B80, 0x39000…0x39B40 (0x39800: 20) | loaders touch 0x38800–0x39B44 (likely clocks/power/NAND) |
| 0x40280–0x40780 | 0x40280, 0x40300, 0x40380, 0x40780 (20) | ADA touches 0x40300/0x40600 |
| 0x42400–0x42D00 | 5 regs | |
| 0x50000 | 2 | ADA touches 0x20050000 |
| second window 0x20100000 | 0x100000 (60), 0x100800 (31), 0x101000 (30), 0x1E4000 (14), 0x1FD800 (21) | |

## Boot chain

1. RAP boot ROM (inside the chip, not in the firmware): reads the NAND TOC, loads + verifies ADA into on-chip RAM.
2. ADA: finds "Naloext" (RAP3NAND), copies it to SDRAM, authenticates it.
3. RAP3NAND: picks boot mode (Normal / Local (ADL) / Update (USB) / Test / FOTA, power key, USB delay counter),
   copies images to SDRAM (zlib if compressed), authenticates MCUSW and GENIO_INIT, builds a **HW configuration
   block** in SDRAM: SDRAM size/addr, NOR/mass-memory sizes, MCU and DSP speed, startup reason, TOC location,
   PDRAM, Non-MCU area, MDI buffer (MCU<->DSP), M2D offset, keys, R&D, **ROM jump table**, NAND PMM, media driver,
   BSI value. Then jumps to MCUSW.
4. MCUSW entry (0xF0100400, ARM): `add r4,pc,#1; bx r4` → Thumb: SP = 0x08004000, canary 0x067308CA at SP-0x1800,
   `bl 0xF010B4EC` (init), `bl 0xF010AFAC` (kernel main), r0–r3 passed through from the loader.

### Emulator implications

- HLE boot is possible: skip boot ROM + loaders, place MCUSW/MCUSW1 in SDRAM, set up the MMU mapping and a HW
  config block, enter at 0xF0100400. Needs the exact HW config layout and r0–r3 (reverse RAP3NAND's builder).
- The "ROM jump table" means the firmware calls into the chip's internal ROM: those calls must be found and stubbed.
- PA modules run in the chip's secure mode: their results (IMEI, simlock, crypto) must be faked.

## Kernel I/O mapping table (MCUSW @ 0xF0116538)

Entries `phys, size, virt, attr` (attr looks like an ARM section/page descriptor flag set), end marker `0xFFFFFFFF`:

| Physical | Size | Virtual | Attr | Guess |
|---|---|---|---|---|
| 0x00000000 | 1 MB | 0x00000000 | 0x0C4 | identity map of the boot ROM (for the ROM jump table) |
| 0x20020000 | 16 KB | 0xFFD20000 | 0x405 | peripherals |
| 0x20030000 | 40 KB | 0xFFD30000 | 0x405 | peripherals (incl. GENIO 0x20031C00) |
| 0x20040000 | 12 KB | 0xFFD40000 | 0x405 | peripherals |
| **0x40000000** | 4 KB | **0xFFC00000** | 0x405 | **interrupt controller** |
| 0x20100000 | 1 MB | 0xFFB00000 | 0x185 | second I/O block (0x201FD800 used by loaders too) |
| 0x20050000 | 12 KB | 0xFFD50000 | 0x405 | peripherals |
| 0x14000000 | 4 KB | 0xFFE00000 | 0x405 | probably SDRAM/EMIF controller (ADA pokes it) |
| 0xFFFF0400 | 63 KB | 0xFFFF0400 | 0x244 | rest of the high-vector page |
| 0x00000000 | 1 MB | 0xFF100000 | 0x40D | boot ROM, second view |
| 0x04000000 | 1 MB | 0xFF200000 | 0x40D | unknown internal memory |
| (0x00000001) | 1 MB | 0xE0004000 | 0x105 | special entry (flag in phys field) |

SDRAM (MCUSW at 0xF0100000, MCUSW1 at 0xF3000000, globals 0xD95xxxxx–0xDA1xxxxx) and 0xFE000000 (FIQ handler)
are mapped elsewhere, probably from the loader's HW config block.

## Exceptions and interrupts

- High vectors at 0xFFFF0000 (0x400 bytes allocated, template from 0xF0100D68): `b .` for reset, then
  `ldr pc, [pc, #0x14]` for the rest, so the handlers live in slots 0xFFFF0020 + 4*n.
- Installer `0xF0100AFA(index, handler, 0)`. Installed handlers: 0 undef 0xF0100D38, 1 SWI 0xF0100DC4,
  2 prefetch abort 0xF0100CBC, 3 data abort 0xF0100C80, **5 IRQ 0xF0705520**, **6 FIQ 0xFE000D20**
  (FIQ code runs from 0xFE000000, copied there at run time).
- IRQ entry (ARM): if `[0xFFC00090] != 0` return at once; else Thumb: set flag byte 0xD9C324C8, call
  dispatcher 0xF05EB5D8, check stack canary 0xAAAAAAAA.
- **Dispatcher**: `while ((n = [0xFFC00008]) != 0xFFFFFFFF) handlers[n]()` with `n < 0xE5` (229 sources),
  handler table at 0xD9C46398. So interrupt controller register +0x08 = "current highest pending source,
  -1 if none" (reading it probably acknowledges).

## HW config block (RAP3NAND builder at file offset 0x2278, record helper 0x225C, add-record 0x208C)

- Records `{u32 tag, u32 size, payload}`, allocated downward from the top of SDRAM. Current bottom pointer kept at
  0x100089CC, initialised to `[0x08003E00] + 0x10000000` (SDRAM size + SDRAM base).
- **SDRAM base is 0x10000000** (confirmed: printed as "SDRAM: %d MB at %08X" with 0x10000000).
- 0x08003E00 is a **boot-ROM/ADA parameter block** in on-chip RAM: +0x00 SDRAM size, +0x0C NOR0 size (+0x10..+0x18
  geometry halfwords), +0x1C NOR1 size (+0x20..+0x28), +0x2C mass memory 0, +0x3C mass memory 1 (geometry at
  0x08003E40..), +0x54/+0x58 NAND PMM size/addr, +0x70/+0x74 media driver id/version, +0x7C startup reason
  (bits 24..27 = mode; 1 skips the Non-MCU/MDI records), +0x84 (halfword) BSI value, +0xB0 flags (bit0: no keys,
  bit1: no R&D).

| Tag | Meaning | Value / source |
|---|---|---|
| 0x02 | first record (written before the others) | |
| 0x04 | SDRAM | size, base 0x10000000 |
| 0x00 | NOR flash (0 and 1) | params +0x0C / +0x1C |
| 0x13 | mass memory (0 and 1) | params +0x2C / +0x3C, block 0x20000 |
| 0x16 | MCU clock | 299,520,000 Hz (0x11DA5000) |
| 0x15 | DSP clock | 235,200,000 Hz (0x0E04DE00) |
| 0x0D | startup reason | params +0x7C |
| 0x0A | TOC location | from function 0x2978 |
| 0x05 | PDRAM | 0x4000 bytes at 0x08000000 (= the on-chip SRAM) |
| 0x09 | Non-MCU area | 0x140000 at 0x10000000 |
| 0x10 | MDI buffer (MCU<->DSP) | 0x80000 at 0x10140000 |
| 0x11 | M2D offset | 0x10000000 |
| 0x0C | keys | found in on-chip RAM image at 0x08000300 |
| 0x19 | R&D data | magic 0xB7A44297 |
| 0x12 | **ROM jump table** | **0xFFFF0800** (boot ROM sits at 0xFFFF0000; kernel keeps 0xFFFF0400.. identity-mapped) |
| 0x1A | NAND PMM | params +0x54/+0x58 |
| 0x1D | media driver | params +0x70/+0x74 |
| 0x1E | BSI | params +0x84 |
| 0x17, 0x18, 0x1F, 0x1E | other record kinds seen in the generic builder | |

For an HLE boot: build these records at the top of emulated SDRAM ourselves, then find how the pointer reaches
MCUSW (r0–r3 at the jump, or a fixed address) — next job.
