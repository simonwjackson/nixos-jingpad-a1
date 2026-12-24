"""A JingPad A1 in QEMU: the finished images from the first start to NixOS and back.

The kernel, the ramdisk, the command line and the system are the finished ones. The
machine is QEMU's: no U-Boot, no PMIC with its time bomb, no panel, no radio. The disk has
sectors of 4096 bytes and the partition names of the tablet, and userdata is an f2fs from
the program version that Android 10 uses.
"""

import argparse
import binascii
import gzip
import hashlib
import os
import re
import struct
import subprocess
import sys
import time
import uuid
from pathlib import Path

SECTOR, MIB = 4096, 1 << 20
# Only the partitions that something here looks at.
PARTITIONS = {
    1: ("miscdata", 5 * MIB),
    2: ("misc", 1 * MIB),
    5: ("prodnv", 10 * MIB),
    8: ("recovery", 40 * MIB),
    22: ("wcnmodem", 10 * MIB),
    23: ("persist", 2 * MIB),
    38: ("boot", 35 * MIB),
    40: ("super", 16 * MIB),
    50: ("userdata", 12 << 30),
}
MONITOR = "console=ttyAMA0"
# How long one command of the rescue may take. The installation is the longest.
COMMAND_SECONDS = 4 * 3600
# How long the rescue or NixOS may take until it answers. On a loaded computer NixOS needed 25
# minutes. A tablet that restarts by itself in this time ends the check at once.
START_SECONDS = 2 * 3600
# How long a machine may take to end after it was asked to.
END_SECONDS = 1800


def run(*command, **more):
    print("+", " ".join(map(str, command))[:200], flush=True)
    return subprocess.run([str(c) for c in command], check=more.pop("check", True), **more)


class Disk:
    def __init__(self, path):
        self.path, at, self.table = Path(path), 256, {}
        for number, (name, size) in PARTITIONS.items():
            self.table[name] = (number, at * SECTOR, size)
            at += size // SECTOR
        self.sectors = at + 256

    def make(self):
        last, entries = self.sectors - 6, bytearray(128 * 128)
        for name, (number, start, size) in self.table.items():
            struct.pack_into(
                "<16s16sQQQ72s", entries, (number - 1) * 128,
                uuid.UUID("0fc63daf-8483-4772-8e79-3d69d8477de4").bytes_le,
                uuid.uuid5(uuid.NAMESPACE_DNS, name).bytes_le,
                start // SECTOR, (start + size) // SECTOR - 1, 0, name.encode("utf-16-le"),
            )  # fmt: skip
        end = self.sectors - 1

        def header(me, other, at):
            h = bytearray(
                struct.pack(
                    "<8sIIIIQQQQ16sQIII", b"EFI PART", 0x10000, 92, 0, 0, me, other, 6, last,
                    uuid.uuid5(uuid.NAMESPACE_DNS, "tablet").bytes_le, at, 128, 128, binascii.crc32(entries),
                )  # fmt: skip
            )
            struct.pack_into("<I", h, 16, binascii.crc32(h))
            return h

        mbr = bytearray(SECTOR)
        mbr[446:462] = struct.pack("<B3sB3sII", 0, b"\0\2\0", 0xEE, b"\xff" * 3, 1, min(end, 0xFFFFFFFF))
        mbr[510:512] = b"\x55\xaa"
        with open(self.path, "wb") as f:
            f.truncate(self.sectors * SECTOR)
            for at, data in ((0, mbr), (1, header(1, end, 2)), (2, entries), (end - 4, entries), (end, header(end, 1, end - 4))):
                f.seek(at * SECTOR)
                f.write(data)

    def write(self, name, data):
        _, start, size = self.table[name]
        assert len(data) <= size, name
        with open(self.path, "r+b") as f:
            f.seek(start)
            f.write(data)

    def copy_in(self, name, source):
        run("dd", f"if={source}", f"of={self.path}", "bs=4M", "conv=notrunc,sparse", "oflag=seek_bytes",
            f"seek={self.table[name][1]}", "status=none")  # fmt: skip

    def copy_out(self, name, target):
        _, start, size = self.table[name]
        run("dd", f"if={self.path}", f"of={target}", "bs=4M", "conv=sparse", "iflag=skip_bytes,count_bytes",
            f"skip={start}", f"count={size}", "status=none")  # fmt: skip

    def digest(self, name):
        _, start, size = self.table[name]
        with open(self.path, "rb") as f:
            f.seek(start)
            return hashlib.sha256(f.read(size)).hexdigest()


def cpio(files):
    data = b""
    for number, (name, mode, content) in enumerate([*files, ("TRAILER!!!", 0, b"")], 0x7000):
        fields = (number, mode, 0, 0, 1, 0, len(content), 0, 0, 0, 0, len(name) + 1, 0)
        data += b"070701" + b"".join(b"%08X" % field for field in fields) + name.encode() + b"\0"
        data += b"\0" * (-len(data) % 4) + content
        data += b"\0" * (-len(data) % 4)
    return data


class Machine:
    """One start from a finished boot image. The files are what U-Boot would load."""

    def __init__(self, a, image, name):
        self.a, self.name, parts = a, name, Path(f"{name}.parts")
        run("unpack_bootimg", "--boot_img", image, "--out", parts, stdout=subprocess.DEVNULL)
        words = subprocess.run(
            ["fdtget", "-t", "s", parts / "dtb", "/chosen", "bootargs"], check=True, capture_output=True, text=True
        ).stdout.split()
        # The time bomb writes to an address where QEMU has something else.
        assert "jp.bomb=120" in words
        words = [w for w in words if not w.startswith(("jp.bomb=", "console=", "rdinit="))]
        self.words = " ".join([*words, MONITOR, "rdinit=/vm-init"])
        modules = [(f"vm/{m.name}", 0o100644, m.read_bytes()) for m in sorted(Path(a.modules).glob("*.ko"))]
        extra = cpio(
            [("vm", 0o40755, b""), ("vm/busybox", 0o100755, Path(a.busybox).read_bytes()), *modules,
             ("vm-init", 0o100755, Path(a.vm_init).read_bytes())]
        )  # fmt: skip
        (parts / "initrd").write_bytes((parts / "ramdisk").read_bytes() + gzip.compress(extra, 1))
        self.parts = parts

    def __enter__(self):
        self.log = Path(f"{self.name}.log")
        command = [
            "qemu-system-aarch64", "-M", "virt,gic-version=3", "-cpu", "cortex-a76", "-smp", "4", "-m", "3G",
            "-accel", "tcg,thread=multi", "-display", "none", "-no-reboot",
            "-kernel", self.parts / "kernel", "-initrd", self.parts / "initrd", "-append", self.words,
            "-serial", f"file:{self.log}",
            "-device", "megasas,id=ufs", "-drive", "file=disk.raw,if=none,id=disk,format=raw,cache=unsafe",
            # QEMU's controller fails a forced write (FUA) that Linux sends when the disk has it.
            "-device", "scsi-hd,bus=ufs.0,drive=disk,logical_block_size=4096,physical_block_size=4096,dpofua=off",
            "-netdev", "user,id=net,net=172.16.42.0/24,host=172.16.42.2,restrict=on,"
            "hostfwd=tcp:127.0.0.1:23231-172.16.42.1:2323,hostfwd=tcp:127.0.0.1:23222-172.16.42.1:22",
            "-device", "virtio-net-pci,netdev=net,mac=52:54:00:a1:00:01",
            "-device", "virtio-rng-pci",
        ]  # fmt: skip
        self.start = time.monotonic()
        self.process = subprocess.Popen([str(c) for c in command])
        return self

    def __exit__(self, kind, *_):
        if kind:
            print(f"--- the end of {self.log}")
            print("\n".join(self.log.read_text(errors="replace").splitlines()[-60:]), flush=True)
        if self.process.poll() is None:
            self.process.kill()
        self.process.wait()

    def ended(self, seconds):
        self.process.wait(seconds)
        print(f"{self.name}: ran {int(time.monotonic() - self.start)} seconds", flush=True)

    def has(self, text):
        return text in self.log.read_text(errors="replace")

    def jingpad(self, *command, check=True):
        result = subprocess.run(
            ["jingpad", "--address", "127.0.0.1", "--port", "23231", *map(str, command)],
            capture_output=True, text=True, check=False, timeout=COMMAND_SECONDS,
        )  # fmt: skip
        print(f"$ jingpad {' '.join(map(str, command))}\n{result.stdout}{result.stderr}", flush=True)
        assert (result.returncode == 0) == check, f"code {result.returncode}"
        return result.stdout + result.stderr

    def ssh(self, command, check=True, wait=0):
        end = time.monotonic() + wait
        while True:
            result = subprocess.run(
                ["ssh", "-p", "23222", "-i", self.a.key, "-o", "StrictHostKeyChecking=no", "-o", "LogLevel=ERROR",
                 "-o", "UserKnownHostsFile=/dev/null", "-o", "ConnectTimeout=20", "root@127.0.0.1", command],
                capture_output=True, text=True, check=False,
            )  # fmt: skip
            if result.returncode != 255 or time.monotonic() > end:
                break
            assert self.process.poll() is None, "the machine stopped"
            time.sleep(3)
        print(f"$ ssh: {command}\n{result.stdout}{result.stderr}", flush=True)
        assert not check or result.returncode == 0, f"code {result.returncode}"
        return result.stdout.strip()


def make_disk(a):
    disk = Disk("disk.raw")
    disk.make()
    for name in ("miscdata", "prodnv", "wcnmodem", "persist", "boot", "super", "recovery"):
        disk.write(name, hashlib.sha256(name.encode()).digest() * 4096)
    # What Android's "adb reboot recovery" leaves behind.
    disk.write("misc", b"boot-recovery".ljust(2048, b"\0") + b"other data")
    size = disk.table["userdata"][2]
    with open("userdata.raw", "wb") as f:
        f.truncate(size)
    run(Path(a.f2fs_android) / "mkfs.f2fs", "-g", "android", "-f", "userdata.raw", stdout=subprocess.DEVNULL)
    disk.copy_in("userdata", "userdata.raw")
    os.unlink("userdata.raw")
    return disk


def fsck(a, disk):
    """Is Android's filesystem clean, for the old program and for the new one?"""
    disk.copy_out("userdata", "userdata.raw")
    for tool in (a.f2fs_android, a.f2fs):
        out = run(Path(tool) / "fsck.f2fs", "-f", "--dry-run", "userdata.raw", capture_output=True, text=True, check=False)
        text = out.stdout + out.stderr
        assert "Done" in text and not re.search(r"\[Fail\]|ASSERT|\[FIX\]", text), text[-3000:]
        print(f"fsck.f2fs from {tool}: clean ({text.count('Ok..')} checks)", flush=True)
    os.unlink("userdata.raw")


def first_start(a, disk, untouched):
    with Machine(a, a.rescue, "rescue") as m:
        m.jingpad("wait", "--seconds", START_SECONDS)
        assert m.has("removed the command boot-recovery from misc")
        print(m.jingpad("info"))
        # Every other partition refuses a write, and userdata too until the installation.
        for name in ("prodnv", "miscdata", "persist", "boot", "recovery", "misc"):
            out = m.jingpad("run", f"dd if=/dev/zero of=$(. /lib/jingpad/functions; partition {name}) bs=4096 count=1", check=False)
            assert "not permitted" in out or "Read-only" in out, out
        m.jingpad("backup", "backup")
        for name in untouched:
            assert hashlib.sha256(Path(f"backup/{name}.img").read_bytes()).hexdigest() == disk.digest(name), name
        # Android must keep some space, and the reason must reach the person.
        # And until then not one byte of its filesystem changes.
        before = m.jingpad("info")
        assert "root none" in before
        assert "and 4 GiB more" in m.jingpad("install", a.root, "--gib", 10, "--yes", check=False)
        m.jingpad("remove")
        assert m.jingpad("info") == before
        m.jingpad("install", a.root, "--gib", 6, "--yes")
        before = m.jingpad("info")
        assert "there is a root file already" in m.jingpad("install", a.root, "--gib", 6, "--yes", check=False)
        assert m.jingpad("info") == before
        m.jingpad("logs", "logs")
        m.jingpad("start")
        look_at_nixos(m, first=True)
        m.ssh("echo still here > /root/mark; sync; systemctl reboot", check=False)
        m.ended(END_SECONDS)


def keep_running(m):
    """What docs/install.md says to do. The trial counts from the start of the kernel, and a
    loaded computer needs more than its 30 minutes for what comes next."""
    # Not before the start counts: that needs the trial.
    m.ssh("until [ ! -e /var/lib/jingpad/start-attempt ]; do sleep 2; done")
    # The brackets keep pgrep from finding the shell that runs it.
    m.ssh("systemctl is-active jingpad-trial && pgrep -f '[t]rial.sh'")
    m.ssh("systemctl stop jingpad-trial")
    assert sorted(m.ssh("systemctl show jingpad-trial -p ActiveState,MainPID").split()) == ["ActiveState=inactive", "MainPID=0"]
    m.ssh("! pgrep -f '[t]rial.sh'")


def end_by_the_trial(m):
    """The trial restarts the system. The same service, with one minute."""
    assert not m.has("the trial is over")
    m.ssh(
        "set -e; d=/run/systemd/system/jingpad-trial.service.d; mkdir -p $d;"
        " old=$(grep ^ExecStart= /etc/systemd/system/jingpad-trial.service);"
        " new=$(echo \"$old\" | sed -E 's/(trial.sh) [0-9]+ /\\1 1 /'); [ \"$new\" != \"$old\" ];"
        " printf '[Service]\\nExecStart=\\n%s\\n' \"$new\" > $d/minute.conf;"
        " systemctl daemon-reload; systemctl restart jingpad-trial"
    )
    m.ended(END_SECONDS)
    assert m.has("jingpad-trial: the trial is over: restart")
    # Both are right. systemd has 90 seconds, which can be too few on a loaded computer.
    print("restarted by", "the kernel" if m.has("systemd did not restart the tablet") else "systemd", flush=True)


def look_at_nixos(m, first):
    m.ssh("true", wait=START_SECONDS)
    print(f"{m.name}: SSH over the USB network after {int(time.monotonic() - m.start)} seconds", flush=True)
    keep_running(m)
    m.ssh("systemctl is-system-running --wait; systemctl --failed --no-legend --plain", check=False)
    failed = {line.split()[0] for line in m.ssh("systemctl --failed --no-legend --plain", check=False).splitlines()}
    assert failed <= set(m.a.may_fail.split()), failed
    root = m.ssh("findmnt -n -o SOURCE,FSTYPE,OPTIONS /")
    assert re.match(r"/dev/(dm-0|mapper/\S+|root) +ext4 +rw,", root), root
    assert int(m.ssh("df --output=size -BM / | tail -n 1").strip(" M\n")) > 5000
    m.ssh("grep -q dummy_udc /sys/kernel/config/usb_gadget/jingpad/UDC")
    m.ssh("ip -4 address show usb0 | grep -F 172.16.42.1/24")
    # What jingpad-wireless needs before it can look at the chip.
    m.ssh("iw reg set US; sleep 2; iw reg get | grep '^country US:'")
    # The firewall is there, and userdata cannot be mounted beside the root.
    m.ssh("iptables -S nixos-fw | grep -c usb0")
    # Without KVM udev can need minutes for these names. The reason counts, not the failure.
    m.ssh("until [ -b /dev/disk/by-partlabel/userdata ] && [ -b /dev/disk/by-partlabel/prodnv ]; do sleep 2; done")
    out = m.ssh("mount -t f2fs /dev/disk/by-partlabel/userdata /mnt 2>&1", check=False)
    assert "Can't open blockdev" in out, out
    out = m.ssh("dd if=/dev/zero of=/dev/disk/by-partlabel/prodnv bs=4096 count=1 conv=fsync 2>&1", check=False)
    assert "Operation not permitted" in out, out
    m.ssh("nix-store --verify --check-contents && nix-store -q --references /run/current-system > /dev/null")
    compare = "jingpad-write-boot-image --compare recovery 2>&1"
    if first:
        assert "has another boot image than this system" in m.ssh(compare, check=False)
        # QEMU has another name for its machine, and the program wants a JingPad.
        m.ssh("printf 'jingling,jingpad-a1\\0' > /root/model")
        m.ssh("MODEL=/root/model jingpad-write-boot-image /run/current-system/jingpad-boot-image recovery")
        out = m.ssh("dd if=/dev/zero of=/dev/disk/by-partlabel/recovery bs=4096 count=1 conv=fsync 2>&1", check=False)
        assert "Operation not permitted" in out, out
    else:
        assert m.ssh("cat /root/mark") == "still here"
    assert "has the boot image of this system" in m.ssh(compare)
    print(m.ssh("uname -a; systemd-analyze"), flush=True)


def later_starts(a, disk):
    # What the bootloader would load: the bytes that NixOS wrote into the partition.
    image = Path("from-recovery.img")
    disk.copy_out("recovery", image)
    assert image.read_bytes() == Path(a.image).read_bytes(), "recovery does not have the image of the system"
    with Machine(a, image, "system") as m:
        look_at_nixos(m, first=False)
        # As if the next start never reached SSH.
        m.ssh("touch /var/lib/jingpad/start-attempt; sync; systemctl reboot", check=False)
        m.ended(END_SECONDS)
    with Machine(a, image, "after-a-hang") as m:
        m.jingpad("wait", "--seconds", START_SECONDS)
        assert m.has("did not reach SSH")
        m.jingpad("start")
        m.ssh("cat /root/mark", wait=START_SECONDS)
        end_by_the_trial(m)


def remove(a, disk):
    with Machine(a, a.rescue, "remove") as m:
        m.jingpad("wait", "--seconds", START_SECONDS)
        m.jingpad("remove")
        assert "root none" in m.jingpad("info")
        assert "will not" not in m.jingpad("android")
        m.ended(END_SECONDS)
    fsck(a, disk)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    for name in ("rescue", "image", "root", "key", "modules", "busybox", "vm-init", "f2fs-android", "f2fs", "may-fail"):
        parser.add_argument(f"--{name}", required=True)
    a = parser.parse_args()
    disk = make_disk(a)
    untouched = ["miscdata", "prodnv", "wcnmodem", "persist", "boot", "recovery"]
    # Every partition except userdata, misc, and the one that gets the boot image.
    before = {name: disk.digest(name) for name in [*untouched, "super"] if name != "recovery"}
    first_start(a, disk, untouched)
    fsck(a, disk)
    later_starts(a, disk)
    fsck(a, disk)
    remove(a, disk)
    assert {name: disk.digest(name) for name in before} == before, "a partition changed"
    _, start, _ = disk.table["misc"]
    with open(disk.path, "rb") as f:
        f.seek(start)
        assert f.read(2048) == bytes(2048) and f.read(10) == b"other data", "misc"
    print("THE VIRTUAL TABLET PASSED")


if __name__ == "__main__":
    sys.stdout.reconfigure(line_buffering=True)
    main()
