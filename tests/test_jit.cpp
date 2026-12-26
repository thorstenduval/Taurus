// Properties the JIT must share with the interpreter: exact budgets, coherence with modified code, page remapping, interrupts.
#include "harness.h"

namespace {
// add r0,r0,#1 ; add r1,r1,r0 ; subs r2,r2,#1 ; bne loop ; b .
void put_loop(Sys& s, u32 at) { s.put(at, {0xE2800001, 0xE0811000, 0xE2522001, 0x1AFFFFFB, 0xEAFFFFFE}); }
}  // namespace

TEST(jit_exact_budget) {
  for (int budget : {1, 2, 3, 4, 5, 7, 11, 401, 4099}) {
    Sys a, b;
    b.cpu.set_jit(false);
    for (Sys* s : {&a, &b}) { put_loop(*s, CODE); s->cpu.set_reg(2, 100000); s->cpu.set_pc(CODE); }
    for (int k = 0; k < 20; ++k) {
      CHECK_EQ(a.cpu.run(budget), budget);
      CHECK_EQ(b.cpu.run(budget), budget);
      CHECK_EQ(a.cpu.pc(), b.cpu.pc());
      for (int r = 0; r < 3; ++r) CHECK_EQ(a.r(r), b.r(r));
    }
    CHECK_EQ(a.cpu.instr_count(), b.cpu.instr_count());
  }
}

TEST(jit_code_modified_from_outside) {
  Sys s;
  put_loop(s, CODE);
  s.cpu.set_reg(2, 1000000);
  s.cpu.set_pc(CODE);
  s.cpu.run(4000);
  CHECK_EQ(s.r(0), 1000);
  s.bus.write32(CODE, 0xE2800002);  // add r0,r0,#2 (as DMA or a loader would)
  s.cpu.run(4000);
  CHECK_EQ(s.r(0), 3000);
}

TEST(jit_code_modified_often) {
  // Past 200 changes a page is only compiled again after 100 visits: both sides of that limit, and the switch in mid-run.
  Sys s;
  put_loop(s, CODE);
  s.cpu.set_reg(2, 1000000);
  s.cpu.set_pc(CODE);
  u32 want = 0;
  for (u32 round = 0; round < 700; ++round) {
    const u32 step = round % 7 + 1, loops = round % 3 ? 300 : 20;
    s.bus.write32(CODE, 0xE2800000 | step);
    s.cpu.run(static_cast<int>(4 * loops));
    want += step * loops;
    CHECK_EQ(s.r(0), want);
  }
}

TEST(jit_code_next_to_busy_data) {
  // The word before the loop is written all the time (the Java VM's counter and dispatch stub): such a page is not watched any more,
  // its blocks check themselves. Changes must still be seen: from outside, by the code itself, ARM and Thumb.
  Sys s;
  // counter ; loop: add r0,r0,#1 ; str r0,[r5] ; add r1,r1,#1 ; subs r2,r2,#1 ; bne loop ; b .
  s.put(CODE, {0, 0xE2800001, 0xE5850000, 0xE2811001, 0xE2522001, 0x1AFFFFFA, 0xEAFFFFFE});
  s.cpu.set_reg(5, CODE);
  s.cpu.set_reg(2, 1000000);
  s.cpu.set_pc(CODE + 4);
  s.cpu.run(5 * 2000);
  CHECK_EQ(s.r(1), 2000);
  CHECK_EQ(s.bus.read32(CODE), 2000);
  u32 want = 2000;
  for (u32 round = 0; round < 500; ++round) {               // from outside
    const u32 step = round % 9 + 1;
    s.bus.write32(CODE + 12, 0xE2811000 | step);
    s.cpu.run(5 * 7);
    want += step * 7;
    CHECK_EQ(s.r(1), want);
  }
  s.bus.write32(CODE + 12, 0xE2811001);
  s.cpu.set_reg(1, 0);
  s.cpu.run(5 * 2000);
  s.cpu.set_reg(5, CODE + 12);                              // the loop now overwrites its next instruction ...
  s.cpu.set_reg(0, 0xE281100F);                             // ... with add r1,r1,#0x10 (r0 is incremented first)
  s.cpu.set_reg(1, 0);
  s.cpu.run(3);
  CHECK_EQ(s.r(1), 0x10);

  Sys t;
  // Thumb, counter 2 bytes after the end: adds r0,#1 ; str r0,[r5] ; adds r1,#1 ; subs r2,#1 ; bne loop ; b . ; counter
  t.puth(CODE, {0x3001, 0x6028, 0x3101, 0x3A01, 0xD1FA, 0xE7FE, 0, 0});
  t.cpu.set_reg(5, CODE + 12);
  t.cpu.set_reg(2, 1000000);
  t.cpu.set_pc(CODE | 1);
  t.cpu.run(5 * 2000);
  CHECK_EQ(t.r(1), 2000);
  want = 2000;
  for (u32 round = 0; round < 500; ++round) {
    const u32 step = round % 9 + 1;
    t.bus.write16(CODE + 4, static_cast<u16>(0x3100 | step));
    t.cpu.run(5 * 7);
    want += step * 7;
    CHECK_EQ(t.r(1), want);
  }
}

TEST(jit_code_modifies_itself) {
  Sys s;
  // loop: add r0,r0,#1 ; str r4,[r5] ; add r0,r0,#1 (r5 points here) ; subs r2,r2,#1 ; bne loop ; b .
  s.put(CODE, {0xE2800001, 0xE5854000, 0xE2800001, 0xE2522001, 0x1AFFFFFA, 0xEAFFFFFE});
  s.cpu.set_reg(5, CODE + 8);
  s.cpu.set_reg(4, 0xE2800001);  // same instruction: rewritten, not changed
  s.cpu.set_reg(2, 50);
  s.cpu.set_pc(CODE);
  s.cpu.run(250);
  CHECK_EQ(s.r(0), 100);
  s.cpu.set_reg(4, 0xE2800010);  // add r0,r0,#16: must be seen by the very next instruction
  s.cpu.set_reg(0, 0);
  s.cpu.set_reg(2, 10);
  s.cpu.set_pc(CODE);
  s.cpu.run(50);
  CHECK_EQ(s.r(0), 170);
}

TEST(jit_bxj_and_constant_carry) {
  // Every logical operation with a rotated constant (new C = its bit 31), old C 0 and 1, C read afterwards; loop closed with BXJ.
  for (u32 opc : {0u, 1u, 8u, 9u, 12u, 13u, 14u, 15u})
    for (u32 con : {0x102u, 0x2FFu, 0x480u, 0xB01u})  // 0x80000000, 0xF000000F, 0x80000000 (rot 8), 0x400
      for (u32 cond : {14u, 0u, 2u, 8u}) {            // al, eq, cs, hi
        Sys a, b;
        b.cpu.set_jit(false);
        for (Sys* s : {&a, &b}) {
          s->put(CODE, {0xE1B030A2,                                                        // movs r3, r2, lsr #1 (C = bit 0 of r2)
                        cond << 28 | 0x02100000 | opc << 21 | 1 << 16 | 4 << 12 | con,     // op{cond}s r4, r1, #con
                        0xE0A55005, 0x82800001, 0x22800C01,                                // adc r5,r5,r5 ; addhi r0,r0,#1 ; addcs r0,r0,#256
                        0xE0811002, 0xE2522001, 0x112FFF26, 0xEAFFFFFE});                  // add r1,r1,r2 ; subs r2 ; bxjne r6 ; b .
          s->cpu.set_reg(1, 0x7FFFFFF0);
          s->cpu.set_reg(2, 40);
          s->cpu.set_reg(6, CODE);
          s->cpu.set_reg(14, 0x1234);
          s->cpu.set_pc(CODE);
          CHECK_EQ(s->cpu.run(320), 320);
        }
        for (int r = 0; r < 7; ++r) CHECK_EQ(a.r(r), b.r(r));
        CHECK_EQ(a.r(2), 0u);
        CHECK_EQ(a.r(14), 0x1234u);
        CHECK_EQ(a.cpu.cpsr(), b.cpu.cpsr());
      }
}

TEST(jit_data_next_to_code) {
  Sys s;
  // loop: ldr r3,[r5] ; add r3,r3,#1 ; str r3,[r5] ; subs r2,r2,#1 ; bne loop ; b .
  s.put(CODE, {0xE5953000, 0xE2833001, 0xE5853000, 0xE2522001, 0x1AFFFFFA, 0xEAFFFFFE});
  s.cpu.set_reg(5, CODE + 0x800);  // same page, other 64-byte piece
  s.cpu.set_reg(2, 1000);
  s.cpu.set_pc(CODE);
  s.cpu.run(5000);
  CHECK_EQ(s.bus.read32(CODE + 0x800), 1000);
}

TEST(jit_remapped_page) {
  // Small page at VA 0x00100000 is switched between two frames; only a single-entry TLB invalidate tells the CPU.
  Sys s;
  const u32 ttb = 0x8000, l2 = 0xC000, va = 0x00100000, f1 = 0x20000, f2 = 0x21000;
  s.bus.write32(ttb, 0x00000C02);                 // section 0: identity, full access
  s.bus.write32(ttb + 4, l2 | 1);                 // coarse table
  s.bus.write32(l2, f1 | 0xFF2);
  {
    s.put(f1, {0xE2800001, 0xE12FFF1E});          // add r0,r0,#1 ; bx lr
    s.put(f2, {0xE2800C01, 0xE12FFF1E});          // add r0,r0,#256 ; bx lr
  }
  // loop: blx r6 ; subs r2,r2,#1 ; bne loop ; b .
  s.put(CODE, {0xE12FFF36, 0xE2522001, 0x1AFFFFFC, 0xEAFFFFFE});
  s.cpu.cp15_write(0, 2, 0, 0, ttb);
  s.cpu.cp15_write(0, 3, 0, 0, 3);
  s.cpu.cp15_write(0, 1, 0, 0, 1);
  s.cpu.set_reg(6, va);
  for (int round = 0; round < 4; ++round) {
    s.bus.write32(l2, (round & 1 ? f2 : f1) | 0xFF2);
    s.cpu.cp15_write(0, 8, 5, 1, va);
    s.cpu.set_reg(0, 0);
    s.cpu.set_reg(2, 50);
    s.cpu.set_pc(CODE);
    s.cpu.run(250);
    CHECK_EQ(s.r(0), round & 1 ? 50u * 256 : 50u);
  }
}

namespace {
struct IrqDev : MmioDevice {
  Arm926* cpu = nullptr;
  u64 seen = 0;
  u32 read(u32, int) override { seen = cpu->instr_count(); return 0; }
  void write(u32, u32, int) override { cpu->set_irq(true); }
};
}  // namespace

TEST(jit_interrupt_from_store) {
  // A device that raises the line in the middle of a block: the interrupt is taken before the next instruction.
  Sys s;
  IrqDev dev;
  dev.cpu = &s.cpu;
  s.bus.map_mmio(0x300000, 0x1000, &dev, "dev");
  s.put(0x18, {0xEAFFFFFE});
  // add r0,r0,#1 ; subs r2,r2,#1 ; ldreq r3,[r5] ; streq r0,[r5] ; add r0,r0,#1 ; b loop
  s.put(CODE, {0xE2800001, 0xE2522001, 0x05953000, 0x05850000, 0xE2800001, 0xEAFFFFF9});
  s.cpu.set_cpsr(MODE_SYS);
  s.cpu.set_reg(5, 0x300000);
  s.cpu.set_reg(2, 20);
  s.cpu.set_pc(CODE);
  s.cpu.run(1000);
  CHECK_EQ(s.r(0), 39);
  CHECK_EQ(dev.seen, 19u * 6 + 3);                // the count includes the load itself
  CHECK_EQ(s.cpu.reg(14), CODE + 0x10 + 4);
  CHECK_EQ(s.cpu.spsr() & PSR_Z, PSR_Z);
}

TEST(jit_known_loops) {
  // The firmware's copy/fill loops run natively (Jit::run_loop): registers, memory, flags and instruction counts must match the
  // interpreter at every budget, across pages, for overlapping ranges, misaligned pointers, negative and zero lengths.
  const std::initializer_list<u32> loops[3] = {
      {0xE1500007, 0xB4952004, 0xB2841004, 0xB5842000, 0xB1A04001, 0xB2800001, 0xBAFFFFF8, 0xEAFFFFFE},
      {0xE15C0002, 0xD28CC001, 0xD4801004, 0xDAFFFFFB, 0xEAFFFFFE},
      {0x28B15018, 0x28A05018, 0x28B15018, 0x28A05018, 0x22522020, 0x2AFFFFF9, 0xEAFFFFFE}};
  u32 seed = 1;
  auto rnd = [&](u32 n) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % n; };
  Sys a, b;
  b.cpu.set_jit(false);
  for (u32 round = 0; round < 1500; ++round) {
    const u32 kind = round % 3, at = CODE + kind * 0x40;
    const u32 src = 0x10000 + rnd(0x1000) * 4 + (rnd(16) ? 0 : rnd(4));
    const u32 dst = rnd(3) ? 0x20000 + rnd(0x1000) * 4 + (rnd(16) ? 0 : rnd(4)) : src + rnd(40) * 4 - 80;
    const u32 n = rnd(8) ? rnd(3000) : rnd(20) - 10, start = rnd(5) - 2, flags = rnd(16);
    for (Sys* s : {&a, &b}) {
      s->put(at, loops[kind]);
      for (u32 r = 0; r < 13; ++r) s->cpu.set_reg(static_cast<int>(r), 0x1000 * r + round);
      if (kind == 0) { s->cpu.set_reg(0, start); s->cpu.set_reg(7, start + n); s->cpu.set_reg(4, dst); s->cpu.set_reg(5, src); }
      if (kind == 1) { s->cpu.set_reg(12, start); s->cpu.set_reg(2, start + n); s->cpu.set_reg(0, dst); }
      if (kind == 2) { s->cpu.set_reg(1, src & ~3u); s->cpu.set_reg(0, dst & ~3u); s->cpu.set_reg(2, n < 3000 ? n : 0); }
      s->set_flags(flags);
      s->cpu.set_pc(at);
    }
    for (int k = 0; k < 6; ++k) {
      const int budget = k == 5 ? 30000 : static_cast<int>(1 + rnd(2500));
      a.cpu.run(budget);
      b.cpu.run(budget);
      CHECK_EQ(a.cpu.pc(), b.cpu.pc());
      for (int r = 0; r < 15; ++r) CHECK_EQ(a.r(r), b.r(r));
    }
    CHECK_EQ(a.cpu.cpsr(), b.cpu.cpsr());
    CHECK_EQ(a.cpu.instr_count(), b.cpu.instr_count());
    if (round % 50 == 49)
      for (u32 m = 0xF000; m < 0x28000; m += 4) CHECK_EQ(a.bus.read32(m), b.bus.read32(m));
  }
}

TEST(jit_literal_next_to_busy_data) {
  // Constants the code reads from its own page must not be frozen into self-checking blocks.
  Sys s;
  // counter ; loop: ldr r3,[pc,#16] ; add r1,r1,r3 ; str r1,[r5] ; subs r2,r2,#1 ; bne loop ; b . ; literal at CODE+0x1C
  s.put(CODE, {0, 0xE59F3010, 0xE0811003, 0xE5851000, 0xE2522001, 0x1AFFFFFA, 0xEAFFFFFE, 1});
  s.cpu.set_reg(5, CODE);
  s.cpu.set_reg(2, 1000000);
  s.cpu.set_pc(CODE + 4);
  s.cpu.run(5 * 2000);
  CHECK_EQ(s.r(1), 2000);
  s.bus.write32(CODE + 0x1C, 5);
  s.cpu.run(5 * 100);
  CHECK_EQ(s.r(1), 2500);
}
