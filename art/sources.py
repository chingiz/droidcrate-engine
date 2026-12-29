#!/usr/bin/env python3
"""Print the source files of one module in an Android.bp file, for a 64-bit Arm Android build.

    sources.py art-src/art/runtime/Android.bp libart-runtime_common_defaults

Android.bp is Google's own build format. This reads just enough of it: names, strings, lists and
nested blocks. Blocks for other processors and other systems are skipped.
"""
import re
import sys

SKIP = {"arm", "mips", "mips64", "x86", "x86_64", "riscv64", "host", "windows", "darwin", "not_windows", "linux",
        "linux_glibc", "linux_bionic", "linux_x86", "linux_x86_64", "static", "shared"}


def tokens(text):
    text = re.sub(r'("(?:[^"\\]|\\.)*")|//[^\n]*|/\*.*?\*/', lambda m: m[1] or "", text, flags=re.S)
    return re.findall(r'"(?:[^"\\]|\\.)*"|[A-Za-z_][\w.]*|[{}\[\]:=,+]|-?\d+', text)


def parse(t, i):
    """One value starting at t[i]; returns (value, next position)."""
    if t[i] == "select":  # depends on settings of Google's own build, none of which we use
        i, depth = t.index("{", i) + 1, 1
        while depth:
            depth, i = depth + {"{": 1, "}": -1}.get(t[i], 0), i + 1
        return parse(t, i + 1) if t[i] == "+" else ([], i)
    if t[i] == "{":
        block, i = {}, i + 1
        while t[i] != "}":
            key, i = t[i], i + 2  # name, then ':' or '='
            block[key], i = parse(t, i)
            if t[i] == ",":
                i += 1
        value, i = block, i + 1
    elif t[i] == "[":
        items, i = [], i + 1
        while t[i] != "]":
            item, i = parse(t, i)
            items.append(item)
            if t[i] == ",":
                i += 1
        value, i = items, i + 1
    else:
        value, i = t[i].strip('"'), i + 1
    if i < len(t) and t[i] == "+":  # list + list
        more, i = parse(t, i + 1)
        value = value + more if type(value) is type(more) else value
    return value, i


def sources(block):
    found = [s for s in block.get("srcs", []) if s.endswith((".cc", ".cpp", ".c", ".S", ".h"))]
    for key, value in block.items():
        if isinstance(value, dict) and key not in SKIP:
            found += sources(value)
    return found


def main():
    t, i, modules = tokens(open(sys.argv[1]).read()), 0, {}
    while i < len(t):
        if t[i + 1] == "=":  # a variable at the top level
            _, i = parse(t, i + 2)
        else:
            block, i = parse(t, i + 1)
            modules[block.get("name")] = block
    for name in sys.argv[2:]:
        print("\n".join(dict.fromkeys(sources(modules[name]))))


main()
