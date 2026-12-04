#include "debug/fwhooks.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "boot/hle_patches.h"
#include "common/log.h"
#include "debug/printf_fmt.h"
#include "machine/raps2.h"

namespace taurus {
namespace dbg {

std::string format_pending_printf(Raps2& m) {
  Arm926& c = m.cpu;
  u32 regs[4] = {c.reg(0), c.reg(1), c.reg(2), c.reg(3)};
  u32 sp = c.reg(13);
  ArgStream args(regs, 1, [&m, sp](u32 off) { return m.read_guest32(sp + off); });
  std::string fmt = m.read_guest_cstr(regs[0]);
  return format_printf(fmt, args, [&m](u32 a) { return m.read_guest_cstr(a); });
}

namespace {
void emit(Raps2& m, const char* tag, std::string msg) {
  while (!msg.empty() && (msg.back() == '\n' || msg.back() == '\r')) msg.pop_back();
  m.fw_log(tag, msg);
}

// Returns true if the bytes at `va` equal flash[flash_off .. +len).
bool code_matches(Raps2& m, u32 va, u32 flash_off, size_t len) {
  std::vector<u8> mem(len);
  if (!m.read_guest(va, mem.data(), len)) return false;
  return std::memcmp(mem.data(), m.nand.main_data() + flash_off, len) == 0;
}

void add_printf_hook(Raps2& m, u32 addr, const char* tag) {
  m.cpu.add_exec_hook(addr, [&m, tag](Arm926& c) {
    emit(m, tag, format_pending_printf(m));
    // Skip the original function (it would push the text through the XTI port): return to the caller.
    c.set_reg(0, 0);
    c.set_pc(c.reg(14));
    return true;
  });
}
}  // namespace

void install_fw_hooks(Raps2& m) {
  // Kernel trace function (virtual address; only reached once the kernel runs with its MMU on).
  m.cpu.add_exec_hook(kKernelTrace, [&m](Arm926& c) {
    u32 regs[4] = {c.reg(0), c.reg(1), c.reg(2), c.reg(3)};
    u32 sp = c.reg(13);
    ArgStream args(regs, 2, [&m, sp](u32 off) { return m.read_guest32(sp + off); });
    std::string fmt = m.read_guest_cstr(regs[1]);
    if (fmt.empty()) return false;
    emit(m, "K", format_printf(fmt, args, [&m](u32 a) { return m.read_guest_cstr(a); }));
    c.set_reg(0, 0);
    c.set_pc(c.reg(14));
    return true;
  });
  // Kernel trace points f0336906(module<<16, line, fn, n, [sp]=a0, [sp+4]=a1): optional (TAURUS_KTRACE=1).
  if (std::getenv("TAURUS_KTRACE"))
    m.cpu.add_exec_hook(0xF0336906, [&m](Arm926& c) {
      char b[160];
      std::snprintf(b, sizeof b, "t=%llu mod=%x line=%u fn=%08x n=%u a0=%08x a1=%08x",
                    static_cast<unsigned long long>(m.now()), c.reg(0) >> 16, c.reg(1), c.reg(2), c.reg(3),
                    m.read_guest32(c.reg(13)), m.read_guest32(c.reg(13) + 4));
      m.fw_log("KT", b);
      return false;
    });
  // Kernel string trace 0xF047A168(fmt, ...): optional (TAURUS_STRACE=1).
  if (std::getenv("TAURUS_STRACE"))
    m.cpu.add_exec_hook(0xF047A168, [&m](Arm926& c) {
      emit(m, "S", format_pending_printf(m));
      return false;
    });
  // ISI/PhoNet message router 0xF05E224C(msg): optional (TAURUS_ISI=1) dump of the header and the first payload bytes.
  if (std::getenv("TAURUS_ISI"))
    m.cpu.add_exec_hook(0xF05E224C, [&m](Arm926& c) {
      u32 p = c.reg(0);
      u8 b[24] = {};
      m.read_guest(p, b, sizeof b);
      char s[240];
      int n = std::snprintf(s, sizeof s, "t=%llu", static_cast<unsigned long long>(m.now()));
      for (int i = 0; i < 24; ++i) n += std::snprintf(s + n, sizeof s - n, " %02x", b[i]);
      u8 task = 0xFF;
      m.read_guest(0xD9C332A6, &task, 1);
      n += std::snprintf(s + n, sizeof s - n, " task=%02x lr=%08x", task, c.reg(14));
      m.fw_log("ISI", s);
      return false;
    });
  // OS message send 0xF0474A9E(task, msg) / 0xF0475012: optional (TAURUS_OSMSG=1).
  if (std::getenv("TAURUS_OSMSG"))
    for (u32 fn : {0xF0474A9Eu, 0xF0475012u})
      m.cpu.add_exec_hook(fn, [&m](Arm926& c) {
        u8 b[16] = {};
        m.read_guest(c.reg(1), b, sizeof b);
        u8 task = 0xFF;
        m.read_guest(0xD9C332A6, &task, 1);
        char s[200];
        int n = std::snprintf(s, sizeof s, "t=%llu i=%llu to=%02x from=%02x lr=%08x msg=", static_cast<unsigned long long>(m.now()), static_cast<unsigned long long>(c.instr_count()),
                              c.reg(0), task, c.reg(14));
        for (int i = 0; i < 16; ++i) n += std::snprintf(s + n, sizeof s - n, " %02x", b[i]);
        m.fw_log("OS", s);
        return false;
      });
  if (code_matches(m, kAdaPrintf, 0xA1200 + 0x1908, 32)) add_printf_hook(m, kAdaPrintf, "ADA");
  else TLOG(log::Cat::fw, log::Level::Warn, "ADA printf hook not installed: code mismatch");

  m.cpu.add_exec_hook(kLdrEntry, [&m, done = false](Arm926& c) mutable {
    (void)c;
    if (done) return false;  // (hooks must not remove themselves while running)
    done = true;
    if (code_matches(m, kLdrPrintf, 0xA4400 + 0x5900, 32)) add_printf_hook(m, kLdrPrintf, "LDR");
    else TLOG(log::Cat::fw, log::Level::Warn, "RAP3NAND printf hook not installed: code mismatch");
    if (code_matches(m, kLdrEntry, 0xA4400, 64)) boot::install_loader_patches(m);
    else TLOG(log::Cat::fw, log::Level::Warn, "RAP3NAND not recognised: loader patches skipped");
    return false;
  });
}

}  // namespace dbg
}  // namespace taurus
