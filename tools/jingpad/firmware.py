"""The files that the tablet needs and that this repository must not have
(docs/firmware.md). They come from the tablet's own partitions, or from the official
ROM. Every file has one hash, so a file from another ROM version stops here and not in
the hardware.
"""

import hashlib
import os
import struct
import sys
import tempfile
from pathlib import Path

from . import Stop, images

# Names on the tablet: (SHA-256, who needs it).
FILES = {
    "jingpad/crosslink-nx.bit": (
        "7fdd24726436c441dd32e1493b37deaca180220bf1df1cb71eecc67fdff084bd",
        "the bridge between the display controller and the panel. Without it the screen stays dark",
    ),
    "rgx.fw.24.50.208.504": (
        "5012a5e01bdd381f021e6c799a7c834f7326a1485855ba678317f08382b0b363",
        "the GPU",
    ),
    "jingpad/sc2355/wcnmodem.bin": (
        "e6dfafa72f8b0147b4b3fb3e7e4a270c6068f8a0b0268ded4396347166fa189d",
        "the Wi-Fi and Bluetooth chip",
    ),
    "jingpad/sc2355/ini-1.bin": (
        "0a19f11630d221d45fb184f7e13f4f1489b184a1b016cd8f243f29ec13a4b5e8",
        "Wi-Fi: board data, part 1",
    ),
    "jingpad/sc2355/ini-2.bin": (
        "1ed26854393f9657dd3ebbb670bf64e3c7eba0fd6f625dea7f67738a0abd9e7f",
        "Wi-Fi: board data, part 2",
    ),
    "jingpad/sc2355/ini-3.bin": (
        "fc05d9af2f27a7d7a3655dc70d1641472ba17b786ff4f95f3529063de98d8063",
        "Wi-Fi: board data, part 3",
    ),
    "jingpad/sc2355/ini-4.bin": (
        "b61431a412157aba322384873b75f18d76096860eaaa24c8496a3c0e39cdb0ec",
        "Wi-Fi: board data, part 4",
    ),
    "jingpad/pskey.bin": (
        "088951d5ccfc408d25acf66ce594238f198230430d014f1868fb2a7af4da277e",
        "Bluetooth: settings of the chip",
    ),
    "jingpad/rf.bin": (
        "c3329cc1b36dfa11ee865e7b4cffc115c987307482b90a19d1c88fffff9e528e",
        "Bluetooth: radio settings",
    ),
    "roc1-agdsp.bin": (
        "03e6ae981a9e849d14a95c32139b4b9b72ffc3c0bd0fc5b61217083b9b9b6b7e",
        'the audio DSP, only for kernel.variant = "audio"',
    ),
}
# What the Wi-Fi and Bluetooth settings are made from.
WIFI_INI = ("etc/wifi_board_config.ini", "ee155639e64a1c0d20065e761088bf604da55e684ce3b752cd042fc4677d19a8")
# The vendor's own checksums of the four parts, as its driver sends them.
WIFI_PARTS = ((0, 328, 49533), (328, 1792, 1770), (1796, 1853, 8439), (3296, 3299, 18003))
BT_LIBRARY = ("lib64/libbt-vendor.so", "5782b9b94313c7bbb10c83222c5901c555a56468c80bded9a74dde7026de94ce")
# name: (file, its hash, table in the library, base of the structure, its size)
BT_SETTINGS = {
    "pskey": (
        "etc/bt_configure_pskey.ini",
        "0f6a4997e33108e2fbbd6d319abf3201b73126ca0af8f196d1a62f2fdbffe024",
        0x16048,
        0x17430,
        160,
    ),
    "rf": (
        "etc/bt_configure_rf.ini",
        "d7ea761475921fcaea85cb811cdbaa3827770a997ec9a22efc79725f52a959e1",
        0x165C8,
        0x174D0,
        252,
    ),
}
FPGA_START, FPGA_SIZE = b"LSCC\xff\x00", 814718
WCN_SIZE = 986112
AGDSP_SIZE = 0x600000


def expect(data, digest, what):
    if hashlib.sha256(data).hexdigest() != digest:
        raise Stop(f"{what} is not the one of the stock ROM 1.0.0002.011, the only one that this driver knows")
    return data


class Stock:
    """Where the stock images are: a .pac file, a directory with NAME.img files, or the
    partitions of this tablet (/dev/disk/by-partlabel)."""

    PAC = {"boot": "BOOT", "wcnmodem": "Modem_WCN", "l_agdsp": "MODEM_L_AGDSP", "super": "Super"}

    def __init__(self, where):
        self.where, self.members = Path(where), None
        if self.where.is_file():
            self.members = images.pac_members(self.where)
        elif not self.where.is_dir():
            raise Stop(f"{where} is not a ROM file and not a directory")
        self._vendor = None

    def partition(self, name):
        if self.members is not None:
            if self.PAC[name] not in self.members:
                raise Stop(f"{self.where} has no {self.PAC[name]}")
            return images.Raw(self.where, *self.members[self.PAC[name]])
        for candidate in (self.where / f"{name}.img", self.where / name):
            if candidate.exists():
                return images.Raw(candidate)
        raise Stop(f"{self.where} has no {name}")

    def vendor(self, name):
        """A file of the vendor volume."""
        if self._vendor is None:
            disk = images.image(self.partition("super"))
            volume = images.super_volumes(disk).get("vendor")
            if volume is None:
                raise Stop("super has no vendor volume in one piece")
            if isinstance(disk, images.Raw):
                self._vendor = images.Ext4(disk.path, disk.offset + volume[0])
            else:
                self._copy = tempfile.NamedTemporaryFile(prefix="vendor-")  # noqa: SIM115 as long as self
                for at in range(0, volume[1], 1 << 24):
                    self._copy.write(disk.read(volume[0] + at, min(1 << 24, volume[1] - at)))
                self._copy.flush()
                self._vendor = images.Ext4(self._copy.name)
        return self._vendor.read(name)


def fpga(stock):
    """The stock kernel in "boot" holds the program of the bridge, not compressed."""
    boot = stock.partition("boot")
    data = boot.read(0, boot.size)
    at = data.find(FPGA_START)
    if at < 0:
        raise Stop("the partition boot does not hold the stock kernel. Use the ROM file or a backup")
    return data[at : at + FPGA_SIZE]


def wcn(stock):
    # The ROM file has it without the zeros at its end.
    return stock.partition("wcnmodem").read(0, WCN_SIZE).ljust(WCN_SIZE, b"\0")


def crc16(data):
    crc = 0xFFFF
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ (0xA001 if crc & 1 else 0)
    return crc


def settings(text):
    """{key: [numbers]} of one of the vendor's text files."""
    out = {}
    for line in text.decode("ascii").splitlines():
        key, equal, values = line.split("#", 1)[0].partition("=")
        if equal:
            out[key.strip()] = [int(value.strip(), 0) for value in values.split(",")]
    return out


def wifi_board(stock):
    """The four pieces of board data that the vendor's driver sends to the chip."""
    layout = {}
    for line in Path(__file__).with_name("wifi-board-layout.txt").read_text().splitlines():
        key, position, width = line.split()
        layout[key] = (int(position), int(width))
    image = bytearray(3300)
    for key, values in settings(expect(stock.vendor(WIFI_INI[0]), WIFI_INI[1], WIFI_INI[0])).items():
        if key not in layout:
            continue  # The vendor's driver ignores them too.
        position, width = layout[key]
        for value in values:
            image[position : position + width] = (value & ((1 << 8 * width) - 1)).to_bytes(width, "little")
            position += width
    parts = {}
    for number, (start, end, checksum) in enumerate(WIFI_PARTS, 1):
        part = bytes(image[start:end])
        if crc16(part) != checksum:
            raise Stop(f"Wi-Fi board data {number} has another checksum than the vendor's driver gives it")
        parts[f"jingpad/sc2355/ini-{number}.bin"] = (
            struct.pack("<I", number) + part + struct.pack("<H", checksum)
        )
    return parts


def relocations(elf):
    """{address: value} of the relative relocations of an aarch64 library."""
    assert elf[:6] == b"\x7fELF\x02\x01"
    (at,), (size, count) = struct.unpack_from("<Q", elf, 40), struct.unpack_from("<2H", elf, 58)
    out = {}
    for i in range(count):
        kind, _, _, offset, length = struct.unpack_from("<I4Q", elf, at + i * size + 4)
        if kind == 4:  # SHT_RELA
            for where, info, value in struct.iter_unpack("<QQq", elf[offset : offset + length]):
                if info & 0xFFFFFFFF == 1027:  # R_AARCH64_RELATIVE
                    out[where] = value
    return out


def bluetooth(stock):
    """The two structures that the vendor's Bluetooth library makes from its text files.
    The library has a table for each: name, pointer into the structure, count, width."""
    elf = expect(stock.vendor(BT_LIBRARY[0]), BT_LIBRARY[1], BT_LIBRARY[0])
    pointers = relocations(elf)
    out = {}
    for name, (path, digest, table, base, size) in BT_SETTINGS.items():
        values = settings(expect(stock.vendor(path), digest, path))
        blob = bytearray(size)
        while table in pointers:
            start = pointers[table]
            key = elf[start : elf.index(0, start)].decode()
            offset = pointers[table + 16] - base
            count, width = struct.unpack_from("<II", elf, table + 24)
            numbers = values.pop(key)
            if key == "other_rfu_w" and len(numbers) == 2 and count == 6:
                numbers += [0] * 4  # The library clears its copy before it reads the file.
            if width not in (1, 2, 4) or len(numbers) != count or not 0 <= offset <= size - count * width:
                raise Stop(f"the Bluetooth setting {key} does not fit")
            if key == "device_addr":
                numbers = [0] * 6  # The driver reads the address of this tablet from prodnv.
            blob[offset : offset + width * count] = b"".join(n.to_bytes(width, "little") for n in numbers)
            table += 32
        values.pop("bt_coex_threshold", None)  # Not in the table of this library.
        if values:
            raise Stop(f"Bluetooth settings without a place: {', '.join(values)}")
        out[f"jingpad/{name}.bin"] = bytes(blob)
    return out


STEPS = (
    lambda stock: {"jingpad/crosslink-nx.bit": fpga(stock)},
    lambda stock: {"rgx.fw.24.50.208.504": stock.vendor("firmware/rgx.fw.signed.24.50.208.504")},
    lambda stock: {"jingpad/sc2355/wcnmodem.bin": wcn(stock)},
    wifi_board,
    bluetooth,
    lambda stock: {"roc1-agdsp.bin": stock.partition("l_agdsp").read(0, AGDSP_SIZE)},
)


def take(where, target, say=print):
    """Write every file that the images at `where` give into `target`. A file that is
    already there stays. Returns the names that are missing at the end."""
    target = Path(target)
    stock = Stock(where)
    for step in STEPS:
        try:
            files = step(stock)
            for name, data in files.items():
                expect(data, FILES[name][0], name)
        except (Stop, OSError) as problem:
            say(f"not taken: {problem}")
            continue
        for name, data in files.items():
            path = target / name
            if path.exists() and path.read_bytes() == data:
                continue
            path.parent.mkdir(parents=True, exist_ok=True)
            fresh = path.with_name(path.name + ".new")
            fresh.write_bytes(data)
            os.chmod(fresh, 0o600)
            fresh.replace(path)
            say(f"{name}: {len(data)} bytes")
    return [name for name in FILES if not (target / name).is_file()]


def main():
    """jingpad-firmware SOURCE TARGET, for the tablet and for the computer."""
    if len(sys.argv) != 3:
        sys.exit("use: jingpad-firmware ROM.pac|DIRECTORY-WITH-IMAGES|/dev/disk/by-partlabel TARGET")
    try:
        missing = take(sys.argv[1], sys.argv[2])
    except Stop as problem:
        sys.exit(f"STOP: {problem}")
    for name in missing:
        print(f"MISSING {name} ({FILES[name][1]})", file=sys.stderr)
    sys.exit(bool(missing))
