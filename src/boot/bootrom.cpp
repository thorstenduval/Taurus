#include "boot/bootrom.h"

#include <cstdio>
#include <vector>

#include "boot/xsr_format.h"
#include "common/log.h"

#include "machine/raps2.h"

namespace taurus {
namespace boot {

using log::Cat;
using log::Level;

namespace {
const u8 kRomUuid[12] = {0xab, 0x0f, 0xbd, 0x96, 0xaf, 0x2a, 0xc2, 0x71, 0xd2, 0x62, 0x64, 0xaf};

const char* exception_name(u32 off) {
  switch (off) {
    case 0x00: return "reset vector";
    case 0x04: return "undefined instruction";
    case 0x08: return "SWI";
    case 0x0C: return "prefetch abort";
    case 0x10: return "data abort";
    case 0x14: return "reserved vector";
    case 0x18: return "IRQ";
    case 0x1C: return "FIQ";
  }
  return "?";
}
}  // namespace

// HLE policy (docs/boot.md section 6):
//   func 0x14 (authenticate image): r0 = 1 (success; the loader compares with 1)
//   func 0x18, 0x1D (out-pointer calls, r2 = &out): *r2 = 1, return 0
//   everything else: return 0 (success)
u32 gateway_call(Raps2& m) {
  Arm926& c = m.cpu;
  u32 desc = c.reg(0), r1 = c.reg(1), r2 = c.reg(2), r3 = c.reg(3);
  u8 d[16];
  m.read_guest(desc, d, 16);
  bool uuid_ok = true;
  for (int i = 0; i < 12; ++i) uuid_ok &= d[i] == kRomUuid[i];
  u32 func = d[14] | (d[15] << 8);
  u32 ret = 0;
  if (func == 0x14) {
    ret = 1;
  } else if (func == 0x18 || func == 0x1D) {
    if (r2 >= 0x08000000) m.bus.write32(r2, 1);
    ret = 0;
  }
  TLOG(Cat::boot, Level::Info, "ROM gateway: func 0x%02x%s r1=%08x r2=%08x r3=%08x lr=%08x -> r0=%u", func,
       uuid_ok ? "" : " (UNKNOWN UUID)", r1, r2, r3, c.reg(14), ret);
  return ret;
}

void install(Raps2& m) {
  Bus& bus = m.bus;
  Arm926& cpu = m.cpu;
  const u8* flash = m.nand.main_data();

  // ROM region filled with a pattern that is undefined in both ARM and Thumb state.
  std::vector<u8> rom(kRomSize);
  for (u32 i = 0; i < kRomSize; i += 4) {
    rom[i] = 0xFE; rom[i + 1] = 0xDE; rom[i + 2] = 0xFE; rom[i + 3] = 0xDE;
  }
  bus.map_rom(kRomBase, std::move(rom), "bootrom");

  // Exception vectors in the ROM: while the MMU is off these are only reached by a real exception in the
  // loaders (which have no handlers): report it. Once the kernel runs with the MMU on, the vectors are its own.
  for (u32 off = 0; off < 0x20; off += 4) {
    cpu.add_exec_hook(kRomBase + off, [off, &m](Arm926& c) {
      if (c.mmu_enabled()) return false;
      char buf[200];
      std::snprintf(buf, sizeof buf, "boot ROM exception vector reached: %s (lr=%08x spsr=%08x)", exception_name(off),
                    c.reg(14), c.spsr());
      m.fatal(buf);
      return false;
    });
  }

  // ROM entry 0xFFFF080C (the kernel's variadic wrapper at MCUSW 0xF0597004 calls "0xFFFF0809 + 4"): same secure
  // services as the 0xFFFF0808 gateway, but r0 = descriptor pointer and r1 = pointer to the argument words
  // (instead of r1..r3). Policy: log, return 0 (success) for everything.
  cpu.add_exec_hook(kRomServiceV, [&m](Arm926& c) {
    // The descriptor pointer is a physical address (the ROM runs outside the kernel's address space).
    u8 d[16];
    m.bus.read_block(c.reg(0), d, 16);
    u32 func = d[14] | (d[15] << 8);
    u32 a0 = m.read_guest32(c.reg(1)), a1 = m.read_guest32(c.reg(1) + 4), a2 = m.read_guest32(c.reg(1) + 8);
    // func 0x14 = "verify/authenticate image" (kernel DSP0 load, MCUSW 0xF05E0140 wants 1 = OK); everything else 0.
    u32 ret = func == 0x14 ? 1 : 0;
    TLOG(Cat::boot, Level::Info, "ROM service (args by pointer): func 0x%02x args=%08x %08x %08x lr=%08x -> r0=%u", func, a0,
         a1, a2, c.reg(14), ret);
    c.set_reg(0, ret);
    c.set_pc(c.reg(14));
    return true;
  });

  // Other entries of the ROM jump table (0xFFFF0800..0xFFFF083F): unknown services, stop and report.
  for (u32 a = 0xFFFF0800; a < 0xFFFF0840; a += 4) {
    if (a == kRomGateway || a == kRomServiceV) continue;
    cpu.add_exec_hook(a, [a, &m](Arm926& c) {
      char buf[220];
      std::snprintf(buf, sizeof buf, "unknown boot ROM service entry %08x: r0=%08x r1=%08x r2=%08x r3=%08x lr=%08x", a,
                    c.reg(0), c.reg(1), c.reg(2), c.reg(3), c.reg(14));
      m.fatal(buf);
      return false;
    });
  }
  cpu.add_exec_hook(kRomGateway, [&m](Arm926& c) {
    u32 ret = gateway_call(m);
    c.set_reg(0, ret);
    c.set_pc(c.reg(14));  // bit 0 selects the caller's instruction set
    return true;
  });

  // Keys image first (it overlaps the ROM info structure, which must win).
  bus.load(kKeysAddr, flash + kKeysFlash, kKeysSize);
  // ADA body.
  bus.load(kAdaLoadAddr, flash + kAdaFlashBody, kAdaFlashEnd - kAdaFlashBody);
  // ROM info structure: magic 0x5342 at +0x1C, TOC block 5 at +0x1E; two copies.
  for (u32 base : {0x080003E0u, 0x080004E0u}) {
    bus.write16(base + 0x1C, 0x5342);
    bus.write16(base + 0x1E, 5);
  }

  cpu.reset(true);
  cpu.set_cpsr(0x13 | 0xC0);  // SVC, IRQ/FIQ masked, ARM state
  for (int i = 0; i < 13; ++i) cpu.set_reg(i, 0);
  cpu.set_reg(13, 0x08003E00);
  cpu.set_pc(kAdaLoadAddr);
}

}  // namespace boot
}  // namespace taurus
