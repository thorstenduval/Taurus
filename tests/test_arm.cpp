// ARM-state instruction tests. Each word is generated from the assembly in the trailing comment
// (tools/asm.py, clang as assembler); expected values are computed independently.
#include "harness.h"

TEST(arm_dp_logic_arith) {
  Sys s;
  s.cpu.set_reg(1, 0xF0F0F0F0);
  s.cpu.set_reg(2, 0x0FF00FF0);
  s.arm({
      0xE0013002 /* and r3, r1, r2 */,
      0xE0214002 /* eor r4, r1, r2 */,
      0xE1815002 /* orr r5, r1, r2 */,
      0xE1C16002 /* bic r6, r1, r2 */,
      0xE1E07002 /* mvn r7, r2 */,
      0xE0418002 /* sub r8, r1, r2 */,
      0xE0619002 /* rsb r9, r1, r2 */,
      0xE081A002 /* add r10, r1, r2 */,
      0xE3A0BFFF /* mov r11, #0x3FC */,
      0xE1A0C001 /* mov r12, r1 */,
  });
  CHECK_EQ(s.r(3), 0x00F000F0U);
  CHECK_EQ(s.r(4), 0xFF00FF00U);
  CHECK_EQ(s.r(5), 0xFFF0FFF0U);
  CHECK_EQ(s.r(6), 0xF000F000U);
  CHECK_EQ(s.r(7), 0xF00FF00FU);
  CHECK_EQ(s.r(8), 0xE100E100U);
  CHECK_EQ(s.r(9), 0x1EFF1F00U);
  CHECK_EQ(s.r(10), 0x00E100E0U);
  CHECK_EQ(s.r(11), 0x3FC);
  CHECK_EQ(s.r(12), 0xF0F0F0F0);
}

TEST(arm_dp_carry_ops) {
  Sys s;
  s.cpu.set_reg(1, 10);
  s.cpu.set_reg(2, 3);
  s.set_flags(2);  // C=1
  s.arm({
      0xE0A13002 /* adc r3, r1, r2 */,   // 10+3+1
      0xE0C14002 /* sbc r4, r1, r2 */,   // 10-3-0
      0xE0E15002 /* rsc r5, r1, r2 */,   // 3-10-0
  });
  CHECK_EQ(s.r(3), 14);
  CHECK_EQ(s.r(4), 7);
  CHECK_EQ(s.r(5), 0xFFFFFFF9U);
  s.set_flags(0);  // C=0
  s.arm({
      0xE0A13002 /* adc r3, r1, r2 */,   // 10+3+0
      0xE0C14002 /* sbc r4, r1, r2 */,   // 10-3-1
      0xE0E15002 /* rsc r5, r1, r2 */,   // 3-10-1
  });
  CHECK_EQ(s.r(3), 13);
  CHECK_EQ(s.r(4), 6);
  CHECK_EQ(s.r(5), 0xFFFFFFF8U);
}

TEST(arm_dp_flags) {
  Sys s;
  s.cpu.set_reg(1, 0x7FFFFFFF);
  s.cpu.set_reg(2, 1);
  s.arm({0xE0913002 /* adds r3, r1, r2 */});  // signed overflow, negative
  CHECK_EQ(s.r(3), 0x80000000);
  CHECK(s.N()); CHECK(!s.Z()); CHECK(!s.C()); CHECK(s.V());
  s.cpu.set_reg(1, 0xFFFFFFFF);
  s.arm({0xE0913002 /* adds r3, r1, r2 */});  // unsigned carry, zero
  CHECK_EQ(s.r(3), 0);
  CHECK(!s.N()); CHECK(s.Z()); CHECK(s.C()); CHECK(!s.V());
  s.cpu.set_reg(1, 5);
  s.cpu.set_reg(2, 5);
  s.arm({0xE0513002 /* subs r3, r1, r2 */});  // equal: Z, C (no borrow)
  CHECK(!s.N()); CHECK(s.Z()); CHECK(s.C()); CHECK(!s.V());
  s.cpu.set_reg(1, 0x80000000);
  s.cpu.set_reg(2, 1);
  s.arm({0xE0513002 /* subs r3, r1, r2 */});  // overflow, no borrow
  CHECK_EQ(s.r(3), 0x7FFFFFFF);
  CHECK(!s.N()); CHECK(!s.Z()); CHECK(s.C()); CHECK(s.V());
  s.cpu.set_reg(1, 1);
  s.cpu.set_reg(2, 2);
  s.arm({0xE1510002 /* cmp r1, r2 */});  // borrow: C clear, N set
  CHECK(s.N()); CHECK(!s.Z()); CHECK(!s.C()); CHECK(!s.V());
  s.arm({0xE1710002 /* cmn r1, r2 */});
  CHECK(!s.N()); CHECK(!s.Z()); CHECK(!s.C());
  s.cpu.set_reg(1, 0xF);
  s.cpu.set_reg(2, 0xF0);
  s.arm({0xE1110002 /* tst r1, r2 */});
  CHECK(s.Z());
  s.arm({0xE1310001 /* teq r1, r1 */});
  CHECK(s.Z());
  s.arm({0xE2713000 /* rsbs r3, r1, #0 */});  // 0 - 0xF
  CHECK(s.N()); CHECK(!s.C());
  s.set_flags(0);
  s.cpu.set_reg(1, 0xFFFFFFFF);
  s.set_flags(2);
  s.arm({0xE2B13000 /* adcs r3, r1, #0 */});  // 0xFFFFFFFF + 0 + 1 -> 0, carry
  CHECK_EQ(s.r(3), 0);
  CHECK(s.Z()); CHECK(s.C());
}

TEST(arm_shifter_immediate) {
  Sys s;
  s.cpu.set_reg(1, 0x80000001);
  s.set_flags(0);
  s.arm({0xE1B02081 /* movs r2, r1, lsl #1 */});
  CHECK_EQ(s.r(2), 2); CHECK(s.C());
  s.arm({0xE1B020A1 /* movs r2, r1, lsr #1 */});
  CHECK_EQ(s.r(2), 0x40000000); CHECK(s.C());
  s.arm({0xE1B02021 /* movs r2, r1, lsr #32 */});  // LSR #0 encodes #32
  CHECK_EQ(s.r(2), 0); CHECK(s.C()); CHECK(s.Z());
  s.arm({0xE1B02041 /* movs r2, r1, asr #32 */});  // ASR #0 encodes #32
  CHECK_EQ(s.r(2), 0xFFFFFFFF); CHECK(s.C()); CHECK(s.N());
  s.arm({0xE1B02241 /* movs r2, r1, asr #4 */});
  CHECK_EQ(s.r(2), 0xF8000000); CHECK(!s.C());
  s.arm({0xE1B02261 /* movs r2, r1, ror #4 */});
  CHECK_EQ(s.r(2), 0x18000000); CHECK(!s.C());
  s.arm({0xE1B020E1 /* movs r2, r1, ror #1 */});
  CHECK_EQ(s.r(2), 0xC0000000); CHECK(s.C());
  s.set_flags(2);  // C=1
  s.arm({0xE1B02061 /* movs r2, r1, rrx */});
  CHECK_EQ(s.r(2), 0xC0000000); CHECK(s.C());
  s.set_flags(0);
  s.arm({0xE1B02061 /* movs r2, r1, rrx */});
  CHECK_EQ(s.r(2), 0x40000000); CHECK(s.C());
  s.set_flags(2);
  s.arm({0xE1B02001 /* movs r2, r1, lsl #0 */});  // carry unchanged
  CHECK_EQ(s.r(2), 0x80000001); CHECK(s.C());
  s.set_flags(0);
  s.arm({0xE1B02001 /* movs r2, r1, lsl #0 */});
  CHECK(!s.C());
}

TEST(arm_shifter_register) {
  Sys s;
  s.cpu.set_reg(1, 0x80000001);
  s.set_flags(0);
  s.cpu.set_reg(3, 0);
  s.arm({0xE1B02311 /* movs r2, r1, lsl r3 */});  // amount 0: value and carry unchanged
  CHECK_EQ(s.r(2), 0x80000001); CHECK(!s.C());
  s.cpu.set_reg(3, 32);
  s.arm({0xE1B02311 /* movs r2, r1, lsl r3 */});
  CHECK_EQ(s.r(2), 0); CHECK(s.C());
  s.cpu.set_reg(3, 33);
  s.arm({0xE1B02311 /* movs r2, r1, lsl r3 */});
  CHECK_EQ(s.r(2), 0); CHECK(!s.C());
  s.cpu.set_reg(3, 32);
  s.arm({0xE1B02331 /* movs r2, r1, lsr r3 */});
  CHECK_EQ(s.r(2), 0); CHECK(s.C());
  s.cpu.set_reg(3, 40);
  s.arm({0xE1B02351 /* movs r2, r1, asr r3 */});
  CHECK_EQ(s.r(2), 0xFFFFFFFF); CHECK(s.C());
  s.cpu.set_reg(3, 32);
  s.arm({0xE1B02371 /* movs r2, r1, ror r3 */});  // multiple of 32: value kept, carry = bit 31
  CHECK_EQ(s.r(2), 0x80000001); CHECK(s.C());
  s.cpu.set_reg(3, 0x104);  // only the low byte counts
  s.arm({0xE1A02371 /* mov r2, r1, ror r3 */});
  CHECK_EQ(s.r(2), 0x18000000);
  s.cpu.set_reg(3, 255);
  s.arm({0xE1B02311 /* movs r2, r1, lsl r3 */});
  CHECK_EQ(s.r(2), 0); CHECK(!s.C());
}

TEST(arm_immediate_carry) {
  Sys s;
  s.set_flags(0);
  s.arm({0xE3B00103 /* movs r0, #0xC0000000 */});  // rotated immediate: carry = bit 31
  CHECK_EQ(s.r(0), 0xC0000000); CHECK(s.C()); CHECK(s.N());
  s.set_flags(2);
  s.arm({0xE3B00080 /* movs r0, #0x80 */});  // no rotation: carry unchanged
  CHECK(s.C());
  s.set_flags(0);
  s.arm({0xE21004FF /* ands r0, r0, #0xFF000000 */});
  CHECK(s.Z());
}

TEST(arm_pc_reads) {
  Sys s;
  s.arm({0xE1A0000F /* mov r0, pc */});
  CHECK_EQ(s.r(0), CODE + 8);
  s.arm({0xE1A00000 /* nop */, 0xE28F0004 /* add r0, pc, #4 */});
  CHECK_EQ(s.r(0), CODE + 4 + 8 + 4);
  s.cpu.set_reg(1, 0);
  s.arm({0xE1A0011F /* mov r0, pc, lsl r1 */});  // register-specified shift: PC reads as +12
  CHECK_EQ(s.r(0), CODE + 12);
  s.arm({0xE582F000 /* str pc, [r2] */});
  s.cpu.set_reg(2, 0x8000);
  s.arm({0xE582F000 /* str pc, [r2] */});
  CHECK_EQ(s.bus.read32(0x8000), CODE + 8);
}

TEST(arm_dp_write_pc) {
  Sys s;
  s.cpu.set_reg(1, 0x2003);  // low bits ignored in ARM data processing (no interworking)
  s.arm({0xE1A0F001 /* mov pc, r1 */}, 1);
  CHECK_EQ(s.cpu.pc(), 0x2000);
  CHECK(!s.cpu.thumb());
  s.arm({0xE28FF008 /* add pc, pc, #8 */}, 1);  // branch over two words
  CHECK_EQ(s.cpu.pc(), CODE + 16);
}

TEST(arm_conditions) {
  for (u32 cond = 0; cond < 15; ++cond) {
    for (u32 f = 0; f < 16; ++f) {
      Sys s;
      s.set_flags(f);
      bool n = f & 8, z = f & 4, c = f & 2, v = f & 1, exp = false;
      switch (cond) {
        case 0: exp = z; break;
        case 1: exp = !z; break;
        case 2: exp = c; break;
        case 3: exp = !c; break;
        case 4: exp = n; break;
        case 5: exp = !n; break;
        case 6: exp = v; break;
        case 7: exp = !v; break;
        case 8: exp = c && !z; break;
        case 9: exp = !c || z; break;
        case 10: exp = n == v; break;
        case 11: exp = n != v; break;
        case 12: exp = !z && n == v; break;
        case 13: exp = z || n != v; break;
        default: exp = true; break;
      }
      s.arm({0x03A00001u | (cond << 28)});  // mov<cond> r0, #1
      CHECK_EQ(s.r(0), exp ? 1 : 0);
      CHECK_EQ(s.cpu.pc(), CODE + 4);
    }
  }
}

TEST(arm_mul) {
  Sys s;
  s.cpu.set_reg(1, 0xFFFFFFFF);
  s.cpu.set_reg(2, 3);
  s.cpu.set_reg(3, 100);
  s.arm({
      0xE0040291 /* mul r4, r1, r2 */,
      0xE0253291 /* mla r5, r1, r2, r3 */,
      0xE0160494 /* muls r6, r4, r4 */,
  });
  CHECK_EQ(s.r(4), 0xFFFFFFFD);
  CHECK_EQ(s.r(5), 97);
  CHECK_EQ(s.r(6), 9);
  CHECK(!s.N()); CHECK(!s.Z());
  s.cpu.set_reg(7, 0x10000);
  s.arm({0xE0180797 /* muls r8, r7, r7 */});
  CHECK_EQ(s.r(8), 0); CHECK(s.Z());
  s.set_flags(2);
  s.arm({0xE0180291 /* muls r8, r1, r2 */});  // N set, C unchanged
  CHECK(s.N()); CHECK(s.C());
}

TEST(arm_mul_long) {
  Sys s;
  s.cpu.set_reg(1, 0xFFFFFFFF);
  s.cpu.set_reg(2, 0xFFFFFFFE);
  s.arm({0xE0854291 /* umull r4, r5, r1, r2 */});
  CHECK_EQ(s.r(4), 0x00000002U);
  CHECK_EQ(s.r(5), 0xFFFFFFFDU);
  s.arm({0xE0C54291 /* smull r4, r5, r1, r2 */});  // (-1) * (-2) = 2
  CHECK_EQ(s.r(4), 2); CHECK_EQ(s.r(5), 0);
  s.cpu.set_reg(4, 0xFFFFFFFF);
  s.cpu.set_reg(5, 1);
  s.arm({0xE0A54291 /* umlal r4, r5, r1, r2 */});
  CHECK_EQ(s.r(4), 0x00000001U);
  CHECK_EQ(s.r(5), 0xFFFFFFFFU);
  s.cpu.set_reg(4, 5);
  s.cpu.set_reg(5, 0);
  s.arm({0xE0E54291 /* smlal r4, r5, r1, r2 */});  // 5 + 2
  CHECK_EQ(s.r(4), 7); CHECK_EQ(s.r(5), 0);
  s.cpu.set_reg(1, 0x80000000);
  s.cpu.set_reg(2, 2);
  s.arm({0xE0D54291 /* smulls r4, r5, r1, r2 */});  // -2^32
  CHECK_EQ(s.r(4), 0); CHECK_EQ(s.r(5), 0xFFFFFFFF);
  CHECK(s.N()); CHECK(!s.Z());
  s.cpu.set_reg(2, 0);
  s.arm({0xE0954291 /* umulls r4, r5, r1, r2 */});
  CHECK(s.Z()); CHECK(!s.N());
}

TEST(arm_dsp_multiplies) {
  Sys s;
  s.cpu.set_reg(1, 0x0003FFFE);  // top = 3, bottom = -2
  s.cpu.set_reg(2, 0x00050007);  // top = 5, bottom = 7
  s.cpu.set_reg(3, 1000);
  s.arm({
      0xE1640281 /* smulbb r4, r1, r2 */,  // -2*7
      0xE16502C1 /* smulbt r5, r1, r2 */,  // -2*5
      0xE16602A1 /* smultb r6, r1, r2 */,  // 3*7
      0xE16702E1 /* smultt r7, r1, r2 */,  // 3*5
      0xE1083281 /* smlabb r8, r1, r2, r3 */,
  });
  CHECK_EQ(s.r(4), 0xFFFFFFF2U);
  CHECK_EQ(s.r(5), 0xFFFFFFF6U);
  CHECK_EQ(s.r(6), 21);
  CHECK_EQ(s.r(7), 15);
  CHECK_EQ(s.r(8), 986);
  CHECK(!s.Q());
  s.cpu.set_reg(1, 0x80008000);  // -32768
  s.cpu.set_reg(2, 0x80008000);
  s.cpu.set_reg(3, 0x7FFFFFFF);
  s.arm({0xE1083281 /* smlabb r8, r1, r2, r3 */});  // 2^30 + 0x7FFFFFFF overflows
  CHECK_EQ(s.r(8), 0xBFFFFFFFU);
  CHECK(s.Q());
  s.cpu.set_cpsr(s.cpu.cpsr() & ~PSR_Q);
  s.cpu.set_reg(1, 0x00010000);  // 65536
  s.cpu.set_reg(2, 0x00030000);  // top half = 3
  s.cpu.set_reg(3, 7);
  s.arm({
      0xE12402A1 /* smulwb r4, r1, r2 */,   // 65536 * 0 >> 16
      0xE12502E1 /* smulwt r5, r1, r2 */,   // 65536 * 3 >> 16
      0xE12632C1 /* smlawt r6, r1, r2, r3 */,
  });
  CHECK_EQ(s.r(4), 0); CHECK_EQ(s.r(5), 3); CHECK_EQ(s.r(6), 10);
  s.cpu.set_reg(1, 0x00020003);
  s.cpu.set_reg(2, 0x00040005);
  s.cpu.set_reg(4, 0xFFFFFFFF);  // lo
  s.cpu.set_reg(5, 0);           // hi
  s.arm({0xE1454281 /* smlalbb r4, r5, r1, r2 */});  // 3*5 = 15 added to 0x00000000FFFFFFFF
  CHECK_EQ(s.r(4), 14); CHECK_EQ(s.r(5), 1);
  s.arm({0xE14542E1 /* smlaltt r4, r5, r1, r2 */});  // += 2*4
  CHECK_EQ(s.r(4), 22); CHECK_EQ(s.r(5), 1);
}

TEST(arm_dsp_saturating) {
  Sys s;
  s.cpu.set_reg(1, 0x7FFFFFFF);
  s.cpu.set_reg(2, 1);
  s.arm({0xE1023051 /* qadd r3, r1, r2 */});
  CHECK_EQ(s.r(3), 0x7FFFFFFF); CHECK(s.Q());
  s.cpu.set_cpsr(s.cpu.cpsr() & ~PSR_Q);
  s.cpu.set_reg(1, 0x80000000);
  s.arm({0xE1223051 /* qsub r3, r1, r2 */});  // r1 - r2
  CHECK_EQ(s.r(3), 0x80000000); CHECK(s.Q());
  s.cpu.set_cpsr(s.cpu.cpsr() & ~PSR_Q);
  s.cpu.set_reg(1, 10);
  s.cpu.set_reg(2, 4);
  s.arm({0xE1023051 /* qadd r3, r1, r2 */, 0xE1224051 /* qsub r4, r1, r2 */});
  CHECK_EQ(s.r(3), 14); CHECK_EQ(s.r(4), 6); CHECK(!s.Q());
  s.arm({0xE1423051 /* qdadd r3, r1, r2 */, 0xE1624051 /* qdsub r4, r1, r2 */});  // r1 +/- 2*r2
  CHECK_EQ(s.r(3), 18); CHECK_EQ(s.r(4), 2); CHECK(!s.Q());
  s.cpu.set_reg(2, 0x70000000);  // doubling saturates
  s.arm({0xE1423051 /* qdadd r3, r1, r2 */});
  CHECK_EQ(s.r(3), 0x7FFFFFFF); CHECK(s.Q());
  // Q is sticky: a later non-saturating op leaves it set.
  s.cpu.set_reg(2, 1);
  s.arm({0xE1023051 /* qadd r3, r1, r2 */});
  CHECK(s.Q());
}

TEST(arm_clz) {
  Sys s;
  s.cpu.set_reg(1, 0);
  s.cpu.set_reg(2, 1);
  s.cpu.set_reg(3, 0x80000000);
  s.cpu.set_reg(4, 0x00F00000);
  s.arm({0xE16F5F11 /* clz r5, r1 */, 0xE16F6F12 /* clz r6, r2 */, 0xE16F7F13 /* clz r7, r3 */, 0xE16F8F14 /* clz r8, r4 */});
  CHECK_EQ(s.r(5), 32); CHECK_EQ(s.r(6), 31); CHECK_EQ(s.r(7), 0); CHECK_EQ(s.r(8), 8);
}

TEST(arm_ldr_str_word_byte) {
  Sys s;
  s.cpu.set_reg(1, 0x8000);
  s.cpu.set_reg(2, 0x11223344);
  s.arm({
      0xE5812000 /* str r2, [r1] */,
      0xE5913000 /* ldr r3, [r1] */,
      0xE5D14000 /* ldrb r4, [r1] */,
      0xE5D15003 /* ldrb r5, [r1, #3] */,
      0xE5C12008 /* strb r2, [r1, #8] */,
      0xE5916008 /* ldr r6, [r1, #8] */,
  });
  CHECK_EQ(s.bus.read32(0x8000), 0x11223344);
  CHECK_EQ(s.r(3), 0x11223344); CHECK_EQ(s.r(4), 0x44); CHECK_EQ(s.r(5), 0x11);
  CHECK_EQ(s.r(6), 0x44);
}

TEST(arm_ldr_addressing_modes) {
  Sys s;
  for (u32 i = 0; i < 8; ++i) s.bus.write32(0x8000 + i * 4, 0x100 + i);
  s.cpu.set_reg(1, 0x8008);
  s.arm({0xE5B12004 /* ldr r2, [r1, #4]! */});      // pre-index with writeback
  CHECK_EQ(s.r(2), 0x103); CHECK_EQ(s.r(1), 0x800C);
  s.arm({0xE4112004 /* ldr r2, [r1], #-4 */});      // post-index
  CHECK_EQ(s.r(2), 0x103); CHECK_EQ(s.r(1), 0x8008);
  s.arm({0xE5112008 /* ldr r2, [r1, #-8] */});      // negative offset, no writeback
  CHECK_EQ(s.r(2), 0x100); CHECK_EQ(s.r(1), 0x8008);
  s.cpu.set_reg(3, 2);
  s.arm({0xE7912103 /* ldr r2, [r1, r3, lsl #2] */});  // scaled register offset
  CHECK_EQ(s.r(2), 0x104);
  s.arm({0xE7312103 /* ldr r2, [r1, -r3, lsl #2]! */});
  CHECK_EQ(s.r(2), 0x100); CHECK_EQ(s.r(1), 0x8000);
  s.cpu.set_reg(3, 8);
  s.arm({0xE69120A3 /* ldr r2, [r1], r3, lsr #1 */});  // post-indexed register offset
  CHECK_EQ(s.r(2), 0x100); CHECK_EQ(s.r(1), 0x8004);
  // Load with Rd == Rn and writeback: the loaded value wins.
  s.cpu.set_reg(1, 0x8000);
  s.arm({0xE5B11004 /* ldr r1, [r1, #4]! (unpredictable on some cores; defined here) */});
  CHECK_EQ(s.r(1), 0x101);
  // Store with writeback stores the old Rd.
  s.cpu.set_reg(1, 0x8000);
  s.cpu.set_reg(2, 0xAA);
  s.arm({0xE5A12010 /* str r2, [r1, #0x10]! */});
  CHECK_EQ(s.bus.read32(0x8010), 0xAA); CHECK_EQ(s.r(1), 0x8010);
}

TEST(arm_ldr_unaligned_rotate) {
  Sys s;
  s.bus.write32(0x8000, 0x44332211);
  s.cpu.set_reg(1, 0x8000);
  s.arm({0xE5912001 /* ldr r2, [r1, #1] */, 0xE5913002 /* ldr r3, [r1, #2] */, 0xE5914003 /* ldr r4, [r1, #3] */});
  CHECK_EQ(s.r(2), 0x11443322); CHECK_EQ(s.r(3), 0x22114433); CHECK_EQ(s.r(4), 0x33221144);
  // STR ignores the low address bits.
  s.cpu.set_reg(5, 0xCAFEBABE);
  s.arm({0xE5815006 /* str r5, [r1, #6] */});
  CHECK_EQ(s.bus.read32(0x8004), 0xCAFEBABE);
  // SWP of an unaligned address rotates the loaded word too.
  s.bus.write32(0x8010, 0x44332211);
  s.cpu.set_reg(6, 0x8011);
  s.cpu.set_reg(7, 0x55);
  s.arm({0xE1068097 /* swp r8, r7, [r6] */});
  CHECK_EQ(s.r(8), 0x11443322);
  CHECK_EQ(s.bus.read32(0x8010), 0x55);
}

TEST(arm_halfword_loads_stores) {
  Sys s;
  s.bus.write32(0x8000, 0x8081F2F3);
  s.cpu.set_reg(1, 0x8000);
  s.arm({
      0xE1D120B0 /* ldrh r2, [r1] */,
      0xE1D130B2 /* ldrh r3, [r1, #2] */,
      0xE1D140F0 /* ldrsh r4, [r1] */,
      0xE1D150D0 /* ldrsb r5, [r1] */,
      0xE1D160D3 /* ldrsb r6, [r1, #3] */,
      0xE1D170F2 /* ldrsh r7, [r1, #2] */,
  });
  CHECK_EQ(s.r(2), 0xF2F3); CHECK_EQ(s.r(3), 0x8081);
  CHECK_EQ(s.r(4), 0xFFFFF2F3); CHECK_EQ(s.r(5), 0xFFFFFFF3);
  CHECK_EQ(s.r(6), 0xFFFFFF80); CHECK_EQ(s.r(7), 0xFFFF8081);
  s.cpu.set_reg(8, 0xAABBCCDD);
  s.arm({0xE1C180B4 /* strh r8, [r1, #4] */, 0xE5919004 /* ldr r9, [r1, #4] */});
  CHECK_EQ(s.r(9), 0xCCDD);
  s.cpu.set_reg(10, 2);
  s.arm({0xE19120BA /* ldrh r2, [r1, r10] */, 0xE1F130B2 /* ldrh r3, [r1, #2]! */, 0xE0C180B4 /* strh r8, [r1], #4 */});
  CHECK_EQ(s.r(2), 0x8081); CHECK_EQ(s.r(1), 0x8006);
  CHECK_EQ(s.bus.read16(0x8002), 0xCCDD);
  s.cpu.set_reg(1, 0x8100);
  s.arm({0xE10180BA /* strh r8, [r1, -r10] */, 0xE15120D1 /* ldrsb r2, [r1, #-1] */});
  CHECK_EQ(s.bus.read16(0x80FE), 0xCCDD);
}

TEST(arm_ldrd_strd) {
  Sys s;
  s.bus.write32(0x8000, 0x11111111);
  s.bus.write32(0x8004, 0x22222222);
  s.cpu.set_reg(1, 0x8000);
  s.arm({0xE1C120D0 /* ldrd r2, r3, [r1] */});
  CHECK_EQ(s.r(2), 0x11111111); CHECK_EQ(s.r(3), 0x22222222);
  s.cpu.set_reg(4, 0xAAAA0001);
  s.cpu.set_reg(5, 0xBBBB0002);
  s.arm({0xE1E140F8 /* strd r4, r5, [r1, #8]! */});
  CHECK_EQ(s.bus.read32(0x8008), 0xAAAA0001); CHECK_EQ(s.bus.read32(0x800C), 0xBBBB0002);
  CHECK_EQ(s.r(1), 0x8008);
  s.arm({0xE04160D8 /* ldrd r6, r7, [r1], #-8 */});
  CHECK_EQ(s.r(6), 0xAAAA0001); CHECK_EQ(s.r(7), 0xBBBB0002); CHECK_EQ(s.r(1), 0x8000);
  // Odd Rd is undefined.
  s.put(0x04, {0xE1B0F00E /* movs pc, lr */});
  s.arm({0xE1C120D0u + 0x1000}, 1);  // ldrd with odd destination register (r3): undefined
  CHECK_EQ(s.cpu.pc(), 4);
}

TEST(arm_swp) {
  Sys s;
  s.bus.write32(0x8000, 0xAABBCCDD);
  s.cpu.set_reg(1, 0x8000);
  s.cpu.set_reg(2, 0x12345678);
  s.arm({0xE1013092 /* swp r3, r2, [r1] */});
  CHECK_EQ(s.r(3), 0xAABBCCDD); CHECK_EQ(s.bus.read32(0x8000), 0x12345678);
  s.arm({0xE1414092 /* swpb r4, r2, [r1] */});
  CHECK_EQ(s.r(4), 0x78); CHECK_EQ(s.bus.read32(0x8000), 0x12345678);
  s.cpu.set_reg(2, 0xFF);
  s.arm({0xE1414092 /* swpb r4, r2, [r1] */});
  CHECK_EQ(s.bus.read32(0x8000), 0x123456FF);
}

TEST(arm_ldm_stm_modes) {
  Sys s;
  for (int i = 0; i < 4; ++i) s.cpu.set_reg(i, 0x10 + i);
  s.cpu.set_reg(5, 0x8010);
  s.arm({0xE885000F /* stmia r5, {r0, r1, r2, r3} */});
  CHECK_EQ(s.bus.read32(0x8010), 0x10); CHECK_EQ(s.bus.read32(0x801C), 0x13); CHECK_EQ(s.r(5), 0x8010);
  s.arm({0xE9A50003 /* stmib r5!, {r0, r1} */});
  CHECK_EQ(s.bus.read32(0x8014), 0x10); CHECK_EQ(s.bus.read32(0x8018), 0x11); CHECK_EQ(s.r(5), 0x8018);
  s.cpu.set_reg(5, 0x8030);
  s.arm({0xE8250007 /* stmda r5!, {r0, r1, r2} */});  // writes 0x8028, 0x802C, 0x8030
  CHECK_EQ(s.bus.read32(0x8028), 0x10); CHECK_EQ(s.bus.read32(0x8030), 0x12); CHECK_EQ(s.r(5), 0x8024);
  s.cpu.set_reg(5, 0x8040);
  s.arm({0xE9250009 /* stmdb r5!, {r0, r3} */});  // writes 0x8038, 0x803C
  CHECK_EQ(s.bus.read32(0x8038), 0x10); CHECK_EQ(s.bus.read32(0x803C), 0x13); CHECK_EQ(s.r(5), 0x8038);
  // Loads, all four modes: memory 0x8038: 0x10, 0x8040...
  for (u32 i = 0; i < 8; ++i) s.bus.write32(0x9000 + i * 4, 0x200 + i);
  s.cpu.set_reg(6, 0x9000);
  s.arm({0xE8B6000E /* ldmia r6!, {r1, r2, r3} */});
  CHECK_EQ(s.r(1), 0x200); CHECK_EQ(s.r(3), 0x202); CHECK_EQ(s.r(6), 0x900C);
  s.arm({0xE9960006 /* ldmib r6, {r1, r2} */});
  CHECK_EQ(s.r(1), 0x204); CHECK_EQ(s.r(2), 0x205);
  s.arm({0xE8160006 /* ldmda r6, {r1, r2} */});  // 0x9008, 0x900C
  CHECK_EQ(s.r(1), 0x202); CHECK_EQ(s.r(2), 0x203);
  s.arm({0xE9360016 /* ldmdb r6!, {r1, r2, r4} */});  // 0x9000.. 0x9008
  CHECK_EQ(s.r(1), 0x200); CHECK_EQ(s.r(2), 0x201); CHECK_EQ(s.r(4), 0x202); CHECK_EQ(s.r(6), 0x9000);
  // Base in the list: LDM loaded value wins over writeback.
  s.cpu.set_reg(6, 0x9000);
  s.arm({0xE8B600C0 /* ldmia r6!, {r6, r7} */});
  CHECK_EQ(s.r(6), 0x200); CHECK_EQ(s.r(7), 0x201);
  // STM with base in list: first register -> old base, otherwise new base.
  s.cpu.set_reg(0, 0xA0);
  s.cpu.set_reg(6, 0x9100);
  s.arm({0xE8A600C0 /* stmia r6!, {r6, r7} */});
  CHECK_EQ(s.bus.read32(0x9100), 0x9100);
  s.cpu.set_reg(6, 0x9200);
  s.arm({0xE8A60041 /* stmia r6!, {r0, r6} */});
  CHECK_EQ(s.bus.read32(0x9204), 0x9208);
}

TEST(arm_ldm_pc_interworking) {
  Sys s;
  s.bus.write32(0x9000, 0x3001);  // Thumb target
  s.cpu.set_reg(6, 0x9000);
  s.arm({0xE8968000 /* ldmia r6, {pc} */}, 1);
  CHECK_EQ(s.cpu.pc(), 0x3000); CHECK(s.cpu.thumb());
  s.cpu.set_cpsr(MODE_SYS | PSR_I | PSR_F);
  s.bus.write32(0x9000, 0x1111);
  s.bus.write32(0x9004, 0x3000);
  s.arm({0xE8968001 /* ldmia r6, {r0, pc} */}, 1);
  CHECK_EQ(s.cpu.pc(), 0x3000); CHECK(!s.cpu.thumb());
  s.bus.write32(0x9004, 0x4001);
  s.arm({0xE596F004 /* ldr pc, [r6, #4] */}, 1);
  CHECK_EQ(s.cpu.pc(), 0x4000); CHECK(s.cpu.thumb());
}

TEST(arm_ldm_stm_user_bank_and_spsr) {
  Sys s;
  // In SVC mode, STM ^ stores the user-mode registers; LDM ^ loads them.
  s.cpu.set_banked_reg(MODE_USR, 13, 0x1313);
  s.cpu.set_banked_reg(MODE_USR, 14, 0x1414);
  s.cpu.set_cpsr(MODE_SVC | PSR_I | PSR_F);
  s.cpu.set_reg(13, 0x5555);
  s.cpu.set_reg(14, 0x6666);
  s.cpu.set_reg(0, 0x8000);
  s.arm({0xE8C06000 /* stmia r0, {sp, lr}^ */});
  CHECK_EQ(s.bus.read32(0x8000), 0x1313); CHECK_EQ(s.bus.read32(0x8004), 0x1414);
  s.bus.write32(0x8010, 0xAAAA); s.bus.write32(0x8014, 0xBBBB);
  s.cpu.set_reg(0, 0x8010);
  s.arm({0xE8D06000 /* ldmia r0, {sp, lr}^ */});
  CHECK_EQ(s.r(13), 0x5555);  // SVC bank untouched
  CHECK_EQ(s.cpu.banked_reg(MODE_USR, 13), 0xAAAA); CHECK_EQ(s.cpu.banked_reg(MODE_USR, 14), 0xBBBB);
  // LDM with PC and ^ restores CPSR from SPSR.
  s.cpu.set_spsr(MODE_SYS | PSR_Z | PSR_T);
  s.bus.write32(0x8020, 0x2001);
  s.cpu.set_reg(0, 0x8020);
  s.arm({0xE8D08000 /* ldmia r0, {pc}^ */}, 1);
  CHECK_EQ(s.cpu.cpsr() & 0x1F, MODE_SYS); CHECK(s.Z()); CHECK(s.cpu.thumb());
  CHECK_EQ(s.cpu.pc(), 0x2000);
}

TEST(arm_branches) {
  Sys s;
  s.arm({0xEA000002 /* b .+16 */}, 1);
  CHECK_EQ(s.cpu.pc(), CODE + 16);
  s.arm({0xEB000002 /* bl .+16 */}, 1);
  CHECK_EQ(s.cpu.pc(), CODE + 16); CHECK_EQ(s.r(14), CODE + 4);
  s.arm({0xEAFFFFFC /* b .-8 */}, 1);  // backwards
  CHECK_EQ(s.cpu.pc(), CODE - 8);
  s.set_flags(0);
  s.arm({0x0A000002 /* beq .+16 */, 0x1A000002 /* bne .+16 */}, 2);
  CHECK_EQ(s.cpu.pc(), CODE + 4 + 16);
  s.cpu.set_reg(1, 0x3001);
  s.arm({0xE12FFF11 /* bx r1 */}, 1);
  CHECK_EQ(s.cpu.pc(), 0x3000); CHECK(s.cpu.thumb());
  s.cpu.set_cpsr(MODE_SYS | PSR_I | PSR_F);
  s.cpu.set_reg(1, 0x3000);
  s.arm({0xE12FFF31 /* blx r1 */}, 1);
  CHECK_EQ(s.cpu.pc(), 0x3000); CHECK(!s.cpu.thumb()); CHECK_EQ(s.r(14), CODE + 4);
  s.cpu.set_reg(1, 0x3001);
  s.arm({0xE12FFF21 /* bxj r1 */}, 1);  // Jazelle not implemented: behaves as BX
  CHECK_EQ(s.cpu.pc(), 0x3000); CHECK(s.cpu.thumb());
  s.cpu.set_cpsr(MODE_SYS | PSR_I | PSR_F);
  s.arm({0xFA000002 /* blx .+16 */}, 1);  // BLX immediate switches to Thumb
  CHECK_EQ(s.cpu.pc(), CODE + 16); CHECK(s.cpu.thumb()); CHECK_EQ(s.r(14), CODE + 4);
  s.cpu.set_cpsr(MODE_SYS | PSR_I | PSR_F);
  s.arm({0xFB000002 /* blx .+18: H bit set adds 2 to the target */}, 1);
  CHECK_EQ(s.cpu.pc(), CODE + 18); CHECK(s.cpu.thumb());
  s.cpu.set_cpsr(MODE_SYS | PSR_I | PSR_F);
  s.cpu.set_reg(14, 0x7001);
  s.arm({0xE12FFF3E /* blx lr */}, 1);  // reads LR before overwriting it
  CHECK_EQ(s.cpu.pc(), 0x7000); CHECK_EQ(s.r(14), CODE + 4);
}

TEST(arm_status_registers) {
  Sys s;
  s.arm({0xE10F0000 /* mrs r0, cpsr */});
  CHECK_EQ(s.r(0), MODE_SYS | PSR_I | PSR_F);
  s.cpu.set_reg(1, 0xF8000000);
  s.arm({0xE128F001 /* msr cpsr_f, r1 */});
  CHECK(s.N() && s.Z() && s.C() && s.V() && s.Q());
  CHECK_EQ(s.cpu.cpsr() & 0x1F, MODE_SYS);
  s.arm({0xE328F205 /* msr cpsr_f, #0x50000000 */});  // Z and C only? 0x5 = Z|V
  CHECK(!s.N() && s.Z() && !s.C() && s.V() && !s.Q());
  // Control field: mode change switches register banks.
  s.cpu.set_reg(13, 0x7000);
  s.cpu.set_reg(1, MODE_SVC | PSR_I | PSR_F);
  s.arm({0xE121F001 /* msr cpsr_c, r1 */, 0xE3A0DC01 /* mov sp, #0x100 */});
  CHECK_EQ(s.cpu.cpsr() & 0x1F, MODE_SVC);
  CHECK_EQ(s.r(13), 0x100);
  CHECK_EQ(s.cpu.banked_reg(MODE_SYS, 13), 0x7000);
  s.cpu.set_reg(1, MODE_SYS | PSR_I | PSR_F);
  s.arm({0xE121F001 /* msr cpsr_c, r1 */});
  CHECK_EQ(s.r(13), 0x7000);
  // SPSR access in SVC mode.
  s.cpu.set_cpsr(MODE_SVC | PSR_I | PSR_F);
  s.cpu.set_reg(1, 0xA0000013);
  s.arm({0xE16FF001 /* msr spsr_cxsf, r1 */, 0xE14F2000 /* mrs r2, spsr */});
  CHECK_EQ(s.r(2), 0xA0000013);
  CHECK_EQ(s.cpu.spsr(), 0xA0000013);
  // User mode can only change the flags.
  s.cpu.set_cpsr(MODE_USR);
  s.cpu.set_reg(1, 0xF000001F);
  s.arm({0xE129F001 /* msr cpsr_fc, r1 */});
  CHECK_EQ(s.cpu.cpsr() & 0x1F, MODE_USR); CHECK(s.N());
}

TEST(arm_register_banking) {
  Sys s;
  s.cpu.set_cpsr(MODE_SYS | PSR_I | PSR_F);
  for (int i = 8; i < 15; ++i) s.cpu.set_reg(i, 0x100 + i);
  const u32 modes[] = {MODE_FIQ, MODE_IRQ, MODE_SVC, MODE_ABT, MODE_UND};
  for (u32 m : modes) {
    s.cpu.set_cpsr(m | PSR_I | PSR_F);
    if (m == MODE_FIQ) { for (int i = 8; i <= 12; ++i) CHECK_EQ(s.r(i), 0); }
    else { for (int i = 8; i <= 12; ++i) CHECK_EQ(s.r(i), 0x100 + i); }
    CHECK_EQ(s.r(13), 0); CHECK_EQ(s.r(14), 0);
    for (int i = (m == MODE_FIQ ? 8 : 13); i < 15; ++i) s.cpu.set_reg(i, m * 0x100 + i);
  }
  for (u32 m : modes) {
    s.cpu.set_cpsr(m | PSR_I | PSR_F);
    for (int i = 13; i < 15; ++i) CHECK_EQ(s.r(i), m * 0x100 + i);
    if (m == MODE_FIQ) { for (int i = 8; i <= 12; ++i) CHECK_EQ(s.r(i), m * 0x100 + i); }
    else { for (int i = 8; i <= 12; ++i) CHECK_EQ(s.r(i), 0x100 + i); }
  }
  s.cpu.set_cpsr(MODE_USR);
  CHECK_EQ(s.r(13), 0x10D); CHECK_EQ(s.r(14), 0x10E);
  // The accessors see banked registers from any mode.
  CHECK_EQ(s.cpu.banked_reg(MODE_FIQ, 9), MODE_FIQ * 0x100 + 9);
  CHECK_EQ(s.cpu.banked_reg(MODE_IRQ, 13), MODE_IRQ * 0x100 + 13);
  CHECK_EQ(s.cpu.banked_reg(MODE_SYS, 13), 0x10D);
}

TEST(arm_swi_undefined_bkpt) {
  Sys s;
  s.put(0x08, {0xEA00003E /* b .+0x100 */});
  s.put(0x04, {0xEA00007E /* b .+0x200 */});
  s.put(0x0C, {0xEA0000BE /* b .+0x300 */});
  s.cpu.set_cpsr(MODE_USR);
  s.arm({0xEF123456 /* swi #0x123456 */}, 1);
  CHECK_EQ(s.cpu.pc(), 0x08); CHECK_EQ(s.cpu.cpsr() & 0x1F, MODE_SVC);
  CHECK_EQ(s.r(14), CODE + 4); CHECK_EQ(s.cpu.spsr() & 0x1F, MODE_USR);
  CHECK(s.cpu.cpsr() & PSR_I); CHECK(!(s.cpu.cpsr() & PSR_F));
  s.cpu.set_cpsr(MODE_SYS | PSR_I | PSR_F);
  s.arm({0xE7F000F0u}, 1);  // permanently undefined encoding (udf)
  CHECK_EQ(s.cpu.pc(), 0x04); CHECK_EQ(s.cpu.cpsr() & 0x1F, MODE_UND);
  CHECK_EQ(s.r(14), CODE + 4);
  s.cpu.set_cpsr(MODE_SYS | PSR_I | PSR_F);
  s.arm({0xE1212374 /* bkpt #0x1234 */}, 1);
  CHECK_EQ(s.cpu.pc(), 0x0C); CHECK_EQ(s.cpu.cpsr() & 0x1F, MODE_ABT);
  CHECK_EQ(s.r(14), CODE + 4);
  // Conditional SWI that fails does not trap.
  s.cpu.set_cpsr(MODE_SYS | PSR_I | PSR_F);
  s.set_flags(0);
  s.arm({0x0F000001 /* swieq #1 */}, 1);
  CHECK_EQ(s.cpu.pc(), CODE + 4);
}

TEST(arm_coprocessor_undefined) {
  const u32 words[] = {
      0xEE121703 /* cdp p7, #1, c1, c2, c3, #0 */,
      0xEE110E10 /* mrc p14, #0, r0, c1, c0, #0 */,
      0xEE010A10 /* mcr p10, #0, r0, c1, c0, #0 */,
      0xED901500 /* ldc p5, c1, [r0] */,
      0xED801500 /* stc p5, c1, [r0] */,
      0xEC410F02 /* mcrr p15, #0, r0, r1, c2 */,
      0xEC510F02 /* mrrc p15, #0, r0, r1, c2 */,
      0xEE121F03 /* cdp p15, #1, c1, c2, c3, #0 */,
  };
  for (u32 w : words) {
    Sys s;
    s.put(0x04, {0xE1A00000 /* nop */});
    s.arm({w}, 1);
    CHECK_EQ(s.cpu.pc(), 0x04);
    CHECK_EQ(s.cpu.cpsr() & 0x1F, MODE_UND);
  }
}

TEST(arm_pld_and_nv_space) {
  Sys s;
  s.cpu.set_reg(1, 0x8000);
  s.arm({0xF5D1F000 /* pld [r1] */, 0xF5D1F020 /* pld [r1, #32] */, 0xF7D1F002 /* pld [r1, r2] */});
  CHECK_EQ(s.cpu.pc(), CODE + 12);
  CHECK_EQ(s.cpu.cpsr() & 0x1F, MODE_SYS);
  // Other NV-condition encodings are undefined.
  s.put(0x04, {0xE1A00000 /* nop */});
  s.arm({0xF3A00001u}, 1);  // mov r0, #1 with cond = NV
  CHECK_EQ(s.cpu.pc(), 0x04);
}

TEST(arm_s_bit_pc_restores_spsr) {
  Sys s;
  s.cpu.set_cpsr(MODE_IRQ | PSR_I);
  s.cpu.set_spsr(MODE_SYS | PSR_C | PSR_T);
  s.cpu.set_reg(14, 0x2005);
  s.arm({0xE25EF004 /* subs pc, lr, #4 */}, 1);
  CHECK_EQ(s.cpu.pc(), 0x2000 + 0);  // 0x2001 -> Thumb, halfword aligned
  CHECK(s.cpu.thumb()); CHECK_EQ(s.cpu.cpsr() & 0x1F, MODE_SYS); CHECK(s.C());
  s.cpu.set_cpsr(MODE_IRQ | PSR_I);
  s.cpu.set_spsr(MODE_SVC | PSR_Z);
  s.cpu.set_reg(14, 0x2004);
  s.arm({0xE1B0F00E /* movs pc, lr */}, 1);
  CHECK_EQ(s.cpu.pc(), 0x2004); CHECK_EQ(s.cpu.cpsr() & 0x1F, MODE_SVC); CHECK(s.Z());
}

TEST(arm_ldrt_strt_are_plain_in_priv_mode) {
  Sys s;
  s.cpu.set_reg(1, 0x8000);
  s.cpu.set_reg(2, 0x1234);
  s.arm({0xE4A12004 /* strt r2, [r1], #4 */, 0xE4612004 /* strbt r2, [r1], #-4 */, 0xE4B13004 /* ldrt r3, [r1], #4 */, 0xE4714004 /* ldrbt r4, [r1], #-4 */});
  CHECK_EQ(s.r(3), 0x1234); CHECK_EQ(s.r(1), 0x8000); CHECK_EQ(s.r(4), 0x34);
}
