#!/usr/bin/env python3
"""Print the console zone of a ramoops region, as /sys/fs/pstore would show it."""
import struct
import sys

data = open(sys.argv[1], "rb").read()
at, best = 0, b""
while (at := data.find(b"DBGC", at)) >= 0:
    start, size = struct.unpack_from("<II", data, at + 4)
    if start <= size <= len(data) - at - 12:
        # A zone that is full wraps at "start".
        zone = data[at + 12 : at + 12 + size]
        zone = zone[start:] + zone[:start] if size > start else zone
        if b"Linux version" in zone or len(zone) > len(best):
            best = zone
    at += 4
sys.stdout.write(best.decode(errors="replace"))
