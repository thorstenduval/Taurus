#pragma once
// Main display framebuffer: 240x320 panel (hardware.md: QVGA "SEIKO" module). The register interface at 0x20022600 is not
// decoded yet (see docs/hardware.md "LCD"); this class is the part that does not depend on it: a pixel store with an
// addressing window like a DCS panel's RAM, XRGB8888 output for the front end, and a PPM writer for headless runs.
#include <functional>
#include <string>
#include <vector>

#include "common/types.h"
#include "hw/unknown.h"

namespace taurus {

class Lcd {
 public:
  static constexpr u32 kWidth = 240, kHeight = 320;
  Lcd() : fb_(kWidth * kHeight, 0) {}

  // Column/row window (inclusive) that pixel pushes fill, left to right then top to bottom, wrapping inside it.
  void set_window(u32 x0, u32 y0, u32 x1, u32 y1);
  void reset_window() { set_window(0, 0, kWidth - 1, kHeight - 1); }
  void push_rgb888(u8 r, u8 g, u8 b);
  void push_rgb565(u16 v);
  void push_words(const u8* le32, u32 n);  // n little-endian 0x00RRGGBB words; same as n calls of push_rgb888
  void push_rgb666(u32 v) { push_rgb888(static_cast<u8>((v >> 10) & 0xFC), static_cast<u8>((v >> 4) & 0xFC), static_cast<u8>((v << 2) & 0xFC)); }

  const u32* pixels() const { return fb_.data(); }  // XRGB8888, row-major, kWidth*kHeight
  u32 pixel(u32 x, u32 y) const { return fb_[y * kWidth + x]; }
  u32 win_x0() const { return x0_; }
  u32 win_y0() const { return y0_; }
  u32 win_x1() const { return x1_; }
  u32 win_y1() const { return y1_; }
  u64 frames() const { return frames_; }  // completed windows (cursor wrapped from the last pixel back to the first)
  u64 pixels_written() const { return written_; }
  bool save_ppm(const std::string& path) const;
  std::function<void()> on_frame;  // called when a window has been filled completely

 private:
  std::vector<u32> fb_;
  u32 x0_ = 0, y0_ = 0, x1_ = kWidth - 1, y1_ = kHeight - 1, cx_ = 0, cy_ = 0;
  u64 frames_ = 0, written_ = 0;
};


// Register interface of the LCD module at 0x20022600 (decoded from the kernel driver, docs/hardware.md "LCD interface"):
//   +0x04 control word: bit 31 = pixel stream (DMA path), bit 18 = data phase (else one command byte), low bits = length-1
//   +0x08 status (bit 3 = ready), +0x0C mode, +0x10 data FIFO (32-bit words), +0x14 command descriptor FIFO, +0x3C DMA length
// The panel behind it is a DCS-style controller: 0x2A/0x2B set the column/page window (4 parameter bytes each),
// 0x2C starts a memory write; pixels arrive as 32-bit words (DMA, 0x00RRGGBB) or as byte triples (R, G, B).
class LcdInterface : public UnknownDevice {
 public:
  explicit LcdInterface(Lcd& lcd) : UnknownDevice("lcd-20022600"), lcd_(lcd) {}
  u32 read(u32 addr, int size) override;
  void write(u32 addr, u32 val, int size) override;
  // DMA fast path: true if a word written to `addr` now is just the next pixel of a stream; then pixel_block() may take many at once.
  bool streaming(u32 addr) const { return (addr & 0xFF) == 0x10 && (ctrl_ & 0x80000000u) && !log_; }
  void pixel_block(const u8* le32, u32 n) { lcd_.push_words(le32, n); pixel_words_ += n; }
  u64 pixel_words() const { return pixel_words_; }
  bool display_on() const { return display_on_; }
  bool te_on() const { return te_on_; }  // tearing-effect (vsync) output enabled (commands 0x35 / 0x34)

 private:
  void command(u8 c);
  void data_byte(u8 b);
  void pixel_word(u32 w);
  Lcd& lcd_;
  u32 ctrl_ = 0, last_data_ = 0, remaining_ = 0, nparam_ = 0, mode_ = 0;
  u8 cmd_ = 0, params_[8] = {}, pix_[3] = {};
  u32 pix_n_ = 0;
  bool display_on_ = false, te_on_ = false, log_ = false;
  u64 pixel_words_ = 0;
};

}  // namespace taurus
