# Taurus

A full-system emulator for the Nokia X3-00 (RM-540, Series 40 6th edition, BB5), meant to run the
phone's original flash. Early research stage: nothing is emulated yet.

## Layout

- `tools/`: read-only probes for the real phone over USB (`phonet.py`, `at_probe.py`, `mtp_info.py`)
- `docs/`: findings (`device-probe.md`) and reference material
- `firmware/`, `scratch/`: not tracked by git

## Setup

```sh
python3 -m venv .venv && .venv/bin/pip install -r tools/requirements.txt   # needs libusb (MacPorts/Homebrew)
.venv/bin/python tools/phonet.py info     # phone in PC Suite mode
```
