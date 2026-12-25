#include "hw/cbus.h"

#include <cstdio>
#include <cstdlib>
#include "common/env.h"
#include "common/log.h"

namespace taurus {

Pearl::Pearl() {
  // reg 0: ASIC identification. ADA reads three fields of it: bits 12:8 = chip type (0x0C or 0x10 accepted;
  // 0x10 = Pearl), bits 7:4 = major version, bits 3:0 = minor version. The board has PEARL V4.0E.
  regs_[0] = static_cast<u16>((0x10 << 8) | (4 << 4) | 0);
  // reg 34 bit 11: ADA only continues the start-up sequence when it is set (otherwise it prints
  // "BSI out of range -> power off" and halts); reg 22 bit 1 adds start-up reason bit 2 ("power key").
  // Bit 15 of the same register is the USB ID pin (1 = open: no OTG cable), bit 2 = VBUS valid. With the ID pin low the USB
  // server powers the bus, never sees VBUS and reports "Connected device uses too much power" every 0.5 s.
  regs_[34] = 0x8800;
  regs_[22] = 0x0002;
  set_adc(2, 0x200);   // battery voltage (channel 2); ADA accepts 0x7C..0x2B6
  set_adc(8, 0x300);   // channel 8: ADA skips its charging loop when (value - 0x3C) >= 0x168
  set_adc(9, 0x100);   // BSI
  set_adc(1, 0x300);   // channel 1 (charger/energy sample): non-zero lets the energy task leave its measuring state
  if (const char* e = std::getenv("TAURUS_ADC1")) set_adc(1, static_cast<u16>(std::strtoul(e, nullptr, 0)));
  set_adc(3, 0x200);   // channel 3 (battery temperature?): the kernel's energy task re-measures forever while it reads 0
}

u16 Pearl::read(u32 reg) {
  u16 v = get(reg);
  if (reg == 1) v |= events_;
  if (reg == 3 || reg == 4) {
    const u64 s = rtc_seconds();
    v = reg == 3 ? static_cast<u16>(((s / 86400) & 0xFF) << 8 | s % 60) : static_cast<u16>((s / 3600 % 24) << 8 | s / 60 % 60);
  }
  if (reg == 8) v = static_cast<u16>((v & 0xF800) | adc_[(v >> 11) & 31]);  // start bit (10) self-clears: conversion done
  if (log::first_time(0xC0000000ull + reg))
    TLOG(log::Cat::hw, log::Level::Info, "PEARL: read reg %u -> 0x%04x", reg, v);
  return v;
}

void Pearl::update_line() {
  bool l = irq_line();
  if (l != line_) {
    line_ = l;
    if (on_irq) on_irq(l);
  }
}

void Pearl::raise_int(u32 bit) {
  events_ |= static_cast<u16>(1u << (bit & 15));
  update_line();
}

void Pearl::set_rtc_seconds(u64 s) {
  rtc_base_ = s * hz - (now_fn ? now_fn() : 0);
  if (on_rtc_set) on_rtc_set();
}

void Pearl::rtc_minute() {
  raise_int(3);
  const u16 al = get(5);
  const u64 s = rtc_seconds();
  if (!(al & 0x8000) && ((al >> 8) & 0x1F) == s / 3600 % 24 && (al & 0x3F) == s / 60 % 60) raise_int(5);
}

void Pearl::write(u32 reg, u16 val) {
  if (reg == 5 && (val & 0x8000)) {
    const u32 h = (val >> 8) & 0x1F, m = val & 0x3F;
    if (h < 24 && m < 60) set_rtc_seconds(rtc_seconds() / 86400 * 86400 + h * 3600 + m * 60);
  }
  if (reg == 3) set_rtc_seconds(static_cast<u64>(val >> 8) * 86400 + rtc_seconds() % 86400);
  if (reg == 1) {  // interrupt status: write-1-to-clear; the written value is not a register value (reads return only pending bits)
    events_ &= static_cast<u16>(~val);
    update_line();
    if (log::first_time(0xC1000000ull + reg))
      TLOG(log::Cat::hw, log::Level::Info, "PEARL: write reg %u = 0x%04x", reg, val);
    return;
  }
  regs_[reg] = val;
  if (reg == 1 || reg == 2) update_line();
  if (log::first_time(0xC1000000ull + reg))
    TLOG(log::Cat::hw, log::Level::Info, "PEARL: write reg %u = 0x%04x", reg, val);
}

static std::map<u32, unsigned long long> g_cbus_stat;
void cbus_dump_stats() {
  for (auto& kv : g_cbus_stat) std::printf("CBUS %s reg %u val %04x: %llu\n", (kv.first >> 31) ? "wr" : "rd", (kv.first >> 16) & 0xFF, kv.first & 0xFFFF, kv.second);
}

void CbusController::write(u32 addr, u32 val, int size) {
  UnknownDevice::write(addr, val, size);
  u32 off = addr - base;
  if (off != 0x18 && off != 0x1C) return;
  u32 sel = (val >> 6) & 3, reg = val & 0x1F;
  u32 n = (sel == 2 ? 0x20 : 0) | reg;
  static const bool plog = std::getenv("TAURUS_PEARLLOG") != nullptr;
  static std::map<u32, u16> last_rd;
  static int plog_n = 0;
  if (off == 0x18) {
    u16 v = pearl_.read(n);
    if (plog && n != 8 && plog_n < 20000 && (!last_rd.count(n) || last_rd[n] != v)) {
      last_rd[n] = v;
      ++plog_n;
      std::printf("PEARLRD t=%.3f pc=%08x reg=%u val=%04x\n", secs_fn ? secs_fn() : 0.0, pc_fn ? pc_fn() : 0, n, v);
    }
    preset(base + 0x20, v);
    if (TAURUS_ENV("TAURUS_CBUSSTAT")) ++g_cbus_stat[(n << 16) | v];
  } else {
    if (plog && n != 8 && plog_n < 20000) {
      ++plog_n;
      std::printf("PEARLWR t=%.3f pc=%08x reg=%u val=%04x\n", secs_fn ? secs_fn() : 0.0, pc_fn ? pc_fn() : 0, n, static_cast<u16>(stored(base + 0x20)));
    }
    pearl_.write(n, static_cast<u16>(stored(base + 0x20)));
    if (TAURUS_ENV("TAURUS_CBUSSTAT")) ++g_cbus_stat[0x80000000u | (n << 16) | static_cast<u16>(stored(base + 0x20))];
  }
}

}  // namespace taurus
