#!/usr/bin/env python3
"""Print the source files that an Android.mk of ART lists in some variables.

    sources.py art-src-24/art/runtime/Android.mk LIBART_COMMON_SRC_FILES LIBART_TARGET_SRC_FILES_arm64
"""
import re
import sys

lists = {}
text = re.sub(r"\\\n", " ", open(sys.argv[1]).read())
for name, op, value in re.findall(r"^(\w+) *(:=|\+=) *(.*)$", text, re.M):
    if not value.strip() and lists.get(name, "").strip():  # the file clears its variables at the end
        continue
    value = re.sub(r"\$\((\w+)\)", lambda m: lists.get(m[1], ""), value)
    lists[name] = (lists.get(name, "") + " " if op == "+=" else "") + value
words = " ".join(lists[name] for name in sys.argv[2:]).split()
print("\n".join(dict.fromkeys(re.sub(r"\.arm$", "", word) for word in words)))
