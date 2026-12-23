"""Will U-Boot of the JingPad A1 start this boot image?

Usage: check.py IMAGE recovery|boot [--overlay DTBO]

It knows what U-Boot does from the program itself (docs/boot-chain.md): the fixed
addresses, the overlay that it applies, and that it checks none of it. An image that is
wrong here hangs before the time bomb runs, and only a long press on Power helps.

--overlay: the partition "dtbo" of a tablet, or a compiled overlay. Then the overlay is
applied too (with fdtoverlay). Without it only the labels are checked.
"""

import argparse
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

SIZE = {"recovery": 41943040, "boot": 36700160}
# The public half of the key that signed the images which have started.
KEY = {"recovery": "a64a8c0581f03bd7df5c20497d80c7e22d6f2ead"}
KERNEL, TREE, RAMDISK, RAMDISK_END = 0x80080000, 0x85400000, 0x85500000, 0x87400000
# Every label that the stock overlay asks for, and the only two that name real hardware.
LABELS = ("ap_gpio", "pmic_eic", "eic_async", "i2c3", "spi0", "spi1", "spi3", "ddr_dfs")
REAL = ("ap_gpio", "pmic_eic")
SINK = "/jingpad-dtbo-sink"
# U-Boot adds 948 bytes of its own words. arm64 keeps 2048 bytes in all.
UBOOT_WORDS = 1000


class Bad(Exception):
    pass


def need(ok, text):
    if not ok:
        raise Bad(text)


def fdt(*command):
    result = subprocess.run(command, capture_output=True, text=True, check=False)
    return result.stdout.strip() if result.returncode == 0 else None


def parts(data):
    """The header (version 2) as U-Boot reads it, and the three pieces."""
    need(data[:8] == b"ANDROID!", "not an Android boot image")
    fields = struct.unpack_from("<10I", data, 8)
    kernel, _, ramdisk, _, second, _, _, page, version, release = fields
    need(version == 2, f"header version {version}, not 2")
    need(page == 2048, f"page size {page}, not 2048")
    need(second == 0, "a second bootloader")
    overlay, _, header, tree, _ = struct.unpack_from("<IQIIQ", data, 1632)
    need(header == 1660, f"header of {header} bytes, not 1660")
    need(overlay == 0, "an overlay in the image. U-Boot must take the one of the partition dtbo")
    need(release == (10 << 14) << 11 | (2021 - 2000) << 4 | 6, "another Android version than the stock image")
    at, out = page, []
    for size in (kernel, ramdisk, 0, 0, tree):
        out.append(data[at : at + size])
        at += (size + page - 1) // page * page
    return out[0], out[1], out[4]


def check_places(kernel, ramdisk):
    need(kernel[56:60] == b"ARM\x64", "no arm64 kernel, or a compressed one. U-Boot does not unpack it")
    offset, size, flags = struct.unpack_from("<QQQ", kernel, 8)
    need(offset == 0, f"the kernel wants to lie at an offset of {offset:#x}")
    need(flags & 1 == 0 and flags >> 1 & 3 == 1, "not a little-endian kernel with pages of 4 KiB")
    need(KERNEL + size <= TREE, f"the kernel needs memory up to {KERNEL + size:#x}, over the device tree")
    need(RAMDISK + len(ramdisk) <= RAMDISK_END, "the ramdisk reaches the memory of the audio DSP")
    print(f"kernel {KERNEL:#x} to {KERNEL + size:#x}, the device tree starts at {TREE:#x}")
    print(f"ramdisk {RAMDISK:#x} to {RAMDISK + len(ramdisk):#x}, the audio memory starts at {RAMDISK_END:#x}")


def check_tree(path):
    get = lambda *a: fdt("fdtget", *a)  # noqa: E731
    for label in LABELS:
        target = get("-t", "s", path, "/__symbols__", label)
        need(target, f"the label {label} is missing, so U-Boot's overlay destroys the tree")
        need(get("-t", "x", path, target, "phandle"), f"{target} has no phandle for the overlay")
        need(label in REAL or target.startswith(SINK + "/"), f"the overlay would change {target}")
    need("compatible" not in (get("-p", path, SINK) or "compatible").split(), f"{SINK} must not be a device")
    words = (get("-t", "s", path, "/chosen", "bootargs") or "").split()
    need("rdinit=/init" in words, "rdinit=/init is not on the command line")
    bombs = [w for w in words if w.startswith("jp.bomb=")]
    need(len(bombs) == 1 and 60 <= int(bombs[0][8:]) <= 600, "no time bomb (jp.bomb=60 to 600) on the command line")
    caps = [w for w in words if w.startswith("panel_jingpad_lattice.max_level=")]
    need(len(caps) == 1, "no limit for the brightness on the command line")
    length = len(" ".join(words))
    need(length + UBOOT_WORDS < 2048, f"the command line has {length} bytes. U-Boot adds its own, and Linux cuts at 2048")
    memory = (get("-l", path, "/reserved-memory") or "").split()
    need(not [m for m in memory if m.endswith("@85500000")], "reserved memory at the place of the ramdisk")
    writeback = "/reserved-memory/writeback@ff3c0000"
    need("no-map" in (get("-p", path, writeback) or "").split(), "U-Boot's picture is not in reserved memory")
    print(f"command line: {length} bytes, {bombs[0]}, {caps[0]}")


def check_overlay(path, overlay):
    """What U-Boot does with the partition dtbo: apply its one overlay."""
    data = Path(overlay).read_bytes()
    if data[:4] == b"\xd7\xb7\xab\x1e":
        _, _, _, count, at = struct.unpack_from(">5I", data, 4)[0:5]
        need(count == 1, f"{count} overlays, not 1")
        size, start = struct.unpack_from(">2I", data, at)
        data = data[start : start + size]
    with tempfile.TemporaryDirectory() as tmp:
        single, merged = Path(tmp, "overlay.dtb"), Path(tmp, "merged.dtb")
        single.write_bytes(data)
        need(fdt("fdtoverlay", "-i", str(path), "-o", str(merged), str(single)) is not None, "the overlay does not fit")
        for key in ("key-power", "key-volumeup", "key-volumedown"):
            lines = [fdt("fdtget", "-t", "x", str(p), f"/gpio-keys/{key}", "gpios") for p in (path, merged)]
            need(lines[0] and lines[0] == lines[1], f"the overlay changes {key}: {lines}")
        for node in (fdt("fdtget", "-l", str(merged), SINK) or "").split():
            properties = fdt("fdtget", "-p", str(merged), f"{SINK}/{node}") or ""
            need("compatible" not in properties.split(), f"{SINK}/{node} becomes a device")
    print("the overlay fits, and the buttons stay as they are")


def check_signature(image, partition):
    text = fdt("avbtool", "info_image", "--image", str(image))
    need(text is not None, "no AVB footer")
    lines = dict(line.strip().split(":", 1) for line in text.splitlines() if ":" in line)
    value = {name.strip(): content.strip() for name, content in lines.items()}
    need(value.get("Partition Name") == partition, f"signed for {value.get('Partition Name')}, not for {partition}")
    need(value.get("Algorithm") == "SHA256_RSA4096", "another signature than the stock image")
    if partition in KEY:
        need(value.get("Public key (sha1)") == KEY[partition], "signed with another key than the stock image")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("image")
    parser.add_argument("partition", choices=SIZE)
    parser.add_argument("--overlay")
    a = parser.parse_args()
    data, size = Path(a.image).read_bytes(), SIZE[a.partition]
    try:
        need(len(data) == size, f"{len(data)} bytes, but the partition {a.partition} has {size}")
        kernel, ramdisk, tree = parts(data)
        check_places(kernel, ramdisk)
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp, "tree.dtb")
            path.write_bytes(tree)
            check_tree(str(path))
            if a.overlay:
                check_overlay(path, a.overlay)
        check_signature(a.image, a.partition)
    except Bad as problem:
        sys.exit(f"THIS IMAGE MUST NOT GO ON THE TABLET: {problem}")
    print(f"GOOD for {a.partition}")


if __name__ == "__main__":
    main()
