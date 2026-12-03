# Taurus emulator design

## Goals and non-goals

- Run the phone's **original firmware** (MCUSW, MCUSW1, DSP code eventually) on an emulated RAPS2 SoC.
- Portable C++17, builds with CMake on macOS (Apple clang), Linux and the BSDs (clang/gcc), Windows (MSVC/clang-cl)
  later. No platform APIs outside `src/platform/` and `src/frontend/`.
- No mandatory third-party dependencies for the core. Optional: SDL2 for the window/input front end.
- Headless mode is a first-class citizen (CI, tests, screenshots to PNG/PPM).
- Correctness first, speed second: an interpreter. Target several tens of MIPS so boot takes seconds, not hours.

## Source layout

```
CMakeLists.txt
src/
  common/      types.h (u8..u64), bit helpers, logging (log.h/.cpp: categories, levels, rate limiting)
  cpu/         ARM926EJ-S: arm926.h/.cpp (core state, step/run), arm_exec.cpp (ARM), thumb_exec.cpp (Thumb),
               cp15.cpp (system control coprocessor), mmu.cpp (translation, TLB, FCSE, permission faults)
  mem/         bus.h/.cpp: physical address space = list of regions (RAM/ROM backed by byte vectors, or MMIO
               handlers with read8/16/32 + write8/16/32). Fast path for RAM via page table of host pointers.
  hw/          one file per device: onenand.cpp, intc.cpp, timer.cpp, genio.cpp, sysctrl.cpp (clocks/reset),
               lcd.cpp, ... plus unknown.cpp (logging stub for unidentified ranges)
  machine/     raps2.h/.cpp: builds the memory map, owns devices, time base, run loop
  boot/        bootrom.cpp: HLE boot ROM (param block, ADA load, ROM service gateway at 0xFFFF0808)
               firmware.cpp: loads flash.bin (and later the .mcusw container directly)
  debug/       tracer (instruction trace ring buffer, dump on crash), symbol/hook table (printf hooks)
  frontend/    main.cpp (CLI), sdl_frontend.cpp (optional), headless.cpp
tests/         unit tests (no framework dependency: a tiny CHECK macro + runner), CPU differential tests
tools/         Python research tools (existing) + test oracles (Unicorn-based CPU comparison)
```

## Core interfaces (keep them small)

```cpp
// mem/bus.h
struct MmioDevice { virtual u32 read(u32 addr, int size) = 0; virtual void write(u32 addr, u32 val, int size) = 0; };
class Bus {
  void map_ram(u32 base, u32 size, const char* name);         // zero-filled RAM
  void map_rom(u32 base, std::vector<u8> data, const char* name);
  void map_mmio(u32 base, u32 size, MmioDevice*, const char* name);
  u8/u16/u32 read8/16/32(u32 paddr); void write8/16/32(u32 paddr, val);
  u8* host_ptr(u32 paddr);   // nullptr unless plain RAM/ROM: fast path
};
// Unmapped physical access: log (addr, size, value, PC) once per address (rate limited), reads return 0.

// cpu/arm926.h
class Arm926 {
  Arm926(Bus&);
  void reset(bool high_vectors);
  int  run(int cycles);                // returns cycles executed; stops early on WFI/halt/breakpoint
  void set_irq(bool level); void set_fiq(bool level);
  u32  reg(int n) const; void set_reg(int n, u32); u32 cpsr() const; ...
  bool translate(u32 va, u32& pa, Access) // for debugger/tools
  std::function<bool(Arm926&)> on_exec_hook(u32 address); // HLE hooks (ROM gateway, printf)
};
```

## CPU implementation notes (ARM926EJ-S)

- Registers: 31 GPRs with banking (usr/sys, fiq r8–r14, irq/svc/abt/und r13–r14), CPSR + 5 SPSRs.
- ARM: data processing (all shifter operands, flags, PC as operand +8, S with Rd=PC restores SPSR), multiply
  (MUL/MLA/UMULL/UMLAL/SMULL/SMLAL), ARMv5TE DSP (SMLAxy/SMLAWy/SMULWy/SMULxy/SMLALxy, QADD/QSUB/QDADD/QDSUB),
  CLZ, LDR/STR(B/H/SH/SB/D) with all addressing modes and writeback, LDM/STM (incl. user-bank ^ and PC load with
  mode change), SWP/SWPB, B/BL/BX/BLX (imm + reg), BXJ (=BX), MRS/MSR, SWI, BKPT, MCR/MRC (p15 only; others →
  undefined), CDP/LDC/STC → undefined, PLD (nop), undefined instruction trap.
- LDR to PC with bit0 set switches to Thumb (ARMv5 interworking). POP {pc} in Thumb is interworking too.
- Unaligned LDR rotates (ARMv5 semantics, when c1.A = 0); LDRH/STRH unaligned is unpredictable: implement as
  aligned access.
- Thumb-1: all formats incl. BL/BLX prefix+suffix pairs (treat as two halfwords; the suffix uses LR from the
  prefix), BX/BLX register, SWI, BKPT, ADD/SUB SP, PUSH/POP with LR/PC, LDMIA/STMIA, high-register ops.
- Exceptions: reset, undefined, SWI, prefetch abort (from MMU on fetch), data abort (MMU on load/store; base
  restored model per ARM926 = "base updated" for LDM? use ARMv5 "base restored" abort model), IRQ, FIQ.
  Vector base 0x00000000 or 0xFFFF0000 by c1.V. Correct LR offsets.
- Cycle counting: 1 cycle per instruction is fine at first; keep a hook for better estimates.
- **CP15**: see hardware.md §2. Test-and-clean (`MRC p15,0,r15,c7,c10,3` / `c7,c14,3`) must set the Z flag
  (caches are always "clean"). WFI (`c7,c0,4`) halts the core until an interrupt. TLB ops flush our TLB.
  Writes to c1/c2/c3/c13 flush the TLB/decode caches as needed.
- **MMU**: ARMv5 translation as in the ARM926EJ-S TRM (sections, coarse/fine tables, large/small/tiny pages,
  subpage AP, domains manager/client/no-access, S and R bits, alignment faults), FSR/FAR updates (data: c5,c0,0
  + c6; prefetch: c5,c0,1), FCSE PID remap before translation. A small software TLB (e.g. 256-entry direct
  mapped, separate for fetch/read/write permission) keeps it fast.
- Speed: decode caching is optional later. First make it correct.

## Testing

- `tests/cpu_*`: hand-written snippets (assembled bytes in the test) checking registers/flags/memory after
  execution: every instruction class, both states, exceptions, MMU walks, CP15.
- **Differential testing against Unicorn** (Python `unicorn` 2.1.4 installed in `.venv`): a test harness binary
  `taurus-cpu-test` runs a raw code blob with given initial registers and memory and prints final state as JSON;
  `tools/cpu_diff.py` generates random but valid ARM/Thumb instruction streams (no branches out of the block,
  loads/stores within a scratch RAM area), runs both, compares. Unicorn's ARM926 model: `UC_CPU_ARM_926`.
- Firmware smoke test: boot to milestone N within M instructions (headless), checked by PC or log strings.

## Logging

- `TAURUS_LOG=cpu,mmu,bus,intc,onenand,boot,...` (or `--log`) enables categories. Default: warnings + unknown
  I/O (rate limited, one line per new address).
- Firmware printf hooks print the firmware's own messages prefixed with `[fw]`.
- On fatal errors (undefined instruction in kernel, abort loop, unknown ROM call), dump registers, the last 64
  executed PCs and the call stack guess.

## Cross-platform rules

- C++17, no compiler extensions in portable code (wrap `__builtin_*` in `common/bits.h` with MSVC fallbacks).
- Fixed-width types only; little-endian host assumed for RAM fast path but guarded by a static check and a
  slow-path fallback.
- File I/O via std::filesystem/fstream. No `mmap` in portable code.
- Threads: none needed in the core. Front end may use one.
- Warnings: `-Wall -Wextra` clean on clang and gcc.

## Milestones

| # | Result | Check |
|---|---|---|
| M1 | CPU core (ARM + Thumb + CP15 + MMU) | unit tests + Unicorn differential test pass |
| M2 | Machine skeleton: bus, RAM/ROM regions, unknown-I/O logger, HLE boot ROM, CLI `taurus --flash flash.bin` | ADA executes, trace shows it running |
| M3 | OneNAND model + ROM gateway | ADA copies RAP3NAND, RAP3NAND log reaches "HW configuration written" |
| M4 | Interrupt controller, timers, system control | MCUSW entry reached, kernel runs past init with timer IRQs |
| M5 | LCD controller + SDL/headless frame output | first frame from the firmware |
| M6 | Keypad, power key, battery/BSI via PEARL model | interact with the UI |

## Workflow

- Work in small, reviewed steps; each step builds, passes tests and is committed.
- Notes: findings go into `docs/firmware.md` / `docs/hardware.md`; the current state into `STATUS.md`.
