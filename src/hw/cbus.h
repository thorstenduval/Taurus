#pragma once
// CBUS master (0x20038800) plus a model of the PEARL companion ASIC behind it (docs/hardware.md, boot.md).
//
// CBUS controller registers (word offsets from 0x20038800, from ADA 0x256C..0x25D6):
//   +0x04 enable         +0x08 busy/status (0 = idle)   +0x18 read command: (sel << 6) | reg | 0x20
//   +0x1C write command: (sel << 6) | reg                +0x20 data (write: value to send; read: result)
//   +0x2C clock divider
// ADA addresses PEARL registers by a 6 bit number: reg = N & 0x1F with sel = 1 for N < 32, sel = 2 otherwise.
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
  u16 get(u32 reg) const {
    auto it = regs_.find(reg);
    return it == regs_.end() ? 0 : it->second;
  }

 private:
  std::map<u32, u16> regs_;
  u16 adc_[32] = {};
};

class CbusController : public UnknownDevice {
 public:
  explicit CbusController(Pearl& p) : UnknownDevice("cbus-20038800"), pearl_(p) {}
  void write(u32 addr, u32 val, int size) override;

  u32 base = 0x20038800;

 private:
  Pearl& pearl_;
};

}  // namespace taurus
