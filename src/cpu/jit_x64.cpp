// x86-64 template JIT for the ARM926 core (System V ABI hosts: macOS, Linux). See docs/jit.md.
//
// Contract with the rest of the emulator: execution is indistinguishable from the interpreter. Blocks run only if the whole block
// fits in the remaining instruction budget, and instr_count() is exact whenever C++ code (MMIO, hooks, exceptions) can observe it.
#include "common/log.h"
#include "cpu/mem_inline.h"

#if defined(__x86_64__) && !defined(_WIN32)
#define TAURUS_JIT_X64 1
#include <sys/mman.h>
#endif

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace taurus {

#ifdef TAURUS_JIT_X64

namespace {

// Host registers. Guest r0-r7 and sp live in host registers for as long as generated code runs; the others stay in r_[].
enum Hr : int { RAX, RCX, RDX, RBX, RSP, RBP, RSI, RDI, R8, R9, R10, R11, R12, R13, R14, R15 };
constexpr int kCpu = RBP, kFlags = R14, kLeft = R15;
constexpr int kHostOf[16] = {RBX, RSI, RDI, R8, R9, R10, R11, R12, -1, -1, -1, -1, -1, R13, -1, -1};

// Guest flags inside generated code (kFlags, jit_flags_): what LAHF + SETO AL give after a SUB/CMP.
// V = bit 0, NOT C = bit 8 (x86 borrow), Z = bit 14, N = bit 15. Other bits are garbage.
constexpr u32 kHV = 1, kHC = 0x100, kHZ = 0x4000, kHN = 0x8000;
// Flag sets of the liveness analysis, same order as CPSR[31:28].
enum : u32 { FN = 8, FZ = 4, FC = 2, FV = 1, FALL = 15, FNZ = 12 };

u32 pack_flags(u32 cpsr) {
  return ((cpsr >> 16) & (kHN | kHZ)) | ((cpsr & PSR_C) ? 0 : kHC) | ((cpsr & PSR_V) ? kHV : 0);
}
u32 unpack_flags(u32 h) {
  return ((h & (kHN | kHZ)) << 16) | ((h & kHC) ? 0 : PSR_C) | ((h & kHV) ? PSR_V : 0);
}
u32 host_mask(u32 f) { return ((f & FN) ? kHN : 0) | ((f & FZ) ? kHZ : 0) | ((f & FC) ? kHC : 0) | ((f & FV) ? kHV : 0); }

u32 cond_reads(u32 cond) {
  static const u8 t[16] = {FZ, FZ, FC, FC, FN, FN, FV, FV, FC | FZ, FC | FZ, FN | FV, FN | FV, FN | FZ | FV, FN | FZ | FV, 0, 0};
  return t[cond];
}

// x86 condition codes
enum Cc : int { CO, CNO, CB, CAE, CE, CNE, CBE, CA, CS, CNS, CP, CNP, CL, CGE, CLE, CG };

struct FlagInfo {
  u32 reads = 0;    // flags whose old value matters (condition, carry in, partially preserved carry, anything opaque)
  u32 body = 0;     // the part of `reads` that is not just the condition
  u32 writes = 0;   // flags certainly overwritten
  bool end = false; // block ends after this instruction
  bool opaque = false;  // executed by the interpreter
  bool mem = false;     // can abort / touch devices
};

FlagInfo opaque(bool end) { FlagInfo f; f.reads = FALL; f.end = end; f.opaque = true; f.mem = true; return f; }

FlagInfo thumb_info(u32 i) {
  FlagInfo f;
  switch (i >> 11) {
    case 0: f.writes = ((i >> 6) & 31) ? (FNZ | FC) : FNZ; return f;
    case 1: case 2: f.writes = FNZ | FC; return f;
    case 3: f.writes = FALL; return f;
    case 4: f.writes = FNZ; return f;
    case 5: case 6: case 7: f.writes = FALL; return f;
    case 8:
      if (!(i & 0x400)) {
        switch ((i >> 6) & 15) {
          case 2: case 3: case 4: case 7: f.writes = FNZ; f.reads = 0; return f;  // C is handled as "maybe written"
          case 5: case 6: f.reads = FC; f.writes = FALL; return f;
          case 9: case 10: case 11: f.writes = FALL; return f;
          default: f.writes = FNZ; return f;
        }
      } else {
        u32 op = (i >> 8) & 3, rd = (i & 7) | ((i >> 4) & 8);
        if (op == 1) { f.writes = FALL; return f; }
        f.end = op == 3 || rd == 15;
        return f;
      }
    case 9: f.mem = true; return f;
    case 10: case 11: case 12: case 13: case 14: case 15: case 16: case 17: case 18: case 19: f.mem = true; return f;
    case 20: case 21: return f;
    case 22: case 23:
      switch ((i >> 8) & 15) {
        case 0: return f;
        case 4: case 5: f.mem = true; if (!(i & 0x1FF)) return opaque(false); return f;
        case 12: case 13: f.mem = true; if (!(i & 0x1FF)) return opaque(false); f.end = i & 0x100; return f;
        default: return opaque(true);
      }
    case 24: case 25: f.mem = true; if (!(i & 0xFF)) return opaque(false); return f;
    case 26: case 27: {
      u32 c = (i >> 8) & 15;
      if (c >= 14) return opaque(true);
      f.reads = cond_reads(c); f.end = true; return f;
    }
    case 28: f.end = true; return f;
    case 29: if (i & 1) return opaque(true); f.end = true; return f;
    case 30: return f;
    default: f.end = true; return f;
  }
}

FlagInfo arm_info(u32 i) {
  const u32 cond = i >> 28;
  FlagInfo f;
  if (cond == 15) {
    if (((i >> 25) & 7) == 5) { f.end = true; return f; }   // BLX imm
    if ((i & 0xFD70F000u) == 0xF550F000u) return f;         // PLD
    return opaque(true);
  }
  const u32 rn = (i >> 16) & 15, rd = (i >> 12) & 15, rs = (i >> 8) & 15, rm = i & 15;
  auto done = [&](FlagInfo g) {
    g.body = g.reads;
    if (cond != 14) { g.reads |= cond_reads(cond); g.writes = 0; }
    return g;
  };
  auto dp = [&](bool imm) -> FlagInfo {
    FlagInfo g;
    const u32 opc = (i >> 21) & 15;
    const bool s = i & (1u << 20), cmp = opc >= 8 && opc <= 11;
    const bool logical = opc < 2 || opc == 8 || opc == 9 || opc >= 12;
    const bool uses_rn = opc != 13 && opc != 15;
    const u32 type = (i >> 5) & 3, sh = (i >> 7) & 31;
    const bool regshift = !imm && (i & 0x10);
    const bool carry_in = opc >= 5 && opc <= 7;
    if (!cmp && rd == 15 && (s || !(opc == 4 || opc == 13) || regshift)) return opaque(true);
    if (regshift && (rm == 15 || rs == 15 || (uses_rn && rn == 15))) return opaque(false);
    if (!imm && !regshift && type == 3 && sh == 0) return opaque(false);  // RRX
    if (s && logical) {
      // Shifter carry-out: only MOVS/MVNS-style simple cases are native, see arm_dp_native().
      if (imm) { if ((i >> 8) & 15) { g.writes = FNZ | FC; } else g.writes = FNZ; }
      else if (regshift) g.writes = FNZ;                    // C maybe written
      else g.writes = (type == 0 && sh == 0) ? FNZ : (FNZ | FC);
    } else if (s) {
      g.writes = FALL;
    }
    if (carry_in) g.reads |= FC;
    if (!cmp && rd == 15) g.end = true;
    return g;
  };
  switch ((i >> 25) & 7) {
    case 0:
      if ((i & 0x90) == 0x90) {
        if (((i >> 5) & 3) == 0) {
          if ((i & 0x0FC000F0) == 0x90) {
            if (rn == 15 || rd == 15 || rs == 15 || rm == 15) return opaque(true);
            if (i & (1u << 20)) f.writes = FNZ;
            return done(f);
          }
          if ((i & 0x0F8000F0) == 0x00800090 && !(i & (1u << 20)) && rn != 15 && rd != 15 && rs != 15 && rm != 15) return done(f);
          return opaque(false);
        }
        const bool L = i & (1u << 20), W = i & (1u << 21), P = i & (1u << 24), I = i & (1u << 22);
        const u32 sh = (i >> 5) & 3;
        if ((!L && sh != 1) || rd == 15) return opaque(rd == 15);
        if ((!P || W) && (rn == 15 || (!I && (rm == rn)))) return opaque(false);
        if (!I && rm == 15) return opaque(false);
        f.mem = true;
        return done(f);
      }
      if ((i & 0x01900000) == 0x01000000) {
        const u32 bx = i & 0x0FFFFFF0;
        if (bx == 0x012FFF10 || bx == 0x012FFF20 || bx == 0x012FFF30) { f.end = true; return done(f); }  // BX, BXJ (the Java VM's dispatch), BLX
        if ((i & 0x0FFF0FF0) == 0x016F0F10 && rd != 15 && rm != 15) return done(f);                              // CLZ
        if ((i & 0x0FBF0FFF) == 0x010F0000 || (i & 0x0FB0FFF0) == 0x0120F000) return opaque(false);              // MRS, MSR
        return opaque((i & 0xF0) != 0x80 && (i & 0x90) != 0x80);
      }
      f = dp(false);
      return f.opaque ? f : done(f);
    case 1: {
      const u32 opc = (i >> 21) & 15;
      if (opc >= 8 && opc <= 11 && !(i & (1u << 20))) return opaque(false);
      f = dp(true);
      return f.opaque ? f : done(f);
    }
    case 2: case 3: {
      const bool I = i & (1u << 25), P = i & (1u << 24), W = i & (1u << 21), L = i & (1u << 20), B = i & (1u << 22);
      if (I && (i & 0x10)) return opaque(true);
      const bool wb = !P || W;
      if (!P && W) return opaque(rd == 15);                         // LDRT/STRT
      if (rd == 15 && (!L || B)) return opaque(true);
      if (wb && rn == 15) return opaque(true);
      if (I) {
        if (rm == 15) return opaque(false);
        if (((i >> 5) & 3) == 3 && ((i >> 7) & 31) == 0) return opaque(rd == 15);  // RRX
        if (wb && rm == rn) return opaque(rd == 15);
        if (!P && (i & 0xFE0)) return opaque(rd == 15);             // post-index with shifted offset
      }
      f.mem = true;
      f.end = rd == 15;
      return done(f);
    }
    case 4: {
      const bool S = i & (1u << 22), W = i & (1u << 21), L = i & (1u << 20);
      const u32 list = i & 0xFFFF;
      const bool pc = list & 0x8000;
      if (S || rn == 15 || !list || (!L && pc) || (!L && W && (list & (1u << rn)))) return opaque(L && pc);
      f.mem = true;
      f.end = pc;
      return done(f);
    }
    case 5: f.end = true; return done(f);
    default:
      if ((i & 0x0F000010) == 0x0E000010) return opaque(false);     // MCR/MRC
      return opaque(true);
  }
}

}  // namespace

class Jit {
 public:
  static constexpr u32 kNoRoom = 0xFFFFFFFFu, kStale = 0xFFFFFFFEu;  // jit_site_ values that are not link sites
  explicit Jit(Arm926& cpu) : c(cpu) {
    void* p = mmap(nullptr, kCodeSize, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (p == MAP_FAILED) return;
    base_ = static_cast<u8*>(p);
    p_ = base_;
    strict_ = std::getenv("TAURUS_JIT_STRICT") != nullptr;
    if (const char* e = std::getenv("TAURUS_JIT_MAXBLOCK")) max_block_ = std::max(1, std::min(kMaxBlock, std::atoi(e)));
    if (const char* e = std::getenv("TAURUS_JIT_THRESHOLD")) threshold_ = static_cast<u32>(std::max(1, std::atoi(e)));
    stats_ = std::getenv("TAURUS_JIT_STATS") != nullptr;
    heat_.assign(kHeatSize, 0);
    emit_thunks();
    start_ = p_;
    c.bus_.set_code_watcher([this](u32 pa, u32 len) { written(pa, len); });
  }
  ~Jit() {
    c.bus_.set_code_watcher(nullptr);
    clear_jumps();
    for (auto& kv : pages_) c.bus_.unprotect_page(kv.first << 12);
    if (base_) munmap(base_, kCodeSize);
  }
  bool ok() const { return base_; }

  // Generated code for the current pc, or nullptr: execute it with the interpreter.
  const u8* lookup();
  void enter(const u8* code) { reinterpret_cast<void (*)(Arm926*, const u8*)>(reinterpret_cast<u64>(enter_))(&c, code); }
  void link();
  void reset();
  void stale();
  void written(u32 pa, u32 len);
  void clear_jumps() {
    for (Arm926::JitJump* e : jump_used_) e->key = 2;
    jump_used_.clear();
    std::memset(jump_pages_, 0, sizeof jump_pages_);
    std::memset(jump_sections_, 0, sizeof jump_sections_);
    jump_domains_ = 0;
    c.jit_exit_ = true;
    ++n_jumpclear_;
  }
  // Blocks that are going away: forget the jumps to them only. (Direct jumps never leave a page, so nothing else points at them.)
  void drop_jumps(const std::vector<u64>& keys) {
    for (u64 k : keys) {
      const u32 key = static_cast<u32>(k);
      auto& e = c.jit_jump_[(k >> 32) & 1][(key >> 1) & (Arm926::kJumpSize - 1)];
      if (e.key == key) e.key = 6;  // like 2 never a valid key, but still listed in jump_used_
    }
    c.jit_exit_ = true;
  }
  void jumps_changed(u32 mva, bool all) {
    if (all || jump_pages_[(mva >> 12) & 4095] || jump_sections_[mva >> 20]) clear_jumps();
  }
  void refresh_write_pointers() {  // a page became writable again: drop TLB entries that lack a write pointer
    for (u32 i = 0; i < Arm926::kTlbSize; ++i)
      if (c.dtlb_[i].host_r && !c.dtlb_[i].host_w) { c.dtlb_[i].tag = 0xFFFFFFFFu; c.jit_tlb_drop(i); }
  }
  void domains_changed(u32 diff) { if (jump_domains_ & diff) clear_jumps(); }

  u64 n_enter_ = 0, n_slow_ = 0, n_jumpclear_ = 0, n_inval_ = 0, n_blocks_ = 0, n_reset_ = 0, n_watch_ = 0;
  std::string stats() const {
    char b[400];
    std::snprintf(b, sizeof b,
                  "JIT: blocks=%llu code=%zuK dispatches=%llu slow-path insns=%llu jump-cache clears=%llu page invalidations=%llu "
                  "watched writes=%llu resets=%llu",
                  (unsigned long long)n_blocks_, static_cast<size_t>(p_ - base_) >> 10, (unsigned long long)n_enter_,
                  (unsigned long long)n_slow_, (unsigned long long)n_jumpclear_, (unsigned long long)n_inval_,
                  (unsigned long long)n_watch_, (unsigned long long)n_reset_);
    std::string s = b;
    if (stats_) {
      std::vector<std::pair<u64, u32>> v;
      for (auto& kv : slow_hist_) v.push_back({kv.second, kv.first});
      std::sort(v.rbegin(), v.rend());
      for (size_t i = 0; i < v.size() && i < 40; ++i) {
        std::snprintf(b, sizeof b, "\n  slow pc=%08x n=%llu", v[i].second, (unsigned long long)v[i].first);
        s += b;
      }
    }
    return s;
  }

 private:
  static constexpr size_t kCodeSize = 64u << 20;
  static constexpr int kMaxBlock = 48;
  static constexpr u32 kHeatSize = 1u << 16;
  static constexpr u32 kDataWrites = 256;

  // guest/src: self-checking blocks only (see Churn::check): where the instructions are and what they were when translated.
  struct Block { const u8* code; const u8* guest = nullptr; std::vector<u8> src; };
  using Words = std::array<u64, 16>;                       // one bit per 32-bit word of a page
  struct Page { Words words{}; std::vector<u64> keys; };   // words that translated code was made from
  struct Insn { u32 pc, op; FlagInfo f; u32 live = FALL, live_fused = FALL; bool fuse = false; };
  struct Op { enum Kind { Reg, Mem, Imm } k; u32 v; };     // host register / guest register in memory / constant
  struct Slow { std::vector<size_t> from; u32 op, pc; u32 rem; size_t back; };
  enum HostFlags { NoFlags, SubFlags, AddFlags };          // SubFlags: CF = NOT C; AddFlags: CF = C

  Arm926& c;
  u8 *base_ = nullptr, *p_ = nullptr, *start_ = nullptr;
  const u8 *enter_ = nullptr, *slow_ = nullptr, *loop_ = nullptr, *exit_ = nullptr, *exit_nolink_ = nullptr;
  bool strict_ = false, stats_ = false;
  int max_block_ = kMaxBlock;
  u32 threshold_ = 3;
  struct KeyHash { size_t operator()(u64 k) const { return static_cast<size_t>((k * 0x9E3779B97F4A7C15ull) >> 24); } };
  std::unordered_map<u64, Block, KeyHash> blocks_;
  std::unordered_map<u32, Page> pages_;
  // Pages whose code was overwritten: how often, and how many blocks were reached there since the last time. data: writes that only
  // hit data next to the code; when there are many, watching the page costs more than it saves: `check` = it is not write-protected,
  // instead every block of the page starts by comparing its instructions in guest memory with what it was translated from.
  struct Churn { u32 invals = 0, visits = 0, data = 0; bool check = false; };
  std::unordered_map<u32, Churn> churn_;
  std::unordered_map<u32, u64> slow_hist_;
  std::vector<u8> heat_;
  u8 jump_pages_[4096] = {}, jump_sections_[4096] = {};
  u32 jump_domains_ = 0;
  std::vector<Arm926::JitJump*> jump_used_;
  // Current translation
  std::vector<Insn> ins_;
  std::vector<Slow> slows_;
  size_t cur_ = 0;             // index into ins_
  bool thumb_ = false, user_ = false;
  u32 gran_mask_ = 0;          // block granule (4 KB, or 1 KB in subpage-protected pages)
  u32 gran_base_ = 0;
  const u8* host_ = nullptr;   // host address of gran_base_
  Words used_words_{};
  bool check_ = false;         // translating a self-checking block
  size_t hf_pos_ = 0;          // host flags describe the guest flags if the emitter is still at this position
  HostFlags hf_ = NoFlags;
  u32 hf_valid_ = 0;

  // ---- emitter -------------------------------------------------------------------------------
  void b(u32 v) { *p_++ = static_cast<u8>(v); }
  void d(u32 v) { std::memcpy(p_, &v, 4); p_ += 4; }
  void q(u64 v) { std::memcpy(p_, &v, 8); p_ += 8; }
  size_t pos() const { return static_cast<size_t>(p_ - base_); }
  void opcode(u32 op) { if (op > 0xFF) b(op >> 8); b(op); }
  void rr(u32 op, int reg, int rm, bool w = false, bool byte = false) {
    u32 rex = 0x40u | (w ? 8 : 0) | ((reg >> 3) << 2) | (rm >> 3);
    if (rex != 0x40 || (byte && (reg >= 4 || rm >= 4))) b(rex);
    opcode(op);
    b(0xC0 | ((reg & 7) << 3) | (rm & 7));
  }
  void rm(u32 op, int reg, int bs, s32 disp, int idx = -1, int scale = 0, bool w = false, bool byte = false) {
    u32 rex = 0x40u | (w ? 8 : 0) | ((reg >> 3) << 2) | (idx >= 0 ? (idx >> 3) << 1 : 0) | (bs >> 3);
    if (rex != 0x40 || (byte && reg >= 4)) b(rex);
    opcode(op);
    const bool sib = idx >= 0 || (bs & 7) == 4;
    const int mod = disp == 0 && (bs & 7) != 5 ? 0 : (disp >= -128 && disp <= 127 ? 1 : 2);
    b((mod << 6) | ((reg & 7) << 3) | (sib ? 4 : (bs & 7)));
    if (sib) b((scale << 6) | ((idx >= 0 ? idx & 7 : 4) << 3) | (bs & 7));
    if (mod == 1) b(static_cast<u32>(disp));
    if (mod == 2) d(static_cast<u32>(disp));
  }
  template <class T> s32 off(const T& m) const { return static_cast<s32>(reinterpret_cast<const char*>(&m) - reinterpret_cast<const char*>(&c)); }
  s32 goff(u32 g) const { return off(c.r_[g]); }
  void mov_ri(int r, u32 v) { if (r >= 8) b(0x41); b(0xB8 | (r & 7)); d(v); }   // never touches the flags
  void mov_rr(int dst, int src) { if (dst != src) rr(0x89, src, dst); }
  // group-1 ALU: 0 add 1 or 2 adc 3 sbb 4 and 5 sub 6 xor 7 cmp
  void alu_ri(int n, int r, u32 v) {
    if (r >= 8) b(0x41);
    const s32 s = static_cast<s32>(v);
    if (s >= -128 && s <= 127) { b(0x83); b(0xC0 | (n << 3) | (r & 7)); b(v); }
    else { b(0x81); b(0xC0 | (n << 3) | (r & 7)); d(v); }
  }
  void alu_rr(int n, int dst, int src) { rr(static_cast<u32>(n) << 3 | 1, src, dst); }
  void test_ri(int r, u32 v) { if (r >= 8) b(0x41); b(0xF7); b(0xC0 | (r & 7)); d(v); }
  void test_rr(int r) { rr(0x85, r, r); }
  void shift_ri(int n, int r, u32 k) { if (r >= 8) b(0x41); b(0xC1); b(0xC0 | (n << 3) | (r & 7)); b(k); }  // 1 ror 4 shl 5 shr 7 sar
  void shift_cl(int n, int r) { if (r >= 8) b(0x41); b(0xD3); b(0xC0 | (n << 3) | (r & 7)); }
  void not_r(int r) { if (r >= 8) b(0x41); b(0xF7); b(0xD0 | (r & 7)); }
  size_t jcc(int cc) { b(0x0F); b(0x80 | cc); d(0); return pos(); }
  size_t jmp() { b(0xE9); d(0); return pos(); }
  void jmp_to(const u8* t) { b(0xE9); d(static_cast<u32>(t - (p_ + 4))); }
  void jcc_to(int cc, const u8* t) { b(0x0F); b(0x80 | cc); d(static_cast<u32>(t - (p_ + 4))); }
  void call_to(const u8* t) { b(0xE8); d(static_cast<u32>(t - (p_ + 4))); }
  void bind(size_t from) { patch(from, pos()); }
  void patch(size_t from, size_t to) { u32 v = static_cast<u32>(to - from); std::memcpy(base_ + from - 4, &v, 4); }

  // ---- guest registers -----------------------------------------------------------------------
  Op g(u32 r) const { return kHostOf[r] >= 0 ? Op{Op::Reg, static_cast<u32>(kHostOf[r])} : Op{Op::Mem, r}; }
  static Op imm(u32 v) { return Op{Op::Imm, v}; }
  static Op hr(int r) { return Op{Op::Reg, static_cast<u32>(r)}; }
  static bool is(const Op& o, int r) { return o.k == Op::Reg && static_cast<int>(o.v) == r; }
  void load(int r, const Op& o) {
    if (o.k == Op::Reg) mov_rr(r, static_cast<int>(o.v));
    else if (o.k == Op::Imm) mov_ri(r, o.v);
    else rm(0x8B, r, kCpu, goff(o.v));
  }
  void store(u32 gr, int r) {
    if (kHostOf[gr] >= 0) mov_rr(kHostOf[gr], r);
    else rm(0x89, r, kCpu, goff(gr));
  }
  void store_imm(u32 gr, u32 v) {
    if (kHostOf[gr] >= 0) { mov_ri(kHostOf[gr], v); return; }
    rm(0xC7, 0, kCpu, goff(gr)); d(v);
  }
  void alu(int n, int dst, const Op& o) {
    if (o.k == Op::Reg) alu_rr(n, dst, static_cast<int>(o.v));
    else if (o.k == Op::Imm) alu_ri(n, dst, o.v);
    else rm(static_cast<u32>(n) << 3 | 3, dst, kCpu, goff(o.v));
  }
  void add_guest(u32 gr, const Op& o, bool up) {  // gr += / -= o
    if (kHostOf[gr] >= 0) { alu(up ? 0 : 5, kHostOf[gr], o); return; }
    if (o.k == Op::Imm) { rm(0x81, up ? 0 : 5, kCpu, goff(gr)); d(o.v); return; }
    int r = RCX;
    if (o.k == Op::Reg) r = static_cast<int>(o.v); else load(RCX, o);
    rm(up ? 0x01 : 0x29, r, kCpu, goff(gr));
  }

  // ---- flags ---------------------------------------------------------------------------------
  // The host flags hold the guest flags `valid` of the current instruction; write back what is live.
  void commit(HostFlags kind, u32 valid) {
    const Insn& in = ins_[cur_];
    bool fused = in.fuse;
    u32 live = fused ? in.live_fused : in.live;
    if (fused && (live & valid) && (live & ~valid)) { fused = false; live = in.live; }  // a merge would destroy the host flags
    const u32 need = live & valid, keep = live & ~valid;
    if (need) {
      if ((need & FC) && kind == AddFlags) { b(0xF5); kind = SubFlags; }  // cmc
      if (keep) {
        b(0x9F);                                            // lahf
        if (need & FV) { b(0x0F); b(0x90); b(0xC0); }       // seto al
        alu_ri(4, RAX, host_mask(need));
        alu_ri(4, kFlags, host_mask(keep));
        alu_rr(1, kFlags, RAX);
        hf_ = NoFlags;
        return;
      }
      b(0x9F);
      if (need & FV) { b(0x0F); b(0x90); b(0xC0); }
      mov_rr(kFlags, RAX);
    }
    hf_ = kind;
    hf_valid_ = valid;
    hf_pos_ = pos();
  }
  bool live_c() const { const Insn& in = ins_[cur_]; return ((in.live | (in.fuse ? in.live_fused : 0)) & FC) != 0; }

  // Emit "jump if NOT cond"; returns the fixup position.
  size_t jump_unless(u32 cond) {
    static const int sub_cc[14] = {CE, CNE, CAE, CB, CS, CNS, CO, CNO, CA, CBE, CGE, CL, CG, CLE};
    const u32 need = cond_reads(cond);
    if (hf_ != NoFlags && hf_pos_ == pos() && !(need & ~hf_valid_)) {
      int cc = sub_cc[cond];
      if (hf_ == AddFlags) {
        if (cc == CAE) cc = CB; else if (cc == CB) cc = CAE;
        else if (cc == CA || cc == CBE) b(0xF5);
      }
      return jcc(cc ^ 1);
    }
    switch (cond) {
      case 0: test_ri(kFlags, kHZ); return jcc(CE);
      case 1: test_ri(kFlags, kHZ); return jcc(CNE);
      case 2: test_ri(kFlags, kHC); return jcc(CNE);
      case 3: test_ri(kFlags, kHC); return jcc(CE);
      case 4: test_ri(kFlags, kHN); return jcc(CE);
      case 5: test_ri(kFlags, kHN); return jcc(CNE);
      case 6: test_ri(kFlags, kHV); return jcc(CE);
      case 7: test_ri(kFlags, kHV); return jcc(CNE);
      case 8: test_ri(kFlags, kHC | kHZ); return jcc(CNE);
      case 9: test_ri(kFlags, kHC | kHZ); return jcc(CE);
      default:
        mov_rr(RAX, kFlags);
        alu_ri(4, RAX, kHV | kHN | kHZ);
        b(0x04); b(0x7F);   // add al, 0x7f: OF = V
        b(0x9E);            // sahf
        return jcc(sub_cc[cond] ^ 1);
    }
  }
  void carry_to_borrow() { rr(0x0FBA, 4, kFlags); b(8); }  // bt r14d, 8: CF = NOT C

  // ---- exits ---------------------------------------------------------------------------------
  u32 key_of(u32 va) const { return va | (thumb_ ? 1 : 0); }
  bool in_granule(u32 va) const { return (va & gran_mask_) == gran_base_; }

  // Jump to a constant guest address (bit 0 = Thumb).
  void exit_const(u32 key) {
    if (in_granule(key) && (key & 1) == (thumb_ ? 1u : 0u)) {  // same page, same translation: patchable direct jump
      const size_t site = jmp();
      bind(site);
      mov_ri(RAX, key);
      mov_ri(RDX, static_cast<u32>(site));
      jmp_to(exit_);
      return;
    }
    const auto& e = c.jit_jump_[user_][(key >> 1) & (Arm926::kJumpSize - 1)];
    rm(0x81, 7, kCpu, off(e.key)); d(key);
    const size_t miss = jcc(CNE);
    rm(0xFF, 4, kCpu, off(e.code));
    bind(miss);
    mov_ri(RAX, key);
    jmp_to(exit_nolink_);
  }
  // Jump to the guest address in eax (bit 0 = Thumb).
  void exit_eax() {
    b(0x8D); b(0x0C); b(0xC5); d(0);                         // lea ecx, [rax*8]
    alu_ri(4, RCX, (Arm926::kJumpSize - 1) << 4);
    const auto& e = c.jit_jump_[user_][0];
    rm(0x3B, RAX, kCpu, off(e.key), RCX, 0);
    jcc_to(CNE, exit_nolink_);
    rm(0xFF, 4, kCpu, off(e.code), RCX, 0);
  }

  // ---- memory --------------------------------------------------------------------------------
  Slow& new_slow() {
    const Insn& in = ins_[cur_];
    u32 op = in.op;
    if (!thumb_ && (op >> 28) != 15) op = (op & 0x0FFFFFFFu) | 0xE0000000u;  // the condition has been evaluated already
    slows_.push_back(Slow{{}, op, key_of(in.pc), static_cast<u32>(ins_.size() - cur_ - 1), 0});
    if (in.f.end) slows_.back().rem |= 0x80000000u;
    return slows_.back();
  }
  // Translate the address in eax: afterwards rax + rdx is the host address. Clobbers ecx and the flags.
  void translate(bool write, u32 align, Slow& s, u32 span = 0) {
    if (span > 4) {  // multi-word transfers must stay inside the page
      mov_rr(RCX, RAX);
      alu_ri(4, RCX, 0xFFF);
      alu_ri(7, RCX, 0x1000 - span);
      s.from.push_back(jcc(CA));
    }
    const auto& t = write ? c.jit_wr_[user_][0] : c.jit_rd_[user_][0];
    mov_rr(RCX, RAX);
    mov_rr(RDX, RAX);
    shift_ri(5, RCX, 8);
    alu_ri(4, RDX, 0xFFFFF000u | align);
    alu_ri(4, RCX, (Arm926::kTlbSize - 1) << 4);
    rm(0x3B, RDX, kCpu, off(t.tag), RCX, 0);
    s.from.push_back(jcc(CNE));
    rm(0x8B, RDX, kCpu, off(t.add), RCX, 0, true);
  }
  void mem_load(int dst, int size, bool sx) {  // dst = [rax + rdx]
    if (size == 4) rm(0x8B, dst, RAX, 0, RDX);
    else rm(size == 1 ? (sx ? 0x0FBE : 0x0FB6) : (sx ? 0x0FBF : 0x0FB7), dst, RAX, 0, RDX);
  }
  void mem_store(int src, int size) {
    if (size == 2) b(0x66);
    rm(size == 1 ? 0x88 : 0x89, src, RAX, 0, RDX, 0, false, size == 1);
  }

  void ldst(bool ld, int size, bool sx, u32 rd, Op base, u32 rn, Op o, bool up, bool pre, bool wb) {
    Slow& s = new_slow();
    if (!pre) load(RAX, base);
    else if (base.k == Op::Imm && o.k == Op::Imm) mov_ri(RAX, up ? base.v + o.v : base.v - o.v);
    else if (base.k == Op::Reg && o.k == Op::Imm) {
      const u32 v = up ? o.v : 0u - o.v;
      if (v) rm(0x8D, RAX, static_cast<int>(base.v), static_cast<s32>(v)); else load(RAX, base);
    } else if (base.k == Op::Reg && o.k == Op::Reg && up) rm(0x8D, RAX, static_cast<int>(base.v), 0, static_cast<int>(o.v));
    else { load(RAX, base); if (!(o.k == Op::Imm && !o.v)) alu(up ? 0 : 5, RAX, o); }
    translate(!ld, static_cast<u32>(size - 1), s);
    auto writeback = [&] {
      if (!wb) return;
      if (pre) store(rn, RAX); else add_guest(rn, o, up);
    };
    if (ld) {
      writeback();
      if (rd == 15) { mem_load(RAX, 4, false); exit_eax(); return; }
      if (kHostOf[rd] >= 0) mem_load(kHostOf[rd], size, sx);
      else { mem_load(RCX, size, sx); store(rd, RCX); }
    } else {
      int v = kHostOf[rd];
      if (v < 0) { load(RCX, g(rd)); v = RCX; }
      mem_store(v, size);
      writeback();
    }
    s.back = pos();
  }

  void ldm(u32 list, u32 rn, bool pre, bool up, bool wb, bool ld) {
    Slow& s = new_slow();
    u32 n = static_cast<u32>(__builtin_popcount(list));
    const u32 total = n * 4;
    const s32 first = up ? (pre ? 4 : 0) : (pre ? -static_cast<s32>(total) : 4 - static_cast<s32>(total));
    const Op bs = g(rn);
    if (bs.k == Op::Reg && first) rm(0x8D, RAX, static_cast<int>(bs.v), first);
    else { load(RAX, bs); if (first) alu_ri(0, RAX, static_cast<u32>(first)); }
    translate(!ld, 3, s, total);
    if (ld && wb) add_guest(rn, imm(total), up);
    s32 o = 0;
    for (u32 r = 0; r < 15; ++r) {
      if (!(list & (1u << r))) continue;
      const int h = kHostOf[r] >= 0 ? kHostOf[r] : RCX;
      if (ld) { rm(0x8B, h, RAX, o, RDX); if (h == RCX) store(r, RCX); }
      else { if (h == RCX) load(RCX, g(r)); rm(0x89, h, RAX, o, RDX); }
      o += 4;
    }
    if (!ld && wb) add_guest(rn, imm(total), up);
    if (list & 0x8000) { rm(0x8B, RAX, RAX, o, RDX); exit_eax(); }
    s.back = pos();
  }

  void interpret() {  // run the current instruction with the interpreter
    const Insn& in = ins_[cur_];
    u32 rem = static_cast<u32>(ins_.size() - cur_ - 1);
    if (in.f.end) rem |= 0x80000000u;
    // Natively handled instructions get here after their condition was evaluated (from host flags the interpreter cannot see).
    const bool cond_done = !thumb_ && !in.f.opaque && (in.op >> 28) != 15;
    mov_ri(RAX, cond_done ? (in.op & 0x0FFFFFFFu) | 0xE0000000u : in.op);
    mov_ri(RCX, key_of(in.pc));
    mov_ri(RDX, rem);
    call_to(slow_);
  }

  // ---- data processing -----------------------------------------------------------------------
  // ARM opcode numbering. `o` may use edx but not eax/ecx. Shifter carry-out is not handled here.
  void dp(u32 opc, u32 rd, Op a, Op o, bool s) {
    const bool cmp = opc >= 8 && opc <= 11;
    if (cmp) opc = opc == 8 ? 0 : opc == 9 ? 1 : opc == 10 ? 2 : 4;
    if (opc == 3) { std::swap(a, o); opc = 2; }       // RSB, RSC
    if (opc == 7) { std::swap(a, o); opc = 6; }
    const int hd = cmp ? -1 : kHostOf[rd];
    if ((opc <= 1 || opc == 4 || opc == 5 || opc == 12) && hd >= 0 && is(o, hd)) std::swap(a, o);  // commutative
    int w = hd >= 0 && !is(o, hd) ? hd : RCX;
    HostFlags kind = SubFlags;
    u32 valid = FALL;
    switch (opc) {
      case 0: case 1: case 12:
        if (cmp && opc == 0 && a.k == Op::Reg && o.k == Op::Reg) rr(0x85, static_cast<int>(o.v), static_cast<int>(a.v));
        else if (cmp && opc == 0 && a.k == Op::Reg && o.k == Op::Imm) test_ri(static_cast<int>(a.v), o.v);
        else { load(w, a); alu(opc == 0 ? 4 : opc == 1 ? 6 : 1, w, o); }
        valid = FNZ;
        break;
      case 2:
        if (cmp && a.k == Op::Reg) { alu(7, static_cast<int>(a.v), o); break; }
        if (!s && a.k == Op::Reg && o.k == Op::Imm) { rm(0x8D, w, static_cast<int>(a.v), static_cast<s32>(0u - o.v)); break; }
        load(w, a); alu(5, w, o);
        break;
      case 4:
        kind = AddFlags;
        if (!s && a.k == Op::Reg && o.k == Op::Imm) { rm(0x8D, w, static_cast<int>(a.v), static_cast<s32>(o.v)); break; }
        if (!s && a.k == Op::Reg && o.k == Op::Reg) { rm(0x8D, w, static_cast<int>(a.v), 0, static_cast<int>(o.v)); break; }
        load(w, a); alu(0, w, o);
        break;
      case 5: kind = AddFlags; load(w, a); carry_to_borrow(); b(0xF5); alu(2, w, o); break;
      case 6: load(w, a); carry_to_borrow(); alu(3, w, o); break;
      case 13:
        if (o.k == Op::Imm) {
          if (s && !o.v) alu_rr(6, w, w); else { mov_ri(w, o.v); if (s) test_rr(w); }
        } else if (hd < 0 || !is(o, hd)) { load(w, o); if (s) test_rr(w); }
        else { w = hd; if (s) test_rr(w); }
        valid = FNZ;
        break;
      case 14:
        if (o.k == Op::Imm) { load(w, a); alu_ri(4, w, ~o.v); }
        else { load(RDX, o); not_r(RDX); load(w, a); alu_rr(4, w, RDX); }
        valid = FNZ;
        break;
      default:
        if (hd >= 0 && is(o, hd)) w = hd;
        load(w, o); not_r(w); if (s) test_rr(w);
        valid = FNZ;
        break;
    }
    if (!cmp && w != hd) store(rd, w);
    if (s || cmp) commit(kind, valid);
  }

  // edx = v shifted by register amount (low byte of amt), carry-out ignored. Clobbers eax, ecx.
  void shift_reg(u32 type, Op v, Op amt) {
    load(RCX, amt);
    load(RDX, v);
    rr(0x0FB6, RCX, RCX);                               // movzx ecx, cl
    if (type == 0 || type == 1) {
      alu_ri(7, RCX, 32);
      alu_rr(3, RAX, RAX);                              // eax = amount < 32 ? -1 : 0
      shift_cl(type == 0 ? 4 : 5, RDX);
      alu_rr(4, RDX, RAX);
    } else if (type == 2) {
      mov_ri(RAX, 31);
      alu_rr(7, RCX, RAX);
      rr(0x0F47, RCX, RAX);                             // cmova ecx, eax
      shift_cl(7, RDX);
    } else {
      shift_cl(1, RDX);
    }
  }
  static int host_shift(u32 type) { return type == 0 ? 4 : type == 1 ? 5 : type == 2 ? 7 : 1; }
  // r shifted by an ARM immediate encoding (not RRX), carry-out in CF unless the result is constant.
  void shift_imm(u32 type, u32 k, int r) {
    if (k) { shift_ri(host_shift(type), r, k); return; }
    if (type == 1) alu_rr(6, r, r);
    if (type == 2) shift_ri(7, r, 31);
  }

  void thumb(u32 i);
  void arm(u32 i);
  void arm_body(u32 i);
  bool read_code(u32 va, u32& op) const {
    if (!in_granule(va)) return false;
    const u8* h = host_ + (va - gran_base_);
    op = thumb_ ? load_le16(h) : load_le32(h);
    return true;
  }
  void mark(u32 va) { used_words_[(va & 0xFFF) >> 8] |= 1ull << ((va >> 2) & 63); }
  bool may_store(const Insn& in) const {
    return in.f.opaque || (in.f.mem && (thumb_ || ((in.op >> 26) & 3) != 1 || !(in.op & (1u << 20))));
  }
  bool hooked(u32 va) const { return c.has_hooks_ && c.hook_bloom_[(va >> 1) & 0x3FFF] && c.hooks_.count(va); }
  u32 live_at(u32 va);
  void analyse(u32 va);
  const u8* compile(u32 va);
  void emit_thunks();
  enum LoopKind : u32 { NoLoop, CopyRow, FillRow, CopyBlock };
  LoopKind known_loop() const;
  static void run_loop(Arm926* c, u32 kind) noexcept;
  static int exec_slow(Arm926* c, u32 op, u32 rem, u32 key) noexcept;
};

// Flags that may be read before being overwritten when execution continues at `va` (same page only; conservative).
u32 Jit::live_at(u32 va) {
  if (strict_ || check_) return FALL;
  u32 live = 0, killed = 0, op;
  for (int n = 0; n < 12; ++n) {
    if (hooked(va) || !read_code(va, op)) break;
    mark(va);
    const FlagInfo f = thumb_ ? thumb_info(op) : arm_info(op);
    live |= f.reads & ~killed;
    killed |= f.writes;
    if (killed == FALL) return live;
    if (f.end) break;
    va += thumb_ ? 2 : 4;
  }
  return live | (FALL & ~killed);
}

void Jit::analyse(u32 va) {
  ins_.clear();
  const u32 step = thumb_ ? 2 : 4;
  u32 op;
  while (static_cast<int>(ins_.size()) < max_block_ && read_code(va, op) && !(ins_.size() && hooked(va))) {
    Insn in{va, op, thumb_ ? thumb_info(op) : arm_info(op)};
    // `b .`: leave it to the interpreter, whose PC history is how the machine recognises a hung guest.
    const bool self = thumb_ ? op == 0xE7FE : op == 0xEAFFFFFE;
    if (self) { if (ins_.empty()) return; break; }
    mark(va);
    ins_.push_back(in);
    va += step;
    if (in.f.end || (check_ && may_store(in))) break;  // self-checking: a store may change what follows it
  }
  if (ins_.empty()) return;
  // Backward liveness. After the block: what the statically known successors read.
  u32 live = FALL;
  if (!strict_) {
    const Insn& l = ins_.back();
    if (!l.f.end) live = live_at(va);
    else if (thumb_ && (l.op >> 12) == 13 && !l.f.opaque)
      live = live_at(va) | live_at(l.pc + 4 + static_cast<u32>(sext(l.op & 0xFF, 8) * 2));
    else if (thumb_ && (l.op >> 11) == 28) live = live_at(l.pc + 4 + static_cast<u32>(sext(l.op & 0x7FF, 11) * 2));
    else if (!thumb_ && (l.op >> 28) != 15 && ((l.op >> 24) & 15) == 10)
      live = live_at(l.pc + 8 + static_cast<u32>(sext(l.op & 0xFFFFFF, 24) * 4)) | ((l.op >> 28) == 14 ? 0 : live_at(va));
  }
  for (size_t i = ins_.size(); i-- > 0;) {
    Insn& in = ins_[i];
    in.live = strict_ ? FALL : live;
    // Let the next instruction use the host flags directly if all it needs is a condition we can provide. Not for instructions
    // that can fault: they may be re-executed later and then need the flags in the CPSR.
    if (!strict_ && i + 1 < ins_.size() && (thumb_ || (in.op >> 28) == 14)) {
      const Insn& nx = ins_[i + 1];
      const u32 cond = thumb_ ? ((nx.op >> 12) == 13 ? (nx.op >> 8) & 15 : 14) : nx.op >> 28;
      if (cond < 14 && !nx.f.opaque && !nx.f.mem && !nx.f.body && !(cond_reads(cond) & ~in.f.writes)) {
        in.fuse = true;
        in.live_fused = nx.live;
      }
    }
    live = in.f.reads | (live & ~in.f.writes);
  }
}

void Jit::thumb(u32 i) {
  const Insn& in = ins_[cur_];
  const u32 pc = in.pc, next = (pc + 2) | 1;
  const u32 rd = i & 7, rs = (i >> 3) & 7;
  switch (i >> 11) {
    case 0: case 1: case 2: {
      const u32 type = i >> 11, k = (i >> 6) & 31;
      if (type == 0 && k == 0) { dp(13, rd, imm(0), g(rs), true); return; }
      const int h = kHostOf[rd];
      if (k == 0) {                                       // LSR/ASR #32
        if (live_c()) { interpret(); return; }
        load(RDX, g(rs));
        shift_imm(type, 0, RDX);
        dp(13, rd, imm(0), hr(RDX), true);
        return;
      }
      load(h, g(rs));
      shift_ri(host_shift(type), h, k);
      commit(AddFlags, FNZ | FC);
      return;
    }
    case 3: {
      const Op o = (i & 0x400) ? imm((i >> 6) & 7) : g((i >> 6) & 7);
      dp((i & 0x200) ? 2 : 4, rd, g(rs), o, true);
      return;
    }
    case 4: dp(13, (i >> 8) & 7, imm(0), imm(i & 0xFF), true); return;
    case 5: dp(10, 0, g((i >> 8) & 7), imm(i & 0xFF), true); return;
    case 6: dp(4, (i >> 8) & 7, g((i >> 8) & 7), imm(i & 0xFF), true); return;
    case 7: dp(2, (i >> 8) & 7, g((i >> 8) & 7), imm(i & 0xFF), true); return;
    case 8: break;
    case 9: {
      const u32 a = ((pc + 4) & ~3u) + (i & 0xFF) * 4;
      if (in_granule(a)) {                                // literal pool in a watched page: constant
        mark(a);
        store_imm((i >> 8) & 7, load_le32(host_ + (a - gran_base_)));
        return;
      }
      ldst(true, 4, false, (i >> 8) & 7, imm(a), 15, imm(0), true, true, false);
      return;
    }
    case 10: case 11: {
      static const struct { bool ld; int size; bool sx; } t[8] = {{false, 4, false}, {false, 2, false}, {false, 1, false}, {true, 1, true},
                                                                   {true, 4, false}, {true, 2, false}, {true, 1, false}, {true, 2, true}};
      const auto& e = t[(i >> 9) & 7];
      ldst(e.ld, e.size, e.sx, rd, g(rs), rs, g((i >> 6) & 7), true, true, false);
      return;
    }
    case 12: case 13: ldst(i & 0x800, 4, false, rd, g(rs), rs, imm(((i >> 6) & 31) * 4), true, true, false); return;
    case 14: case 15: ldst(i & 0x800, 1, false, rd, g(rs), rs, imm((i >> 6) & 31), true, true, false); return;
    case 16: case 17: ldst(i & 0x800, 2, false, rd, g(rs), rs, imm(((i >> 6) & 31) * 2), true, true, false); return;
    case 18: case 19: ldst(i & 0x800, 4, false, (i >> 8) & 7, g(13), 13, imm((i & 0xFF) * 4), true, true, false); return;
    case 20: store_imm((i >> 8) & 7, ((pc + 4) & ~3u) + (i & 0xFF) * 4); return;
    case 21: dp(4, (i >> 8) & 7, g(13), imm((i & 0xFF) * 4), false); return;
    case 22: case 23:
      switch ((i >> 8) & 15) {
        case 0: dp((i & 0x80) ? 2 : 4, 13, g(13), imm((i & 0x7F) * 4), false); return;
        case 4: case 5: ldm((i & 0xFF) | ((i & 0x100) << 6), 13, true, false, true, false); return;
        default: ldm((i & 0xFF) | ((i & 0x100) << 7), 13, false, true, true, true); return;
      }
    case 24: case 25: {
      const u32 rn = (i >> 8) & 7;
      if (!(i & 0x800) && (i & (1u << rn))) { interpret(); return; }  // STM with the base in the list
      ldm(i & 0xFF, rn, false, true, true, i & 0x800);
      return;
    }
    case 26: case 27: {
      const size_t skip = jump_unless((i >> 8) & 15);
      exit_const((pc + 4 + static_cast<u32>(sext(i & 0xFF, 8) * 2)) | 1);
      bind(skip);
      exit_const(next);
      return;
    }
    case 28: exit_const((pc + 4 + static_cast<u32>(sext(i & 0x7FF, 11) * 2)) | 1); return;
    case 30:
      if (cur_ + 1 < ins_.size() && ((ins_[cur_ + 1].op >> 11) == 31 || (ins_[cur_ + 1].op >> 11) == 29) && !ins_[cur_ + 1].f.opaque) return;
      store_imm(14, pc + 4 + static_cast<u32>(sext(i & 0x7FF, 11) * 4096));
      return;
    default: {  // BL / BLX suffix
      const bool blx = (i >> 11) == 29;
      if (cur_ && (ins_[cur_ - 1].op >> 11) == 30) {
        u32 t = pc + 2 + static_cast<u32>(sext(ins_[cur_ - 1].op & 0x7FF, 11) * 4096) + (i & 0x7FF) * 2;
        store_imm(14, next);
        exit_const(blx ? t & ~3u : t | 1);
        return;
      }
      load(RAX, g(14));
      alu_ri(0, RAX, (i & 0x7FF) * 2);
      if (blx) alu_ri(4, RAX, ~3u); else alu_ri(1, RAX, 1);
      store_imm(14, next);
      exit_eax();
      return;
    }
  }
  if (!(i & 0x400)) {
    const u32 op = (i >> 6) & 15;
    switch (op) {
      case 0: dp(0, rd, g(rd), g(rs), true); return;
      case 1: dp(1, rd, g(rd), g(rs), true); return;
      case 2: case 3: case 4: case 7:
        if (live_c()) { interpret(); return; }
        shift_reg(op == 7 ? 3 : op - 2, g(rd), g(rs));
        dp(13, rd, imm(0), hr(RDX), true);
        return;
      case 5: dp(5, rd, g(rd), g(rs), true); return;
      case 6: dp(6, rd, g(rd), g(rs), true); return;
      case 8: dp(8, 0, g(rd), g(rs), true); return;
      case 9: dp(3, rd, g(rs), imm(0), true); return;
      case 10: dp(10, 0, g(rd), g(rs), true); return;
      case 11: dp(11, 0, g(rd), g(rs), true); return;
      case 12: dp(12, rd, g(rd), g(rs), true); return;
      case 13: rr(0x0FAF, kHostOf[rd], kHostOf[rs]); test_rr(kHostOf[rd]); commit(SubFlags, FNZ); return;
      case 14: dp(14, rd, g(rd), g(rs), true); return;
      default: dp(15, rd, imm(0), g(rs), true); return;
    }
  }
  const u32 hd = rd | ((i >> 4) & 8), hs = (i >> 3) & 15;
  const Op o = hs == 15 ? imm(pc + 4) : g(hs);
  switch ((i >> 8) & 3) {
    case 0:
      if (hd == 15) { load(RAX, o); alu_ri(0, RAX, pc + 4); alu_ri(1, RAX, 1); exit_eax(); }
      else dp(4, hd, g(hd), o, false);
      return;
    case 1: dp(10, 0, hd == 15 ? imm(pc + 4) : g(hd), o, true); return;
    case 2:
      if (hd == 15) { load(RAX, o); alu_ri(1, RAX, 1); exit_eax(); }
      else dp(13, hd, imm(0), o, false);
      return;
    default:
      if (hs == 15) { if (i & 0x80) store_imm(14, next); exit_const((pc + 4) & ~3u); return; }
      load(RAX, o);
      if (i & 0x80) store_imm(14, next);
      exit_eax();
      return;
  }
}

void Jit::arm(u32 i) {
  const Insn& in = ins_[cur_];
  const u32 cond = i >> 28;
  if (cond == 15) {
    if (((i >> 25) & 7) != 5) return;  // PLD
    store_imm(14, in.pc + 4);
    exit_const((in.pc + 8 + static_cast<u32>(sext(i & 0xFFFFFF, 24) * 4) + ((i >> 24) & 1) * 2) | 1);
    return;
  }
  if (cond == 14) { arm_body(i); return; }
  const size_t skip = jump_unless(cond);
  arm_body(i);
  bind(skip);
  hf_ = NoFlags;
  if (in.f.end) exit_const(in.pc + 4);
}

void Jit::arm_body(u32 i) {
  const Insn& in = ins_[cur_];
  const u32 pc = in.pc, rn = (i >> 16) & 15, rd = (i >> 12) & 15, rs = (i >> 8) & 15, rm_ = i & 15;
  const bool S = i & (1u << 20);
  auto src = [&](u32 r) { return r == 15 ? imm(pc + 8) : g(r); };
  switch ((i >> 25) & 7) {
    case 0:
      if ((i & 0x90) == 0x90) {
        if (((i >> 5) & 3) == 0) {
          if ((i & 0x0FC000F0) == 0x90) {  // MUL/MLA: rd = [19:16], rn = [15:12]
            load(RCX, g(rm_));
            const Op o = g(rs);
            if (o.k == Op::Reg) rr(0x0FAF, RCX, static_cast<int>(o.v)); else rm(0x0FAF, RCX, kCpu, goff(o.v));
            if (i & (1u << 21)) alu(0, RCX, g(rd));
            store(rn, RCX);
            if (S) { test_rr(RCX); commit(SubFlags, FNZ); }
            return;
          }
          // UMULL/UMLAL/SMULL/SMLAL: hi = rn, lo = rd
          load(RCX, g(rm_));
          load(RDX, g(rs));
          if (i & (1u << 22)) { rr(0x63, RCX, RCX, true); rr(0x63, RDX, RDX, true); }  // movsxd
          rr(0x0FAF, RCX, RDX, true);
          if (i & (1u << 21)) {
            load(RAX, g(rn));
            b(0x48); b(0xC1); b(0xE0); b(32);       // shl rax, 32
            load(RDX, g(rd));
            rr(0x09, RDX, RAX, true);               // or rax, rdx
            rr(0x01, RAX, RCX, true);               // add rcx, rax
          }
          store(rd, RCX);
          b(0x48); b(0xC1); b(0xE9); b(32);         // shr rcx, 32
          store(rn, RCX);
          return;
        }
        const bool P = i & (1u << 24), U = i & (1u << 23), I = i & (1u << 22), W = i & (1u << 21);
        const u32 sh = (i >> 5) & 3;
        ldst(S, sh == 2 ? 1 : 2, S && sh >= 2, rd, src(rn), rn, I ? imm(((i >> 4) & 0xF0) | (i & 15)) : g(rm_), U, P, !P || W);
        return;
      }
      if ((i & 0x01900000) == 0x01000000) {
        if ((i & 0x0FFF0FF0) == 0x016F0F10) {       // CLZ: bsr leaves ZF for zero input
          load(RDX, g(rm_));
          mov_ri(RCX, 63);
          rr(0x0FBD, RAX, RDX);
          rr(0x0F44, RAX, RCX);                     // cmovz eax, ecx
          alu_ri(6, RAX, 31);
          store(rd, RAX);
          return;
        }
        load(RAX, src(rm_));                         // BX, BXJ, BLX
        if ((i & 0x30) == 0x30) store_imm(14, pc + 4);
        exit_eax();
        return;
      }
      break;
    case 1: break;
    case 2: case 3: {
      const bool I = i & (1u << 25), P = i & (1u << 24), U = i & (1u << 23), B = i & (1u << 22), W = i & (1u << 21);
      Op o = imm(i & 0xFFF);
      if (!I && S && rn == 15 && !B && rd != 15 && P && !W) {
        const u32 a = U ? pc + 8 + o.v : pc + 8 - o.v;
        if (in_granule(a) && !(a & 3) && !check_) { mark(a); store_imm(rd, load_le32(host_ + (a - gran_base_))); return; }
      }
      if (I) {
        o = g(rm_);
        if (i & 0xFE0) { load(RDX, o); shift_imm((i >> 5) & 3, (i >> 7) & 31, RDX); o = hr(RDX); }
      }
      ldst(S, B ? 1 : 4, false, rd, src(rn), rn, o, U, P, !P || W);
      return;
    }
    case 4: ldm(i & 0xFFFF, rn, i & (1u << 24), i & (1u << 23), i & (1u << 21), S); return;
    default:  // B, BL
      if (i & (1u << 24)) store_imm(14, pc + 4);
      exit_const(pc + 8 + static_cast<u32>(sext(i & 0xFFFFFF, 24) * 4));
      return;
  }
  // Data processing
  const u32 opc = (i >> 21) & 15;
  const bool logical = opc < 2 || opc == 8 || opc == 9 || opc >= 12;
  const u32 type = (i >> 5) & 3, k = (i >> 7) & 31;
  Op o;
  if (i & (1u << 25)) {
    const u32 rot = ((i >> 8) & 15) * 2;
    o = imm(rotr32(i & 0xFF, rot));
    if (S && logical && rot && live_c()) {  // C = bit 31 of the constant; stored inverted, and kept by commit()
      if (!((in.fuse ? in.live_fused : in.live) & FC)) { interpret(); return; }
      if (o.v >> 31) alu_ri(4, kFlags, ~host_mask(FC)); else alu_ri(1, kFlags, host_mask(FC));
    }
  } else if (i & 0x10) {
    if (S && logical && live_c()) { interpret(); return; }
    shift_reg(type, g(rm_), g(rs));
    o = hr(RDX);
  } else if (type == 0 && k == 0) {
    o = src(rm_);
  } else {
    if (S && logical && live_c()) {
      if (opc != 13 || type == 3 || k == 0) { interpret(); return; }
      load(RCX, src(rm_));                            // MOVS rd, rm, shift #k: the host shift sets N, Z and C
      shift_ri(host_shift(type), RCX, k);
      store(rd, RCX);
      commit(AddFlags, FNZ | FC);
      return;
    }
    load(RDX, src(rm_));
    shift_imm(type, k, RDX);
    o = hr(RDX);
  }
  if (rd == 15 && !(opc >= 8 && opc <= 11)) {        // MOV/ADD pc (no S): stays in ARM state
    load(RAX, opc == 4 ? src(rn) : o);
    if (opc == 4) alu(0, RAX, o);
    alu_ri(4, RAX, ~3u);
    exit_eax();
    return;
  }
  dp(opc, rd, src(rn), o, S);
}

const u8* Jit::compile(u32 va) {
  used_words_ = {};
  analyse(va);
  if (ins_.empty()) return nullptr;
  if (pos() + 64 * 1024 > kCodeSize) return nullptr;  // caller resets and retries
  slows_.clear();
  slows_.reserve(ins_.size() + 1);                    // references into slows_ stay valid
  hf_ = NoFlags;
  const u8* entry = p_;
  const u32 n = static_cast<u32>(ins_.size());
  std::vector<size_t> changed;
  if (check_) {
    const u8* h = host_ + (va - gran_base_);
    u32 o = 0;
    const u32 len = n * (thumb_ ? 2 : 4);
    b(0x48); b(0xB8); q(reinterpret_cast<u64>(h));     // mov rax, guest code
    while (o < len) {
      const bool half = len - o < 4;
      if (half) b(0x66);
      rm(0x81, 7, RAX, static_cast<s32>(o));            // cmp [rax+o], instruction
      if (half) { const u32 v = load_le16(h + o); b(v); b(v >> 8); } else d(load_le32(h + o));
      changed.push_back(jcc(CNE));
      o += half ? 2 : 4;
    }
  }
  if (const LoopKind kind = known_loop()) {            // worth a call only if there is enough left to do
    load(RAX, kind == CopyRow ? g(7) : g(2));
    if (kind != CopyBlock) alu(5, RAX, kind == CopyRow ? g(0) : g(12));
    alu_ri(7, RAX, kind == CopyBlock ? 128 : 12);
    const size_t few = jcc(CL);
    mov_ri(RAX, kind);
    call_to(loop_);
    bind(few);
  }
  alu_ri(5, kLeft, n);
  const size_t noroom = jcc(CL);
  for (cur_ = 0; cur_ < n; ++cur_) {
    const Insn& in = ins_[cur_];
    if (in.f.opaque) interpret();
    else if (thumb_) thumb(in.op);
    else arm(in.op);
  }
  if (!ins_.back().f.end) exit_const(key_of(ins_.back().pc + (thumb_ ? 2 : 4)));
  for (const Slow& s : slows_) {
    for (size_t f : s.from) bind(f);
    mov_ri(RAX, s.op);
    mov_ri(RCX, s.pc);
    mov_ri(RDX, s.rem);
    call_to(slow_);
    if (!(s.rem >> 31)) jmp_to(base_ + s.back);
  }
  bind(noroom);
  alu_ri(0, kLeft, n);
  mov_ri(RAX, key_of(va));
  mov_ri(RDX, kNoRoom);
  jmp_to(exit_);
  if (!changed.empty()) {
    for (size_t f : changed) bind(f);
    mov_ri(RAX, key_of(va));
    mov_ri(RDX, kStale);
    jmp_to(exit_);
  }
  while (pos() & 15) b(0xCC);
  ++n_blocks_;
  return entry;
}

void Jit::emit_thunks() {
  auto spill = [&](bool st) {
    for (u32 r = 0; r < 14; ++r)
      if (kHostOf[r] >= 0) rm(st ? 0x89 : 0x8B, kHostOf[r], kCpu, goff(r));
    rm(st ? 0x89 : 0x8B, kFlags, kCpu, off(c.jit_flags_));
    rm(st ? 0x89 : 0x8B, kLeft, kCpu, off(c.jit_left_));
  };
  enter_ = p_;                                        // void enter(Arm926*, code)
  b(0x53); b(0x55); b(0x41); b(0x54); b(0x41); b(0x55); b(0x41); b(0x56); b(0x41); b(0x57);  // push rbx rbp r12-r15
  b(0x48); b(0x83); b(0xEC); b(8);
  rr(0x89, RDI, RBP, true);
  rr(0x89, RSI, RAX, true);
  spill(false);
  b(0xFF); b(0xE0);                                   // jmp rax
  exit_nolink_ = p_;                                  // eax = next pc | T
  alu_rr(6, RDX, RDX);
  exit_ = p_;                                         // ... edx = link site
  spill(true);
  rm(0x89, RAX, kCpu, off(c.jit_pc_));
  rm(0x89, RDX, kCpu, off(c.jit_site_));
  const u8* leave = p_;
  b(0x48); b(0x83); b(0xC4); b(8);
  b(0x41); b(0x5F); b(0x41); b(0x5E); b(0x41); b(0x5D); b(0x41); b(0x5C); b(0x5D); b(0x5B); b(0xC3);
  slow_ = p_;                                         // eax = instruction, ecx = pc | T, edx = instructions left in the block
  b(0x48); b(0x83); b(0xEC); b(8);
  spill(true);
  rr(0x89, RBP, RDI, true);
  mov_rr(RSI, RAX);
  b(0x48); b(0xB8); q(reinterpret_cast<u64>(&Jit::exec_slow));
  b(0xFF); b(0xD0);
  b(0x48); b(0x83); b(0xC4); b(8);
  b(0x85); b(0xC0);
  const size_t out = jcc(CNE);
  spill(false);
  b(0xC3);
  bind(out);
  b(0x48); b(0x83); b(0xC4); b(8);                    // drop the return address
  jmp_to(leave);
  while (pos() & 15) b(0xCC);
  loop_ = p_;                                         // eax = LoopKind
  b(0x48); b(0x83); b(0xEC); b(8);
  spill(true);
  rr(0x89, RBP, RDI, true);
  mov_rr(RSI, RAX);
  b(0x48); b(0xB8); q(reinterpret_cast<u64>(&Jit::run_loop));
  b(0xFF); b(0xD0);
  spill(false);
  b(0x48); b(0x83); b(0xC4); b(8);
  b(0xC3);
  while (pos() & 15) b(0xCC);
}

// The firmware's copy and fill loops, recognised by their exact code (docs/jit.md "Known loops").
Jit::LoopKind Jit::known_loop() const {
  static constexpr u32 kCopyRow[] = {0xE1500007, 0xB4952004, 0xB2841004, 0xB5842000, 0xB1A04001, 0xB2800001, 0xBAFFFFF8};
  static constexpr u32 kFillRow[] = {0xE15C0002, 0xD28CC001, 0xD4801004, 0xDAFFFFFB};
  static constexpr u32 kCopyBlock[] = {0x28B15018, 0x28A05018, 0x28B15018, 0x28A05018, 0x22522020, 0x2AFFFFF9};
  if (thumb_ || check_ || strict_) return NoLoop;
  auto same = [&](const u32* w, size_t n) {
    if (ins_.size() != n) return false;
    for (size_t i = 0; i < n; ++i) if (ins_[i].op != w[i]) return false;
    return true;
  };
  if (same(kCopyRow, 7)) return CopyRow;
  if (same(kFillRow, 4)) return FillRow;
  if (same(kCopyBlock, 6)) return CopyBlock;
  return NoLoop;
}

// Called at the head of a known loop: does as many whole passes as possible at once, counting their instructions, and leaves everything as
// if they had been executed one by one. It stops before the budget, a page end or a page without a direct pointer; the translated
// code continues from there (and always does the last pass, which sets the flags).
void Jit::run_loop(Arm926* c, u32 kind) noexcept {
  u32* r = c->r_;
  auto ptr = [&](const Arm926::JitTlb (&t)[2][Arm926::kTlbSize], u32 va) -> u8* {
    const auto& e = t[c->user_][(va >> 12) & (Arm926::kTlbSize - 1)];
    return e.tag == (va & ~0xFFFu) ? reinterpret_cast<u8*>(e.add + va) : nullptr;
  };
  auto room = [](u32 va) { return 0x1000u - (va & 0xFFF); };
  // Forward copy with the guest's own order: overlapping ranges must repeat words as the loop would.
  auto copy = [](u8* d, const u8* s, u32 n, u32 unit) {
    if (d + n <= s || s + n <= d) { std::memcpy(d, s, n); return; }
    for (u32 i = 0; i < n; i += unit) { u8 t[16]; std::memcpy(t, s + i, unit); std::memcpy(d + i, t, unit); }
  };
  if (c->jit_left_ <= 0) return;
  const u32 left = static_cast<u32>(c->jit_left_);
  if (kind == CopyRow) {         // while (r0 < r7) { *r4++ = *r5++; ++r0; }  r2 = the word, r1 = r4
    if (static_cast<s32>(r[0]) >= static_cast<s32>(r[7]) || ((r[4] | r[5]) & 3)) return;
    const u32 n = std::min({r[7] - r[0], left / 7, room(r[4]) / 4, room(r[5]) / 4});
    const u8* s = ptr(c->jit_rd_, r[5]);
    u8* d = ptr(c->jit_wr_, r[4]);
    if (!n || !s || !d) return;
    copy(d, s, n * 4, 4);
    r[2] = load_le32(d + n * 4 - 4);
    r[0] += n; r[4] += n * 4; r[5] += n * 4; r[1] = r[4];
    c->jit_left_ -= static_cast<s32>(n * 7);
  } else if (kind == FillRow) {  // while (r12 <= r2) { ++r12; *r0++ = r1; }
    if (static_cast<s32>(r[12]) >= static_cast<s32>(r[2]) || (r[0] & 3)) return;
    const u32 n = std::min({r[2] - r[12], left / 4, room(r[0]) / 4});
    u8* d = ptr(c->jit_wr_, r[0]);
    if (!n || !d) return;
    for (u32 i = 0; i < n; ++i) store_le32(d + i * 4, r[1]);
    r[12] += n; r[0] += n * 4;
    c->jit_left_ -= static_cast<s32>(n * 4);
  } else {                       // while (carry) { 32 bytes from r1 to r0 in two LDM/STM {r3,r4,r12,lr}; carry = r2 >= 32; r2 -= 32; }
    if ((c->jit_flags_ & kHC) || ((r[0] | r[1]) & 3)) return;  // kHC is the inverted carry
    const u32 n = std::min({r[2] / 32, left / 6, room(r[0]) / 32, room(r[1]) / 32});
    const u8* s = ptr(c->jit_rd_, r[1]);
    u8* d = ptr(c->jit_wr_, r[0]);
    if (!n || !s || !d) return;
    copy(d, s, n * 32, 16);
    const u8* e = d + n * 32 - 16;
    r[3] = load_le32(e); r[4] = load_le32(e + 4); r[12] = load_le32(e + 8); r[14] = load_le32(e + 12);
    r[0] += n * 32; r[1] += n * 32; r[2] -= n * 32;
    c->jit_left_ -= static_cast<s32>(n * 6);
  }
}

// One instruction through the interpreter, called from generated code. Returns nonzero if the generated code must not go on.
int Jit::exec_slow(Arm926* c, u32 op, u32 rem, u32 key) noexcept {
  const bool th = key & 1, end = rem >> 31;
  const u32 pc = key & ~1u, next = pc + (th ? 2 : 4);
  rem &= 0x7FFFFFFFu;
  Jit& j = *c->jit_;
  ++j.n_slow_;
  if (j.stats_) ++j.slow_hist_[pc];
  c->cpsr_ = (c->cpsr_ & 0x0FFFFFFFu & ~PSR_T) | unpack_flags(c->jit_flags_) | (th ? PSR_T : 0);
  c->icount_ = c->jit_limit_ - static_cast<u64>(c->jit_left_) - rem;
  c->pc_ = pc;
  c->npc_ = next;
  c->r_[15] = pc + (th ? 4 : 8);
  bool exc = true;
  const bool user = c->user_;
  try {
    if (th) c->exec_thumb(op); else c->exec_arm(op);
    exc = false;
  } catch (const Arm926::DataAbortEx&) {
    c->enter_exception(Exc::DataAbort, pc + 8);
  } catch (const Arm926::PrefetchAbortEx&) {
    c->enter_exception(Exc::PrefetchAbort, pc + 4);
  } catch (const Arm926::UndefinedEx&) {
    c->enter_exception(Exc::Undef, next);
  }
  c->pc_ = c->npc_;
  if (exc || end || c->npc_ != next || c->jit_exit_ || c->stop_req_ || c->halted_ || c->pipe_skew_ || user != c->user_ ||
      ((c->cpsr_ & PSR_T) != 0) != th || (c->irq_ && !(c->cpsr_ & PSR_I)) || (c->fiq_ && !(c->cpsr_ & PSR_F))) {
    c->jit_left_ += static_cast<s32>(rem);
    c->jit_site_ = 0;
    c->jit_pc_ = 2;  // state is already in place
    return 1;
  }
  c->jit_flags_ = pack_flags(c->cpsr_);
  return 0;
}

const u8* Jit::lookup() {
  const u32 pc = c.pc_, t = (c.cpsr_ & PSR_T) ? 1 : 0, key = pc | t;
  auto& e = c.jit_jump_[c.user_][(key >> 1) & (Arm926::kJumpSize - 1)];
  if (e.key == key) return e.code;
  if (hooked(pc)) return nullptr;
  Arm926::TlbEntry* te;
  try {
    te = c.tlb_find(c.itlb_, pc, Access::Fetch, c.user_);
  } catch (const Arm926::PrefetchAbortEx&) {
    return nullptr;  // the interpreter takes the abort
  }
  const u32 pa = te->pa_base + (pc & 0xFFF);
  const u64 bkey = (static_cast<u64>((pa & ~0xFFFu) | (c.user_ ? 1 : 0)) << 32) | key;
  auto it = blocks_.find(bkey);
  const u8* code;
  if (it != blocks_.end()) {
    code = it->second.code;
  } else {
    u8& heat = heat_[((pc >> 1) ^ (pc >> 17)) & (kHeatSize - 1)];
    if (heat + 1u < threshold_) { ++heat; return nullptr; }
    const u8* host = c.bus_.host_ptr(pa & ~0xFFFu);
    if (!host) return nullptr;
    // Code that keeps changing (docs/jit.md "Changed often"): only worth compiling once it has run for a while.
    auto ch = churn_.find(pa >> 12);
    if (ch != churn_.end() && ch->second.invals > 200 && ++ch->second.visits < 100) return nullptr;
    check_ = ch != churn_.end() && ch->second.check;
    thumb_ = t;
    user_ = c.user_;
    gran_mask_ = te->smask ? ~0x3FFu : ~0xFFFu;
    gran_base_ = pc & gran_mask_;
    host_ = host + (gran_base_ & 0xFFF);
    code = compile(pc);
    if (!code && !ins_.empty()) { reset(); code = compile(pc); }
    if (!code) return nullptr;
    Block& bl = blocks_[bkey];
    bl.code = code;
    if (check_) {
      bl.guest = host + (pc & 0xFFF);
      bl.src.assign(bl.guest, bl.guest + ins_.size() * (t ? 2 : 4));
    } else {
      Page& pg = pages_[pa >> 12];
      for (size_t i = 0; i < pg.words.size(); ++i) pg.words[i] |= used_words_[i];
      pg.keys.push_back(bkey);
    }
    if (!check_ && c.bus_.host_ptr_w(pa)) {  // from now on writes to this page are watched
      c.bus_.protect_page(pa);
      for (u32 i = 0; i < Arm926::kTlbSize; ++i)
        if (c.dtlb_[i].pa_base == (pa & ~0xFFFu)) {
          c.dtlb_[i].host_w = nullptr;
          c.jit_wr_[0][i].tag = c.jit_wr_[1][i].tag = 0xFFFFFFFFu;
        }
    }
  }
  if (e.key == 2) jump_used_.push_back(&e);
  e.key = key;
  e.code = code;
  const u32 mva = c.to_mva(pc);
  if (te->size > 12) jump_sections_[mva >> 20] = 1; else jump_pages_[(mva >> 12) & 4095] = 1;
  jump_domains_ |= 3u << ((te->fsr_perm >> 4) * 2);
  return code;
}

// The last exit left through an unlinked direct jump: point it at the target if that exists now.
void Jit::link() {
  const u32 site = c.jit_site_;
  const u64 gen = n_reset_ + n_inval_;
  const u8* code = lookup();
  if (code && gen == n_reset_ + n_inval_) patch(site, static_cast<size_t>(code - base_));
}

// A self-checking block found other instructions in memory than it was made from: forget it, unless its key already has a newer one.
void Jit::stale() {
  const u32 pc = c.pc_, key = pc | ((c.cpsr_ & PSR_T) ? 1 : 0);
  Arm926::TlbEntry* te;
  try { te = c.tlb_find(c.itlb_, pc, Access::Fetch, c.user_); } catch (const Arm926::PrefetchAbortEx&) { return; }
  const u64 bkey = (static_cast<u64>((te->pa_base & ~0xFFFu) | (c.user_ ? 1 : 0)) << 32) | key;
  auto it = blocks_.find(bkey);
  if (it == blocks_.end() || !it->second.guest || !std::memcmp(it->second.guest, it->second.src.data(), it->second.src.size())) return;
  blocks_.erase(it);
  drop_jumps({bkey});
  ++n_inval_;
  Churn& ch = churn_[te->pa_base >> 12];
  ++ch.invals;
  ch.visits = 0;
}

void Jit::reset() {
  ++n_reset_;
  for (auto& kv : pages_) c.bus_.unprotect_page(kv.first << 12);
  pages_.clear();
  blocks_.clear();
  p_ = start_;
  clear_jumps();
  refresh_write_pointers();
}

// A write is about to hit a watched page.
void Jit::written(u32 pa, u32 len) {
  ++n_watch_;
  auto it = pages_.find(pa >> 12);
  if (it != pages_.end()) {
    const u32 a = (pa & 0xFFF) >> 2, z = std::min(1023u, ((pa & 0xFFF) + len - 1) >> 2);
    bool hit = false;
    for (u32 k = a; k <= z; ++k) hit |= (it->second.words[k >> 6] >> (k & 63)) & 1;
    Churn& cn = churn_[pa >> 12];
    if (!hit) {
      if (++cn.data < kDataWrites) return;
      cn.check = true;
    }
    for (u64 k : it->second.keys) blocks_.erase(k);
    drop_jumps(it->second.keys);
    pages_.erase(it);
    ++n_inval_;
    if (hit) { ++cn.invals; cn.visits = 0; }
  }
  c.bus_.unprotect_page(pa);
  refresh_write_pointers();
}

// ---- Arm926 glue -------------------------------------------------------------------------------

bool Arm926::jit_available() { return true; }
void Arm926::JitDeleter::operator()(Jit* j) const { delete j; }
void Arm926::jit_reset() { jit_->reset(); }
void Arm926::jit_jumps_changed(u32 mva, bool all) { jit_->jumps_changed(mva, all); }
void Arm926::jit_domains_changed(u32 diff) { jit_->domains_changed(diff); }
std::string Arm926::jit_stats() const { return jit_ ? jit_->stats() : "JIT: off"; }

void Arm926::set_jit(bool on) {
  if (on == jit_enabled()) return;
  if (on) {
    jit_.reset(new Jit(*this));
    if (!jit_->ok()) jit_.reset();
  } else {
    jit_.reset();
  }
  flush_tlb();
}

void Arm926::run_jit(u64 limit) {
  Jit& j = *jit_;
  while (icount_ < limit && !stop_req_) {
    if (TAURUS_UNLIKELY(irq_ | fiq_)) take_interrupt();
    if (TAURUS_UNLIKELY(halted_ | stop_req_)) return;
    const u8* code = TAURUS_UNLIKELY(pipe_skew_) ? nullptr : j.lookup();
    if (!code) { run_interp<true>(limit); continue; }
    // PC history: compiled code only records where it was entered. The odd entry marks that, and keeps a history of 64 equal PCs
    // meaning what the machine takes it for (a `b .`, which is always interpreted).
    ring_[icount_ & 63] = pc_;
    ring_[(icount_ + 1) & 63] = pc_ | 1;
    jit_limit_ = limit;
    jit_left_ = static_cast<s32>(limit - icount_);
    jit_flags_ = pack_flags(cpsr_);
    jit_exit_ = false;
    ++j.n_enter_;
    j.enter(code);
    icount_ = limit - static_cast<u64>(jit_left_);
    if (jit_pc_ != 2) {
      cpsr_ = (cpsr_ & 0x0FFFFFFFu) | unpack_flags(jit_flags_);
      set_pc(jit_pc_);
      if (jit_site_ == Jit::kNoRoom) run_interp<false>(limit);  // the next block does not fit in the budget
      else if (jit_site_ == Jit::kStale) j.stale();
      else if (jit_site_) j.link();
    }
  }
}

#else  // no JIT on this host

class Jit {};
bool Arm926::jit_available() { return false; }
void Arm926::JitDeleter::operator()(Jit* j) const { delete j; }
void Arm926::jit_reset() {}
void Arm926::jit_jumps_changed(u32, bool) {}
void Arm926::jit_domains_changed(u32) {}
std::string Arm926::jit_stats() const { return "JIT: not available on this host"; }
void Arm926::set_jit(bool) {}
void Arm926::run_jit(u64 limit) { run_interp<false>(limit); }

#endif

}  // namespace taurus
