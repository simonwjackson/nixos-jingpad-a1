#!/usr/bin/env python3
"""Compare what two kernels wrote to the registers of the virtual tablet.

Usage: compare-registers.py PROVEN.log NEW.log [ALLOWED]

PROVEN comes from the kernel that ran on the tablet. For each register the values are
compared in their order; drivers probe in parallel, so the order between registers
means nothing. A register that ends with another value, or that only one kernel wrote,
is a problem unless ALLOWED names it: "PATTERN | REASON", with the names as below.
"""

import fnmatch
import re
import sys

BLOCKS = {
    0x20100000: "ap-ahb", 0x20200000: "ap-clk", 0x20300000: "dpu", 0x20400000: "dsi",
    0x20C00000: "pcie", 0x21040000: "ipa-ahb", 0x21050000: "ipa-clk", 0x32070000: "gpio",
    0x32080000: "aon-clk", 0x32090000: "aon-apb", 0x320A0000: "mailbox", 0x32100000: "adi",
    0x32280000: "pmu", 0x322F0000: "soc-watchdog", 0x32370000: "hw-i2c", 0x323B0000: "phy",
    0x32400000: "pcie-phy", 0x32410000: "pll", 0x32420000: "phy-top", 0x32430000: "pins",
    0x32440000: "pins", 0x32450000: "pins", 0x60100000: "gpu-apb", 0x70100000: "uart",
    0x70600000: "i2c3", 0x70900000: "spi1", 0x71000000: "ap-apb", 0x71800000: "ufs-unipro",
    0x71900000: "ufs", 0x71A00000: "ufs-utp",
}


def read(path):
    """register name -> its values in order"""
    values = {}
    for line in open(path):
        m = re.match(r"[\d.]+ (?:mmio ([0-9a-f]{8})|pmic ([0-9a-f]{4})|sc2703 (\S+)) = ([0-9a-f]+)", line)
        if not m:
            continue
        if m[1]:
            address = int(m[1], 16)
            block = BLOCKS.get(address & 0xFFFF0000)
            name = f"{block}+{address & 0xFFFF:04x}" if block else f"mmio+{address:08x}"
        else:
            name = f"pmic+{m[2]}" if m[2] else f"sc2703+{m[3]}"
        values.setdefault(name, []).append(m[4].lstrip("0") or "0")
    return values


def main():
    old, new = read(sys.argv[1]), read(sys.argv[2])
    rules = []
    if len(sys.argv) > 3:
        for line in open(sys.argv[3]):
            if line.strip() and not line.startswith("#"):
                rules.append([part.strip() for part in line.split("|", 1)])
    same = steps = problems = explained = 0
    for name in sorted(set(old) | set(new)):
        a, b = old.get(name, []), new.get(name, [])
        if a == b:
            same += 1
            continue
        if a and b and a[-1] == b[-1]:
            steps += 1
            print(f"same end   {name}: {len(a)} and {len(b)} writes, both end with {a[-1]}")
            continue
        for pattern, reason in rules:
            if fnmatch.fnmatchcase(name, pattern):
                explained += 1
                print(f"explained  {name}: {' '.join(a[-3:]) or '-'} -> {' '.join(b[-3:]) or '-'} ({reason})")
                break
        else:
            problems += 1
            print(f"PROBLEM    {name}: {' '.join(a[-6:]) or '-'} -> {' '.join(b[-6:]) or '-'}")
    print(f"{same} registers with the same writes, {steps} with the same end, {explained} explained, {problems} problems")
    sys.exit(bool(problems))


main()
