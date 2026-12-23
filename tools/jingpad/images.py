"""Read-only access to the stock images: the ROM file (.pac), sparse images, the
volumes in the partition "super", and files in an ext4 volume (with debugfs)."""

import struct
import subprocess
from pathlib import Path

from . import Stop

SECTOR = 512
SPARSE = 0xED26FF3A


def text16(data):
    return data.decode("utf-16-le", "replace").split("\0")[0]


def pac_members(path):
    """{name: (offset, size)} of a Unisoc .pac file."""
    size = Path(path).stat().st_size
    with open(path, "rb") as f:
        head = f.read(2124)
        if len(head) < 2124 or not text16(head[:44]).startswith("BP_R"):
            raise Stop(f"{path} is not a Unisoc ROM file (.pac)")
        high, low = struct.unpack_from("<II", head, 44)
        if high << 32 | low != size:
            raise Stop(f"{path} is not complete: {size} bytes, its header says {high << 32 | low}")
        count, at = struct.unpack_from("<II", head, 1076)
        f.seek(at)
        members = {}
        for _ in range(count):
            entry = f.read(2580)
            name, length, offset = text16(entry[4:516]), *struct.unpack_from("<I8xI", entry, 1540)
            if length:
                members[name] = (offset, length)
    return members


class Raw:
    """A piece of a file or of a block device."""

    def __init__(self, path, offset=0, size=None):
        self.path, self.offset = str(path), offset
        self.file = open(path, "rb")
        self.size = size if size is not None else self.file.seek(0, 2) - offset

    def read(self, at, length):
        self.file.seek(self.offset + at)
        return self.file.read(max(0, min(length, self.size - at)))


class Sparse:
    """An Android sparse image, read as if it were not."""

    def __init__(self, raw):
        self.raw, self.chunks = raw, []
        magic, _, _, head, chunk_head, self.block, blocks, count, _ = struct.unpack("<I4H4I", raw.read(0, 28))
        assert magic == SPARSE
        self.size, at, block = blocks * self.block, head, 0
        for _ in range(count):
            kind, _, length, total = struct.unpack("<2H2I", raw.read(at, 12))
            if kind == 0xCAC1:
                self.chunks.append((block * self.block, length * self.block, at + chunk_head, None))
            elif kind == 0xCAC2:
                self.chunks.append((block * self.block, length * self.block, None, raw.read(at + chunk_head, 4)))
            elif kind not in (0xCAC3, 0xCAC4):
                raise Stop(f"{raw.path}: unknown piece {kind:#x} in a sparse image")
            block += length if kind != 0xCAC4 else 0
            at += total

    def read(self, at, length):
        length = max(0, min(length, self.size - at))
        out = bytearray(length)
        for start, size, data, fill in self.chunks:
            low, high = max(at, start), min(at + length, start + size)
            if low < high:
                if fill is None:
                    piece = self.raw.read(data + low - start, high - low)
                else:
                    skip = (low - start) % 4
                    piece = (fill * ((high - low) // 4 + 2))[skip : skip + high - low]
                out[low - at : high - at] = piece
        return bytes(out)


def image(raw):
    return Sparse(raw) if raw.read(0, 4) == struct.pack("<I", SPARSE) else raw


def super_volumes(disk):
    """{name: (offset, size)} of the volumes in an image of "super". Android can cut a
    volume into pieces. The stock ROM never does, and this program does not read one."""
    if struct.unpack("<I", disk.read(4096, 4))[0] != 0x616C4467:
        raise Stop("there is no Android volume table here. Is this the partition super?")
    head = disk.read(12288, 65536)
    magic, _, _, header_size = struct.unpack_from("<I2HI", head)
    if magic != 0x414C5030:
        raise Stop("the Android volume table is damaged")
    tables = [struct.unpack_from("<3I", head, 80 + 12 * i) for i in range(2)]
    volumes = {}
    (part_at, part_count, part_size), (ext_at, _, ext_size) = tables
    for i in range(part_count):
        name, _, first, count, _ = struct.unpack_from("<36s4I", head, header_size + part_at + i * part_size)
        if count == 0:
            continue
        name = name.rstrip(b"\0").decode()
        sectors, kind, start, _ = struct.unpack_from("<QIQI", head, header_size + ext_at + first * ext_size)
        volumes[name] = (start * SECTOR, sectors * SECTOR) if count == 1 and kind == 0 else None
    return volumes


class Ext4:
    """Files of an ext4 volume, without a mount and without root rights."""

    def __init__(self, path, offset=0):
        self.device = f"{path}?offset={offset}" if offset else str(path)

    def read(self, name):
        result = subprocess.run(
            ["debugfs", "-R", f"cat {name}", self.device], capture_output=True, check=False, timeout=300
        )
        if result.returncode or b"File not found" in result.stderr:
            raise Stop(f"cannot read {name}: {result.stderr.decode(errors='replace').strip()[-200:]}")
        return result.stdout
