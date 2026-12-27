"""Development only: bring openjdk-source/ up to date after a change of the two GPL libraries (after make -C art prebuilt).

The files that the two GPL libraries are built from are known from the compiler's own lists (build/art/**/*.d).
"""
import pathlib
import re
import shutil
import sys

out = pathlib.Path("openjdk-source")
for d in ("openjdkjvm", "openjdkjvmti"):
    shutil.rmtree(out / d, ignore_errors=True)
    shutil.copytree(pathlib.Path("art-src/art") / d, out / d)
shutil.rmtree(out / "art", ignore_errors=True)
(out / "art").mkdir()
(out / "scripts").mkdir(exist_ok=True)
shutil.copy("art/prebuilt/licenses/GPL-2.0-with-classpath-exception.txt", out / "LICENSE.txt")
shutil.copy("art/prebuilt/licenses/Apache-2.0.txt", out / "art/LICENSE.txt")
shutil.copy("scripts/fetch-art.sh", out / "scripts/fetch-art.sh")
used = set()
for library in ("openjdkjvm", "openjdkjvmti"):
    lists = list(pathlib.Path("build/art", library).rglob("*.d"))
    if not lists:
        sys.exit(f"no build of {library}: make -C art")
    for d in lists:
        for word in d.read_text().replace("\\\n", " ").split():
            used.add(word.rstrip(":").replace("../art-src/", ""))

parts = re.split(r"(?m)^(?=diff --git )", pathlib.Path("art/droidcrate.patch").read_text())
name = re.compile(r"(?m)^\+\+\+ b/(\S+)")
ours = [p for p in parts if (m := name.search(p)) and m[1] in used]
(out / "art/droidcrate.patch").write_text("".join(ours))

for f in used:
    if f.startswith("stubs/"):
        path = pathlib.Path("art", f).resolve().relative_to(pathlib.Path("art").resolve())
        (out / "art" / path).parent.mkdir(parents=True, exist_ok=True)
        shutil.copy(pathlib.Path("art") / path, out / "art" / path)
(out / "art/stubs/x/y").mkdir(parents=True, exist_ok=True)  # ART includes ../../libcore/… from here
shutil.copy("art/stubs/x/y/README", out / "art/stubs/x/y/README")

# The build file takes its settings from the one that built the files in art/prebuilt/
make = pathlib.Path("art/Makefile").read_text()


def setting(start):
    at = make.index("\n" + start) + 1
    end = at
    while True:
        end = make.index("\n", end) + 1
        if make[end - 2] != "\\":
            return make[at:end].rstrip("\n")


# Android 7.0 has one of the two. Its build file makes the whole runtime, so all of that goes along
for d in ("openjdkjvm-24", "art/24"):
    shutil.rmtree(out / d, ignore_errors=True)
shutil.copytree("art-src-24/art/runtime/openjdkjvm", out / "openjdkjvm-24")
shutil.copytree("art/24", out / "art/24", ignore=shutil.ignore_patterns("prebuilt", "__pycache__"))

inc = setting("INC := ").replace("-I$(O)/gen/cxx", "-I$(OUT)/cxx").replace(" -I$(O)/gen ", " ")
inc = inc.replace("openjdkjvmti openjdkjvmti/include .)", ".) -I../openjdkjvmti -I../openjdkjvmti/include")
text = pathlib.Path("dist/openjdk-source/Makefile").read_text()
for key, value in (("ART_DEFS", setting("DEFS = ")), ("ART_INC", inc), ("ART_OPT", setting("OPT    := "))):
    text = text.replace(key, value)
(out / "art/Makefile").write_text(text)
print(f"openjdk-source: {len(ours)} of {len(parts) - (not parts[0].startswith('diff'))} changed files")
