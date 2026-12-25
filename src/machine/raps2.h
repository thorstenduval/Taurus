#pragma once
// The Nokia RAPS2 SoC machine: physical memory map, devices, time base and run loop.
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "cpu/arm926.h"
#include "hw/cbus.h"
#include "hw/intc.h"
#include "hw/keypad.h"
#include "hw/lcd.h"
#include "hw/onenand.h"
#include "hw/unknown.h"
#include "machine/scheduler.h"
#include "mem/bus.h"

namespace taurus {

struct MachineConfig {
  u32 sdram_mb = 64;
};

class Raps2 {
 public:
  enum class Stop { MaxInsns, Fatal, UserStop, Idle, Spin };

  explicit Raps2(const MachineConfig& cfg = MachineConfig());

  Bus bus;
  Arm926 cpu;
  Scheduler sched;
  OneNand nand;  // CS0 at 0x00000000
  Pearl pearl;   // companion ASIC, reached through the CBUS controller
  CbusController cbus{pearl};
  Intc intc;     // 0x40000000
  Keypad keypad;  // host-side key state (see hw/keypad.h)
  Lcd lcd;       // main display framebuffer
  LcdInterface lcd_if{lcd};  // register interface at 0x20022600
  const MachineConfig config;

  // Loads flash.bin (OneNAND contents from offset 0). Returns false and fills *err on failure.
  bool load_flash(const std::string& path, std::string* err = nullptr);
  // Installs the HLE boot ROM, loader hooks and patches; leaves the CPU at the ADA entry.
  void power_on();

  // Runs up to max_insns instructions (0 = unlimited) or until a fatal error / stop request / WFI deadlock.
  Stop run(u64 max_insns);
  // Real-time pacing support: run() returns MaxInsns once now() reaches this cycle (0 = no limit); while the CPU is
  // idle (WFI) time is only fast-forwarded up to the limit, so the caller can sleep instead of spinning.
  void set_cycle_limit(u64 c) { cycle_limit_ = c; }
  static constexpr u64 kCpuHz = 299520000ull;  // MCU clock: 1 cycle per instruction, 299.52 MHz
  void request_stop() { stop_requested_ = true; cpu.request_stop(); }
  void fatal(const std::string& msg);
  bool is_fatal() const { return fatal_; }
  const std::string& fatal_message() const { return fatal_msg_; }

  // Cycle counter: executed instructions plus fast-forwarded idle time.
  // Account for time spent in code the emulator skipped (HLE delay loops).
  void skip_cycles(u64 n) { idle_skip_ += n; cpu.request_stop(); }  // end the slice so due device events fire now
  u64 now() const { return cpu.instr_count() + idle_skip_; }

  // Stub device lookup by name (nullptr if absent).
  UnknownDevice* stub(const std::string& name);
  const std::vector<std::unique_ptr<UnknownDevice>>& stubs() const { return stubs_; }

  // Guest memory access through the CPU's current translation (MMU on: via translate; off: physical).
  bool read_guest(u32 va, u8* out, size_t len);
  u32 read_guest32(u32 va);
  bool write_guest8(u32 va, u8 v);
  bool write_guest(u32 va, const u8* data, size_t len);
  std::string read_guest_cstr(u32 va, size_t max = 512);

  // Firmware log sink: every message the loaders/kernel print through their printf. Default: stdout.
  std::function<void(const std::string& tag, const std::string& msg)> fw_log;
  std::vector<std::string> fw_log_lines;  // copy of everything printed ("[TAG] msg")
  bool trace_pc = false;

  // Registers, CPSR, last 64 PCs and a guess at the call stack (code-looking words on the stack).
  std::string dump_state();

 private:
  void build_memory_map();
  // Two identical one-shot timers: 0 = 0x20039280 (IRQ 0xDD), 1 = 0x20040280 (IRQ 0xB2, the 5 ms OS tick source).
  int64_t timer_value(int t) const;
  void timer_set(int t, int64_t value, bool add);
  void timer_enable(int t, bool on);
  void dma_start(int ch);
  u64 dma_event_[6] = {};
  bool dma_busy_[6] = {};
  u64 timer_event_[2] = {0, 0}, timer_t0_[2] = {0, 0};
  int64_t timer_c0_[2] = {0, 0};
  bool timer_enabled_[2] = {false, false};
  u64 sample_lo_ = 0, sample_hi_ = 0;
  bool task_sampling_ = false;
  u32 i2c_status_ = 0;
  u64 key_trace_until_ = 0;
  u32 gpio_out_ = 0xFFFFFFFFu;  // output latch of the 0x20031C00 GPIO block (keypad column drive)
  u32 gpio_dir_ = 0;            // output-enable bits of group 1 (pins 0x20..0x3F)
  u32 gpio_pending_[4] = {}, gpio_en_[4] = {};  // pin interrupt latch / enable per 32 pins
  u32 keypad_matrix_read() const;
  bool matrix_key_down(int pos) const;
  void keypad_changed(Key k, bool down);
  void schedule_rtc_minute(std::shared_ptr<u64> gen);
  void gpio_irq_update();
  static constexpr u32 kTePin = 1u << 25;  // GPIO group 0: display tearing-effect line
  void schedule_vsync();
  bool vsync_scheduled_ = false;
  int trace_task_ = -1;
  int last_task_ = -1;
  u64 trace_from_ = 0;
 public:
  u64 task_hist_[256] = {};
  u32 task_last_pc_[256] = {}, task_last_lr_[256] = {};
 private:
  void dsp_semaphore_written(UnknownDevice* dev, u32 addr, u32 val);
  UnknownDevice* add_stub(const char* name, u32 base, u32 size);

  std::vector<std::unique_ptr<UnknownDevice>> stubs_;
  u64 idle_skip_ = 0, cycle_limit_ = 0;
  bool fatal_ = false, stop_requested_ = false;
  std::string fatal_msg_;
};

}  // namespace taurus
