// Inline memory access paths of the CPU (included by the execution units).
#pragma once
#include "cpu/arm926.h"

namespace taurus {

inline Arm926::TlbEntry* Arm926::tlb_find(TlbEntry* tlb, u32 va, Access a, bool user) {
  u32 mva = to_mva(va);
  TlbEntry* e = &tlb[(mva >> 12) & (kTlbSize - 1)];
  u32 need = a == Access::Write ? (user ? 8u : 2u) : (user ? 4u : 1u);
  if (e->tag == ((mva >> 12) | tlb_epoch_) && ((mva >> 10) & e->smask) == e->sub && (e->perm & need)) return e;
  return tlb_miss(tlb, va, mva, a, user);
}

inline void Arm926::check_align(u32 va, u32 mask) {
  if ((va & mask) && align_chk_) data_abort(0x1, to_mva(va));
}

inline u8 Arm926::rd8(u32 va, bool fu) {
  TlbEntry* e = tlb_find(dtlb_, va, Access::Read, fu || user_);
  u32 off = va & 0xFFF;
  if (e->host_r) return e->host_r[off];
  return bus_.read8(e->pa_base + off);
}

inline u16 Arm926::rd16(u32 va, bool fu) {
  check_align(va, 1);
  va &= ~1u;
  TlbEntry* e = tlb_find(dtlb_, va, Access::Read, fu || user_);
  u32 off = va & 0xFFF;
  if (e->host_r) return load_le16(e->host_r + off);
  return bus_.read16(e->pa_base + off);
}

inline u32 Arm926::rd32(u32 va, bool fu) {
  check_align(va, 3);
  va &= ~3u;
  TlbEntry* e = tlb_find(dtlb_, va, Access::Read, fu || user_);
  u32 off = va & 0xFFF;
  if (e->host_r) return load_le32(e->host_r + off);
  return bus_.read32(e->pa_base + off);
}

inline u32 Arm926::ldr32(u32 va, bool fu) {
  u32 v = rd32(va, fu);
  return (va & 3) ? rotr32(v, (va & 3) * 8) : v;
}

inline void Arm926::wr8(u32 va, u8 v, bool fu) {
  TlbEntry* e = tlb_find(dtlb_, va, Access::Write, fu || user_);
  u32 off = va & 0xFFF;
  if (e->host_w) e->host_w[off] = v;
  else bus_.write8(e->pa_base + off, v);
}

inline void Arm926::wr16(u32 va, u16 v, bool fu) {
  check_align(va, 1);
  va &= ~1u;
  TlbEntry* e = tlb_find(dtlb_, va, Access::Write, fu || user_);
  u32 off = va & 0xFFF;
  if (e->host_w) store_le16(e->host_w + off, v);
  else bus_.write16(e->pa_base + off, v);
}

inline void Arm926::wr32(u32 va, u32 v, bool fu) {
  check_align(va, 3);
  va &= ~3u;
  TlbEntry* e = tlb_find(dtlb_, va, Access::Write, fu || user_);
  u32 off = va & 0xFFF;
  if (e->host_w) store_le32(e->host_w + off, v);
  else bus_.write32(e->pa_base + off, v);
}

inline u32 Arm926::fetch32(u32 va) {
  if ((va >> 12) == fetch_vpn_) return load_le32(fetch_host_ + (va & 0xFFF));
  TlbEntry* e = tlb_find(itlb_, va, Access::Fetch, user_);
  if (e->host_r && e->smask == 0) {
    fetch_vpn_ = va >> 12;
    fetch_host_ = e->host_r;
    return load_le32(fetch_host_ + (va & 0xFFF));
  }
  return bus_.read32(e->pa_base + (va & 0xFFF));
}

inline u32 Arm926::fetch16(u32 va) {
  if ((va >> 12) == fetch_vpn_) return load_le16(fetch_host_ + (va & 0xFFF));
  TlbEntry* e = tlb_find(itlb_, va, Access::Fetch, user_);
  if (e->host_r && e->smask == 0) {
    fetch_vpn_ = va >> 12;
    fetch_host_ = e->host_r;
    return load_le16(fetch_host_ + (va & 0xFFF));
  }
  return bus_.read16(e->pa_base + (va & 0xFFF));
}

}  // namespace taurus
