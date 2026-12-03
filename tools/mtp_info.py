import struct, sys
import usb.core, usb.util, usb.backend.libusb1

be = usb.backend.libusb1.get_backend(find_library=lambda x: "/opt/local/lib/libusb-1.0.dylib")
dev = usb.core.find(idVendor=0x0421, idProduct=0x0243, backend=be)
if dev is None:
    sys.exit("phone not found")

cfg = dev.get_active_configuration()
intf = cfg[(0, 0)]
ep_out = usb.util.find_descriptor(intf, custom_match=lambda e: usb.util.endpoint_direction(e.bEndpointAddress) == usb.util.ENDPOINT_OUT and usb.util.endpoint_type(e.bmAttributes) == usb.util.ENDPOINT_TYPE_BULK)
ep_in = usb.util.find_descriptor(intf, custom_match=lambda e: usb.util.endpoint_direction(e.bEndpointAddress) == usb.util.ENDPOINT_IN and usb.util.endpoint_type(e.bmAttributes) == usb.util.ENDPOINT_TYPE_BULK)
usb.util.claim_interface(dev, 0)

# PTP GetDeviceInfo (0x1001), transaction id 1, read-only
ep_out.write(struct.pack("<IHHI", 12, 1, 0x1001, 1))
data = bytes()
while True:
    chunk = bytes(ep_in.read(4096, timeout=3000))
    data += chunk
    length, ctype = struct.unpack_from("<IH", data)
    if len(data) >= length:
        break
resp = bytes(ep_in.read(512, timeout=3000))
usb.util.release_interface(dev, 0)

p = data[12:]
off = 0
def u16():
    global off; v = struct.unpack_from("<H", p, off)[0]; off += 2; return v
def u32():
    global off; v = struct.unpack_from("<I", p, off)[0]; off += 4; return v
def s():
    global off; n = p[off]; off += 1
    v = p[off:off + n * 2].decode("utf-16-le").rstrip("\x00"); off += n * 2; return v
def arr():
    n = u32(); return [u16() for _ in range(n)]

print("StandardVersion", u16())
print("VendorExtID", hex(u32()), "VendorExtVer", u16())
print("VendorExt", s())
print("FunctionalMode", u16())
print("Operations", [hex(x) for x in arr()])
print("Events", len(arr()))
print("DeviceProps", [hex(x) for x in arr()])
print("CaptureFormats", len(arr()))
print("ImageFormats", len(arr()))
print("Manufacturer", s())
print("Model", s())
print("DeviceVersion", s())
print("Response", hex(struct.unpack_from("<H", resp, 6)[0]))
