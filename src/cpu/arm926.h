#pragma once
#include <array>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "common/bits.h"
#include "common/types.h"
#include "mem/bus.h"

namespace taurus {

enum class Access : u8 { Read, Write, Fetch };

enum : u32 {
  MODE_USR = 0x10, MODE_FIQ = 0x11, MODE_IRQ = 0x12, MODE_SVC = 0x13,
  MODE_ABT = 0x17, MODE_UND = 0x1B, MODE_SYS = 0x1F
};
enum : u32 {
  PSR_N = 1u << 31, PSR_Z = 1u << 30, PSR_C = 1u << 29, PSR_V = 1u << 28, PSR_Q = 1u << 27,
  PSR_I = 1u << 7, PSR_F = 1u << 6, PSR_T = 1u << 5, PSR_MODE = 0x1F
};

enum class Exc : u8 { Reset, Undef, Swi, PrefetchAbort, DataAbort, Irq, Fiq };

// ARM926EJ-S interpreter: ARMv5TE ARM + Thumb-1, CP15 and the ARMv5 MMU (no caches/TCM modelled).
class Arm926 {
 public:
  explicit Arm926(Bus& bus);
  ~Arm926();

  void reset(bool high_vectors = false);
  // Executes up to max_instructions; returns the number executed. Stops early when the core is halted
  // in WFI with no interrupt line asserted, or after request_stop().
  int run(int max_instructions);
  void request_stop() { stop_req_ = true; }
  bool halted() const { return halted_; }
  void halt() { halted_ = true; }  // as WFI: the run loop stops until an interrupt is taken

  void set_irq(bool level) { irq_ = level; }
  void set_fiq(bool level) { fiq_ = level; }

  // Register access (current mode view). reg(15)/set_reg(15) = address of the next instruction.
  u32 reg(int n) const { return n == 15 ? pc_ : r_[n]; }
  void set_reg(int n, u32 v) { if (n == 15) set_pc(v); else r_[n] = v; }
  u32 pc() const { return pc_; }
  // Bit 0 set: Thumb state at addr & ~1. Bit 0 clear: ARM state at addr & ~3.
  void set_pc(u32 addr);
  u32 cpsr() const { return cpsr_; }
  void set_cpsr(u32 v);                 // full write incl. mode (bank switch) and T bit
  u32 spsr() const { return spsr_[bank_of(cpsr_ & 31)]; }
  void set_spsr(u32 v) { spsr_[bank_of(cpsr_ & 31)] = v; }
  u32 spsr_of(u32 mode) const { return spsr_[bank_of(mode)]; }
  void set_spsr_of(u32 mode, u32 v) { spsr_[bank_of(mode)] = v; }
  u32 banked_reg(u32 mode, int n) const;          // r0..r14 as seen from `mode`
  void set_banked_reg(u32 mode, int n, u32 v);
  bool thumb() const { return cpsr_ & PSR_T; }

  // Debug/tools: translate without side effects (no FSR/FAR, no TLB). `user` selects user privileges.
  bool translate(u32 va, u32& pa, Access a, bool user);

  // HLE hooks: called before the instruction at `addr` executes. Return true if the hook handled it
  // (state changed, execution continues at the new PC without running the original instruction).
  void add_exec_hook(u32 addr, std::function<bool(Arm926&)> fn);
  void remove_exec_hook(u32 addr);
  void clear_exec_hooks();

  u64 instr_count() const { return icount_; }
  // Last 64 executed PCs, oldest first.
  std::array<u32, 64> pc_history() const;
  // The last 64 instructions all executed at the same address (`b .`).
  bool stuck() const {
    for (u32 i = 1; i < 64; ++i) if (ring_[i] != ring_[0]) return false;
    return true;
  }

  Bus& bus() { return bus_; }

  // CP15 state for debuggers/tests.
  u32 c1() const { return c1_; }
  u32 ttbr() const { return ttbr_; }
  u32 dacr() const { return dacr_; }
  u32 dfsr() const { return dfsr_; }
  u32 ifsr() const { return ifsr_; }
  u32 far() const { return far_; }
  u32 fcse_pid() const { return fcse_; }
  u32 context_id() const { return context_id_; }
  u32 vector_base() const { return vec_base_; }
  bool mmu_enabled() const { return mmu_on_; }
  void flush_tlb();
  void flush_tlb_mva(u32 mva);     // drop the entries translating this modified virtual address
  void write_dacr(u32 v);          // drops only entries of domains whose access changed

  // JIT (x86-64 hosts, src/cpu/jit_x64.cpp). Off: pure interpreter. Both execute identically, instruction count included.
  static bool jit_available();
  void set_jit(bool on);
  bool jit_enabled() const { return jit_ != nullptr; }
  std::string jit_stats() const;

  // Direct CP15 access (as the MRC/MCR instruction would do, without the privilege check).
  u32 cp15_read(u32 opc1, u32 crn, u32 crm, u32 opc2);
  void cp15_write(u32 opc1, u32 crn, u32 crm, u32 opc2, u32 val);

 private:
  // Thrown to abandon the current instruction.
  struct DataAbortEx {};
  struct PrefetchAbortEx {};
  struct UndefinedEx {};

  struct TlbEntry {
    u32 tag = 0xFFFFFFFFu;   // (mva >> 12) | tlb_epoch_ (epoch in bits 31:20; an entry from an older epoch is stale)
    u32 pa_base = 0;         // physical address corresponding to the start of the 4 KB page
    u8* host_r = nullptr;    // host pointer to the start of the page (whole-page entries only)
    u8* host_w = nullptr;
    u8 perm = 0;             // 1 priv R, 2 priv W, 4 user R, 8 user W
    u8 smask = 0;            // 0: whole 4 KB page; 3: only the 1 KB subpage `sub`
    u8 sub = 0;
    u8 fsr_perm = 0;         // FSR value if the permission check fails (domain in bits 7:4)
    u8 size = 12;            // log2 of the size of the guest mapping this entry was filled from
  };
  struct Walk {
    bool ok = false;
    u32 fsr = 0;             // on translation/domain fault
    TlbEntry e;
  };
  static constexpr int kTlbSize = 256;

  static int bank_of(u32 mode);
  void switch_mode(u32 new_mode);
  void write_cpsr_raw(u32 v);
  bool cond_pass(u32 cond) const;

  // Execution
  void step();
  template <bool kOneBlock> void run_interp(u64 limit);
  void run_jit(u64 limit);
  void take_interrupt();
  void enter_exception(Exc e, u32 lr);
  void exec_arm(u32 insn);
  void exec_arm_nv(u32 insn);
  void arm_group0(u32 insn);
  void arm_misc(u32 insn);
  void arm_dp(u32 insn, u32 a, u32 b, bool shifter_c);
  void arm_dp_reg(u32 insn);
  void arm_dp_imm(u32 insn);
  void arm_mul(u32 insn);
  void arm_mul_long(u32 insn);
  void arm_dsp_mul(u32 insn);
  void arm_dsp_sat(u32 insn);
  void arm_swp(u32 insn);
  void arm_ldst_half(u32 insn);
  void arm_ldst(u32 insn);
  void arm_ldm_stm(u32 insn);
  void arm_branch(u32 insn);
  void arm_mrs(u32 insn);
  void arm_msr(u32 insn, u32 val);
  void arm_cp(u32 insn);
  void exec_thumb(u32 insn);
  void thumb_shift_addsub(u32 i);
  void thumb_imm8(u32 i);
  void thumb_alu_hi(u32 i);
  void thumb_ldst(u32 i);
  void thumb_misc(u32 i);
  void thumb_branch(u32 i);
  void ldm_stm(u32 list, u32 rn, bool pre, bool up, bool wb, bool load, bool s_bit);
  void thumb_push_pop(u32 i);

  void branch(u32 target) { npc_ = target; }
  void branch_ex(u32 target);  // ARMv5 interworking (bit 0 selects Thumb)
  void write_reg_pc_arm(u32 v) { npc_ = v & ~3u; }
  void restore_cpsr_from_spsr();
  void set_nz(u32 v) { cpsr_ = (cpsr_ & ~(PSR_N | PSR_Z)) | (v & PSR_N) | (v == 0 ? PSR_Z : 0); }
  void set_c(bool c) { cpsr_ = (cpsr_ & ~PSR_C) | (c ? PSR_C : 0); }
  bool carry() const { return cpsr_ & PSR_C; }
  u32 add_core(u32 a, u32 b, u32 cin, bool setf);
  u32 shift_by(u32 type, u32 amount, u32 v, bool& c);   // amount: effective 0..255
  u32 shift_imm_op(u32 type, u32 imm5, u32 v, bool& c); // ARM immediate shift encodings
  u32 user_reg(int n) const;
  void set_user_reg(int n, u32 v);
  static u32 sat_add(u32 a, u32 b, bool& q);

  // Memory
  u32 to_mva(u32 va) const { return (mmu_on_ && (va >> 25) == 0) ? (va | fcse_) : va; }
  TlbEntry* tlb_find(TlbEntry* tlb, u32 va, Access a, bool user);
  TlbEntry* tlb_miss(TlbEntry* tlb, u32 va, u32 mva, Access a, bool user);
  Walk walk(u32 mva);
  u8 ap_perm(u32 ap) const;
  [[noreturn]] void data_abort(u32 fsr, u32 mva);
  [[noreturn]] void prefetch_abort(u32 fsr);
  void check_align(u32 va, u32 mask);
  u8 rd8(u32 va, bool fu = false);
  u16 rd16(u32 va, bool fu = false);
  u32 rd32(u32 va, bool fu = false);   // ignores low bits (caller rotates)
  u32 ldr32(u32 va, bool fu = false);  // rotates unaligned
  void wr8(u32 va, u8 v, bool fu = false);
  void wr16(u32 va, u16 v, bool fu = false);
  void wr32(u32 va, u32 v, bool fu = false);
  u32 fetch32(u32 va);
  u32 fetch16(u32 va);
  void fetch_refill(u32 va);
  u32 fetch_skewed(u32 va, bool thumb);

  // CP15
  void cp15_c1_changed();
  u32 c9_key(u32 opc1, u32 crm, u32 opc2) const { return (opc1 << 8) | (crm << 4) | opc2; }

  Bus& bus_;
  // Registers
  u32 r_[16] = {};
  u32 cpsr_ = PSR_I | PSR_F | MODE_SVC;
  u32 spsr_[6] = {};
  u32 sp_bank_[6] = {}, lr_bank_[6] = {};
  u32 fiq_r8_12_[5] = {}, usr_r8_12_[5] = {};
  u32 pc_ = 0, npc_ = 0;
  bool user_ = false;  // current mode is User

  bool irq_ = false, fiq_ = false, halted_ = false, stop_req_ = false;
  u64 icount_ = 0;
  u32 ring_[64] = {};

  // Hooks
  std::unordered_map<u32, std::function<bool(Arm926&)>> hooks_;
  std::vector<u8> hook_bloom_;  // 16K entries indexed by (addr >> 1) & 0x3FFF
  bool has_hooks_ = false;

  // CP15
  u32 c1_ = 0x00050078, ttbr_ = 0, dacr_ = 0, dfsr_ = 0, ifsr_ = 0, far_ = 0, fcse_ = 0, context_id_ = 0;
  u32 aux_ctrl_ = 0, cp_access_ = 0;
  std::unordered_map<u32, u32> c9_, c10_;
  bool mmu_on_ = false, align_chk_ = false;
  // Pipeline model for MMU enable/disable: the two instructions after the CP15 control register write were
  // already fetched under the old translation state.
  int pipe_skew_ = 0;
  bool skew_mmu_ = false;
  u32 vec_base_ = 0;
  u32 bus_gen_ = 0;

  TlbEntry itlb_[kTlbSize], dtlb_[kTlbSize];
  u32 tlb_epoch_ = 0;      // current TLB epoch << 20; flush_tlb() just bumps it (O(1)); a real clear every 4095 flushes
  u32 tlb_epoch_n_ = 0;
  // Cached current fetch page
  u32 fetch_vpn_ = 0xFFFFFFFFu;
  const u8* fetch_host_ = nullptr;
  bool fetch_user_ = false;

  // JIT. The generated code addresses these members relative to `this`.
  friend class Jit;
  struct JitTlb { u32 tag = 0xFFFFFFFFu, pad = 0; u64 add = 0; };   // tag: VA page address; host = va + add
  struct JitJump { u32 key = 2, pad = 0; const u8* code = nullptr; };  // key: VA | Thumb bit (2 = never a valid key)
  static constexpr u32 kJumpSize = 16384;
  void jit_tlb_fill(u32 idx, u32 va, u32 mva);   // mirrors dtlb_[idx]; keeps both in step
  void jit_tlb_drop(u32 idx) { for (int u = 0; u < 2; ++u) jit_rd_[u][idx].tag = jit_wr_[u][idx].tag = 0xFFFFFFFFu; }
  void jit_jumps_changed(u32 mva, bool all);     // translations changed: forget cached jump targets
  void jit_reset();                              // drop all generated code
  void jit_domains_changed(u32 dacr_diff);
  u32 jit_flags_ = 0, jit_pc_ = 0, jit_site_ = 0;
  s32 jit_left_ = 0;
  u64 jit_limit_ = 0;
  bool jit_exit_ = false;                        // generated code must return to the dispatcher after this instruction
  JitTlb jit_rd_[2][kTlbSize], jit_wr_[2][kTlbSize];   // [user][index]
  JitJump jit_jump_[2][kJumpSize];                     // [user][(va >> 1) & (kJumpSize - 1)]
  struct JitDeleter { void operator()(class Jit* j) const; };
  std::unique_ptr<class Jit, JitDeleter> jit_;
};

}  // namespace taurus
