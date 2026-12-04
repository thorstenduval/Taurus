// Device model tests: OneNAND, printf formatter, scheduler, interrupt controller.
#include <cstring>

#include "check.h"
#include "debug/printf_fmt.h"
#include "hw/cbus.h"
#include "hw/intc.h"
#include "hw/keypad.h"
#include "hw/lcd.h"
#include "hw/onenand.h"
#include "machine/scheduler.h"

using namespace taurus;

namespace {
void w16(OneNand& n, u32 off, u16 v) { n.write(off, v, 2); }
u16 r16(OneNand& n, u32 off) { return static_cast<u16>(n.read(off, 2)); }

// Load page `page` of block `blk` into DataRAM0 (start buffer 0x0800 = BSA 8, 4 sectors).
void load_page(OneNand& n, u32 blk, u32 page) {
  w16(n, OneNand::REG_SA1, static_cast<u16>(blk));
  w16(n, OneNand::REG_SA1 + 2, 0);
  w16(n, OneNand::REG_SA8, static_cast<u16>(page << 2));
  w16(n, OneNand::REG_START_BUF, 0x0800);
  w16(n, OneNand::REG_INT, 0);
  w16(n, OneNand::REG_CMD, 0x0000);
}

std::string fmt(const std::string& f, std::initializer_list<u32> args) {
  u32 regs[4] = {0, 0, 0, 0};
  std::vector<u32> a(args);
  size_t i = 0;
  dbg::ArgStream s(regs, 4, [&](u32 off) { (void)off; return i < a.size() ? a[i++] : 0u; });
  return dbg::format_printf(f, s, [](u32) { return std::string("str"); });
}
}  // namespace

TEST(onenand_ids) {
  OneNand n;
  CHECK_EQ(r16(n, OneNand::REG_MFR), 0x00EC);
  CHECK_EQ(r16(n, OneNand::REG_DEV), 0x0030);
  CHECK_EQ(r16(n, OneNand::REG_DBUF_SIZE), 0x0800);
  CHECK_EQ(n.read(OneNand::REG_MFR, 4), 0x003000ECu);
}

TEST(onenand_load_page_and_interrupt) {
  OneNand n;
  u8 img[0x20000 + 8192];
  for (size_t i = 0; i < sizeof img; ++i) img[i] = static_cast<u8>(i * 7 + (i >> 8));
  n.load_image(img, sizeof img, 0);
  load_page(n, 1, 2);  // flash offset 0x20000 + 2*2048
  CHECK_EQ(r16(n, OneNand::REG_INT) & 0x8080, 0x8080);
  CHECK_EQ(r16(n, OneNand::REG_STATUS), 0);
  CHECK_EQ(r16(n, OneNand::REG_ECC_STATUS), 0);
  size_t off = 0x20000 + 2 * 2048;
  CHECK_EQ(r16(n, 0x400), img[off] | (img[off + 1] << 8));
  CHECK_EQ(n.read(0x400 + 2044, 4), static_cast<u32>(img[off + 2044]) | (img[off + 2045] << 8) | (img[off + 2046] << 16) |
                                        (static_cast<u32>(img[off + 2047]) << 24));
  w16(n, OneNand::REG_INT, 0);  // clears
  CHECK_EQ(r16(n, OneNand::REG_INT), 0);
}

TEST(onenand_program_and_erase) {
  OneNand n;
  // Blank flash reads 0xFF.
  load_page(n, 3, 0);
  CHECK_EQ(r16(n, 0x400), 0xFFFF);
  // Fill DataRAM0 and program page 0 of block 3.
  for (u32 i = 0; i < 2048; i += 2) w16(n, 0x400 + i, 0xA55A);
  w16(n, OneNand::REG_SA1, 3);
  w16(n, OneNand::REG_SA8, 0);
  w16(n, OneNand::REG_START_BUF, 0x0800);
  w16(n, OneNand::REG_INT, 0);
  w16(n, OneNand::REG_CMD, 0x0080);
  CHECK(r16(n, OneNand::REG_INT) & OneNand::INT_WRITE);
  CHECK_EQ(n.main_data()[3 * OneNand::kBlockSize], 0x5A);
  // Programming can only clear bits.
  for (u32 i = 0; i < 2048; i += 2) w16(n, 0x400 + i, 0xFF0F);
  w16(n, OneNand::REG_INT, 0);
  w16(n, OneNand::REG_CMD, 0x0080);
  CHECK_EQ(n.main_data()[3 * OneNand::kBlockSize], 0x0A);
  CHECK_EQ(n.main_data()[3 * OneNand::kBlockSize + 1], 0xA5);
  // Erase the block.
  w16(n, OneNand::REG_INT, 0);
  w16(n, OneNand::REG_CMD, 0x0094);
  CHECK(r16(n, OneNand::REG_INT) & OneNand::INT_ERASE);
  CHECK_EQ(n.main_data()[3 * OneNand::kBlockSize], 0xFF);
}

TEST(onenand_spare_and_reset) {
  OneNand n;
  n.spare_data()[(2 * 64 + 1) * OneNand::kSpareSize + 5] = 0x42;  // block 2 page 1 spare byte 5
  w16(n, OneNand::REG_SA1, 2);
  w16(n, OneNand::REG_SA8, 1 << 2);
  w16(n, OneNand::REG_START_BUF, 0x0801);
  w16(n, OneNand::REG_INT, 0);
  w16(n, OneNand::REG_CMD, 0x0013);  // load spare
  CHECK_EQ(n.read(0x10020 + 4, 2) >> 8, 0x42);
  w16(n, OneNand::REG_CMD, 0x00F0);
  CHECK(r16(n, OneNand::REG_INT) & OneNand::INT_RESET);
}

TEST(printf_formatter) {
  CHECK(fmt("a%db", {5}) == "a5b");
  CHECK(fmt("%08X|%x|%X", {0xBEEF, 0xff, 0xab}) == "0000BEEF|ff|AB");
  CHECK(fmt("%d %i %u", {static_cast<u32>(-3), 7, 0xFFFFFFFFu}) == "-3 7 4294967295");
  CHECK(fmt("%5d|%-5d|%05d", {42, 42, 42}) == "   42|42   |00042");
  CHECK(fmt("%s %c %%", {1, 'z'}) == "str z %");
  CHECK(fmt("%p", {0x10}) == "0x10");
  CHECK(fmt("%lu %lx", {10, 255}) == "10 ff");
  CHECK(fmt("%3sX", {1}) == "strX");
  // doubles use an even register pair: with first_reg = 1, %lf skips r1 and takes r2:r3
  u32 regs[4] = {0, 0xDEAD, 0, 0x3FF80000};  // 1.5
  dbg::ArgStream s(regs, 1, [](u32) { return 0u; });
  CHECK(dbg::format_printf("%.2lf", s, [](u32) { return std::string(); }) == "1.50");
  // stack arguments after r3
  u32 r2[4] = {0, 1, 2, 3};
  u32 stack[2] = {4, 5};
  dbg::ArgStream s2(r2, 1, [&](u32 off) { return stack[off / 4]; });
  CHECK(dbg::format_printf("%d%d%d%d%d", s2, [](u32) { return std::string(); }) == "12345");
}

TEST(scheduler_orders_events) {
  Scheduler s;
  std::string log;
  s.schedule(20, [&] { log += "b"; });
  s.schedule(10, [&] { log += "a"; });
  u64 id = s.schedule(15, [&] { log += "x"; });
  CHECK(s.cancel(id));
  CHECK_EQ(s.next_time(), 10);
  s.advance(12);
  CHECK(log == "a");
  s.advance_to(100);
  CHECK(log == "ab");
  CHECK(s.empty());
}

TEST(intc_enable_pending_ack) {
  Intc ic;
  bool line = false;
  ic.on_irq_line = [&](bool l) { line = l; };
  ic.raise(0xDD);
  CHECK(!line);                       // not enabled yet
  ic.write(0x4000000C, 0xDD, 4);
  CHECK(line);
  CHECK_EQ(ic.read(0x40000008, 4), 0xDD);  // read acknowledges
  CHECK(!line);
  CHECK_EQ(ic.read(0x40000008, 4), 0xFFFFFFFFu);
  ic.raise(0xDD);
  ic.write(0x40000010, 0xFFFFFFFFu, 4);  // disable all
  CHECK(!line);
}

TEST(lcd_window_and_formats) {
  Lcd l;
  l.set_window(10, 20, 11, 21);  // 2x2
  l.push_rgb888(1, 2, 3);
  l.push_rgb888(4, 5, 6);
  l.push_rgb888(7, 8, 9);
  CHECK_EQ(l.frames(), 0u);
  l.push_rgb888(10, 11, 12);  // last pixel of the window: cursor wraps, one frame done
  CHECK_EQ(l.frames(), 1u);
  CHECK_EQ(l.pixel(10, 20), 0x010203u);
  CHECK_EQ(l.pixel(11, 20), 0x040506u);
  CHECK_EQ(l.pixel(10, 21), 0x070809u);
  CHECK_EQ(l.pixel(11, 21), 0x0A0B0Cu);
  CHECK_EQ(l.pixel(0, 0), 0u);
  l.set_window(0, 0, 0, 0);
  l.push_rgb565(0xF800);  // pure red
  CHECK_EQ(l.pixel(0, 0), 0xFF0000u);
  l.push_rgb565(0x07E0);  // pure green (wraps onto the same pixel)
  CHECK_EQ(l.pixel(0, 0), 0x00FF00u);
  l.push_rgb666(0x3F000);  // red 6 bits all set
  CHECK_EQ(l.pixel(0, 0) >> 16, 0xFCu);
  l.set_window(200, 300, 999, 999);  // clamped to the panel
  l.push_rgb888(1, 1, 1);
  CHECK_EQ(l.pixel(200, 300), 0x010101u);
}

TEST(lcd_interface_commands_and_pixels) {
  Lcd l;
  LcdInterface li(l);
  auto cmd = [&](u8 c) { li.write(0x20022604, 0x07600000, 4); li.write(0x20022610, c, 4); };
  auto data = [&](u32 word, u32 nbytes) { li.write(0x20022604, 0x07640000 | (nbytes - 1), 4); li.write(0x20022610, word, 4); };
  // window 2..3 x 4..5 via explicit bytes (big endian 16 bit pairs)
  cmd(0x2A); data(0x03000200u, 4);
  cmd(0x2B); data(0x05000400u, 4);
  cmd(0x2C);
  li.write(0x20022604, 0x87640000, 4);  // pixel stream (DMA path): 32-bit 0x00RRGGBB words
  li.write(0x20022610, 0x00102030u, 4);
  li.write(0x20022610, 0x00405060u, 4);
  CHECK_EQ(l.pixel(2, 4), 0x102030u);
  CHECK_EQ(l.pixel(3, 4), 0x405060u);
  // panel ID read
  cmd(0xDA);
  CHECK_EQ(li.read(0x20022610, 4), 0xE3u);
  CHECK(li.read(0x20022608, 4) & 8);
}

TEST(keypad_state_and_events) {
  Keypad k;
  int n = 0;
  Key last = Key::Count;
  bool lastdown = false;
  k.on_change = [&](Key key, bool down) { ++n; last = key; lastdown = down; };
  CHECK(k.set(Key::Ok, true));
  CHECK(!k.set(Key::Ok, true));  // no change, no event
  CHECK(k.down(Key::Ok));
  CHECK_EQ(n, 1);
  CHECK(last == Key::Ok && lastdown);
  k.set(Key::Num5, true);
  k.release_all();
  CHECK_EQ(k.state(), 0u);
  CHECK_EQ(n, 4);
}

TEST(pearl_interrupt_status_and_mask) {
  Pearl p;
  bool line = false;
  p.on_irq = [&](bool l) { line = l; };
  p.write(2, 0xFFFF);  // all masked
  p.raise_int(0);
  CHECK(!line);
  CHECK_EQ(p.read(1) & 1, 1);  // pending bit visible in the status register
  p.write(2, 0xFFFE);          // unmask bit 0
  CHECK(line);
  p.write(1, 1);               // write 1 acknowledges
  CHECK(!line);
  p.write(1, 0);  // (the stored value reads back like any register: the start-up self test relies on that)
  CHECK_EQ(p.read(1) & 1, 0);
}
