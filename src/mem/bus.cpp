#include "mem/bus.h"

#include <cstring>

#include "common/bits.h"
#include "common/log.h"

namespace taurus {

Bus::Bus() : prot_(1u << 20, 0), rd_pages_(1u << 20, nullptr), wr_pages_(1u << 20, nullptr) {}

void Bus::protect_page(u32 paddr) {
  u32 p = paddr >> 12;
  if (!wr_pages_[p]) return;  // ROM/MMIO or already protected
  prot_[p] = 1;
  wr_pages_[p] = nullptr;
}

void Bus::unprotect_page(u32 paddr) {
  u32 p = paddr >> 12;
  if (!prot_[p]) return;
  prot_[p] = 0;
  wr_pages_[p] = rd_pages_[p];
}

void Bus::map_ram(u32 base, u32 size, const char* name) {
  auto r = std::make_unique<Region>();
  r->kind = Region::Ram; r->base = base; r->size = size; r->dev = nullptr; r->name = name;
  r->data.reset(new u8[size]());
  regions_.push_back(std::move(r));
  rebuild_pages();
}

void Bus::map_rom(u32 base, std::vector<u8> data, const char* name) {
  auto r = std::make_unique<Region>();
  r->kind = Region::Rom; r->base = base; r->size = static_cast<u32>(data.size()); r->dev = nullptr; r->name = name;
  r->data.reset(new u8[data.size() ? data.size() : 1]);
  if (!data.empty()) std::memcpy(r->data.get(), data.data(), data.size());
  regions_.push_back(std::move(r));
  rebuild_pages();
}

void Bus::map_mmio(u32 base, u32 size, MmioDevice* dev, const char* name) {
  auto r = std::make_unique<Region>();
  r->kind = Region::Mmio; r->base = base; r->size = size; r->dev = dev; r->name = name;
  regions_.push_back(std::move(r));
  rebuild_pages();
}

Bus::Region* Bus::find(u32 paddr) const {
  for (size_t i = regions_.size(); i-- > 0;) {
    Region* r = regions_[i].get();
    if (paddr - r->base < r->size) return r;  // unsigned wrap handles paddr < base
  }
  return nullptr;
}

// A page gets a host pointer only if the topmost region covering it covers all of it and is RAM/ROM.
void Bus::rebuild_pages() {
  ++generation_;
  std::fill(rd_pages_.begin(), rd_pages_.end(), nullptr);
  std::fill(wr_pages_.begin(), wr_pages_.end(), nullptr);
  std::fill(prot_.begin(), prot_.end(), 0);
  for (auto& up : regions_) {
    Region* r = up.get();
    u64 first = (static_cast<u64>(r->base) + 0xFFF) >> 12;
    u64 last = (static_cast<u64>(r->base) + r->size) >> 12;  // exclusive
    // Clear any overlap from earlier regions (also partially covered pages).
    u64 pf = r->base >> 12, pl = (static_cast<u64>(r->base) + r->size + 0xFFF) >> 12;
    for (u64 p = pf; p < pl && p < (1u << 20); ++p) rd_pages_[p] = wr_pages_[p] = nullptr;
    if (r->kind == Region::Mmio) continue;
    for (u64 p = first; p < last && p < (1u << 20); ++p) {
      u8* host = r->data.get() + ((p << 12) - r->base);
      rd_pages_[p] = host;
      if (r->kind == Region::Ram) wr_pages_[p] = host;
    }
  }
}

u32 Bus::unmapped_read(u32 paddr, int size) {
  if (log::first_time((static_cast<u64>(paddr) << 3) | 1))
    TLOG(log::Cat::bus, log::Level::Warn, "unmapped read%d at 0x%08x (pc=0x%08x)", size * 8, paddr, cur_pc());
  return 0;
}

void Bus::unmapped_write(u32 paddr, u32 v, int size) {
  if (log::first_time((static_cast<u64>(paddr) << 3) | 2))
    TLOG(log::Cat::bus, log::Level::Warn, "unmapped write%d at 0x%08x = 0x%x (pc=0x%08x)", size * 8, paddr, v, cur_pc());
}

void Bus::rom_write(Region* r, u32 paddr, int size) {
  if (log::first_time((static_cast<u64>(paddr) << 3) | 4))
    TLOG(log::Cat::bus, log::Level::Warn, "write%d to ROM '%s' at 0x%08x ignored (pc=0x%08x)", size * 8,
         r->name.c_str(), paddr, cur_pc());
}

u32 Bus::slow_read(u32 paddr, int size) {
  Region* r = find(paddr);
  if (!r) return unmapped_read(paddr, size);
  if (r->kind == Region::Mmio) return r->dev->read(paddr, size);
  const u8* p = r->data.get() + (paddr - r->base);
  if (paddr - r->base + static_cast<u32>(size) > r->size) return unmapped_read(paddr, size);
  return size == 1 ? *p : size == 2 ? load_le16(p) : load_le32(p);
}

void Bus::slow_write(u32 paddr, u32 v, int size) {
  if (prot_[paddr >> 12] && code_watcher_) code_watcher_(paddr, static_cast<u32>(size));
  Region* r = find(paddr);
  if (!r) return unmapped_write(paddr, v, size);
  if (r->kind == Region::Mmio) return r->dev->write(paddr, v, size);
  if (r->kind == Region::Rom) return rom_write(r, paddr, size);
  if (paddr - r->base + static_cast<u32>(size) > r->size) return unmapped_write(paddr, v, size);
  u8* p = r->data.get() + (paddr - r->base);
  if (size == 1) *p = static_cast<u8>(v);
  else if (size == 2) store_le16(p, static_cast<u16>(v));
  else store_le32(p, v);
}

u8 Bus::read8(u32 a) {
  if (const u8* p = host_ptr(a)) return *p;
  return static_cast<u8>(slow_read(a, 1));
}
u16 Bus::read16(u32 a) {
  if (const u8* p = host_ptr(a)) return load_le16(p);
  return static_cast<u16>(slow_read(a, 2));
}
u32 Bus::read32(u32 a) {
  if (const u8* p = host_ptr(a)) return load_le32(p);
  return slow_read(a, 4);
}
void Bus::write8(u32 a, u8 v) {
  if (u8* p = host_ptr_w(a)) { *p = v; return; }
  slow_write(a, v, 1);
}
void Bus::write16(u32 a, u16 v) {
  if (u8* p = host_ptr_w(a)) { store_le16(p, v); return; }
  slow_write(a, v, 2);
}
void Bus::write32(u32 a, u32 v) {
  if (u8* p = host_ptr_w(a)) { store_le32(p, v); return; }
  slow_write(a, v, 4);
}

void Bus::load(u32 paddr, const u8* data, size_t len) {
  for (size_t i = 0; i < len; ++i) {
    Region* r = find(paddr + static_cast<u32>(i));
    if (prot_[(paddr + i) >> 12] && code_watcher_) code_watcher_(paddr + static_cast<u32>(i), 1);
    if (r && r->kind != Region::Mmio) r->data[paddr + i - r->base] = data[i];
    else write8(paddr + static_cast<u32>(i), data[i]);
  }
}

void Bus::read_block(u32 paddr, u8* out, size_t len) {
  for (size_t i = 0; i < len; ++i) out[i] = read8(paddr + static_cast<u32>(i));
}

}  // namespace taurus
