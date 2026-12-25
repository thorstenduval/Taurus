#pragma once
// Interrupt controller at 0x40000000 (register semantics inferred from the kernel driver, docs/kernel.md).
//   +0x04 enable  +0x08 read: lowest pending+enabled source (0xFFFFFFFF if none), reading acknowledges it
//   +0x0C write n: enable source n   +0x10 write n: disable source n (0xFFFFFFFF = all)
//   +0x20 select source   +0x24 config of selected   +0x2C status (pending) of selected
//   +0x88 write: mask all IRQs, nesting (depth + 1)   +0x8C write: undo one level (depth - 1)
//   +0x90 the depth: IRQs are held back while it is non-zero, writing 0 releases them. The kernel guards the scheduler
//   with +0x88 ... +0x90 = 0 and the interrupt handler runs between the same two writes.
// Everything else behaves as a stored register and is logged like the unknown-I/O stubs.
#include <functional>

#include "hw/unknown.h"

namespace taurus {

class Intc : public UnknownDevice {
 public:
  u32 mask_depth() const { return mask_depth_; }  // > 0: the kernel is in a critical section
  static constexpr u32 kBase = 0x40000000, kSources = 256;
  Intc() : UnknownDevice("intc-40000000") {}

  u32 read(u32 addr, int size) override;
  void write(u32 addr, u32 val, int size) override;

  // Device side: assert source n (edge: stays pending until the CPU acknowledges by reading +0x08).
  void raise(u32 n);
  bool irq_line() const;
  bool enabled(u32 n) const { return n < kSources && ((en_[n >> 6] >> (n & 63)) & 1); }
  bool pending(u32 n) const { return n < kSources && ((pend_[n >> 6] >> (n & 63)) & 1); }

  std::function<void(bool)> on_irq_line;  // called when the line level changes

 private:
  void update();
  static void set(u64* m, u32 n, bool v) { if (v) m[n >> 6] |= 1ull << (n & 63); else m[n >> 6] &= ~(1ull << (n & 63)); }
  u64 en_[kSources / 64] = {}, pend_[kSources / 64] = {};  // bit sets
  u32 cfg_[kSources] = {}, sel_ = 0;
  u32 mask_depth_ = 0;
  bool line_ = false;
};

}  // namespace taurus
