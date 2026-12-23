"""Compare a device tree with one that has run on the tablet.

Usage: compare-dtb.py PROVEN.dtb NEW.dtb RULES

Every node and property that differs needs a rule, and every rule must match
something. No rule can excuse a voltage: a regulator in both trees must have the
same range.

RULES has one line per difference: PATTERN | REASON. PATTERN is "PATH" for a node
that only one tree has, or "PATH:PROPERTY", with * and ?. A 32-bit cell that is the
phandle of the same node in both trees is equal, because each tree numbers its own.
"""

import fnmatch
import struct
import sys

VOLTAGE = ("regulator-min-microvolt", "regulator-max-microvolt")


class Tree:
    def __init__(self, path):
        data = open(path, "rb").read()
        magic, _, at, strings, _, version = struct.unpack_from(">6I", data)
        assert magic == 0xD00DFEED and version >= 16, f"{path} is not a DTB"
        self.nodes, stack = {}, []
        while True:
            (token,) = struct.unpack_from(">I", data, at)
            at += 4
            if token == 1:
                end = data.index(b"\0", at)
                stack.append(data[at:end].decode())
                at = (end + 4) & ~3
                self.nodes["/".join(stack) or "/"] = {}
            elif token == 2:
                stack.pop()
            elif token == 3:
                size, name = struct.unpack_from(">2I", data, at)
                end = data.index(b"\0", strings + name)
                name = data[strings + name : end].decode()
                self.nodes["/".join(stack) or "/"][name] = data[at + 8 : at + 8 + size]
                at = (at + 8 + size + 3) & ~3
            elif token == 9:
                break
        self.handles = {p["phandle"]: n for n, p in self.nodes.items() if "phandle" in p}


def same(a, value_a, b, value_b):
    if value_a == value_b:
        return True
    if len(value_a) != len(value_b) or len(value_a) % 4:
        return False
    for i in range(0, len(value_a), 4):
        x, y = value_a[i : i + 4], value_b[i : i + 4]
        if x != y and (x not in a.handles or a.handles[x] != b.handles.get(y)):
            return False
    return True


def show(value):
    if value is None:
        return "-"
    if value and value[-1] == 0 and value[0] and all(32 <= b < 127 or b == 0 for b in value):
        return repr(value[:-1].decode().split("\0"))[1:-1]
    return "<" + " ".join(hex(int.from_bytes(value[i : i + 4], "big")) for i in range(0, len(value), 4)) + ">"


def differences(old, new):
    """Yield (key, text) for each node and property that is not the same."""
    for path in sorted(set(old.nodes) | set(new.nodes)):
        parent = path.rsplit("/", 1)[0]
        if path not in new.nodes or path not in old.nodes:
            other = new if path not in new.nodes else old
            if path != "/" and parent and parent not in other.nodes:
                continue  # Its parent is reported.
            yield path, "gone" if path not in new.nodes else "new"
            continue
        a, b = old.nodes[path], new.nodes[path]
        for name in sorted(set(a) | set(b)):
            if name in ("phandle", "linux,phandle"):
                continue
            if name not in a or name not in b or not same(old, a[name], new, b[name]):
                yield f"{path}:{name}", f"{show(a.get(name))} -> {show(b.get(name))}"


def main():
    old, new = Tree(sys.argv[1]), Tree(sys.argv[2])
    rules = []
    for line in open(sys.argv[3]):
        if line.strip() and not line.startswith("#"):
            pattern, reason = (part.strip() for part in line.split("|", 1))
            rules.append([pattern, reason, 0])
    problems, rails = [], 0
    for path, props in new.nodes.items():
        before = old.nodes.get(path)
        if before is None or not any(name in props or name in before for name in VOLTAGE):
            continue
        rails += 1
        for name in VOLTAGE:
            if props.get(name) != before.get(name):
                problems.append(f"{path}:{name}: {show(before.get(name))} -> {show(props.get(name))}")
    for key, text in differences(old, new):
        for rule in rules:
            if fnmatch.fnmatchcase(key, rule[0]):
                rule[2] += 1
                print(f"{key}: {text[:300]}\n    why: {rule[1]}")
                break
        else:
            problems.append(f"{key}: {text}")
    problems += [f"unused rule: {pattern}" for pattern, _, used in rules if not used]
    for problem in problems:
        print(f"PROBLEM {problem[:600]}")
    total = sum(map(len, new.nodes.values()))
    print(f"{total} properties, {rails} regulators in both trees, {len(problems)} problems")
    sys.exit(bool(problems))


if __name__ == "__main__":
    main()
