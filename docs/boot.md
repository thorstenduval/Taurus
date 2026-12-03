# Boot path and the emulated boot ROM

Goal: start the real firmware from as early as possible, so the firmware itself does the hard work (copying,
decompressing, page tables, HW config). We only fake what is not in any firmware file: the SoC's boot ROM.

## 1. Real boot chain

1. **Boot ROM** (in the SoC, address 0xFFFF0000; ARM926 starts at the high reset vector when the boot pin says so).
   Reads the OneNAND TOC, loads and verifies **ADA**, fills a parameter block in on-chip RAM (0x08003E00..), jumps
   to ADA with r0–r3.
2. **ADA** (flash 0xA0E00, header 0x400 + body 0x1E00; position-independent Thumb). Entry code (ARM): invalidate
   I-cache, enable I-cache, mask IRQ/FIQ, switch to Thumb, save r0–r3 to 0x08003EF0..0x08003EFC, SP = 0x08003E00,
   call main. Reads the flash TOC, copies "Naloext" (= RAP3NAND) to SDRAM, authenticates it via the ROM gateway,
   jumps to it.
3. **RAP3NAND** "Loader extension" (flash 0xA4000, header 0x400 + body 0x10600; same entry code; globals at
   0x10008000–0x1000C000, so it runs from SDRAM around 0x10000000). Steps (from its log strings, in order):
   `Loader main code start`, `SW : Loader_%s`, boot mode decision (`Boot source`, ADL → Local mode, USB → Update
   mode, Forced Normal/Local, FOTA, power key pressed/released/timer, USB delay counter), BML init, TOC search,
   `Copy images to SDRAM` (zlib if compressed), `Authenticate MCUSW`, GENIO_INIT authentication, build the HW
   config block (`HW configuration written to SDRAM (address: %08X)`), MMU on, jump.
4. **Handoff** (RAP3NAND 0x18A8 → 0x2A40 → ARM 0xEEE0): stores the HW config pointer at **0x08003EF8**; entry =
   image + [image + 0x148]; then `r0..r3 = [0x08003EF0..0x08003EFC]` and `bx entry`. MMU helper at 0xEF00 sets
   DACR = 0x55555555, TTBR = r0, control |= M|C. So the kernel starts with **r2 = HW config pointer** and the MMU
   on, at 0xF0100400.
5. **MCUSW** entry 0xF0100400: SP = 0x08004000, canary 0x067308CA at SP-0x1800, `bl 0xF010B4EC` (init),
   `bl 0xF010AFAC` (kernel main) with r0–r3 passed through.

If the startup reason (params +0x7C bits 24..27) is 1, RAP3NAND starts the update agent (UPDAPP) instead; if that
fails it resets the chip (writes 0x20039000/+8, +4, then 0x20039880+0x14 = 2).

## 2. What the emulator does at power-on (HLE boot ROM)

1. Load `flash.bin` into the OneNAND model (CS0, phys 0). Unwritten space reads 0xFF.
2. Fill the boot parameter block at 0x08003E00 (see §3).
3. Write the ROM info structure at 0x080003E0 (u16 0x5342 at +0x1C, u16 TOC block 5 at +0x1E) and the flash geometry
   bytes at 0x08003E52 (11) / 0x08003E53 (6). Copy the ADA **body** (partition at flash 0xA0E00, skip its 0x400 header; i.e. flash bytes 0xA1200..0xA3000) into
   on-chip RAM. Address: anywhere that does not collide with 0x08000300.. (keys image, see below) and the stack
   (0x08003E00 down). Proposal: 0x08001000 (ADA is 0x1E00 bytes → ends 0x08002E00). ADA is position-independent.
4. Copy the KEYS partition data to 0x08000300 (RAP3NAND looks up keys "at 0x08000300 + offset"; the exact image the
   ROM puts there is unknown: start with the KEYS partition header bytes, adjust from the logs).
5. CPU state: SVC mode, IRQ/FIQ masked, ARM state, MMU/caches off, high vectors on (c1.V = 1), r0–r3 = 0
   (refine), PC = ADA load address.
6. Map a ROM region at 0xFFFF0000 (64 KB) filled with a trap instruction pattern, except our service stubs:
   - 0xFFFF0808: secure-service gateway (Thumb). Implement as a host callback triggered when the CPU fetches that
     address: read the descriptor at r0 (UUID + u16 function), log it, perform the HLE action, set r0 = 0
     (success), return to LR (honouring Thumb bit).
   - Unknown ROM addresses fetched → log loudly and stop, so we learn what else is needed.

Fallback if ADA turns out hard: HLE ADA instead (copy RAP3NAND body to its SDRAM address, fill params, jump).
Second fallback: HLE the loaders entirely (load MCUSW/MCUSW1, build the HW config and page tables ourselves,
enter at 0xF0100400 with r2 = config).

## 2b. ADA in detail (body offsets; ADA is position-independent)

- 0x0000 entry (ARM) → Thumb 0x0048: `bl 0x430` (hardware init: clocks "Set MCU/DSP speed", SDRAM detection
  "%cDR %d MB (%dbit) configured" / "No SDRAM found", OneNAND "MuxOneNAND (CS%d) configured", XTI "XTI enabled",
  EM ASIC over CBUS "Gazoo/Pearl/Pearl J : v%d.%d" / "No EM ASIC" / "CBUS Busy!", BSI "BSI out of range -> power
  off", startup reason "No valid start-up reason -> Power off", charging "Gazoo/Pearl charge", "Set Gazoo VCore")
  → `bl 0x54` → `bl 0xA8` (load loader) → `[0x08003EF8] = 0` → `bl 0x5F4(0x10010000)` (jump to RAP3NAND).
- 0x00A8 load loader: `bl 0x2AC` (OneNAND detect, fills 0x08003E2C.. from the chip), TOC block number = u16 at
  0x080003E0+0x1E if u16 at 0x080003E0+0x1C == 0x5342, else from 0x080004E0+0x1E (**the boot ROM leaves these
  structures in on-chip RAM**; we must write one: magic 0x5342, TOC block 5). Reads 1 page of the TOC block into
  SDRAM 0x1000C000, stores the TOC pointer at [0x08003E04], searches entry "RAP3NAND" (entries 0x20 bytes:
  u32 offset rel. to TOC block, u32 size, 12 bytes, name[12]; end = name byte 0xFF), copies from (TOC block +
  offset) to the end of that 128 KB block into **SDRAM 0x10010000** (so RAP3NAND's 0x400 header is at 0x10010000,
  its code at 0x10010400), then authenticates via ROM (`0x57C(0x10010000, 2)` must return 1).
- 0x02E4 OneNAND page read (cs, page, dest): base = cs << 26; geometry from 0x08003E40+0x12 (log2 page size = 11)
  and +0x13 (log2 pages/block = 6); device info at 0x08003E00 + cs*16 + 0x2C (size), +0x30 (mfr), +0x32 (dev id,
  bit 3 = DDP), +0x38 (version). Sequence: write block to 0x1E200 (StartAddress1, DDP bit 15), 0x1E202 (StartAddress2),
  page<<2 to 0x1E20E (StartAddress8), 0x0800 to 0x1E400 (StartBuffer), 0 to 0x1E482 (Interrupt), 0 to 0x1E440
  (Command = load), poll 0x1E482 bit 15, ECC status 0x1FE00 & 0xAAAA must be 0, copy page_size/2 halfwords from
  0x00400 (DataRAM).
- printf at body offset 0x1908 (r0 = format). Hook it to get ADA's log.

## 2c. Flash TOC (block 5, flash 0xA0000; offsets relative to 0xA0000)

| Name | Flash | Size | Notes |
|---|---|---|---|
| SWBL | 0x000A0000 | 0xE0000 | the whole loader area |
| ADA | 0x000A0E00 | 0x210C | |
| R&D | 0x00040000 | 0x800 | unit data (empty in the package) |
| KEYS | 0x000A0800 | 0x600 | |
| PRIMAPP | 0x000A3400 | 0x58C | |
| PASUBTOC | 0x000C0000 | 0xD440 | |
| PAPUBKEYS | 0x000DF000 | 0x1000 | |
| RAP3NAND | 0x000A4000 | 0x10988 | |
| UPDAPP | 0x000E0000 | 0xA0000 | |
| NPC / CCC / HWC | 0x00040800 / 0x40C00 / 0x41000 | 0x400 / 0x400 / 0x800 | product config (ccc_*.bin, hwc_*.bin in the package) |
| SUSD | 0x00060000 | 0x40000 | boot flags / FOTA area ("XTOFSUSD area found", "Boot flag") |
| DSP0 | 0x003E0000 | 0x200000 | |
| MCUSW | 0x005E0000 | 0xB00000 | |
| MCUSW1 | 0x010E0000 | 0xDE0000 | |
| PPM | 0x01EE0000 | 0x8E0000 | language pack (`.ppm_b` file) |
| GENIO_INIT | 0x01EC0000 | 0x1D7D | |
| ISA+DYNSW | 0x027C0000 | 0x354000 | |
| ISA-USER | 0x02CC0000 | 0x4B00000 | user file system (75 MB) |
| PMM | 0x077C0000 | 0x500000 | permanent settings store |

Flash device: 128 MB MuxOneNAND (1 Gbit), 2 KB pages, 64 pages/block, 1024 blocks. Proposed IDs:
manufacturer 0x00EC (Samsung), device 0x0030, version from logs. Flash 0x40..0x3E0 of block 0 holds a byte-code
"3RD" entry (offset 0x100, size 0x300): probably a boot ROM memory-init script; ignore for HLE.

## 3. Boot parameter block (0x08003E00, written by the boot ROM / ADA)

| Offset | Size | Meaning | Proposed value |
|---|---|---|---|
| +0x00 | u32 | SDRAM size in bytes | 0x04000000 (64 MB, configurable) |
| +0x0C | u32 | NOR flash 0 size | 0 (none) |
| +0x10..+0x18 | u16 x5 | NOR 0 geometry | 0 |
| +0x1C | u32 | NOR flash 1 size | 0 |
| +0x20..+0x28 | u16 x5 | NOR 1 geometry | 0 |
| +0x2C | u32 | mass memory 0 size | OneNAND size (e.g. 0x10000000 = 256 MB) |
| +0x30..+0x38 | u16 x5 | mass memory 0 geometry | page 2048, block 128 KB… (find exact meaning) |
| +0x3C | u32 | mass memory 1 size | 0 |
| +0x40..+0x48 | u16 x5 | mass memory geometry (read via 0x08003E40) | |
| +0x54 / +0x58 | u32 | NAND PMM size / address | 0 |
| +0x70 / +0x74 | u32 | media driver id / version | find accepted values |
| +0x7C | u32 | startup reason; bits 24..27 = boot mode (1 = update) | power-key normal boot, find the bits |
| +0x84 | u16 | BSI (battery size indicator) value | a typical value for BL-4CT battery (find) |
| +0xB0 | u8 | flags: bit0 no keys, bit1 no R&D | 0 |
| +0xF0..+0xFC | u32 x4 | r0–r3 saved by ADA; +0xF8 later = HW config pointer | (written by firmware) |

Everything marked "find" is to be learned from the loader code or from boot logs.

## 4. HW config block (built by RAP3NAND, read by MCUSW)

Records `{u32 tag, u32 size, payload}` stacked downward from the top of SDRAM. Full tag table in
`firmware.md` ("HW config block"). Not needed if RAP3NAND runs for real; needed for the second fallback.

## 5. Milestones for the boot

- B1: ADA runs, prints nothing (no UART known) but reaches "Naloext copied to SDRAM" (detect by PC/trace).
- B2: RAP3NAND reaches `Loader main code start` … `HW configuration written to SDRAM`.
- B3: MCUSW entry 0xF0100400 reached with MMU on.
- B4: kernel main runs, timer interrupts flow, scheduler idles.
- B5: first LCD frame.

Log strings: the loaders and kernel format messages with a printf (RAP3NAND `bl 0x5900`). Hooking that function's
address and printing the formatted string on the host gives us the firmware's own boot log even before we know
the UART/XTI hardware. Do the same for the kernel's printf/trace functions once found.

## 6. ROM gateway calls seen in ADA

- Descriptors in ADA at body 0x1C44 (func 0x14), 0x1C54 (0x18), 0x1C64 (0x1D), 0x1C74 (…): 12-byte UUID
  `ab0fbd96 af2ac271 d26264af`, u16 0, u16 func.
- Call shapes (ADA stubs at 0x57C..0x5F2, identical copies in RAP3NAND at 0x29C8..0x2A3E):
  - `0x57C(image, kind)`: `ROM(desc 0x14, r1 = kind, r2 = image, r3 = 0)`; **func 0x14 = authenticate image**,
    caller wants **r0 == 1** for OK (ADA: `cmp r0, #1`).
  - `0x58E(flag)`: `ROM(desc 0x18 or 0x1D..., r1, r2 = &out)`, returns `*out` (so the ROM writes a word there).
  - `0x5AC(sel, a, b)`: sel 1/2/other picks a descriptor, `ROM(desc, r1 = b, r2 = a)`.
  - `0x5DC(a, b, c)`: `ROM(desc, r1 = c, r2 = a, r3 = b)`.
- Proposed HLE: log every call (func, r1–r3, first bytes at pointer args); func 0x14 → return 1; functions with an
  out pointer → write 1 there and return 0; everything else → return 0. Refine from the logs.

## 7. XTI trace port (debug output)

ADA 0x614 "XTI enable": writes 0x20050000+4 = 1, +0x10 = 0x15, +8 = 3, busy-waits, prints "XTI enabled". The
firmware's printf (ADA 0x1908 → 0x184A(channel 0xEF, fmt, va)) most likely sends characters through XTI. Model
0x20050000 as a console: log any data register writes as text. Until its data register is known, hook printf.

## 8. ADA hardware init (body 0x430) — ADA fills the parameter block itself

`memset(0x08003E00, 0, 0xBC)`; [0x08003E80] = 0x0A; 0x7C4 (?), 0x614 (XTI enable), 0x750(0), 0x1760(0x08003EA6),
0x10B0, **[+0x7C] = 0xC02()** (startup reason, from hardware: PEARL over CBUS), 0x1750 → byte [0x08003EA9],
0x11C6, [0x08003EAC] == 0 → 0xE00 (charging?), 0x1142, 0x112C, print "Set MCU/DSP speed: 299520 kHz/235200 kHz",
0x1172(0, 0x12C), 0x1172(1, 0xEC) (chip-select timing?), 0x1084, **SDRAM size MB = 0x970(0)** (< 0 → "No SDRAM
found" hang), [+0x00] = MB << 20.

Consequence: the HLE boot ROM does not fill the parameter block (ADA clears it). It must provide the structure
at 0x080003E0 (magic 0x5342, TOC block 5) and the hardware ADA probes must answer sensibly: OneNAND ID registers,
SDRAM controller (0x14000000) + memory test on 0x10000000, CBUS to PEARL (startup reason, BSI, charger), clocks.
Debug strategy: run, look at the unknown-I/O log and the last PCs where ADA spins, model the register or (fallback)
hook the ADA function and return the value it should compute (e.g. 0xC02 → "power key" reason, 0x970 → 64).
