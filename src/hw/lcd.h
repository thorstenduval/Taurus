#pragma once
// Main display framebuffer: 240x320 panel (hardware.md: QVGA "SEIKO" module). The register interface at 0x20022600 is not
// decoded yet (see docs/hardware.md "LCD"); this class is the part that does not depend on it: a pixel store with an
// addressing window like a DCS panel's RAM, XRGB8888 output for the front end, and a PPM writer for headless runs.
#include <string>
#include <vector>

#include "common/types.h"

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
  void push_rgb666(u32 v) { push_rgb888(static_cast<u8>((v >> 10) & 0xFC), static_cast<u8>((v >> 4) & 0xFC), static_cast<u8>((v << 2) & 0xFC)); }

  const u32* pixels() const { return fb_.data(); }  // XRGB8888, row-major, kWidth*kHeight
  u32 pixel(u32 x, u32 y) const { return fb_[y * kWidth + x]; }
  u64 frames() const { return frames_; }  // completed windows (cursor wrapped from the last pixel back to the first)
  u64 pixels_written() const { return written_; }
  bool save_ppm(const std::string& path) const;

 private:
  std::vector<u32> fb_;
  u32 x0_ = 0, y0_ = 0, x1_ = kWidth - 1, y1_ = kHeight - 1, cx_ = 0, cy_ = 0;
  u64 frames_ = 0, written_ = 0;
};

}  // namespace taurus
