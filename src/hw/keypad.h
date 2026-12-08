#pragma once
// Keypad / power key input model (host side). UNVERIFIED against the firmware's driver: the key scan code of the
// Series 40 keyboard server (kernel "Keyboard server input_devices", GPIO IRQ 0xCD) has not been decoded yet, so the
// register view the guest sees is a best guess (see docs/kernel.md "Keypad"):
//   - every key change raises GPIO IRQ 0xCD and is recorded in a 32 bit state word (one bit per Key);
//   - the power key additionally sets bit 0 of the PEARL interrupt status register (reg 1), which is routed to the
//     secondary interrupt mux IRQ 0xD5 while it is not masked in PEARL reg 2.
// The state word is available through Keypad::state() for the (future) matrix register model.
#include <functional>

#include "common/types.h"

namespace taurus {

enum class Key : u8 {
  Power, SoftLeft, SoftRight, Call, End, Up, Down, Left, Right, Ok,
  Num0, Num1, Num2, Num3, Num4, Num5, Num6, Num7, Num8, Num9, Star, Hash, Clear,
  Raw0,  // Raw0 + n = matrix position n (row*4+col), 28 of them: for decoding experiments (--press rN)
  Count = Raw0 + 28
};

class Keypad {
 public:
  // Returns true when the state changed.
  bool set(Key k, bool down) {
    u64 bit = 1ull << static_cast<unsigned>(k);
    u64 n = down ? (state_ | bit) : (state_ & ~bit);
    if (n == state_) return false;
    state_ = n;
    if (on_change) on_change(k, down);
    return true;
  }
  bool down(Key k) const { return (state_ >> static_cast<unsigned>(k)) & 1; }
  u64 state() const { return state_; }
  void release_all() {
    for (unsigned i = 0; i < static_cast<unsigned>(Key::Count); ++i) set(static_cast<Key>(i), false);
  }

  std::function<void(Key, bool)> on_change;

 private:
  u64 state_ = 0;
};

}  // namespace taurus
