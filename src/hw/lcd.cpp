#include "hw/lcd.h"

#include "common/bits.h"
#include "common/env.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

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
      if (on_frame) on_frame();
    }
  }
}

void Lcd::push_words(const u8* src, u32 n) {
  while (n) {
    const u32 k = std::min(n, x1_ - cx_ + 1);  // up to the end of the window's current row
    u32* out = &fb_[cy_ * kWidth + cx_];
    for (u32 i = 0; i < k; ++i) out[i] = load_le32(src + i * 4) & 0xFFFFFFu;
    src += k * 4; n -= k; cx_ += k; written_ += k;
    if (cx_ > x1_) {
      cx_ = x0_;
      if (++cy_ > y1_) {
        cy_ = y0_;
        ++frames_;
        if (on_frame) on_frame();
      }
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


u32 LcdInterface::read(u32 addr, int size) {
  u32 off = addr & 0xFF;
  if (off == 0x08) return UnknownDevice::read(addr, size) | 0x8;  // always ready
  if (off == 0x10) {  // answer of a read command: panel ID registers (firmware table 0xF07D5B34: {0xE3, 0x91} -> 0x41)
    switch (cmd_) {
      case 0xDA: return 0xE3;
      case 0xDB: return 0x91;
      case 0xDC: return 0x01;
      default: return last_data_;
    }
  }
  return UnknownDevice::read(addr, size);
}

void LcdInterface::write(u32 addr, u32 val, int size) {
  UnknownDevice::write(addr, val, size);
  u32 off = addr & 0xFF;
  if (!log_ && TAURUS_ENV("TAURUS_LCDLOG")) log_ = true;
  if (off == 0x04) {
    ctrl_ = val;
    if (!(val & 0x80000000u) && (val & (1u << 18))) remaining_ = (val & 0x3FFFF) + 1;
    if (log_) std::printf("LCD ctrl %08x\n", val);
  } else if (off == 0x0C) {
    mode_ = val;
    if (log_) std::printf("LCD mode %08x\n", val);
  } else if (off == 0x3C && log_) {
    std::printf("LCD dma len %08x\n", val);
  } else if (off == 0x10) {
    last_data_ = val;
    if (ctrl_ & 0x80000000u) {
      pixel_word(val);
    } else if (!(ctrl_ & (1u << 18))) {
      command(static_cast<u8>(val));
    } else {
      for (int i = 0; i < 4 && remaining_ > 0; ++i, --remaining_) data_byte(static_cast<u8>(val >> (8 * i)));
    }
  }
}

void LcdInterface::command(u8 c) {
  cmd_ = c;
  nparam_ = 0;
  pix_n_ = 0;
  if (log_) std::printf("LCD cmd %02x\n", c);
  switch (c) {
    case 0x29: display_on_ = true; break;
    case 0x28: display_on_ = false; break;
    case 0x35: te_on_ = true; break;
    case 0x34: te_on_ = false; break;
    case 0x2C: lcd_.set_window(lcd_.win_x0(), lcd_.win_y0(), lcd_.win_x1(), lcd_.win_y1()); break;  // rewind the cursor
    default: break;
  }
}

void LcdInterface::data_byte(u8 b) {
  if (cmd_ == 0x2C || cmd_ == 0x3C) {  // RGB byte triples
    pix_[pix_n_++] = b;
    if (pix_n_ == 3) {
      lcd_.push_rgb888(pix_[0], pix_[1], pix_[2]);
      ++pixel_words_;
      pix_n_ = 0;
    }
    return;
  }
  if (nparam_ < 8) params_[nparam_++] = b;
  if (log_) std::printf("LCD param %02x (cmd %02x #%u)\n", b, cmd_, nparam_);
  if ((cmd_ == 0x2A || cmd_ == 0x2B) && nparam_ == 4) {
    u32 a = (static_cast<u32>(params_[0]) << 8) | params_[1], e = (static_cast<u32>(params_[2]) << 8) | params_[3];
    if (cmd_ == 0x2A) lcd_.set_window(a, lcd_.win_y0(), e, lcd_.win_y1());
    else lcd_.set_window(lcd_.win_x0(), a, lcd_.win_x1(), e);
  }
}

void LcdInterface::pixel_word(u32 w) {
  lcd_.push_rgb888(static_cast<u8>(w >> 16), static_cast<u8>(w >> 8), static_cast<u8>(w));
  ++pixel_words_;
}

}  // namespace taurus
