#include "boot/hle_inject.h"

#include <cstdlib>
#include <deque>
#include <string>

#include "common/log.h"
#include "machine/raps2.h"

namespace taurus {
namespace boot {
namespace {
constexpr u32 kRecvEntry = 0xF047408E;   // kernel "receive message" (Thumb): called by every task's main loop
constexpr u32 kAlloc = 0xF03AB01C;       // ISA message allocator: r0 = body size -> body pointer (header = 8 bytes before)
constexpr u32 kRouter = 0xF05E224C;      // ISI router: r0 = message block (header start)
constexpr u32 kSentinel = 0xF0000200;    // return address of our nested calls (hook only, never fetched)

struct Pending { std::vector<u8> msg; u64 due; };
struct State {
  std::deque<Pending> queue;
  bool active = false;
  int step = 0;
  u32 regs[16] = {};
  u32 cpsr = 0;
  std::vector<u8> cur;
};
State g;

void restore(Arm926& c) {
  for (int i = 0; i < 15; ++i) c.set_reg(i, g.regs[i]);
  bool t = g.cpsr & PSR_T;
  c.set_cpsr(g.cpsr);
  c.set_pc(g.regs[15] | (t ? 1u : 0u));
}
}  // namespace

void isi_inject(Raps2& m, std::vector<u8> msg, u64 due) {
  (void)m;
  if (msg.size() < 8) return;
  u16 len = static_cast<u16>(msg.size() - 6);
  msg[4] = len & 0xFF;
  msg[5] = len >> 8;
  g.queue.push_back({std::move(msg), due});
}

void install_isi_injector(Raps2& m) {
  // Debug: TAURUS_INJECT="sec:hexbytes;sec:hexbytes" (header incl. dummy length, then body).
  if (const char* e = std::getenv("TAURUS_INJECT")) {
    std::string all = e;
    size_t pos = 0;
    while (pos < all.size()) {
      size_t end = all.find(';', pos);
      if (end == std::string::npos) end = all.size();
      std::string item = all.substr(pos, end - pos);
      pos = end + 1;
      size_t c = item.find(':');
      if (c == std::string::npos) continue;
      double sec = std::strtod(item.c_str(), nullptr);
      std::vector<u8> b;
      for (size_t i = c + 1; i + 1 < item.size() + 1 && i + 2 <= item.size(); i += 2) b.push_back(static_cast<u8>(std::strtoul(item.substr(i, 2).c_str(), nullptr, 16)));
      isi_inject(m, b, static_cast<u64>(sec * Raps2::kCpuHz));
    }
  }
  m.cpu.add_exec_hook(kRecvEntry, [&m](Arm926& c) {
    if (g.active || g.queue.empty() || m.now() < g.queue.front().due) return false;
    g.active = true;
    g.step = 0;
    for (int i = 0; i < 15; ++i) g.regs[i] = c.reg(i);
    g.regs[15] = kRecvEntry;
    g.cpsr = c.cpsr();
    g.cur = std::move(g.queue.front().msg);
    g.queue.pop_front();
    c.set_reg(0, static_cast<u32>(g.cur.size() - 8));
    c.set_reg(14, kSentinel | 1);
    c.set_pc(kAlloc | 1);
    return true;
  });
  m.cpu.add_exec_hook(kSentinel, [&m](Arm926& c) {
    if (!g.active) return false;
    if (g.step == 0) {
      u32 body = c.reg(0), blk = body - 8;
      for (size_t i = 0; i < g.cur.size(); ++i) m.write_guest8(blk + static_cast<u32>(i), g.cur[i]);
      c.set_reg(0, blk);
      c.set_reg(14, kSentinel | 1);
      g.step = 1;
      c.set_pc(kRouter | 1);
      return true;
    }
    g.active = false;
    restore(c);
    return true;
  });
}

}  // namespace boot
}  // namespace taurus
