"""Nothing private and nothing proprietary may be in this repository.

Usage: scan.py DIRECTORY [--words FILE]

It reads every file and stops at a binary file, a serial number of a tablet, a network
address of a real card, a private key, a Wi-Fi password, and at a file that is too long.
--words: more words that must not appear, one per line, for example the names of your own
computers. They cannot be in this file, because this file is public.
"""

import argparse
import re
import sys
from pathlib import Path

RULES = {
    "a serial number of a JingPad": r"\bA1[0-9]{4}MK[A-Z]{2}[0-9A-Z]{4,}|\bS813[0-9]S[0-9]{8,}",
    "a private key": r"-----BEGIN [A-Z ]*PRIVATE KEY-----|\bAGE-SECRET-KEY-1",
    "a Wi-Fi password": r"(?i)\bpsk\s*=\s*\S|wpa-psk\s*=|\bpassphrase\s*=",
    "a public key with a name behind it": r"\bssh-(?:ed25519|rsa) AAAA\S+ \S+@\S+",
    "an address in a private network": r"\b(?:192\.168|100\.(?:6[4-9]|[7-9]\d|1[01]\d|12[0-7]))\.\d{1,3}\.\d{1,3}\b",
    "a home directory": r"/home/(?!alice\b)[a-z][a-z0-9_-]+",
    "a token": r"\b(?:gh[pousr]_[A-Za-z0-9]{20,}|glpat-[A-Za-z0-9_-]{20,}|tskey-[A-Za-z0-9-]{10,})",
}
MAC = re.compile(r"(?<![0-9A-Fa-f:])(?:[0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}(?![0-9A-Fa-f:])")
# This file has the patterns, and the lock file has hashes.
OWN = {"tests/scan.py"}
LONG = {
    ".nix": 800,
    ".sh": 800,
    ".py": 1500,
    ".c": 1500,
    ".h": 1500,
    ".inc": 1500,
    ".dts": 1600,
    ".dtsi": 1500,
}
# Firmware and images have these names. Text files too must not have them.
NAMES = re.compile(r"\.(?:img|bin|bit|fw|ko|pem|key|pac|dtb|dtbo|zip|xz|gz|raw|so|elf)$")


def problems(root, words):
    for path in sorted(p for p in root.rglob("*") if p.is_file() or p.is_symlink()):
        name = path.relative_to(root).as_posix()
        if name.startswith((".git/", ".worktree/")) or "__pycache__" in name or name == ".git":
            continue
        if path.is_symlink():
            if not path.resolve().is_relative_to(root.resolve()):
                yield f"{name}: a link out of the repository"
            continue
        if NAMES.search(name):
            yield f"{name}: a file with this name must not be here"
        data = path.read_bytes()
        if b"\0" in data:
            yield f"{name}: a binary file"
            continue
        try:
            text = data.decode()
        except UnicodeDecodeError:
            yield f"{name}: not UTF-8 text"
            continue
        limit = LONG.get(path.suffix)
        if limit and text.count("\n") > limit:
            yield f"{name}: {text.count(chr(10))} lines, more than {limit}"
        if name in OWN:
            continue
        for number, line in enumerate(text.splitlines(), 1):
            for what, pattern in RULES.items():
                if re.search(pattern, line):
                    yield f"{name}:{number}: {what}"
            for mac in MAC.findall(line):
                # Bit 1 of the first byte: made up, and on no real card.
                if not int(mac[:2], 16) & 2 and set(mac) - set("0:"):
                    yield f"{name}:{number}: {mac} is the address of a real network card"
            for word in words:
                if re.search(rf"(?i)(?<![A-Za-z0-9]){re.escape(word)}(?![A-Za-z0-9])", line):
                    yield f"{name}:{number}: the word {word}"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("directory", type=Path)
    parser.add_argument("--words", type=Path)
    a = parser.parse_args()
    words = a.words.read_text().split() if a.words else []
    found = list(problems(a.directory, words))
    for problem in found:
        print(problem)
    print(f"{len(found)} problems")
    sys.exit(bool(found))


if __name__ == "__main__":
    main()
