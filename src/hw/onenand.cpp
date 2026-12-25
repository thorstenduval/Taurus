#include <cstdlib>
#include <cstdio>
#include "hw/onenand.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "common/log.h"

namespace taurus {

using log::Cat;
using log::Level;

OneNand::OneNand(u32 base, u16 mfr, u16 dev, u16 ver)
    : base_(base), mfr_(mfr), dev_(dev), ver_(ver), main_(kTotalSize, 0xFF), spare_(kBlocks * kPagesPerBlock * kSpareSize, 0xFF),
      lock_(kBlocks, 0) {
  std::memset(bootram_, 0, sizeof bootram_);
  std::memset(dataram_, 0, sizeof dataram_);
  std::memset(spareram_, 0xFF, sizeof spareram_);
}

void OneNand::load_image(const u8* data, size_t len, size_t off) {
  if (off >= main_.size()) return;
  len = std::min(len, main_.size() - off);
  std::memcpy(main_.data() + off, data, len);
}

bool OneNand::save_image(const std::string& path) const {
  std::FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) return false;
  bool ok = std::fwrite(main_.data(), 1, main_.size(), f) == main_.size();
  std::fclose(f);
  return ok;
}

u32 OneNand::cur_block() const { return sa_[0] & 0x3FF; }                 // FBA (bit 15 = DFS, ignored: SDP)
u32 OneNand::cur_page() const { return (sa_[7] >> 2) & 0x3F; }            // FPA

// BSA (buffer select, bits 3..0 of the start-buffer high nibble): 0 = BootRAM, 8..11 = DataRAM0 sectors 0..3,
// 12..15 = DataRAM1 sectors 0..3. Returns a pointer to the main data of that sector.
u8* OneNand::buffer_main(u32 bsa) {
  if (bsa == 0) return bootram_;
  if (bsa >= 8) return dataram_[(bsa >> 2) & 1] + (bsa & 3) * 512;
  return nullptr;
}
u8* OneNand::buffer_spare(u32 bsa) {
  if (bsa >= 8) return spareram_[(bsa >> 2) & 1] + (bsa & 3) * 16;
  return nullptr;
}

u8* OneNand::window_byte(u32 off, bool) {
  if (off < 0x400) return bootram_ + off;
  if (off < 0x400 + kPageSize) return &dataram_[0][off - 0x400];
  if (off >= 0xC00 && off < 0xC00 + kPageSize) return &dataram_[1][off - 0xC00];
  if (off >= 0x10020 && off < 0x10020 + kSpareSize) return &spareram_[0][off - 0x10020];
  if (off >= 0x10060 && off < 0x10060 + kSpareSize) return &spareram_[1][off - 0x10060];
  return nullptr;
}

u16 OneNand::reg16(u32 off) const {
  switch (off) {
    case REG_MFR: return mfr_;
    case REG_DEV: return dev_;
    case REG_VER: return ver_;
    case REG_DBUF_SIZE: return kPageSize;
    case REG_BBUF_SIZE: return 0x0100;   // 256 words = 512 B? (datasheet: boot buffer size in words)
    case REG_BUF_AMOUNT: return 0x0201;  // 2 data buffers, 1 boot buffer
    case REG_TECH: return 0x0000;        // SLC
    case REG_START_BUF: return start_buf_;
    case REG_CMD: return cmd_;
    // Probed by the XSR driver in RAP3NAND (0x59AC): needs (v & 0x5000) == 0x5000 and (v2 & 0xA000) == 0xA000
    // to accept the part as a MuxOneNAND with a self-describing geometry. Low bits: 0 = 64 pages per block (bits 4:3),
    // 0 = no extra options (bits 6:5, 2:0).
    case REG_PROBE1: return 0x5600;   // bits 11:9 = 3: 2 KB page (2 = 1 KB, 4 = 4 KB)
    case REG_PROBE2: return 0xA000;
    case REG_SYSCFG1: return sysc1_;
    case REG_STATUS: return status_;
    case REG_INT: return int_;
    case REG_START_BLK: return start_blk_;
    case REG_WP_STATUS: {
      u32 b = start_blk_ & 0x3FF;
      return lock_[b] == 1 ? 0x0004 : lock_[b] == 2 ? 0x0002 : 0x0001;
    }
    case REG_ECC_STATUS: return ecc_status_;
    default: break;
  }
  if (off >= REG_SA1 && off <= REG_SA8 && !(off & 1)) return sa_[(off - REG_SA1) / 2];
  return 0;
}

u16 OneNand::read_hw(u32 off) {
  if (u8* p = window_byte(off, false)) {
    if (log::enabled(Cat::onenand) && off >= 0x10020 && ncmds_ < 400)
      TLOG(Cat::onenand, Level::Trace, "spare/buf read off=0x%05x -> %02x%02x (pc=0x%08x)", off, p[1], p[0], pc());
    return static_cast<u16>(p[0] | (p[1] << 8));
  }
  if (off >= 0x1E000) {
    bool known = (off >= REG_MFR && off <= REG_TECH) || (off >= REG_SA1 && off <= REG_SA8) || off == REG_START_BUF ||
                 off == REG_CMD || off == REG_PROBE1 || off == REG_PROBE2 || off == REG_SYSCFG1 || off == REG_STATUS || off == REG_INT || off == REG_START_BLK ||
                 off == REG_WP_STATUS || off == REG_ECC_STATUS || (off >= REG_ECC_RES0 && off <= 0x1FE08);
    if (!known && log::first_time((u64(off) << 8) | 0x11))
      TLOG(Cat::onenand, Level::Info, "read of unmodelled register 0x%05x (pc=0x%08x)", off, pc());
    return reg16(off);
  }
  if (log::first_time((u64(off & ~0x3FFu) << 8) | 0x12))
    TLOG(Cat::onenand, Level::Info, "read of unmapped window offset 0x%05x -> 0xFFFF (pc=0x%08x)", off, pc());
  return 0xFFFF;
}

void OneNand::complete(u16 bits) {
  int_ = static_cast<u16>(int_ | INT_MASTER | bits);
  status_ = 0;  // OnGo clear, no error
  if (on_interrupt) on_interrupt(true);
}

void OneNand::write_hw(u32 off, u16 v) {
  if (u8* p = window_byte(off, true)) {
    p[0] = static_cast<u8>(v);
    p[1] = static_cast<u8>(v >> 8);
    return;
  }
  switch (off) {
    case REG_START_BUF: start_buf_ = v; return;
    case REG_SYSCFG1: sysc1_ = v; return;
    case REG_START_BLK: start_blk_ = v; return;
    case REG_INT:
      // Writing 0 to a bit clears it; bits can not be set by software.
      int_ = static_cast<u16>(int_ & v);
      if (!(int_ & INT_MASTER)) {
        int_ = 0;
        if (on_interrupt) on_interrupt(false);
      }
      return;
    case REG_CMD:
      cmd_ = v;
      execute(v);
      return;
    case REG_STATUS: case REG_ECC_STATUS: return;
    default: break;
  }
  if (off >= REG_SA1 && off <= REG_SA8 && !(off & 1)) {
    sa_[(off - REG_SA1) / 2] = v;
    return;
  }
  if (log::first_time((u64(off) << 8) | 0x13))
    TLOG(Cat::onenand, Level::Info, "write of unmodelled register 0x%05x = 0x%04x (pc=0x%08x)", off, v, pc());
}

u32 OneNand::read(u32 addr, int size) {
  u32 off = addr - base_;
  if (size == 2) return read_hw(off & ~1u);
  if (size == 1) return (read_hw(off & ~1u) >> ((off & 1) * 8)) & 0xFF;
  return read_hw(off & ~3u) | (static_cast<u32>(read_hw((off & ~3u) + 2)) << 16);
}

void OneNand::write(u32 addr, u32 val, int size) {
  u32 off = addr - base_;
  if (size == 2) {
    write_hw(off & ~1u, static_cast<u16>(val));
  } else if (size == 4) {
    write_hw(off & ~3u, static_cast<u16>(val));
    write_hw((off & ~3u) + 2, static_cast<u16>(val >> 16));
  } else if (u8* p = window_byte(off, true)) {
    *p = static_cast<u8>(val);
  } else {
    u16 cur = reg16(off & ~1u);
    unsigned sh = (off & 1) * 8;
    write_hw(off & ~1u, static_cast<u16>((cur & ~(0xFFu << sh)) | ((val & 0xFF) << sh)));
  }
}

void OneNand::execute(u16 cmd) {
  ++ncmds_;
  u32 blk = cur_block(), page = cur_page();
  u32 bsa = (start_buf_ >> 8) & 0xF;
  u32 bsc = start_buf_ & 3;
  u32 fsa = sa_[7] & 3;
  u32 nsec = bsc ? bsc : 4;
  size_t pidx = static_cast<size_t>(blk) * kPagesPerBlock + page;
  TLOG(Cat::onenand, Level::Debug, "cmd 0x%04x blk=%u page=%u bsa=%u bsc=%u fsa=%u", cmd, blk, page, bsa, bsc, fsa);
  // TAURUS_NANDLOG=lo-hi logs page loads of blocks lo..hi-1 (default 300-400)
  static u32 nl_lo = 300, nl_hi = 400;
  static const bool nandlog = [] {
    const char* e = std::getenv("TAURUS_NANDLOG");
    if (e) std::sscanf(e, "%u-%u", &nl_lo, &nl_hi);
    return e != nullptr;
  }();
  if (nandlog && (cmd == 0 || cmd == 0xE || cmd == 0xC) && blk >= nl_lo && blk < nl_hi)
    std::printf("NANDRD blk=%u page=%u cmd=%x pc=%08x\n", blk, page, cmd, pc());
  switch (cmd) {
    case 0x000C:    // (cache read end, same treatment)
    case 0x000E:    // cache-read load issued by the kernel's XSR driver (MCUSW 0xF02023EC): treated as a plain load
    case 0x0000:    // load main + spare into the buffer RAM
    case 0x0013: {  // load spare only
      if (blk >= kBlocks) { status_ = 0x0400; complete(INT_READ); return; }
      // 0x000E/0x000C = cache read (kernel XSR driver, MCUSW 0xF02023EC), 4 KB per operation: FPA names the second
      // page. The page before it lands in the selected DataRAM and FPA itself in the other one (empirical: with
      // this order the paged MCUSW1 code matches the flash image, ctors start at function entries).
      const bool cache = cmd == 0x000E || cmd == 0x000C;
      for (int pass = 0; pass < (cache ? 2 : 1); ++pass) {
        u32 pbsa = pass ? (bsa ^ 4) : bsa;
        size_t pi = cache ? pidx - 1 + static_cast<size_t>(pass) : pidx;
        if (cache && page == 0 && pass == 0) continue;
        if (pi >= static_cast<size_t>(kBlocks) * kPagesPerBlock) break;
        u8* mdst = buffer_main(pbsa);
        u8* sdst = buffer_spare(pbsa);
        for (u32 s = 0; s < nsec; ++s) {
          u32 src_sec = fsa + s;
          if (src_sec >= 4) break;
          if (cmd != 0x0013 && mdst) {
            if (pbsa == 0 && s >= 2) break;  // BootRAM holds 2 sectors
            std::memcpy(mdst + s * 512, main_.data() + pi * kPageSize + src_sec * 512, 512);
          }
          if (sdst) std::memcpy(sdst + s * 16, spare_.data() + pi * kSpareSize + src_sec * 16, 16);
        }
      }
      u8* mdst = buffer_main(bsa);
      u8* sdst = buffer_spare(bsa);
      if (cmd == 0x0013 || !mdst)
        if (!sdst && log::first_time(0xA000 + cmd)) TLOG(Cat::onenand, Level::Warn, "load into unsupported buffer bsa=%u", bsa);
      complete(INT_READ);
      return;
    }
    case 0x0080:    // program main + spare
    case 0x001A: {  // program spare
      if (blk >= kBlocks) { status_ = 0x0400; complete(INT_WRITE); return; }
      for (u32 s = 0; s < nsec; ++s) {
        u32 dst_sec = fsa + s;
        if (dst_sec >= 4) break;
        u8* msrc = buffer_main(bsa);
        u8* ssrc = buffer_spare(bsa);
        if (cmd == 0x0080 && msrc && !(bsa == 0 && s >= 2)) {
          u8* d = main_.data() + pidx * kPageSize + dst_sec * 512;
          for (u32 i = 0; i < 512; ++i) d[i] &= msrc[s * 512 + i];
        }
        if (ssrc) {
          u8* d = spare_.data() + pidx * kSpareSize + dst_sec * 16;
          for (u32 i = 0; i < 16; ++i) d[i] &= ssrc[s * 16 + i];
        }
      }
      if (lock_[blk] != 1)
        TLOG(Cat::onenand, Level::Warn, "program of locked block %u (not enforced, pc=0x%08x)", blk, pc());
      mark_dirty(blk);
      complete(INT_WRITE);
      return;
    }
    case 0x001B: {  // copy-back program: DataRAM content to destination page given by SA1/SA8
      for (u32 s = 0; s < 4; ++s) {
        u8* msrc = buffer_main(bsa >= 8 ? (bsa & ~3u) + s : 0);
        if (!msrc) break;
        u8* d = main_.data() + pidx * kPageSize + s * 512;
        for (u32 i = 0; i < 512; ++i) d[i] &= msrc[i];
      }
      mark_dirty(blk);
      complete(INT_WRITE);
      return;
    }
    case 0x0094:    // block erase
    case 0x0095: {  // multi block erase (queue)
      if (cmd == 0x0095) {
        multi_erase_.push_back(blk);
        complete(INT_ERASE);
        return;
      }
      multi_erase_.push_back(blk);
      for (u32 b : multi_erase_) {
        if (b >= kBlocks) continue;
        mark_dirty(b);
        if (lock_[b] != 1)
          TLOG(Cat::onenand, Level::Warn, "erase of locked block %u (not enforced, pc=0x%08x)", b, pc());
        std::memset(main_.data() + static_cast<size_t>(b) * kBlockSize, 0xFF, kBlockSize);
        std::memset(spare_.data() + static_cast<size_t>(b) * kPagesPerBlock * kSpareSize, 0xFF,
                    kPagesPerBlock * kSpareSize);
      }
      multi_erase_.clear();
      mark_dirty(blk);
      complete(INT_ERASE);
      return;
    }
    case 0x0071:  // erase verify read
      complete(INT_ERASE);
      return;
    case 0x0023: {  // unlock block range [start_blk_ .. blk]
      u32 a = start_blk_ & 0x3FF, b = blk;
      if (a > b) std::swap(a, b);
      for (u32 i = a; i <= b; ++i) if (lock_[i] != 2) lock_[i] = 1;
      complete(0);
      return;
    }
    case 0x002A: {  // lock block
      u32 a = start_blk_ & 0x3FF, b = blk;
      if (a > b) std::swap(a, b);
      for (u32 i = a; i <= b; ++i) if (lock_[i] != 2) lock_[i] = 0;
      complete(0);
      return;
    }
    case 0x002C: {  // lock-tight
      u32 a = start_blk_ & 0x3FF, b = blk;
      if (a > b) std::swap(a, b);
      for (u32 i = a; i <= b; ++i) lock_[i] = 2;
      complete(0);
      return;
    }
    case 0x0027:  // unlock all
      for (auto& l : lock_) if (l != 2) l = 1;
      complete(0);
      return;
    case 0x00B0: case 0x0030:  // erase suspend / resume: erase is instantaneous
      complete(0);
      return;
    case 0x00F0: case 0x00F3: {  // reset core / reset OneNAND
      status_ = 0;
      int_ = 0;
      multi_erase_.clear();
      if (cmd == 0x00F3) {
        std::fill(lock_.begin(), lock_.end(), 0);
        sysc1_ = 0x40C0;
      }
      complete(INT_RESET);
      return;
    }
    case 0x0065:  // OTP access mode: not modelled
    default:
      if (log::first_time(0xB000 + cmd))
        TLOG(Cat::onenand, Level::Warn, "unimplemented command 0x%04x (pc=0x%08x)", cmd, pc());
      complete(0);
      return;
  }
}

}  // namespace taurus
