"""The docs agree with the repository.

Usage: docs.py REPOSITORY

Links and their anchors lead somewhere, docs/firmware.md has every file with its hash,
docs/scope.md has every option of the modules, docs/contributing.md every check, and
docs/kernel.md every patch.
"""

import re
import sys
from pathlib import Path

ROOT = Path(sys.argv[1])
sys.path.insert(0, str(ROOT / "tools"))
sys.dont_write_bytecode = True
problems = []


def anchor(heading):
    text = re.sub(r"\[([^\]]*)\]\([^)]*\)", r"\1", heading.strip().lower())
    return re.sub(r"[^\w\- ]", "", text).replace(" ", "-")


def anchors(path):
    text = re.sub(r"```.*?```", "", path.read_text(), flags=re.S)
    return {anchor(line.lstrip("#")) for line in text.splitlines() if line.startswith("#")}


# Two other branches bring these. The links to them count when the files are there.
LATER = {"docs/graphics.md", "docs/perpetua.md"}
for page in ROOT.rglob("*.md"):
    text = re.sub(r"```.*?```", "", page.read_text(), flags=re.S)
    for link in re.findall(r"\]\(([^)\s]+)\)", text):
        if re.match(r"[a-z]+:", link):
            continue
        name, _, part = link.partition("#")
        target = (page.parent / name).resolve() if name else page
        where = f"{page.relative_to(ROOT)}: {link}"
        if not target.exists():
            if not target.is_relative_to(ROOT) or str(target.relative_to(ROOT)) not in LATER:
                problems.append(f"{where} leads nowhere")
        elif part and target.suffix == ".md" and part not in anchors(target):
            problems.append(f"{where}: no such heading")


def every(page, what, names):
    text = (ROOT / page).read_text()
    for name in names:
        if name not in text:
            problems.append(f"{page} does not have the {what} {name}")
    print(f"{page}: {len(names)} of the kind: {what}")


from jingpad import firmware  # noqa: E402

every("docs/firmware.md", "file", list(firmware.FILES))
every("docs/firmware.md", "hash", [digest for digest, _ in firmware.FILES.values()])

options = set()
for module in (ROOT / "modules").glob("*.nix"):
    for prefix, body in re.findall(
        r"^  options\.hardware\.jingpad-a1\.?([\w.]*) = (.*?)^  \};?$", module.read_text(), flags=re.S | re.M
    ):
        found = re.findall(r"^( {4,6})([\w.]+) = (?:lib\.mk(?:Option|EnableOption)|\{$)", body, flags=re.M)
        group = ""
        for indent, name in found:
            if len(indent) == 4:
                group = name
                options.add(f"{prefix}.{name}".strip(".") if "mk" in body else name)
            else:
                options.add(f"{group}.{name}" if not prefix else f"{prefix}.{name}")
        if not found:
            options.add(prefix)
options -= {"kernel", "build", "boot.deviceTreeStrings"}
every("docs/scope.md", "option", sorted(options))

checks = re.findall(r"^    (?:inherit \(deviceTrees\) )?([a-z][a-z-]+)(?: =|;)", (ROOT / "tests/default.nix").read_text(), flags=re.M)
every("docs/contributing.md", "check", sorted(set(checks) - {"nativeBuildInputs", "inherit"}))
patches = [p.stem for p in (ROOT / "pkgs/kernel/patches").glob("*.patch")]
every("docs/kernel.md", "patch", sorted(p[5:] for p in patches))

for problem in problems:
    print(f"PROBLEM {problem}")
print(f"{len(problems)} problems")
sys.exit(bool(problems))
