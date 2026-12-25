# ARM926EJ-S core (milestone M1)

Code: `src/common` (types, bits, log), `src/mem/bus.*`, `src/cpu/*`. Library target `taurus_core`.

## Layout

| File | Content |
|---|---|
| `src/cpu/arm926.h/.cpp` | state, register banking, exceptions, run loop, hooks, PC history |
| `src/cpu/arm_exec.cpp` | ARM state decode and execution (one function per instruction group) |
| `src/cpu/thumb_exec.cpp` | Thumb-1 decode and execution |
| `src/cpu/cp15.cpp` | CP15 register read/write |
| `src/cpu/mmu.cpp` | software TLB, ARMv5 table walk, FCSE, fault reporting, `translate()` |
| `src/cpu/mem_inline.h` | inline load/store/fetch fast paths (TLB hit + host pointer) |
| `src/cpu/jit_x64.cpp` | x86-64 JIT, see `docs/jit.md` |
| `src/mem/bus.*` | physical bus: RAM, ROM, MMIO, 4 KB host-pointer page tables |

## What is implemented

- **ARM state**: all ARMv5TE classes: data processing (all shifter operands and carry-outs, PC reads +8, +12 with
  register-specified shifts, `S` with `Rd=PC` restores SPSR), MUL/MLA, UMULL/UMLAL/SMULL/SMLAL, SMLAxy/SMLAWy/SMULWy/
  SMULxy/SMLALxy, QADD/QSUB/QDADD/QDSUB (sticky Q), CLZ, LDR/STR/LDRB/STRB with all addressing modes and writeback,
  LDRT/STRT/LDRBT/STRBT (translated accesses use user permissions), LDRH/STRH/LDRSB/LDRSH/LDRD/STRD, LDM/STM (all
  four modes, `^` user bank, LDM with PC and `^` restores CPSR, ARM926 STM-with-base-in-list rule), SWP/SWPB,
  B/BL/BX/BLX (immediate and register), BXJ (= BX), MRS/MSR (field masks, immediate and register, mode changes
  switch register banks), SWI, BKPT (prefetch abort), MCR/MRC to p15, PLD (nop), undefined-instruction trap
  (CDP/LDC/STC/MCRR/MRRC, other coprocessors, NV-space leftovers, media-space encodings).
- **Interworking (ARMv5)**: LDR/LDM to PC, BX/BLX, Thumb POP {pc} switch state on bit 0. Data processing writes to
  PC do not switch state. Unaligned LDR/SWP rotate when c1.A = 0; with c1.A = 1 any misaligned word/halfword/LDM/LDRD
  access takes an alignment data abort (FSR 1). Misaligned LDRH/STRH with A = 0 are treated as aligned accesses.
- **Thumb-1**: all 19 formats; BL/BLX as prefix/suffix halfword pairs (the prefix is a real instruction that only sets
  LR, so a lone prefix is legal); BLX register, BX, SWI, BKPT, hi-register ADD/CMP/MOV, PUSH/POP with LR/PC, LDMIA/STMIA.
  Anything else (CPS, CBZ, ...) is undefined.
- **Banking**: usr/sys, fiq (r8-r14), irq/svc/abt/und (r13-r14), CPSR and five SPSRs. Accessors:
  `banked_reg(mode, n)`, `set_banked_reg`, `spsr_of(mode)`.
- **Exceptions**: reset, undefined, SWI, prefetch abort, data abort, IRQ, FIQ with ARM-spec LR values
  (undef/SWI: next instruction; prefetch abort: instruction + 4; data abort: instruction + 8; IRQ/FIQ: next
  instruction + 4, in both states), mode/SPSR/I/F/T handling, vectors at 0 or 0xFFFF0000 (c1.V). IRQ/FIQ are level
  sensitive (`set_irq`, `set_fiq`), FIQ has priority. Aborts use the "base restored" model: a faulting load/store
  updates no register (STM may have written part of its words).
- **CP15**: c0 (ID 0x41069265, cache type 0x1D152152, TCM status 0), c1 (all writable bits kept; M, A, V act), c2, c3,
  c5 (DFSR/IFSR), c6 (FAR), c7 (all cache/write-buffer ops accepted as no-ops; test-and-clean `c7,c10,3` / `c7,c14,3`
  reports Z set; `c7,c0,4` = wait for interrupt), c8 (flush TLB), c9 and c10 (store/return), c13 (FCSE PID, context
  ID), c15 (accepts writes, reads 0). MCR/MRC from user mode and any coprocessor other than 15 are undefined.
- **WFI**: halts until `set_irq/set_fiq` asserts a line, even if masked in CPSR (then execution simply continues
  after the WFI; if the interrupt is unmasked the exception is taken). `run()` returns early while halted.
- **MMU** (c1.M): FCSE remap (VA < 32 MB -> VA | PID<<25, only when the MMU is on), two-level ARMv5 walk (section,
  coarse, fine; large/small/tiny pages, 4 subpage APs), domains (no access / client / manager; reserved = no access),
  AP + S/R bits, alignment faults (checked before translation), FSR/FAR (data) and IFSR (prefetch) with domain
  fields. FAR holds the modified virtual address. Software TLB: 256 entries each for fetch and data, direct mapped,
  1 KB granularity only where subpage APs / tiny pages require it. Flushed on c1/c2/c13 and `c8,cN,0` writes and when the
  bus map changes; `c8,cN,1` and DACR writes drop only the affected entries. A prefetch abort is raised only when the faulting instruction is actually reached.
- **API** (`src/cpu/arm926.h`): `reset(high_vectors)`, `run(n)` (returns instructions executed), `request_stop()`,
  `set_irq/set_fiq`, `reg/set_reg/pc/set_pc` (bit 0 selects Thumb), `cpsr/set_cpsr/spsr`, `translate(va, pa, Access,
  user)` (no side effects), `add_exec_hook/remove_exec_hook/clear_exec_hooks`, `instr_count()`, `pc_history()` (last 64
  PCs, oldest first), CP15 getters, `cp15_read/cp15_write`. Hooks cost one flag test per instruction when none are
  installed and a 16K-entry bitmap lookup otherwise; a hook that returns true counts as one executed instruction and
  must have moved the PC. Hooks must not add/remove hooks while running.
- **Bus**: `map_ram/map_rom/map_mmio` (later mappings win), `read8/16/32`, `write8/16/32`, `host_ptr` (RAM+ROM) and
  `host_ptr_w` (RAM only) for whole 4 KB pages, `load/read_block` helpers, `set_pc_provider` (the CPU installs it).
  Unmapped accesses log once per address and kind (reads return 0), ROM writes are ignored with a log. MMIO callbacks
  get the absolute physical address and the access size (1, 2, 4). Map everything before the first `run()`; later maps
  are picked up (TLB flush) at the next `run()`.
- **Logging**: `TAURUS_LOG=cpu,mmu,bus,...` or `log::enable("...")`; warnings and errors always print.

## Known gaps and deliberate choices

- No cache, TCM or write-buffer model (cache ops are no-ops, lockdown/TCM registers just store), no Jazelle (BXJ = BX),
  no ARMv6/Thumb-2, no external aborts, 1 cycle per instruction (no timing).
- `STR/STM` with `Rd = PC` store instruction + 8 (as QEMU); real ARM9 cores may store + 12. Unverified.
- Empty register list in LDM/STM is a no-op. MSR cannot change the T bit and ignores invalid mode values.
- Unaligned LDRH/LDRSH/STRH (A = 0) and LDRD (A = 0) are treated as aligned accesses; LDRD only faults when c1.A = 1.
- Pipeline side effects of CP15 writes (e.g. the instruction after an MMU enable) are not modelled: the new state
  applies immediately to the next fetch.
- CPSR `J`, `E`, GE bits are not modelled (MSR masks them out).
- Speed: about 15 MIPS on a 2013 Intel i5 1.7 GHz laptop (tight ARM loop with a load and a store, -O3), same with
  the MMU on. The JIT is far faster (`docs/jit.md`).
- The bus allocates two 8 MB host-pointer tables; creating thousands of Bus objects is slowish (fine for tests).

## Tests

```
cmake -S . -B build -G Ninja && cmake --build build
ctest --test-dir build              # unit tests (build/tests/taurus_tests [name-filter])
```

Unit tests (`tests/test_*.cpp`, tiny `CHECK` framework in `tests/check.h`): bits/log/bus, every ARM instruction class
and Thumb format, conditions, flags, shifter carries, banking, exceptions (entry, LR, return, masking, high vectors,
alignment aborts), CP15, WFI, hooks, ring buffer, MMU (section, coarse/small/large, fine/tiny, subpage APs, S/R,
domains, alignment, prefetch and data aborts with FSR/FAR, FCSE, TLB maintenance, LDRT/STRT). Each instruction word
is commented with its assembly. `tools/asm.py` assembles snippets with clang (`tools/asm.py arm 'add r0, r1, r2'`,
`tools/asm.py thumb 'adds r0, r1, r2'`) and can expand `@a(asm)`, `@t(asm)`, `@v(python-expr)` markers in a template.

### Differential fuzzer against Unicorn

`taurus-cpu-test` (`tests/cpu_test_cli.cpp`) reads text cases (mode, code blob, registers, CPSR, scratch RAM, count,
optional `until` pc) on stdin and prints one JSON line per case (registers, CPSR, scratch RAM hex).

```
.venv/bin/python tools/cpu_diff.py --arm 10000 --thumb 10000 --seed 1     # ~30 ms per case (Unicorn start-up)
```

`tools/cpu_diff.py` generates random straight-line ARM/Thumb programs (data processing with every shifter form, PC as
source operand, multiplies, DSP, CLZ, loads/stores of all sizes into a scratch region, LDM/STM, SWP, MRS/MSR flags,
literal loads, forward B/BL/Bcond/BL pairs, random conditions), runs them on Unicorn (`UC_CPU_ARM_926`) and on the
core, and compares r0-r14, PC, CPSR and 16 KB of scratch memory. A deliberate bug in SBC was caught within 300 cases
(sanity check of the fuzzer itself).

Unicorn (QEMU) deviations from the ARM ARM that the fuzzer deliberately avoids; our core follows the ARM ARM here and
the unit tests pin the behaviour:

1. Unaligned word `LDR` is not rotated (QEMU reads the unaligned word); unaligned `STR` is not forced to word
   alignment. The fuzzer keeps word accesses aligned.
2. With a register-specified shift, PC reads as instruction + 8 in QEMU; ARM ARM and ARM9 hardware use + 12. The
   fuzzer does not use PC as operand in register-shifted forms.

Not covered by the fuzzer (unit tests only): exceptions, CP15, MMU, BX/BLX/LDM-PC state changes, mode changes,
Thumb PUSH/POP of PC, undefined encodings.

### Results

- Unit tests: 90 tests, 1609 checks, 0 failures (`ctest --test-dir build`).
- Differential fuzzer, 8 runs (seeds 101-104 and 201-204, 3000 ARM + 3000 Thumb cases each): 24,000 ARM and 24,000
  Thumb random programs, 0 divergences from Unicorn 2.1.4 (`UC_CPU_ARM_926`), after excluding the two QEMU deviations above.
- Build: warning-free with `-Wall -Wextra` on Apple clang (x86_64).
