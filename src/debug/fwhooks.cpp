#include <unordered_set>
#include "debug/fwhooks.h"

#include <cstdio>
#include <map>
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
  // TAURUS_DSPLOG=1: MCU -> DSP messages (0xF05DFA82(msg)) and the audio mixer's shared-memory copies (0xF05DFA58 write(offset, src, len),
  // 0xF05DFA60 read(offset, dst, len)).
  if (std::getenv("TAURUS_DSPLOG")) {
    m.cpu.add_exec_hook(0xF05DFA82, [&m](Arm926& c) {
      u8 b[96] = {};
      m.read_guest(c.reg(0), b, 6);
      const int nb = std::min<int>(sizeof b, 6 + (b[4] << 8 | b[5]) > 96 ? 6 + (b[5] << 8 | b[4]) : 6 + (b[4] << 8 | b[5]));
      m.read_guest(c.reg(0), b, static_cast<size_t>(nb));
      u8 task = 0xFF;
      m.read_guest(0xD9C332A6, &task, 1);
      std::printf("DSPMSG t=%.4f i=%llu task=%02x lr=%08x:", static_cast<double>(m.now()) / 299520000.0,
                  static_cast<unsigned long long>(c.instr_count()), task, c.reg(14));
      for (int i = 0; i < nb; ++i) std::printf(" %02x", b[i]);
      std::printf("\n");
      return false;
    });
    for (u32 pc : {0xF05DFA60u, 0xF05DFA58u})
      m.cpu.add_exec_hook(pc, [&m, pc](Arm926& c) {
        std::printf("DSPMEM t=%.4f %s off=%08x mcu=%08x len=%x lr=%08x\n", static_cast<double>(m.now()) / 299520000.0,
                    pc == 0xF05DFA58 ? "write" : "read", c.reg(0), c.reg(1), c.reg(2), c.reg(14));
        return false;
      });
  }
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
        u8 b[160] = {};
        m.read_guest(c.reg(1), b, 16);
        // TAURUS_OSMSG=N (N > 1): up to N bytes, by the length field at +4 (counted from +6)
        static const int maxb = std::min(160, std::max(16, std::atoi(std::getenv("TAURUS_OSMSG"))));
        const int nb = std::max(16, std::min(maxb, 6 + (b[4] | b[5] << 8)));
        if (nb > 16) m.read_guest(c.reg(1), b, static_cast<size_t>(nb));
        u8 task = 0xFF;
        m.read_guest(0xD9C332A6, &task, 1);
        char s[800];
        int n = std::snprintf(s, sizeof s, "t=%llu i=%llu to=%02x from=%02x lr=%08x msg=", static_cast<unsigned long long>(m.now()), static_cast<unsigned long long>(c.instr_count()),
                              c.reg(0), task, c.reg(14));
        for (int i = 0; i < nb; ++i) n += std::snprintf(s + n, sizeof s - n, " %02x", b[i]);
        if (std::getenv("TAURUS_OSBT"))  // plausible return addresses on the stack (thumb, odd, code ranges)
          for (u32 o = 0; o < 0x100 && n < 780; o += 4) {
            u32 w = m.read_guest32(c.reg(13) + o);
            if ((w & 1) && ((w >= 0xF0100000u && w < 0xF0900000u) || (w >= 0xF3000000u && w < 0xF3F00000u)))
              n += std::snprintf(s + n, sizeof s - n, " [+%x]%08x", o, w);
          }
        m.fw_log("OS", s);
        return false;
      });
  // TAURUS_HEXAT="pc:reg:len" (hex pc, decimal reg, len bytes): print memory at [reg] each time pc executes (debug).
  if (const char* e = std::getenv("TAURUS_HEXAT")) {
    unsigned pc = 0, reg = 0, len = 16;
    if (std::sscanf(e, "%x:%u:%u", &pc, &reg, &len) >= 2 && reg < 16)
      m.cpu.add_exec_hook(pc, [&m, reg, len](Arm926& c) {
        std::vector<u8> b(len);
        m.read_guest(c.reg(static_cast<int>(reg)), b.data(), len);
        u8 task = 0xFF;
        m.read_guest(0xD9C332A6, &task, 1);
        std::string s;
        char t[8];
        for (u8 x : b) { std::snprintf(t, sizeof t, " %02x", x); s += t; }
        std::printf("HEXAT i=%llu task=%02x pc=%08x r%u=%08x:%s\n", static_cast<unsigned long long>(c.instr_count()), task, c.pc(), reg, c.reg(static_cast<int>(reg)), s.c_str());
        return false;
      });
  }
  // TAURUS_MTCSTATE=n: override the start-up state chosen by MTC_CTRL (0xF0371B64 result, used at 0xF0371D78).
  if (const char* e = std::getenv("TAURUS_MTCSTATE")) {
    u32 v = static_cast<u32>(std::strtoul(e, nullptr, 0));
    m.cpu.add_exec_hook(0xF0371D78, [v](Arm926& c) { std::printf("MTCSTATE: start-up state was %u (override %u)\n", c.reg(0), v); c.set_reg(0, v); return false; });
  }
  // TAURUS_REGAT=pc[,pc...] (hex): print r0-r3, sp[0..1], lr every time one of the pcs executes (debug).
  if (const char* e = std::getenv("TAURUS_REGAT")) {
    std::string all = e;
    size_t pos = 0;
    while (pos < all.size()) {
      size_t end = all.find(',', pos);
      if (end == std::string::npos) end = all.size();
      u32 pc = static_cast<u32>(std::strtoul(all.substr(pos, end - pos).c_str(), nullptr, 16));
      pos = end + 1;
      m.cpu.add_exec_hook(pc, [&m](Arm926& c) {
        static const u64 from = std::getenv("TAURUS_REGAT_FROM") ? std::strtoull(std::getenv("TAURUS_REGAT_FROM"), nullptr, 0) : 0;
        static const u64 maxn = std::getenv("TAURUS_REGAT_MAX") ? std::strtoull(std::getenv("TAURUS_REGAT_MAX"), nullptr, 0) : ~0ull;
        static u64 n = 0;
        if (c.instr_count() < from || n >= maxn) return false;
        ++n;
        u8 task = 0xFF;
        m.read_guest(0xD9C332A6, &task, 1);
        std::printf("REGAT i=%llu task=%02x pc=%08x r0=%08x r1=%08x r2=%08x r3=%08x sp0=%08x sp1=%08x lr=%08x r4=%08x r5=%08x r6=%08x r7=%08x\n",
                    static_cast<unsigned long long>(c.instr_count()), task, c.pc(), c.reg(0), c.reg(1), c.reg(2), c.reg(3),
                    m.read_guest32(c.reg(13)), m.read_guest32(c.reg(13) + 4), c.reg(14), c.reg(4), c.reg(5), c.reg(6), c.reg(7));
        return false;
      });
    }
  }
  // TAURUS_JTHROW=1: Java exceptions. Hooks the VM's throw helper 0xF05878B8(handle) (bytecode athrow and the VM's own throws) and
  // prints the exception class, its message and the Java call chain. VM layouts (CLDC HI): object +0 = class; class +8 / +0xC =
  // package / name symbol; symbol +4 = length (u16), text at +8; method +0 = name index, +0x18 = class; frame +0 = method,
  // +0x18 = caller's frame; the interpreter keeps its frame pointer in r11, saved to 0xD95FB42C on VM calls.
  if (std::getenv("TAURUS_JTHROW"))
    m.cpu.add_exec_hook(0xF05878B8, [&m](Arm926& c) {
      auto text = [&m](u32 sym) {
        std::string t;
        const u32 n = m.read_guest32(sym + 4) & 0xFFFF;
        for (u32 i = 0; i < n && i < 80; ++i) { u8 ch = 0; m.read_guest(sym + 8 + i, &ch, 1); t += ch >= 32 && ch < 127 ? static_cast<char>(ch) : '?'; }
        return t;
      };
      auto cls = [&](u32 k) { return text(m.read_guest32(k + 8)) + "/" + text(m.read_guest32(k + 0xC)); };
      const u32 obj = m.read_guest32(c.reg(0));
      std::printf("JTHROW i=%llu %s", static_cast<unsigned long long>(c.instr_count()), cls(m.read_guest32(obj)).c_str());
      const u32 str = m.read_guest32(obj + 4);  // Throwable.message: String {class, char[], offset, count}
      if (str > 0xD0000000u) {
        const u32 arr = m.read_guest32(str + 4), off = m.read_guest32(str + 8), n = m.read_guest32(str + 12);
        std::printf(" \"");
        for (u32 i = 0; i < n && i < 120; ++i) { u8 ch[2] = {}; m.read_guest(arr + 8 + (off + i) * 2, ch, 2); std::printf("%c", ch[1] || ch[0] < 32 || ch[0] > 126 ? '?' : ch[0]); }
        std::printf("\"");
      }
      std::printf("\n");
      u32 fp = m.read_guest32(0xD95FB42Cu);
      for (int k = 0; k < 14 && fp > 0xD0000000u; ++k) {
        const u32 me = m.read_guest32(fp);
        if (me < 0xD0000000u) break;
        std::printf("    at %08x %s name#%x sig#%x\n", me, cls(m.read_guest32(me + 0x18)).c_str(), m.read_guest32(me) & 0xFFFF, m.read_guest32(me) >> 16);
        fp = m.read_guest32(fp + 0x18);
      }
      return false;
    });
  // TAURUS_JSLEEP=1: Java timed waits (VM 0xF05898EC(thread, -, ms)) and their time-outs (0xF058996E), with VM time and guest time.
  if (std::getenv("TAURUS_JSLEEP"))
    for (u32 pc : {0xF05898ECu, 0xF058996Eu})
      m.cpu.add_exec_hook(pc, [&m, pc](Arm926& c) {
        const u32 th = pc == 0xF05898ECu ? c.reg(0) : m.read_guest32(0xD9D08890u + 0x14);
        std::printf("%s i=%llu t=%.4f vm=%u:%u thread=%x wake=%u ms=%u\n", pc == 0xF05898ECu ? "JWAIT" : "JTIMEOUT", static_cast<unsigned long long>(c.instr_count()),
                    static_cast<double>(m.now()) / static_cast<double>(Raps2::kCpuHz), m.read_guest32(0xD9D0881Cu), m.read_guest32(0xD9D08818u),
                    m.read_guest32(th + 0x60), m.read_guest32(th + 0x34), c.reg(2));
        return false;
      });
  // TAURUS_FSLOG=1: log the path of every file open (kernel 0xF0336A3A(wide path, flags, mode)).
  if (std::getenv("TAURUS_FSLOG"))
    m.cpu.add_exec_hook(0xF0336A3A, [&m](Arm926& c) {
      std::string s;
      for (u32 i = 0; i < 200; ++i) {
        u32 a = c.reg(0) + i * 2; u32 ch = (m.read_guest32(a & ~3u) >> ((a & 2) * 8)) & 0xFFFF;
        if (!ch) break;
        s += static_cast<char>(ch < 128 ? ch : '?');
      }
      u8 task = 0xFF;
      m.read_guest(0xD9C332A6, &task, 1);
      std::printf("FSOPEN i=%llu task=%02x flags=%x %s\n", static_cast<unsigned long long>(c.instr_count()), task, c.reg(1), s.c_str());
      static std::unordered_set<u32> ret_hooked;  // log the result at each distinct return site
      u32 lr = c.reg(14) & ~1u;
      if (std::getenv("TAURUS_FSRES") && ret_hooked.insert(lr).second)
        c.add_exec_hook(c.reg(14) & ~1u, [](Arm926& cc) { std::printf("FSRES i=%llu r0=%08x\n", static_cast<unsigned long long>(cc.instr_count()), cc.reg(0)); return false; });
      return false;
    });
  // TAURUS_UIEVLOG=handler_va (hex, thumb bit set): log events (stack arg 0) delivered to an ISA UI object handler with its
  // sub-state byte (ctx+0x79).
  if (const char* e = std::getenv("TAURUS_UIEVLOG")) {
    u32 h = static_cast<u32>(std::strtoul(e, nullptr, 16)) & ~1u;
    m.cpu.add_exec_hook(h, [&m](Arm926& c) {
      u8 st = 0;
      m.read_guest(c.reg(0) + 0x79, &st, 1);
      std::printf("UIEV i=%llu ctx=%08x ev=%04x r2=%08x r3=%08x state79=%02x lr=%08x\n", static_cast<unsigned long long>(c.instr_count()), c.reg(0),
                  m.read_guest32(c.reg(13)), c.reg(2), c.reg(3), st, c.reg(14));
      u8 b2[24] = {}, b3[24] = {};
      m.read_guest(c.reg(2), b2, 24);
      m.read_guest(c.reg(3), b3, 24);
      std::printf("   r2:"); for (u8 b : b2) std::printf("%02x", b);
      std::printf("\n   r3:"); for (u8 b : b3) std::printf("%02x", b);
      std::printf("\n");
      return false;
    });
  }
  if (std::getenv("TAURUS_PHASELOG"))  // ISA phase end-of-pass check 0xF03AD5EE: handled (r6) vs completed (r7) objects
    m.cpu.add_exec_hook(0xF03AD5EE, [&m](Arm926& c) {
      std::printf("PHASE i=%llu handled=%u done=%u r0=%08x\n", static_cast<unsigned long long>(c.instr_count()), c.reg(6), c.reg(7), c.reg(0));
      return false;
    });
  // TAURUS_TIMERSTART=1: log every OS message timer start 0xF0466B30(id, ms) with caller and guest time (first 30 calls per id).
  if (std::getenv("TAURUS_TIMERSTART"))
    m.cpu.add_exec_hook(0xF0466B30, [&m](Arm926& c) {
      static std::map<u32, int> per_id;
      if (per_id[c.reg(0)]++ < 30)
        std::printf("TSTART t=%.3f id=%x ms=%u lr=%08x\n", static_cast<double>(m.now()) / static_cast<double>(Raps2::kCpuHz), c.reg(0), c.reg(1), c.reg(14));
      return false;
    });
  if (std::getenv("TAURUS_SENDLOG")) {
    m.cpu.add_exec_hook(0xF3400D5C, [&m](Arm926& c) {
      u8 mem[16] = {};
      m.read_guest(c.reg(2), mem, sizeof mem);
      std::printf("SEND0d5c i=%llu r0=%02x tgt=%08x lr=%08x [", static_cast<unsigned long long>(c.instr_count()), c.reg(0), c.reg(1), c.reg(14));
      for (u8 b : mem) std::printf("%02x", b);
      std::printf("]\n");
      return false;
    });
  }
  // TAURUS_BTAT=pc[,pc...] (hex): print plausible return addresses on the stack each time a pc executes (debug).
  if (const char* e = std::getenv("TAURUS_BTAT")) {
    std::string all = e;
    size_t pos = 0;
    while (pos < all.size()) {
      size_t end = all.find(',', pos);
      if (end == std::string::npos) end = all.size();
      u32 pc = static_cast<u32>(std::strtoul(all.substr(pos, end - pos).c_str(), nullptr, 16));
      pos = end + 1;
      m.cpu.add_exec_hook(pc, [&m](Arm926& c) {
        u8 task = 0xFF;
        m.read_guest(0xD9C332A6, &task, 1);
        u8 mem[16] = {};
        m.read_guest(c.reg(1), mem, sizeof mem);
        std::printf("BTAT i=%llu task=%02x pc=%08x lr=%08x r0=%08x r1=%08x r2=%08x [", static_cast<unsigned long long>(c.instr_count()), task, c.pc(), c.reg(14), c.reg(0), c.reg(1), c.reg(2));
        for (u8 b : mem) std::printf("%02x", b);
        std::printf("]:");
        for (u32 o = 0; o < 0x300; o += 4) {
          u32 w = m.read_guest32(c.reg(13) + o);
          if ((w & 1) && ((w >= 0xF0100000u && w < 0xF0900000u) || (w >= 0xF3000000u && w < 0xF3F00000u))) std::printf(" %08x", w);
        }
        std::printf("\n");
        return false;
      });
    }
  }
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
