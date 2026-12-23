#!/usr/bin/env python3
"""Find Android functions that would read bionic's thread block in a glibc process.

    bionic-thread-block.py HOOKS_C ANDROID_TREE LIBRARY...

Android 10's libc keeps its thread data beside the thread pointer. Under
libhybris the threads are glibc's, and a libc function that looks there reads
something else. libhybris replaces such functions (common/hooks.c). This lists
each function that LIBRARY... (paths as on the tablet, such as
/vendor/lib64/libIMGegl.so) import from Android's libc, that libhybris does
not replace, and that reaches the thread block. Slot 5, the stack protector's
word, is left out: a function reads it at both ends, and any word will do that
stays the same in between.

ANDROID_TREE holds system/, vendor/ and apex/ from the tablet. Needs objdump
and readelf that know arm64. Exit 1 when it finds one.
"""
import os
import re
import subprocess
import sys

STACK_GUARD = "40"


def run(*command):
    return subprocess.run(command, capture_output=True, text=True, check=False).stdout


def resolve(tree, path):
    """The file for a path on the tablet; links in the tree are absolute."""
    file = tree + path
    while os.path.islink(file):
        target = os.readlink(file)
        file = tree + target if target.startswith("/") else os.path.join(os.path.dirname(file), target)
    return file


def functions(library):
    """Each function's instructions, by name."""
    found, current = {}, None
    for line in run("objdump", "-d", "--no-show-raw-insn", library).splitlines():
        start = re.match(r"^[0-9a-f]+ <([^>@]+)[^>]*>:", line)
        if start:
            current = found.setdefault(start.group(1), [])
        elif current is not None and "\t" in line:
            current.append(line.split("\t", 1)[1].replace("\t", " "))
    return found


def thread_block_users(code):
    """Functions that read a slot other than the stack protector's."""
    users = set()
    for name, instructions in code.items():
        for index, instruction in enumerate(instructions):
            read = re.match(r"mrs\s+(x\d+), tpidr_el0", instruction)
            if not read:
                continue
            for later in instructions[index + 1 : index + 14]:
                use = re.search(r"\[" + read.group(1) + r"(?:, #(-?\w+))?\]", later)
                if use:
                    if use.group(1) != STACK_GUARD:
                        users.add(name)
                    break
    return users


def calls(code):
    graph = {}
    for name, instructions in code.items():
        graph[name] = set()
        for instruction in instructions:
            call = re.search(r"\bbl?\s+[0-9a-f]+ <([^>@+]+)", instruction)
            if call:
                graph[name].add(call.group(1))
    return graph


def hooked(hooks):
    with open(hooks, encoding="utf-8") as file:
        text = file.read()
    names = set(re.findall(r"HOOK_(?:DIRECT|DIRECT_NO_DEBUG|INDIRECT|TO)\((\w+)", text))
    return names | set(re.findall(r'\{"(\w+)"', text))


def imports(library):
    names = set()
    for line in run("readelf", "-W", "--dyn-syms", library).splitlines():
        columns = line.split()
        if len(columns) >= 8 and columns[6] == "UND":
            names.add(columns[7].split("@")[0])
    return names


def reaches(name, graph, users, replaced):
    todo, seen = [name], set()
    while todo:
        current = todo.pop()
        if current in seen:
            continue
        seen.add(current)
        if current in users:
            return current
        todo.extend(callee for callee in graph.get(current, ()) if callee not in replaced)
    return None


def main():
    if len(sys.argv) < 4:
        sys.exit(__doc__)
    tree, libraries = sys.argv[2].rstrip("/"), sys.argv[3:]
    code = functions(resolve(tree, "/system/lib64/libc.so"))
    if not code:
        sys.exit("no code in Android's libc: is objdump one for arm64?")
    users, graph, replaced = thread_block_users(code), calls(code), hooked(sys.argv[1])
    found = {}
    for library in libraries:
        for name in imports(resolve(tree, library)) - replaced:
            if name in code:
                by = reaches(name, graph, users, replaced)
                if by:
                    found.setdefault((name, by), []).append(os.path.basename(library))
    for (name, by), where in sorted(found.items()):
        print(f"{name}: reads the thread block in {by}; imported by {', '.join(where)}")
    print(f"{len(users)} functions of libc use the thread block; {len(libraries)} libraries reach {len(found)}")
    sys.exit(1 if found else 0)


if __name__ == "__main__":
    main()
