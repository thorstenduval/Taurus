// HLE patches: places where we replace a firmware function by its result because the hardware it talks to
// (PEARL over CBUS, PLLs, ...) is not modelled, or because emulating it literally wastes time. Every patch
// states what the original code computes and why we skip it. Prefer real device models; keep this list short.
#include "boot/hle_patches.h"
#include "boot/xsr_format.h"

#include "common/log.h"
#include "machine/raps2.h"

namespace taurus {
namespace boot {

// PATCH: delay loops.
// The loaders busy-wait with `ldr r0,[clk_mhz]; muls r0,r3,r0; 1: subs r0,r0,#1; bhs 1b` (microsecond delays scaled
// by the MCU clock in MHz): up to 600 million instructions for the one second power-up waits. Nothing observable
// happens inside the loop, so we jump to its end: rN = 0xFFFFFFFF with flags N (bhs variant: loop runs rN+1 times)
// or rN = 0 with flags Z+C (bne variant: loop runs rN times). The cycle counter advances by the skipped
// iterations so that timers (once modelled) still see the elapsed time.
int accelerate_delay_loops(Raps2& m, u32 start, u32 end) {
  int n = 0;
  for (u32 a = start; a + 4 <= end; a += 2) {
    u16 op = m.bus.read16(a), br = m.bus.read16(a + 2);
    int reg = -1;
    if ((op & 0xF8FF) == 0x3801) reg = (op >> 8) & 7;                           // subs rN, #1
    else if ((op & 0xFFC0) == 0x1E40 && (op & 7) == ((op >> 3) & 7)) reg = op & 7;  // subs rN, rN, #1
    if (reg < 0) continue;
    bool bhs = br == 0xD2FD, bne = br == 0xD1FD;  // branch back to the subs
    if (!bhs && !bne) continue;
    m.cpu.add_exec_hook(a, [&m, reg, bhs](Arm926& c) {
      u32 v = c.reg(reg);
      u32 cps = c.cpsr() & ~(PSR_N | PSR_Z | PSR_C | PSR_V);
      u64 iters;
      if (bhs) {
        c.set_reg(reg, 0xFFFFFFFFu);
        cps |= PSR_N;
        iters = static_cast<u64>(v) + 1;
      } else {
        c.set_reg(reg, 0);
        cps |= PSR_Z | PSR_C;
        iters = v ? v : 0x100000000ull;
      }
      c.set_cpsr(cps);
      c.set_pc((c.pc() + 4) | 1);
      m.skip_cycles(iters * 2);
      return true;
    });
    ++n;
  }
  return n;
}

// PATCH: RAP3NAND flash access (BML_Open and the sector read wrapper).
// RAP3NAND reads the TOC and the images through Samsung's XSR BML (block management layer). BML_Open() needs the
// BML metadata that a flashed phone has in the OneNAND reservoir (blocks 1000..1023: "ULOCKPCH"/"LOCKPCHD"
// control pages, page logs with 0xFxFE markers, ...), which is not part of the firmware package, so the original
// code fails with "BML Open error: 801A0000" (see docs/boot.md, "XSR reservoir", and src/boot/xsr_format.cpp for
// how far a synthetic reservoir got). We replace:
//   BML_Open(vol)                 0x1001A362: return 0 (success).
//   read_sectors(dst, vsn, n)     0x1001056C: the loader's wrapper around BML_Read. The package layout is
//     identity mapped (virtual sector n = flash byte 512*n; the TOC "Nand address" values are flash offsets), so
//     copy n*512 bytes from the OneNAND model into guest memory and return 1 (success).
// Everything else (BML_Init, the OneNAND LLD probe) runs for real.
void install_loader_patches(Raps2& m) {
  const u32 kBmlOpen = 0x1001A362, kReadSectors = 0x1001056C;
  m.cpu.add_exec_hook(kBmlOpen, [](Arm926& c) {
    c.set_reg(0, 0);
    c.set_pc(c.reg(14));
    return true;
  });
  m.cpu.add_exec_hook(kReadSectors, [&m](Arm926& c) {
    u32 dst = c.reg(0), vsn = c.reg(1), n = c.reg(2);
    u64 off = static_cast<u64>(vsn) * 512, len = static_cast<u64>(n) * 512;
    if (off + len > OneNand::kTotalSize) {
      TLOG(log::Cat::boot, log::Level::Warn, "HLE read_sectors: vsn %u n %u beyond flash", vsn, n);
      c.set_reg(0, 0);
    } else {
      const u8* src = m.nand.main_data() + off;
      for (u64 i = 0; i < len; ++i) m.bus.write8(dst + static_cast<u32>(i), src[i]);
      c.set_reg(0, 1);
    }
    c.set_pc(c.reg(14));
    return true;
  });
  int n = accelerate_delay_loops(m, 0x10010400, 0x10010400 + 0x10600);
  TLOG(log::Cat::boot, log::Level::Info, "HLE: loader patches installed (%d delay loops in RAP3NAND)", n);
}

void install_hle_patches(Raps2& m) {
  synthesize_xsr_metadata(m.nand);
  int n = accelerate_delay_loops(m, 0x08001000, 0x08002E00);
  TLOG(log::Cat::boot, log::Level::Info, "HLE: %d delay loops accelerated in ADA", n);
}

}  // namespace boot
}  // namespace taurus
