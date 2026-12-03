// Tests for common/ (bits, log) and mem/ (Bus).
#include <string>

#include "check.h"
#include "common/bits.h"
#include "common/log.h"
#include "mem/bus.h"

using namespace taurus;

TEST(bits_helpers) {
  CHECK_EQ(rotr32(0x80000001, 1), 0xC0000000);
  CHECK_EQ(rotr32(0x12345678, 0), 0x12345678);
  CHECK_EQ(rotr32(0x12345678, 32), 0x12345678);
  CHECK_EQ(rotr32(0x12345678, 8), 0x78123456);
  CHECK_EQ(rotl32(0x12345678, 8), 0x34567812);
  CHECK_EQ(bit(0x10, 4), 1);
  CHECK_EQ(bit(0x10, 3), 0);
  CHECK_EQ(bits(0xABCD1234, 31, 28), 0xA);
  CHECK_EQ(bits(0xABCD1234, 15, 8), 0x12);
  CHECK_EQ(bits(0xABCD1234, 31, 0), 0xABCD1234);
  CHECK_EQ(static_cast<u32>(sext(0x80, 8)), 0xFFFFFF80);
  CHECK_EQ(static_cast<u32>(sext(0x7F, 8)), 0x7F);
  CHECK_EQ(static_cast<u32>(sext(0xFFFFFF, 24)), 0xFFFFFFFF);
  CHECK_EQ(clz32(0), 32);
  CHECK_EQ(clz32(1), 31);
  CHECK_EQ(clz32(0x80000000), 0);
  CHECK_EQ(clz32(0x00010000), 15);
  CHECK_EQ(ctz32(0), 32);
  CHECK_EQ(ctz32(0x80000000), 31);
  CHECK_EQ(ctz32(0x18), 3);
  u8 b[4] = {1, 2, 3, 4};
  CHECK_EQ(load_le32(b), 0x04030201);
  CHECK_EQ(load_le16(b + 1), 0x0302);
  store_le32(b, 0xAABBCCDD);
  CHECK_EQ(b[0], 0xDD); CHECK_EQ(b[3], 0xAA);
}

TEST(log_categories_and_sinks) {
  std::vector<std::string> lines;
  log::set_quiet(false);
  log::set_sink([&](const std::string& s) { lines.push_back(s); });
  log::enable("none");
  TLOG(log::Cat::cpu, log::Level::Info, "hidden %d", 1);
  TLOG(log::Cat::cpu, log::Level::Warn, "shown %d", 2);
  CHECK_EQ(lines.size(), 1);
  CHECK(lines[0].find("shown 2") != std::string::npos);
  CHECK(lines[0].find("cpu") != std::string::npos);
  log::enable("mmu,bus");
  CHECK(log::enabled(log::Cat::mmu));
  CHECK(log::enabled(log::Cat::bus));
  CHECK(!log::enabled(log::Cat::cpu));
  TLOG(log::Cat::mmu, log::Level::Debug, "visible");
  CHECK_EQ(lines.size(), 2);
  log::enable("all");
  CHECK(log::enabled(log::Cat::onenand));
  log::enable("none");
  log::enable_category(log::Cat::boot);
  CHECK(log::enabled(log::Cat::boot));
  log::enable("none");
  log::set_sink(nullptr);
  log::set_quiet(true);
}

TEST(log_rate_limit_and_first_time) {
  log::RateLimit rl(3, 10);
  int allowed = 0;
  for (int i = 0; i < 100; ++i) allowed += rl.allow();
  CHECK_EQ(allowed, 3 + 10);  // the burst, then every 10th call (10, 20, ..., 100)
  CHECK(log::first_time(0xABCDEF1234ull));
  CHECK(!log::first_time(0xABCDEF1234ull));
}

struct CountingDev : MmioDevice {
  u32 last_addr = 0, last_val = 0;
  int last_size = 0, reads = 0, writes = 0;
  u32 read(u32 addr, int size) override { ++reads; last_addr = addr; last_size = size; return 0x11223344 >> ((addr & 3) * 8); }
  void write(u32 addr, u32 val, int size) override { ++writes; last_addr = addr; last_val = val; last_size = size; }
};

TEST(bus_ram_rom) {
  Bus bus;
  bus.map_ram(0x10000000, 0x4000, "ram");
  bus.map_rom(0x20000000, {1, 2, 3, 4, 5, 6, 7, 8}, "rom");
  bus.write32(0x10000000, 0xAABBCCDD);
  CHECK_EQ(bus.read32(0x10000000), 0xAABBCCDD);
  CHECK_EQ(bus.read8(0x10000000), 0xDD);
  CHECK_EQ(bus.read8(0x10000003), 0xAA);
  CHECK_EQ(bus.read16(0x10000002), 0xAABB);
  bus.write8(0x10000001, 0x55);
  bus.write16(0x10000002, 0x1234);
  CHECK_EQ(bus.read32(0x10000000), 0x123455DD);
  CHECK_EQ(bus.read32(0x20000000), 0x04030201);
  CHECK_EQ(bus.read16(0x20000006), 0x0807);
  log::set_quiet(true);
  bus.write32(0x20000000, 0xFFFFFFFF);  // ignored with a log
  CHECK_EQ(bus.read32(0x20000000), 0x04030201);
  // Last bytes of RAM
  bus.write32(0x10003FFC, 0xCAFEF00D);
  CHECK_EQ(bus.read32(0x10003FFC), 0xCAFEF00D);
}

TEST(bus_host_ptr_fast_path) {
  Bus bus;
  CountingDev dev;
  bus.map_ram(0x1000, 0x2000, "ram");
  bus.map_rom(0x4000, std::vector<u8>(0x1000, 0xEE), "rom");
  bus.map_mmio(0x8000, 0x1000, &dev, "mmio");
  CHECK(bus.host_ptr(0x1000) != nullptr);
  CHECK(bus.host_ptr(0x2FFF) != nullptr);
  CHECK(bus.host_ptr_w(0x2FFF) != nullptr);
  CHECK(bus.host_ptr(0x3000) == nullptr);       // unmapped
  CHECK(bus.host_ptr(0x4000) != nullptr);       // ROM readable
  CHECK(bus.host_ptr_w(0x4000) == nullptr);     // ... but not writable
  CHECK(bus.host_ptr(0x8000) == nullptr);       // MMIO
  CHECK(bus.host_ptr(0x1004) == bus.host_ptr(0x1000) + 4);
  *bus.host_ptr_w(0x1000) = 0x42;
  CHECK_EQ(bus.read8(0x1000), 0x42);
  // Unaligned regions only get slow-path access for the partial pages.
  Bus b2;
  b2.map_ram(0x100, 0x100, "tiny");
  CHECK(b2.host_ptr(0x100) == nullptr);
  b2.write32(0x100, 0x01020304);
  CHECK_EQ(b2.read32(0x100), 0x01020304);
  CHECK_EQ(b2.read8(0x103), 1);
}

TEST(bus_mmio_dispatch) {
  Bus bus;
  CountingDev dev;
  bus.map_mmio(0x40000000, 0x1000, &dev, "dev");
  CHECK_EQ(bus.read32(0x40000004), 0x11223344 >> 0);
  CHECK_EQ(dev.last_addr, 0x40000004); CHECK_EQ(dev.last_size, 4);
  bus.read16(0x40000002);
  CHECK_EQ(dev.last_size, 2);
  bus.read8(0x40000001);
  CHECK_EQ(dev.last_size, 1);
  bus.write32(0x40000010, 0xDEADBEEF);
  CHECK_EQ(dev.last_addr, 0x40000010); CHECK_EQ(dev.last_val, 0xDEADBEEF); CHECK_EQ(dev.last_size, 4);
  bus.write8(0x40000011, 0x7F);
  CHECK_EQ(dev.last_val, 0x7F); CHECK_EQ(dev.last_size, 1);
  bus.write16(0x40000012, 0x1234);
  CHECK_EQ(dev.last_size, 2);
  CHECK_EQ(dev.reads, 3); CHECK_EQ(dev.writes, 3);
}

TEST(bus_unmapped_logs_once_with_pc) {
  Bus bus;
  std::vector<std::string> lines;
  log::set_quiet(false);
  log::set_sink([&](const std::string& s) { lines.push_back(s); });
  bus.set_pc_provider([] { return 0x1234u; });
  CHECK_EQ(bus.read32(0x77770000), 0);
  CHECK_EQ(bus.read32(0x77770000), 0);
  CHECK_EQ(lines.size(), 1);
  CHECK(lines[0].find("77770000") != std::string::npos);
  CHECK(lines[0].find("00001234") != std::string::npos);
  bus.write32(0x77770000, 5);   // a write to the same address is a separate report
  bus.write32(0x77770000, 5);
  CHECK_EQ(lines.size(), 2);
  CHECK_EQ(bus.read32(0x77770004), 0);
  CHECK_EQ(lines.size(), 3);
  log::set_sink(nullptr);
  log::set_quiet(true);
}

TEST(bus_overlap_later_mapping_wins) {
  Bus bus;
  CountingDev dev;
  bus.map_ram(0x0, 0x10000, "ram");
  bus.write32(0x2000, 0x1111);
  bus.map_mmio(0x2000, 0x1000, &dev, "dev");
  CHECK(bus.host_ptr(0x2000) == nullptr);
  CHECK(bus.host_ptr(0x1000) != nullptr);
  CHECK(bus.host_ptr(0x3000) != nullptr);
  CHECK_EQ(bus.read32(0x2000), 0x11223344);
  CHECK_EQ(bus.read32(0x3000), 0);
  bus.write32(0x3000, 77);
  CHECK_EQ(bus.read32(0x3000), 77);
}

TEST(bus_bulk_helpers) {
  Bus bus;
  bus.map_rom(0x1000, std::vector<u8>(16, 0), "rom");
  const u8 data[4] = {9, 8, 7, 6};
  bus.load(0x1004, data, 4);  // loader may write ROM
  u8 out[4];
  bus.read_block(0x1004, out, 4);
  CHECK_EQ(out[0], 9); CHECK_EQ(out[3], 6);
}
