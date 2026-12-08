#pragma once
// Logging stub for register blocks we have not identified yet. Every access is logged once per
// (address, direction, size class) with PC and value. Writes are remembered and read back, so simple
// read-modify-write code works. Reads can be overridden per address (fixed value or callback).
#include <functional>
#include <map>
#include <set>
#include <string>

#include "common/types.h"
#include "mem/bus.h"

namespace taurus {

class UnknownDevice : public MmioDevice {
 public:
  using ReadFn = std::function<u32(u32 stored)>;

  explicit UnknownDevice(std::string name) : name_(std::move(name)) {}

  u32 read(u32 addr, int size) override;
  void write(u32 addr, u32 val, int size) override;

  // Word-aligned address `addr`: reads return `value` (writes are still stored but ignored on read).
  void override_read(u32 addr, u32 value) { fixed_[addr & ~3u] = value; }
  void override_read_fn(u32 addr, ReadFn fn) { fn_[addr & ~3u] = std::move(fn); }
  void clear_override(u32 addr) { fixed_.erase(addr & ~3u); fn_.erase(addr & ~3u); }
  // Preset the stored value of a register (no log).
  void preset(u32 addr, u32 value) { regs_[addr & ~3u] = value; }
  u32 stored(u32 addr) const {
    auto it = regs_.find(addr & ~3u);
    return it == regs_.end() ? 0 : it->second;
  }

  // Optional side-effect hook, called after a write has been stored (addr, 32-bit value as stored).
  std::function<void(u32, u32)> on_write;
  std::function<bool(u32)> trace_if;  // when set and true for an address, that access is always logged
  void set_pc_provider(std::function<u32()> f) { pc_ = std::move(f); }
  void set_verbose(bool v) { verbose_ = v; }  // log every access, not only the first
  u64 reads() const { return nreads_; }
  u64 writes() const { return nwrites_; }
  const std::string& name() const { return name_; }

 private:
  std::string name_;
  std::map<u32, u32> regs_, fixed_;
  std::map<u32, ReadFn> fn_;
  std::set<u64> seen_;
  std::function<u32()> pc_;
  bool verbose_ = false;
  u64 nreads_ = 0, nwrites_ = 0;
};

}  // namespace taurus
