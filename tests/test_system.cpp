// Exceptions, interrupts, CP15, WFI, hooks and run-loop behaviour.
#include "harness.h"

namespace {
// Vector table of "b ." in RAM so a taken exception parks the PC at the vector.
void park_vectors(Sys& s, u32 base = 0) {
  for (u32 off = 0; off < 0x20; off += 4) s.bus.write32(base + off, 0xEAFFFFFE /* b .-0 */);
}
}  // namespace

TEST(exc_reset_state) {
  Sys s;
  s.cpu.set_reg(0, 0x1234);
  s.cpu.reset(false);
  CHECK_EQ(s.cpu.cpsr(), MODE_SVC | PSR_I | PSR_F);
  CHECK_EQ(s.cpu.pc(), 0);
  CHECK_EQ(s.r(0), 0);
  CHECK_EQ(s.cpu.c1(), 0x00050078);
  CHECK(!s.cpu.mmu_enabled());
  s.cpu.reset(true);
  CHECK_EQ(s.cpu.pc(), 0xFFFF0000);
  CHECK_EQ(s.cpu.vector_base(), 0xFFFF0000);
  CHECK(s.cpu.c1() & (1u << 13));
}

TEST(exc_irq_entry_and_return) {
  Sys s;
  park_vectors(s);
  s.put(0x18, {0xE25EF004 /* subs pc, lr, #4 */});
  s.cpu.set_cpsr(MODE_SYS | PSR_Z);  // IRQ and FIQ enabled, Z set
  s.cpu.set_reg(13, 0x7777);
  s.put(CODE, {0xE3A01001 /* mov r1, #1 */, 0xE3A02002 /* mov r2, #2 */});
  s.cpu.set_pc(CODE);
  s.cpu.set_irq(true);
  int n = s.cpu.run(1);  // takes the IRQ, then executes the handler's first instruction
  CHECK_EQ(n, 1);
  CHECK_EQ(s.cpu.cpsr() & 0x1F, MODE_SYS);  // returned already: subs pc, lr, #4
  s.cpu.set_irq(false);
  s.cpu.run(2);
  CHECK_EQ(s.r(1), 1); CHECK_EQ(s.r(2), 2);  // interrupted instruction executed exactly once
  // Check the entry state itself.
  Sys t;
  park_vectors(t);
  t.cpu.set_cpsr(MODE_SYS | PSR_Z);
  t.cpu.set_pc(CODE);
  t.cpu.set_irq(true);
  t.cpu.run(1);
  CHECK_EQ(t.cpu.pc(), 0x18);
  CHECK_EQ(t.cpu.cpsr() & 0x1F, MODE_IRQ);
  CHECK_EQ(t.r(14), CODE + 4);
  CHECK_EQ(t.cpu.spsr(), MODE_SYS | PSR_Z);
  CHECK(t.cpu.cpsr() & PSR_I); CHECK(!(t.cpu.cpsr() & PSR_F)); CHECK(!t.cpu.thumb());
  CHECK(t.cpu.cpsr() & PSR_Z);  // condition flags preserved
}

TEST(exc_irq_masked_and_level_sensitive) {
  Sys s;
  park_vectors(s);
  s.put(CODE, {0xE3A01001 /* mov r1, #1 */, 0xE3A02002 /* mov r2, #2 */, 0xE3A03003 /* mov r3, #3 */});
  s.cpu.set_pc(CODE);
  s.cpu.set_irq(true);
  s.cpu.run(1);  // I flag set: no exception
  CHECK_EQ(s.cpu.cpsr() & 0x1F, MODE_SYS); CHECK_EQ(s.r(1), 1);
  s.cpu.set_cpsr(MODE_SYS | PSR_F);  // unmask IRQ while the line is still asserted
  s.cpu.run(1);
  CHECK_EQ(s.cpu.cpsr() & 0x1F, MODE_IRQ);
  CHECK_EQ(s.r(14), CODE + 4 + 4);   // return address + 4: next instruction (CODE+4) is re-executed
  // Taking the IRQ sets I: still asserted line does not re-enter.
  s.cpu.run(3);
  CHECK_EQ(s.cpu.pc(), 0x18);
  // Level sensitive: deassert, return, no more entries.
  s.cpu.set_irq(false);
  s.cpu.set_cpsr(MODE_SYS | PSR_F);
  s.cpu.set_pc(CODE + 4);
  s.cpu.run(2);
  CHECK_EQ(s.r(2), 2); CHECK_EQ(s.r(3), 3);
}

TEST(exc_fiq_entry) {
  Sys s;
  park_vectors(s);
  s.cpu.set_cpsr(MODE_SYS);
  for (int i = 8; i <= 12; ++i) s.cpu.set_reg(i, 0x100 + i);
  s.put(CODE, {0xE1A00000 /* nop */});
  s.cpu.set_pc(CODE);
  s.cpu.set_fiq(true);
  s.cpu.set_irq(true);  // FIQ has priority
  s.cpu.run(1);
  CHECK_EQ(s.cpu.pc(), 0x1C); CHECK_EQ(s.cpu.cpsr() & 0x1F, MODE_FIQ);
  CHECK(s.cpu.cpsr() & PSR_F); CHECK(s.cpu.cpsr() & PSR_I);
  CHECK_EQ(s.r(14), CODE + 4);
  CHECK_EQ(s.r(8), 0);  // banked r8-r12
  CHECK_EQ(s.cpu.banked_reg(MODE_SYS, 8), 0x108);
  // F set: FIQ ignored, IRQ taken.
  Sys t;
  park_vectors(t);
  t.cpu.set_cpsr(MODE_SYS | PSR_F);
  t.cpu.set_pc(CODE);
  t.cpu.set_fiq(true);
  t.cpu.run(2);
  CHECK_EQ(t.cpu.cpsr() & 0x1F, MODE_SYS);
  t.cpu.set_irq(true);
  t.cpu.run(1);
  CHECK_EQ(t.cpu.pc(), 0x18);
}

TEST(exc_thumb_state_entry) {
  Sys s;
  park_vectors(s);
  s.cpu.set_cpsr(MODE_SYS);
  s.puth(CODE, {0x46C0 /* nop */});
  s.cpu.set_pc(CODE | 1);
  s.cpu.set_irq(true);
  s.cpu.run(1);
  CHECK(!s.cpu.thumb());  // exceptions enter ARM state
  CHECK_EQ(s.cpu.pc(), 0x18);
  CHECK_EQ(s.r(14), CODE + 4);  // Thumb: next instruction + 4 as well
  CHECK(s.cpu.spsr() & PSR_T);
}

TEST(exc_high_vectors) {
  Sys s;
  s.bus.map_ram(0xFFFF0000, 0x10000, "vec");
  s.cpu.reset(true);
  s.cpu.set_cpsr(MODE_SYS | PSR_I | PSR_F);
  for (u32 off = 0; off < 0x20; off += 4) s.bus.write32(0xFFFF0000 + off, 0xEAFFFFFE /* b .-0 */);
  s.arm({0xEF000000 /* swi #0 */}, 1);
  CHECK_EQ(s.cpu.pc(), 0xFFFF0008);
  // Switching V through CP15 moves the vectors at runtime.
  Sys t;
  park_vectors(t);
  t.cpu.cp15_write(0, 1, 0, 0, t.cpu.c1() | (1u << 13));
  CHECK_EQ(t.cpu.vector_base(), 0xFFFF0000);
  t.cpu.cp15_write(0, 1, 0, 0, t.cpu.c1() & ~(1u << 13));
  t.arm({0xEF000000 /* swi #0 */}, 1);
  CHECK_EQ(t.cpu.pc(), 0x08);
}

TEST(exc_data_abort_alignment_entry) {
  Sys s;
  park_vectors(s);
  s.cpu.set_cpsr(MODE_SYS);
  s.cpu.cp15_write(0, 1, 0, 0, s.cpu.c1() | 2);  // A bit: alignment checking
  s.cpu.set_reg(0, 0x8002);
  s.cpu.set_reg(5, 0x55);
  s.arm({0xE5901000 /* ldr r1, [r0] */, 0xE3A05001 /* mov r5, #1 */}, 1);
  CHECK_EQ(s.cpu.pc(), 0x10); CHECK_EQ(s.cpu.cpsr() & 0x1F, MODE_ABT);
  CHECK_EQ(s.r(14), CODE + 8);
  CHECK_EQ(s.cpu.dfsr() & 0xF, 1); CHECK_EQ(s.cpu.far(), 0x8002);
  CHECK(s.cpu.cpsr() & PSR_I); CHECK(!(s.cpu.cpsr() & PSR_F));
  CHECK_EQ(s.cpu.banked_reg(MODE_SYS, 1), 0);  // no partial register update
  // Halfword and LDM alignment faults; byte accesses are fine.
  const u32 bad[] = {0xE1D010B0 /* ldrh r1, [r0] */, 0xE1C010B0 /* strh r1, [r0] */, 0xE8900006 /* ldm r0, {r1, r2} */, 0xE5801000 /* str r1, [r0] */, 0xE1001091 /* swp r1, r1, [r0] */};
  for (u32 w : bad) {
    Sys t;
    park_vectors(t);
    t.cpu.cp15_write(0, 1, 0, 0, t.cpu.c1() | 2);
    t.cpu.set_reg(0, 0x8001);
    t.arm({w}, 1);
    CHECK_EQ(t.cpu.pc(), 0x10);
  }
  Sys u;
  park_vectors(u);
  u.cpu.cp15_write(0, 1, 0, 0, u.cpu.c1() | 2);
  u.cpu.set_reg(0, 0x8001);
  u.arm({0xE5D01000 /* ldrb r1, [r0] */}, 1);
  CHECK_EQ(u.cpu.pc(), CODE + 4);
  // Without the A bit the same accesses succeed.
  Sys v;
  v.cpu.set_reg(0, 0x8002);
  v.arm({0xE5901000 /* ldr r1, [r0] */}, 1);
  CHECK_EQ(v.cpu.pc(), CODE + 4);
}

TEST(exc_abort_returns_and_retries) {
  Sys s;
  park_vectors(s);
  s.put(0x10, {0xE25EF008 /* subs pc, lr, #8 */});
  s.cpu.cp15_write(0, 1, 0, 0, s.cpu.c1() | 2);
  s.cpu.set_reg(0, 0x8002);
  s.put(CODE, {0xE5901000 /* ldr r1, [r0] */});
  s.cpu.set_pc(CODE);
  s.cpu.run(2);  // faulting load, handler returns to the load
  CHECK_EQ(s.cpu.pc(), CODE);
  CHECK_EQ(s.cpu.cpsr() & 0x1F, MODE_SYS);
}

TEST(exc_thumb_data_abort_lr) {
  Sys s;
  park_vectors(s);
  s.cpu.cp15_write(0, 1, 0, 0, s.cpu.c1() | 2);
  s.cpu.set_reg(0, 0x8002);
  s.thumb({0x6801 /* ldr r1, [r0, #0] */}, 1);
  CHECK_EQ(s.cpu.pc(), 0x10); CHECK_EQ(s.r(14), CODE + 8); CHECK(s.cpu.spsr() & PSR_T);
}

TEST(cp15_id_registers) {
  Sys s;
  s.arm({
      0xEE100F10 /* mrc p15, 0, r0, c0, c0, 0 */,
      0xEE101F30 /* mrc p15, 0, r1, c0, c0, 1 */,
      0xEE102F50 /* mrc p15, 0, r2, c0, c0, 2 */,
  });
  CHECK_EQ(s.r(0), 0x41069265); CHECK_EQ(s.r(1), 0x1D152152); CHECK_EQ(s.r(2), 0);
}

TEST(cp15_control_register) {
  Sys s;
  s.arm({0xEE110F10 /* mrc p15, 0, r0, c1, c0, 0 */});
  CHECK_EQ(s.r(0), 0x00050078);
  // Write all control bits we model; M is left clear so the code keeps running untranslated.
  s.cpu.set_reg(1, 0x0000F386 | 0x00050078);
  s.arm({0xEE011F10 /* mcr p15, 0, r1, c1, c0, 0 */, 0xEE112F10 /* mrc p15, 0, r2, c1, c0, 0 */});
  CHECK_EQ(s.r(2) & 0xF386, 0xF386);
  CHECK(s.cpu.vector_base() == 0xFFFF0000);
  CHECK(!s.cpu.mmu_enabled());
  // Read-only/forced bits cannot be cleared.
  s.cpu.set_reg(1, 0);
  s.arm({0xEE011F10 /* mcr p15, 0, r1, c1, c0, 0 */, 0xEE112F10 /* mrc p15, 0, r2, c1, c0, 0 */});
  CHECK_EQ(s.r(2), 0x00050070);
  CHECK_EQ(s.cpu.vector_base(), 0);
}

TEST(cp15_simple_registers_roundtrip) {
  Sys s;
  s.cpu.set_reg(0, 0xDEAD4000);
  s.arm({0xEE020F10 /* mcr p15, 0, r0, c2, c0, 0 */, 0xEE121F10 /* mrc p15, 0, r1, c2, c0, 0 */});
  CHECK_EQ(s.r(1), 0xDEAD4000); CHECK_EQ(s.cpu.ttbr(), 0xDEAD4000);
  s.cpu.set_reg(0, 0x55555551);
  s.arm({0xEE030F10 /* mcr p15, 0, r0, c3, c0, 0 */, 0xEE131F10 /* mrc p15, 0, r1, c3, c0, 0 */});
  CHECK_EQ(s.r(1), 0x55555551); CHECK_EQ(s.cpu.dacr(), 0x55555551);
  s.cpu.set_reg(0, 0x1B5);
  s.arm({0xEE050F10 /* mcr p15, 0, r0, c5, c0, 0 */, 0xEE151F10 /* mrc p15, 0, r1, c5, c0, 0 */});
  CHECK_EQ(s.r(1), 0x1B5);
  s.cpu.set_reg(0, 0x15);
  s.arm({0xEE050F30 /* mcr p15, 0, r0, c5, c0, 1 */, 0xEE151F30 /* mrc p15, 0, r1, c5, c0, 1 */, 0xEE152F10 /* mrc p15, 0, r2, c5, c0, 0 */});
  CHECK_EQ(s.r(1), 0x15); CHECK_EQ(s.r(2), 0x1B5);
  s.cpu.set_reg(0, 0x12345678);
  s.arm({0xEE060F10 /* mcr p15, 0, r0, c6, c0, 0 */, 0xEE161F10 /* mrc p15, 0, r1, c6, c0, 0 */});
  CHECK_EQ(s.r(1), 0x12345678);
  s.cpu.set_reg(0, 0xAB);
  s.arm({0xEE090F10 /* mcr p15, 0, r0, c9, c0, 0 */, 0xEE090F30 /* mcr p15, 0, r0, c9, c0, 1 */, 0xEE191F10 /* mrc p15, 0, r1, c9, c0, 0 */});
  CHECK_EQ(s.r(1), 0xAB);
  s.cpu.set_reg(0, 0x77);
  s.arm({0xEE090F11 /* mcr p15, 0, r0, c9, c1, 0 */, 0xEE191F11 /* mrc p15, 0, r1, c9, c1, 0 */, 0xEE192F31 /* mrc p15, 0, r2, c9, c1, 1 */});
  CHECK_EQ(s.r(1), 0x77); CHECK_EQ(s.r(2), 0);
  s.cpu.set_reg(0, 0x88);
  s.arm({0xEE0A0F10 /* mcr p15, 0, r0, c10, c0, 0 */, 0xEE1A1F10 /* mrc p15, 0, r1, c10, c0, 0 */});
  CHECK_EQ(s.r(1), 0x88);
  s.cpu.set_reg(0, 0x04000000);
  s.arm({0xEE0D0F10 /* mcr p15, 0, r0, c13, c0, 0 */, 0xEE1D1F10 /* mrc p15, 0, r1, c13, c0, 0 */});
  CHECK_EQ(s.r(1), 0x04000000); CHECK_EQ(s.cpu.fcse_pid(), 0x04000000);
  s.cpu.set_reg(0, 0x12345);
  s.arm({0xEE0D0F30 /* mcr p15, 0, r0, c13, c0, 1 */, 0xEE1D1F30 /* mrc p15, 0, r1, c13, c0, 1 */, 0xEE1D2F10 /* mrc p15, 0, r2, c13, c0, 0 */});
  CHECK_EQ(s.r(1), 0x12345); CHECK_EQ(s.r(2), 0x04000000);
  s.arm({0xEE1F1F10 /* mrc p15, 0, r1, c15, c0, 0 */, 0xEE0F0F11 /* mcr p15, 0, r0, c15, c1, 0 */});
  CHECK_EQ(s.r(1), 0);
  s.arm({0xEEF71F98 /* mrc p15, 7, r1, c7, c8, 4 */});  // seen in the firmware: must not trap
  CHECK_EQ(s.cpu.pc(), CODE + 4);
}

TEST(cp15_cache_ops_are_nops) {
  Sys s;
  s.cpu.set_reg(0, 0x8000);
  s.arm({
      0xEE070F15 /* mcr p15, 0, r0, c7, c5, 0 */,    // invalidate I cache
      0xEE070F35 /* mcr p15, 0, r0, c7, c5, 1 */,    // invalidate I line
      0xEE070F16 /* mcr p15, 0, r0, c7, c6, 0 */,    // invalidate D cache
      0xEE070F36 /* mcr p15, 0, r0, c7, c6, 1 */,
      0xEE070F17 /* mcr p15, 0, r0, c7, c7, 0 */,    // invalidate both
      0xEE070F3A /* mcr p15, 0, r0, c7, c10, 1 */,   // clean D line
      0xEE070F5A /* mcr p15, 0, r0, c7, c10, 2 */,
      0xEE070F9A /* mcr p15, 0, r0, c7, c10, 4 */,   // drain write buffer
      0xEE070F3E /* mcr p15, 0, r0, c7, c14, 1 */,
      0xEE070FD5 /* mcr p15, 0, r0, c7, c5, 6 */,    // flush branch target cache
      0xEE070F3D /* mcr p15, 0, r0, c7, c13, 1 */,   // prefetch I line
  });
  CHECK_EQ(s.cpu.pc(), CODE + 11 * 4);
  CHECK(!s.cpu.halted());
}

TEST(cp15_test_and_clean_sets_z) {
  Sys s;
  s.set_flags(0);
  s.arm({0xEE17FF7A /* mrc p15, 0, apsr_nzcv, c7, c10, 3 */});
  CHECK(s.Z());
  s.set_flags(0);
  s.arm({0xEE17FF7E /* mrc p15, 0, apsr_nzcv, c7, c14, 3 */});
  CHECK(s.Z());
  // The usual firmware loop terminates immediately: "1: mrc ...; bne 1b".
  s.set_flags(0);
  s.arm({0xEE17FF7A /* mrc p15, 0, apsr_nzcv, c7, c10, 3 */, 0x1AFFFFFC /* bne .-8 */, 0xE3A01007 /* mov r1, #7 */}, 3);
  CHECK_EQ(s.r(1), 7);
}

TEST(cp15_user_mode_is_undefined) {
  Sys s;
  s.put(0x04, {0xE1A00000 /* nop */});
  s.cpu.set_cpsr(MODE_USR);
  s.arm({0xEE100F10 /* mrc p15, 0, r0, c0, c0, 0 */}, 1);
  CHECK_EQ(s.cpu.pc(), 0x04); CHECK_EQ(s.cpu.cpsr() & 0x1F, MODE_UND); CHECK_EQ(s.r(14), CODE + 4);
  s.cpu.set_cpsr(MODE_USR);
  s.arm({0xEE070F90 /* mcr p15, 0, r0, c7, c0, 4 */}, 1);
  CHECK_EQ(s.cpu.pc(), 0x04);
  CHECK(!s.cpu.halted());
}

TEST(wfi_halts_until_interrupt) {
  Sys s;
  s.put(CODE, {0xEE070F90 /* mcr p15, 0, r0, c7, c0, 4 */, 0xE3A01001 /* mov r1, #1 */, 0xE3A02002 /* mov r2, #2 */});
  s.cpu.set_pc(CODE);
  CHECK_EQ(s.cpu.run(100), 1);
  CHECK(s.cpu.halted());
  CHECK_EQ(s.cpu.run(100), 0);  // still halted, nothing runs
  CHECK_EQ(s.r(1), 0);
  s.cpu.set_irq(true);          // masked in CPSR, but wakes the core anyway
  CHECK_EQ(s.cpu.run(1), 1);
  CHECK(!s.cpu.halted());
  CHECK_EQ(s.r(1), 1);          // execution resumed after the WFI without taking an exception
  CHECK_EQ(s.cpu.cpsr() & 0x1F, MODE_SYS);
  // With the interrupt unmasked, the exception is taken on wake-up and LR points after the WFI.
  Sys t;
  park_vectors(t);
  t.cpu.set_cpsr(MODE_SYS);
  t.put(CODE, {0xEE070F90 /* mcr p15, 0, r0, c7, c0, 4 */, 0xE3A01001 /* mov r1, #1 */});
  t.cpu.set_pc(CODE);
  CHECK_EQ(t.cpu.run(10), 1);
  CHECK(t.cpu.halted());
  t.cpu.set_fiq(true);
  t.cpu.run(1);
  CHECK(!t.cpu.halted());
  CHECK_EQ(t.cpu.cpsr() & 0x1F, MODE_FIQ); CHECK_EQ(t.r(14), CODE + 4 + 4);
  // An already asserted line also ends the wait immediately.
  Sys u;
  u.put(CODE, {0xEE070F90 /* mcr p15, 0, r0, c7, c0, 4 */, 0xE3A01001 /* mov r1, #1 */});
  u.cpu.set_pc(CODE);
  u.cpu.set_irq(true);
  CHECK_EQ(u.cpu.run(2), 2);
  CHECK_EQ(u.r(1), 1);
}

TEST(hooks_replace_instructions) {
  Sys s;
  s.put(CODE, {0xE3A00001 /* mov r0, #1 */, 0xE3A00002 /* mov r0, #2 */, 0xE3A01003 /* mov r1, #3 */, 0xE3A02004 /* mov r2, #4 */});
  int calls = 0;
  s.cpu.add_exec_hook(CODE + 4, [&](Arm926& c) {
    ++calls;
    c.set_reg(5, 0x99);
    c.set_pc(CODE + 8);  // skip the original instruction
    return true;
  });
  s.cpu.set_pc(CODE);
  int n = s.cpu.run(4);
  CHECK_EQ(n, 4); CHECK_EQ(calls, 1);
  CHECK_EQ(s.r(0), 1); CHECK_EQ(s.r(5), 0x99); CHECK_EQ(s.r(1), 3); CHECK_EQ(s.r(2), 4);
  // A hook returning false lets the instruction execute.
  Sys t;
  t.put(CODE, {0xE3A00001 /* mov r0, #1 */, 0xE3A00002 /* mov r0, #2 */});
  int seen = 0;
  t.cpu.add_exec_hook(CODE + 4, [&](Arm926&) { ++seen; return false; });
  t.cpu.set_pc(CODE);
  t.cpu.run(2);
  CHECK_EQ(seen, 1); CHECK_EQ(t.r(0), 2);
  // Removal, Thumb addresses (bit 0 ignored), HLE "return" via LR.
  t.cpu.remove_exec_hook(CODE + 4);
  t.cpu.set_pc(CODE);
  t.cpu.run(2);
  CHECK_EQ(seen, 1);
  Sys u;
  u.puth(CODE, {0x2001 /* movs r0, #1 */, 0x2002 /* movs r0, #2 */, 0x2003 /* movs r0, #3 */});
  u.cpu.set_reg(14, CODE + 4 + 1);
  u.cpu.add_exec_hook(CODE + 2, [](Arm926& c) { c.set_reg(7, 0x42); c.set_pc(c.reg(14)); return true; });
  u.cpu.set_pc(CODE | 1);
  u.cpu.run(3);
  CHECK_EQ(u.r(0), 3); CHECK_EQ(u.r(7), 0x42); CHECK(u.cpu.thumb());
  u.cpu.clear_exec_hooks();
}

TEST(run_loop_counters_and_history) {
  Sys s;
  s.put(CODE, {0xE3A00001 /* mov r0, #1 */, 0xE3A00002 /* mov r0, #2 */, 0xE3A00003 /* mov r0, #3 */, 0xEAFFFFFE /* b .-0 */});
  s.cpu.set_pc(CODE);
  u64 before = s.cpu.instr_count();
  CHECK_EQ(s.cpu.run(10), 10);
  CHECK_EQ(s.cpu.instr_count() - before, 10);
  auto h = s.cpu.pc_history();
  CHECK_EQ(h[63], CODE + 12);   // the last executed PC is the branch-to-self
  CHECK_EQ(h[62], CODE + 12);
  CHECK_EQ(h[61], CODE + 12);
  CHECK_EQ(h[60], CODE + 12);
  CHECK_EQ(h[59], CODE + 12);
  Sys t;
  t.put(CODE, {0xE3A00001 /* mov r0, #1 */, 0xE3A00002 /* mov r0, #2 */, 0xE3A00003 /* mov r0, #3 */, 0xEAFFFFFE /* b .-0 */});
  t.cpu.set_pc(CODE);
  t.cpu.add_exec_hook(CODE + 4, [](Arm926& c) { c.request_stop(); return false; });
  CHECK_EQ(t.cpu.run(100), 2);  // the hooked instruction still executes, then run() returns
  CHECK_EQ(t.r(0), 2);
}
