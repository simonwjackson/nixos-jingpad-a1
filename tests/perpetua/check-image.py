#!/usr/bin/env python3
"""Compare a finished boot image with the tablet's stock one and with U-Boot.

Usage: check-image.py STOCK.img NEW.img KERNEL_IMAGE RAMDISK [PROVEN.img]

PROVEN is an image that U-Boot has started on a tablet. U-Boot copies the kernel and
the ramdisk as they are to fixed addresses, so this also checks that nothing there
overlaps. Prints one line per field and fails at the first one that is wrong.
"""

import struct
import subprocess
import sys

PAGE = 2048
KERNEL, TREE, RAMDISK = 0x80080000, 0x85400000, 0x85500000
# The first reservation after the ramdisk (audio@87400000).
RESERVED = 0x87400000
FIELDS = {
    "magic": (0, "8s"),
    "kernel address": (12, "<I"),
    "ramdisk address": (20, "<I"),
    "second size": (24, "<I"),
    "second address": (28, "<I"),
    "tags address": (32, "<I"),
    "page size": (36, "<I"),
    "header version": (40, "<I"),
    "os version": (44, "<I"),
    "name": (48, "16s"),
    "recovery dtbo size": (1632, "<I"),
    "header size": (1644, "<I"),
    "tree address": (1652, "<Q"),
}


def fail(text):
    sys.exit(f"FAIL {text}")


class Image:
    def __init__(self, path):
        self.data = data = open(path, "rb").read()
        self.fields = {k: struct.unpack_from(f, data, at)[0] for k, (at, f) in FIELDS.items()}
        sizes = [struct.unpack_from("<I", data, at)[0] for at in (8, 16, 1648)]
        at, self.parts = PAGE, []
        for size in sizes:
            self.parts.append(data[at : at + size])
            at += (size + PAGE - 1) // PAGE * PAGE
        self.end = at
        self.avb = {}
        info = subprocess.run(["avbtool", "info_image", "--image", path], capture_output=True, text=True).stdout
        for line in info.splitlines():
            name, _, value = line.partition(":")
            if name.strip() in ("Algorithm", "Partition Name", "Public key (sha1)", "Image size"):
                self.avb.setdefault(name.strip(), value.strip())


def main():
    stock, new = Image(sys.argv[1]), Image(sys.argv[2])
    kernel, ramdisk = (open(p, "rb").read() for p in sys.argv[3:5])
    proven = Image(sys.argv[5]) if len(sys.argv) > 5 else None
    for name, value in new.fields.items():
        other = proven.fields[name] if proven else None
        print(f"{name}: {value} | stock {stock.fields[name]}" + (f" | proven {other}" if proven else ""))
        if value != stock.fields[name]:
            fail(f"{name} is not the stock value")
    for name, value in new.avb.items():
        print(f"avb {name}: {value} | stock {stock.avb.get(name)}")
        if value != stock.avb.get(name):
            fail(f"avb {name} is not the stock value")
    if len(new.data) != len(stock.data):
        fail("the image is not as large as the partition")
    if new.parts[0] != kernel or new.parts[1] != ramdisk:
        fail("the kernel or the ramdisk in the image is another one")

    offset, size, flags = struct.unpack_from("<QQQ", kernel, 8)
    if kernel[56:60] != b"ARM\x64" or offset != 0 or flags & 1 or (flags >> 1) & 3 != 1:
        fail("not a little-endian Image with 4 KiB pages and no text offset")
    print(f"kernel {KERNEL:#x} to {KERNEL + size:#x}, tree at {TREE:#x}, {(TREE - KERNEL - size) >> 20} MiB free")
    if KERNEL + size > TREE:
        fail("the kernel reaches the device tree")
    print(f"ramdisk {RAMDISK:#x} to {RAMDISK + len(ramdisk):#x}, next reservation {RESERVED:#x}")
    if RAMDISK + len(ramdisk) > RESERVED:
        fail("the ramdisk reaches reserved memory")
    print(f"image {new.end} of {len(new.data)} bytes, {(len(new.data) - new.end) >> 10} KiB free")
    print("image: ok")


main()
