// MMU: software TLB, ARMv5 two-level table walk, FCSE, fault reporting.
#include "common/log.h"
#include "cpu/mem_inline.h"

namespace taurus {

void Arm926::flush_tlb() {
  if (++tlb_epoch_n_ >= 0xFFF) {  // epoch space exhausted: really clear (epoch 0xFFF is never used, so tag 0xFFFFFFFF stays invalid)
    for (auto& e : itlb_) e = TlbEntry();
    for (auto& e : dtlb_) e = TlbEntry();
    tlb_epoch_n_ = 0;
  }
  tlb_epoch_ = tlb_epoch_n_ << 20;
  fetch_vpn_ = 0xFFFFFFFFu;
  if (jit_) {
    for (u32 i = 0; i < kTlbSize; ++i) jit_tlb_drop(i);
    jit_jumps_changed(0, true);
  }
}

void Arm926::flush_tlb_mva(u32 mva) {
  if (fcse_) { flush_tlb(); return; }
  auto hit = [&](const TlbEntry& e) { return (((e.tag & 0xFFFFFu) ^ (mva >> 12)) >> (e.size - 12)) == 0; };
  for (u32 i = 0; i < kTlbSize; ++i) {
    if (hit(itlb_[i])) itlb_[i].tag = 0xFFFFFFFFu;
    if (hit(dtlb_[i])) { dtlb_[i].tag = 0xFFFFFFFFu; jit_tlb_drop(i); }
  }
  fetch_vpn_ = 0xFFFFFFFFu;
  if (jit_) jit_jumps_changed(mva, false);
}

void Arm926::write_dacr(u32 v) {
  u32 diff = dacr_ ^ v;
  dacr_ = v;
  if (!diff) return;
  auto hit = [&](const TlbEntry& e) { return (diff >> ((e.fsr_perm >> 4) * 2)) & 3; };
  for (u32 i = 0; i < kTlbSize; ++i) {
    if (hit(itlb_[i])) itlb_[i].tag = 0xFFFFFFFFu;
    if (hit(dtlb_[i])) { dtlb_[i].tag = 0xFFFFFFFFu; jit_tlb_drop(i); }
  }
  fetch_vpn_ = 0xFFFFFFFFu;
  if (jit_) jit_domains_changed(diff);
}

void Arm926::jit_tlb_fill(u32 i, u32 va, u32 mva) {
  jit_tlb_drop(i);
  const TlbEntry& e = dtlb_[i];
  if (e.smask || va != mva || !e.host_r) return;
  const u32 page = va & ~0xFFFu;
  auto set = [&](JitTlb& t, u8* host) { t.tag = page; t.add = reinterpret_cast<u64>(host) - page; };
  if (e.perm & 1) set(jit_rd_[0][i], e.host_r);
  if (e.perm & 4) set(jit_rd_[1][i], e.host_r);
  if (e.host_w && (e.perm & 2)) set(jit_wr_[0][i], e.host_w);
  if (e.host_w && (e.perm & 8)) set(jit_wr_[1][i], e.host_w);
}

u8 Arm926::ap_perm(u32 ap) const {
  switch (ap) {
    case 0: {
      bool s = c1_ & (1u << 8), r = c1_ & (1u << 9);
      if (s && !r) return 1;   // privileged read only
      if (!s && r) return 5;   // read only for everyone
      return 0;
    }
    case 1: return 3;          // privileged RW
    case 2: return 7;          // privileged RW, user read
    default: return 15;
  }
}

Arm926::Walk Arm926::walk(u32 mva) {
  Walk w;
  u32 d1 = bus_.read32((ttbr_ & 0xFFFFC000u) | ((mva >> 20) << 2));
  u32 type = d1 & 3;
  if (type == 0) { w.fsr = 0x5; return w; }
  const bool sect = type == 2;
  u32 dom = (d1 >> 5) & 15;
  u32 dacc = (dacr_ >> (dom * 2)) & 3;
  if (dacc == 0 || dacc == 2) { w.fsr = (sect ? 0x9u : 0xBu) | (dom << 4); return w; }
  TlbEntry& e = w.e;
  e.fsr_perm = static_cast<u8>((sect ? 0xDu : 0xFu) | (dom << 4));
  auto perm_of = [&](u32 ap) -> u8 { return dacc == 3 ? 15 : ap_perm(ap); };
  if (sect) {
    e.pa_base = (d1 & 0xFFF00000u) | (mva & 0x000FF000u);
    e.size = 20;
    e.perm = perm_of((d1 >> 10) & 3);
    w.ok = true;
    return w;
  }
  u32 l2 = type == 1 ? ((d1 & 0xFFFFFC00u) | (((mva >> 12) & 0xFF) << 2))
                     : ((d1 & 0xFFFFF000u) | (((mva >> 10) & 0x3FF) << 2));
  u32 d2 = bus_.read32(l2);
  u32 tfault = 0x7u | (dom << 4);
  switch (d2 & 3) {
    case 0:
      w.fsr = tfault;
      return w;
    case 1:  // large page, subpage AP by VA[15:14]
      e.pa_base = (d2 & 0xFFFF0000u) | (mva & 0xF000u);
      e.size = 16;
      e.perm = perm_of((d2 >> (4 + 2 * ((mva >> 14) & 3))) & 3);
      break;
    case 2: {  // small page, four 1 KB subpages
      e.pa_base = d2 & 0xFFFFF000u;
      u32 k = (mva >> 10) & 3;
      u32 ap[4] = {(d2 >> 4) & 3, (d2 >> 6) & 3, (d2 >> 8) & 3, (d2 >> 10) & 3};
      if (ap[0] == ap[1] && ap[1] == ap[2] && ap[2] == ap[3]) {
        e.perm = perm_of(ap[0]);
      } else {
        e.smask = 3;
        e.sub = static_cast<u8>(k);
        e.perm = perm_of(ap[k]);
      }
      break;
    }
    default: {  // tiny page (fine tables only)
      if (type == 1) { w.fsr = tfault; return w; }
      u32 k = (mva >> 10) & 3;
      e.pa_base = (d2 & 0xFFFFFC00u) - (k << 10);
      e.smask = 3;
      e.sub = static_cast<u8>(k);
      e.perm = perm_of((d2 >> 4) & 3);
      break;
    }
  }
  w.ok = true;
  return w;
}

void Arm926::data_abort(u32 fsr, u32 mva) {
  dfsr_ = fsr;
  far_ = mva;
  TLOG(log::Cat::mmu, log::Level::Debug, "data abort fsr=0x%x far=0x%08x pc=0x%08x", fsr, mva, pc_);
  throw DataAbortEx{};
}

void Arm926::prefetch_abort(u32 fsr) {
  ifsr_ = fsr;
  TLOG(log::Cat::mmu, log::Level::Debug, "prefetch abort fsr=0x%x pc=0x%08x", fsr, pc_);
  throw PrefetchAbortEx{};
}

Arm926::TlbEntry* Arm926::tlb_miss(TlbEntry* tlb, u32 va, u32 mva, Access a, bool user) {
  TlbEntry* slot = &tlb[(mva >> 12) & (kTlbSize - 1)];
  auto fault = [&](u32 fsr) {
    if (a == Access::Fetch) prefetch_abort(fsr);
    else data_abort(fsr, mva);
  };
  if (!mmu_on_) {
    TlbEntry e;
    e.tag = (mva >> 12) | tlb_epoch_;
    e.pa_base = mva & ~0xFFFu;
    e.perm = 15;
    e.host_r = bus_.host_ptr(e.pa_base);
    e.host_w = bus_.host_ptr_w(e.pa_base);
    *slot = e;
    if (jit_ && tlb == dtlb_) jit_tlb_fill(static_cast<u32>(slot - dtlb_), va, mva);
    return slot;
  }
  Walk w = walk(mva);
  if (!w.ok) fault(w.fsr);
  w.e.tag = (mva >> 12) | tlb_epoch_;
  if (w.e.smask == 0) {
    w.e.host_r = bus_.host_ptr(w.e.pa_base);
    w.e.host_w = bus_.host_ptr_w(w.e.pa_base);
  }
  *slot = w.e;
  if (jit_ && tlb == dtlb_) jit_tlb_fill(static_cast<u32>(slot - dtlb_), va, mva);
  u32 need = a == Access::Write ? (user ? 8u : 2u) : (user ? 4u : 1u);
  if (!(slot->perm & need)) fault(slot->fsr_perm);
  return slot;
}

bool Arm926::translate(u32 va, u32& pa, Access a, bool user) {
  if (!mmu_on_) { pa = va; return true; }
  u32 mva = to_mva(va);
  Walk w = walk(mva);
  if (!w.ok) return false;
  u32 need = a == Access::Write ? (user ? 8u : 2u) : (user ? 4u : 1u);
  if (!(w.e.perm & need)) return false;
  pa = w.e.pa_base + (mva & 0xFFF);
  return true;
}

}  // namespace taurus
