// taurus: headless front end.
#include <cctype>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

#ifdef TAURUS_SDL
#include <SDL.h>
#include <unistd.h>
#endif
#include "boot/hle_dsp.h"
#include "common/log.h"
#include "machine/raps2.h"
#include "machine/state.h"
namespace taurus { void cbus_dump_stats(); }

namespace {
using taurus::u64;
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
               "  --probe: print r0-r3, sp, lr every time ADDR is reached (debug aid, max 200 hits each; TAURUS_PROBEMAX)\n"
               "  --hw-verbose NAME: log every access of stub devices whose name contains NAME (not only the first)\n"
               "  --break: stop when ADDR is reached; --dump: hex dump guest memory when the run stops\n"
               "  --run-seconds N: window mode: quit after N seconds of wall-clock time\n"
               "  --no-throttle: window mode: run as fast as possible instead of real time (299.52 MHz guest clock)\n"
               "  --interp: use the interpreter instead of the JIT (same behaviour, about 6x slower; exact PC history for debugging)\n"
               "  --state DIR: keep the phone's memory (files, settings, clock) in DIR; window mode uses ./state by default\n"
               "  --no-state: forget everything on exit; --factory-reset: erase the kept memory first\n"
               "  --put FILE: copy a file (midi, mp3, jar, picture, theme, ...) into the phone's memory, then start; may be repeated.\n"
               "      Or drop files on the window: they are added at the next start (Cmd+R / Ctrl+R restarts the phone)\n"
               "  --press NAME@SEC[+HOLD]: press a key (power,softleft,softright,call,end,up,down,left,right,ok,0-9,star,hash; rN = raw matrix position N)\n"
               "      at guest time SEC for HOLD seconds (default 0.3); may be repeated; works with and without a window\n"
               "  --shot FILE@SEC: save the display (PPM) at guest time SEC; may be repeated. --until SEC: headless: stop at guest time SEC\n"
               "  --wav FILE: record everything the phone plays (48 kHz stereo, pauses between sounds left out)\n"
               "  --lcd-ppm FILE: write the display framebuffer to FILE (PPM) when the run stops\n"
               "  --headless: never open a window (default: a window opens when no --max-insns / --lcd-ppm is given)\n"
               "  --window: show the display in an SDL window (if built with SDL2); runs until closed or --max-insns\n"
               "  --log: comma separated categories (cpu,mmu,bus,intc,onenand,boot,hw,fw,all,none); default hw,boot\n");
}
}  // namespace

int main(int argc, char** argv) {
  std::string state_dir;  // phone memory (C: drive, settings, clock); empty = nothing is kept
  bool no_state = false, factory_reset = false;
  std::string flash, flash_save, logs = "hw,boot";
  unsigned sdram_mb = 64;
  unsigned long long max_insns = 0;
  bool trace_pc = false, window = false, headless = false, no_throttle = false, interp = false;
  double until_s = 0;      // headless: stop at this guest time
  double run_seconds = 0;  // window mode: close after this much wall-clock time (0 = until closed)
  struct Press { std::string key; double at, hold; };
  std::vector<Press> presses;  // --press NAME@SECONDS[+HOLD]: scripted key presses at guest time
  std::string lcd_ppm, wav;
  std::vector<std::pair<double, std::string>> shots;  // --shot FILE@SECONDS
  std::vector<std::string> peeks;
  std::vector<unsigned long> probes, dumps_addr, dumps_len;
  unsigned long break_addr = 0;
  bool have_break = false;
  std::vector<std::string> hwverbose, puts;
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
    else if (a == "--no-throttle") no_throttle = true;
    else if (a == "--interp") interp = true;
    else if (a == "--wav") wav = need("--wav");
    else if (a == "--state") state_dir = need("--state");
    else if (a == "--put") puts.push_back(need("--put"));
    else if (a == "--no-state") no_state = true;
    else if (a == "--factory-reset") factory_reset = true;
    else if (a == "--run-seconds") run_seconds = std::strtod(need("--run-seconds"), nullptr);
    else if (a == "--press") {
      std::string v = need("--press");
      size_t at = v.find('@'), plus = v.find('+');
      Press p{v.substr(0, at), at == std::string::npos ? 0.0 : std::strtod(v.c_str() + at + 1, nullptr), 0.3};
      if (plus != std::string::npos) p.hold = std::strtod(v.c_str() + plus + 1, nullptr);
      presses.push_back(p);
    }
    else if (a == "--shot") {
      std::string v = need("--shot");
      size_t at = v.rfind('@');
      if (at == std::string::npos) { std::fprintf(stderr, "--shot needs FILE@SECONDS\n"); return 2; }
      shots.push_back({std::strtod(v.c_str() + at + 1, nullptr), v.substr(0, at)});
    }
    else if (a == "--until") until_s = std::strtod(need("--until"), nullptr);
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
  // The window keeps the phone's memory between runs; headless runs start from a factory-new phone unless --state is given.
  if (window && state_dir.empty()) state_dir = "state";
  if (no_state) state_dir.clear();
  taurus::log::enable(logs);

  taurus::MachineConfig cfg;
  cfg.sdram_mb = sdram_mb;
  taurus::Raps2 m(cfg);
  std::string err;
  if (!m.load_flash(flash, &err)) { std::fprintf(stderr, "error: %s\n", err.c_str()); return 1; }
  m.trace_pc = trace_pc;
  // The F3 log samples the PC history, which only the interpreter records per instruction.
  if (interp || std::getenv("TAURUS_F3LOG")) m.cpu.set_jit(false);
  m.power_on();
  // --wav FILE: record what the phone plays (48 kHz stereo; silence between sounds is left out).
  std::shared_ptr<std::FILE> wav_file;
  if (!wav.empty()) {
    wav_file.reset(std::fopen(wav.c_str(), "wb"), [](std::FILE* f) {
      if (!f) return;
      const unsigned long total = static_cast<unsigned long>(std::ftell(f)), rate = taurus::boot::kAudioRate;
      auto le = [f](unsigned long v, int n) { for (int i = 0; i < n; ++i) std::fputc(static_cast<int>(v >> (8 * i) & 0xFF), f); };
      std::rewind(f);
      std::fputs("RIFF", f); le(total - 8, 4); std::fputs("WAVEfmt ", f); le(16, 4); le(1, 2); le(2, 2); le(rate, 4); le(rate * 4, 4); le(4, 2); le(16, 2);
      std::fputs("data", f); le(total - 44, 4);
      std::fclose(f);
    });
    if (!wav_file) { std::fprintf(stderr, "cannot write %s\n", wav.c_str()); return 1; }
    for (int i = 0; i < 44; ++i) std::fputc(0, wav_file.get());
  }
  auto record = [wav_file](const std::vector<taurus::s16>& pcm) {
    if (wav_file) std::fwrite(pcm.data(), sizeof pcm[0], pcm.size(), wav_file.get());
  };
  taurus::boot::set_audio_sink(record);
  std::unique_ptr<taurus::PhoneState> state;
  if (!state_dir.empty()) {
    if (factory_reset) taurus::PhoneState::remove_files(state_dir);
    state = std::make_unique<taurus::PhoneState>(m, state_dir);
    if (!state->load(&err)) { std::fprintf(stderr, "error: %s\n", err.c_str()); return 1; }
    state->import_queued();
    for (const std::string& f : puts) {
      std::string msg;
      const bool ok = state->import_file(f, &msg);
      std::fprintf(ok ? stdout : stderr, "%s: %s\n", ok ? "added" : "NOT added", msg.c_str());
    }
    if (!puts.empty() && !state->flush()) return 1;
  } else if (!puts.empty()) {
    std::fprintf(stderr, "--put needs a phone that keeps its memory (a window, or --state DIR)\n");
    return 2;
  }
  for (const std::string& n : hwverbose)
    for (auto& s : m.stubs())
      if (s->name().find(n) != std::string::npos) s->set_verbose(true);
  for (unsigned long p : probes) {
    auto hits = std::make_shared<int>(0);
    m.cpu.add_exec_hook(static_cast<taurus::u32>(p), [hits, &m](taurus::Arm926& c) {
      static const int max_hits = std::getenv("TAURUS_PROBEMAX") ? std::atoi(std::getenv("TAURUS_PROBEMAX")) : 200;
      if (++*hits <= max_hits)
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
  // Scripted key presses (--press), driven by guest time.
  auto key_from_name = [](const std::string& n, taurus::Key* k) {
    static const struct { const char* name; taurus::Key key; } tab[] = {
        {"power", taurus::Key::Power}, {"softleft", taurus::Key::SoftLeft}, {"softright", taurus::Key::SoftRight},
        {"call", taurus::Key::Call}, {"end", taurus::Key::End}, {"up", taurus::Key::Up}, {"down", taurus::Key::Down},
        {"left", taurus::Key::Left}, {"right", taurus::Key::Right}, {"ok", taurus::Key::Ok}, {"clear", taurus::Key::Clear},
        {"star", taurus::Key::Star}, {"hash", taurus::Key::Hash}, {"0", taurus::Key::Num0}, {"1", taurus::Key::Num1},
        {"2", taurus::Key::Num2}, {"3", taurus::Key::Num3}, {"4", taurus::Key::Num4}, {"5", taurus::Key::Num5},
        {"6", taurus::Key::Num6}, {"7", taurus::Key::Num7}, {"8", taurus::Key::Num8}, {"9", taurus::Key::Num9}};
    for (auto& e : tab)
      if (n == e.name) { *k = e.key; return true; }
    if (n.size() >= 2 && n[0] == 'r' && std::isdigit(static_cast<unsigned char>(n[1]))) {  // raw matrix position rN
      int v = std::atoi(n.c_str() + 1);
      if (v < 0 || v >= 28) return false;
      *k = static_cast<taurus::Key>(static_cast<int>(taurus::Key::Raw0) + v);
      return true;
    }
    return false;
  };
  struct Ev { double t; taurus::Key key; bool down; };
  std::vector<Ev> script;
  for (const Press& p : presses) {
    taurus::Key k;
    if (!key_from_name(p.key, &k)) { std::fprintf(stderr, "unknown key '%s' in --press\n", p.key.c_str()); return 2; }
    script.push_back({p.at, k, true});
    script.push_back({p.at + p.hold, k, false});
  }
  std::sort(script.begin(), script.end(), [](const Ev& a, const Ev& b) { return a.t < b.t; });
  std::sort(shots.begin(), shots.end());
  size_t script_pos = 0, shot_pos = 0;
  const auto t_boot = std::chrono::steady_clock::now();
  auto guest_seconds = [&m] { return static_cast<double>(m.now()) / static_cast<double>(taurus::Raps2::kCpuHz); };
  auto run_script = [&] {  // apply every scripted key event that is due
    while (script_pos < script.size() && script[script_pos].t <= guest_seconds()) {
      m.keypad.set(script[script_pos].key, script[script_pos].down);
      ++script_pos;
    }
    for (; shot_pos < shots.size() && shots[shot_pos].first <= guest_seconds(); ++shot_pos) {
      m.lcd.save_ppm(shots[shot_pos].second);
      std::printf("SHOT %s guest=%.2f wall=%.1f insns=%llu\n", shots[shot_pos].second.c_str(), guest_seconds(),
                  std::chrono::duration<double>(std::chrono::steady_clock::now() - t_boot).count(), static_cast<unsigned long long>(m.cpu.instr_count()));
    }
  };
  // Runs `n` instructions (0 = unlimited) in slices when a key script is active so that presses happen on time.
  auto run_plain = [&](unsigned long long n) {
    if (script.empty() && shots.empty() && until_s <= 0) return m.run(n);
    unsigned long long done = 0;
    taurus::Raps2::Stop st = taurus::Raps2::Stop::MaxInsns;
    while (!n || done < n) {
      run_script();
      if (until_s > 0 && guest_seconds() >= until_s) break;
      m.set_cycle_limit(m.now() + taurus::Raps2::kCpuHz / 100);  // script events are on time even when the guest idles
      unsigned long long sl = 1000000;
      if (n && done + sl > n) sl = n - done;
      const unsigned long long before = m.cpu.instr_count();
      st = m.run(sl);
      done += m.cpu.instr_count() - before;
      if (st != taurus::Raps2::Stop::MaxInsns) break;
    }
    return st;
  };
#ifdef TAURUS_SDL
  if (window) {
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) != 0 && SDL_Init(SDL_INIT_VIDEO) != 0) { std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError()); return 1; }
    const int scale = 2;
    SDL_Window* win = SDL_CreateWindow("Taurus - Nokia X3-00", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                       taurus::Lcd::kWidth * scale, taurus::Lcd::kHeight * scale, 0);
    SDL_Renderer* ren = win ? SDL_CreateRenderer(win, -1, 0) : nullptr;
    SDL_Texture* tex = ren ? SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING,
                                               taurus::Lcd::kWidth, taurus::Lcd::kHeight) : nullptr;
    if (!tex) { std::fprintf(stderr, "SDL window: %s\n", SDL_GetError()); return 1; }
    // Host keys -> phone keys. Letters are alternatives for keyboards without function keys.
    auto map_key = [](SDL_Scancode sc, taurus::Key* k) {
      switch (sc) {
        case SDL_SCANCODE_UP: *k = taurus::Key::Up; return true;
        case SDL_SCANCODE_DOWN: *k = taurus::Key::Down; return true;
        case SDL_SCANCODE_LEFT: *k = taurus::Key::Left; return true;
        case SDL_SCANCODE_RIGHT: *k = taurus::Key::Right; return true;
        case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: case SDL_SCANCODE_SPACE: *k = taurus::Key::Ok; return true;
        case SDL_SCANCODE_F1: case SDL_SCANCODE_Q: *k = taurus::Key::SoftLeft; return true;
        case SDL_SCANCODE_F2: case SDL_SCANCODE_W: *k = taurus::Key::SoftRight; return true;
        case SDL_SCANCODE_F3: case SDL_SCANCODE_E: *k = taurus::Key::Call; return true;
        case SDL_SCANCODE_F4: case SDL_SCANCODE_R: case SDL_SCANCODE_ESCAPE: *k = taurus::Key::End; return true;
        case SDL_SCANCODE_F12: case SDL_SCANCODE_HOME: case SDL_SCANCODE_P: *k = taurus::Key::Power; return true;
        case SDL_SCANCODE_KP_MULTIPLY: case SDL_SCANCODE_MINUS: case SDL_SCANCODE_KP_MINUS: *k = taurus::Key::Star; return true;
        case SDL_SCANCODE_KP_DIVIDE: case SDL_SCANCODE_EQUALS: case SDL_SCANCODE_KP_PLUS: *k = taurus::Key::Hash; return true;
        case SDL_SCANCODE_0: case SDL_SCANCODE_KP_0: *k = taurus::Key::Num0; return true;
        default: break;
      }
      if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_9) { *k = static_cast<taurus::Key>(static_cast<int>(taurus::Key::Num1) + (sc - SDL_SCANCODE_1)); return true; }
      if (sc >= SDL_SCANCODE_KP_1 && sc <= SDL_SCANCODE_KP_9) { *k = static_cast<taurus::Key>(static_cast<int>(taurus::Key::Num1) + (sc - SDL_SCANCODE_KP_1)); return true; }
      return false;
    };
    SDL_AudioSpec want = {}, got = {};
    want.freq = taurus::boot::kAudioRate;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = 1024;
    const SDL_AudioDeviceID audio = SDL_WasInit(SDL_INIT_AUDIO) ? SDL_OpenAudioDevice(nullptr, 0, &want, &got, 0) : 0;
    if (audio) {
      SDL_PauseAudioDevice(audio, 0);
      taurus::boot::set_audio_sink([audio, record](const std::vector<taurus::s16>& pcm) {
        record(pcm);
        const Uint32 queued = SDL_GetQueuedAudioSize(audio), ms = taurus::boot::kAudioRate * 4 / 1000;
        if (queued > 400 * ms) return;  // the host plays slower than the guest produces: drop instead of lagging behind
        if (queued == 0) {  // a sound starts: 40 ms of silence as a cushion against timing jitter
          const std::vector<taurus::s16> quiet(40 * ms / 2);
          SDL_QueueAudio(audio, quiet.data(), static_cast<Uint32>(quiet.size() * 2));
        }
        SDL_QueueAudio(audio, pcm.data(), static_cast<Uint32>(pcm.size() * 2));
      });
    } else {
      std::fprintf(stderr, "no sound: %s\n", SDL_GetError());
    }
    using Clock = std::chrono::steady_clock;
    const Clock::time_point t_start = Clock::now();
    auto wall = [&] { return std::chrono::duration<double>(Clock::now() - t_start).count(); };
    const u64 start_cycles = m.now();
    unsigned long long insns_before = m.cpu.instr_count();
    double last_present = -1, last_stats = 0, last_save = 0;
    bool quit = false, stopped_msg = false, restart = false;
    const u64 kMinHold = taurus::Raps2::kCpuHz / 8;  // 125 ms of guest time
    std::map<int, u64> held_since, pending_release;
    while (!quit) {
      SDL_Event ev;
      while (SDL_PollEvent(&ev)) {
        if (ev.type == SDL_QUIT) quit = true;
        else if (ev.type == SDL_DROPFILE) {
          std::string msg = "this phone forgets everything (--no-state)";
          const std::string name = std::string(ev.drop.file).substr(std::string(ev.drop.file).rfind('/') + 1);
          if (state && state->queue_file(ev.drop.file, &msg)) msg = name + " is ready: Cmd+R restarts the phone and adds it";
          SDL_SetWindowTitle(win, msg.c_str());
          std::printf("%s\n", msg.c_str());
          SDL_free(ev.drop.file);
        } else if (ev.type == SDL_KEYDOWN && ev.key.keysym.scancode == SDL_SCANCODE_R && (ev.key.keysym.mod & (KMOD_GUI | KMOD_CTRL))) {
          quit = restart = true;
        } else if ((ev.type == SDL_KEYDOWN || ev.type == SDL_KEYUP) && !ev.key.repeat) {
          taurus::Key k;
          if (map_key(ev.key.keysym.scancode, &k)) {
            // The guest often runs far slower than real time (busy phases), so a short host tap would last only a few ms of
            // guest time and the keypad scan/debounce would miss it. Keep every key down for at least kMinHold of guest time.
            const int ki = static_cast<int>(k);
            if (ev.type == SDL_KEYDOWN) {
              held_since[ki] = m.now();
              pending_release.erase(ki);
              m.keypad.set(k, true);
            } else if (m.now() - held_since[ki] >= kMinHold) {
              m.keypad.set(k, false);
            } else {
              pending_release[ki] = held_since[ki] + kMinHold;
            }
          }
        }
      }
      for (auto it = pending_release.begin(); it != pending_release.end();) {  // deferred releases that are now due
        if (m.now() >= it->second) { m.keypad.set(static_cast<taurus::Key>(it->first), false); it = pending_release.erase(it); }
        else ++it;
      }
      double w = wall();
      if (run_seconds > 0 && w >= run_seconds) break;
      if (max_insns && m.cpu.instr_count() - insns_before >= max_insns) break;
      if (why == taurus::Raps2::Stop::MaxInsns) {
        run_script();
        // Real time: the guest may be at most `w` seconds old (with a cap of 50 ms of catch-up work per iteration so that
        // input and drawing stay responsive when the host is too slow).
        u64 target = no_throttle ? m.now() + 20000000ull
                                 : start_cycles + static_cast<u64>(w * static_cast<double>(taurus::Raps2::kCpuHz));
        if (target > m.now() + taurus::Raps2::kCpuHz / 20) target = m.now() + taurus::Raps2::kCpuHz / 20;
        if (target > m.now()) {
          m.set_cycle_limit(target);
          why = m.run(max_insns ? max_insns - (m.cpu.instr_count() - insns_before) : 0);
          m.set_cycle_limit(0);
        }
      }
      if (why != taurus::Raps2::Stop::MaxInsns && !stopped_msg) {  // guest stopped (panic/idle forever): keep the last frame up
        std::fprintf(stderr, "guest stopped (%s); close the window to exit\n", why == taurus::Raps2::Stop::Fatal ? m.fatal_message().c_str() : "idle/spin");
        stopped_msg = true;
      }
      if (w - last_present >= 1.0 / 60 || last_present < 0) {
        SDL_UpdateTexture(tex, nullptr, m.lcd.pixels(), taurus::Lcd::kWidth * 4);
        const Uint8 light = m.lcd_if.display_on() ? 255 : 50;  // display off (power save, ~20 s after the last key): dim the last picture
        SDL_SetTextureColorMod(tex, light, light, light);
        SDL_RenderClear(ren);
        SDL_RenderCopy(ren, tex, nullptr, nullptr);
        SDL_RenderPresent(ren);
        last_present = w;
      }
      if (state && w - last_save >= 2.0) { state->flush(); last_save = w; }
      if (std::getenv("TAURUS_STATS") && w - last_stats >= 2.0) {
        std::fprintf(stderr, "wall %.1fs guest %.2fs insns %llu\n", w, guest_seconds(), static_cast<unsigned long long>(m.cpu.instr_count()));
        last_stats = w;
      }
      // Ahead of real time (guest idle, or unthrottled off): sleep instead of spinning.
      if (!no_throttle && m.now() >= start_cycles + static_cast<u64>(wall() * static_cast<double>(taurus::Raps2::kCpuHz)) || why != taurus::Raps2::Stop::MaxInsns)
        SDL_Delay(2);
    }
    if (why != taurus::Raps2::Stop::MaxInsns && !quit && run_seconds <= 0) {
      while (!quit) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev))
          if (ev.type == SDL_QUIT) quit = true;
        SDL_Delay(50);
      }
    }
    if (why == taurus::Raps2::Stop::MaxInsns || quit) why = taurus::Raps2::Stop::MaxInsns;
    taurus::boot::set_audio_sink(record);
    if (audio) SDL_CloseAudioDevice(audio);
    SDL_DestroyTexture(tex); SDL_DestroyRenderer(ren); SDL_DestroyWindow(win); SDL_Quit();
    if (restart && state && state->flush()) {  // a new process without the one-time options
      std::vector<char*> args;
      for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--put") { ++i; continue; }
        if (a != "--factory-reset") args.push_back(argv[i]);
      }
      args.push_back(nullptr);
      std::fflush(nullptr);
      wav_file.reset();
      execvp(argv[0], args.data());
      std::perror("restart");
    }
  } else
#endif
  {
    if (window) std::fprintf(stderr, "built without SDL2: --window ignored\n");
    why = run_plain(max_insns);
  }
  if (state) state->flush();
  if (!lcd_ppm.empty() && m.lcd.save_ppm(lcd_ppm)) std::printf("display saved to %s\n", lcd_ppm.c_str());
  if (std::getenv("TAURUS_INTSUM")) {
    std::printf("enabled IRQs:");
    for (taurus::u32 i = 0; i < taurus::Intc::kSources; ++i)
      if (m.intc.enabled(i)) std::printf(" %02x%s", i, m.intc.pending(i) ? "*" : "");
    std::printf("\n");
  }
  if (std::getenv("TAURUS_JIT_STATS")) std::fprintf(stderr, "%s\n", m.cpu.jit_stats().c_str());
  if (std::getenv("TAURUS_CBUSSTAT")) taurus::cbus_dump_stats();
  if (std::getenv("TAURUS_TASKS"))
    for (int i = 0; i < 256; ++i)
      if (m.task_hist_[i]) std::printf("TASK %02x: %llu slices last pc=%08x lr=%08x\n", i, static_cast<unsigned long long>(m.task_hist_[i]), m.task_last_pc_[i], m.task_last_lr_[i]);
  if (const char* vd = std::getenv("TAURUS_VDUMP")) {  // debug: dump guest VA range lo:hi (hex) to file "vd" (path in TAURUS_VDUMP, range in TAURUS_VDUMP_RANGE)
    taurus::u32 lo = 0xD8000000u, hi = 0xDC000000u;
    if (const char* r = std::getenv("TAURUS_VDUMP_RANGE")) std::sscanf(r, "%x:%x", &lo, &hi);
    if (FILE* f = std::fopen(vd, "wb")) {
      std::vector<taurus::u8> pg(4096);
      for (taurus::u32 a = lo; a < hi; a += 4096) {
        if (!m.read_guest(a, pg.data(), pg.size())) std::fill(pg.begin(), pg.end(), 0);
        std::fwrite(pg.data(), 1, pg.size(), f);
      }
      std::fclose(f);
    }
  }
  if (std::getenv("TAURUS_ISADUMP"))  // debug: per-task ISA objects with their subscription lists
    for (taurus::u32 t = 0; t < 0x4b; ++t) {
      taurus::u32 d = m.read_guest32(0xD9C3F350 + t * 4);
      if (!d || d < 0xD0000000u) continue;
      taurus::u32 rom = d;
      taurus::u32 tab = m.read_guest32(rom + 4), cnt = m.read_guest32(rom + 0x14) & 0xFFFF;
      std::printf("ISA task %02x desc=%08x rom=%08x objs=%08x n=%u\n", t, d, rom, tab, cnt);
      for (taurus::u32 i = 0; i < cnt && i < 512; ++i) {
        taurus::u32 o = tab + i * 16, sub = m.read_guest32(o + 4);
        if (!m.read_guest32(o)) continue;
        std::printf("  [%u] obj %02x state=%u ctx=%08x handler=%08x sub=%08x:", i, m.read_guest32(o + 0xC) & 0xFF, (m.read_guest32(o + 0xC) >> 16) & 0xFF, m.read_guest32(o), m.read_guest32(o + 8), sub);
        for (int k = 0; k < 3 && sub; ++k) {
          taurus::u32 arr = m.read_guest32(sub + 4 * k);
          if (!arr) break;
          std::printf(" [");
          for (int j = 0; j < 24; ++j) { taurus::u32 v = 0; taurus::u8 b[2] = {}; m.read_guest(arr + j * 2, b, 2); v = b[0] | (b[1] << 8); if (!v && j) break; std::printf("%04x ", v); }
          std::printf("]");
        }
        std::printf("\n");
      }
    }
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
