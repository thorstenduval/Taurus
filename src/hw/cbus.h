#pragma once
// CBUS master (0x20038800) plus a model of the PEARL companion ASIC behind it (docs/hardware.md, boot.md).
//
// CBUS controller registers (word offsets from 0x20038800, from ADA 0x256C..0x25D6):
//   +0x04 enable         +0x08 busy/status (0 = idle)   +0x18 read command: (sel << 6) | reg | 0x20
//   +0x1C write command: (sel << 6) | reg                +0x20 data (write: value to send; read: result)
//   +0x2C clock divider
// ADA addresses PEARL registers by a 6 bit number: reg = N & 0x1F with sel = 1 for N < 32, sel = 2 otherwise.
#include <functional>
#include <map>

#include "hw/unknown.h"

namespace taurus {

class Pearl {
 public:
  Pearl();
  u16 read(u32 reg);
  // ADC: reg 8 holds the control bits (15:11 channel select, 10 start); reads return the 10 bit result of
  // the selected channel in bits 9:0. Channel values are set with set_adc().
  void set_adc(u32 channel, u16 value) { adc_[channel & 31] = value & 0x3FF; }
  void write(u32 reg, u16 val);
  void set(u32 reg, u16 val) { regs_[reg] = val; }
  u16 stored(u32 reg) const { return get(reg); }
  // Interrupt side: bit n of reg 1 (status) is set by raise_int(n); reads of reg 1 return it ORed into the stored
  // value; writing a 1 to a bit acknowledges it. The line is asserted while an unmasked (reg 2 = mask, 1 = masked)
  // event bit is pending; `on_irq` is called when the line level changes.
  void raise_int(u32 bit);
  bool irq_line() const { return (events_ & ~get(2)) != 0; }
  std::function<void(bool)> on_irq;
  // Real-time clock (register layout of Nokia's Retu): reg 3 = day counter << 8 | seconds, reg 4 = hours << 8 | minutes, reg 5 =
  // hours << 8 | minutes of the alarm (minute 61 = none). With bit 15 of reg 5 set, the hours/minutes written there set the
  // clock instead (firmware 0xF01E9182). The day counter is free running (the firmware keeps the date of day 0 itself).
  // Time base: `now_fn` in cycles of `hz`; rtc_minute() must be called on every rtc_next_minute().
  std::function<u64()> now_fn;
  std::function<void()> on_rtc_set;  // the minute boundary moved
  u64 hz = 1;
  u64 rtc_cycles() const { return (now_fn ? now_fn() : 0) + rtc_base_; }
  u64 rtc_seconds() const { return rtc_cycles() / hz; }
  void set_rtc_seconds(u64 s);
  u64 cycles_to_minute() const { return 60 * hz - rtc_cycles() % (60 * hz); }
  void rtc_minute();
  u16 get(u32 reg) const {
    auto it = regs_.find(reg);
    return it == regs_.end() ? 0 : it->second;
  }

 private:
  std::map<u32, u16> regs_;
  u16 adc_[32] = {};
  u16 events_ = 0;
  u64 rtc_base_ = 0;  // may wrap: added modulo 2^64
  bool line_ = false;
  void update_line();
};

class CbusController : public UnknownDevice {
 public:
  explicit CbusController(Pearl& p) : UnknownDevice("cbus-20038800"), pearl_(p) {}
  void write(u32 addr, u32 val, int size) override;

  u32 base = 0x20038800;
  // Debug (TAURUS_PEARLLOG=1): every Pearl register write and every read whose value changed, with caller pc and guest time.
  std::function<u32()> pc_fn;
  std::function<double()> secs_fn;

 private:
  Pearl& pearl_;
};

}  // namespace taurus
