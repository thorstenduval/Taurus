#include "hw/intc.h"

#include "common/log.h"
#include <cstdio>
#include <cstdlib>

namespace taurus {

bool Intc::irq_line() const {
  if (stored(kBase + 0x90) != 0) return false;
  for (u32 i = 0; i < kSources; ++i)
    if (en_[i] && pend_[i]) return true;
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
  pend_[n] = true;
  update();
}

u32 Intc::read(u32 addr, int size) {
  u32 off = addr - kBase;
  if (off == 0x08) {
    for (u32 i = 0; i < kSources; ++i)
      if (en_[i] && pend_[i]) {
        if (getenv("TAURUS_INTLOG")) printf("INTC ack %u\n", i);
        pend_[i] = false;  // reading the number acknowledges it
        update();
        return i;
      }
    return 0xFFFFFFFFu;
  }
  if (off == 0x24) return sel_ < kSources ? cfg_[sel_] : 0;
  if (off == 0x2C) return sel_ < kSources && pend_[sel_] ? 1 : 0;
  return UnknownDevice::read(addr, size);
}

void Intc::write(u32 addr, u32 val, int size) {
  u32 off = addr - kBase;
  switch (off) {
    case 0x0C: if (val < kSources) en_[val] = true; if (getenv("TAURUS_INTLOG")) printf("INTC enable %u\n", val); update(); break;
    case 0x10:
      if (getenv("TAURUS_INTLOG")) printf("INTC disable %x\n", val);
      if (val == 0xFFFFFFFFu) for (bool& e : en_) e = false;
      else if (val < kSources) en_[val] = false;
      update();
      break;
    case 0x20: sel_ = val; break;
    case 0x24: if (sel_ < kSources) cfg_[sel_] = val; break;
    default: break;
  }
  UnknownDevice::write(addr, val, size);
  if (off == 0x90) update();
}

}  // namespace taurus
