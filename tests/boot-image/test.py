"""pkgs/boot-image/check.py must refuse every image that U-Boot would start wrongly.

Usage: test.py CHECK GOOD.img OVERLAY.dtb
"""

import struct
import subprocess
import sys
import tempfile
from pathlib import Path

CHECK, GOOD, OVERLAY = sys.argv[1:4]
SIZE = 41943040
work = Path(tempfile.mkdtemp())
failures = []


def run(*command, **more):
    return subprocess.run([str(c) for c in command], capture_output=True, text=True, check=False, **more)


def check(image, partition="recovery"):
    result = run("python3", CHECK, image, partition, "--overlay", OVERLAY)
    return result.returncode, result.stdout + result.stderr


def pieces():
    out = work / "parts"
    assert run("unpack_bootimg", "--boot_img", GOOD, "--out", out).returncode == 0
    return out / "kernel", out / "ramdisk", out / "dtb"


def pack(name, kernel, ramdisk, tree, version=2, page=2048, more=()):
    """An image without a footer, as big as the partition. The footer is the last check."""
    image = work / f"{name}.img"
    result = run(
        "mkbootimg", "--header_version", version, "--pagesize", page, "--base", 0, "--kernel_offset", 0x8000,
        "--ramdisk_offset", 0x5400000, "--second_offset", 0xF00000, "--tags_offset", 0x100, "--dtb_offset", 0x1F00000,
        "--os_version", "10.0.0", "--os_patch_level", "2021-06", "--kernel", kernel, "--ramdisk", ramdisk,
        "--dtb", tree, "-o", image, *more,
    )  # fmt: skip
    assert result.returncode == 0, result.stderr
    with open(image, "r+b") as f:
        f.truncate(SIZE)
    return image


def refuse(what, image, reason, partition="recovery"):
    code, text = check(image, partition)
    ok = code == 1 and reason in text
    print(("ok   " if ok else "FAIL ") + what)
    if not ok:
        failures.append(f"{what}: code {code}, wanted {reason!r}:\n{text}")


def tree_with(name, *commands):
    copy = work / f"{name}.dtb"
    copy.write_bytes(tree.read_bytes())
    for command in commands:
        result = run(command[0], *[copy if c == "TREE" else c for c in command[1:]])
        assert result.returncode == 0, (command, result.stderr)
    return copy


code, text = check(GOOD)
assert code == 0, text
print(text)
kernel, ramdisk, tree = pieces()
words = run("fdtget", "-t", "s", tree, "/chosen", "bootargs").stdout.strip()


def bootargs(name, changed):
    return tree_with(name, ("fdtput", "-t", "s", "TREE", "/chosen", "bootargs", changed))


# Repacked and good: only the footer is missing. So the changes below are what they test.
refuse("no footer", pack("same", kernel, ramdisk, tree), "no AVB footer")
refuse("for the other partition", GOOD, "bytes, but the partition", "boot")
short = work / "short.img"
short.write_bytes(Path(GOOD).read_bytes()[:-1])
refuse("cut", short, "bytes, but the partition")
nothing = work / "nothing.img"
nothing.write_bytes(bytes(SIZE))
refuse("empty", nothing, "not an Android boot image")
refuse("header version 1", pack("v1", kernel, ramdisk, tree, version=1), "header version 1")
refuse("page size 4096", pack("page", kernel, ramdisk, tree, page=4096), "page size 4096")
own_overlay = pack("dtbo", kernel, ramdisk, tree, more=("--recovery_dtbo", OVERLAY))
refuse("its own overlay", own_overlay, "an overlay in the image")

zipped = work / "zipped"
zipped.write_bytes(b"\x1f\x8b" + kernel.read_bytes()[2:56] + b"zip!" + bytes(64))
refuse("a compressed kernel", pack("zipped", zipped, ramdisk, tree), "no arm64 kernel")
big = work / "big"
data = bytearray(kernel.read_bytes())
struct.pack_into("<Q", data, 16, 0x5400000)
big.write_bytes(data)
refuse("a kernel that reaches the device tree", pack("big", big, ramdisk, tree), "over the device tree")
struct.pack_into("<QQ", data, 8, 0x80000, 0x1000000)
big.write_bytes(data)
refuse("a kernel with an offset", pack("offset", big, ramdisk, tree), "at an offset of")

for label in ("ap_gpio", "i2c3", "ddr_dfs"):
    changed = tree_with(f"no-{label}", ("fdtput", "-d", "TREE", "/__symbols__", label))
    refuse(f"no label {label}", pack(f"no-{label}", kernel, ramdisk, changed), f"the label {label} is missing")
changed = tree_with("no-symbols", ("fdtput", "-r", "TREE", "/__symbols__"))
refuse("no labels", pack("no-symbols", kernel, ramdisk, changed), "is missing, so U-Boot's overlay destroys")
changed = tree_with("real-bus", ("fdtput", "-t", "s", "TREE", "/__symbols__", "i2c3", "/soc/aon/gpio@32070000"))
refuse("a label on real hardware", pack("real-bus", kernel, ramdisk, changed), "the overlay would change")
changed = tree_with("sink", ("fdtput", "-t", "s", "TREE", "/jingpad-dtbo-sink", "compatible", "simple-bus"))
refuse("the sink is a device", pack("sink", kernel, ramdisk, changed), "must not be a device")
changed = tree_with("keys", ("fdtput", "-t", "x", "TREE", "/gpio-keys/key-power", "gpios", "1", "2", "3"))
refuse("the overlay changes a button", pack("keys", kernel, ramdisk, changed), "the overlay changes key-power")
changed = tree_with("sysdump", ("fdtput", "-c", "TREE", "/reserved-memory/sysdump@85500000"))
refuse("memory taken under the ramdisk", pack("sysdump", kernel, ramdisk, changed), "at the place of the ramdisk")
changed = tree_with("logo", ("fdtput", "-d", "TREE", "/reserved-memory/writeback@ff3c0000", "no-map"))
refuse("U-Boot's picture not reserved", pack("logo", kernel, ramdisk, changed), "is not in reserved memory")

for what, changed, reason in (
    ("no init", words.replace("rdinit=/init", ""), "rdinit=/init is not"),
    ("no time bomb", words.replace("jp.bomb=120", ""), "no time bomb"),
    ("a time bomb of one hour", words.replace("jp.bomb=120", "jp.bomb=3600"), "no time bomb"),
    ("two time bombs", words + " jp.bomb=120", "no time bomb"),
    ("no limit for the panel", words.replace("panel_jingpad_lattice.max_level=0", ""), "no limit for the brightness"),
    ("a long command line", words + " x" * 500, "Linux cuts at 2048"),
):
    refuse(what, pack("words", kernel, ramdisk, bootargs("words", changed)), reason)

for failure in failures:
    print(failure)
sys.exit(bool(failures))
