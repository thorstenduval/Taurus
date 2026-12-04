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
| +0x88 | W | write 1 before touching the controller (lock / disable?) |
| +0x8C | W | write 1 afterwards (unlock / enable?) |
| +0x90 | R/W | IRQ entry returns at once if non-zero; written 0 by 0xF0310CA0 and from the IRQ path (0xF07056C4/08) |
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
