// CP15 system control coprocessor.
#include "common/log.h"
#include "cpu/arm926.h"

namespace taurus {

namespace {
constexpr u32 kMainId = 0x41069265;
constexpr u32 kCacheType = 0x1D152152;
constexpr u32 kC1Writable = 0xC000F38F;   // M A C W B S R I V RR L4 and the top two bits
constexpr u32 kC1Forced = 0x00050070;     // bits that always read as one
}  // namespace

void Arm926::cp15_c1_changed() {
  mmu_on_ = c1_ & 1;
  align_chk_ = c1_ & 2;
  vec_base_ = (c1_ & (1u << 13)) ? 0xFFFF0000u : 0;
  flush_tlb();
}

u32 Arm926::cp15_read(u32 opc1, u32 crn, u32 crm, u32 opc2) {
  switch (crn) {
    case 0:
      if (opc2 == 1) return kCacheType;
      if (opc2 == 2) return 0;  // TCM status: none
      return kMainId;
    case 1:
      if (opc2 == 1) return aux_ctrl_;
      if (opc2 == 2) return cp_access_;
      return c1_;
    case 2: return ttbr_;
    case 3: return dacr_;
    case 5: return opc2 == 1 ? ifsr_ : dfsr_;
    case 6: return far_;
    case 7:
      // Test-and-clean D cache: caches are always clean, report Z set.
      if ((crm == 10 || crm == 14) && opc2 == 3) return PSR_Z;
      return 0;
    case 9: { auto it = c9_.find(c9_key(opc1, crm, opc2)); return it == c9_.end() ? 0 : it->second; }
    case 10: { auto it = c10_.find(c9_key(opc1, crm, opc2)); return it == c10_.end() ? 0 : it->second; }
    case 13: return opc2 == 1 ? context_id_ : fcse_;
    case 15: return 0;
    default:
      TLOG(log::Cat::cpu, log::Level::Warn, "MRC p15 unknown c%u,c%u,%u,%u at pc=0x%08x", crn, crm, opc1, opc2, pc_);
      return 0;
  }
}

void Arm926::cp15_write(u32 opc1, u32 crn, u32 crm, u32 opc2, u32 val) {
  switch (crn) {
    case 0: break;  // read only
    case 1:
      if (opc2 == 1) aux_ctrl_ = val;
      else if (opc2 == 2) cp_access_ = val;
      else {
        c1_ = (val & kC1Writable) | kC1Forced;
        cp15_c1_changed();
      }
      break;
    case 2: ttbr_ = val; flush_tlb(); break;
    case 3: write_dacr(val); break;
    case 5: (opc2 == 1 ? ifsr_ : dfsr_) = val; break;
    case 6: far_ = val; break;
    case 7:
      if (crm == 0 && opc2 == 4) halted_ = true;  // wait for interrupt
      break;                                       // all other cache/write buffer ops: no-ops
    case 8:
      if (opc2 == 1) flush_tlb_mva(val);  // single entry (the ARM926 TLB is unified: c5/c6/c7 all drop it)
      else flush_tlb();
      break;
    case 9: c9_[c9_key(opc1, crm, opc2)] = val; break;
    case 10: c10_[c9_key(opc1, crm, opc2)] = val; break;
    case 13:
      if (opc2 == 1) context_id_ = val;
      else { fcse_ = val & 0xFE000000u; flush_tlb(); }
      break;
    case 15: break;
    default:
      TLOG(log::Cat::cpu, log::Level::Warn, "MCR p15 unknown c%u,c%u,%u,%u = 0x%x at pc=0x%08x", crn, crm, opc1, opc2, val, pc_);
      break;
  }
}

}  // namespace taurus
