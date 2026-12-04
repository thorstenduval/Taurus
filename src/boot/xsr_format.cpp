#include "boot/xsr_format.h"

#include <cstring>

#include "common/log.h"

namespace taurus {
namespace boot {

namespace {
constexpr u32 kFirstReservoir = 1000;

u8* main_of(OneNand& n, u32 blk, u32 page, u32 sector) {
  return n.main_data() + (static_cast<size_t>(blk) * OneNand::kPagesPerBlock + page) * OneNand::kPageSize + sector * 512;
}
u8* spare_of(OneNand& n, u32 blk, u32 page, u32 sector) {
  return n.spare_data() + (static_cast<size_t>(blk) * OneNand::kPagesPerBlock + page) * OneNand::kSpareSize + sector * 16;
}

// One header sector pair: the same 512 bytes in both sectors, spare byte 5 = 0xFE ("page valid" marker).
void write_pair(OneNand& n, u32 blk, u32 page, u32 sec0, const u8* data) {
  for (u32 s = sec0; s < sec0 + 2; ++s) {
    std::memcpy(main_of(n, blk, page, s), data, 512);
    spare_of(n, blk, page, s)[5] = 0xFE;
  }
}
}  // namespace

bool synthesize_xsr_metadata(OneNand& nand) {
  // Only if the reservoir is blank.
  const u8* p = nand.main_data() + static_cast<size_t>(kFirstReservoir) * OneNand::kBlockSize;
  for (size_t i = 0; i < OneNand::kBlockSize; ++i)
    if (p[i] != 0xFF) return false;

  u8 hdr[512];
  std::memset(hdr, 0, sizeof hdr);
  std::memcpy(hdr, "ULOCKPCH", 8);
  hdr[8] = 1;  // age/sequence number (u16 at +8)
  for (u32 blk = kFirstReservoir; blk < kFirstReservoir + 2; ++blk) {
    // Block 1000 holds the "unlocked" header, block 1001 the "locked" one (two signature kinds found by BML).
    std::memcpy(hdr, blk == kFirstReservoir ? "ULOCKPCH" : "LOCKPCHD", 8);
    write_pair(nand, blk, 0, 0, hdr);
    u8 body[512];
    std::memset(body, 0, sizeof body);
    write_pair(nand, blk, 0, 2, body);
    for (u32 page = 1; page <= 3; ++page) write_pair(nand, blk, page, 2, hdr);
  }
  TLOG(log::Cat::boot, log::Level::Info, "synthesized XSR reservoir headers in blocks %u..%u", kFirstReservoir,
       kFirstReservoir + 1);
  return true;
}

}  // namespace boot
}  // namespace taurus
