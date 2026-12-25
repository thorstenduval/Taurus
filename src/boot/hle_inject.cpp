#include "boot/hle_inject.h"

#include <algorithm>
#include <cstdlib>
#include <deque>
#include <string>

#include "common/log.h"
#include "machine/raps2.h"

namespace taurus {
namespace boot {
namespace {
constexpr u32 kAlloc = 0xF03AB01C;       // ISA message allocator: r0 = body size -> body pointer (header = 8 bytes before)
constexpr u32 kRouter = 0xF05E224C;      // ISI router: r0 = message block (header start)
constexpr u32 kSentinel = 0xF0000200;    // return address of our nested calls (hook only, never fetched)

struct Pending { std::vector<u8> msg; u64 due; std::vector<u8> then; };
// One delivery in progress. The task can be preempted in the middle, and others may deliver meanwhile: found again by its stack pointer.
struct Call {
  int step = 0;
  u32 regs[16] = {};
  u32 cpsr = 0;
  std::vector<u8> msg, then;
};
std::deque<Pending> g_queue;  // sorted by due time
std::vector<Call> g_calls;
constexpr u32 kIdleAwake = 0xF05EF4AA;  // idle task: back from waiting, IRQs just enabled again (only for a few instructions)
constexpr u32 kGpioIrq = 0xC4;  // keypad pins
u64 g_next_kick = 0;
u64 g_pump_at = 0;  // time of the one valid pump event (0 = none); events for other times are stale

void pump(Raps2& m);
void pump_at(Raps2& m, u64 when) {
  when = std::max(when, m.now() + 1);
  if (g_pump_at && g_pump_at <= when) return;
  g_pump_at = when;
  m.sched.schedule(when - m.now(), [&m, when] {
    if (g_pump_at != when) return;
    g_pump_at = 0;
    pump(m);
  });
}

// Delivers the first message if it is due, by calling the allocator and the router in the running task like a signal handler. Allowed
// wherever an interrupt could switch to another task that does the same: task mode, IRQs on, outside the kernel's critical sections.
void pump(Raps2& m) {
  if (g_queue.empty()) return;
  Arm926& c = m.cpu;
  if (m.now() >= g_queue.front().due) {
    const u32 sp = c.reg(13), psr = c.cpsr();
    const bool nested = std::any_of(g_calls.begin(), g_calls.end(), [sp](const Call& k) { return k.regs[13] == sp; });
    if ((psr & 0x1F) == 0x1F && !(psr & PSR_I) && m.intc.mask_depth() == 0 && !c.halted() && !nested) {
      Call k;
      for (int i = 0; i < 15; ++i) k.regs[i] = c.reg(i);
      k.regs[15] = c.pc();
      k.cpsr = psr;
      k.msg = std::move(g_queue.front().msg);
      k.then = std::move(g_queue.front().then);
      g_queue.pop_front();
      c.set_reg(0, static_cast<u32>(k.msg.size() - 8));
      c.set_reg(14, kSentinel | 1);
      c.set_pc(kAlloc | 1);
      g_calls.push_back(std::move(k));
    } else {
      // The idle task keeps IRQs off and only leaves its wait for a real interrupt: the GPIO one, which finds no pin pending.
      if ((psr & PSR_I) && m.now() >= g_next_kick && m.intc.enabled(kGpioIrq)) {
        m.intc.raise(kGpioIrq);
        g_next_kick = m.now() + 5000;
      }
      pump_at(m, m.now() + 61);
      return;
    }
  }
  if (!g_queue.empty()) pump_at(m, std::max<u64>(g_queue.front().due, m.now() + 1000));
}
}  // namespace

void isi_inject(Raps2& m, std::vector<u8> msg, u64 due, std::vector<u8> then) {
  if (msg.size() < 8) return;
  u16 len = static_cast<u16>(msg.size() - 6);
  msg[4] = len & 0xFF;
  msg[5] = len >> 8;
  auto at = g_queue.end();
  while (at != g_queue.begin() && (at - 1)->due > due) --at;
  g_queue.insert(at, {std::move(msg), due, std::move(then)});
  pump_at(m, g_queue.front().due);
}

void isi_flush(Raps2& m, u8 resource, u8 id) {
  for (Pending& p : g_queue)
    if (p.msg.size() > 9 && p.msg[3] == resource && p.msg[9] == id) p.due = std::min(p.due, m.now());
  std::stable_sort(g_queue.begin(), g_queue.end(), [](const Pending& a, const Pending& b) { return a.due < b.due; });
  if (!g_queue.empty()) pump_at(m, g_queue.front().due);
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
  m.cpu.add_exec_hook(kIdleAwake, [&m](Arm926& c) {
    if (g_queue.empty() || m.now() < g_queue.front().due) return false;
    pump(m);
    return c.pc() != kIdleAwake;  // true: a delivery was started
  });
  m.cpu.add_exec_hook(kSentinel, [&m](Arm926& c) {
    auto k = std::find_if(g_calls.begin(), g_calls.end(), [&c](const Call& x) { return x.regs[13] == c.reg(13); });
    if (k == g_calls.end()) return false;
    if (k->step == 0) {
      const u32 blk = c.reg(0) - 8;
      m.write_guest(blk, k->msg.data(), k->msg.size());
      c.set_reg(0, blk);
      c.set_reg(14, kSentinel | 1);
      k->step = 1;
      c.set_pc(kRouter | 1);
      return true;
    }
    for (int i = 0; i < 15; ++i) c.set_reg(i, k->regs[i]);
    c.set_cpsr(k->cpsr);
    c.set_pc(k->regs[15] | (k->cpsr & PSR_T ? 1u : 0u));
    std::vector<u8> then = std::move(k->then);
    g_calls.erase(k);
    if (!then.empty()) isi_inject(m, std::move(then), m.now());
    return true;
  });
}

}  // namespace boot
}  // namespace taurus
