// Core state: registers, banking, exceptions, run loop, hooks.
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include "cpu/mem_inline.h"

#include <algorithm>

#include "common/log.h"

namespace taurus {

Arm926::Arm926(Bus& bus) : bus_(bus), hook_bloom_(1u << 14, 0) {
  bus_.set_pc_provider([this] { return pc_; });
  reset(false);
  const char* e = std::getenv("TAURUS_JIT");
  set_jit(!e || std::strcmp(e, "0") != 0);
}

Arm926::~Arm926() { set_jit(false); bus_.set_pc_provider(nullptr); }

int Arm926::bank_of(u32 mode) {
  switch (mode & 31) {
    case MODE_FIQ: return 1;
    case MODE_IRQ: return 2;
    case MODE_SVC: return 3;
    case MODE_ABT: return 4;
    case MODE_UND: return 5;
    default: return 0;  // usr, sys
  }
}

void Arm926::reset(bool high_vectors) {
  for (u32& r : r_) r = 0;
  for (u32& r : spsr_) r = 0;
  for (u32& r : sp_bank_) r = 0;
  for (u32& r : lr_bank_) r = 0;
  for (u32& r : fiq_r8_12_) r = 0;
  for (u32& r : usr_r8_12_) r = 0;
  cpsr_ = PSR_I | PSR_F | MODE_SVC;
  user_ = false;
  halted_ = false;
  stop_req_ = false;
  c1_ = 0x00050078 | (high_vectors ? (1u << 13) : 0);
  ttbr_ = dacr_ = dfsr_ = ifsr_ = far_ = fcse_ = context_id_ = aux_ctrl_ = cp_access_ = 0;
  c9_.clear();
  c10_.clear();
  cp15_c1_changed();
  pc_ = npc_ = vec_base_;
}

void Arm926::set_pc(u32 addr) {
  if (addr & 1) { cpsr_ |= PSR_T; pc_ = addr & ~1u; }
  else { cpsr_ &= ~PSR_T; pc_ = addr & ~3u; }
  npc_ = pc_;
}

void Arm926::switch_mode(u32 nm) {
  u32 om = cpsr_ & 31;
  int ob = bank_of(om), nb = bank_of(nm);
  if (ob == nb) return;
  sp_bank_[ob] = r_[13];
  lr_bank_[ob] = r_[14];
  if (om == MODE_FIQ) {
    for (int i = 0; i < 5; ++i) { fiq_r8_12_[i] = r_[8 + i]; r_[8 + i] = usr_r8_12_[i]; }
  }
  if (nm == MODE_FIQ) {
    for (int i = 0; i < 5; ++i) { usr_r8_12_[i] = r_[8 + i]; r_[8 + i] = fiq_r8_12_[i]; }
  }
  r_[13] = sp_bank_[nb];
  r_[14] = lr_bank_[nb];
}

void Arm926::set_cpsr(u32 v) {
  switch_mode(v & 31);
  cpsr_ = v;
  bool u = (v & 31) == MODE_USR;
  if (u != user_) { user_ = u; fetch_vpn_ = 0xFFFFFFFFu; }
}

u32 Arm926::banked_reg(u32 mode, int n) const {
  if (n < 8 || n == 15) return reg(n);
  u32 cur = cpsr_ & 31;
  if (n >= 13) {
    int b = bank_of(mode);
    if (b == bank_of(cur)) return r_[n];
    return n == 13 ? sp_bank_[b] : lr_bank_[b];
  }
  bool want_fiq = (mode & 31) == MODE_FIQ, cur_fiq = cur == MODE_FIQ;
  if (want_fiq == cur_fiq) return r_[n];
  return want_fiq ? fiq_r8_12_[n - 8] : usr_r8_12_[n - 8];
}

void Arm926::set_banked_reg(u32 mode, int n, u32 v) {
  if (n < 8 || n == 15) { set_reg(n, v); return; }
  u32 cur = cpsr_ & 31;
  if (n >= 13) {
    int b = bank_of(mode);
    if (b == bank_of(cur)) r_[n] = v;
    else (n == 13 ? sp_bank_[b] : lr_bank_[b]) = v;
    return;
  }
  bool want_fiq = (mode & 31) == MODE_FIQ, cur_fiq = cur == MODE_FIQ;
  if (want_fiq == cur_fiq) r_[n] = v;
  else (want_fiq ? fiq_r8_12_[n - 8] : usr_r8_12_[n - 8]) = v;
}

u32 Arm926::user_reg(int n) const { return banked_reg(MODE_USR, n); }
void Arm926::set_user_reg(int n, u32 v) { set_banked_reg(MODE_USR, n, v); }

void Arm926::restore_cpsr_from_spsr() {
  u32 s = spsr_[bank_of(cpsr_ & 31)];
  set_cpsr(s);
}

void Arm926::branch_ex(u32 target) {
  if (target & 1) { cpsr_ |= PSR_T; npc_ = target & ~1u; }
  else { cpsr_ &= ~PSR_T; npc_ = target & ~3u; }
}

static const std::array<u16, 16> kCondTable = [] {
    std::array<u16, 16> t{};
    for (u32 c = 0; c < 16; ++c)
      for (u32 f = 0; f < 16; ++f) {
        bool n = f & 8, z = f & 4, cy = f & 2, v = f & 1, r = false;
        switch (c >> 1) {
          case 0: r = z; break;
          case 1: r = cy; break;
          case 2: r = n; break;
          case 3: r = v; break;
          case 4: r = cy && !z; break;
          case 5: r = n == v; break;
          case 6: r = (n == v) && !z; break;
          default: r = true; break;
        }
        if ((c & 1) && c != 15) r = !r;
        if (c == 15) r = false;
        if (r) t[c] |= static_cast<u16>(1u << f);
      }
    return t;
}();

bool Arm926::cond_pass(u32 cond) const {
  return (kCondTable[cond] >> (cpsr_ >> 28)) & 1;
}

void Arm926::enter_exception(Exc e, u32 lr) {
  u32 mode = MODE_SVC, off = 0, extra = PSR_I;
  switch (e) {
    case Exc::Reset: mode = MODE_SVC; off = 0x00; extra = PSR_I | PSR_F; break;
    case Exc::Undef: mode = MODE_UND; off = 0x04; break;
    case Exc::Swi: mode = MODE_SVC; off = 0x08; break;
    case Exc::PrefetchAbort: mode = MODE_ABT; off = 0x0C; break;
    case Exc::DataAbort: mode = MODE_ABT; off = 0x10; break;
    case Exc::Irq: mode = MODE_IRQ; off = 0x18; break;
    case Exc::Fiq: mode = MODE_FIQ; off = 0x1C; extra = PSR_I | PSR_F; break;
  }
  static const bool abort_log = std::getenv("TAURUS_ABORTLOG") != nullptr;
  if (abort_log && (e == Exc::PrefetchAbort || e == Exc::DataAbort))
    std::printf("ABORT %s lr=%08x insn=%llu\n", e == Exc::PrefetchAbort ? "prefetch" : "data", lr,
                static_cast<unsigned long long>(icount_));
  u32 old = cpsr_;
  switch_mode(mode);
  spsr_[bank_of(mode)] = old;
  r_[14] = lr;
  cpsr_ = (old & ~(PSR_MODE | PSR_T)) | mode | extra;
  if (user_) { user_ = false; fetch_vpn_ = 0xFFFFFFFFu; }
  npc_ = vec_base_ + off;
  halted_ = false;
}

// Fetch of one of the two instructions that were already in the pipeline when the MMU was switched.
u32 Arm926::fetch_skewed(u32 va, bool thumb) {
  --pipe_skew_;
  bool cur = mmu_on_;
  mmu_on_ = skew_mmu_;
  u32 pa = va;
  bool ok = translate(va, pa, Access::Fetch, user_);
  mmu_on_ = cur;
  if (!ok) prefetch_abort(0x5);
  return thumb ? bus_.read16(pa) : bus_.read32(pa);
}

// Single-instruction step (used by tests/debug); the hot path is the inlined copy in run().
void Arm926::step() {
  const u32 pc = pc_;
  ring_[icount_ & 63] = pc;
  ++icount_;
  const bool th = cpsr_ & PSR_T;
  npc_ = pc + (th ? 2 : 4);
  try {
    if (th) {
      u32 insn = pipe_skew_ ? fetch_skewed(pc, true) : fetch16(pc);
      r_[15] = pc + 4;
      exec_thumb(insn);
    } else {
      u32 insn = pipe_skew_ ? fetch_skewed(pc, false) : fetch32(pc);
      r_[15] = pc + 8;
      exec_arm(insn);
    }
  } catch (const DataAbortEx&) {
    enter_exception(Exc::DataAbort, pc + 8);
  } catch (const PrefetchAbortEx&) {
    enter_exception(Exc::PrefetchAbort, pc + 4);
  } catch (const UndefinedEx&) {
    enter_exception(Exc::Undef, pc + (th ? 2 : 4));
  }
  pc_ = npc_;
}

#define TAURUS_UNLIKELY(x) __builtin_expect(!!(x), 0)

inline void Arm926::take_interrupt() {
  halted_ = false;
  if (fiq_ && !(cpsr_ & PSR_F)) {
    enter_exception(Exc::Fiq, pc_ + 4);
    pc_ = npc_;
  } else if (irq_ && !(cpsr_ & PSR_I)) {
    enter_exception(Exc::Irq, pc_ + 4);
    pc_ = npc_;
  }
}

// Hot loop. The try block encloses the whole inner loop (zero cost until something throws), so the per-instruction path has no
// exception bookkeeping and the instruction counter doubles as the loop counter and the PC-history index.
// kOneBlock: return after the first control transfer (the JIT dispatcher uses this to execute cold code).
template <bool kOneBlock>
void Arm926::run_interp(u64 limit) {
  bool th = false;
  while (icount_ < limit && !stop_req_) {
    try {
      while (icount_ < limit) {
        if (TAURUS_UNLIKELY(irq_ | fiq_)) take_interrupt();
        if (TAURUS_UNLIKELY(halted_ | stop_req_)) return;
        const u32 pc = pc_;
        if (TAURUS_UNLIKELY(has_hooks_) && hook_bloom_[(pc >> 1) & 0x3FFF]) {
          auto it = hooks_.find(pc);
          if (it != hooks_.end() && it->second(*this)) {
            ring_[icount_ & 63] = pc_;
            ++icount_;
            if (kOneBlock) return;
            continue;
          }
        }
        ring_[icount_ & 63] = pc;
        ++icount_;
        th = cpsr_ & PSR_T;
        const u32 next = pc + (th ? 2 : 4);
        npc_ = next;
        if (th) {
          u32 insn = TAURUS_UNLIKELY(pipe_skew_) ? fetch_skewed(pc, true) : fetch16(pc);
          r_[15] = pc + 4;
          exec_thumb(insn);
        } else {
          u32 insn = TAURUS_UNLIKELY(pipe_skew_) ? fetch_skewed(pc, false) : fetch32(pc);
          r_[15] = pc + 8;
          exec_arm(insn);
        }
        pc_ = npc_;
        if (kOneBlock && npc_ != next) return;
      }
    } catch (const DataAbortEx&) {
      enter_exception(Exc::DataAbort, pc_ + 8);
      pc_ = npc_;
    } catch (const PrefetchAbortEx&) {
      enter_exception(Exc::PrefetchAbort, pc_ + 4);
      pc_ = npc_;
    } catch (const UndefinedEx&) {
      enter_exception(Exc::Undef, pc_ + (th ? 2 : 4));
      pc_ = npc_;
    }
    if (kOneBlock) return;
  }
}

int Arm926::run(int max_instructions) {
  if (bus_.generation() != bus_gen_) {
    bus_gen_ = bus_.generation();
    if (jit_) jit_reset();
    flush_tlb();
  }
  const u64 start = icount_;
  const u64 limit = start + static_cast<u64>(max_instructions);
  if (jit_) run_jit(limit);
  else run_interp<false>(limit);
  stop_req_ = false;
  return static_cast<int>(icount_ - start);
}

void Arm926::add_exec_hook(u32 addr, std::function<bool(Arm926&)> fn) {
  addr &= ~1u;
  hooks_[addr] = std::move(fn);
  if (jit_) jit_reset();
  hook_bloom_[(addr >> 1) & 0x3FFF] = 1;
  has_hooks_ = true;
}

void Arm926::remove_exec_hook(u32 addr) {
  hooks_.erase(addr & ~1u);
  if (jit_) jit_reset();
  std::fill(hook_bloom_.begin(), hook_bloom_.end(), 0);
  for (auto& kv : hooks_) hook_bloom_[(kv.first >> 1) & 0x3FFF] = 1;
  has_hooks_ = !hooks_.empty();
}

void Arm926::clear_exec_hooks() {
  hooks_.clear();
  if (jit_) jit_reset();
  std::fill(hook_bloom_.begin(), hook_bloom_.end(), 0);
  has_hooks_ = false;
}

std::array<u32, 64> Arm926::pc_history() const {
  std::array<u32, 64> out{};
  for (u32 i = 0; i < 64; ++i) out[i] = ring_[(icount_ + i) & 63];
  return out;
}

}  // namespace taurus
