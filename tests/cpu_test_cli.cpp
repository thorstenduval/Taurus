// taurus-cpu-test: runs code blobs on the CPU core and prints the final state as JSON.
//
// Input (stdin, or a file given as argv[1]) is a sequence of cases. Each case is a list of lines
// terminated by "run":
//   mode arm|thumb
//   code_addr <hex>      scratch_addr <hex>      scratch_size <dec/hex>
//   code <hex bytes>     scratch <hex bytes>     (optional initial scratch contents)
//   reg <n> <hex>        cpsr <hex>              count <n>      until <hex pc: stop when reached>
//   run
// Output: one JSON object per case, on one line.
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "common/log.h"
#include "cpu/arm926.h"
#include "mem/bus.h"

using namespace taurus;

static std::vector<u8> parse_hex(const std::string& s) {
  std::vector<u8> out;
  for (size_t i = 0; i + 1 < s.size(); i += 2) out.push_back(static_cast<u8>(std::stoul(s.substr(i, 2), nullptr, 16)));
  return out;
}

static std::string to_hex(const std::vector<u8>& v) {
  static const char* d = "0123456789abcdef";
  std::string s;
  for (u8 b : v) { s.push_back(d[b >> 4]); s.push_back(d[b & 15]); }
  return s;
}

struct Case {
  bool thumb = false;
  u32 until = 0, code_addr = 0x10000, scratch_addr = 0x20000, scratch_size = 0x1000, count = 0, cpsr = 0x1F;
  std::vector<u8> code, scratch;
  u32 regs[16] = {};
};

static void run_case(const Case& c) {
  Bus bus;
  u32 code_size = static_cast<u32>((c.code.size() + 0xFFF) & ~0xFFFu);
  if (code_size == 0) code_size = 0x1000;
  bus.map_ram(c.code_addr, code_size, "code");
  bus.map_ram(c.scratch_addr, c.scratch_size, "scratch");
  bus.load(c.code_addr, c.code.data(), c.code.size());
  if (!c.scratch.empty()) bus.load(c.scratch_addr, c.scratch.data(), c.scratch.size());
  Arm926 cpu(bus);
  cpu.reset(false);
  cpu.set_cpsr(c.cpsr & ~PSR_T);
  for (int i = 0; i < 15; ++i) cpu.set_reg(i, c.regs[i]);
  cpu.set_pc(c.code_addr | (c.thumb ? 1u : 0u));
  int n = 0;
  if (c.until) {
    // Stop through a hook instead of single-stepping, so that the JIT gets to run whole blocks.
    bool hit = false;
    cpu.add_exec_hook(c.until, [&hit](Arm926& a) { hit = true; a.request_stop(); return true; });
    n = cpu.run(static_cast<int>(c.count) + 1000);
    if (hit) --n;
  } else {
    n = cpu.run(static_cast<int>(c.count));
  }
  std::vector<u8> mem(c.scratch_size);
  bus.read_block(c.scratch_addr, mem.data(), mem.size());
  std::printf("{\"executed\":%d,\"regs\":[", n);
  for (int i = 0; i < 16; ++i) std::printf("%s%u", i ? "," : "", cpu.reg(i));
  std::printf("],\"cpsr\":%u,\"scratch\":\"%s\"}\n", cpu.cpsr(), to_hex(mem).c_str());
}

int main(int argc, char** argv) {
  log::set_quiet(true);
  std::ifstream f;
  if (argc > 1 && std::string(argv[1]) != "-") f.open(argv[1]);
  std::istream& in = (argc > 1 && std::string(argv[1]) != "-") ? static_cast<std::istream&>(f) : std::cin;
  Case c;
  std::string line;
  while (std::getline(in, line)) {
    std::istringstream ss(line);
    std::string k;
    if (!(ss >> k)) continue;
    std::string v;
    if (k == "mode") { ss >> v; c.thumb = v == "thumb"; }
    else if (k == "code_addr") ss >> std::hex >> c.code_addr;
    else if (k == "scratch_addr") ss >> std::hex >> c.scratch_addr;
    else if (k == "scratch_size") { ss >> v; c.scratch_size = static_cast<u32>(std::stoul(v, nullptr, 0)); }
    else if (k == "code") { ss >> v; c.code = parse_hex(v); }
    else if (k == "scratch") { ss >> v; c.scratch = parse_hex(v); }
    else if (k == "reg") { int n; ss >> n >> std::hex >> c.regs[n & 15]; }
    else if (k == "cpsr") ss >> std::hex >> c.cpsr;
    else if (k == "until") ss >> std::hex >> c.until;
    else if (k == "count") ss >> std::dec >> c.count;
    else if (k == "run") { run_case(c); c = Case(); }
  }
  return 0;
}
