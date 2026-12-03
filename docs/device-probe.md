# What the real X3-00 reports over USB

User's phone, 2026-12-03. All queries read-only. Tools in `tools/`.

## Identity

- RM-540, X3-00, product code <product code>, a retail unit.
- Firmware `V 03.60`, `21-10-09` (MCU SW, info version block sb 0x48 / 0x58).
- HW version `2000` (sb 0x49).
- Schematics: version 1.0, 16.10.2009, board version `2wqa_51a`.

## USB

| Mode | VID:PID | Interfaces |
|---|---|---|
| Media transfer | 0421:0243 | 1 × still image (MTP). `GetDeviceInfo` gives the firmware string |
| PC Suite | 0421:0241 | 16: PhoNet (2/0xFE ctrl + data if 3, alt 1, bulk 0x03/0x83), ACM modem → `/dev/cu.usbmodem*`, 3 × OBEX (2/11), WMC (2/8), vendor (255), 2/0xFD |

Full speed (12 Mb/s) even though the schematic page names "HS USB".

## Info server (PhoNet resource 0x1B), `INFO_VERSION_READ_REQ` (0x07) selector bits

| Selector (byte.bit) | Sub-block | Value | Guess |
|---|---|---|---|
| 0.0 | 0x58 | `4.0` + MCU string + `I` | MCU SW, long form |
| 0.1 | 0x5b | `1673-46034` | unknown part/variant code |
| 1.0 | 0x48 | `V 03.60 21-10-09 RM-540` | MCU SW |
| 1.1 | 0x49 | `2000` | HW version |
| 1.2 | 0x4a | `01 00 00 00` | unknown |
| 1.5 | 0x64 | `0831` (type 0x20) | maybe DSP SW version |
| 1.6 | 0x64 | `ICPR91_09w39_RC` (type 0x40) | baseband platform build |
| 1.7 | 0x57 | `SEIKO` | probably display module maker |
| 4.2 | 0x72 | `Content: i_<code> <variant> 21-10-09 RM-540` | content pack |
| 4.3 | 0x73 | `41` | unknown |
| 5.4 | 0x6c | `40` | unknown |
| 5.5 | 0x6d | `00` | unknown |

## Services (PhoNet name service 0xDB)

64 entries. 60 on device 0x00 (main CPU), 2 on device 0x7C (resources 0xEB, 0xFD),
2 on device 0x80 (resource 0xD9 ext 0x0601, 0x0901). The cellular stack lives on device
0x00, which points to a single-chip design (UI and GSM on one ARM).

## Chips, from the schematics (`docs/RM-540_schematics_v1.0_2wqa_51a.pdf`, local only)

Pages: 1 front, 2 RAPS/Memory/HS USB/Sensors/UI, 3 GAZOO/Audio/MMC/SIM/Battery, 4 keyboard + backlight,
5 BT/FM, 6 RF, 7 component finder.

- **D2800: `RAPS2_V4.1/4.11`**, the main processor. "RAPS" = Radio Application Processor Stack; RAP3GS2v4 family
  (Nokia C2-01 lists "RAP3GS2v4"). ARM core not confirmed; the earlier RAP3Gv2 used an ARM926.
  "Memory" shares its page with no separate memory chip found in the text, so memory is probably stacked on it
  (package-on-package).
- **N2200: `PEARL_V4.0E`**, the mixed-signal companion ASIC (Nokia: "GAZOO/PEARL", two pin-compatible alternatives).
  Expected: power, audio codec, SIM, MMC, charging. CPU-side signals seen: `EMInt`, `PURX`, CBUS.
- Separate chips: BT + FM radio (page 5), RF transceiver N7501 + front end N7502 (page 6), USB transceiver N2002.
- LCD signals: `LCDCSX2`, `LCDRstx`, `LCDTE1`; the panel is probably SEIKO (info sb 0x57).
