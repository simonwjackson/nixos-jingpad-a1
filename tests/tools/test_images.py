"""tools/jingpad/images.py and firmware.py, with images that Android's own tools made.

Usage: test_images.py DIRECTORY     (default.nix makes the directory)
  vendor.img   ext4 with etc/hello and firmware/link -> real
  super.img    lpmake: system and vendor, not sparse
  super.simg   the same, sparse
"""

import hashlib
import struct
import sys
import tempfile
from pathlib import Path

from jingpad import Stop, firmware, images

HERE = Path(sys.argv[1])
WORK = Path(tempfile.mkdtemp())
failures = []


def check(ok, what):
    print(("ok   " if ok else "FAIL ") + what)
    if not ok:
        failures.append(what)


def stops(what, reason, run):
    try:
        run()
    except Stop as problem:
        check(reason in str(problem), f"{what}: {problem}")
    else:
        check(False, f"{what}: nothing stopped it")


def pac(path, members, version="BP_R1.0.0", lie=0):
    """A Unisoc ROM file."""

    def wide(text, size):
        return text.encode("utf-16-le").ljust(size, b"\0")

    at, entries, bodies = 2124 + 2580 * len(members), b"", b""
    for name, data in members.items():
        entry = struct.pack("<I", 2580) + wide(name, 512) + wide(f"{name}.bin", 512) + wide("", 504)
        entry = entry.ljust(1540, b"\0") + struct.pack("<I8xI", len(data), at if data else 0)
        entries += entry.ljust(2580, b"\0")
        bodies += data
        at += len(data)
    head = wide(version, 44) + struct.pack("<II", 0, at + lie) + wide("test", 512) + wide("Q", 512)
    head += struct.pack("<II", len(members), 2124)
    path.write_bytes(head.ljust(2124, b"\0") + entries + bodies)
    return path


raw = images.image(images.Raw(HERE / "super.img"))
sparse = images.image(images.Raw(HERE / "super.simg"))
check(isinstance(raw, images.Raw) and isinstance(sparse, images.Sparse), "a sparse image is found by its first bytes")
check(raw.size == sparse.size, "both have the same size")
check(all(raw.read(at, 300000) == sparse.read(at, 300000) for at in range(0, raw.size, 299993)), "and the same bytes")
volumes = images.super_volumes(raw)
check(set(volumes) == {"system", "vendor"} and volumes == images.super_volumes(sparse), f"the volumes: {volumes}")
start, size = volumes["vendor"]
check(raw.read(start, 4096) == (HERE / "vendor.img").read_bytes()[:4096], "vendor starts where the table says")
files = images.Ext4(HERE / "super.img", start)
check(files.read("etc/hello") == b"hello\n", "a file in vendor, inside super")
stops("a file that is not there", "File not found", lambda: files.read("etc/none"))
stops("not a super", "no Android volume table", lambda: images.super_volumes(images.Raw(HERE / "vendor.img")))

rom = pac(WORK / "rom.pac", {"BOOT": b"boot" * 100, "Empty": b"", "Modem_WCN": b"wcn"})
members = images.pac_members(rom)
check(set(members) == {"BOOT", "Modem_WCN"}, "the members of a ROM file, without the empty one")
check(images.Raw(rom, *members["Modem_WCN"]).read(0, 99) == b"wcn", "a member has its own bytes and no more")
stops("half a ROM file", "is not complete", lambda: images.pac_members(pac(WORK / "half", {"A": b"x"}, lie=5)))
stops("another file", "is not a Unisoc ROM", lambda: images.pac_members(HERE / "vendor.img"))

# The whole way with stock images of our own. Only the hashes are other ones.
bridge = firmware.FPGA_START + bytes(range(256)) * 3182 + b"\0" * (firmware.FPGA_SIZE - 6 - 256 * 3182)
wcn, dsp = b"wcn firmware".ljust(1000, b"\1"), b"dsp" * 1000
stock = pac(
    WORK / "stock.pac",
    {
        "BOOT": b"kernel" * 1000 + bridge + b"more",
        "Modem_WCN": wcn,
        "MODEM_L_AGDSP": dsp,
        "Super": (HERE / "super.simg").read_bytes(),
    },
)
for name, data in (
    ("jingpad/crosslink-nx.bit", bridge),
    ("jingpad/sc2355/wcnmodem.bin", wcn.ljust(firmware.WCN_SIZE, b"\0")),
    ("roc1-agdsp.bin", dsp),
    ("rgx.fw.24.50.208.504", b"gpu\n"),
):
    firmware.FILES[name] = (hashlib.sha256(data).hexdigest(), firmware.FILES[name][1])
said = []
target = WORK / "firmware"
missing = firmware.take(stock, target, said.append)
settings = {n for n in firmware.FILES if "ini-" in n or n in ("jingpad/pskey.bin", "jingpad/rf.bin")}
check(set(missing) == settings, f"only the files from the unknown vendor files are missing: {missing}")
check(sum("not taken" in line for line in said) == 2, "each reason is said once")
check((target / "jingpad/crosslink-nx.bit").read_bytes() == bridge, "the program of the bridge")
check((target / "roc1-agdsp.bin").stat().st_mode & 0o777 == 0o600, "only root can read them")
again = []
firmware.take(stock, target, again.append)
check(all("not taken" in line for line in again), "a second run writes nothing")
(target / "roc1-agdsp.bin").write_bytes(b"damaged")
firmware.take(stock, target, again.append)
check((target / "roc1-agdsp.bin").read_bytes() == dsp, "a damaged file is made again")

folder = WORK / "backup"
folder.mkdir()
(folder / "boot.img").write_bytes(b"no bridge here")
stops("a boot partition without the stock kernel", "does not hold the stock", lambda: firmware.fpga(firmware.Stock(folder)))
stops("a missing image", "has no wcnmodem", lambda: firmware.wcn(firmware.Stock(folder)))

check(firmware.crc16(b"123456789") == 0x4B37, "the checksum of the Wi-Fi settings is CRC-16/MODBUS")
text = b"# comment\nA = 1, 0x10 ,-3 # more\n\nB=7\nno value\n"
check(firmware.settings(text) == {"A": [1, 16, -3], "B": [7]}, "the vendor's text files")

print(f"{len(failures)} failures")
sys.exit(bool(failures))
