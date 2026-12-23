"""jingpad: the computer's side of NixOS on the JingPad A1 (docs/install.md)."""

import argparse
import hashlib
import os
import re
import subprocess
import sys
import time
from pathlib import Path

from . import Stop
from .rescue import ADDRESS, PORT, Rescue

# Not in a backup: "super" and "cache" come back with the ROM, userdata is yours, and the
# last one is empty space for crash dumps.
NOT_SAVED = ("super", "userdata", "cache", "sysdumpdb")
WRITABLE = {"recovery": 41943040, "boot": 36700160}
STOCK_BUILD = "1.0.0002.011"
STOCK_OVERLAY = "2ec5c8548a03549235a90f2eba87b68630b91ef5cc49d4212e397d3855c50709"


def say(text=""):
    print(text, flush=True)


def adb(*command):
    try:
        result = subprocess.run(["adb", *command], capture_output=True, text=True, timeout=15, check=False)
    except subprocess.TimeoutExpired as problem:
        raise Stop("adb does not answer. Unplug every other device") from problem
    if result.returncode:
        raise Stop(f"adb: {(result.stderr or result.stdout).strip()}")
    return result.stdout.replace("\r", "").strip()


def preflight(_):
    """Look at the tablet while Android runs on it. It only reads."""
    names = {
        "model": "ro.product.vendor.model",
        "device": "ro.boot.hardware",
        "build": "ro.build.display.id",
        "chip": "ro.boot.auto.chipid",
        "locked": "ro.boot.flash.locked",
        "verified boot": "ro.boot.verifiedbootstate",
    }
    values = {name: adb("shell", "getprop", key) for name, key in names.items()}
    for name, value in values.items():
        say(f"{name}: {value or 'unknown'}")
    memory = re.search(r"MemTotal:\s+(\d+)", adb("shell", "cat", "/proc/meminfo"))
    say(f"memory: {int(memory[1]) // 1024} MiB" if memory else "memory: unknown")
    battery = re.search(r"level: (\d+)", adb("shell", "dumpsys", "battery"))
    say(f"battery: {battery[1]}%" if battery else "battery: unknown")
    if values["device"] != "ud710_3h10u":
        raise Stop("this is not a JingPad A1. Only its bootloader and its hardware are known here")
    if values["build"] != STOCK_BUILD:
        raise Stop(
            f"the tablet runs {values['build'] or 'an unknown build'}. Everything here is known only for the ROM "
            f"{STOCK_BUILD}. Another one can have another overlay, other firmware and another bootloader"
        )
    if battery and int(battery[1]) < 50:
        raise Stop("charge the battery to 50% or more. Linux does not control the charging")
    if values["locked"] == "0" or values["verified boot"] == "orange":
        say("ALREADY UNLOCKED")
    else:
        say("READY TO UNLOCK. The unlock erases Android's data (docs/install.md)")


def check_image(path, partition, overlay):
    command = [sys.executable, os.environ["CHECK_IMAGE"], str(path), partition]
    if overlay:
        if hashlib.sha256(Path(overlay).read_bytes()).hexdigest() != STOCK_OVERLAY:
            say("note: this overlay is not the one of the stock ROM. The check uses it all the same")
        command += ["--overlay", str(overlay)]
    if subprocess.run(command, check=False).returncode:
        raise Stop("nothing was written")


def flash(a):
    """Write a boot image in fastboot, and switch the tablet off."""
    from .fastboot import Fastboot

    if a.partition not in WRITABLE:
        raise Stop(f"this program writes only {' and '.join(WRITABLE)}")
    if a.partition == "boot" and not a.replace_android:
        raise Stop("after this Android does not start any more. If you want that, add --replace-android")
    data = Path(a.image).read_bytes()
    if not a.stock:
        check_image(a.image, a.partition, a.overlay)
    elif len(data) != WRITABLE[a.partition] or data[:8] != b"ANDROID!":
        raise Stop(f"{a.image} is not a stock image of {a.partition}")
    tablet = Fastboot.find()
    say(f"writing {a.partition}. Leave the cable in")
    tablet.send(data)
    tablet.command(f"flash:{a.partition}", limit=120)
    say(f"WRITTEN: {a.partition}")
    if a.off:
        tablet.command("powerdown")
        say("The tablet is off now. Pull the cable out, then start it as docs/install.md says")


def info(a):
    """What the rescue on the tablet says about itself."""
    sys.stdout.write(a.rescue.run("jingpad info").decode())


def wait(a):
    """Wait until the rescue answers."""
    a.rescue.wait(a.seconds)
    say("THE RESCUE ANSWERS")


def run_command(a):
    """Run one command in the rescue, as root."""
    sys.stdout.write(a.rescue.run(a.command, limit=600).decode(errors="replace"))


def shell(a):
    """A root shell in the rescue."""
    os.execvp("telnet", ["telnet", a.rescue.address])


def backup(a):
    """Copy every partition except the big ones, and compare each copy with the tablet."""
    target = Path(a.directory)
    target.mkdir(mode=0o700, parents=True, exist_ok=False)
    parts = {n: p for n, p in a.rescue.partitions().items() if n not in NOT_SAVED or (a.all and n == "super")}
    for needed in ("boot", "prodnv", "miscdata", "persist", "wcnmodem"):
        if needed not in parts:
            raise Stop(f"the tablet has no partition {needed}")
    with open(target / "SHA256SUMS", "w") as sums:
        for name, (device, size) in parts.items():
            with open(target / f"{name}.img", "wb") as out:
                digest = a.rescue.read_partition(device, size, out, say)
            sums.write(f"{digest}  {name}.img\n")
            sums.flush()
            say(f"ok {name} {size}")
    say(f"BACKUP COMPLETE: {len(parts)} images in {target}")
    say("It has the identity of this tablet. Keep it private, and keep a second copy on another computer")


def install(a):
    """Write a root image into its file on Android's userdata."""
    image = Path(a.image)
    size, digest = image.stat().st_size, hashlib.sha256()
    with open(image, "rb") as f:
        head = f.read(1144 + 16)
        if head[1080:1082] != b"\x53\xef" or head[1144:1156] != b"JINGPAD_ROOT":
            raise Stop(f"{image} is not a root image of this repository")
        f.seek(0)
        while piece := f.read(1 << 22):
            digest.update(piece)
    mib = a.gib * 1024
    if size > mib * 1048576 * 9 // 10:
        raise Stop(f"the system has {size >> 20} MiB. Give more than {a.gib} GiB (--gib)")
    if not a.yes:
        say("This writes one file into Android's data partition. Nobody has done that with this")
        say("kernel on a tablet, so count on losing Android's data (docs/storage.md).")
        if input("Write YES to go on: ") != "YES":
            raise Stop("nothing was written")
    start = time.monotonic()

    def pieces():
        sent = 0
        with open(image, "rb") as f:
            while piece := f.read(1 << 20):
                yield piece
                sent += len(piece)
                if sent % (1 << 28) == 0:
                    say(f"sent {sent >> 20} of {size >> 20} MiB")

    # The tablet fills the whole file before it reads the image.
    command = f"jingpad install {size} {digest.hexdigest()} {mib}"
    for piece in a.rescue.stream(command, pieces(), limit=3600, counts=True):
        sys.stdout.write(piece.decode(errors="replace"))
        sys.stdout.flush()
    say(f"\nThat took {int(time.monotonic() - start)} seconds")


def simple(command, text, limit=60):
    def run(a):
        sys.stdout.write(a.rescue.run(command, limit=limit).decode())

    run.__doc__ = text
    return run


def logs(a):
    """Save the kernel log of the rescue, and the one of the start before it."""
    target = Path(a.directory)
    target.mkdir(parents=True, exist_ok=True)
    (target / "dmesg.txt").write_bytes(a.rescue.run("dmesg"))
    names = a.rescue.run("mount -t pstore pstore /sys/fs/pstore 2>/dev/null; ls /sys/fs/pstore").decode().split()
    for name in names:
        if re.fullmatch(r"[\w.-]+", name):
            (target / name).write_bytes(a.rescue.run(f"cat /sys/fs/pstore/{name}"))
    say(f"dmesg.txt and {len(names)} files of the start before in {target}")
    say("They can have the serial number of the tablet. Look before you show them to somebody")


def firmware(a):
    """Take the files of the stock system out of the ROM or a backup, to look at them."""
    from . import firmware as files

    missing = files.take(a.source, a.target, say)
    for name in missing:
        say(f"MISSING {name} ({files.FILES[name][1]})")
    if missing:
        raise Stop(f"{len(missing)} of {len(files.FILES)} files are missing")
    say(f"ALL {len(files.FILES)} FILES ARE GOOD")


def parser():
    top = argparse.ArgumentParser(prog="jingpad", description=__doc__)
    top.add_argument("--address", default=ADDRESS, help="address of the rescue")
    top.add_argument("--port", type=int, default=PORT, help=argparse.SUPPRESS)
    commands = top.add_subparsers(required=True, metavar="COMMAND")

    def add(name, run):
        command = commands.add_parser(name, help=run.__doc__.splitlines()[0], description=run.__doc__)
        command.set_defaults(run=run)
        return command

    add("preflight", preflight)
    p = add("flash", flash)
    p.add_argument("partition")
    p.add_argument("image")
    p.add_argument("--overlay", help="dtbo.img of your backup or of the ROM, to try the bootloader's overlay")
    p.add_argument("--stock", action="store_true", help="the image is the stock one, for the way back")
    p.add_argument("--replace-android", action="store_true", help="needed for the partition boot")
    p.add_argument("--stay", dest="off", action="store_false", help="do not switch the tablet off after it")
    p = add("wait", wait)
    p.add_argument("--seconds", type=int, default=120)
    add("info", info)
    add("shell", shell)
    p = add("run", run_command)
    p.add_argument("command")
    p = add("backup", backup)
    p.add_argument("directory")
    p.add_argument("--all", action="store_true", help="the partition super too, 5 GB")
    p = add("install", install)
    p.add_argument("image")
    p.add_argument("--gib", type=int, default=16, help="size of the root (default 16)")
    p.add_argument("--yes", action="store_true", help="do not ask")
    add("start", simple("jingpad start", "Leave the rescue and start NixOS."))
    add("remove", simple("jingpad remove", "Delete the root file from userdata.", 600))
    add("android", simple("jingpad android", "Restart into what the partition boot has."))
    p = add("logs", logs)
    p.add_argument("directory")
    p = add("firmware", firmware)
    p.add_argument("source", help="the ROM (.pac), or a directory with boot.img, wcnmodem.img, l_agdsp.img, super.img")
    p.add_argument("target")
    return top


def main():
    a = parser().parse_args()
    a.rescue = Rescue(a.address, a.port)
    try:
        a.run(a)
    except (Stop, OSError) as problem:
        sys.exit(f"STOP: {problem}")


if __name__ == "__main__":
    main()
