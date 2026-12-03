#pragma once
#include "common/types.h"
#if defined(_MSC_VER)
#include <intrin.h>
#endif

namespace taurus {

inline constexpr u32 rotr32(u32 v, unsigned n) {
  n &= 31;
  return n ? (v >> n) | (v << (32 - n)) : v;
}
inline constexpr u32 rotl32(u32 v, unsigned n) { return rotr32(v, (32 - (n & 31)) & 31); }

// Bit n of v (0/1).
inline constexpr u32 bit(u32 v, unsigned n) { return (v >> n) & 1u; }
// Bits hi..lo of v, right aligned.
inline constexpr u32 bits(u32 v, unsigned hi, unsigned lo) {
  return (v >> lo) & (hi - lo >= 31 ? 0xFFFFFFFFu : ((1u << (hi - lo + 1)) - 1u));
}
// Sign extend the low `nbits` of v.
inline constexpr s32 sext(u32 v, unsigned nbits) {
  return static_cast<s32>(v << (32 - nbits)) >> (32 - nbits);
}

inline unsigned clz32(u32 v) {
  if (v == 0) return 32;
#if defined(_MSC_VER)
  unsigned long idx;
  _BitScanReverse(&idx, v);
  return 31u - static_cast<unsigned>(idx);
#elif defined(__GNUC__) || defined(__clang__)
  return static_cast<unsigned>(__builtin_clz(v));
#else
  unsigned n = 0;
  while (!(v & 0x80000000u)) { v <<= 1; ++n; }
  return n;
#endif
}

inline unsigned ctz32(u32 v) {
  if (v == 0) return 32;
#if defined(_MSC_VER)
  unsigned long idx;
  _BitScanForward(&idx, v);
  return static_cast<unsigned>(idx);
#elif defined(__GNUC__) || defined(__clang__)
  return static_cast<unsigned>(__builtin_ctz(v));
#else
  unsigned n = 0;
  while (!(v & 1)) { v >>= 1; ++n; }
  return n;
#endif
}

// Little-endian memory access helpers (compile to single loads on LE hosts).
inline u16 load_le16(const u8* p) { return static_cast<u16>(p[0] | (p[1] << 8)); }
inline u32 load_le32(const u8* p) {
  return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) | (static_cast<u32>(p[2]) << 16) |
         (static_cast<u32>(p[3]) << 24);
}
inline void store_le16(u8* p, u16 v) { p[0] = static_cast<u8>(v); p[1] = static_cast<u8>(v >> 8); }
inline void store_le32(u8* p, u32 v) {
  p[0] = static_cast<u8>(v); p[1] = static_cast<u8>(v >> 8);
  p[2] = static_cast<u8>(v >> 16); p[3] = static_cast<u8>(v >> 24);
}

}  // namespace taurus
