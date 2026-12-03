// Thumb-1 instruction tests. Words are generated from the assembly in the trailing comments.
#include "harness.h"

TEST(thumb_shift_immediate) {
  Sys s;
  s.cpu.set_reg(1, 0x80000001);
  s.thumb({0x004A /* lsls r2, r1, #1 */});
  CHECK_EQ(s.r(2), 2); CHECK(s.C()); CHECK(!s.N());
  s.thumb({0x084A /* lsrs r2, r1, #1 */});
  CHECK_EQ(s.r(2), 0x40000000); CHECK(s.C());
  s.thumb({0x080A /* lsrs r2, r1, #32 */});  // imm 0 means 32
  CHECK_EQ(s.r(2), 0); CHECK(s.C()); CHECK(s.Z());
  s.thumb({0x100A /* asrs r2, r1, #32 */});
  CHECK_EQ(s.r(2), 0xFFFFFFFF); CHECK(s.C()); CHECK(s.N());
  s.thumb({0x17CA /* asrs r2, r1, #31 */});
  CHECK_EQ(s.r(2), 0xFFFFFFFF); CHECK(!s.C());
  s.set_flags(2);
  s.thumb({0x000A /* lsls r2, r1, #0 */});  // MOVS: carry unchanged, flags from value
  CHECK_EQ(s.r(2), 0x80000001); CHECK(s.C()); CHECK(s.N());
  s.set_flags(0);
  s.thumb({0x000A /* lsls r2, r1, #0 */});
  CHECK(!s.C());
}

TEST(thumb_add_sub) {
  Sys s;
  s.cpu.set_reg(1, 10);
  s.cpu.set_reg(2, 3);
  s.thumb({0x188B /* adds r3, r1, r2 */, 0x1A8C /* subs r4, r1, r2 */, 0x1DCD /* adds r5, r1, #7 */, 0x1FCE /* subs r6, r1, #7 */});
  CHECK_EQ(s.r(3), 13); CHECK_EQ(s.r(4), 7); CHECK_EQ(s.r(5), 17); CHECK_EQ(s.r(6), 3);
  s.cpu.set_reg(1, 0x7FFFFFFF);
  s.thumb({0x1C4B /* adds r3, r1, #1 */});
  CHECK(s.N()); CHECK(s.V()); CHECK(!s.C());
  s.cpu.set_reg(1, 0);
  s.thumb({0x1E4B /* subs r3, r1, #1 */});
  CHECK_EQ(s.r(3), 0xFFFFFFFF); CHECK(s.N()); CHECK(!s.C());
}

TEST(thumb_imm8_ops) {
  Sys s;
  s.thumb({0x20C8 /* movs r0, #200 */, 0x3064 /* adds r0, #100 */, 0x382C /* subs r0, #44 */});
  CHECK_EQ(s.r(0), 256);
  s.thumb({0x2100 /* movs r1, #0 */});
  CHECK(s.Z());
  s.thumb({0x2105 /* movs r1, #5 */, 0x2906 /* cmp r1, #6 */});
  CHECK(s.N()); CHECK(!s.C()); CHECK_EQ(s.r(1), 5);
  s.thumb({0x21FF /* movs r1, #255 */, 0x29FF /* cmp r1, #255 */});
  CHECK(s.Z()); CHECK(s.C());
}

TEST(thumb_alu_ops) {
  Sys s;
  struct Op { u32 word; u32 a, b, expect; };
  const Op ops[] = {
      {0x4008 /* ands r0, r1 */, 0xF0F0, 0x0FF0, 0x00F0},
      {0x4048 /* eors r0, r1 */, 0xF0F0, 0x0FF0, 0xFF00},
      {0x4308 /* orrs r0, r1 */, 0xF0F0, 0x0FF0, 0xFFF0},
      {0x4388 /* bics r0, r1 */, 0xF0F0, 0x0FF0, 0xF000},
      {0x43C8 /* mvns r0, r1 */, 0xF0F0, 0x0FF0, 0xFFFFF00F},
      {0x4348 /* muls r0, r1, r0 */, 7, 6, 42},
      {0x4248 /* negs r0, r1 */, 0, 5, 0xFFFFFFFB},
      {0x4088 /* lsls r0, r1 */, 1, 4, 16},
      {0x40C8 /* lsrs r0, r1 */, 0x80, 4, 8},
      {0x4108 /* asrs r0, r1 */, 0x80000000, 4, 0xF8000000},
      {0x41C8 /* rors r0, r1 */, 0x12345678, 8, 0x78123456},
  };
  for (const Op& o : ops) {
    s.cpu.set_reg(0, o.a);
    s.cpu.set_reg(1, o.b);
    s.thumb({static_cast<u16>(o.word)});
    CHECK_EQ(s.r(0), o.expect);
  }
  // Compare / test group.
  s.cpu.set_reg(0, 5); s.cpu.set_reg(1, 5);
  s.thumb({0x4288 /* cmp r0, r1 */});
  CHECK(s.Z() && s.C());
  s.thumb({0x42C8 /* cmn r0, r1 */});
  CHECK(!s.Z() && !s.C());
  s.cpu.set_reg(1, 0xA);
  s.thumb({0x4208 /* tst r0, r1 */});
  CHECK(s.Z());
  // ADC / SBC use the carry.
  s.cpu.set_reg(0, 10); s.cpu.set_reg(1, 3);
  s.set_flags(2);
  s.thumb({0x4148 /* adcs r0, r1 */});
  CHECK_EQ(s.r(0), 14);
  s.cpu.set_reg(0, 10);
  s.set_flags(0);
  s.thumb({0x4188 /* sbcs r0, r1 */});
  CHECK_EQ(s.r(0), 6);
  // Shift by register flags: carry out and amount > 31.
  s.cpu.set_reg(0, 0x80000001); s.cpu.set_reg(1, 33);
  s.set_flags(0);
  s.thumb({0x4088 /* lsls r0, r1 */});
  CHECK_EQ(s.r(0), 0); CHECK(!s.C()); CHECK(s.Z());
  s.cpu.set_reg(0, 0x80000001); s.cpu.set_reg(1, 32);
  s.thumb({0x40C8 /* lsrs r0, r1 */});
  CHECK_EQ(s.r(0), 0); CHECK(s.C());
  s.cpu.set_reg(0, 0x80000001); s.cpu.set_reg(1, 0);
  s.set_flags(2);
  s.thumb({0x4088 /* lsls r0, r1 */});  // amount 0: carry unchanged
  CHECK_EQ(s.r(0), 0x80000001); CHECK(s.C());
  // MUL leaves C alone.
  s.cpu.set_reg(0, 2); s.cpu.set_reg(1, 0x80000000);
  s.set_flags(2);
  s.thumb({0x4348 /* muls r0, r1, r0 */});
  CHECK_EQ(s.r(0), 0); CHECK(s.Z()); CHECK(s.C());
}

TEST(thumb_hi_register_ops) {
  Sys s;
  s.cpu.set_reg(8, 0x100);
  s.cpu.set_reg(1, 0x20);
  s.thumb({0x4441 /* add r1, r8 */, 0x4689 /* mov r9, r1 */, 0x44CA /* add r10, r9 */, 0x45C1 /* cmp r9, r8 */});
  CHECK_EQ(s.r(1), 0x120); CHECK_EQ(s.r(9), 0x120); CHECK_EQ(s.r(10), 0x120);
  CHECK(!s.Z() && s.C());
  s.cpu.set_reg(0, 5);
  s.set_flags(0);
  s.thumb({0x4640 /* mov r0, r8 */});   // MOV does not touch flags
  CHECK_EQ(s.cpu.cpsr() >> 28, 0);
  s.thumb({0x4678 /* mov r0, pc */});   // PC reads as address + 4
  CHECK_EQ(s.r(0), CODE + 4);
  s.cpu.set_reg(1, 0x2000);
  s.thumb({0x468F /* mov pc, r1 */}, 1);  // bit 0 clear: stays Thumb (ARMv5 MOV does not interwork)
  CHECK_EQ(s.cpu.pc(), 0x2000); CHECK(s.cpu.thumb());
  s.cpu.set_reg(1, 8);
  s.thumb({0x448F /* add pc, r1 */}, 1);
  CHECK_EQ(s.cpu.pc(), CODE + 4 + 8);
}

TEST(thumb_bx_blx) {
  Sys s;
  s.cpu.set_reg(1, 0x3000);
  s.thumb({0x4708 /* bx r1 */}, 1);
  CHECK_EQ(s.cpu.pc(), 0x3000); CHECK(!s.cpu.thumb());
  s.cpu.set_reg(1, 0x3001);
  s.thumb({0x4708 /* bx r1 */}, 1);
  CHECK_EQ(s.cpu.pc(), 0x3000); CHECK(s.cpu.thumb());
  s.cpu.set_reg(1, 0x3000);
  s.thumb({0x4788 /* blx r1 */}, 1);
  CHECK_EQ(s.cpu.pc(), 0x3000); CHECK(!s.cpu.thumb()); CHECK_EQ(s.r(14), (CODE + 2) | 1);
  s.cpu.set_reg(14, 0x5001);
  s.thumb({0x47F0 /* blx lr */}, 1);
  CHECK_EQ(s.cpu.pc(), 0x5000); CHECK(s.cpu.thumb()); CHECK_EQ(s.r(14), (CODE + 2) | 1);
  s.thumb({0x4770 /* bx lr */}, 1);
  CHECK_EQ(s.cpu.pc(), CODE + 2);
}

TEST(thumb_loads_stores) {
  Sys s;
  s.bus.write32(0x8000, 0x8081F2F3);
  s.cpu.set_reg(1, 0x8000);
  s.cpu.set_reg(2, 4);
  s.thumb({
      0x680B /* ldr r3, [r1, #0] */,
      0x884C /* ldrh r4, [r1, #2] */,
      0x784D /* ldrb r5, [r1, #1] */,
      0x568E /* ldrsb r6, [r1, r2] */,
      0x5E8F /* ldrsh r7, [r1, r2] */,
  });
  CHECK_EQ(s.r(3), 0x8081F2F3); CHECK_EQ(s.r(4), 0x8081); CHECK_EQ(s.r(5), 0xF2);
  CHECK_EQ(s.r(6), 0); CHECK_EQ(s.r(7), 0);
  s.bus.write32(0x8004, 0x000080FF);
  s.thumb({0x568E /* ldrsb r6, [r1, r2] */, 0x5E8F /* ldrsh r7, [r1, r2] */});
  CHECK_EQ(s.r(6), 0xFFFFFFFF); CHECK_EQ(s.r(7), 0xFFFF80FF);
  s.cpu.set_reg(0, 0xAABBCCDD);
  s.thumb({
      0x6088 /* str r0, [r1, #8] */,
      0x5288 /* strh r0, [r1, r2] */,
      0x7308 /* strb r0, [r1, #12] */,
      0x5088 /* str r0, [r1, r2] */,
      0x588B /* ldr r3, [r1, r2] */,
  });
  CHECK_EQ(s.bus.read32(0x8008), 0xAABBCCDD); CHECK_EQ(s.bus.read8(0x800C), 0xDD);
  CHECK_EQ(s.bus.read32(0x8004), 0xAABBCCDD); CHECK_EQ(s.r(3), 0xAABBCCDD);
  s.bus.write32(0x8010, 0x44332211);
  s.cpu.set_reg(1, 0x8011);
  s.thumb({0x680B /* ldr r3, [r1, #0] */});  // unaligned: rotated
  CHECK_EQ(s.r(3), 0x11443322);
  s.cpu.set_reg(1, 0x8000);
  s.thumb({0x80C8 /* strh r0, [r1, #6] */, 0x88CB /* ldrh r3, [r1, #6] */});
  CHECK_EQ(s.r(3), 0xCCDD);
}

TEST(thumb_pc_sp_relative) {
  Sys s;
  s.bus.write32(CODE + 8, 0xCAFEBABE);  // literal at (PC+4 aligned) + imm*4
  s.thumb({0x4801 /* ldr r0, [pc, #4] */});     // PC = CODE+4, +4 = CODE+8
  CHECK_EQ(s.r(0), 0xCAFEBABE);
  // PC alignment: instruction at CODE+2 sees PC aligned down.
  s.bus.write32(CODE + 8, 0x11223344);
  s.puth(CODE, {0x46C0 /* nop */, 0x4800 /* ldr r0, [pc, #0] */});
  s.bus.write32(CODE + 4, 0x55667788);
  s.cpu.set_pc(CODE | 1);
  s.cpu.run(2);  // PC = CODE+6, aligned down to CODE+4
  CHECK_EQ(s.r(0), 0x55667788);
  s.thumb({0xA102 /* add r1, pc, #8 */});  // Align(CODE+4) + 8
  CHECK_EQ(s.r(1), CODE + 12);
  s.cpu.set_reg(13, 0x9000);
  s.thumb({0xA904 /* add r1, sp, #16 */, 0x9102 /* str r1, [sp, #8] */, 0x9A02 /* ldr r2, [sp, #8] */, 0xB003 /* add sp, #12 */, 0xB082 /* sub sp, #8 */});
  CHECK_EQ(s.r(1), 0x9010); CHECK_EQ(s.r(2), 0x9010); CHECK_EQ(s.bus.read32(0x9008), 0x9010);
  CHECK_EQ(s.r(13), 0x9004);
}

TEST(thumb_push_pop) {
  Sys s;
  s.cpu.set_reg(13, 0x9000);
  s.cpu.set_reg(0, 1); s.cpu.set_reg(1, 2); s.cpu.set_reg(14, 0x3001);
  s.thumb({0xB503 /* push {r0, r1, lr} */});
  CHECK_EQ(s.r(13), 0x9000 - 12);
  CHECK_EQ(s.bus.read32(0x9000 - 12), 1); CHECK_EQ(s.bus.read32(0x9000 - 8), 2);
  CHECK_EQ(s.bus.read32(0x9000 - 4), 0x3001);
  s.cpu.set_reg(0, 0); s.cpu.set_reg(1, 0);
  s.thumb({0xBC03 /* pop {r0, r1} */});
  CHECK_EQ(s.r(0), 1); CHECK_EQ(s.r(1), 2); CHECK_EQ(s.r(13), 0x9000 - 4);
  s.thumb({0xBD00 /* pop {pc} */}, 1);   // interworking: bit 0 set stays Thumb
  CHECK_EQ(s.cpu.pc(), 0x3000); CHECK(s.cpu.thumb()); CHECK_EQ(s.r(13), 0x9000);
  s.bus.write32(0x9000, 0x4000);  // bit 0 clear: switches to ARM
  s.thumb({0xBD00 /* pop {pc} */}, 1);
  CHECK_EQ(s.cpu.pc(), 0x4000); CHECK(!s.cpu.thumb());
}

TEST(thumb_ldmia_stmia) {
  Sys s;
  s.cpu.set_reg(0, 0xA); s.cpu.set_reg(1, 0xB); s.cpu.set_reg(2, 0xC);
  s.cpu.set_reg(4, 0x8000);
  s.thumb({0xC407 /* stmia r4!, {r0, r1, r2} */});
  CHECK_EQ(s.r(4), 0x800C); CHECK_EQ(s.bus.read32(0x8000), 0xA); CHECK_EQ(s.bus.read32(0x8008), 0xC);
  s.cpu.set_reg(4, 0x8000);
  s.thumb({0xCC60 /* ldmia r4!, {r5, r6} */});
  CHECK_EQ(s.r(5), 0xA); CHECK_EQ(s.r(6), 0xB); CHECK_EQ(s.r(4), 0x8008);
  s.cpu.set_reg(4, 0x8000);
  s.thumb({0xCC30 /* ldmia r4, {r4, r5} */});  // base in list: no writeback, loaded value wins
  CHECK_EQ(s.r(4), 0xA); CHECK_EQ(s.r(5), 0xB);
}

TEST(thumb_branches) {
  Sys s;
  s.thumb({0xE004 /* b .+12 (offset 4 halfwords from PC+4) */}, 1);
  CHECK_EQ(s.cpu.pc(), CODE + 4 + 8);
  s.thumb({0xE7FE /* b . */}, 1);
  CHECK_EQ(s.cpu.pc(), CODE);
  s.thumb({0xE7FB /* b .-6 */}, 1);
  CHECK_EQ(s.cpu.pc(), CODE - 6);
  s.set_flags(4);  // Z
  s.thumb({0xD002 /* beq .+8 */}, 1);
  CHECK_EQ(s.cpu.pc(), CODE + 8);
  s.thumb({0xD102 /* bne .+8 */}, 1);
  CHECK_EQ(s.cpu.pc(), CODE + 2);
  s.thumb({0xD0FE /* beq . */}, 1);
  CHECK_EQ(s.cpu.pc(), CODE);
  for (u32 cond = 0; cond < 14; ++cond) {
    for (u32 f = 0; f < 16; ++f) {
      s.set_flags(f);
      bool n = f & 8, z = f & 4, c = f & 2, v = f & 1, exp = false;
      switch (cond) {
        case 0: exp = z; break; case 1: exp = !z; break; case 2: exp = c; break; case 3: exp = !c; break;
        case 4: exp = n; break; case 5: exp = !n; break; case 6: exp = v; break; case 7: exp = !v; break;
        case 8: exp = c && !z; break; case 9: exp = !c || z; break; case 10: exp = n == v; break;
        case 11: exp = n != v; break; case 12: exp = !z && n == v; break; default: exp = z || n != v; break;
      }
      s.thumb({static_cast<u16>(0xD002 | (cond << 8))}, 1);
      CHECK_EQ(s.cpu.pc(), exp ? CODE + 8 : CODE + 2);
    }
  }
}

TEST(thumb_bl_pair) {
  Sys s;
  s.thumb({0xF000, 0xF806 /* bl .+16 */}, 2);
  CHECK_EQ(s.cpu.pc(), CODE + 16); CHECK(s.cpu.thumb()); CHECK_EQ(s.r(14), (CODE + 4) | 1);
  s.thumb({0xF7FF, 0xFFF4 /* bl .-20 */}, 2);
  CHECK_EQ(s.cpu.pc(), CODE - 20); CHECK_EQ(s.r(14), (CODE + 4) | 1);
  // Large offsets use the prefix's high bits: +0x40000 bytes.
  s.thumb({0xF040, 0xF800}, 2);  // bl .+0x40004 (prefix 0x040 << 12 = 0x40000)
  CHECK_EQ(s.cpu.pc(), CODE + 4 + 0x40000);
  // Prefix alone sets LR (PC+4 + offset<<12) and falls through.
  s.thumb({0xF001}, 1);
  CHECK_EQ(s.r(14), CODE + 4 + 0x1000); CHECK_EQ(s.cpu.pc(), CODE + 2);
  // BLX suffix: switch to ARM, target word aligned.
  s.thumb({0xF000, 0xE806 /* blx .+16 */}, 2);
  CHECK(!s.cpu.thumb()); CHECK_EQ(s.cpu.pc(), CODE + 16); CHECK_EQ(s.r(14), (CODE + 4) | 1);
}

TEST(thumb_swi_bkpt_undefined) {
  Sys s;
  s.put(0x08, {0xE1A00000 /* nop */});
  s.put(0x04, {0xE1A00000 /* nop */});
  s.put(0x0C, {0xE1A00000 /* nop */});
  s.thumb({0xDF05 /* svc #5 */}, 1);
  CHECK_EQ(s.cpu.pc(), 0x08); CHECK(!s.cpu.thumb()); CHECK_EQ(s.cpu.cpsr() & 0x1F, MODE_SVC);
  CHECK_EQ(s.r(14), CODE + 2); CHECK(s.cpu.spsr() & PSR_T);
  s.cpu.set_cpsr(MODE_SYS | PSR_I | PSR_F);
  s.thumb({0xBE03 /* bkpt #3 */}, 1);
  CHECK_EQ(s.cpu.pc(), 0x0C); CHECK_EQ(s.cpu.cpsr() & 0x1F, MODE_ABT); CHECK_EQ(s.r(14), CODE + 4);
  s.cpu.set_cpsr(MODE_SYS | PSR_I | PSR_F);
  s.thumb({0xDE00 /* udf: cond 0xE */}, 1);
  CHECK_EQ(s.cpu.pc(), 0x04); CHECK_EQ(s.cpu.cpsr() & 0x1F, MODE_UND); CHECK_EQ(s.r(14), CODE + 2);
  s.cpu.set_cpsr(MODE_SYS | PSR_I | PSR_F);
  s.thumb({0xB650 /* cpsie i (ARMv6): undefined here */}, 1);
  CHECK_EQ(s.cpu.pc(), 0x04);
}
