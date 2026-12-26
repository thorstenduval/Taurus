# x86-64 JIT

Code: `src/cpu/jit_x64.cpp` (class `Jit`), hooks in `arm926.h/.cpp`, `mmu.cpp`, code-page protection in `src/mem/bus.*`.
Used by default on x86-64 macOS/Linux hosts; every other host runs the interpreter.

## Contract

Execution is the same as the interpreter's, instruction count included, so device timing is the same and any run can be
replayed with `--interp` to the same instruction. The one difference: flags that are overwritten before anything reads them are
not computed, so a CPSR saved by an interrupt or abort at such a point can hold other N/Z/C/V bits. `TAURUS_JIT_STRICT=1`
computes all flags; then guest memory is bit-identical too.

## Design

- **Blocks**: straight-line guest code, at most 48 instructions, inside one page (1 KB in pages with subpage permissions). A block
  starts by subtracting its length from the instruction budget; if it does not fit, the interpreter finishes the time slice.
  Hooked addresses and `b .` are never compiled (blocks end before them).
- **Registers**: r0-r7 and sp live in host registers, the others in `r_[]`. rbp = `Arm926*`, r14 = flags (LAHF/SETO layout, carry
  stored as x86 borrow), r15 = remaining budget.
- **Flags**: backward liveness over the block, looking into statically known successors on the same page. CMP + conditional
  branch uses the host flags directly. This is not done when the consumer can fault, because it may be re-executed.
- **Slow path**: anything not handled inline (TLB miss, MMIO, misaligned, page-crossing LDM/STM, CP15, MSR, rare forms) spills the
  state and runs that one instruction in the interpreter (`Jit::exec_slow`), which also decides whether to leave the block
  (exception, interrupt now deliverable, stop request, changed mappings).
- **Data TLB**: `jit_rd_`/`jit_wr_` mirror `dtlb_`, filled and dropped together with it.
- **Block linking**: constant jumps inside a page are patched to direct jumps. Everything else goes through the jump cache
  (`jit_jump_`, keyed by VA), which is cleared when a code mapping may have changed. Blocks are stored by physical + virtual address,
  so they survive that.
- **Modified code**: a RAM page with compiled code is write-protected in the bus. Writes to words that translated code was made from drop
  all blocks of the page; other writes to it just take the slow path. Covers CPU stores, DMA and the HLE loaders.
- **Code next to busy data**: after 256 such other writes a page is not protected any more; its blocks check themselves instead. They
  compare their instructions in guest memory with what they were translated from, end after every store, and assume nothing about code or
  constants outside themselves. This is for page 0xD95FB000: the Java VM's handler table (word 0 = `b 0xD95FB46C`, a stub that jumps to
  the software dispatcher 0xF071AC54; reached with BXJ after every bytecode, because we report "no Jazelle") and the VM's variables; the one
  at 0xD95FB468 is written all the time. (Earlier notes took this page for run-time generated drawing loops. That was wrong.)
- **Changed often**: a page whose code changed more than 200 times is compiled again only after 100 visits since the last change.
- **Known loops** (`Jit::run_loop`): the kernel's row copy (0xF030C4E0), row fill (0xF0323668) and 32-byte block copy (0xF01040B0) are
  recognised by their exact code. Whole passes run natively and are charged the instructions they stand for, within the budget and
  one page, so timing and results do not change.
- **Cold code** is interpreted until a block has been reached 3 times.

TLB maintenance is now precise for both engines: `c8,cN,1` drops one mapping, DACR writes drop only domains whose access changed
(the firmware does one of these every ~4,000 instructions, and used to flush everything).

## Switches

| | |
|---|---|
| `--interp`, `TAURUS_JIT=0` | interpreter only (exact per-instruction PC history in crash dumps) |
| `TAURUS_JIT_STATS=1` | counters and the instructions that take the slow path most, at exit |
| `TAURUS_JIT_STRICT=1` | compute all flags |
| `TAURUS_JIT_MAXBLOCK=n`, `TAURUS_JIT_THRESHOLD=n` | block length limit, compile after n visits (tests use small values) |

With the JIT the PC history only holds block entry points; an odd address marks where compiled code was entered.

## Verification

- `ctest`: all unit tests on the interpreter and on five JIT configurations; `tests/test_jit.cpp` for budgets, modified code,
  remapped pages and interrupts raised mid-block.
- `tools/cpu_diff.py` (Unicorn): set `TAURUS_JIT_THRESHOLD=1` so everything is compiled.
- Firmware: compare the final state of `--interp` and JIT runs (`--headless --max-insns N --lcd-ppm F`, `TAURUS_VDUMP=F`).

## Results (i5-3317U, 2012)

| | interpreter before | JIT |
|---|---|---|
| first 1 G instructions, headless | 32-35 s | 4.2-4.5 s |
| window, guest time reached after 30 s | 19 s | 30 s (real time) |
