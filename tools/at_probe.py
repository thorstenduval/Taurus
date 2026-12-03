#!/usr/bin/env python3
"""Send read-only identification AT commands to the phone's USB modem port (PC Suite mode).

    tools/at_probe.py [port] [AT commands...]
Port defaults to the first /dev/cu.usbmodem*. Skips ATI1 by default (it prints the IMEI).
"""
import glob
import sys
import time

import serial

DEFAULT = ["ATI", "AT+CGMI", "AT+CGMM", "AT+CGMR", "ATI3", "ATI4", "AT+GCAP"]


def main():
    args = sys.argv[1:]
    port = args.pop(0) if args and args[0].startswith("/dev/") else None
    if port is None:
        ports = sorted(glob.glob("/dev/cu.usbmodem*"))
        if not ports:
            sys.exit("no /dev/cu.usbmodem* port: connect the phone in PC Suite mode")
        port = ports[0]
    cmds = args or DEFAULT
    s = serial.Serial(port, 115200, timeout=1)
    s.write(b"ATE0\r")
    time.sleep(0.4)
    s.reset_input_buffer()
    for cmd in cmds:
        s.write((cmd + "\r").encode())
        time.sleep(0.6)
        print(f"== {cmd}\n{s.read(8192).decode(errors='replace').strip()}\n")
    s.close()


if __name__ == "__main__":
    main()
