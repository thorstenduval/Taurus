# Progress log

Chronological development notes (one section per work session). Addresses are guest virtual addresses of the
firmware under emulation. For the stable description of the system see the other files in this directory.

# Taurus status

Research stage plus the M1 CPU core (`src/`). Findings: `docs/device-probe.md` (the real phone), `docs/firmware.md`
(firmware layout, memory map, boot chain, interrupts). Schematics: `docs/RM-540_schematics_v1.0_2wqa_51a.pdf`
(local only, git-ignored).

## Known

- Hardware: RAPS2 v4.1 (RAP3GS2v4 family) with an **ARM926EJ-S** (ARMv5TE) and a DSP; PEARL companion ASIC;
  MuxOneNAND flash; SDRAM; QVGA LCD over DMA.
- Firmware v11.00 (Euro) unpacked: `python3 tools/mcusw.py extract <file>.mcusw firmware/rm540_11.00/v0 0`.
  Not encrypted. Main images: MCUSW at 0xF0100000, MCUSW1 at 0xF3000000 (virtual).
- Memory: on-chip SRAM 16 KB at 0x08000000; SDRAM at 0x10000000 (confirmed); MCU ~300 MHz, DSP 235.2 MHz; peripherals 0x20020000–0x20052FFF and
  0x20100000; interrupt controller 0x40000000; boot ROM at 0 (not in the firmware: must be faked).
- Boot: ROM → ADA → RAP3NAND (builds the HW config block) → MCUSW entry 0xF0100400.

## Plan

Design: `docs/design.md`. Hardware reference: `docs/hardware.md`. Boot path and HLE boot ROM: `docs/boot.md`.
Milestones M1 (CPU) → M2 (machine + HLE ROM, ADA runs) → M3 (OneNAND, loaders run) → M4 (kernel runs) →
M5 (first LCD frame) → M6 (input).

## Progress

- Research done: see docs.
- M1 (CPU core): implemented and tested, see `docs/cpu.md`. Build: `cmake -S . -B build -G Ninja && cmake --build build`;
  tests: `ctest --test-dir build`; differential fuzzer: `.venv/bin/python tools/cpu_diff.py`.

## Where it stands (2026-12-04, session 2)

- M1 CPU core: done (unit tests + 48k Unicorn fuzz cases, 0 divergences).
- M2/M3: done. HLE boot ROM -> real ADA -> real RAP3NAND -> MCUSW authenticated and entered at 0xF0100400.
  Run: `./build/taurus --flash firmware/rm540_11.00/v0/flash.bin --max-insns 800000000` (~7 s)
- M4 in progress. The kernel's boot delay (0xF0310BC2, 140 ms) is just long, not a hang. OS tick modelled as a
  one-shot countdown: kernel writes ticks (38.4 MHz) to 0x200392A4, reads remaining back, IRQ 0xDD at zero
  (`Raps2::timer_arm`). The kernel boots to `[K] BSE`, `[K] LCD POWER ON...`, then dies with
  `Assertion failed @ LR=0xF0226D1F` -> `hw_reset_generate(13)` (panic fn 0xF039EF46, reset fn 0xF05EA998).
- Cause: Samsung XSR BML (same library as the loader's "BML Open error 801A0000", see src/boot/hle_patches.cpp and
  src/boot/xsr_format.cpp). The kernel opens its volumes via 0xF0343ED8 -> 0xF0343CF2 -> 0xF01FE6DA, which scans
  the reservoir (blocks 1000..1023, "ULOCKPCH"/"LOCKPCHD" headers, spare byte 5 == 0xFE marks a valid page via
  0xF01FE324) and fails on the blank area (error 0x801x0000), then asserts.
- Tried option 2 (HLE the kernel BML): forcing 0xF0343CF2 to return 0 only moves the failure (driver tables stay
  uninitialized -> data abort at 0xF0343C88); the kernel's XSR code is laid out differently from the loader's, so the
  loader's BML entry points can't be matched by instruction pattern. Dropped.
- Option 1 (synthetic reservoir, `synthesize_xsr_metadata` in src/boot/xsr_format.cpp, now called from
  `install_hle_patches`) goes much further. Learned so far about the XSR 1.7 reservoir (kernel code at 0xF01FE0xx..F01FEAxx):
  * sector = 512 B, 4 sectors/page, 256 sectors/block; "pairs" = two identical sectors; a page is valid when the
    pair is identical and spare byte 5 == 0xFE.
  * blocks 1000 ("ULOCKPCH") and 1001 ("LOCKPCHD"): header at page 0 sectors 0-1, copies read at sectors 6/10/14.
    Header u16 at +8 = age, +0xA u16. 0xF01FE8CC scans for them (returns 0 = OK now).
  * 0xF01FE51E scans a block-map LOG starting at sector 4 (page 1) of each header block: each record is one page
    (two mirrored sector pairs): marker u16 in {FCFE,FDFE,FEFE,FAFE}, age u16, then 0x7F (u16 block, u16 replacement)
    pairs terminated by FFFF/FFFF; a blank sector pair ends the log. One empty record at page 1 is now synthesized.
  * Header u16 at +0xA = partner/backup block number (kernel marks it used; 0 gave the DATA ABORT). Synth now sets
    it to blk+2. With that BML_Open (0xF0343ED8) returns 0 and the kernel erases/programs blocks 998/999 itself
    (first-time init of the reservoir; OneNAND model only warns about "locked block").
  * Partition table: 512-byte body sector pair (page 0 sectors 2-3 of blocks 1000/1001) is copied into the kernel's
    table buffer: u32 count at +0xC, 16-byte entries from +0x10 {id, attr, first block, number of blocks}. The kernel
    asks for ids 0x0A and 0x0B (devices 2 and 3, id = device + 8). Each partition must start with three identical
    header sectors (page 0 sector 0 of its first, 3rd and 5th block): u32 +0 in 1..100, u32 +8 in 1..8 (unit
    multiple), u32 +0x10 = "XSR3" (0x33525358); checked by the mount scan 0xF0207E70.
  * RESULT: the storage/BML step passes. The kernel no longer asserts and runs the full 3 G instructions.
- 0x20030910 bit 0 ("ready") answered; the OS timer also arms from writes to 0x200392A8 (kernel deadlines 2/6/10 s,
  ticks of 38.4 MHz, negative = late), reads of 0x200392A4 give the remaining ticks.
- RESULT (2026-12-04): THE OS RESPONDS. The kernel boots, starts its tasks, services timer IRQ 0xDD (handler 0xF05DF51F),
  idles in WFI between deadlines, and after ~10 s of emulated time (3.05 G cycles, 62 M instructions) a task at
  0xF05DB424 (entered from the scheduler, lr 0xF0571EAB) ends in the halt/power-off sequence 0xF0705944 +
  0xF0705A1C + `b .` (same sequence as hw_reset_generate). Looks like a start-up watchdog: it polls the time
  (0xF0475584 = coarse 32 kHz counter based) and shuts down when the boot did not finish in time.
- Next: find which start-up condition the other tasks are waiting for (every task blocks; the CPU idles) - likely
  DSP/MDI mailbox "ready" messages (IRQs 0x8A-0x8F, semaphores 0x20038B04..), Pearl/CBUS events, the printf channel at
  0x201EC000 (kernel messages "LCD Tear pin LOW..." appear there), GPIO 0xCD. Candidates to check first: which
  IRQ sources the kernel enables vs. which we ever raise (enabled: 0x2C, 0x2D, 0x75, 0xB2, 0xD5, 0xDD).
  Run: `./build/taurus --flash firmware/rm540_11.00/v0/flash.bin --max-insns 3000000000`
- Modem/network and the radio chips are out of scope (see memory); board photos confirm RAPS2 + Samsung K5W1G12ACK
  (MuxOneNAND+SDRAM MCP) + Pearl 4.0 are the only boot-relevant ICs.

## Lead log: display (parallel to the agent's boot-wait work)

- LCD register interface decoded from the kernel driver: docs/hardware.md "LCD interface". The emulator now answers the
  panel ID reads (0xE3/0x91/0x01) so the driver identifies a panel; the panel init itself never starts yet (kernel
  stalls earlier).
- Added `src/hw/lcd.*` (240x320 framebuffer with a DCS-like window, RGB565/666/888 pushes, PPM writer; unit test
  `lcd_window_and_formats`), `Raps2::lcd`, `--lcd-ppm FILE` and `--window` (SDL2 via sdl2-config; tested: opens/closes).
  Nothing feeds the framebuffer yet: wiring the data FIFO (+0x10) / DMA (+0x3C) to `Lcd::push_*` needs the panel to be
  initialised by the firmware first.

## Agent log: boot waits
- Cause of the ~10 s power-off: a 2 s start-up message timer (id 0x119) in the power task expired because (a) the DSP
  semaphore HLE was too slow (20000 cycles per handshake, now 40) and (b) the real OS tick timer 0x20040280 (IRQ 0xB2,
  5 ms) was not modelled. Details in docs/kernel.md "Start-up waits".
- Added: 2nd OS timer (IRQ 0xB2), OneNAND cache-read cmds 0x0E/0x0C (2 pages per op), 0x20036704 done bit, ROM service
  0x14 -> 1 (DSP0 check), debug env vars TAURUS_KTRACE / TAURUS_TIMERLOG / TAURUS_SAMPLE.
- Now: DSP bring-up and MCUSW1 demand paging work; boot reaches ~208 M insns then panics in the power module
  (hw_reset_generate(13) at 0xF05D98B2, table lookup id 0x4E/0x80 fails). Next: find who should have inserted that entry.


## Session 3 (2026-12-05): first picture

**The firmware now draws the NOKIA boot logo on the emulated LCD** (`[screenshot, not in repo]`, 240x320; frame 1 is the white panel
clear, frame 2 the logo). `./build/taurus` (no flags) opens the SDL window and shows it after ~5 s host time (0.3 s emulated);
`./build/taurus --headless --max-insns 200000000 --lcd-ppm out.ppm` saves it. Details and all the fixes that got here are in
docs/kernel.md "Boot to the first picture": timer model rewritten (signed down counters), CP14 probe, 0x4E/0x80 registry
delete skipped, PMM item 0x2B, "modem 0x7C alive" faked, start-up reason bit 0 (power key -> boot logo), LCD register model
(`LcdInterface`), DMA controller model (0x20040C00, IRQ 5+n). Unit tests pass (100).

Boot after the logo: the kernel is up and idle (WFI, periodic ADC/Pearl polling, 1.4 s power-module timers, a white/logo
refresh every few minutes of emulated time), no panics for 3 G instructions (~6 min emulated).

**Next blocker: nothing moves on to the idle screen.** Enabled IRQs at the end: 23 2c 2d 48 63 64 75 90 91 c4 c8 ce d2 d5 dd (only
0xDD, 0xB2 and DMA are ever raised); the GPIO/keypad IRQ 0xCD is registered but never enabled, so the UI/keypad drivers have not
started. The start-up (MTC: "MTC_STARTUP_TIMER", "MTC_Prod_SyncMessageSend function DSP_PRODUCT_INFO_IND", ISI messages from the
DSP/modem side) probably waits for DSP/MDI mailbox messages (IRQs 0x8A-0x8F / 0x23 handler 0xF05E001F) that nothing sends. Next
step: find what the MTC task waits for (message ids at the MTC task loop, strings in docs/kernel.md), then stub those DSP
messages; after that the key matrix / power key (GENIO 0xFFD31C00) needs an input model for M6.

Debug env vars: TAURUS_KTRACE, TAURUS_TIMERLOG, TAURUS_SAMPLE, TAURUS_DMALOG, TAURUS_LCDLOG, TAURUS_LCDDUMP=prefix,
TAURUS_INTSUM, TAURUS_INTLOG, TAURUS_SEMLOG.

## Session 3b (2026-12-05): past the logo
- Done: I2C master model; MTC and ISA init phases complete for all objects incl. UI (0x14); IRQ 0xCD enabled. Tests pass.
- Not done: idle/home screen never drawn (last screen [screenshot, not in repo]: white). Keypad model and SDL key mapping not added (no UI to drive yet). Window pacing not added.
- Next blocker: task 0x2c (energy/ADC polling of Pearl over CBUS) never settles, keeping host CPU at 100%; find the Pearl value that ends it. After that, find what the UI task 0x2e waits for (modem 0x7C replies, SIM, power key state). Details in docs/kernel.md.

## Session 4 (2026-12-05): pacing, input, and what the boot is waiting for
- Done: real-time paced SDL window (`--run-seconds`, `--no-throttle`, tested 12 s run: guest time == wall time, idle CPU low), key
  mapping + `--press` scripting, `Keypad` model (IRQ 0xCD, power key via PEARL interrupt status -> IRQ 0xD5; driver side unverified),
  PEARL interrupt status/mask, debug env vars (TAURUS_ABORTLOG/F3LOG/STATS). Tests pass (102).
- Finding: the energy task is a periodic 73 ms measurement, not a stall; the guest idles. Task ids are name-table index + 4
  (UI_TASK = 0x18, FILE_TASK = 0x2e). MTC reaches its "normal" state broadcast (5.9 s) and clears the LCD to white (task 0x2a); the S40
  UI tasks (0x13..0x20) run their MCUSW1 start-up and then never send an ISI message. No idle screen yet ([screenshot, not in repo]: white).
- Next blocker: whatever starts the Series 40 UI. Candidates: replies from device 0x7C to the MTC requests (res 0x15 msg 0x7A/0x7C) and the
  0x6F41 message for object 0x42; file-system/PMM state (FILE_TASK). See docs/kernel.md "Session 4".

## Session 5 (2026-12-05): MTC NORMAL, idle works, UI not yet drawn
Boot reaches the Nokia logo, MTC state 1 (NORMAL; self-test patch), and then the system idles correctly (deep sleep replaced by WFI,
timer-0 handshake answered). Screen stays on the logo (final frame /private/tmp/claude-501/s/276442719334/scratchpad/g_4.ppm).
Blocker: the S40 UI task waits for a CORE_LO flag message (res 0x17 id 0x21, flag 0x10) and MTC waits for modem replies to 0x7A/0x7C.
Details in docs/kernel.md "Session 5". ISI injector and debug env vars documented there.

## Session 6
Boot now runs MTC NORMAL past all groups (ComMgr/0x7C routable fix + skip_cycles slice-end fix), UI task 0x18 starts, ~680 OS messages, stable 400M insns. LCD frames after the logo are still black ([screenshot, not in repo]). Next blocker: why UI 0x18 draws nothing; see docs/kernel.md Session 6.

## Session 7 summary
C: drive (FAT16 from the content image) is HLE-mounted; boot reaches UI task activity but the screen is still black.
See docs/kernel.md "Session 7". Next blocker: S40 UI never draws (no dlopen of DYNSW libs seen); keypad IRQ undecoded.

## Session 8 summary
Boot reaches UI start-up phase 0x82; the UI still draws nothing (black frames). TAURUS_SIMREADY=1 gets past UI object 0x08;
UI object 0x07 is now the stall point. Keypad matrix read modelled (key map guessed, unverified). Windowed 40 s run OK, ctest passes.
See docs/kernel.md Session 8.

## Session 9 (2026-12-05): UI draws
No-SIM HLE now default (SIMSON gate, security-server state byte, secure-transform identity). UI start-up completes; frames show a real
Series 40 first-start screen (date/time list), [screenshot, not in repo] Plain windowed run stable (50 s tested). Next: missing background/title/
softkeys (resource/theme loading?), key input verification on the date/time screen. See docs/kernel.md "Session 9".

## Session 10: language pack (PPM) merged, text/theme render
Cause of missing text/background/softkeys: `flash.bin` lacked the language pack `rm540__11.00.ppm_b` (flash 0x01EE0000..0x02495400, blocks 247-292).
Fix: `python3 tools/mcusw.py merge firmware/archive-euro3/x/rm540__11.00.ppm_b firmware/rm540_11.00/v0/flash.bin` (backup: flash_nolang.bin;
flash.bin is git-ignored, so rerun the merge on a fresh checkout). Result: S40 date/time screen renders fully (status bar, title, softkeys).
TAURUS_NANDLOG now takes a block range (e.g. 240-300).

## Session 10b: input fixes, clock finding, speed
- Keys (user-verified): soft L/R, centre = Ok (matrix pos 25), d-pad pos1 L / pos2 R / pos5 U / pos6 D, digits. Phone has no Clear key. Call/End
  (pos 4 / 7) still unverified. Host keys are held down >= 125 ms of *guest* time (frontend) so a tap during a busy stretch is not missed.
- Clock: Pearl is not the RTC (TAURUS_PEARLLOG shows only audio-ish regs 37/41/42 after Save, nothing time-like). UI asks the PN_TIME ISI server
  (`TIME_QUERY_REQ`); that server's tick/RTC source is the next thing to trace. Time shown stays at the value set (09:00).
- "Connected device uses too much power" popup: from the USB stack's VBUS_OVERCURRENT state; trigger unknown (suspect power key -> Pearl int bit 0).
- Speed: host is a 2012 i5-3317U, ~19 M guest insns/s (was ~15). Done: CBUS spacing wait patch (0xF03108F0), kernel strlen HLE (0xF01042E8),
  LTO, O(1) TLB flush (epoch tags). Tried, no gain: bigger TLB, PGO. Profiler: TAURUS_PROF=1 (instruction-weighted, per-200M-insn phase tables,
  TAURUS_PROF_FROM=secs). Findings: boot + first start burn ~1 G insns in the first 20 s guest; hot spots there are the soft divide
  (0xF0104AA4 / 0xF01087D0), text layout (0xF0403CAA, 0xF04A327E) and table searches (0xF05DCE6A); later idle phases are strlen-heavy.
- CPU core tightened (session 10b): run() now has the try block around the whole inner loop, the instruction counter is the loop counter and the
  PC-history index, insn_len_ removed, cond table hoisted, CPU sources built as one unit (src/cpu/cpu_unity.cpp). Bare-core Thumb loop: ~17 -> ~40 MIPS
  (A/B interleaved; the host is shared/loaded so only interleaved comparisons mean anything). Real firmware only ~12-25% faster: the rest is cache/memory
  behaviour of the large guest working set. Next structural step would be a predecoded instruction cache. Cycle count of the 1 G-insn run is unchanged
  (5993980537), i.e. behaviour is identical.

## Session 10c: clock + sound investigation
- Clock: Pearl is Retu-like (reg 1 status W1C, reg 2 mask, regs 3/4 RTC day/time read once at boot = 0, reg 5 alarm). Firmware unmasks status bit 3 (RTC
  minute) and 5 (alarm) with reg 2 = 0xFDD7. Added: minute interrupt every guest minute (raps2.cpp, TAURUS_NORTC=1 disables) and reg 1 write-1-to-clear
  (it used to return the last written value). System time = RTC at boot (0) + elapsed; OS timer args are in 5 ms ticks (daily timer 17.28 M ticks).
  Unverified on screen: does the idle clock now advance? (headless --press did not drive the date screen reliably; test interactively.)
- Sound: audio server = task 0x23 (AUDIO_TASK, name-table index + 4). It gets ISI-like requests from the UI (task 0x18) around guest t=17-20 s but NONE
  when keys are pressed later (no key tones requested). Its only peripheral traffic is I2C (bus 0x20030900; codec/amp config, ~10 transactions at t=1 s);
  there is no PCM port visible, so real audio goes MCU -> DSP (not emulated) -> codec. Debug: TAURUS_AUDMMIO=1 (audio task MMIO accesses),
  TAURUS_I2CLOG=1, TAURUS_OSMSG=1 (grep to=23), TAURUS_TIMERSTART=1 (OS timer starts), TAURUS_PEARLLOG=1.
- Next for sound: decode the UI -> audio-server request set (tone/ringtone/file play) and synthesize on the host, or emulate enough of the DSP audio mailbox.

## Session 11 (2026-12-25): JIT
- x86-64 JIT, on by default (`docs/jit.md`). 1 G instructions: 35 s -> 4.4 s; the window now keeps real time through boot and the first-start UI.
  Same registers, cycles, display and RAM as the interpreter after 3 G instructions with scripted keys.
- Interpreter-side cost found on the way: getenv() per LCD pixel and per timer/interrupt access (use `TAURUS_ENV` from `common/env.h`),
  a page-table walk per byte in read_guest, C: drive sector copies through 512 read_guest32 calls. Fixed.
- `tools/cpu_diff.py` did not start on Python 3.14 (tools/dis.py shadowed the stdlib module). Fixed.
- Next: user testing on the real UI (what works, what does not).

## Session 12 (2026-12-25): fixes from the first user test of the JIT build
Hardware model bugs (each one showed as hangs, stutters or odd UI states):
- Interrupt controller +0x88/+0x8C/+0x90 is a nesting global mask. It was treated as plain registers, so no kernel critical section was
  ever protected: an IRQ between "current task = X" and the stack switch saved X's context on another task's stack.
- Kernel clock counter 0x20039490 is 32 bits wide, not 4 (`now*8/73125`; fine part at 0x2003948C). With 4 bits the kernel and Java
  clocks jumped 131,072 s per wrap (Mobile IM restarted for ever, time-outs fired at once).
- Display tearing-effect line: GPIO pin 0x19 (group 0 bit 25), IRQ 0xD0, 60 Hz while the pin is enabled. The display driver waits for it
  before large updates; without it lists stayed unpainted for up to 20 s.
- Pearl reg 34: bit 15 = USB ID pin (1 = open), bit 2 = VBUS valid. With ID low the USB server (task 0x3E) broadcast "Connected device uses
  too much power" every 0.5 s and the UI rebuilt that note each time (the slow Apps list).
- Pearl RTC: regs 3/4 count, reg 5 with bit 15 set sets the clock, minute/alarm interrupts. At boot the firmware (0xF01E7472) asks for the
  date again unless regs 5 (alarm) and 6 (calibration) still hold the values it saved.
HLE:
- 0xF37FF0F8 (`wireless.messaging.sms.smsc`): empty answer instead of waiting for the SIM; the wait blocked every new MIDlet.
- Media server "open player" reply to Java is turned into a failure (no DSP), so games run silently instead of waiting for ever.
  `TAURUS_JSOUND=1` switches this off for work on sound.
New: full C: image by default (`TAURUS_LITEC=1` = lite), saved state (`src/machine/state.cpp`), window dims on display off, `--shot`, `--until`,
`TAURUS_JTHROW` (Java exceptions with backtrace), `TAURUS_JSLEEP`, `TAURUS_PROBEMAX`.
Checked: ctest 6/6; JIT = interpreter after 1.5 G instructions (registers, cycles, picture); clock on screen; second start without date screen.
Open at the end of session 12 (sound, Block'd: see session 13):
- Sound: the media server (0x39) sends request 0x80 to the audio server (0x23), which looks up buffers in the DSP's shared-memory table
  (0xF05E0508, base pointer at 0xD9C3E47C) and waits for the DSP. Needs DSP emulation or a host synthesizer at that level.
- Radio: "Radio off" right after start; the FM tuner on I2C (reads are not modelled) is the likely reason, not traced.
- No "start without SIM?" question; Block'd: OutOfMemoryError after Play (not examined).

## Session 13 (2026-12-25): sound
- The firmware decodes (MIDI, samples) and mixes everything on the MCU. The DSP only plays PCM from a ring buffer in shared memory, so a small
  stand-in for it is enough: `src/boot/hle_dsp.cpp`, protocol in docs/kernel.md. It replaces the "open player fails" patch
  (`TAURUS_JSOUND` is gone).
- Block'd's OutOfMemoryError after Play came from that patch. The game now starts, with music.
- Injected ISI messages (`src/boot/hle_inject.cpp`) used to be delivered only when a task asked for a message, up to 0.3 s late. They now go
  out at their due time in whatever task is running, or at 0xF05EF4AA in the idle task (IRQs are on there for a few instructions only; the
  unused GPIO interrupt 0xC4 gets it out of its wait). Lessons: two deliveries can overtake each other (use `then`); the "played" answer (35)
  has to arrive before a stream's close is confirmed, or the next stream stalls and the firmware resets the phone after 2 s
  ("EAP not responding").
- 0xF044FC9A now reports 3 (no SIM) instead of 1 (SIM ready): the home screen says "No SIM card inserted".
- End key = power key, on Pearl: interrupt 0 plus the level in register 22 bit 0. End goes to the home screen, asks "Close application?" in a
  game, and a long press switches the phone off. The old matrix position (7) was a wrong guess; position 27 is the music key.
- JIT: run-time generated code is compiled again (docs/jit.md). Bounce Tales with music, 99 s of phone time: 88 s -> 17 s on the i5-3317U.
  BXJ (the Java VM's bytecode dispatch) and logical operations with a rotated constant are native now, and a change to generated code only
  forgets the jumps into its own page. Speed while playing: Block'd 1.5-1.7x real time, City Bloxx 0.96-1.46x (its title screen 0.65x).
  Beware: `TAURUS_JTHROW=1` hooks the Java VM's hottest page and makes games about 4x slower; do not measure speed with it.
- New: `--wav FILE`, `TAURUS_DSPLOG=1` (DSP messages), `TAURUS_OSMSG=N` (N bytes per message).
Checked: ctest 6/6; JIT = interpreter after 1.5 G instructions; cpu_diff 10,000 ARM + 5,000 Thumb cases without a difference; 260 s of Block'd
without a crash; Block'd, Bounce Tales and City Bloxx play music without gaps (City Bloxx: two, 0.1 s in all, while it loads).
Open:
- City Bloxx is slower than real time on its title screen, so its music stutters there on the i5-3317U.
- Key tones: message `.. e1 20 13 ..` makes the DSP generate a tone itself; the parameters are not decoded, nothing is played.
- No "start without SIM?" question at power-on. TAURUS_SECSTATE 1..8 (with SIMREADY 1 or 3) all stop at a white screen.
- Radio: "Radio off" right after start; the FM tuner on I2C (reads are not modelled) is the likely reason, not traced.

## Session 14: where the time goes, and Johnny

Question: are the games slow because Java runs on an emulated ARM? Shares of guest instructions while playing: Java interpreter 7-25%, drawing
loops and memory copies 29-79%, the rest other firmware code.

Done (screens and instruction counts identical to before in Block'd, Bounce Tales and City Bloxx; JIT = interpreter after 1.5 G instructions):
- Screen: DMA frames go to the panel a page at a time (was one device write per pixel, a third of the host time in the City Bloxx menu).
- JIT: the Java dispatch stub is no longer translated again ~450,000 times per 100 s (self-checking blocks, docs/jit.md).
- JIT: three copy/fill loops run natively.

Speed, headless, same key presses, i5-3317U (1x = real time):

| | before | after |
|---|---|---|
| City Bloxx menu | 0.70x | 1.23x |
| City Bloxx tutorial/game | 1.2x | 1.9x |
| Block'd | 1.75x | 3.0x |
| Bounce Tales | 1.2x | 1.7x |

Comparing runs: `TAURUS_NORTC=1` and a kept state whose rtc.txt has a host time in the future (else the clock differs between runs).

Johnny (`../Johnny`, our J2ME emulator) as the Java engine:
- Its interpreter cannot replace the VM's inside the phone: objects, stack slots, class data, heap and threads are laid out differently, and the
  firmware's garbage collector and native methods work on the VM's own structures.
- Handing a whole game over (phone starts a suite -> run its JAR in Johnny in our window -> back to the phone) is possible. Tried with the
  phone's own JARs for 14 s each: Bounce Tales, Block'd, Diamond Rush and Guitar Rock Tour 2 start and draw; City Bloxx and Snake 3D need
  the 3D API (javax.microedition.m3g), which Johnny does not have; Rally Stars stops with an exception in GameCanvas/Image.createImage.

## Session 15: files onto the phone without USB

The C: drive is our own FAT16 image, so files are written straight into it before the phone starts (`src/machine/fat16.*`, `tests/test_fat16.cpp`):
- `--put FILE` (repeatable), or drop files on the window: they wait in `state/inbox` and are added at the next start; Cmd+R / Ctrl+R restarts.
- Folder by extension (`phone_folder`): jar/jad -> C:/predefjava/predefgames, midi -> ringing tones, mp3/aac/... -> music, pictures ->
  wallpapers, nth -> themes, video -> video clips, anything else -> received files. An existing name is never overwritten.
- Checked with fsck_msdos: no new complaints (FAT[1] is already "incorrect" in the image we start from).
- Java suites need no installation: Orcs & Elves II (JAR only) shows up in Games with its icon, starts and can be played.
- Media player plays a 3:17 General MIDI file and the AAC ringing tones through the firmware's own synthesizer and decoder.
- Not checked: whether AMR effects (Orcs & Elves II has only effects, no music) are heard; none were in a 200 s recording.

AMR and the progress bar (same session):
- AMR was mute: it goes through the voice buffer (2) of the DSP, which the stand-in left silent. Now played (resampled to 48 kHz; mixed into the
  music if both run, that case is not tested). Compared with ffmpeg's decode of the same file: correlation over 0.99.
- The progress bar for AAC / AMR was full at once: the DSP's "milliseconds played" value was missing. See docs/kernel.md.
- Checked: AMR file and AAC in the Media player (bar, pause, resume, next track), Orcs & Elves II title tune and one effect (weapon change).
