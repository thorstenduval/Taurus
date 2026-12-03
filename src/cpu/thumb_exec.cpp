// Thumb-1 instruction execution.
#include "common/log.h"
#include "cpu/mem_inline.h"

namespace taurus {

void Arm926::exec_thumb(u32 insn) {
  switch (insn >> 11) {
    case 0: case 1: case 2: case 3: thumb_shift_addsub(insn); break;
    case 4: case 5: case 6: case 7: thumb_imm8(insn); break;
    case 8: thumb_alu_hi(insn); break;
    case 9: {  // LDR Rd, [PC, #imm8*4]
      u32 addr = ((pc_ + 4) & ~3u) + (insn & 0xFF) * 4;
      r_[(insn >> 8) & 7] = ldr32(addr);
      break;
    }
    case 10: case 11: case 12: case 13: case 14: case 15: case 16: case 17: case 18: case 19:
      thumb_ldst(insn);
      break;
    case 20: case 21: {  // ADD Rd, PC/SP, #imm8*4
      u32 base = (insn & 0x0800) ? r_[13] : ((pc_ + 4) & ~3u);
      r_[(insn >> 8) & 7] = base + (insn & 0xFF) * 4;
      break;
    }
    case 22: case 23: thumb_misc(insn); break;
    case 24: case 25: {  // LDMIA/STMIA Rn!, {list}
      ldm_stm(insn & 0xFF, (insn >> 8) & 7, false, true, true, insn & 0x0800, false);
      break;
    }
    default: thumb_branch(insn); break;
  }
}

void Arm926::thumb_shift_addsub(u32 i) {
  u32 rd = i & 7, rs = (i >> 3) & 7;
  if (((i >> 11) & 3) == 3) {  // ADD/SUB register or imm3
    u32 b = (i & 0x0400) ? ((i >> 6) & 7) : r_[(i >> 6) & 7];
    r_[rd] = (i & 0x0200) ? add_core(r_[rs], ~b, 1, true) : add_core(r_[rs], b, 0, true);
    return;
  }
  bool c = carry();
  u32 res = shift_imm_op((i >> 11) & 3, (i >> 6) & 31, r_[rs], c);
  r_[rd] = res;
  set_nz(res);
  set_c(c);
}

void Arm926::thumb_imm8(u32 i) {
  u32 rd = (i >> 8) & 7, imm = i & 0xFF;
  switch ((i >> 11) & 3) {
    case 0: r_[rd] = imm; set_nz(imm); break;
    case 1: add_core(r_[rd], ~imm, 1, true); break;
    case 2: r_[rd] = add_core(r_[rd], imm, 0, true); break;
    default: r_[rd] = add_core(r_[rd], ~imm, 1, true); break;
  }
}

void Arm926::thumb_alu_hi(u32 i) {
  if ((i & 0x0400) == 0) {  // 010000: ALU operations
    u32 op = (i >> 6) & 15, rd = i & 7, rs = (i >> 3) & 7;
    u32 a = r_[rd], b = r_[rs], res = 0;
    bool c = carry(), logical = true, wr = true;
    switch (op) {
      case 0: res = a & b; break;
      case 1: res = a ^ b; break;
      case 2: case 3: case 4: case 7:
        res = shift_by(op == 7 ? 3 : op - 2, b & 0xFF, a, c);
        break;
      case 5: res = add_core(a, b, carry(), true); logical = false; break;
      case 6: res = add_core(a, ~b, carry(), true); logical = false; break;
      case 8: res = a & b; wr = false; break;
      case 9: res = add_core(0, ~b, 1, true); logical = false; break;
      case 10: add_core(a, ~b, 1, true); logical = false; wr = false; break;
      case 11: add_core(a, b, 0, true); logical = false; wr = false; break;
      case 12: res = a | b; break;
      case 13: res = a * b; set_nz(res); logical = false; break;
      case 14: res = a & ~b; break;
      default: res = ~b; break;
    }
    if (logical) { set_nz(res); set_c(c); }
    if (wr) r_[rd] = res;
    return;
  }
  u32 op = (i >> 8) & 3;
  u32 rd = (i & 7) | ((i >> 4) & 8), rs = (i >> 3) & 15;
  u32 b = r_[rs];
  switch (op) {
    case 0:
      if (rd == 15) npc_ = (r_[15] + b) & ~1u;
      else r_[rd] = r_[rd] + b;
      break;
    case 1: add_core(r_[rd], ~b, 1, true); break;
    case 2:
      if (rd == 15) npc_ = b & ~1u;
      else r_[rd] = b;
      break;
    default:
      if (i & 0x80) {  // BLX Rm
        r_[14] = (pc_ + 2) | 1;
        branch_ex(b);
      } else {
        branch_ex(b);
      }
      break;
  }
}

void Arm926::thumb_ldst(u32 i) {
  u32 rd = i & 7, rn = (i >> 3) & 7;
  switch (i >> 12) {
    case 5: {  // register offset
      u32 addr = r_[rn] + r_[(i >> 6) & 7];
      switch ((i >> 9) & 7) {
        case 0: wr32(addr, r_[rd]); break;
        case 1: wr16(addr, static_cast<u16>(r_[rd])); break;
        case 2: wr8(addr, static_cast<u8>(r_[rd])); break;
        case 3: r_[rd] = static_cast<u32>(static_cast<s32>(static_cast<s8>(rd8(addr)))); break;
        case 4: r_[rd] = ldr32(addr); break;
        case 5: r_[rd] = rd16(addr); break;
        case 6: r_[rd] = rd8(addr); break;
        default: r_[rd] = static_cast<u32>(static_cast<s32>(static_cast<s16>(rd16(addr)))); break;
      }
      break;
    }
    case 6: case 7: {  // word/byte, imm5
      bool byte = i & 0x1000, load = i & 0x0800;
      u32 imm = (i >> 6) & 31;
      u32 addr = r_[rn] + (byte ? imm : imm * 4);
      if (load) r_[rd] = byte ? rd8(addr) : ldr32(addr);
      else if (byte) wr8(addr, static_cast<u8>(r_[rd]));
      else wr32(addr, r_[rd]);
      break;
    }
    case 8: {  // halfword, imm5*2
      u32 addr = r_[rn] + ((i >> 6) & 31) * 2;
      if (i & 0x0800) r_[rd] = rd16(addr);
      else wr16(addr, static_cast<u16>(r_[rd]));
      break;
    }
    default: {  // 9: SP-relative
      u32 rt = (i >> 8) & 7;
      u32 addr = r_[13] + (i & 0xFF) * 4;
      if (i & 0x0800) r_[rt] = ldr32(addr);
      else wr32(addr, r_[rt]);
      break;
    }
  }
}

void Arm926::thumb_misc(u32 i) {
  switch ((i >> 8) & 15) {
    case 0: {  // ADD/SUB SP, #imm7*4
      u32 off = (i & 0x7F) * 4;
      r_[13] = (i & 0x80) ? r_[13] - off : r_[13] + off;
      break;
    }
    case 4: case 5: ldm_stm((i & 0xFF) | ((i & 0x100) << 6), 13, true, false, true, false, false); break;   // PUSH
    case 12: case 13: ldm_stm((i & 0xFF) | ((i & 0x100) << 7), 13, false, true, true, true, false); break;  // POP
    case 14: throw PrefetchAbortEx{};  // BKPT
    default: throw UndefinedEx{};
  }
}

void Arm926::thumb_branch(u32 i) {
  switch (i >> 11) {
    case 26: case 27: {
      u32 cond = (i >> 8) & 15;
      if (cond == 15) { enter_exception(Exc::Swi, npc_); return; }
      if (cond == 14) throw UndefinedEx{};
      if (cond_pass(cond)) npc_ = r_[15] + static_cast<u32>(sext(i & 0xFF, 8) * 2);
      break;
    }
    case 28: npc_ = r_[15] + static_cast<u32>(sext(i & 0x7FF, 11) * 2); break;
    case 29:  // BLX suffix
      if (i & 1) throw UndefinedEx{};
      {
        u32 t = (r_[14] + (i & 0x7FF) * 2) & ~3u;
        r_[14] = (pc_ + 2) | 1;
        cpsr_ &= ~PSR_T;
        npc_ = t;
      }
      break;
    case 30: r_[14] = r_[15] + static_cast<u32>(sext(i & 0x7FF, 11) * 4096); break;  // BL prefix
    default: {  // 31: BL suffix
      u32 t = r_[14] + (i & 0x7FF) * 2;
      r_[14] = (pc_ + 2) | 1;
      npc_ = t;
      break;
    }
  }
}

}  // namespace taurus
