#!/usr/bin/env python3
"""Compile Android's own Java code ahead of time, with our ART, for the engine.

    scripts/precompile.py            everything that isn't compiled yet
    scripts/precompile.py all        everything again, after a change to ART

An Android image comes with its Java code compiled, but for a heap below 4 GB (see art/README.md). This
makes the same files again. What it needs to know about each one, it reads from the old file: how much
to compile and what the code may rely on. The old files are kept next to the new ones as *.orig.
"""
import concurrent.futures
import os
import pathlib
import shutil
import subprocess
import sys

TOP = pathlib.Path(__file__).resolve().parent.parent
ROOT = TOP / "rootfs"
ENGINE = next(p for p in (TOP / "bin/droidcrate-engine", TOP / "build/droidcrate-engine") if p.exists())
OURS = b"oat\ndc1\0"  # the version in our compiled files (art/runtime/oat/oat.h)
CORE = "/system/framework/arm64/boot"
REST = "/system/framework/arm64/boot-framework-adservices"  # what is in updatable parts of Android, on top of the core


def settings(path):
    """The settings in a compiled file, or None if it isn't one; and whether we made it."""
    data = path.read_bytes()[:1 << 20]
    at = data.find(b"oat\n")
    if at < 0:
        return None, False
    ours = data[at:at + 8] == OURS
    start = min(x for x in (data.find(k + b"\0", at) for k in (b"apex-versions", b"bootclasspath", b"compiler-filter")) if x > 0)
    words = data[start:start + (64 << 10)].split(b"\0")
    found = {}
    for key, value in zip(words[::2], words[1::2]):
        if not key:
            break
        found[key.decode()] = value.decode()
    return found, ours


def original(path):
    """Android's own version of a file, which we move out of the way the first time."""
    old = path.with_name(path.name + ".orig")
    if path.exists() and not old.exists():
        path.rename(old)
    return old


def host(guest):
    return ROOT / guest.lstrip("/")


def dex2oat(jars, classpath, versions, out, more, memory="512m"):
    """Compile into new files next to the final ones, then put them in place."""
    folder = host(out).parent
    folder.mkdir(parents=True, exist_ok=True)
    command = [str(ENGINE), "/apex/com.android.art/bin/dex2oat64", "--android-root=out/empty", "--instruction-set=arm64",
               "--instruction-set-features=default", "--instruction-set-variant=generic", "--force-determinism",
               "--no-abort-on-hard-verifier-error", "--no-abort-on-soft-verifier-error", "--resolve-startup-const-strings=true",
               "--avoid-storing-invocation", "--generate-mini-debug-info", "--strip", "--compilation-reason=prebuilt",
               "--apex-versions=" + versions, "--runtime-arg", "-Xms64m", "--runtime-arg", "-Xmx" + memory,
               "--runtime-arg", "-Xbootclasspath:" + classpath, "--runtime-arg", "-Xbootclasspath-locations:" + classpath]
    for jar in jars:
        command += ["--dex-file=" + jar, "--dex-location=" + jar]
    done = subprocess.run(command + more, stdin=subprocess.DEVNULL, capture_output=True, text=True)
    return done.returncode, " ".join(command + more) + "\n" + done.stdout[-600:] + done.stderr[-600:]


def boot():
    """The core libraries, as one image; then the rest of the boot class path, as another on top of it."""
    core_old, rest_old = host(CORE + ".oat"), host(REST + ".oat")
    for old in (core_old, rest_old):
        original(old)
    core, _ = settings(original(core_old))
    rest, _ = settings(original(rest_old))
    services = host("/system/framework/oat/arm64/services.odex")  # its boot class path is the whole one
    services = settings(services if services.exists() else original(services))[0]
    jars, everything = core["bootclasspath"].split(":"), services["bootclasspath"].split(":")
    profiles = ["/apex/com.android.art/etc/boot-image.prof", "/system/etc/boot-image.prof"]
    # The image has a file for each library. Ours are single files, so the others only confuse.
    for f in list(host("/system/framework/arm64").glob("boot*")) + list(host("/system/framework").glob("boot*.vdex")):
        if not f.name.endswith(".orig"):
            original(f)
    shared = ["--single-image", "--image-format=uncompressed"]
    code, text = dex2oat(jars, core["bootclasspath"], core["apex-versions"], CORE, shared + [
        "--image=" + CORE + ".art", "--oat-file=" + CORE + ".oat", "--output-vdex=" + CORE + ".vdex", "--oat-location=" + CORE + ".oat",
        "--base=0x70000000", "--compiler-filter=" + core["compiler-filter"], "--dirty-image-objects=/apex/com.android.art/etc/dirty-image-objects",
        "--dirty-image-objects=/system/etc/dirty-image-objects", "--preloaded-classes=/system/etc/preloaded-classes"]
        + ["--profile-file=" + p for p in profiles if host(p).exists()])
    if code:
        sys.exit("the core libraries: " + text)
    print("core libraries: done", flush=True)
    # The compiler adds the first library's name to the image's by itself: boot-framework-adservices.art
    code, text = dex2oat(everything[len(jars):], services["bootclasspath"], services["apex-versions"], REST, shared + [
        "--boot-image=/system/framework/boot.art", "--output-vdex=" + REST + ".vdex",
        "--image=" + CORE + ".art", "--oat-file=" + CORE + ".oat", "--oat-location=" + CORE + ".oat", "--compiler-filter=" + rest["compiler-filter"]])
    if code:
        sys.exit("the updatable libraries: " + text)
    print("updatable libraries: done", flush=True)


def source(odex):
    """The Android path of the app or library that a compiled file belongs to."""
    name = odex.name.removesuffix(".odex")
    if name.startswith("apex@"):
        return "/" + name.removesuffix("@classes").replace("@", "/")
    for kind in (".apk", ".jar"):
        f = odex.parent.parent.parent / (name + kind)
        if f.exists():
            return "/" + str(f.relative_to(ROOT))
    return None


def one(odex):
    old = odex.with_name(odex.name + ".orig")
    if not old.exists():
        original(odex)
        original(odex.with_suffix(".vdex"))
        original(odex.with_suffix(".art"))
    was, _ = settings(old)
    jar = source(odex)
    if not was or not jar:
        return odex.name, 1, "don't know what this is"
    out = "/" + str(odex.relative_to(ROOT))
    amount = was["compiler-filter"]
    more = ["--boot-image=/system/framework/boot.art:" + "/system/framework/boot-framework-adservices.art", "--oat-file=" + out, "--oat-location=" + out,
            "--output-vdex=" + out.removesuffix(".odex") + ".vdex", "--class-loader-context=" + was.get("classpath", "PCL[]")]
    if amount == "speed-profile":  # the most used parts, if we know them
        profile = jar + ".prof"
        if host(profile).exists():
            more += ["--profile-file=" + profile, "--app-image-file=" + out.removesuffix(".odex") + ".art", "--image-format=lz4"]
        else:
            amount = "speed"
    code, text = dex2oat([jar], was["bootclasspath"], was["apex-versions"], out, more + ["--compiler-filter=" + amount, "-j2"])
    return odex.name, code, text


def main():
    again = "all" in sys.argv
    if not host("/system/framework/arm64/boot.art").exists() or not settings(host(CORE + ".oat"))[1] or again:
        boot()
    todo = []
    for f in sorted(host("/system").rglob("*/oat/arm64/*.odex*")):
        odex = f.with_name(f.name.removesuffix(".orig"))
        if odex not in todo and (again or not odex.exists() or not settings(odex)[1]):
            todo.append(odex)
    failed = 0
    with concurrent.futures.ThreadPoolExecutor(max(2, (os.cpu_count() or 4) // 2)) as pool:
        for name, code, text in pool.map(one, todo):
            if code:
                failed += 1
                print(f"{name}: {text}\n", flush=True)
    print(f"{len(todo) - failed} apps and libraries compiled, {failed} failed")
    sys.exit(bool(failed))


if __name__ == "__main__":
    main()
