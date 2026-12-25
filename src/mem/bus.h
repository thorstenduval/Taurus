#pragma once
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "common/types.h"

namespace taurus {

// Memory mapped device. `addr` is the absolute physical address, `size` is 1, 2 or 4.
struct MmioDevice {
  virtual ~MmioDevice() = default;
  virtual u32 read(u32 addr, int size) = 0;
  virtual void write(u32 addr, u32 val, int size) = 0;
};

class Bus {
 public:
  Bus();

  // Later mappings take priority over earlier ones where they overlap.
  void map_ram(u32 base, u32 size, const char* name);
  void map_rom(u32 base, std::vector<u8> data, const char* name);
  void map_mmio(u32 base, u32 size, MmioDevice* dev, const char* name);

  u8 read8(u32 paddr);
  u16 read16(u32 paddr);
  u32 read32(u32 paddr);
  void write8(u32 paddr, u8 v);
  void write16(u32 paddr, u16 v);
  void write32(u32 paddr, u32 v);

  // Fast path: pointer to the byte at paddr if the whole 4 KB page is plain RAM/ROM (host_ptr) or
  // plain RAM (host_ptr_w); nullptr otherwise. Valid until the next map_* call.
  u8* host_ptr(u32 paddr) const { return rd_pages_[paddr >> 12] ? rd_pages_[paddr >> 12] + (paddr & 0xFFF) : nullptr; }
  u8* host_ptr_w(u32 paddr) const { return wr_pages_[paddr >> 12] ? wr_pages_[paddr >> 12] + (paddr & 0xFFF) : nullptr; }

  // Bulk helpers for loaders/tests (go through the normal paths; ROM is writable here).
  void load(u32 paddr, const u8* data, size_t len);
  void read_block(u32 paddr, u8* out, size_t len);

  // Code pages (JIT): while a RAM page is protected, host_ptr_w() returns nullptr for it and every write (CPU, DMA, loaders) calls
  // the watcher first; the watcher may unprotect the page. map_* drops all protection (and bumps the generation).
  void set_code_watcher(std::function<void(u32 paddr, u32 len)> f) { code_watcher_ = std::move(f); }
  void protect_page(u32 paddr);
  void unprotect_page(u32 paddr);

  // The CPU registers a callback returning the current PC for diagnostics.
  void set_pc_provider(std::function<u32()> f) { pc_provider_ = std::move(f); }
  // Incremented on every map_*; lets the CPU know cached host pointers are stale.
  u32 generation() const { return generation_; }

  struct Region {
    enum Kind { Ram, Rom, Mmio } kind;
    u32 base, size;
    std::unique_ptr<u8[]> data;
    MmioDevice* dev;
    std::string name;
  };
  const std::vector<std::unique_ptr<Region>>& regions() const { return regions_; }

 private:
  Region* find(u32 paddr) const;
  void rebuild_pages();
  u32 unmapped_read(u32 paddr, int size);
  void unmapped_write(u32 paddr, u32 v, int size);
  void rom_write(Region* r, u32 paddr, int size);
  u32 slow_read(u32 paddr, int size);
  void slow_write(u32 paddr, u32 v, int size);
  u32 cur_pc() const { return pc_provider_ ? pc_provider_() : 0xFFFFFFFFu; }

  std::vector<std::unique_ptr<Region>> regions_;
  std::function<void(u32, u32)> code_watcher_;
  std::vector<u8> prot_;  // per 4 KB page: 1 = protected code page
  std::vector<u8*> rd_pages_, wr_pages_;
  std::function<u32()> pc_provider_;
  u32 generation_ = 0;
};

}  // namespace taurus
