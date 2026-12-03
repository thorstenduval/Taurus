#!/usr/bin/env python3
"""Talk to a Nokia phone's PhoNet (ISI) service channel over USB.

The phone must be in "PC Suite" / "Nokia mode" (USB 0421:0241 for the X3-00).
Only read-only requests are built in. Nothing here writes, flashes or resets.

    tools/phonet.py names          list the services (resources) the phone registers
    tools/phonet.py info           product name, manufacturer, version blocks
    tools/phonet.py raw RES HEX    send one raw ISI message to resource RES (hex payload)
"""
import struct
import sys

import usb.backend.libusb1
import usb.core
import usb.util

VID, PID = 0x0421, 0x0241
IF_CTRL, IF_DATA = 2, 3          # CDC PhoNet: control (2/0xFE) and data interface
EP_OUT, EP_IN = 0x03, 0x83       # bulk endpoints of the data interface, alt setting 1
PN_MEDIA_USB = 0x1B
DEV_PHONE, DEV_PC = 0x00, 0x10
PC_OBJ = 0x24

LIBUSB_PATHS = ["/opt/local/lib/libusb-1.0.dylib", "/opt/homebrew/lib/libusb-1.0.dylib",
                "/usr/local/lib/libusb-1.0.dylib"]


def _backend():
    import os
    for p in LIBUSB_PATHS:
        if os.path.exists(p):
            return usb.backend.libusb1.get_backend(find_library=lambda _: p)
    return None


class PhoNet:
    def __init__(self):
        self.dev = usb.core.find(idVendor=VID, idProduct=PID, backend=_backend())
        if self.dev is None:
            sys.exit("phone not found: connect it and pick PC Suite / Nokia mode")
        for n in (IF_CTRL, IF_DATA):
            try:
                if self.dev.is_kernel_driver_active(n):
                    self.dev.detach_kernel_driver(n)
            except (usb.core.USBError, NotImplementedError):
                pass
        usb.util.claim_interface(self.dev, IF_CTRL)
        usb.util.claim_interface(self.dev, IF_DATA)
        self.dev.set_interface_altsetting(interface=IF_DATA, alternate_setting=1)
        self.utid = 0

    def close(self):
        usb.util.release_interface(self.dev, IF_DATA)
        usb.util.release_interface(self.dev, IF_CTRL)

    def request(self, resource, payload, timeout=1500):
        """Send one ISI message; return every frame received until the line goes quiet.

        payload starts at the message id; the transaction id is added here.
        Each returned frame is (resource, sender_dev, body) with body starting at the transaction id.
        """
        self.utid = (self.utid + 1) & 0xFF
        body = bytes([self.utid]) + bytes(payload)
        hdr = struct.pack(">BBBBHBB", PN_MEDIA_USB, DEV_PHONE, DEV_PC, resource,
                          len(body) + 2, 0x00, PC_OBJ)
        self.dev.write(EP_OUT, hdr + body, timeout=2000)
        frames = []
        while True:
            try:
                f = bytes(self.dev.read(EP_IN, 4096, timeout=timeout))
            except usb.core.USBTimeoutError:
                break
            frames.append((f[3], f[2], f[8:]))
        return frames


def printable(b):
    return "".join(chr(c) if 32 <= c < 127 else "." for c in b)


def cmd_names(pn):
    """Name service (0xDB) PNS_NAME_QUERY_REQ with an all-zero name and mask: list everything."""
    entries = []
    for res, _, body in pn.request(0xDB, [0x01, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0]):
        if res != 0xDB or len(body) < 8 or body[1] != 0x02:
            continue
        count = body[5]
        for i in range(count):
            e = body[8 + i * 8: 16 + i * 8]
            if len(e) == 8:
                entries.append((struct.unpack(">I", e[:4])[0], e[4], e[5], e[6]))
    by_dev = {}
    for name, dev, obj, flags in entries:
        by_dev.setdefault(dev, []).append((name, obj, flags))
    print(f"{len(entries)} entries")
    for dev in sorted(by_dev):
        print(f"device 0x{dev:02x}:")
        for name, obj, flags in sorted(by_dev[dev]):
            ext = f" (ext 0x{name >> 8:04x})" if name >> 8 else ""
            print(f"  resource 0x{name & 0xFF:02x}{ext}  obj 0x{obj:02x}  flags 0x{flags:02x}")


def cmd_info(pn):
    """Info server (0x1B): product info and version blocks."""
    for sb, label in [(0x01, "product name"), (0x07, "manufacturer")]:
        for _, _, body in pn.request(0x1B, [0x15, sb]):
            print(f"{label:14s} {printable(body[6:]).strip('.')}")
    for tgt in [1 << i for i in range(8)]:
        for _, _, body in pn.request(0x1B, [0x07, 0x00, tgt, 0, 0, 0, 0]):
            if len(body) > 4:
                print(f"version 0x{tgt:02x}   sb 0x{body[4]:02x}  {printable(body[7:]).strip('.')!r}  ({body.hex()})")
            else:
                print(f"version 0x{tgt:02x}   (none: {body.hex()})")


def cmd_raw(pn, resource, payload_hex):
    for res, sdev, body in pn.request(int(resource, 16), bytes.fromhex(payload_hex)):
        print(f"res 0x{res:02x} from dev 0x{sdev:02x}: {body.hex()}  {printable(body)}")


def main():
    if len(sys.argv) < 2 or sys.argv[1] not in ("names", "info", "raw"):
        sys.exit(__doc__)
    pn = PhoNet()
    try:
        if sys.argv[1] == "names":
            cmd_names(pn)
        elif sys.argv[1] == "info":
            cmd_info(pn)
        else:
            cmd_raw(pn, sys.argv[2], sys.argv[3])
    finally:
        pn.close()


if __name__ == "__main__":
    main()
