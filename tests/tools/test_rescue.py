"""tools/jingpad against the server of the rescue (device/serve), on this computer, and its
fastboot against a bootloader made of a queue.

Usage: test_rescue.py SERVE      SERVE = a copy of device/serve with its PATH changed
"""

import hashlib
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from jingpad import Stop, fastboot
from jingpad.rescue import Rescue

PORT = 23230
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


rescue = Rescue("127.0.0.1", PORT)
stops("nobody there", "does not answer", lambda: rescue.run("echo"))
server = subprocess.Popen(["busybox", "tcpsvd", "-E", "127.0.0.1", str(PORT), sys.argv[1]])
try:
    rescue.wait(20)
    check(rescue.run("echo one; echo two") == b"one\ntwo\n", "the output of a command")
    check(rescue.run("printf 'no newline'") == b"no newline", "an output without a last line")
    check(rescue.run("true") == b"", "no output")
    stops("a command that fails", "stopped with code 3", lambda: rescue.run("echo why; exit 3"))
    stops("and says why", "why", lambda: rescue.run("echo why; exit 3"))
    stops("words that look like an end", "code 4", lambda: rescue.run("printf '\\nexit 0\\n'; exit 4"))
    data = os.urandom(5_000_000) + b"\nexit 0\n"
    (WORK / "disk").write_bytes(data)
    digest = hashlib.sha256(data).hexdigest()
    pieces = [data[i : i + 65536] for i in range(0, len(data), 65536)]
    got = rescue.run("sha256sum", pieces).split()[0].decode()
    check(got == digest, "5 MB go in behind the command and arrive whole")
    start = time.monotonic()
    counted = b"".join(rescue.stream(f"head -c {len(data)} | sha256sum", pieces, counts=True))
    check(counted.split()[0].decode() == digest, "the same for a command that counts its input")
    check(time.monotonic() - start < 8, "and both ends see the end of it")
    seen = []
    try:
        for piece in rescue.stream("echo first words; kill -9 $PPID; kill -9 $$"):
            seen.append(piece)
    except Stop:
        pass
    check(b"first words" in b"".join(seen), "a connection that breaks does not take the text with it")
    # More than the buffers of both ends hold, and a command that reads none of it.
    stops("a command that stops before its input ends", "full disk", lambda: rescue.run("echo full disk; exit 1", pieces * 20))
    stops("or in the middle", "full disk", lambda: rescue.run("head -c 9999999 >/dev/null; echo full disk; exit 1", pieces * 20))
    with open(WORK / "copy", "wb") as out:
        check(rescue.read_partition(str(WORK / "disk"), len(data), out, print) == digest, "a partition is compared")
    check((WORK / "copy").read_bytes() == data, "and copied byte for byte, also with an end inside it")
    with open(WORK / "copy", "wb") as out:
        stops("a partition of another size", "bytes arrived", lambda: rescue.read_partition(str(WORK / "disk"), 5, out, print))
    start = time.monotonic()
    stops("a connection that breaks", "broke during", lambda: rescue.run("kill -9 $PPID; kill -9 $$"))
    check(time.monotonic() - start < 30, "is seen at once")
finally:
    server.kill()


class Bootloader:
    """Both ends of the USB cable, with the answers that a test gives."""

    def __init__(self, *answers):
        self.sent, self.answers = [], list(answers)

    def write(self, data, timeout):
        self.sent.append(bytes(data))

    def read(self, size, timeout):
        return self.answers.pop(0).encode()


def tablet(*answers):
    cable = Bootloader(*answers)
    return cable, fastboot.Fastboot(None, None, cable, cable)


cable, boot = tablet("DATA00300000", "OKAY", "INFOwriting", "OKAY")
image = os.urandom(3 << 20)
boot.send(image)
boot.command("flash:recovery")
check(cable.sent[0] == b"download:00300000", "fastboot says the size first")
check(b"".join(cable.sent[1:-1]) == image and len(cable.sent) == 5, "then the image in pieces of 1 MiB")
check(cable.sent[-1] == b"flash:recovery", "then the partition")
stops("the bootloader refuses", "FAILlocked", lambda: tablet("FAILlocked")[1].command("flash:recovery"))
stops("it refuses the size", "to 'download", lambda: tablet("FAILtoo big")[1].send(b"x"))
stops("it lost the image", "did not take", lambda: tablet("DATA00000001", "FAIL")[1].send(b"x"))

print(f"{len(failures)} failures")
sys.exit(bool(failures))
