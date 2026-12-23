"""Talk to the rescue on the tablet (device/init): one TCP connection for one command."""

import hashlib
import re
import select
import shlex
import socket
import time

from . import Stop

ADDRESS = "172.16.42.1"
PORT = 2323
PIECE = 1 << 20
# The last line of each answer (device/serve).
END = re.compile(rb"\nexit (\d+)\n\Z")


class Rescue:
    def __init__(self, address=ADDRESS, port=PORT, source=None):
        self.address, self.port, self.source = address, port, source

    def connect(self, timeout=10):
        return socket.create_connection((self.address, self.port), timeout, self.source)

    def wait(self, seconds, say=print):
        """Wait until the rescue answers."""
        end = time.monotonic() + seconds
        while True:
            try:
                if self.run("echo here", limit=10) == b"here\n":
                    return
            except (OSError, Stop):
                pass
            if time.monotonic() > end:
                raise Stop(f"no rescue at {self.address} after {seconds} seconds (docs/recovery.md)")
            time.sleep(1)

    def stream(self, command, data=None, limit=60, counts=False):
        """Yield the output of a command in pieces. `data` gives its input in pieces. The
        end of the output has the exit code, which comes out as an exception.

        `counts`: the command knows how much input comes, so nothing has to tell it the
        end. Between a computer and a tablet, a network can drop a connection that is
        closed on one side and quiet for minutes, as QEMU's does."""
        try:
            connection = self.connect()
        except OSError as problem:
            raise Stop(f"the tablet does not answer at {self.address}: {problem}") from problem
        broke = Stop(f"the connection broke during: {command}")
        with connection:
            connection.settimeout(limit)
            # A tablet that restarted does not say goodbye. Find out within a minute.
            connection.setsockopt(socket.SOL_SOCKET, socket.SO_KEEPALIVE, 1)
            for option, value in ((socket.TCP_KEEPIDLE, 15), (socket.TCP_KEEPINTVL, 15), (socket.TCP_KEEPCNT, 3)):
                connection.setsockopt(socket.IPPROTO_TCP, option, value)
            connection.sendall(command.encode() + b"\n")
            # The last 32 bytes stay here, because they can be the exit code.
            held = b""
            for piece in data or ():
                # A command can stop before it has read everything, and then says why.
                while not END.search(held) and select.select([connection], [], [], 0)[0]:
                    answer = connection.recv(PIECE)
                    if not answer:
                        yield held
                        raise broke
                    held += answer
                    yield held[:-32]
                    held = held[-32:]
                if END.search(held):
                    break
                connection.sendall(piece)
            if not counts:
                connection.shutdown(socket.SHUT_WR)
            # To the end of the connection: a partition can hold bytes that look like an exit.
            while not (counts and END.search(held)) and (piece := connection.recv(PIECE)):
                held += piece
                yield held[:-32]
                held = held[-32:]
        end = END.search(held)
        if end is None:
            yield held
            raise broke
        yield held[: end.start()]
        if end[1] != b"0":
            raise Stop(f"the tablet stopped with code {int(end[1])} at: {command}")

    def run(self, command, data=None, limit=60):
        out = b""
        try:
            for piece in self.stream(command, data, limit):
                out += piece
        except Stop as problem:
            text = out.decode(errors="replace").strip()
            raise Stop(f"{problem}\n{text}" if text else str(problem)) from problem
        return out

    def info(self):
        return dict(line.split(" ", 1) for line in self.run("jingpad info").decode().splitlines() if " " in line)

    def partitions(self):
        """{name: (device, bytes)}"""
        lines = self.run("jingpad partitions").decode().splitlines()
        return {name: (device, int(size)) for name, device, size in map(str.split, lines)}

    def read_partition(self, device, size, target, say):
        """Copy a partition into the file object `target`. Returns its SHA-256, after the
        tablet has computed the same one."""
        digest, count = hashlib.sha256(), 0
        for piece in self.stream(f"cat {shlex.quote(device)}", limit=120):
            target.write(piece)
            digest.update(piece)
            count += len(piece)
        if count != size:
            raise Stop(f"{device}: {count} bytes arrived and not {size}")
        there = self.run(f"sha256sum {shlex.quote(device)}", limit=600).split()[0].decode()
        if there != digest.hexdigest():
            raise Stop(f"{device} arrived damaged")
        return there
