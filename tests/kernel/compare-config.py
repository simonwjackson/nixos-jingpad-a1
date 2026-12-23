"""Compare the configuration of the kernel with the one that ran on the tablet.

Usage: compare-config.py REFERENCE PROVEN KERNEL FRAGMENT

REFERENCE  reference/daily.config, every option that was set, without compiler versions
PROVEN     what this repository makes of it: every platform, without FRAGMENT
KERNEL     the configuration of the kernel that people use: one platform, with FRAGMENT

1. PROVEN must be REFERENCE. So the device's own options are the tested ones.
2. KERNEL may lose options, because the other platforms are off. It may get options that
   FRAGMENT asks for and what these need. No option may change its value, except the ones
   in CHANGED.
"""

import re
import sys
from pathlib import Path

VERSION = re.compile(
    r"CONFIG_(CC_VERSION_TEXT|(GCC|AS|LD|CLANG|LLD|PAHOLE|RUSTC|RUSTC_LLVM)_VERSION|BINDGEN\w*|CC_CAN\w*|TOOLS_\w*)$"
)
CHANGED = {
    "CONFIG_LSM": "config/nixos.config: the security modules that NixOS turns on",
}


def options(path):
    lines = (line.partition("=") for line in Path(path).read_text().splitlines() if line.startswith("CONFIG_"))
    return {name: value for name, _, value in lines if not VERSION.match(name)}


def main():
    reference, proven, kernel, wanted = map(options, sys.argv[1:5])
    problems = []
    for name in sorted(set(reference) | set(proven)):
        if reference.get(name) != proven.get(name):
            problems.append(f"{name}: ran with {reference.get(name)}, now {proven.get(name)}")
    print(f"{len(proven)} options like the kernel that ran on the tablet")
    lost = [name for name in proven if name not in kernel]
    platforms = [name for name in lost if name.startswith("CONFIG_ARCH_")]
    print(f"{len(lost)} options less, because {len(platforms)} platform options are off")
    for name in sorted(set(proven) & set(kernel)):
        if proven[name] != kernel[name]:
            reason = CHANGED.get(name)
            print(f"{name}: {proven[name]} -> {kernel[name]} ({reason})")
            if not reason:
                problems.append(f"{name} has another value: {proven[name]} -> {kernel[name]}")
    new = sorted(set(kernel) - set(proven))
    asked = [name for name in new if name in wanted]
    print(f"{len(new)} options more. Asked for: {' '.join(asked)}")
    print(f"Needed by these, or a default that a platform had hidden: {' '.join(n for n in new if n not in wanted)}")
    for problem in problems:
        print(f"PROBLEM {problem}")
    sys.exit(bool(problems))


main()
