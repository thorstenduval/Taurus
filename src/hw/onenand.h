#pragma once
// Samsung MuxOneNAND model (1 Gbit, 128 MB main + 4 MB spare, 2 KB pages, 64 pages/block, 1024 blocks).
// 16-bit register interface. Byte offsets in the chip-select window:
//   0x00000 BootRAM (1 KB)      0x00400 DataRAM0 (2 KB)     0x00C00 DataRAM1 (2 KB)
//   0x10020 SpareRAM0 (64 B)    0x10060 SpareRAM1 (64 B)
//   0x1E000.. ID/config registers, 0x1E200.. start addresses, 0x1E400 start buffer, 0x1E440 command,
//   0x1E480 controller status, 0x1E482 interrupt, 0x1FE00 ECC status.
// Commands complete instantly (interrupt/status updated during the command write).
#include <algorithm>
#include <functional>
#include <string>
#include <vector>

#include "common/types.h"
#include "mem/bus.h"

namespace taurus {

class OneNand : public MmioDevice {
 public:
  static constexpr u32 kPageSize = 2048, kSpareSize = 64, kPagesPerBlock = 64, kBlocks = 1024;
  static constexpr u32 kBlockSize = kPageSize * kPagesPerBlock;       // 128 KB
  static constexpr u32 kTotalSize = kBlockSize * kBlocks;             // 128 MB

  enum : u32 {
    REG_MFR = 0x1E000, REG_DEV = 0x1E002, REG_VER = 0x1E004, REG_DBUF_SIZE = 0x1E006, REG_BBUF_SIZE = 0x1E008,
    REG_BUF_AMOUNT = 0x1E00A, REG_TECH = 0x1E00C, REG_SA1 = 0x1E200, REG_SA8 = 0x1E20E, REG_START_BUF = 0x1E400,
    REG_CMD = 0x1E440, REG_PROBE1 = 0x1E444, REG_PROBE2 = 0x1E446, REG_SYSCFG1 = 0x1E442, REG_STATUS = 0x1E480, REG_INT = 0x1E482, REG_START_BLK = 0x1E498,
    REG_WP_STATUS = 0x1E49C, REG_ECC_STATUS = 0x1FE00, REG_ECC_RES0 = 0x1FE02
  };
  enum : u16 { INT_MASTER = 0x8000, INT_READ = 0x0080, INT_WRITE = 0x0040, INT_ERASE = 0x0020, INT_RESET = 0x0010 };

  explicit OneNand(u32 base = 0, u16 mfr = 0x00EC, u16 dev = 0x0030, u16 ver = 0x0031);

  u32 read(u32 addr, int size) override;
  void write(u32 addr, u32 val, int size) override;

  // Copy `len` bytes into the main array at byte offset `off` (flash.bin layout: block*128K + page*2K).
  void load_image(const u8* data, size_t len, size_t off = 0);
  u8* main_data() { return main_.data(); }
  const u8* main_data() const { return main_.data(); }
  u8* spare_data() { return spare_.data(); }
  bool save_image(const std::string& path) const;
  bool dirty() const { return dirty_; }
  // Persistence: blocks changed by the guest since the last clear_dirty_blocks().
  const std::vector<u8>& dirty_blocks() const { return dirty_blk_; }
  bool any_dirty_block() const { return dirty_any_; }
  void clear_dirty_blocks() { std::fill(dirty_blk_.begin(), dirty_blk_.end(), 0); dirty_any_ = false; }

  void set_pc_provider(std::function<u32()> f) { pc_ = std::move(f); }
  // Called when the interrupt register changes (INT line); optional.
  std::function<void(bool)> on_interrupt;

  u16 interrupt_reg() const { return int_; }
  u64 commands_executed() const { return ncmds_; }

  // Direct register access for tests (offsets relative to the window).
  u16 reg16(u32 off) const;

 private:
  u16 read_hw(u32 off);
  void write_hw(u32 off, u16 v);
  u8* window_byte(u32 off, bool write);
  void execute(u16 cmd);
  void complete(u16 int_bits);
  u32 cur_block() const;
  u32 cur_page() const;
  u8* buffer_main(u32 bsa);
  u8* buffer_spare(u32 bsa);
  u32 pc() const { return pc_ ? pc_() : 0; }

  u32 base_;
  u16 mfr_, dev_, ver_;
  std::vector<u8> main_, spare_;
  u8 bootram_[1024];
  u8 dataram_[2][kPageSize];
  u8 spareram_[2][kSpareSize];
  u16 sa_[8] = {};
  u16 start_buf_ = 0, cmd_ = 0, sysc1_ = 0x40C0, status_ = 0, int_ = 0x8010, start_blk_ = 0, ecc_status_ = 0;
  std::vector<u8> lock_;            // per block: 0 locked, 1 unlocked, 2 locked tight
  std::vector<u32> multi_erase_;    // blocks queued by 0x95
  bool dirty_ = false, dirty_any_ = false;
  std::vector<u8> dirty_blk_ = std::vector<u8>(kBlocks, 0);
  void mark_dirty(u32 blk) { dirty_ = dirty_any_ = true; if (blk < kBlocks) dirty_blk_[blk] = 1; }
  u64 ncmds_ = 0;
  std::function<u32()> pc_;
};

}  // namespace taurus
