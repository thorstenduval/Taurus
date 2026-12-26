#include <map>
#include <memory>
#include <functional>
#include <algorithm>
#include <vector>
#include "machine/raps2.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>

#include "boot/bootrom.h"
#include "common/env.h"
#include "common/log.h"
#include "boot/hle_patches.h"
#include "boot/hle_inject.h"
#include "debug/fwhooks.h"

namespace taurus {

void Raps2::schedule_rtc_minute(std::shared_ptr<u64> gen) {
  const u64 g = ++*gen;
  sched.schedule(pearl.cycles_to_minute(), [this, gen, g] {
    if (g != *gen) return;
    pearl.rtc_minute();
    schedule_rtc_minute(gen);
  });
}

// Tearing-effect line of the display: one pulse per refresh (60 Hz) on GPIO pin 0x19, IRQ 0xD0. The display driver (0xF02FCCDE..)
// sends 0x35 (TE on), enables the pin and starts the pixel DMA of a large update only at the next pulse, which disables it again.
void Raps2::schedule_vsync() {
  if (vsync_scheduled_ || !(gpio_en_[0] & kTePin)) return;
  vsync_scheduled_ = true;
  const u64 frame = kCpuHz / 60;
  sched.schedule(frame - now() % frame, [this] {
    vsync_scheduled_ = false;
    if (!(gpio_en_[0] & kTePin)) return;
    if (lcd_if.te_on()) {
      gpio_pending_[0] |= kTePin;
      intc.raise(0xD0);
    }
    schedule_vsync();
  });
}

Raps2::Raps2(const MachineConfig& cfg) : cpu(bus), nand(0), config(cfg) {
  fw_log = [this](const std::string& tag, const std::string& msg) {
    std::string line = "[" + tag + "] " + msg;
    fw_log_lines.push_back(line);
    std::printf("%s\n", line.c_str());
    std::fflush(stdout);
  };
  build_memory_map();
  // Input: a key change raises the GPIO interrupt (0xCD); the power key also raises PEARL interrupt bit 0, which the
  // PEARL model forwards to the secondary interrupt mux (IRQ 0xD5) unless masked.
  keypad.on_change = [this](Key k, bool d) {
    key_trace_until_ = now() + 300000000ull;
    keypad_changed(k, d);
  };
  pearl.on_irq = [this](bool line) {
    if (line) intc.raise(0xD5);
  };
  // Pearl RTC (Retu-style status bits: 2 second, 3 minute, 4 day, 5 alarm). The firmware unmasks the minute and alarm bits (reg 2 =
  // 0xFDD7); the S40 clock refreshes on the minute interrupt. TAURUS_NORTC=1 disables the interrupt.
  pearl.hz = kCpuHz;
  pearl.now_fn = [this] { return now(); };
  if (!std::getenv("TAURUS_NORTC")) {
    auto gen = std::make_shared<u64>(0);  // setting the clock moves the minute boundary: events of older generations are void
    pearl.on_rtc_set = [this, gen] { schedule_rtc_minute(gen); };
    schedule_rtc_minute(gen);
  }
  if (const char* e = std::getenv("TAURUS_LCDDUMP")) {  // prefix: save every completed frame as PREFIX_<n>.ppm
    std::string prefix = e;
    lcd.on_frame = [this, prefix] {
      std::string f = prefix + "_" + std::to_string(lcd.frames()) + ".ppm";
      lcd.save_ppm(f);
      u8 t = 0xFF;
      read_guest(0xD9C332A6, &t, 1);
      std::printf("LCD frame %llu saved to %s at cycle %llu task=%02x pc=%08x\n", static_cast<unsigned long long>(lcd.frames()), f.c_str(),
                  static_cast<unsigned long long>(now()), t, cpu.pc());
    };
  }
  task_sampling_ = std::getenv("TAURUS_TASKS") != nullptr;
  if (const char* e = std::getenv("TAURUS_TRACETASK")) trace_task_ = std::strcmp(e, "seq") == 0 ? 0x100 : static_cast<int>(std::strtoul(e, nullptr, 16));
  if (const char* e = std::getenv("TAURUS_TRACEFROM")) trace_from_ = std::strtoull(e, nullptr, 0);
  if (const char* e = std::getenv("TAURUS_SAMPLE")) {  // "lo:hi" instruction-count window: print pc after each slice
    sample_lo_ = std::strtoull(e, nullptr, 0);
    const char* c = std::strchr(e, ':');
    sample_hi_ = c ? std::strtoull(c + 1, nullptr, 0) : ~0ull;
  }
}

// Keypad matrix: 4 columns (output pins 0x28,0x29,0x2B,0x2C = GPIO bits 8,9,11,12) x 7 rows (input pins 0x20-0x25,0x27 = bits
// 0-5,7); a key pulls its row bit low while its column is driven low. The scan code (kernel 0xF01F0C04) numbers keys row*4+col
// and the keyboard server translates them with the table at 0xF07C0FD6 (20-byte entries): row 0 = E003 E00D E00E E061,
// row 1 = E005 E007 E008 E05F, rows 2-5 = '1','2','3',E000 / '4','5','6',E00A / '7','8','9',E00B / '*','0','#',E05C,
// row 6 = E004 E00C E000 E060 (E00D/E00E/E007/E008 auto-repeat fast = the four arrows). Which host key sits where is
// decided empirically (docs/kernel.md "Keypad"); Raw0+n presses matrix position n directly.
// Verified on the running UI (user test, session 10): pos0 left soft, pos24 right soft, pos25 centre/select, pos1 = LEFT, pos2 = RIGHT,
// pos5 = UP, pos6 = DOWN, digits. Call (pos 4) is a guess from the
// scan-code table order (E005). End is the power key (Pearl). Pos 27 = music key; pos 3 (E061), 7 (E05F), 26 are unassigned.
static const struct { Key k; int pos; } kKeyMatrix[] = {
  {Key::SoftLeft, 0}, {Key::Left, 1}, {Key::Right, 2},
  {Key::Call, 4}, {Key::Up, 5}, {Key::Down, 6},
  {Key::Num1, 8}, {Key::Num2, 9}, {Key::Num3, 10},
  {Key::Num4, 12}, {Key::Num5, 13}, {Key::Num6, 14},
  {Key::Num7, 16}, {Key::Num8, 17}, {Key::Num9, 18},
  {Key::Star, 20}, {Key::Num0, 21}, {Key::Hash, 22},
  {Key::SoftRight, 24}, {Key::Ok, 25},
};
static const int kColBit[4] = {8, 9, 11, 12};
static const int kRowBit[7] = {0, 1, 2, 3, 4, 5, 7};

bool Raps2::matrix_key_down(int pos) const {
  for (const auto& e : kKeyMatrix)
    if (e.pos == pos && keypad.down(e.k)) return true;
  return keypad.down(static_cast<Key>(static_cast<int>(Key::Raw0) + pos));
}

u32 Raps2::keypad_matrix_read() const {
  u32 v = 0xFFFFFFFFu;
  u32 driven = gpio_dir_ & ~gpio_out_;  // output pins at level 0
  for (int pos = 0; pos < 28; ++pos)
    if (matrix_key_down(pos) && ((driven >> kColBit[pos & 3]) & 1)) v &= ~(1u << kRowBit[pos >> 2]);
  return v;
}

// GPIO pin interrupts (pins 0x20..0x3F = group 1 at 0x20038234/+0x240..): a falling row line with a driven column latches
// the pin's pending bit; IRQ 0xC4 serves pins 0x20..0x2D. Kernel handler 0xF05EB6BC reads 0x20038230+4g (pending & enabled)
// and 0x200382F0 (lowest pending pin, -1 = none), acks through 0x20038280+4g (write mask), enable set 0x240+4g, clear 0x250+4g.
void Raps2::gpio_irq_update() {
  if (gpio_pending_[1] & gpio_en_[1] & 0x3FFFu) intc.raise(0xC4);
}

void Raps2::keypad_changed(Key k, bool down) {
  if (k == Key::Power || k == Key::End) {  // one key on this phone, wired to Pearl: interrupt 0, level in reg 22 bit 0 (polled, 0xF01F0FC8)
    pearl.set(22, static_cast<u16>((pearl.stored(22) & ~1u) | (down ? 1 : 0)));
    if (down) pearl.raise_int(0);
    return;
  }
  if (!down) return;
  // A press while the columns are driven low pulls the row low: pending edge. (A press during a scan is seen by the scan itself.)
  u32 driven = gpio_dir_ & ~gpio_out_;
  for (int pos = 0; pos < 28; ++pos)
    if (matrix_key_down(pos) && ((driven >> kColBit[pos & 3]) & 1)) gpio_pending_[1] |= 1u << kRowBit[pos >> 2];
  gpio_irq_update();
}

UnknownDevice* Raps2::add_stub(const char* name, u32 base, u32 size) {
  auto d = std::make_unique<UnknownDevice>(name);
  d->set_pc_provider([this] { return cpu.pc(); });
  bus.map_mmio(base, size, d.get(), name);
  stubs_.push_back(std::move(d));
  return stubs_.back().get();
}

UnknownDevice* Raps2::stub(const std::string& name) {
  for (auto& s : stubs_)
    if (s->name() == name) return s.get();
  return nullptr;
}

void Raps2::dsp_semaphore_written(UnknownDevice* dev, u32 addr, u32 val) {
  if (addr < 0x20038B04 || addr > 0x20038B18 || (addr & 3) || val != 0xFFFFFFFFu) return;
  if (TAURUS_ENV("TAURUS_SEMLOG")) std::printf("SEM write -1 %08x now=%llu pc=%08x\n", addr, (unsigned long long)now(), cpu.pc());
  dev->preset(addr, 1);  // answered at once (it used to take 40 cycles of spinning per handshake)
}

// OS timers (0x20039280 -> IRQ 0xDD, 0x20040280 -> IRQ 0xB2): a signed 32-bit down-counter at 38.4 MHz (7.8 MCU cycles
// per tick). +0x24 writes set it, +0x28 writes ADD to it, +0x24 reads return it (it keeps counting below zero after the
// expiry: kernel 0xF05EA702 handles a negative reading). The IRQ is raised when the counter crosses zero downwards,
// i.e. when a write leaves it <= 0 while it was > 0 before, or when it runs down. Deduced from the timer queue code at
// 0xF05EA560..0xF05EA730 (insert: new earlier entry -> +0x28 = new - current; ISR: +0x28 = next delta, -1 = empty).
int64_t Raps2::timer_value(int t) const {
  int64_t el = static_cast<int64_t>((now() - timer_t0_[t]) * 10 / 78);
  return timer_c0_[t] - el;
}

void Raps2::timer_set(int t, int64_t value, bool add) {
  static const u32 irq[2] = {0xDD, 0xB2};
  int64_t before = timer_enabled_[t] ? timer_value(t) : 0;
  int64_t v = add ? before + value : value;
  v = static_cast<int32_t>(static_cast<u32>(v));  // 32-bit wrap
  if (TAURUS_ENV("TAURUS_TIMERLOG"))
    std::printf("TIMER%d %s %lld -> %lld (before %lld) now=%llu pc=%08x\n", t, add ? "add" : "set", static_cast<long long>(value),
                static_cast<long long>(v), static_cast<long long>(before), static_cast<unsigned long long>(now()), cpu.pc());
  timer_c0_[t] = v;
  timer_t0_[t] = now();
  if (timer_event_[t]) sched.cancel(timer_event_[t]);
  timer_event_[t] = 0;
  if (!timer_enabled_[t]) return;
  u64 delay = 0;
  bool fire = false;
  if (v > 0) {
    delay = static_cast<u64>(v) * 78 / 10 + 1;
    fire = true;
  } else if (before > 0 || !add) {  // crossed zero by this write
    delay = 1;
    fire = true;
  }
  if (fire)
    timer_event_[t] = sched.schedule(delay, [this, t] {
      timer_event_[t] = 0;
      if (TAURUS_ENV("TAURUS_TIMERLOG")) std::printf("TIMER%d FIRE now=%llu\n", t, static_cast<unsigned long long>(now()));
      intc.raise(irq[t]);
    });
}

void Raps2::timer_enable(int t, bool on) {
  if (on == timer_enabled_[t]) return;
  timer_enabled_[t] = on;
  if (!on) {
    if (timer_event_[t]) sched.cancel(timer_event_[t]);
    timer_event_[t] = 0;
  } else {
    timer_c0_[t] = timer_c0_[t] > 0 ? timer_c0_[t] : -1;  // restarted with the old counter: do not fire by itself
    timer_t0_[t] = now();
  }
}

void Raps2::dma_start(int ch) {
  UnknownDevice* d = stub("per-20040000");
  u32 base = 0x20040C00u + static_cast<u32>(ch) * 0x400u;
  u32 src = d->stored(base + 0x14), dst = d->stored(base + 0x20), unit = d->stored(base + 0x18);
  u32 count = d->stored(base + 0x2C) + 1;
  if (unit != 1 && unit != 2 && unit != 4) unit = 4;
  bool fixed_dst = dst >= 0x20000000u && dst < 0x30000000u;
  if (TAURUS_ENV("TAURUS_DMALOG"))
    std::printf("DMA%d start src=%08x dst=%08x unit=%u count=%u (%s) pc=%08x\n", ch, src, dst, unit, count,
                fixed_dst ? "peripheral" : "memory", cpu.pc());
  if (TAURUS_ENV("TAURUS_DMALOG") && unit == 4) {  // how much of the source is not black
    u32 nz = 0, first = 0;
    for (u32 i = 0; i < count; ++i) { u32 v = bus.read32(src + i * 4); if (v & 0xFFFFFF) { if (!nz) first = v; ++nz; } }
    std::printf("DMA%d source: %u non-zero pixels, first %08x\n", ch, nz, first);
    if (const char* dp = TAURUS_ENV("TAURUS_DMADUMP")) {  // raw source words of every frame push
      static int nd = 0;
      std::string fn = std::string(dp) + "_" + std::to_string(++nd) + ".bin";
      if (FILE* f = std::fopen(fn.c_str(), "wb")) {
        for (u32 i = 0; i < count; ++i) { u32 v = bus.read32(src + i * 4); std::fwrite(&v, 4, 1, f); }
        std::fclose(f);
      }
    }
  }
  for (u32 i = 0; i < count; ++i) {
    // Frame pushes: everything between the first and the last word goes to the panel a memory page at a time.
    if (i && unit == 4 && fixed_dst && !(src & 3) && (dst & ~0xFFu) == 0x20022600u && lcd_if.streaming(dst)) {
      while (i + 1 < count) {
        const u8* p = bus.host_ptr(src);
        if (!p) break;
        const u32 k = std::min(count - 1 - i, (0x1000u - (src & 0xFFF)) / 4);
        lcd_if.pixel_block(p, k);
        i += k; src += k * 4;
      }
    }
    u32 v = unit == 4 ? bus.read32(src) : unit == 2 ? bus.read16(src) : bus.read8(src);
    u32 da = fixed_dst ? dst : dst + i * unit;
    if (unit == 4) bus.write32(da, v);
    else if (unit == 2) bus.write16(da, static_cast<u16>(v));
    else bus.write8(da, static_cast<u8>(v));
    src += unit;
  }
  dma_busy_[ch] = true;
  u64 delay = 200 + static_cast<u64>(count) * 4;  // rough: 4 cycles per transfer
  dma_event_[ch] = sched.schedule(delay, [this, ch] {
    dma_event_[ch] = 0;
    dma_busy_[ch] = false;
    intc.raise(5 + static_cast<u32>(ch));
  });
}

void Raps2::build_memory_map() {
  nand.set_pc_provider([this] { return cpu.pc(); });
  bus.map_mmio(0x00000000, 0x00020000, &nand, "onenand-cs0");
  // CS1 (0x04000000): no second OneNAND fitted. Logged stub; reads return 0 (invalid manufacturer id).
  add_stub("cs1-absent", 0x04000000, 0x00020000);
  bus.map_ram(0x08000000, 0x4000, "sram");
  bus.map_ram(0x10000000, config.sdram_mb << 20, "sdram");
  add_stub("emif-14000000", 0x14000000, 0x1000);
  UnknownDevice* p2 = add_stub("per-20020000", 0x20020000, 0x4000);
  // 0x20022600: LCD module interface (src/hw/lcd.cpp, kernel driver 0xF02F97A0..).
  lcd_if.set_pc_provider([this] { return cpu.pc(); });
  bus.map_mmio(0x20022600, 0x100, &lcd_if, "lcd");
  UnknownDevice* p3 = add_stub("per-20030000", 0x20030000, 0xA000);
  // 0x20039B4C: serial-transfer control (ADA 0x692..0x734 writes 0x9480/0xF480 words and waits for bit 4).
  // Bit 4 = transfer done: report done immediately.
  // The same routine drives more instances at a 0x40 stride (status at +0xC): 0x20039A80, AC0, B00, B40.
  for (u32 a : {0x20039A8Cu, 0x20039ACCu, 0x20039B0Cu, 0x20039B4Cu}) p3->override_read_fn(a, [](u32 stored) { return stored | 0x10; });
  // 0x20039480: free-running timer block (kernel delay loop at MCUSW 0xF0310BC2, ADA 0x1760):
  //   +0x0C fine counter 0..1171 (1172 ticks = one 32.768 kHz period, i.e. a 38.4 MHz clock),
  //   +0x10 coarse counter: 32 bits, counts 32.768 kHz periods, +0x14 latch (write).
  // The coarse counter is the kernel's system clock: 0xF047962C extends it to 64 bits (new < old = it wrapped, +2^32 ticks) and
  // 0xF0479656 makes milliseconds of it (Java's time, ...). Never make it narrower: each early wrap is a jump of 36 hours.
  // The MCU runs at 299.52 MHz and we count one cycle per instruction: 9140.625 = 73125 / 8 cycles per period.
  p3->override_read_fn(0x2003948C, [this](u32) { return static_cast<u32>((now() * 8 % 73125) * 1172 / 73125); });
  p3->override_read_fn(0x20039490, [this](u32) { return static_cast<u32>(now() * 8 / 73125); });
  // 0x20038B04..B18: MCU/DSP semaphore registers (6 words). The kernel writes -1 to mark one "not ready" and then
  // spins until its value is >= 1 (MCUSW 0xF05EB640); the DSP side sets them when its boot code is up. We have no
  // DSP, so HLE the DSP: shortly after the MCU writes -1 the register becomes 1 (see docs/hardware.md).
  // 0x20039280: OS tick timer (kernel init at MCUSW 0xF05DF67E: +0x0C = 0x493 period, +0x10 = 0xE0000000 control).
  // The period counts the same 38.4 MHz clock as the counter at 0x20039480 (0x493+1 = one 32.768 kHz period).
  // Raises IRQ 0xDD periodically (the source the kernel enables right after programming the timer).
  // 0x20038B20: semaphore taken by the deep-sleep routine copied to SRAM (kernel 0xF010B5D4 -> 0x080038BC: waits for >= 1).
  p3->preset(0x20038B20, 1);
  if (std::getenv("TAURUS_KEYTRACE"))
    p3->trace_if = [this](u32 a) {
      return now() < key_trace_until_ && ((a >= 0x20031C00 && a < 0x20031D00) || (a >= 0x20038100 && a < 0x20038300));
    };
  p3->on_write = [this, p3](u32 addr, u32 val) {
    dsp_semaphore_written(p3, addr, val);
    // GPIO output latches used by the keypad matrix scan (kernel 0xF0370EF8: level 1 -> write the pin bit to +0xC4, level 0
    // -> write it to +0xC8 of the 0x20031C00 block). The four column pins are bits 8, 9, 11, 12.
    if (addr == 0x20031CC4) gpio_out_ |= val;
    if (addr == 0x20031CC8) gpio_out_ &= ~val;
    if (addr == 0x20031CF8) gpio_dir_ |= val;    // direction set (pin function "output")
    if (addr == 0x20031CF4) gpio_dir_ &= ~val;   // direction clear (input)
    if (addr >= 0x20038240 && addr < 0x20038250) { gpio_en_[(addr >> 2) & 3] |= val; gpio_irq_update(); schedule_vsync(); }
    if (addr >= 0x20038250 && addr < 0x20038260) gpio_en_[(addr >> 2) & 3] &= ~val;
    if (addr >= 0x20038280 && addr < 0x20038290) { gpio_pending_[(addr >> 2) & 3] &= ~val; gpio_irq_update(); }
    // I2C master (kernel driver 0xF0600AA0.., ISR 0xF06013C2, IRQ 0x75, bus 1 at 0x20030900): +8 status (write clears bits),
    // +0x24 command (bit 0 = go). Every transfer is acknowledged and completes after a short delay (status bit 0 = done,
    // handler 0xF0601B30 calls the client callback with "ok"); read data is not modelled (buffers stay as they are).
    if (TAURUS_ENV("TAURUS_I2CLOG") && addr >= 0x20030900 && addr < 0x20030940) {
      u8 t = 0xFF;
      read_guest(0xD9C332A6, &t, 1);
      std::printf("I2C t=%.3f task=%02x %08x = %08x pc=%08x\n", static_cast<double>(now()) / static_cast<double>(kCpuHz), t, addr, val, cpu.pc());
    }
    if (addr == 0x20030908) i2c_status_ &= ~val;
    if (addr == 0x20030924 && (val & 1) && val != 0x8080) {
      sched.schedule(2000, [this] {
        i2c_status_ |= 1;
        intc.raise(0x75);
      });
    }
    if (addr == 0x20039284) timer_enable(0, val & 1);
    if (addr == 0x200392A4) timer_set(0, static_cast<int32_t>(val), false);
    if (addr == 0x200392A8) timer_set(0, static_cast<int32_t>(val), true);
  };
  // 0x20038224: GPIO input levels. Keypad rows are bits 0-5 and 7 (pins 0x20..0x27, active low when a key of a driven
  // column is down); everything else reads high.
  p3->override_read_fn(0x20038224, [this](u32) { return keypad_matrix_read(); });
  for (int g = 0; g < 4; ++g)
    p3->override_read_fn(0x20038230 + 4 * g, [this, g](u32) { return gpio_pending_[g] & gpio_en_[g]; });
  p3->override_read_fn(0x200382F0, [this](u32) {
    for (int g = 0; g < 3; ++g)
      if (u32 m = gpio_pending_[g] & gpio_en_[g]) return static_cast<u32>(g * 32 + __builtin_ctz(m));
    return 0xFFFFFFFFu;
  });
  p3->override_read_fn(0x200392A4, [this](u32) { return static_cast<u32>(timer_value(0)); });
  // Timer 0 sync handshake (kernel 0xF05DF6A4: writes 1 to +0x18, waits for +0x20 == 5, writes 0 when done).
  p3->override_read_fn(0x200392A0, [p3](u32) { return p3->stored(0x20039298) == 1 ? 5u : 0u; });
  // 0x20030910: status of a peripheral at 0x20030900 (kernel init 0xF0600980: writes +0x24 = 0x8080, then spins on
  // bit 0). Unknown device; report ready.
  p3->override_read_fn(0x20030908, [this](u32) { return i2c_status_; });
  p3->override_read_fn(0x20030910, [](u32 stored) { return stored | 1; });
  // 0x20036704: kernel 0xF02431A2 writes 2 and spins until bit 2 is set (PLL/clock-unit "done" bit). Report done.
  p3->override_read_fn(0x20036704, [](u32 stored) { return stored | 4; });
  UnknownDevice* p4 = add_stub("per-20040000", 0x20040000, 0x3000);
  // 0x20040280: second one-shot timer, same layout as 0x20039280 (+4 enable, +0x24 countdown, +0x28 adjust), IRQ 0xB2.
  // Kernel code 0xF05EA6F0: the 5 ms OS tick that drives the message timers (f0466b30). Without it no kernel timeout
  // (start-up waits, power-key timers) ever fires correctly.
  p4->on_write = [this, p4](u32 addr, u32 val) {
    // DMA controller: channel n at 0x20040C00 + n*0x400 (kernel driver 0xF05EAC58..0xF05EB05E, IRQ 5+n). Registers:
    // +4 enable, +8 start (write != 0) / busy (reads 1 while running, 0 when idle or done), +0x14 source (physical),
    // +0x18 unit bytes, +0x20 destination (physical; fixed when it is a peripheral), +0x2C count-1.
    for (int ch = 0; ch < 6; ++ch)
      if (addr == 0x20040C08u + static_cast<u32>(ch) * 0x400u) {
        if (val) dma_start(ch);
        else {
          dma_busy_[ch] = false;
          if (dma_event_[ch]) sched.cancel(dma_event_[ch]);
          dma_event_[ch] = 0;
        }
      }
    (void)p4;
    if (addr == 0x20040284) timer_enable(1, val & 1);
    if (addr == 0x200402A4) timer_set(1, static_cast<int32_t>(val), false);
    if (addr == 0x200402A8) timer_set(1, static_cast<int32_t>(val), true);
  };
  for (int ch = 0; ch < 6; ++ch)
    p4->override_read_fn(0x20040C08u + static_cast<u32>(ch) * 0x400u, [this, ch](u32) { return dma_busy_[ch] ? 1u : 0u; });
  p4->override_read_fn(0x200402A4, [this](u32) { return static_cast<u32>(timer_value(1)); });
  add_stub("xti-20050000", 0x20050000, 0x3000);
  cbus.set_pc_provider([this] { return cpu.pc(); });
  cbus.pc_fn = [this] { return cpu.pc(); };
  cbus.secs_fn = [this] { return static_cast<double>(now()) / static_cast<double>(kCpuHz); };
  bus.map_mmio(0x20038800, 0x100, &cbus, "cbus");
  add_stub("io-20100000", 0x20100000, 0x100000);
  intc.set_pc_provider([this] { return cpu.pc(); });
  intc.on_irq_line = [this](bool l) { cpu.set_irq(l); };
  bus.map_mmio(0x40000000, 0x1000, &intc, "intc");
  // The boot ROM at 0xFFFF0000 is mapped by boot::install().
}

bool Raps2::load_flash(const std::string& path, std::string* err) {
  std::ifstream f(path, std::ios::binary);
  if (!f) {
    if (err) *err = "cannot open " + path;
    return false;
  }
  std::vector<u8> data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  if (data.empty() || data.size() > OneNand::kTotalSize) {
    if (err) *err = "flash image has an unexpected size";
    return false;
  }
  nand.load_image(data.data(), data.size(), 0);
  return true;
}

void Raps2::power_on() {
  boot::install(*this);
  dbg::install_fw_hooks(*this);
  // TAURUS_AUDMMIO=1: log every peripheral access made while the audio server task (0x23) is running (debug).
  if (std::getenv("TAURUS_AUDMMIO"))
    for (auto& st : stubs_) {
      auto prev = st->trace_if;
      st->trace_if = [this, prev](u32 a) {
        u8 t = 0xFF;
        read_guest(0xD9C332A6, &t, 1);
        if (t == 0x23) std::printf("AUDMMIO %08x pc=%08x t=%.3f\n", a, cpu.pc(), static_cast<double>(now()) / static_cast<double>(kCpuHz));
        return prev && prev(a);
      };
    }
  boot::install_hle_patches(*this);
  boot::install_isi_injector(*this);
}

void Raps2::fatal(const std::string& msg) {
  if (fatal_) return;
  fatal_ = true;
  fatal_msg_ = msg;
  cpu.request_stop();
}

bool Raps2::read_guest(u32 va, u8* out, size_t len) {
  for (size_t i = 0; i < len;) {
    u32 a = va + static_cast<u32>(i), pa = a;
    if (cpu.mmu_enabled() && !cpu.translate(a, pa, Access::Read, false)) return false;
    const size_t n = std::min<size_t>(len - i, 0x400 - (a & 0x3FF));  // one translation per 1 KB (the smallest page unit)
    if (const u8* h = bus.host_ptr(pa)) std::memcpy(out + i, h, n);
    else for (size_t k = 0; k < n; ++k) out[i + k] = bus.read8(pa + static_cast<u32>(k));
    i += n;
  }
  return true;
}

bool Raps2::write_guest(u32 va, const u8* data, size_t len) {
  for (size_t i = 0; i < len;) {
    u32 a = va + static_cast<u32>(i), pa = a;
    if (cpu.mmu_enabled() && !cpu.translate(a, pa, Access::Write, false)) return false;
    const size_t n = std::min<size_t>(len - i, 0x400 - (a & 0x3FF));
    if (u8* h = bus.host_ptr_w(pa)) std::memcpy(h, data + i, n);
    else for (size_t k = 0; k < n; ++k) bus.write8(pa + static_cast<u32>(k), data[i + k]);
    i += n;
  }
  return true;
}

bool Raps2::write_guest8(u32 va, u8 v) {
  u32 pa = va;
  if (cpu.mmu_enabled() && !cpu.translate(va, pa, Access::Write, false)) return false;
  bus.write8(pa, v);
  return true;
}

u32 Raps2::read_guest32(u32 va) {
  u8 b[4] = {};
  read_guest(va, b, 4);
  return static_cast<u32>(b[0]) | (static_cast<u32>(b[1]) << 8) | (static_cast<u32>(b[2]) << 16) |
         (static_cast<u32>(b[3]) << 24);
}

std::string Raps2::read_guest_cstr(u32 va, size_t max) {
  std::string s;
  for (size_t i = 0; i < max; ++i) {
    u8 c;
    if (!read_guest(va + static_cast<u32>(i), &c, 1) || c == 0) break;
    s.push_back(static_cast<char>(c));
  }
  return s;
}

Raps2::Stop Raps2::run(u64 max_insns) {
  u64 executed = 0;
  while (!fatal_ && !stop_requested_) {
    if (max_insns && executed >= max_insns) return Stop::MaxInsns;
    if (cycle_limit_ && now() >= cycle_limit_) return Stop::MaxInsns;
    sched.advance_to(now());
    static const u64 slice = std::getenv("TAURUS_BUDGET") ? std::strtoull(std::getenv("TAURUS_BUDGET"), nullptr, 0) : 4096;
    u64 budget = max_insns ? std::min<u64>(max_insns - executed, slice) : slice;
    u64 next = sched.next_time();
    if (cycle_limit_) budget = std::min<u64>(budget, cycle_limit_ - now());
    if (next != ~0ull) budget = std::min<u64>(budget, std::max<u64>(1, next > now() ? next - now() : 1));
    if (trace_task_ >= 0 && cpu.instr_count() >= trace_from_) {  // debug: single-step, print PCs of one task
      budget = 1;
      u8 t = 0xFF;
      read_guest(0xD9C332A6, &t, 1);
      if (trace_task_ == 0x100) {  // TAURUS_TRACETASK=seq: print task switches only
        if (t != last_task_) {
          std::printf("TS %llu %02x pc=%08x\n", static_cast<unsigned long long>(cpu.instr_count()), t, cpu.pc());
          last_task_ = t;
        }
      } else if (t == trace_task_) {
        u32 pc = cpu.pc();
        std::printf("TT %llu %08x\n", static_cast<unsigned long long>(cpu.instr_count()), pc);
      }
    }
    static const u32 watch_va = std::getenv("TAURUS_WATCH") ? static_cast<u32>(std::strtoul(std::getenv("TAURUS_WATCH"), nullptr, 16)) : 0;
    static u8 watch_last = 0;
    if (watch_va && cpu.instr_count() >= trace_from_) {  // debug: report every change of one guest byte (single-steps)
      budget = 1;
      u8 v = 0;
      if (read_guest(watch_va, &v, 1) && v != watch_last) {
        u8 t = 0xFF;
        read_guest(0xD9C332A6, &t, 1);
        std::printf("WATCH %08x %02x -> %02x insn=%llu task=%02x pc=%08x lr=%08x\n", watch_va, watch_last, v,
                    static_cast<unsigned long long>(cpu.instr_count()), t, cpu.pc(), cpu.reg(14));
        watch_last = v;
      }
    }
    if (trace_pc) {
      budget = 1;
      u32 pc = cpu.pc();
      std::printf("PC %08x %s %08x\n", pc, cpu.thumb() ? "T" : "A",
                  cpu.thumb() ? bus.read16(pc) : bus.read32(pc));
    }
    static const bool f3log = std::getenv("TAURUS_F3LOG") != nullptr;
    if (f3log) budget = std::min<u64>(budget, 32);
    // TAURUS_PROF=1: instruction-weighted PC sampling (slices of 41..72 instructions, so every ~57th instruction is sampled);
    // TAURUS_PROF_FROM=secs only counts samples after that much guest time (e.g. to skip boot).
    static const bool prof_on = std::getenv("TAURUS_PROF") != nullptr;
    static u64 prof_rng = 12345;
    if (prof_on) {
      prof_rng = prof_rng * 6364136223846793005ull + 1442695040888963407ull;
      budget = std::min<u64>(budget, 41 + ((prof_rng >> 33) % 32));
    }
    int n = cpu.run(static_cast<int>(budget));
    if (f3log) {  // debug: which tasks execute MCUSW1 (0xF3......) code, and when
      static u64 last_print[256] = {};
      auto h = cpu.pc_history();
      for (u32 pc : h)
        if (pc >= 0xF3000000u && pc < 0xF4000000u) {
          u8 t = 0xFF;
          read_guest(0xD9C332A6, &t, 1);
          if (cpu.instr_count() - last_print[t] > 500000 || !last_print[t]) {
            std::printf("F3 task=%02x insn=%llu pc=%08x\n", t, static_cast<unsigned long long>(cpu.instr_count()), pc);
            last_print[t] = cpu.instr_count();
          }
          break;
        }
    }
    static const bool prof = prof_on;
    static const double prof_from = std::getenv("TAURUS_PROF_FROM") ? std::atof(std::getenv("TAURUS_PROF_FROM")) : 0.0;
    if (prof && static_cast<double>(now()) / static_cast<double>(kCpuHz) >= prof_from) {  // PC histogram (32-byte buckets), printed at exit
      struct Prof {
        std::map<u32, u64> h; u64 next = 200000000ull; int phase = 0;
        void dump(double guest_s, u64 insns) {
          std::vector<std::pair<u64, u32>> v; u64 tot = 0;
          for (auto& e : h) { v.push_back({e.second, e.first}); tot += e.second; }
          std::sort(v.rbegin(), v.rend());
          std::printf("PHASE %d guest=%.1fs insns=%llu samples=%llu\n", phase++, guest_s, static_cast<unsigned long long>(insns), static_cast<unsigned long long>(tot));
          for (size_t i = 0; i < v.size() && i < 14; ++i) std::printf("PROF %08x %llu\n", v[i].second << 5, static_cast<unsigned long long>(v[i].first));
          h.clear();
        }
        ~Prof() { dump(0, 0); }
      };
      static Prof pr;
      ++pr.h[cpu.pc() >> 5];
      if (cpu.instr_count() >= pr.next) { pr.dump(static_cast<double>(now()) / static_cast<double>(kCpuHz), cpu.instr_count()); pr.next += 200000000ull; }
    }
    if (sample_lo_ && cpu.instr_count() >= sample_lo_ && cpu.instr_count() <= sample_hi_)
      std::printf("SAMPLE %08x\n", cpu.pc());
    executed += static_cast<u64>(n);
    if (task_sampling_ && cpu.instr_count() >= trace_from_) {  // debug: histogram of the kernel's current task id (byte at [0xD9C332A4]+2)
      u8 t = 0xFF;
      read_guest(0xD9C332A6, &t, 1);
      ++task_hist_[t];
      task_last_pc_[t] = cpu.pc(); task_last_lr_[t] = cpu.reg(14);
      if (const char* w = TAURUS_ENV("TAURUS_TASKPC")) if (t == std::strtoul(w, nullptr, 16)) std::printf("TPC %08x lr=%08x\n", cpu.pc(), cpu.reg(14));
    }
    if (n >= 64 && !trace_pc && cpu.stuck() && !cpu.halted()) return Stop::Spin;  // `b .`: the firmware gave up (power off, fatal error)
    if (n == 0 && cpu.halted()) {
      u64 nt = sched.next_time();
      if (nt == ~0ull && !cycle_limit_) return Stop::Idle;
      if (cycle_limit_ && nt > cycle_limit_) nt = cycle_limit_;  // paced run: never skip past the caller's horizon
      if (nt > now()) idle_skip_ += nt - now();
    }
  }
  if (fatal_) return Stop::Fatal;
  stop_requested_ = false;
  return Stop::UserStop;
}

std::string Raps2::dump_state() {
  char buf[256];
  std::string s;
  for (int i = 0; i < 16; ++i) {
    std::snprintf(buf, sizeof buf, "r%-2d=%08x%s", i, cpu.reg(i), (i % 4 == 3) ? "\n" : "  ");
    s += buf;
  }
  std::snprintf(buf, sizeof buf, "cpsr=%08x (%s mode %02x) spsr=%08x  instructions=%llu  cycles=%llu\n", cpu.cpsr(),
                cpu.thumb() ? "Thumb" : "ARM", cpu.cpsr() & 0x1F, cpu.spsr(),
                static_cast<unsigned long long>(cpu.instr_count()), static_cast<unsigned long long>(now()));
  s += buf;
  s += "last 64 PCs (oldest first):";
  auto h = cpu.pc_history();
  for (size_t i = 0; i < h.size(); ++i) {
    if (i % 8 == 0) s += "\n ";
    std::snprintf(buf, sizeof buf, " %08x", h[i]);
    s += buf;
  }
  s += "\n";
  // Call stack guess: words on the stack that point into loader/kernel code (odd = Thumb return address).
  s += "stack words that look like return addresses (from sp):";
  u32 sp = cpu.reg(13);
  int found = 0;
  for (u32 i = 0; i < 128 && found < 24; ++i) {
    u32 w = read_guest32(sp + i * 4);
    u32 a = w & ~1u;
    bool code = (a >= 0x08001000 && a < 0x08003000) || (a >= 0x10010400 && a < 0x10030000) ||
                (a >= 0xF0100000 && a < 0xF1000000) || (a >= 0xF3000000 && a < 0xF4000000);
    if (!code) continue;
    std::snprintf(buf, sizeof buf, "%s sp+%x:%08x", found % 6 == 0 ? "\n " : "", i * 4, w);
    s += buf;
    ++found;
  }
  s += "\n";
  return s;
}

}  // namespace taurus
