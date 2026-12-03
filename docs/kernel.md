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
