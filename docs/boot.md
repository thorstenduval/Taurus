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
3. Copy the ADA **body** (partition at flash 0xA0E00, skip its 0x400 header; i.e. flash bytes 0xA1200..0xA3000) into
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
