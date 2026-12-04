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
    hdr[0xA] = static_cast<u8>((blk + 2) & 0xFF);  // u16 at +0xA: partner (backup) block, marked "used" by the kernel
    hdr[0xB] = static_cast<u8>((blk + 2) >> 8);
    write_pair(nand, blk, 0, 0, hdr);
    // Body sector pair (page 0, sectors 2-3): the BML partition table cache, read by 0xF01FE6DA into the kernel's
    // buffer. Layout (from the consumer at 0xF0342D94): u32 count at +0xC, 16-byte entries from +0x10:
    // {id, attr, first unit (block), number of units}.
    u8 body[512];
    std::memset(body, 0, sizeof body);
    struct Part { u32 id, attr, first, units; };
    // Ids the kernel looks up as it mounts devices 2, 3, ... (id = device + 8). Sizes are placeholders: the user file
    // system area 0x02CC0000.. (block 358, 75 MB = 600 blocks) split evenly.
    static const Part parts[] = {
        {0x0A, 0, 358, 150}, {0x0B, 0, 508, 150}, {0x0C, 0, 658, 150}, {0x0D, 0, 808, 150},
    };
    u32 np = sizeof parts / sizeof parts[0];
    std::memcpy(body + 0xC, &np, 4);
    std::memcpy(body + 0x10, parts, sizeof parts);
    write_pair(nand, blk, 0, 2, body);
    for (u32 page = 2; page <= 3; ++page) write_pair(nand, blk, page, 2, hdr);
    // Block-map log (kernel 0xF01FE51E scans from sector 4 = page 1 of the header block; a blank sector pair ends it):
    // one empty record in page 1.
    // Record = marker u16 0xFEFE (also accepted: FCFE/FDFE/FAFE), age u16, then 0xFF (= "no entries"), mirrored
    // in both sector pairs, spare byte 5 = 0xFE. Pages 2..3 hold header copies (read at sectors 14 and 10).
    u8 rec[512];
    std::memset(rec, 0xFF, sizeof rec);
    rec[0] = rec[1] = 0xFE;
    rec[2] = 1;
    rec[3] = 0;
    write_pair(nand, blk, 1, 0, rec);
    write_pair(nand, blk, 1, 2, rec);
  }
  // Partition 0x0A volume headers (kernel mount scan 0xF0207E70): every 2nd block from the partition start, the
  // first sector holds a header whose u32 at +0x10 is "XSR3" (0x33525358); the scan wants three identical
  // headers (first 12 bytes) in a row, u32 at +0 in 1..100.
  for (u32 first : {358u, 508u, 658u, 808u})
    for (u32 k = 0; k < 3; ++k) {
      u8 vh[512];
      std::memset(vh, 0, sizeof vh);
      u32 one = 1, four = 4, sig = 0x33525358;
      std::memcpy(vh, &one, 4);
      std::memcpy(vh + 8, &four, 4);  // u32 at +8: 1..8 (v*256 <= 2048 and v*252 <= 2032); unit multiple
      std::memcpy(vh + 0x10, &sig, 4);
      std::memcpy(main_of(nand, first + 2 * k, 0, 0), vh, 512);
    }
  TLOG(log::Cat::boot, log::Level::Info, "synthesized XSR reservoir headers in blocks %u..%u", kFirstReservoir,
       kFirstReservoir + 1);
  return true;
}

}  // namespace boot
}  // namespace taurus
