#include "hw/unknown.h"

#include "common/log.h"

namespace taurus {

u32 UnknownDevice::read(u32 addr, int size) {
  ++nreads_;
  u32 word = addr & ~3u;
  u32 v;
  auto fx = fixed_.find(word);
  auto fn = fn_.find(word);
  auto st = regs_.find(word);
  u32 stored = st == regs_.end() ? 0 : st->second;
  if (fx != fixed_.end()) v = fx->second;
  else if (fn != fn_.end()) v = fn->second(stored);
  else v = stored;
  if (size == 1) v = (v >> ((addr & 3) * 8)) & 0xFF;
  else if (size == 2) v = (v >> ((addr & 2) * 8)) & 0xFFFF;
  u64 key = (static_cast<u64>(addr) << 4) | (1u << 3) | static_cast<u64>(size);
  if (verbose_ || (trace_if && trace_if(addr)) || seen_.insert(key).second)
    TLOG(log::Cat::hw, log::Level::Info, "%s: read%d  0x%08x -> 0x%x (pc=0x%08x)", name_.c_str(), size * 8, addr, v,
         pc_ ? pc_() : 0);
  return v;
}

void UnknownDevice::write(u32 addr, u32 val, int size) {
  ++nwrites_;
  u32 word = addr & ~3u;
  u32& r = regs_[word];
  if (size == 4) r = val;
  else if (size == 2) {
    unsigned sh = (addr & 2) * 8;
    r = (r & ~(0xFFFFu << sh)) | ((val & 0xFFFF) << sh);
  } else {
    unsigned sh = (addr & 3) * 8;
    r = (r & ~(0xFFu << sh)) | ((val & 0xFF) << sh);
  }
  if (on_write) on_write(word, r);
  u64 key = (static_cast<u64>(addr) << 4) | static_cast<u64>(size);
  if (verbose_ || (trace_if && trace_if(addr)) || seen_.insert(key).second)
    TLOG(log::Cat::hw, log::Level::Info, "%s: write%d 0x%08x = 0x%x (pc=0x%08x)", name_.c_str(), size * 8, addr, val,
         pc_ ? pc_() : 0);
}

}  // namespace taurus
