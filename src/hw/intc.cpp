#include "hw/intc.h"

#include "common/env.h"
#include "common/log.h"
#include <cstdio>
#include <cstdlib>

namespace taurus {

bool Intc::irq_line() const {
  if (mask_depth_ != 0) return false;
  for (u32 w = 0; w < kSources / 64; ++w)
    if (en_[w] & pend_[w]) return true;
  return false;
}

void Intc::update() {
  bool l = irq_line();
  if (l != line_) {
    line_ = l;
    if (on_irq_line) on_irq_line(l);
  }
}

void Intc::raise(u32 n) {
  if (n >= kSources) return;
  set(pend_, n, true);
  update();
}

u32 Intc::read(u32 addr, int size) {
  u32 off = addr - kBase;
  if (off == 0x08) {
    for (u32 i = 0; i < kSources; ++i)
      if (enabled(i) && pending(i)) {
        if (TAURUS_ENV("TAURUS_INTLOG")) printf("INTC ack %u\n", i);
        set(pend_, i, false);  // reading the number acknowledges it
        update();
        return i;
      }
    return 0xFFFFFFFFu;
  }
  if (off == 0x90) return mask_depth_;
  if (off == 0x24) return sel_ < kSources ? cfg_[sel_] : 0;
  if (off == 0x2C) return pending(sel_) ? 1 : 0;
  return UnknownDevice::read(addr, size);
}

void Intc::write(u32 addr, u32 val, int size) {
  u32 off = addr - kBase;
  switch (off) {
    case 0x0C: if (val < kSources) set(en_, val, true); if (TAURUS_ENV("TAURUS_INTLOG")) printf("INTC enable %u\n", val); update(); break;
    case 0x10:
      if (TAURUS_ENV("TAURUS_INTLOG")) printf("INTC disable %x\n", val);
      if (val == 0xFFFFFFFFu) for (u64& e : en_) e = 0;
      else if (val < kSources) set(en_, val, false);
      update();
      break;
    case 0x20: sel_ = val; break;
    case 0x24: if (sel_ < kSources) cfg_[sel_] = val; break;
    case 0x88: if (val) ++mask_depth_; break;
    case 0x8C: if (val && mask_depth_) --mask_depth_; break;
    case 0x90: mask_depth_ = val; break;
    default: break;
  }
  UnknownDevice::write(addr, val, size);
  if (off >= 0x88 && off <= 0x90) update();
}

}  // namespace taurus
