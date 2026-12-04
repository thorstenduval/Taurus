// ARM state instruction execution (ARMv5TE).
#include "common/log.h"
#include "cpu/mem_inline.h"

namespace taurus {

// ---- shared arithmetic helpers ---------------------------------------------------------------

u32 Arm926::add_core(u32 a, u32 b, u32 cin, bool setf) {
  u64 r = static_cast<u64>(a) + b + cin;
  u32 res = static_cast<u32>(r);
  if (setf) {
    u32 f = (res & PSR_N) | (res == 0 ? PSR_Z : 0) | ((r >> 32) ? PSR_C : 0) |
            (((a ^ res) & (b ^ res)) & 0x80000000u ? PSR_V : 0);
    cpsr_ = (cpsr_ & 0x0FFFFFFFu) | f;
  }
  return res;
}

u32 Arm926::shift_by(u32 type, u32 amt, u32 v, bool& c) {
  if (amt == 0) return v;
  switch (type) {
    case 0:
      if (amt < 32) { c = (v >> (32 - amt)) & 1; return v << amt; }
      c = amt == 32 ? (v & 1) : false;
      return 0;
    case 1:
      if (amt < 32) { c = (v >> (amt - 1)) & 1; return v >> amt; }
      c = amt == 32 ? (v >> 31) : false;
      return 0;
    case 2:
      if (amt < 32) { c = (v >> (amt - 1)) & 1; return static_cast<u32>(static_cast<s32>(v) >> amt); }
      c = v >> 31;
      return static_cast<u32>(static_cast<s32>(v) >> 31);
    default:
      amt &= 31;
      if (amt == 0) { c = v >> 31; return v; }
      c = (v >> (amt - 1)) & 1;
      return rotr32(v, amt);
  }
}

u32 Arm926::shift_imm_op(u32 type, u32 imm5, u32 v, bool& c) {
  if (imm5 == 0) {
    switch (type) {
      case 0: return v;
      case 1: return shift_by(1, 32, v, c);
      case 2: return shift_by(2, 32, v, c);
      default: {
        bool old = c;
        c = v & 1;
        return (old ? 0x80000000u : 0) | (v >> 1);
      }
    }
  }
  return shift_by(type, imm5, v, c);
}

// ---- top level dispatch ----------------------------------------------------------------------

void Arm926::exec_arm(u32 insn) {
  u32 cond = insn >> 28;
  if (cond != 0xE) {
    if (cond == 0xF) { exec_arm_nv(insn); return; }
    if (!cond_pass(cond)) return;
  }
  switch ((insn >> 25) & 7) {
    case 0: arm_group0(insn); break;
    case 1: arm_dp_imm(insn); break;
    case 2: arm_ldst(insn); break;
    case 3:
      if (insn & 0x10) throw UndefinedEx{};  // media instructions: not in ARMv5
      arm_ldst(insn);
      break;
    case 4: arm_ldm_stm(insn); break;
    case 5: arm_branch(insn); break;
    case 6: throw UndefinedEx{};  // LDC/STC/MCRR/MRRC: no coprocessor implements them
    default:
      if (insn & (1u << 24)) enter_exception(Exc::Swi, npc_);
      else arm_cp(insn);
      break;
  }
}

void Arm926::exec_arm_nv(u32 insn) {
  if (((insn >> 25) & 7) == 5) {  // BLX immediate
    s32 off = sext(insn & 0xFFFFFF, 24) * 4 + ((insn >> 24) & 1) * 2;
    r_[14] = pc_ + 4;
    cpsr_ |= PSR_T;
    npc_ = (r_[15] + static_cast<u32>(off)) & ~1u;
    return;
  }
  if ((insn & 0xFD70F000u) == 0xF550F000u) return;  // PLD
  throw UndefinedEx{};
}

void Arm926::arm_group0(u32 insn) {
  if ((insn & 0x90) == 0x90) {
    if (((insn >> 5) & 3) == 0) {
      if ((insn & 0x0FC000F0) == 0x90) arm_mul(insn);
      else if ((insn & 0x0F8000F0) == 0x00800090) arm_mul_long(insn);
      else if ((insn & 0x0FB000F0) == 0x01000090) arm_swp(insn);
      else throw UndefinedEx{};
    } else {
      arm_ldst_half(insn);
    }
    return;
  }
  if ((insn & 0x01900000) == 0x01000000) { arm_misc(insn); return; }
  arm_dp_reg(insn);
}

// ---- data processing -------------------------------------------------------------------------

void Arm926::arm_dp(u32 insn, u32 a, u32 b, bool sc) {
  u32 opc = (insn >> 21) & 15, rd = (insn >> 12) & 15;
  bool s = insn & (1u << 20);
  bool cmp = opc >= 8 && opc <= 11;
  bool setf = cmp || (s && rd != 15);
  bool logical = false;
  u32 res = 0;
  switch (opc) {
    case 0: case 8: res = a & b; logical = true; break;
    case 1: case 9: res = a ^ b; logical = true; break;
    case 2: res = add_core(a, ~b, 1, setf); break;
    case 3: res = add_core(b, ~a, 1, setf); break;
    case 4: res = add_core(a, b, 0, setf); break;
    case 5: res = add_core(a, b, carry(), setf); break;
    case 6: res = add_core(a, ~b, carry(), setf); break;
    case 7: res = add_core(b, ~a, carry(), setf); break;
    case 10: res = add_core(a, ~b, 1, true); break;
    case 11: res = add_core(a, b, 0, true); break;
    case 12: res = a | b; logical = true; break;
    case 13: res = b; logical = true; break;
    case 14: res = a & ~b; logical = true; break;
    default: res = ~b; logical = true; break;
  }
  if (logical && setf) { set_nz(res); set_c(sc); }
  if (cmp) return;
  if (rd != 15) { r_[rd] = res; return; }
  if (s && (cpsr_ & 31) != MODE_USR && (cpsr_ & 31) != MODE_SYS) {
    restore_cpsr_from_spsr();
    npc_ = res & ((cpsr_ & PSR_T) ? ~1u : ~3u);
  } else {
    npc_ = res & ~3u;
  }
}

void Arm926::arm_dp_reg(u32 insn) {
  u32 rn = (insn >> 16) & 15, rm = insn & 15, type = (insn >> 5) & 3;
  bool c = carry();
  u32 a = r_[rn], b;
  if (insn & 0x10) {  // register-specified shift: PC reads as +12
    u32 amt = r_[(insn >> 8) & 15] & 0xFF;
    u32 vm = r_[rm] + (rm == 15 ? 4 : 0);
    if (rn == 15) a += 4;
    b = shift_by(type, amt, vm, c);
  } else {
    b = shift_imm_op(type, (insn >> 7) & 31, r_[rm], c);
  }
  arm_dp(insn, a, b, c);
}

void Arm926::arm_dp_imm(u32 insn) {
  u32 opc = (insn >> 21) & 15;
  if (opc >= 8 && opc <= 11 && !(insn & (1u << 20))) {
    if ((insn & 0x0FB0F000) == 0x0320F000) {  // MSR immediate
      arm_msr(insn, rotr32(insn & 0xFF, ((insn >> 8) & 15) * 2));
      return;
    }
    throw UndefinedEx{};
  }
  u32 rot = ((insn >> 8) & 15) * 2;
  u32 b = rotr32(insn & 0xFF, rot);
  bool c = rot ? (b >> 31) : carry();
  arm_dp(insn, r_[(insn >> 16) & 15], b, c);
}

// ---- status register access ------------------------------------------------------------------

void Arm926::arm_mrs(u32 insn) {
  u32 rd = (insn >> 12) & 15;
  u32 m = cpsr_ & 31;
  if (insn & (1u << 22)) r_[rd] = (m == MODE_USR || m == MODE_SYS) ? cpsr_ : spsr_[bank_of(m)];
  else r_[rd] = cpsr_;
}

void Arm926::arm_msr(u32 insn, u32 val) {
  u32 fields = (insn >> 16) & 15;
  u32 m = cpsr_ & 31;
  u32 mask = 0;
  if (fields & 8) mask |= 0xF8000000u;
  if ((fields & 1) && !user_) mask |= 0xDF;
  if (insn & (1u << 22)) {
    if (m == MODE_USR || m == MODE_SYS) return;
    if ((fields & 1)) mask |= PSR_T;
    int b = bank_of(m);
    spsr_[b] = (spsr_[b] & ~mask) | (val & mask);
    return;
  }
  u32 nv = (cpsr_ & ~mask) | (val & mask);
  u32 nm = nv & 31;
  bool valid = nm == MODE_USR || nm == MODE_FIQ || nm == MODE_IRQ || nm == MODE_SVC || nm == MODE_ABT ||
               nm == MODE_UND || nm == MODE_SYS;
  if (!valid) nv = (nv & ~31u) | m;
  set_cpsr(nv);
}

// ---- misc group (bit 24 set, bit 23/20 clear) ------------------------------------------------

void Arm926::arm_misc(u32 insn) {
  u32 rm = insn & 15, rd = (insn >> 12) & 15;
  switch ((insn >> 4) & 15) {
    case 0:
      if ((insn & 0x0FBF0FFF) == 0x010F0000) arm_mrs(insn);
      else if ((insn & 0x0FB0FFF0) == 0x0120F000) arm_msr(insn, r_[rm]);
      else throw UndefinedEx{};
      break;
    case 1:
      if ((insn & 0x0FFFFFF0) == 0x012FFF10) branch_ex(r_[rm]);                         // BX
      else if ((insn & 0x0FFF0FF0) == 0x016F0F10) r_[rd] = clz32(r_[rm]);               // CLZ
      else throw UndefinedEx{};
      break;
    case 2:
      if ((insn & 0x0FFFFFF0) == 0x012FFF20) branch_ex(r_[rm]);                         // BXJ = BX
      else throw UndefinedEx{};
      break;
    case 3:
      if ((insn & 0x0FFFFFF0) == 0x012FFF30) {                                          // BLX register
        u32 t = r_[rm];
        r_[14] = pc_ + 4;
        branch_ex(t);
      } else {
        throw UndefinedEx{};
      }
      break;
    case 5:
      if ((insn & 0x0F900FF0) == 0x01000050) arm_dsp_sat(insn);
      else throw UndefinedEx{};
      break;
    case 7:
      if ((insn & 0x0FF000F0) == 0x01200070) throw PrefetchAbortEx{};                   // BKPT
      throw UndefinedEx{};
    case 8: case 10: case 12: case 14: arm_dsp_mul(insn); break;
    default: throw UndefinedEx{};
  }
}

void Arm926::arm_dsp_sat(u32 insn) {
  u32 rn = (insn >> 16) & 15, rd = (insn >> 12) & 15, rm = insn & 15;
  bool q = false;
  auto sat = [&](s64 v) -> u32 {
    if (v > INT32_MAX) { q = true; return 0x7FFFFFFFu; }
    if (v < INT32_MIN) { q = true; return 0x80000000u; }
    return static_cast<u32>(v);
  };
  s64 m = static_cast<s32>(r_[rm]), n = static_cast<s32>(r_[rn]);
  u32 res = 0;
  switch ((insn >> 21) & 3) {
    case 0: res = sat(m + n); break;
    case 1: res = sat(m - n); break;
    case 2: res = sat(m + static_cast<s64>(static_cast<s32>(sat(2 * n)))); break;
    default: res = sat(m - static_cast<s64>(static_cast<s32>(sat(2 * n)))); break;
  }
  r_[rd] = res;
  if (q) cpsr_ |= PSR_Q;
}

void Arm926::arm_dsp_mul(u32 insn) {
  if ((insn & 0x0F900090) != 0x01000080) throw UndefinedEx{};
  u32 rd = (insn >> 16) & 15, rn = (insn >> 12) & 15, rs = (insn >> 8) & 15, rm = insn & 15;
  bool x = insn & 0x20, y = insn & 0x40;
  auto half = [](u32 v, bool top) -> s64 { return static_cast<s16>(top ? v >> 16 : v & 0xFFFF); };
  switch ((insn >> 21) & 3) {
    case 0: {  // SMLAxy
      s64 sum = half(r_[rm], x) * half(r_[rs], y) + static_cast<s32>(r_[rn]);
      r_[rd] = static_cast<u32>(sum);
      if (sum != static_cast<s32>(sum)) cpsr_ |= PSR_Q;
      break;
    }
    case 1: {  // SMLAWy / SMULWy
      s64 p = (static_cast<s64>(static_cast<s32>(r_[rm])) * half(r_[rs], y)) >> 16;
      if (x) {
        r_[rd] = static_cast<u32>(p);
      } else {
        s64 sum = p + static_cast<s32>(r_[rn]);
        r_[rd] = static_cast<u32>(sum);
        if (sum != static_cast<s32>(sum)) cpsr_ |= PSR_Q;
      }
      break;
    }
    case 2: {  // SMLALxy: rd = RdHi, rn = RdLo
      s64 p = half(r_[rm], x) * half(r_[rs], y);
      u64 acc = (static_cast<u64>(r_[rd]) << 32) | r_[rn];
      acc += static_cast<u64>(p);
      r_[rn] = static_cast<u32>(acc);
      r_[rd] = static_cast<u32>(acc >> 32);
      break;
    }
    default:  // SMULxy
      r_[rd] = static_cast<u32>(half(r_[rm], x) * half(r_[rs], y));
      break;
  }
}

// ---- multiplies, swap ------------------------------------------------------------------------

void Arm926::arm_mul(u32 insn) {
  u32 rd = (insn >> 16) & 15, rn = (insn >> 12) & 15, rs = (insn >> 8) & 15, rm = insn & 15;
  u32 res = r_[rm] * r_[rs];
  if (insn & (1u << 21)) res += r_[rn];
  r_[rd] = res;
  if (insn & (1u << 20)) set_nz(res);
}

void Arm926::arm_mul_long(u32 insn) {
  u32 hi = (insn >> 16) & 15, lo = (insn >> 12) & 15, rs = (insn >> 8) & 15, rm = insn & 15;
  u64 p = (insn & (1u << 22)) ? static_cast<u64>(static_cast<s64>(static_cast<s32>(r_[rm])) * static_cast<s32>(r_[rs]))
                              : static_cast<u64>(r_[rm]) * r_[rs];
  if (insn & (1u << 21)) p += (static_cast<u64>(r_[hi]) << 32) | r_[lo];
  r_[lo] = static_cast<u32>(p);
  r_[hi] = static_cast<u32>(p >> 32);
  if (insn & (1u << 20)) cpsr_ = (cpsr_ & ~(PSR_N | PSR_Z)) | ((p >> 63) ? PSR_N : 0) | (p == 0 ? PSR_Z : 0);
}

void Arm926::arm_swp(u32 insn) {
  u32 rn = (insn >> 16) & 15, rd = (insn >> 12) & 15, rm = insn & 15;
  u32 addr = r_[rn], nv = r_[rm], t;
  if (insn & (1u << 22)) {
    t = rd8(addr);
    wr8(addr, static_cast<u8>(nv));
  } else {
    t = ldr32(addr);
    wr32(addr, nv);
  }
  r_[rd] = t;
}

// ---- loads and stores ------------------------------------------------------------------------

void Arm926::arm_ldst_half(u32 insn) {
  bool P = insn & (1u << 24), U = insn & (1u << 23), I = insn & (1u << 22), W = insn & (1u << 21),
       L = insn & (1u << 20);
  u32 sh = (insn >> 5) & 3, rn = (insn >> 16) & 15, rd = (insn >> 12) & 15;
  u32 off = I ? (((insn >> 4) & 0xF0) | (insn & 0xF)) : r_[insn & 15];
  u32 base = r_[rn];
  u32 offaddr = U ? base + off : base - off;
  u32 addr = P ? offaddr : base;
  bool wb = !P || W;
  if (L) {
    u32 v;
    if (sh == 1) v = rd16(addr);
    else if (sh == 2) v = static_cast<u32>(static_cast<s32>(static_cast<s8>(rd8(addr))));
    else v = static_cast<u32>(static_cast<s32>(static_cast<s16>(rd16(addr))));
    if (wb) r_[rn] = offaddr;
    if (rd == 15) npc_ = v & ~3u;
    else r_[rd] = v;
    return;
  }
  if (sh == 1) {
    wr16(addr, static_cast<u16>(r_[rd]));
    if (wb) r_[rn] = offaddr;
    return;
  }
  if ((rd & 1) || rd == 14) throw UndefinedEx{};  // LDRD/STRD need an even register pair below r14
  if (sh == 2) {
    u32 v0 = rd32(addr), v1 = rd32(addr + 4);
    if (wb) r_[rn] = offaddr;
    r_[rd] = v0;
    r_[rd + 1] = v1;
  } else {
    wr32(addr, r_[rd]);
    wr32(addr + 4, r_[rd + 1]);
    if (wb) r_[rn] = offaddr;
  }
}

void Arm926::arm_ldst(u32 insn) {
  bool I = insn & (1u << 25), P = insn & (1u << 24), U = insn & (1u << 23), B = insn & (1u << 22),
       W = insn & (1u << 21), L = insn & (1u << 20);
  u32 rn = (insn >> 16) & 15, rd = (insn >> 12) & 15;
  u32 off;
  if (!I) {
    off = insn & 0xFFF;
  } else {
    bool c = false;
    off = shift_imm_op((insn >> 5) & 3, (insn >> 7) & 31, r_[insn & 15], c);
  }
  u32 base = r_[rn];
  u32 offaddr = U ? base + off : base - off;
  u32 addr = P ? offaddr : base;
  bool wb = !P || W;
  bool user = !P && W;  // LDRT / STRT
  if (L) {
    u32 v = B ? rd8(addr, user) : ldr32(addr, user);
    if (wb) r_[rn] = offaddr;
    if (rd == 15) branch_ex(v);  // B (LDRB to pc) is unpredictable; harmless
    else r_[rd] = v;
  } else {
    u32 v = r_[rd];
    if (B) wr8(addr, static_cast<u8>(v), user);
    else wr32(addr, v, user);
    if (wb) r_[rn] = offaddr;
  }
}

void Arm926::ldm_stm(u32 list, u32 rn, bool pre, bool up, bool wb, bool load, bool sbit) {
  u32 n = 0;
  for (u32 l = list; l; l &= l - 1) ++n;
  if (n == 0) return;
  u32 base = r_[rn], total = n * 4;
  u32 start = up ? (pre ? base + 4 : base) : (pre ? base - total : base - total + 4);
  u32 newbase = up ? base + total : base - total;
  bool pc_in = list & 0x8000;
  bool user_bank = sbit && !(load && pc_in) && !user_;
  u32 addr = start;
  if (load) {
    u32 vals[16];
    for (u32 i = 0; i < 16; ++i)
      if (list & (1u << i)) { vals[i] = rd32(addr); addr += 4; }
    if (wb) r_[rn] = newbase;
    for (u32 i = 0; i < 15; ++i)
      if (list & (1u << i)) {
        if (user_bank) set_user_reg(static_cast<int>(i), vals[i]);
        else r_[i] = vals[i];
      }
    if (pc_in) {
      if (sbit && !user_) {
        restore_cpsr_from_spsr();
        npc_ = vals[15] & ((cpsr_ & PSR_T) ? ~1u : ~3u);
      } else {
        branch_ex(vals[15]);
      }
    }
  } else {
    u32 lowest = ctz32(list);
    for (u32 i = 0; i < 16; ++i)
      if (list & (1u << i)) {
        u32 v = user_bank ? user_reg(static_cast<int>(i)) : r_[i];
        if (i == rn && wb && i != lowest) v = newbase;
        wr32(addr, v);
        addr += 4;
      }
    if (wb) r_[rn] = newbase;
  }
}

void Arm926::arm_ldm_stm(u32 insn) {
  ldm_stm(insn & 0xFFFF, (insn >> 16) & 15, insn & (1u << 24), insn & (1u << 23), insn & (1u << 21),
          insn & (1u << 20), insn & (1u << 22));
}

// ---- branches and coprocessor ----------------------------------------------------------------

void Arm926::arm_branch(u32 insn) {
  if (insn & (1u << 24)) r_[14] = pc_ + 4;
  npc_ = r_[15] + static_cast<u32>(sext(insn & 0xFFFFFF, 24) * 4);
}

void Arm926::arm_cp(u32 insn) {
  if (((insn >> 8) & 15) == 14 && !user_ && (insn & 0x10) && ((insn >> 21) & 7) == 7) {
    // CP14 opcode 1 = 7 (debug/trace unit): the kernel probes it (MRC p14,7,r0,c0,c0,0 at 0xF0711820 = chip id for the trace code).
    // Read as zero, writes ignored.
    u32 rd14 = (insn >> 12) & 15;
    if ((insn & (1u << 20)) && rd14 != 15) r_[rd14] = 0;
    return;
  }
  if (((insn >> 8) & 15) != 15 || user_ || !(insn & 0x10)) throw UndefinedEx{};
  u32 opc1 = (insn >> 21) & 7, crn = (insn >> 16) & 15, rd = (insn >> 12) & 15, opc2 = (insn >> 5) & 7,
      crm = insn & 15;
  if (insn & (1u << 20)) {
    u32 v = cp15_read(opc1, crn, crm, opc2);
    if (rd == 15) cpsr_ = (cpsr_ & 0x0FFFFFFFu) | (v & 0xF0000000u);
    else r_[rd] = v;
  } else {
    bool was_on = mmu_on_;
    cp15_write(opc1, crn, crm, opc2, r_[rd]);
    if (mmu_on_ != was_on) {  // the next two instructions are already in the pipeline (old translation state)
      pipe_skew_ = 2;
      skew_mmu_ = was_on;
    }
  }
}

}  // namespace taurus
