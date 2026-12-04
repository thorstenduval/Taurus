// taurus: headless front end.
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#ifdef TAURUS_SDL
#include <SDL.h>
#endif
#include "common/log.h"
#include "machine/raps2.h"
namespace taurus { void cbus_dump_stats(); }

namespace {
taurus::Raps2* g_machine = nullptr;
std::atomic<bool> g_sigint{false};
void on_sigint(int) {
  g_sigint = true;
  if (g_machine) g_machine->request_stop();
}

void usage() {
  std::fprintf(stderr,
               "usage: taurus [--flash flash.bin] [--sdram-mb N] [--max-insns N] [--log cats] [--trace-pc]\n"
               "              [--flash-save out.bin] [--probe ADDR]... [--break ADDR] [--dump ADDR:LEN]...\n"
               "  --probe: print r0-r3, sp, lr every time ADDR is reached (debug aid, max 200 hits each)\n"
               "  --hw-verbose NAME: log every access of stub devices whose name contains NAME (not only the first)\n"
               "  --break: stop when ADDR is reached; --dump: hex dump guest memory when the run stops\n"
               "  --lcd-ppm FILE: write the display framebuffer to FILE (PPM) when the run stops\n"
               "  --headless: never open a window (default: a window opens when no --max-insns / --lcd-ppm is given)\n"
               "  --window: show the display in an SDL window (if built with SDL2); runs until closed or --max-insns\n"
               "  --log: comma separated categories (cpu,mmu,bus,intc,onenand,boot,hw,fw,all,none); default hw,boot\n");
}
}  // namespace

int main(int argc, char** argv) {
  std::string flash, flash_save, logs = "hw,boot";
  unsigned sdram_mb = 64;
  unsigned long long max_insns = 0;
  bool trace_pc = false, window = false, headless = false;
  std::string lcd_ppm;
  std::vector<std::string> peeks;
  std::vector<unsigned long> probes, dumps_addr, dumps_len;
  unsigned long break_addr = 0;
  bool have_break = false;
  std::vector<std::string> hwverbose;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto need = [&](const char* what) -> const char* {
      if (i + 1 >= argc) { std::fprintf(stderr, "missing value for %s\n", what); std::exit(2); }
      return argv[++i];
    };
    if (a == "--flash") flash = need("--flash");
    else if (a == "--sdram-mb") sdram_mb = static_cast<unsigned>(std::strtoul(need("--sdram-mb"), nullptr, 0));
    else if (a == "--max-insns") max_insns = std::strtoull(need("--max-insns"), nullptr, 0);
    else if (a == "--log") logs = need("--log");
    else if (a == "--trace-pc") trace_pc = true;
    else if (a == "--lcd-ppm") lcd_ppm = need("--lcd-ppm");
    else if (a == "--window") window = true;
    else if (a == "--headless") headless = true;
    else if (a == "--peek") peeks.push_back(need("--peek"));
    else if (a == "--probe") probes.push_back(std::strtoul(need("--probe"), nullptr, 16));
    else if (a == "--break") { break_addr = std::strtoul(need("--break"), nullptr, 16); have_break = true; }
    else if (a == "--dump") {
      std::string v = need("--dump");
      dumps_addr.push_back(std::strtoul(v.c_str(), nullptr, 16));
      size_t c = v.find(':');
      dumps_len.push_back(c == std::string::npos ? 64 : std::strtoul(v.c_str() + c + 1, nullptr, 16));
    }
    else if (a == "--hw-verbose") hwverbose.push_back(need("--hw-verbose"));
    else if (a == "--flash-save") flash_save = need("--flash-save");
    else if (a == "-h" || a == "--help") { usage(); return 0; }
    else { std::fprintf(stderr, "unknown option %s\n", a.c_str()); usage(); return 2; }
  }
  if (flash.empty()) {  // default image: $TAURUS_FLASH, else the unpacked firmware next to the source tree
    const char* env = std::getenv("TAURUS_FLASH");
    std::vector<std::string> cands;
    if (env) cands.push_back(env);
    cands.push_back("firmware/rm540_11.00/v0/flash.bin");
    cands.push_back("../firmware/rm540_11.00/v0/flash.bin");
    std::string self = argv[0];
    size_t sl = self.rfind('/');
    if (sl != std::string::npos) cands.push_back(self.substr(0, sl) + "/../firmware/rm540_11.00/v0/flash.bin");
    for (const std::string& c : cands)
      if (std::FILE* f = std::fopen(c.c_str(), "rb")) { std::fclose(f); flash = c; break; }
    if (flash.empty()) { usage(); return 2; }
  }
#ifdef TAURUS_SDL
  if (!headless && max_insns == 0 && lcd_ppm.empty()) window = true;  // plain `taurus` = show the phone
#endif
  taurus::log::enable(logs);

  taurus::MachineConfig cfg;
  cfg.sdram_mb = sdram_mb;
  taurus::Raps2 m(cfg);
  std::string err;
  if (!m.load_flash(flash, &err)) { std::fprintf(stderr, "error: %s\n", err.c_str()); return 1; }
  m.trace_pc = trace_pc;
  m.power_on();
  for (const std::string& n : hwverbose)
    for (auto& s : m.stubs())
      if (s->name().find(n) != std::string::npos) s->set_verbose(true);
  for (unsigned long p : probes) {
    auto hits = std::make_shared<int>(0);
    m.cpu.add_exec_hook(static_cast<taurus::u32>(p), [hits, &m](taurus::Arm926& c) {
      if (++*hits <= 200)
        std::printf("PROBE pc=%08x r0=%08x r1=%08x r2=%08x r3=%08x sp=%08x lr=%08x [%llu] r4=%08x r5=%08x r6=%08x r7=%08x\n", c.pc(), c.reg(0), c.reg(1),
                    c.reg(2), c.reg(3), c.reg(13), c.reg(14), static_cast<unsigned long long>(c.instr_count()), c.reg(4), c.reg(5), c.reg(6), c.reg(7));
      (void)m;
      return false;
    });
  }
  for (const std::string& pk : peeks) {  // PC:base:LEN, base = rN (+ optional [N]-deref via rN) or hex address
    size_t c1 = pk.find(':'), c2 = pk.find(':', c1 + 1);
    unsigned long pc = std::strtoul(pk.substr(0, c1).c_str(), nullptr, 16);
    std::string base = pk.substr(c1 + 1, c2 - c1 - 1);
    unsigned long len = std::strtoul(pk.substr(c2 + 1).c_str(), nullptr, 16);
    auto hits = std::make_shared<int>(0);
    m.cpu.add_exec_hook(static_cast<taurus::u32>(pc), [hits, &m, base, len, pc](taurus::Arm926& c) {
      if (++*hits > 3) return false;
      taurus::u32 a = base[0] == 'r' ? c.reg(std::atoi(base.c_str() + 1)) : static_cast<taurus::u32>(std::strtoul(base.c_str(), nullptr, 16));
      std::printf("PEEK pc=%08lx @%08x:", pc, a);
      for (unsigned long k = 0; k < len; ++k) { taurus::u8 b = 0; m.read_guest(a + static_cast<taurus::u32>(k), &b, 1); std::printf(" %02x", b); }
      std::printf("\n");
      return false;
    });
  }
  if (have_break)
    m.cpu.add_exec_hook(static_cast<taurus::u32>(break_addr), [&m](taurus::Arm926&) {
      m.fatal("break hit");
      return false;
    });
  g_machine = &m;
  std::signal(SIGINT, on_sigint);

  std::printf("taurus: starting at pc=0x%08x, sdram %u MB\n", m.cpu.pc(), sdram_mb);
  taurus::Raps2::Stop why = taurus::Raps2::Stop::MaxInsns;
#ifdef TAURUS_SDL
  if (window) {
    if (SDL_Init(SDL_INIT_VIDEO) != 0) { std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError()); return 1; }
    const int scale = 2;
    SDL_Window* win = SDL_CreateWindow("Taurus - Nokia X3-00", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                       taurus::Lcd::kWidth * scale, taurus::Lcd::kHeight * scale, 0);
    SDL_Renderer* ren = win ? SDL_CreateRenderer(win, -1, SDL_RENDERER_PRESENTVSYNC) : nullptr;
    SDL_Texture* tex = ren ? SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING,
                                               taurus::Lcd::kWidth, taurus::Lcd::kHeight) : nullptr;
    if (!tex) { std::fprintf(stderr, "SDL window: %s\n", SDL_GetError()); return 1; }
    unsigned long long done = 0;
    bool quit = false;
    while (!quit) {
      SDL_Event ev;
      while (SDL_PollEvent(&ev))
        if (ev.type == SDL_QUIT) quit = true;
      unsigned long long slice = 2000000;  // ~1/150 s of guest time per frame; present at the host refresh rate
      if (max_insns && done + slice > max_insns) slice = max_insns - done;
      if (slice == 0) break;
      why = m.run(slice);
      done += slice;
      SDL_UpdateTexture(tex, nullptr, m.lcd.pixels(), taurus::Lcd::kWidth * 4);
      SDL_RenderClear(ren);
      SDL_RenderCopy(ren, tex, nullptr, nullptr);
      SDL_RenderPresent(ren);
      if (why != taurus::Raps2::Stop::MaxInsns) break;  // fatal / idle / spin: leave the last frame up for a moment
    }
    if (why != taurus::Raps2::Stop::MaxInsns && !quit) {  // the guest stopped (panic/idle): keep the last frame up until closed
      std::fprintf(stderr, "guest stopped; close the window to exit\n");
      while (!quit) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev))
          if (ev.type == SDL_QUIT) quit = true;
        SDL_Delay(50);
      }
    }
    SDL_DestroyTexture(tex); SDL_DestroyRenderer(ren); SDL_DestroyWindow(win); SDL_Quit();
  } else
#endif
  {
    if (window) std::fprintf(stderr, "built without SDL2: --window ignored\n");
    why = m.run(max_insns);
  }
  if (!lcd_ppm.empty() && m.lcd.save_ppm(lcd_ppm)) std::printf("display saved to %s\n", lcd_ppm.c_str());
  if (std::getenv("TAURUS_INTSUM")) {
    std::printf("enabled IRQs:");
    for (taurus::u32 i = 0; i < taurus::Intc::kSources; ++i)
      if (m.intc.enabled(i)) std::printf(" %02x%s", i, m.intc.pending(i) ? "*" : "");
    std::printf("\n");
  }
  if (std::getenv("TAURUS_CBUSSTAT")) taurus::cbus_dump_stats();
  if (std::getenv("TAURUS_TASKS"))
    for (int i = 0; i < 256; ++i)
      if (m.task_hist_[i]) std::printf("TASK %02x: %llu slices last pc=%08x lr=%08x\n", i, static_cast<unsigned long long>(m.task_hist_[i]), m.task_last_pc_[i], m.task_last_lr_[i]);
  const char* reason = "?";
  switch (why) {
    case taurus::Raps2::Stop::MaxInsns: reason = "instruction limit reached"; break;
    case taurus::Raps2::Stop::Fatal: reason = "FATAL"; break;
    case taurus::Raps2::Stop::UserStop: reason = "interrupted"; break;
    case taurus::Raps2::Stop::Spin: reason = "CPU spinning in a branch-to-self loop"; break;
    case taurus::Raps2::Stop::Idle: reason = "CPU idle (WFI) with no pending events"; break;
  }
  std::printf("\n== stopped: %s %s\n%s", reason, m.is_fatal() ? m.fatal_message().c_str() : "", m.dump_state().c_str());
  for (size_t i = 0; i < dumps_addr.size(); ++i) {
    std::printf("dump %08lx:\n", dumps_addr[i]);
    for (unsigned long o = 0; o < dumps_len[i]; o += 16) {
      std::printf("%08lx:", dumps_addr[i] + o);
      for (unsigned long k = 0; k < 16 && o + k < dumps_len[i]; ++k)
        { taurus::u8 b = 0; if (!m.read_guest(static_cast<taurus::u32>(dumps_addr[i] + o + k), &b, 1)) b = m.bus.read8(static_cast<taurus::u32>(dumps_addr[i] + o + k)); std::printf(" %02x", b); }
      std::printf("\n");
    }
  }
  if (!flash_save.empty() && m.nand.dirty()) {
    if (m.nand.save_image(flash_save)) std::printf("flash saved to %s\n", flash_save.c_str());
    else std::fprintf(stderr, "could not save flash to %s\n", flash_save.c_str());
  }
  return why == taurus::Raps2::Stop::Fatal ? 1 : 0;
}
