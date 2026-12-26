# Kernel (MCUSW) notes for M4

Addresses are kernel virtual addresses (MCUSW loads at 0xF0100000, code at 0xF0100400). I/O window
0xFFD00000 = phys 0x20000000, 0xFFB00000 = phys 0x20100000, 0xFFC00000 = phys 0x40000000 (see hardware.md §4).

## Interrupt controller (phys 0x40000000 / virt 0xFFC00000) — from the driver at 0xF0310C58..0xF0310D28

IRQ bank at +0x00, a second bank with the same layout at +0x40 (probably FIQ: the code also reads its +0x08),
control block at +0x80.

| Offset | Access | Meaning (inferred from use) |
|---|---|---|
| +0x04 | W | init writes 1 (enable controller?) |
| +0x08 | R | number of the highest-priority pending enabled source, 0xFFFFFFFF if none (dispatcher loop) |
| +0x0C | W | write n: enable (unmask) source n (fn 0xF0310CD8) |
| +0x10 | W | write n: disable (mask) source n (fn 0xF0310CEA); init writes 0xFFFFFFFF = all |
| +0x1C | W | init writes 0 |
| +0x20 | W | select source n for +0x24/+0x2C |
| +0x24 | R/W | config of the selected source; handler registration writes 2; fn 0xF0310CAE swaps a value in |
| +0x2C | R | status of the selected source (fn 0xF0310CFC returns != 0): probably "pending" |
| +0x34 | W | written at init |
| +0x48 | R | second bank pending number (read at 0xF05EB524) |
| +0x60/+0x64 | W | second bank select/config (0xF05EB584) |
| +0x84 | W | init writes 5 |
| +0x88 | W | write 1: mask all IRQs, nesting (depth + 1). The scheduler's critical sections depend on it |
| +0x8C | W | write 1: undo one level (depth - 1) |
| +0x90 | R/W | the depth; writing 0 unmasks. IRQ entry returns at once if non-zero; written 0 by 0xF0310CA0 and from the IRQ path (0xF07056C4/08) |
| +0x94/+0x98/+0x9C | W | written by helpers 0xF05EB556/55E/578/596 around controller updates |
| +0x58 | R | read in ARM code at 0xF08649DC |

Init sequence (0xF06025FA): +0x04 = 1, +0x1C = 0, +0x10 = 0xFFFFFFFF, +0x84 = 5, then clocks?
0xFFD39900+0x34 = 0x200, 0xFFD39800+0x24 = 1<<26, +0x08 = 1<<26, +0x28 = 0x8201.

Functions: register handler `0xF0310C68(n, fn)` (stores fn in table 0xD9C46398[n], selects n, config = 2),
enable `0xF0310CD8(n)`, disable `0xF0310CEA(n)`, set config `0xF0310CAE(n, v)` (returns old), query
`0xF0310CFC(n)`. Sources: n < 0xE5 (229).

Model proposal: per-source enabled bit, pending (level) bit from devices, config word, priority = lower number
first unless config says otherwise; +0x08 returns the lowest-numbered pending&enabled source (or -1) and the
CPU IRQ line = any pending&enabled. Refine when the kernel's behaviour demands it.

## Interrupt numbers and the devices behind them (from register/enable call sites)

| IRQ | Handler(s) | Device registers referenced nearby | Guess |
|---|---|---|---|
| 0x01 | | | |
| 0x1E–0x23 | 0xF05DFEB9, 0xF05DFF77, 0xF05DFDE7 | | (one driver, 6 lines) |
| 0x26 | 0xF012EDDD | | |
| 0x2C, 0x2D | 0xF05DBD49, 0xF05DBDAF | | |
| 0x48, 0x49 | 0xF0245C1D, 0xF0245B13 | | |
| 0x4E–0x50 | 0xF027B411 | | |
| 0x51–0x54 | | 0xFFD30500 | |
| 0x62 | 0xF012E411 | | |
| 0x63, 0x64 | 0xF04A0ECD, 0xF04A0E21 | 0xFFD30600 | |
| 0x6A, 0x6B | | | |
| 0x75 | 0xF06013C3 | | |
| 0x82 | 0xF0211141 | | |
| 0x8A–0x8F | 0xFE000xxx (fast code copied to 0xFE000000) | 0xFFD30300 | probably MCU↔DSP mailbox (MDI) |
| 0x90, 0x91 | 0xF02459FF | | |
| 0x94 | 0xF0243EBF | 0xFFD36400 | |
| 0xB2 | 0xF05EA5BF | 0xFFD40280 | |
| 0xCC | 0xF027B3F1 | | |
| 0xCD | 0xF0244BDF | 0xFFD31C00 (GENIO) | GPIO interrupt |
| 0xD5 | 0xF03109FB | 0xFFD38200–0xFFD38600 | secondary interrupt mux (30 sub-sources, status via fn 0xF0310966, ack 0xFFD38288 = 0x800) |
| 0xDD | | | |

The OS tick timer is not identified yet: find it at run time (first IRQ the kernel enables + the device it programs).

## Start-up waits (agent log, 2026-12-04)

Debug aids added: `TAURUS_KTRACE=1` logs the kernel trace points (fn 0xF0336906: module<<16, line, fn, n, args) as `[KT]`;
`TAURUS_TIMERLOG=1` logs OS timer arming; `TAURUS_SAMPLE=lo:hi` prints the PC after every 4096-insn slice in an
instruction-count window (poor man's profiler: `| grep ^SAMPLE | sort | uniq -c | sort -rn`). NB: `--probe` works at any
instruction address, but the hw logs go to stdout: redirect/grep them.

What the "10 s power-off" was (all three together):
1. The power-off task (0xF05DB424 / 0xF05DB686) is the power-state machine. It receives message ids (id-0xC0): 0x119 =
   "start-up not finished within ~2 s" (timer started via f0466b30(0x119, 1999 ms) because start-up reason state bit 1 is
   set; with PMM item 0x2b missing -> 0xFF). Receive = 0xF0475584 (OS message receive), timers = 0xF0466b30(id, ms).
   The power-off fires when the 2 s message timer expires before the start-up handler (0xF0371BCC, message 0xB1) finishes.
2. The start-up handler runs the MCU<->DSP bring-up (task fn 0xF01D812D, trace module 0x3F): it downloads the DSP image
   word by word through the semaphores 0x20038B04.. (spin at 0xF05EB640). Our HLE answered each handshake after 20000
   cycles (=4 s of emulated time in total), far beyond the 2 s watchdog. Now 40 cycles.
3. The OS tick: there are TWO identical one-shot timers: 0x20039280 (IRQ 0xDD, kernel timer queue head) and
   0x20040280 (IRQ 0xB2, +4 enable, +0x24 countdown, +0x28 adjust). The 5 ms tick that drives all message timers
   (f0466b30) is the second one; it was never modelled, so no kernel timeout ever fired correctly. Implemented
   (`Raps2::timer_arm(t, ticks)`).
Other things the kernel needed after that:
- OneNAND cache read commands 0x0E / 0x0C (kernel XSR driver 0xF02023EC): 4 KB per op; FPA names the 2nd page, page FPA-1
  goes to the selected DataRAM and FPA to the other one (verified: paged MCUSW1 ctors then start at function entries).
  Used for the demand-paged MCUSW1 (VA 0xF3000000 + (flash - 0x10E0400)).
- 0x20036704: write 2 then spin until bit 2 (PLL/clock done) -> report done.
- ROM service 0xFFFF080C (variadic wrapper) func 0x14 must return 1 (DSP0 image check, 0xF05E0140).
Progress: boot now gets through DSP init (trace lines up to 707), MCUSW1 paging, ~208 M instructions / 0.8 s emulated.
Current blocker: panic hw_reset_generate(13) at 0xF05D98B2 (lr f05d98b7): list lookup 0xF05D981C(id=0x4E, type=0x80)
in the power module's table at 0xD9C31DF4 returns 0 (assert). Looks like a message/timer entry that was expected to
exist (race with our timers or a missing earlier event). Unexplored: PMM items (0x2b, 0xC1, 0x135 ... read via
0xF037EBC2 return 0x11 = not found because the PMM flash area is empty).


## Boot to the first picture (agent log, 2026-12-05)

Path from the old blocker (hw_reset_generate(13) in the power module) to the NOKIA boot logo on the LCD. All fixes are in
`src/boot/hle_patches.cpp`, `src/machine/raps2.cpp`, `src/hw/lcd.cpp`, `src/cpu/arm_exec.cpp`.

1. **0x4E/0x80 power-registry entry.** The table at 0xD9C31DF4 is a registry of (id, type) records kept by the power module
   (add = 0xF05DAB44, delete = 0xF05D987C, wrapper 0xF05D99DA(op, id, type), op 0 = delete, 1 = add). The entry (0x4E,0x80) is
   added by the module-init message handler 0xF027C9FF (message 0xC012 of module 0x12, handler table 0xF07CF904, strings
   "BTCS_RUNLEVEL_*") through 0xF0286820. That message never arrives before the power-on request (0xF027D5F4 -> 0xF0286850
   deletes the entry) comes in, so the delete asserted. Cause not found (ordering of start-up messages); worked around by
   skipping the delete at 0xF0286850 (HLE patch).
2. **CP14.** The kernel's trace code executes `MRC p14,7,r0,c0,c0,0` (0xF0711820, chip id). Undefined on our CPU -> kernel
   coredump. Now reads 0 (only opc1 = 7; other CP14 stays undefined, unit test).
3. **OS timers were wrong.** The two timers (0x20039280 IRQ 0xDD, 0x20040280 IRQ 0xB2) are signed 32-bit down counters at
   38.4 MHz: +0x24 write = set, +0x28 write = ADD, +0x24 read = counter (keeps counting below zero after the expiry), IRQ when
   it crosses zero, +4 = enable. The kernel's timer-queue ISR writes the next delta (0xFFFFFFFF = queue empty -> never fires)
   into +0x28. The old "one-shot countdown" model fired spurious tick IRQs with an empty queue -> assert in 0xF05EA64E.
   See `Raps2::timer_set`. Debug: TAURUS_TIMERLOG=1.
4. **PMM item 0x2B** (power module start-up reason mask): flash PMM is empty so every PMM read returns "not found" (0x11) and
   0x2B defaults to 0xFF, arming the 2 s "start-up not finished" power-off (message 0x119). HLE of 0xF037EBC2 returns 0.
   Other PMM items (0xC1, 0x135, 0x8, 0x60, 0x134, ...) still "not found" and the firmware copes. A real synthetic PMM
   would need the item format of 0xF0222C5C.. (not decoded).
5. **Modem device 0x7C.** After the DSP bring-up the power module waits for device 0x7C (cellular modem; table 0xF080FACE) to
   announce itself (handler 0xF05DA228 clears the device's bit in the mask byte 0xD9C31DC8+0x13; when empty it sets state 1,
   sends 0xDC ...). The 1.4 s timer 0x117 eventually ends in the timeout 0xF05DAFCC -> reset 0x18. HLE: the timeout is turned
   into the "device alive" event (tail call into 0xF05DA228 with sender 0x7C forced at 0xF05DA234, router-table byte
   0xD9C3E9CA+0x1F set).
6. **Start-up reason bit 0.** The ADA reason word (0x4004 here) never has bit 0; kernel 0xF06B9C74 ("MTC_Prod_MandatoryInit: PWR
   key startup: Show BootLogo") only shows the boot logo when it is set. HLE: set bit 0 at ADA 0x08001D32.
7. **LCD.** After 5 the panel gets initialised and the logo is DMAed. Register model: `LcdInterface` (src/hw/lcd.cpp). The
   panel is a DCS-like controller: 0x2A/0x2B window (4 parameter bytes, big endian), 0x2C memory write, 0x3A = 6 (18 bit),
   0x29 display on, 0xDA/DB/DC ID reads. Control word (+4): 0x07600000 = command byte follows in +0x10, 0x0764xxxx = data
   phase of (xxxx+1) bytes, packed 4 per FIFO word; bit 31 = pixel stream. The frame is pushed by the DMA controller:
8. **DMA controller** at 0x20040C00 + n*0x400 (n = channel, IRQ 5+n; driver 0xF05EAC58..0xF05EB05E): +4 enable, +8 start (write
   non-zero; reads 1 while busy, kernel stops it by writing 0 and polling), +0x14 source (physical), +0x18 unit bytes,
   +0x20 destination (fixed when it is a peripheral), +0x2C count-1. The frame buffer is 240x320x32 bit (0x00RRGGBB), 76800
   words per frame, pushed to 0x20022610 in one DMA; the LCD model treats each word as one pixel. Debug: TAURUS_DMALOG=1,
   TAURUS_LCDLOG=1, TAURUS_LCDDUMP=prefix (save every completed frame), TAURUS_INTSUM=1 (enabled IRQs at exit).

Result: frame 1 white (panel clear), frame 2 = NOKIA logo ([screenshot, not in repo]), ~95 M cycles (0.3 s emulated, ~5 s host).

## After the logo: I2C, ISA phases, energy task (agent log, 2026-12-05)

- The post-logo stall was an I2C master at 0xF0600xxx (phys 0x20030900 block): the object 0x0c handler waits for a transfer-done interrupt (IRQ 0x75, status bit 0 at 0x20030908, write-1-to-clear). raps2.cpp now completes any transfer 2000 cycles after the start write to 0x20030924. MTC then runs its ISA init phases (0x80/0x82/0x84, acks 0x81/0x83/0x85) for objects 0x0a, 0x15, 0x05, 0x06, 0x0e, 0x04, 0x14 (UI), broadcasts msg 0xC0, runs self-tests and enables IRQ 0xCD.
- Task ids are not table indexes. Task id = byte at [0xD9C332A4]+2. Object 0x14 (UI) runs as task 0x2e; the name table is at 0xF0810CEC.
- Task 0x2c (energy/ADC) polls Pearl ADC channels over CBUS forever (calls from 0xF06027A9/0xF06027FB, semaphore spin at 0xF05EB640). It ping-pongs with task 0x49 so the CPU never idles; host CPU stays at 100%. Mitigations so far: 0xF0310BC2 (microsecond busy delay) skips time instead of spinning, MCU-DSP semaphores answer immediately, Pearl reg 8 start bit self-clears, ADC channel 3 preset. The loop still does not exit: the exit condition (a Pearl ADC/charger value the filter at 0xF01D8D4A/0xF01D8D9C accepts) is unknown.
- Debug env vars: TAURUS_STRACE, TAURUS_ISI, TAURUS_OSMSG, TAURUS_TASKS, TAURUS_TASKPC=hex, TAURUS_TRACETASK=hex|seq, TAURUS_TRACEFROM=insn, TAURUS_CBUSSTAT.
- Last screen: [screenshot, not in repo] (white panel after the logo; nothing drawn after frame 4).

## Session 4: what the "stuck" state really is (agent log, 2026-12-05)

**The energy task is not the blocker, and the guest does idle.** Task 0x2c (ENERGY_TASK) wakes about every 73 ms of emulated
time (~22 M cycles), runs ~28 K instructions (ADC channels 3 and 8 through Pearl reg 8, ring-buffer min/max filter
0xF01D8D4A/0xF01D8D9C, state machine message handler 0xF01E2B90) and sleeps again; task 0x49 (OS_IDLE_TASK, WFI at
0xF0705C20) runs in between and the emulator fast-forwards to the next event. The "100 % host CPU" was only the unpaced run
loop. 100 M instructions are ~190 s of emulated time. Nothing in the filter/ADC code waits for a particular value.

**Task ids.** Task id = index in the name table 0xF0810CEC + 4 (checked: ENERGY_TASK idx 40 -> 0x2c, OS_IDLE idx 69 -> 0x49,
UI_TASK idx 20 -> 0x18, FILE_TASK idx 42 -> 0x2e, ACCESSORY_TASK idx 29 -> 0x21, MONITOR idx 49 -> 0x35). The earlier note
"object 0x14 (UI) = task 0x2e" is wrong: task 0x2e is FILE_TASK, and task 0x18 (UI_TASK) hosts only ISA object 0x62, which
subscribes to resource 0x17 / msg 0x21 (battery/energy indication from task 0x2c). The Series 40 application tasks are
0x13..0x20 (JAVA, JAVA_PAINTER, RB_WAE1, RB_TIMER1, PND, UI, APPL_PROT, ... ADL); they run their MCUSW1 (0xF3......) start-up code
once (~14..17 M insns) and then block. MCUSW1 maps to VA = 0xF3000400 + file offset of 010e0000_MCUSW1.bin.

**ISA object tables.** Task descriptors: pointer table at 0xD9C3F350 (index = task id) -> ROM descriptor: +4 = table of
objects (RAM, 16 bytes each: ctx, subscription list, handler, object id at +0xC), +0x14 (low half) = entry count. A
subscription list is a list of pointers to arrays `0xFFFF, (resource<<8|msgid)..., 0`. Dispatcher: 0xF03ACC86. Examples:
MTC/power object 0x42 (task 0x2a, handler 0xF05DA829) subscribes to 0xDC01 (device alive, handled at 0xF05DA228) and 0x6F41
(-> 0xF05DA370, never received so far, sender unknown). The F3 side has an ISI resource dispatcher at 0xF31A589A (table
0xD961D550).

**Time line of the start-up (cycles @ 299.52 MHz).** 0.85 s: first ISA phase round (0x80..0x83) for objects 0x0d,0x07,0x09,
0x08,0x23,0x18,0x06; 5.87 s: phase 0x84 (after a 4.9 s wait for object 0x0d's ack 0x83, the HLE'd modem time-out) and a second
group (0x0a,0x15,0x05,0x06,0x0e,0x04,0x14(FILE)); 5.9 s: MTC (0x42) sends `c2 00 04` then `c0 08 04` (state change) to objects
0x0a,0x0c,0x05,0x08,0x09,0x07,0x06 and, 1 M cycles later, to five subscriber tasks (0x34,0x2d,0x3e,0x32,0x29); at 5.96 s
(LCD frame 4) task 0x2a clears the display to white via the LCD driver (PC 0xF02F9A44; this is the white frame, it is the MTC,
not the UI). After 8.3 s the last OS messages are accessory-task (0x21) notifications (resource 0x1C) to objects 0x08/0x0c; from
then on only the periodic energy/accessory traffic remains. Requests to device 0x7C (resources 0xE6, 0xF2, 0xF3, 0x15 msg
0x7A/0x7C from the MTC) are never answered; the UI tasks have not sent a single ISI message yet.

**Conclusion so far.** The kernel/MTC start-up is complete (MTC "normal" state broadcast), but the Series 40 UI application
never starts to talk, so it is waiting for something the modem side (device 0x7C: MTC/NETWORK/SIM/SECURITY servers) or the
file system (FILE_TASK; PMM/ user area of the flash is empty) would deliver. Press of the power key / OK at 7..8 s changes
nothing. Candidates, in order: (1) PN_MTC reply from 0x7C to the 0x15/0x7A request and message 0x6F41 for object 0x42;
(2) file-system mount/format state (task 0x2e spends ~1 M insns in a strcmp loop at 0xF01043B8 at 25.3..26.1 M insns);
(3) PMM items (product profile), see "Boot to the first picture" item 4.

**Input model (unverified).** `src/hw/keypad.h` (state word, one bit per `Key`), wired in `Raps2`: every change raises GPIO IRQ 0xCD
(its ISR 0xF0244BDF reads the secondary mux status bit 25 at 0x20038228; no register view exists yet) and the power key also sets
bit 0 of the PEARL interrupt status (reg 1; mask = reg 2; write 1 acks) which raises IRQ 0xD5 (kernel mux 0xF03109FA: reads
PEARL regs 1/2 and 0x21/0x23 through the "pin" reader 0xF0310966 = CBUS read 0xF06027D0; bit -> handler table 0xF081C8E8). The
matrix scan itself (Keyboard server "input_devices", 0xF01F1F84 region; self tests ST_KEYBOARD_STUCK_TEST/ST_PWR_KEY_TEST) is not
decoded: decode it when the UI is alive and the key IRQ shows up as enabled.

**Host side.** `--run-seconds N`, `--no-throttle`, `--press NAME@SEC[+HOLD]` (scripted key presses by guest time, also headless),
SDL keys: arrows, Enter/Space = OK, F1/Q = left soft, F2/W = right soft, F3/E = call, F4/R/Esc = end (the phone has no Clear key),
digits (also keypad), `-`/KP* = *, `=`/KP/ = #, F12/Home/P = power. The window loop paces the guest to real time
(`Raps2::set_cycle_limit`: the idle CPU fast-forwards only up to the horizon, the front end sleeps 2 ms when ahead), max 50 ms
catch-up per iteration. Idle host CPU is low (the boot itself runs ~4-5 M insn/s). New debug env vars: TAURUS_ABORTLOG (prefetch/data
aborts with LR; shows MCUSW1 demand paging), TAURUS_F3LOG (which task executes 0xF3...... code), TAURUS_STATS (window: wall/guest time),
LCDDUMP lines now print task id and PC of the frame completion.

## Session 5: MTC state, self-test patch, idle, and what the UI waits for (agent log, 2026-12-05)

- The old "white frame" after the logo is the S40 "Contact service" screen. MTC state numbers seen: 1 = NORMAL, 4 = black,
  5 = "Local mode", 8 = "Contact service" (start-up self-test failure). MTC picks the state from the aggregate of the
  STServer start-up tests (runner 0xF05F77CC, aggregator 0xF05F9296). Three tests that depend on PEARL (0xF05F970C, 0xF05F9C22,
  0xF05FAB9A) report 0x0C; patched (hle_patches.cpp, hook 0xF05F77F0) to report 0, so MTC starts in state 1.
- With state 1 the idle task reached deep sleep: 0xF010B5D4 copies a routine to SRAM (0x080038BC), flushes caches, hands over to
  the boot ROM and waits on the semaphore 0x20038B20. Patched to run the plain WFI routine 0xF0705C00; the semaphore
  register is preset to 1 anyway. The kernel's timer-0 sync handshake (0xF05DF6A4: +0x18 = 1, wait +0x20 == 5) is answered in
  raps2.cpp. After both, the machine idles (time warps to the next timer) instead of halting.
- The ISI injector (src/boot/hle_inject.cpp, TAURUS_INJECT="sec:hex;..." for experiments) delivers messages through the
  firmware's own allocator 0xF03AB01C and router 0xF05E224C from task context. Debug vars added: TAURUS_ISADUMP, TAURUS_VDUMP
  (+_RANGE), TAURUS_WATCH=va, TAURUS_HEXAT, TAURUS_REGAT, TAURUS_MTCSTATE (override start-up state; do not leave set).
  TAURUS_MODEMHLE=1 enables an experimental generic answer to anything sent to device 0x7C (not understood by MTC: unknown id
  -> common-message reply to the faked device -> panic; off by default).
- Where it stops: S40 tasks 0x13..0x20 start and block in receive; UI_TASK (0x18, handler 0xF319B6D5) is alive. Its key switch
  (resource<<8|id) handles 0x1721 from CORE_LO (0x2c): body [2..3] is a flag word (seen 0x08, 0x01, 0x04); bit 4 (0x10)
  calls 0xF319B3E2(1), the step that starts the UI. Nothing sends it. MTC_STATE_INFO_IND (res 0x15 id 0xC0) is not understood
  by the UI object (answers COMMON "not supported"). MTC (task 0x2a) sends requests 0x7A/0x7C (res 0x15) to the modem and waits;
  the reply ids are unknown. Next: find what makes CORE_LO (0x2c, talks to task 0x35 resource 0x38, msg 0x0E/0x0F) emit the 0x10
  flag, or inject 0x1721/0x10 after the other three flags (a plain early injection had no visible effect).

## Session 6: ComMgr / device 0x7C, UI task start

- MTC start-up is a phase protocol: MTC_CTRL (task 0x36) sends phases 0x80/0x82/0x84 per group and expects acks 0x81/0x83/0x85 (dispatcher 0xF03AD7B2, ack sender 0xF03ABDF8, end-of-pass check 0xF03AD5EE).
- Root cause of the stall after group 1: obj 0x3b ("ComMgr", task 0x2a) pings device 0x7C (COMMON 0xE6/0x0D) through the ISI router 0xF05E224C. The router returned status 8 (unroutable), so the object never acked. Fix (now default, `TAURUS_NOROUTE7C` disables): set router byte 0xD9C3E9CA+0x1F = 1 so 0x7C is routable; messages to it vanish.
- Run-loop timing bug: `skip_cycles()` (idle-loop acceleration HLE) advanced time without ending the CPU slice, so due device events/IRQs fired late and a task's 0x82 message went unprocessed. `skip_cycles` now calls `cpu.request_stop()`. Boot goes from 50 to ~680 OS messages; UI task 0x18 starts and runs stably.
- New debug vars: TAURUS_BUDGET (slice size), TAURUS_OSBT, TAURUS_NOFAKE, TAURUS_FORCEPHASE (not a fix, causes ComMgr panic), TAURUS_MODEMLOG (log everything sent to 0x7C), TAURUS_DMADUMP=prefix (raw LCD DMA sources, with TAURUS_DMALOG), extended TAURUS_ISADUMP / TAURUS_REGAT.
- Result: task 0x18 pushes LCD frames but they are black (frame 3/5 all zero, frame 4 has a 236x~130 band of value 0x000001 near the bottom). The 0xF319B3E2 call repeats with r0=0 and does not start a screen. Next blocker: find what the S40 UI needs to leave the black state (likely MTC mode / startup-reason or SIM/security state messages to UI 0x18; messages to 0x7C seen in TAURUS_MODEMLOG may hint at expected modem answers).
- --press keys (power, ok, call) produced no visible change yet.

## Session 7: C: drive HLE, UI still black

- tools/cnt_image.py builds a FAT16 image (firmware/rm540_11.00/c_drive.img) from the BB5 content image
  (fpsimage block type 0x30, sub[13:21] = len, addr). hle_patches.cpp serves it as drive 0 (C:) through the
  kernel media API: read 0xF034092E / write 0xF03409E6 (drive, lsn, count, buf; return 0 = success), open
  0xF0340884, capacity 0xF0340BA2. Sector 0 is a synthetic MBR (type 0x06, partition start 0x80); the kernel
  rejects a bare FAT boot sector. Drives 3/4 are the PMM: never intercept. Debug: TAURUS_CDLOG, TAURUS_CDRIVEID,
  TAURUS_NOCDRIVE, TAURUS_FSLOG (file opens), TAURUS_BTAT (stack backtrace at pc), TAURUS_ADC1 (Pearl ADC ch 1).
- Result: C: mounts, UI/MTC startup goes much further. ADC channel 1 now defaults to 0x300 (energy task
  measured 0 forever before).
- ISA_DYNSW (S40 libs: libs40sa.so etc.) lives at C:\predefdynsw; no DYNSW access/dlopen was observed yet.
- UI creates windows and cycles display on/off, but never allocates surfaces: frames stay black
  ([screenshot, not in repo]). Keys do nothing (IRQ 0xCD never enabled; 0xCE is).
- Next leads: why dlopen of the S40 libs is never attempted (startup-control server 0xF33DE9A4 reads
  ui_startup_ctrl.txt; energy indication flag 0x10), keypad IRQ decoding.

## Session 8 (2026-12-05): SIMSON gate, keypad matrix, UI start-up stuck on object 0x07
- Debug aids: TAURUS_FSRES (open results after FSLOG), TAURUS_NANDLOG (OneNAND reads, blocks 300-399); FSLOG wide-char decoding fixed.
- UI object 0x08 on task 0x18 waits on the SIMSON server (task 0x3c) state byte polled by kernel fn 0xF044FC9A. Experiment
  TAURUS_SIMREADY=n forces r0=n there when it returns 0; with it the UI start-up batch (12 objs) advances to object 0x07
  (handler 0xF33DB861, ctx 0xD9C8A9A4), whose sub-state byte (ctx+0x79) goes 0 -> 2 -> 0xa -> 0xb and then it stays at phase state 2.
  It received events 0x1f03, 0x0e91, 0x3501, 0x0812 (MTC reply 12 07 63) and still defers its ack. The missing event is unidentified.
- Keypad: GPIO pin table 0xF081A9D4, scan 0xF01F0C04, matrix read at 0x20038224 (modelled in raps2.cpp: rows idle high, key pulls
  row low when its column output is low; GPIO out shadow via 0x20031CC4/CC8). Key->(row,col) table is a GUESS, unverified. An all-pressed read
  overflowed a stack buffer at 0xF01F0D8A (hw_reset 34), so idle must read 0xFFFFFFFF.
- Injecting CORE_LO 0x1721 (energy flag 0x10) and TAURUS_FORCEPHASE do not help (the latter panics).
- Frames are still black ([screenshot, not in repo]). Next blocker: what object 0x07 waits for
  (watch ctx+0x79 and messages to/from tasks 0x46/0x2a/0x3c around insn 226M-229M).

## Session 9: the UI starts and draws (agent log, 2026-12-05)

- UI object 0x07 (handler 0xF33DB861, MCUSW1) is a state machine keyed by ISI events `res<<8|id`. Its 0x0812 event is the reply of the
  security server (res 0x08; kernel object 0x51 in task 0x2a, handler 0xF0586CB9, request 0x0811 handled at 0xF0588934). The reply
  status byte [2] must be 5 ("no code needed", code 0x16 = no SIM) for the object to move on (state 9); anything else (we got 7) parks it
  in state 0xB waiting for a 0x0810 indication that only a modem would send. The server's state byte ctx+0x81 (ctx 0xD9C30F74) is
  initialised to 2 at 0xF05853E8 and nothing updates it without the SIM server. HLE (default on, hle_patches.cpp): an exec hook at 0xF05853E8
  writes 0 (TAURUS_SECSTATE=n overrides). Together with the SIMSON gate (0xF044FC9A, now default 3 = no SIM; TAURUS_SIMREADY=0 disables) the 12-object
  start-up batch completes and the S40 UI runs (Java suite files, settings, menus, events_serv.db, cds.db are opened from C:).
- Panic fix: kernel secure-storage transform 0xF058B53E (ROM service 0x12, device-key crypto on 16-byte blocks) returned 0, which MCUSW1
  asserts on (fota_menu.dat) and later fed garbage into SHA-1 (data abort, hw_reset 34). HLE at 0xF058B5C0: status 1, output = padded
  input copy ([sp+4]), length r7 (identity transform). TAURUS_SECLOG logs it.
- Result: the display shows real S40 content ([screenshot, not in repo]): a first-start list (date 01052011, time 0900) with a scroll bar.
  Rendering is incomplete (black background, no title/softkeys: resources/theme graphics likely not loaded yet). ~23 frames by 22 s guest
  time. Guest needs ~5 cycles/insn; the window run lags real time during this busy phase (guest 18 s at 30 s wall); the UI shows after ~35 s wall.
- New debug vars: TAURUS_UIEVLOG=handler_va (events + state byte), TAURUS_SENDLOG (ISA send 0xF3400D5C), TAURUS_PHASELOG, TAURUS_SECLOG.
- Note: `--lcd-ppm` without `--headless`/`--max-insns` runs headless unbounded (window=false); use --headless --max-insns with it.

## Audio: MCU mixer and DSP messages

The audio server (task 0x23, mixer 0xF0144800..0xF014D000) writes PCM into a ring buffer in shared memory and tells the DSP with ISI messages to
device 0x0C, resource 0xF3, object 0x06 (sent through 0xF03AC42A). Body: stream, message id, big-endian fields; the answer's id is id + 1.

| id | meaning | answer |
|----|---------|--------|
| 30 | init | 31: +4 four buffer offsets, +0x14 their sizes, +0x24 / +0x28 offset / size of a fifth. The mixer never runs before this |
| 32 | open (+4 = 2) / close (0) a buffer | 33: +4 status, 1 = error |
| 34 | data written: +2 buffer, +4 write position, +8 blocks | 35: +2 buffer, +4 read position, once the blocks are played |
| 36 | wants microphone data | 37: +2 buffer, +4 write position |
| 3B / 3D | connect / disconnect | 3C / 3E: +2 echoed, +4 status |
| 3F, 51 | stream parameters, effects | 40, 52: status |

- Playback block: 0x780 bytes = 240 samples left, then 240 right, 24 bit in 32-bit words, 48 kHz (5 ms); the ring holds 16.
- Buffer 2 is the voice path (calls, but also AMR files and AMR sounds in Java games; the MCU decodes AMR, too): 16-bit mono PCM at 8 kHz,
  0x140 bytes = 20 ms per block, ring of 0x2800 bytes. +4 of message 34 is the write position there as well, +8 the number of blocks.
- Playing position: the DSP publishes the milliseconds played in a table in shared memory; 0xF05E0508(id, u32* out) looks it up. Ids (from
  0xF0145524): 2, 4, 6 = music, 3, 7 = voice. The Media player uses it for AAC and AMR (0xF01D21DA); MIDI counts by itself. `hle_dsp.cpp`
  answers the call. Without that the table pointer hits left-over boot code and the position is always 109 s (bar full at once).
- Shared memory base at [0xD9C3E464 + 0x30], valid offsets 0x140000..0x1C0000. Copies: 0xF05DFA58 (to DSP), 0xF05DFA60 (from DSP).
- Mixer flags: [[0xD964D0E4] + 4], bit 0x10 = waiting for a 35. With one stream on the loudspeaker (0xF02DCCAE) a 35 also puts the mixer to
  sleep until message 6A of resource 0x0B arrives (0xF013FD06 -> 0xF0144BEC).
- If a stream step is not answered within 2 s the music server resets the phone (0xF01D2F10).
