// HLE patches: places where we replace a firmware function by its result because the hardware it talks to
// (PEARL over CBUS, PLLs, ...) is not modelled, or because emulating it literally wastes time. Every patch
// states what the original code computes and why we skip it. Prefer real device models; keep this list short.
#include "boot/hle_inject.h"
#include "boot/hle_patches.h"
#include "boot/xsr_format.h"

#include "common/env.h"
#include "common/log.h"
#include "machine/raps2.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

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


// PATCH (C: drive): the kernel's FAT layer reads/writes sectors through 0xF034092E (read) and 0xF03409E6 (write)
// with (r0 = drive id, r1 = first sector, r2 = count, r3 = buffer); both return 0 on success. Drive 3 is the user flash
// volume (C:, XSR partition 0x0A, STL on top of the OneNAND). A fresh flash has an empty STL, so the kernel would
// format it and the S40 UI finds none of its predef* files (variant_defaults.wbxml, ...). We serve drive 3 from a host
// FAT16 image built from the content image of the firmware package (tools/cnt_image.py), kept in host memory;
// machine/state.cpp writes the changes to the phone memory directory. Without the image file the real path runs.
CDrive& cdrive() {
  static CDrive d;
  static bool tried = false;
  if (tried) return d;
  tried = true;
  std::vector<std::string> cands;
  if (const char* e = std::getenv("TAURUS_CDRIVE")) cands.push_back(e);
  // TAURUS_LITEC=1: the image without the preinstalled Java suites (tools/cdrive_lite.py): shorter first boot, no games and apps.
  if (std::getenv("TAURUS_LITEC")) {
    cands.push_back("firmware/rm540_11.00/c_drive_lite.img");
    cands.push_back("../firmware/rm540_11.00/c_drive_lite.img");
  }
  cands.push_back("firmware/rm540_11.00/c_drive.img");
  cands.push_back("../firmware/rm540_11.00/c_drive.img");
  for (const std::string& c : cands)
    if (std::FILE* f = std::fopen(c.c_str(), "rb")) {
      std::fseek(f, 0, SEEK_END);
      long n = std::ftell(f);
      std::fseek(f, 0, SEEK_SET);
      d.img.resize(static_cast<size_t>(n));
      if (std::fread(d.img.data(), 1, d.img.size(), f) != d.img.size()) d.img.clear();
      std::fclose(f);
      if (!d.img.empty()) { TLOG(log::Cat::boot, log::Level::Info, "HLE: C: drive image %s (%zu bytes)", c.c_str(), d.img.size()); break; }
    }
  d.dirty.assign((d.img.size() + CDrive::kChunk - 1) / CDrive::kChunk, 0);
  return d;
}

static const u32 kCDrive = std::getenv("TAURUS_CDRIVEID") ? static_cast<u32>(std::strtoul(std::getenv("TAURUS_CDRIVEID"), nullptr, 0)) : 0;

static void install_cdrive_hle(Raps2& m) {
  if (std::getenv("TAURUS_NOCDRIVE") || cdrive().img.empty()) return;
  // open(drive) 0xF0340884: mark the drive as mounted with the geometry of an XSR volume (entry layout as filled by
  // 0xF03408C6..EC: +0 u32 bytes/sector, +4/+6/+8/+0xA u16 sector/page counts, +0xC drive id, +0xD mounted flag).
  m.cpu.add_exec_hook(0xF0340884, [&m](Arm926& c) {
    if (c.reg(0) != kCDrive) return false;
    const u32 tbl = 0xD967AADC;
    for (u32 i = 0; i < 7; ++i) {
      u32 e = tbl + i * 16;
      u8 id = 0;
      m.read_guest(e + 0xC, &id, 1);
      if (id != kCDrive) continue;
      const u32 geo[3] = {512, 0x00040004, 0x00400040};
      for (u32 k = 0; k < 12; ++k) m.write_guest8(e + k, static_cast<u8>(geo[k / 4] >> ((k % 4) * 8)));
      m.write_guest8(e + 0xD, 1);
    }
    c.set_reg(0, 0);
    c.set_pc(c.reg(14));
    return true;
  });
  // drive info 0xF0340B54(drive, out): out[0] = capacity in sectors = XSR partition geometry * percentage. Partition 8
  // (C:) does not exist in our synthetic XSR table, so the capacity is 0 and the mount check 0xF01F90E2..1A rejects the
  // volume (0x3C) and formats it. Report the size of the host image (plus the MBR gap) instead.
  m.cpu.add_exec_hook(0xF0340BA2, [&m](Arm926& c) {
    u8 id = 0;
    m.read_guest(0xD967AADCu + c.reg(5) * 16 + 0xC, &id, 1);
    if (id == kCDrive) c.set_reg(0, static_cast<u32>(cdrive().img.size() / 512) + 0x100);
    return false;
  });
  for (int wr = 0; wr < 2; ++wr)
    m.cpu.add_exec_hook(wr ? 0xF03409E6u : 0xF034092Eu, [&m, wr](Arm926& c) {
      if (c.reg(0) != kCDrive) return false;
      std::vector<u8>& img = cdrive().img;
      // The kernel expects an MBR in sector 0 (0xF01F8F46: partition type at +0x1C2 must pass 0xF01F5D32) and the FAT16
      // boot sector at the partition start; the content image is the bare volume, so we put it behind a synthetic MBR.
      const u32 kStart = 0x80;
      u32 lsn = c.reg(1), n = c.reg(2), buf = c.reg(3);
      static const bool cdlog = std::getenv("TAURUS_CDLOG") != nullptr;
      if (cdlog) std::printf("CDRIVE %s lsn=%u n=%u buf=%08x i=%llu\n", wr ? "write" : "read", lsn, n, buf, static_cast<unsigned long long>(c.instr_count()));
      u64 vol_secs = img.size() / 512;
      if (static_cast<u64>(lsn) + n > kStart + vol_secs) { c.set_reg(0, 1); c.set_pc(c.reg(14)); return true; }
      for (u32 k = 0; k < n; ++k) {
        u32 sec = lsn + k;
        u8 tmp[512] = {};
        const u8* p = tmp;
        if (sec == 0) {
          tmp[0x1BE] = 0x80; tmp[0x1BF] = 0xFE; tmp[0x1C0] = 0xFF; tmp[0x1C1] = 0xFF; tmp[0x1C2] = 0x06;
          tmp[0x1C3] = 0xFE; tmp[0x1C4] = 0xFF; tmp[0x1C5] = 0xFF;
          u32 st = kStart, sz = static_cast<u32>(vol_secs);
          for (int b = 0; b < 4; ++b) { tmp[0x1C6 + b] = static_cast<u8>(st >> (8 * b)); tmp[0x1CA + b] = static_cast<u8>(sz >> (8 * b)); }
          tmp[0x1FE] = 0x55; tmp[0x1FF] = 0xAA;
        } else if (sec >= kStart) {
          p = &img[static_cast<size_t>(sec - kStart) * 512];
        }
        if (wr) {
          if (sec >= kStart) {
            const size_t off = static_cast<size_t>(sec - kStart) * 512;
            m.read_guest(buf + k * 512, &img[off], 512);
            cdrive().mark(off, 512);
          }
        } else {
          m.write_guest(buf + k * 512, p, 512);
        }
      }
      c.set_reg(0, 0);
      c.set_pc(c.reg(14));
      return true;
    });
}

void install_hle_patches(Raps2& m) {
  synthesize_xsr_metadata(m.nand);
  install_cdrive_hle(m);
  // PATCH (temporary): kernel 0xF0286850 deletes the power-registry entry (0x4E, 0x80) that the module init message
  // (0xC012 -> 0xF027C9FF -> 0xF027D974) would have created; our boot reaches the power-on request first and the
  // delete asserts (hw_reset_generate(13)). Skip the delete.
  m.cpu.add_exec_hook(0xF0286850, [](Arm926& c) {
    c.set_pc(c.reg(14));
    return true;
  });
  // PATCH (start-up reason): ADA 0x08001C02 builds the start-up reason word from PEARL/GPIO state (bit 2 = 0x4 and 0x4000 here).
  // The kernel (0xF06B9C74, "MTC_Prod_MandatoryInit: PWR key startup: Show BootLogo") only takes the power-key start-up path
  // when bit 0 is set, which nothing in ADA ever sets: we press the power key.
  m.cpu.add_exec_hook(0x08001D32, [](Arm926& c) {
    c.set_reg(4, c.reg(4) | 1);
    return false;
  });
  // PATCH (modem out of scope): 0xF05DAFCC is the power module's "device did not come up in time" timeout (state byte
  // [0xD9C31DC8+0x12] == 2 = waiting, mask byte +0x13 = devices still missing; table 0xF080FACE lists them: just 0x7C = the
  // cellular modem/DSP). Without it the timeout ends in hw_reset_generate(0x18) via 0xF06B9C4C. Instead of waiting for the
  // modem's "alive" message we play it: jump into the message handler 0xF05DA228 (which clears the device's mask bit, and
  // when the mask is empty moves the power state machine on: state 1, message 0xDC ...) pretending the message came from
  // device 0x7C (hook at 0xF05DA234 supplies the sender byte), and mark the device present in the router table 0xD9C3E9CA.
  auto fake_modem = std::make_shared<bool>(false);
  m.cpu.add_exec_hook(0xF05DAFCC, [&m, fake_modem](Arm926& c) {
    u8 st = 0;
    m.read_guest(0xD9C31DC8u + 0x12, &st, 1);
    if (st != 2 || TAURUS_ENV("TAURUS_NOFAKE")) {  // not waiting for devices: ignore the timeout
      c.set_pc(c.reg(14));
      return true;
    }
    m.write_guest8(0xD9C3E9CAu + 0x1F, 1);
    *fake_modem = true;
    TLOG(log::Cat::boot, log::Level::Info, "HLE: faking the 'device 0x7C alive' message to the power module");
    c.set_pc(0xF05DA228u | 1);  // tail-call the handler: it returns to our caller
    return true;
  });
  m.cpu.add_exec_hook(0xF05DA234, [fake_modem](Arm926& c) {
    if (!*fake_modem) return false;
    *fake_modem = false;
    c.set_reg(4, 0x7C);
    c.set_pc(0xF05DA236u | 1);
    return true;
  });
  // PATCH (modem out of scope): requests the S40 side routes to device 0x7C (the modem) get a generic answer so the
  // requester does not wait for ever: swapped addresses, message id + 1 (response convention), status byte 0 (OK).
  // Common messages (resource 0xE6 / id 0xF0) are not answered.
  m.cpu.add_exec_hook(0xF05E224C, [&m](Arm926& c) {
    u8 b[12] = {};
    m.read_guest(c.reg(0), b, sizeof b);
    // The ISI router (status 8 = device unreachable) refuses messages for device 0x7C until the modem announces itself;
    // ComMgr (class 0xF07BFE30, phase 0xC012) pings 0x7C and, on failure, defers its start-up phase ack for ever
    // (MTC then never leaves group 1). Pretend the device is routable (messages to it vanish).
    if (!TAURUS_ENV("TAURUS_NOROUTE7C")) m.write_guest8(0xD9C3E9CAu + 0x1F, 1);
    if (TAURUS_ENV("TAURUS_MODEMLOG") && b[1] == 0x7C) {  // debug: everything sent to the (absent) modem
      u8 mm[32] = {};
      m.read_guest(c.reg(0), mm, sizeof mm);
      char t[160];
      int n = std::snprintf(t, sizeof t, "t=%llu to7C:", static_cast<unsigned long long>(m.now()));
      u32 len = mm[4] | (mm[5] << 8);
      for (u32 i = 0; i < 6 + len && i < 32; ++i) n += std::snprintf(t + n, sizeof t - n, " %02x", mm[i]);
      m.fw_log("M7C", t);
    }
    if (b[1] != 0x7C || b[0] != 0 || b[3] == 0xE6 || b[9] == 0xF0) return false;
    if (!TAURUS_ENV("TAURUS_MODEMHLE")) return false;  // experimental, off: the generic answer is not understood
    std::vector<u8> r = {0x00, b[2], 0x7C, b[3], 0, 0, b[7], b[6], b[8], static_cast<u8>(b[9] + 1), 0x00, 0x00};
    boot::isi_inject(m, r, m.now() + 20000);
    return false;
  });
  // PATCH (synthetic PMM item): kernel PMM read 0xF037EBC2(item, index, 0, size, [sp] = out). The PMM area of the flash
  // is empty (not part of the firmware package), every read returns "not found" (0x11). Item 0x2B (power module
  // start-up reason mask, read in 0xF05DB6DE/0xF05DB121) then defaults to 0xFF, which arms the 2 s "start-up not
  // finished" power-off timer (message 0x119). Provide 0x2B = 0 (no start-up condition watched).
  m.cpu.add_exec_hook(0xF037EBC2, [&m](Arm926& c) {
    if (c.reg(0) != 0x2B) return false;
    u32 buf = m.read_guest32(c.reg(13)), n = c.reg(3);
    for (u32 i = 0; i < n && i < 16; ++i) m.write_guest8(buf + i, 0);
    c.set_reg(0, 0);
    c.set_pc(c.reg(14));
    return true;
  });
  // PATCH (start-up self tests that need hardware we do not model): STServer runs ST_EAR_DATA_LOOP_TEST (0xF05F970D),
  // ST_SIM_CLK_LOOP_TEST (0xF05F9C23) and ST_UEM_CBUS_IF_TEST (0xF05FAB9B), which loop audio / SIM clock / CBUS signals
  // through PEARL pins. They report 0x0C (failed); the aggregate makes MTC pick state 8 ("Contact service") instead
  // of NORMAL (0xF05DB2F8). The runner 0xF05F77CC calls the test as test(result_byte*), our hook (after the call, 0xF05F77F0)
  // rewrites the result byte to 0 (pass; the aggregator 0xF05F9296 only applies the fail code 0x0C when the byte is not 0/3/4/0xD) for these three.
  m.cpu.add_exec_hook(0xF05F77F0, [&m](Arm926& c) {
    u32 fn = m.read_guest32(c.reg(13) + 8) & ~1u;
    if (fn == 0xF05F970C || fn == 0xF05F9C22 || fn == 0xF05FAB9A) m.write_guest8(c.reg(4), 0x00);
    return false;
  });
  // PATCH (deep sleep): the idle task (0xF05EF4A3) calls 0xF010B5D4, which copies a routine to SRAM (0x080038BC) that
  // flushes the caches, hands over to the boot ROM (0xFFFF0814, the standby entry) and waits for the DSP semaphore. Not
  // modelled. Run the ordinary WFI routine 0xF0705C00 instead.
  m.cpu.add_exec_hook(0xF010B5D4, [](Arm926& c) {
    c.set_reg(0, 0);
    c.set_pc(0xF0705C00u);  // the kernel's ARM WFI routine (drain write buffer, wait for interrupt); returns via lr
    return true;
  });
  // PATCH (kernel microsecond delay): 0xF0310BC2(us) busy-waits on the free-running counter at 0x20039480 (about 300
  // instructions per microsecond). The ADC/CBUS polling tasks call it constantly, so the CPU never idles. Advance the
  // clock instead of executing the loop.
  m.cpu.add_exec_hook(0xF0310BC2, [&m](Arm926& c) {
    m.skip_cycles(static_cast<u64>(c.reg(0)) * 300);
    c.set_pc(c.reg(14));
    return true;
  });
  // PATCH (CBUS access spacing): the pin read-modify-write routine at 0xF0310880 waits at 0xF03108F0.. until the coarse
  // counter (0x20039490, one tick = 32.768 kHz = 9140 cycles) is at least 4 ticks past the last access, calling the 1 us delay
  // (300 cycles) each pass: ~120 passes per Pearl access, each ending the CPU time slice. Jump most of the wait in one go.
  m.cpu.add_exec_hook(0xF03108F0, [&m](Arm926&) {
    m.skip_cycles(9140ull * 39 / 10);
    return false;
  });
  // PATCH (kernel strlen): Thumb strlen at 0xF01042E8 (r0 = string, returns length). It is one of the hottest routines once the
  // UI runs (20% of the instructions in some phases); do it natively, one page translation per 4 KB instead of ~7 guest
  // instructions per 4 bytes. Falls back to the real code when the string is not mapped. TAURUS_NOHLE_STR=1 disables.
  if (!std::getenv("TAURUS_NOHLE_STR"))
    m.cpu.add_exec_hook(0xF01042E8, [&m](Arm926& c) {
      u32 va = c.reg(0), len = 0;
      for (;;) {
        u32 pa = va;
        if (c.mmu_enabled() && !c.translate(va, pa, Access::Read, false)) return false;
        const u32 n = 0x1000 - (va & 0xFFF);
        for (u32 i = 0; i < n; ++i)
          if (m.bus.read8(pa + i) == 0) { c.set_reg(0, len + i); c.set_pc(c.reg(14)); return true; }
        len += n;
        va += n;
        if (len > 0x10000000u) return false;
      }
    });
  // EXPERIMENT (TAURUS_FORCEPHASE=1): ISA phase handler 0xF03AD5EE compares handled (r6) with completed (r7) objects;
  // when an object defers its completion (state 2) the phase ack is never sent. Force completion.
  if (std::getenv("TAURUS_FORCEPHASE"))
    m.cpu.add_exec_hook(0xF03AD5EE, [](Arm926& c) {
      if (c.reg(6) != c.reg(7)) { std::printf("FORCEPHASE: %u of %u objects done\n", c.reg(7), c.reg(6)); c.set_reg(7, c.reg(6)); }
      return false;
    });
  // No-SIM HLE (default on; TAURUS_SIMREADY=0 disables, other n overrides the value): kernel 0xF044FC9A(0) is polled by the UI
  // (object 0x08 of UI_TASK, MCUSW1 0xF33D8FAE) until it returns 1 or 3; it reads the state byte of the SIMSON/security state machine,
  // which stays in state 4 without a modem. Report 1.
  {
    const char* e = std::getenv("TAURUS_SIMREADY");
    u32 v = e ? static_cast<u32>(std::strtoul(e, nullptr, 0)) : 1;
    if (v)
      m.cpu.add_exec_hook(0xF044FC9A, [v](Arm926& c) {
        if (c.reg(0) != 0) return false;
        c.set_reg(0, v);
        c.set_pc(c.reg(14));
        return true;
      });
  }
  // Security server (task 0x2a object 0x51, handler 0xF0586CB9) keeps its SIM/code state byte at ctx+0x81, initialised to 2
  // ("waiting for the SIM server") and only updated by modem-side messages that never come. UI object 0x07 asks it
  // (res 8 msg 0x11) and defers its start-up ack unless the reply says status 5 (state 0 -> code 0x16, i.e. no SIM).
  {
    static const u32 sec_state = std::getenv("TAURUS_SECSTATE") ? static_cast<u32>(std::strtoul(std::getenv("TAURUS_SECSTATE"), nullptr, 0)) : 0;
    m.cpu.add_exec_hook(0xF05853E8, [&m](Arm926& c) {
      m.write_guest8(c.reg(4) + 0x81, static_cast<u8>(sec_state));
      return false;
    });
  }
  // Secure-storage transform 0xF058B53E(data, len, ...): hands a padded copy of the data to ROM service 0x12 (device-key crypto,
  // 16-byte blocks) and returns the output length; MCUSW1 asserts when it is below 0x10 (fota_menu.dat, ~251 M insns).
  // HLE ROM answers 0 -> make the service an identity transform: status 1, output = the (already copied) input.
  m.cpu.add_exec_hook(0xF058B5C0, [&m](Arm926& c) {
    if (TAURUS_ENV("TAURUS_SECLOG"))
      std::printf("SECXFORM i=%llu r6=%u r4=%08x [4]=%08x [8]=%08x r7=%08x lr=%08x\n", static_cast<unsigned long long>(c.instr_count()), c.reg(6), c.reg(4),
                  m.read_guest32(c.reg(4) + 4), m.read_guest32(c.reg(4) + 8), c.reg(7), c.reg(14));
    if (c.reg(6) == 1) return false;
    c.set_reg(6, 1);
    auto w32 = [&m](u32 a, u32 v) { for (u32 k = 0; k < 4; ++k) m.write_guest8(a + k, static_cast<u8>(v >> (8 * k))); };
    w32(c.reg(4), 1);
    w32(c.reg(4) + 4, m.read_guest32(c.reg(13) + 4));  // output = the padded input copy
    w32(c.reg(4) + 8, c.reg(7));
    return false;
  });
  // Java System.getProperty("wireless.messaging.sms.smsc"), MCUSW1 0xF37FF0F8: asks the SIM/SMS server and blocks the Java thread
  // until the reply comes. There is no modem, so it never comes, and the thread keeps SharedObjects' property lock: every other
  // System.getProperty() (first of all System.<clinit> of each new MIDlet) then waits for ever and the VM spins. Answer like the
  // reply handler 0xF37FF05E does for a reply without an SMSC element: the (empty) string buffer 0xD9D059F0.
  m.cpu.add_exec_hook(0xF37FF0F8, [](Arm926& c) {
    c.set_reg(0, 0xD9D059F0);
    c.set_pc(c.reg(14));
    return true;
  });
  // Java sound (MMAPI): the media server (task 0x39, resource 0x75) answers "open" (0x12) of the Java task (0x13) with 0x13 <status>.
  // Starting such a player hands the audio to the DSP, which is not emulated, and the MIDlet waits for ever (Bounce Tales, Block'd).
  // Report the open as failed instead: MMAPI throws a MediaException and the game goes on without sound. TAURUS_JSOUND=1: leave it.
  if (!std::getenv("TAURUS_JSOUND"))
    m.cpu.add_exec_hook(0xF0474A9E, [&m](Arm926& c) {
      if (c.reg(0) != 0x13) return false;
      u8 b[11] = {}, task = 0;
      if (!m.read_guest(0xD9C332A6, &task, 1) || task != 0x39 || !m.read_guest(c.reg(1), b, sizeof b)) return false;
      if (b[3] == 0x75 && b[9] == 0x13 && b[10] == 0) m.write_guest8(c.reg(1) + 10, 1);
      return false;
    });
  int n = accelerate_delay_loops(m, 0x08001000, 0x08002E00);
  TLOG(log::Cat::boot, log::Level::Info, "HLE: %d delay loops accelerated in ADA", n);
}

}  // namespace boot
}  // namespace taurus
