// Test helper: a CPU on a flat 2 MB RAM at 0, started in System mode with interrupts masked.
#pragma once
#include <initializer_list>
#include <vector>

#include "check.h"
#include "cpu/arm926.h"
#include "mem/bus.h"

using namespace taurus;

constexpr u32 CODE = 0x1000;

struct Sys {
  Bus bus;
  Arm926 cpu;
  Sys() : cpu(bus) {
    bus.map_ram(0, 0x200000, "ram");
    cpu.reset(false);
    cpu.set_cpsr(MODE_SYS | PSR_I | PSR_F);
  }
  void put(u32 addr, std::initializer_list<u32> words) {
    for (u32 w : words) { bus.write32(addr, w); addr += 4; }
  }
  void puth(u32 addr, std::initializer_list<u16> hw) {
    for (u16 h : hw) { bus.write16(addr, h); addr += 2; }
  }
  // Load ARM code at CODE and run exactly as many instructions as there are words (or n).
  int arm(std::initializer_list<u32> words, int n = -1) {
    put(CODE, words);
    cpu.set_pc(CODE);
    return cpu.run(n < 0 ? static_cast<int>(words.size()) : n);
  }
  int thumb(std::initializer_list<u16> hw, int n = -1) {
    puth(CODE, hw);
    cpu.set_pc(CODE | 1);
    return cpu.run(n < 0 ? static_cast<int>(hw.size()) : n);
  }
  u32 r(int n) const { return cpu.reg(n); }
  bool N() const { return cpu.cpsr() & PSR_N; }
  bool Z() const { return cpu.cpsr() & PSR_Z; }
  bool C() const { return cpu.cpsr() & PSR_C; }
  bool V() const { return cpu.cpsr() & PSR_V; }
  bool Q() const { return cpu.cpsr() & PSR_Q; }
  void set_flags(u32 nzcv) { cpu.set_cpsr((cpu.cpsr() & 0x0FFFFFFF) | (nzcv << 28)); }
};
