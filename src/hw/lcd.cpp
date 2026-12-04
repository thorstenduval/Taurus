#include "hw/lcd.h"

#include <cstdio>

namespace taurus {

void Lcd::set_window(u32 x0, u32 y0, u32 x1, u32 y1) {
  if (x1 >= kWidth) x1 = kWidth - 1;
  if (y1 >= kHeight) y1 = kHeight - 1;
  if (x0 > x1) x0 = x1;
  if (y0 > y1) y0 = y1;
  x0_ = x0; y0_ = y0; x1_ = x1; y1_ = y1;
  cx_ = x0; cy_ = y0;
}

void Lcd::push_rgb888(u8 r, u8 g, u8 b) {
  fb_[cy_ * kWidth + cx_] = (static_cast<u32>(r) << 16) | (static_cast<u32>(g) << 8) | b;
  ++written_;
  if (++cx_ > x1_) {
    cx_ = x0_;
    if (++cy_ > y1_) {
      cy_ = y0_;
      ++frames_;
    }
  }
}

void Lcd::push_rgb565(u16 v) {
  u8 r = static_cast<u8>((v >> 11) & 0x1F), g = static_cast<u8>((v >> 5) & 0x3F), b = static_cast<u8>(v & 0x1F);
  push_rgb888(static_cast<u8>((r << 3) | (r >> 2)), static_cast<u8>((g << 2) | (g >> 4)), static_cast<u8>((b << 3) | (b >> 2)));
}

bool Lcd::save_ppm(const std::string& path) const {
  std::FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) return false;
  std::fprintf(f, "P6\n%u %u\n255\n", kWidth, kHeight);
  for (u32 p : fb_) {
    unsigned char rgb[3] = {static_cast<unsigned char>(p >> 16), static_cast<unsigned char>(p >> 8), static_cast<unsigned char>(p)};
    std::fwrite(rgb, 1, 3, f);
  }
  std::fclose(f);
  return true;
}

}  // namespace taurus
