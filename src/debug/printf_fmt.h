#pragma once
// printf formatter for firmware log hooks. Arguments follow the ARM AAPCS: the first four words travel in
// r0-r3 (r0 is the format string and is skipped by starting at register 1), the rest on the stack; 64-bit
// values (doubles, %lld) use an even register pair / an 8-byte aligned stack slot.
#include <functional>
#include <string>

#include "common/types.h"

namespace taurus {
namespace dbg {

class ArgStream {
 public:
  // regs: r0..r3, first_reg: index of the first variadic register (1 when r0 is the format).
  // stack: reads the 32-bit word at the given byte offset from the caller's SP.
  ArgStream(const u32 regs[4], int first_reg, std::function<u32(u32)> stack)
      : reg_idx_(first_reg), stack_(std::move(stack)) {
    for (int i = 0; i < 4; ++i) regs_[i] = regs[i];
  }
  u32 next32() {
    if (reg_idx_ < 4) return regs_[reg_idx_++];
    u32 v = stack_(stack_off_);
    stack_off_ += 4;
    return v;
  }
  u64 next64() {
    if (reg_idx_ < 4) {
      if (reg_idx_ & 1) ++reg_idx_;  // skip to an even register
      if (reg_idx_ < 4) {
        u64 lo = regs_[reg_idx_], hi = regs_[reg_idx_ + 1];
        reg_idx_ += 2;
        return lo | (hi << 32);
      }
    }
    stack_off_ = (stack_off_ + 7) & ~7u;
    u64 lo = stack_(stack_off_), hi = stack_(stack_off_ + 4);
    stack_off_ += 8;
    return lo | (hi << 32);
  }

 private:
  u32 regs_[4];
  int reg_idx_;
  u32 stack_off_ = 0;
  std::function<u32(u32)> stack_;
};

// Formats `fmt`. `read_str` returns the NUL terminated string at a guest address (for %s).
std::string format_printf(const std::string& fmt, ArgStream& args, const std::function<std::string(u32)>& read_str);

}  // namespace dbg
}  // namespace taurus
