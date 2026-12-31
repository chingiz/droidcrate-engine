#!/usr/bin/env python3
"""Compile Android's own Java code ahead of time, with our ART, for the engine.

    scripts/precompile.py [--root DIR]        everything that isn't compiled yet, or for another class path
    scripts/precompile.py [--root DIR] all    everything again, after a change to ART

An Android image comes with its Java code compiled, but for a heap below 4 GB (see art/README.md). This
makes the same files again. What it needs to know about each one, it reads from the old file: how much
to compile and what the code may rely on. The old files are kept next to the new ones as *.orig.
Google's services (scripts/google.sh) have no old file, and neither have some parts of the system server on
Android 10 and 11, which would compile them itself on its first start: ADDED says it for them.
"""
import concurrent.futures
import os
import pathlib
import re
import subprocess
import sys

import server_path

TOP = pathlib.Path(__file__).resolve().parent.parent
ROOT = pathlib.Path(sys.argv[sys.argv.index("--root") + 1]).resolve() if "--root" in sys.argv else TOP / "rootfs-35"
ENGINE = next(p for p in (TOP / "bin/droidcrate-engine", TOP / "build/droidcrate-engine") if p.exists())
API = int(re.search(rb"ro.build.version.sdk=(\d+)", (ROOT / "system/build.prop").read_bytes())[1])
OURS = b"oat\ndc1\0"  # the version in our compiled files (art/runtime/oat/oat.h)
CORE = "/system/framework/arm64/boot"
RUNTIME = "/apex/com.android." + ("art" if API >= 30 else "runtime")
SERVICES = "/system/framework/services.jar"
RULE = server_path.RULE  # before services.jar on the server's class path, see google/build.sh
PARTS = [p for p in ("system", "product", "system_ext") if not (ROOT / p).is_symlink()]
PRODUCT, EXTRA = ("/" + p if p in PARTS else "/system/" + p for p in ("product", "system_ext"))
def app_with(*names):
    """The class path of an app that uses these libraries, as far as this Android has them, and those for windows."""
    files = ["/system/framework/%s.jar" % n for n in names] + [EXTRA + "/framework/androidx.window.%s.jar" % n for n in ("extensions", "sidecar")]
    return "PCL[]{" + "#".join("PCL[" + f + "]" for f in files if (ROOT / f[1:]).exists()) + "}"


ADDED = {  # what isn't in Android's image: how much to compile, and the libraries it uses, in Android's order
    RULE: ("speed", None),  # the same as services.jar's, which comes next
    # microG's apps: "verify" gives their processes one file of code to share, instead of 49 MB for each. Compiling all of
    # it takes 140 MB more and saves nothing measurable.
    PRODUCT + "/priv-app/GmsCore/GmsCore.apk": ("verify", app_with("android.test.base", "com.android.location.provider", "org.apache.http.legacy")),
    PRODUCT + "/priv-app/Phonesky/Phonesky.apk": ("verify", app_with("android.test.base")),
}


def settings(path):
    """The settings in a compiled file, or None if it isn't one; and whether we made it."""
    data = path.read_bytes()[:1 << 20]
    at = data.find(b"oat\n")
    if at < 0:
        return None, False
    ours = data[at:at + 8] == OURS
    start = min(x for x in (data.find(k + b"\0", at) for k in (b"apex-versions", b"bootclasspath", b"compiler-filter")) if x > 0)
    text, found = data[start:start + int.from_bytes(data[start - 4:start], "little")], {}
    while text:
        key, value, text = (text + b"\0\0").split(b"\0", 2)
        found[key.decode()] = value.decode()
        text = text.lstrip(b"\0")  # Android 16 leaves some room after a value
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
    command = [str(ENGINE), "--root", str(ROOT), "/system/bin/env", "ART_LOG_TO_STDERR=1", RUNTIME + "/bin/dex2oat" + "64" * (API >= 30), "--android-root=out/empty", "--instruction-set=arm64",
               "--instruction-set-features=default", "--instruction-set-variant=generic", "--force-determinism",
               "--no-abort-on-hard-verifier-error", "--no-abort-on-soft-verifier-error", "--resolve-startup-const-strings=true",
               "--avoid-storing-invocation", "--generate-mini-debug-info", "--strip", "--compilation-reason=prebuilt",
               "--runtime-arg", "-Xms64m", "--runtime-arg", "-Xmx" + memory,
               "--runtime-arg", "-Xbootclasspath:" + classpath, "--runtime-arg", "-Xbootclasspath-locations:" + classpath]
    for jar in jars:
        command += ["--dex-file=" + jar, "--dex-location=" + jar]
    if API >= 31:
        command.append("--apex-versions=" + versions)
    done = subprocess.run(command + more, stdin=subprocess.DEVNULL, capture_output=True, text=True)
    return done.returncode, " ".join(command + more) + "\n" + done.stdout[-600:] + done.stderr[-int(os.environ.get("MESSAGES", 600)):]


def libraries():
    """The boot class path: Android's core libraries, and then those in updatable parts of Android."""
    services = host("/system/framework/oat/arm64/services.odex")
    old = services.with_name(services.name + ".orig")
    everything = settings(old if old.exists() else services)[0]["bootclasspath"].split(":")
    if API < 30:  # its updatable libraries aren't compiled on phones either
        return everything, []
    core = [jar for jar in everything if jar.startswith(("/apex/com.android.art/", "/apex/com.android.i18n/", "/system/"))]
    if core == everything and API < 31:  # the others are only in what Android sets for all its programs
        everything = re.search(r"export BOOTCLASSPATH (\S+)", host("/init.environ.rc").read_text())[1].split(":")
    elif core == everything:  # Android 12 and 12L leave the others out there, so collect them as Android does when it starts
        for part in sorted(host("/apex").glob("*/etc/classpaths/bootclasspath.pb")):
            if part.parts[-4] not in ("com.android.art", "com.android.i18n"):
                everything += dict.fromkeys(jar.decode() for jar in re.findall(rb"/apex/[\w./-]+\.jar", part.read_bytes()))
    return core, everything[len(core):]


def versions(jars):
    """Which versions of the updatable parts the code is made for: with nothing between the slashes, those of the image."""
    return "/" * sum(jar.startswith("/apex/") for jar in jars)


def boot():
    """The core libraries, as one image; then the rest of the boot class path, as another on top of it."""
    jars, rest, path = CORE_JARS, REST_JARS, ":".join(CORE_JARS)
    profiles = ["/apex/com.android.art/etc/boot-image.prof", "/system/etc/boot-image.prof"]
    # Android's own image, only the first time: the files next to it with other names would confuse
    before = list(host("/system/framework/arm64").glob("boot*")) + list(host("/system/framework").glob("boot*.vdex"))
    if not any(f.name.endswith(".orig") for f in before):
        for f in before:
            original(f)
    # Two single files. Before Android 12 it's one for each library, because ART can't do the other yet
    one_file = (lambda name: ["--single-image", "--output-vdex=" + name + ".vdex"]) if API >= 31 else lambda name: []
    shared = ["--image-format=uncompressed"]
    code, text = dex2oat(jars, path, versions(jars), CORE, one_file(CORE) + shared + [
        "--image=" + CORE + ".art", "--oat-file=" + CORE + ".oat", "--oat-location=" + CORE + ".oat",
        "--base=0x70000000", "--compiler-filter=speed-profile"]
        + ["--preloaded-classes=/system/etc/preloaded-classes"] * (API >= 31)
        + ["--dirty-image-objects=" + f for f in ("/apex/com.android.art/etc/dirty-image-objects", "/system/etc/dirty-image-objects") if host(f).exists()]
        + ["--profile-file=" + p for p in profiles if host(p).exists()])
    if code:
        sys.exit("the core libraries: " + text)
    print("core libraries: done", flush=True)
    if not rest:
        return
    # The compiler adds the first library's name to the image's by itself
    code, text = dex2oat(rest, ":".join(ALL), versions(ALL), SECOND, one_file(SECOND) + shared + [
        "--boot-image=/system/framework/boot.art",
        "--image=" + CORE + ".art", "--oat-file=" + CORE + ".oat", "--oat-location=" + CORE + ".oat", "--compiler-filter=verify"])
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


def names_only(path):
    """A class path without the checksums, and with one name for a library, whatever its number of parts."""
    return re.sub(r":[^:\]]+!classes\d+\.dex", "", re.sub(r"\*\d+", "", path))


def context(odex, was):
    """The files whose classes come before this one's. Android ignores compiled code that was made for others."""
    names = names_only(was.get("classpath", "PCL[]"))
    if names == "&" and source(odex) == SERVICES and host(RULE).exists():
        return "PCL[" + RULE + "]"  # server_path.hide() turns it back
    if host(RULE).exists():
        names = names.replace(SERVICES, RULE + ":" + SERVICES)
        if source(odex) == SERVICES:
            names = names.replace("]", ":" + RULE + "]", 1).replace("[:", "[")
    # One library of Telecom's is a part of Android itself now, and its file is gone
    return re.sub(r"\{PCL\[(/[^]:]+)\]\}", lambda m: m[0] if host(m[1]).exists() else "", names)


def old_settings(odex):
    """What Android's own version of this file says, or what ADDED says."""
    jar = source(odex)
    if jar in ADDED:
        was = dict(settings(host("/system/framework/oat/arm64/services.odex.orig"))[0])
        was["compiler-filter"], libraries = ADDED[jar]
        was["classpath"] = libraries or was.get("classpath", "PCL[]")
        return was
    old = odex.with_name(odex.name + ".orig")
    return settings(old if old.exists() else odex)[0]


def current(odex):
    """Whether this file is ours and fits."""
    found, ours = settings(odex) if odex.exists() else (None, False)
    was = context(odex, old_settings(odex))
    if ours and found.get("classpath") == "&" and was != "&":
        return server_path.knows_rule(odex)
    return ours and names_only(found.get("classpath", "PCL[]")) == was


def one(odex):
    jar = source(odex)
    was = old_settings(odex)
    if not was or not jar:
        return odex.name, 1, "don't know what this is"
    if jar not in ADDED and not odex.with_name(odex.name + ".orig").exists():
        original(odex)
        original(odex.with_suffix(".vdex"))
        original(odex.with_suffix(".art"))
    out = "/" + str(odex.relative_to(ROOT))
    amount = was["compiler-filter"]
    more = ["--boot-image=" + IMAGES, "--oat-file=" + out, "--oat-location=" + out,
            "--output-vdex=" + out.removesuffix(".odex") + ".vdex", "--class-loader-context=" + context(odex, was)]
    if amount == "speed-profile":  # the most used parts, if we know them
        profile = jar + ".prof"
        if host(profile).exists():
            more += ["--profile-file=" + profile, "--app-image-file=" + out.removesuffix(".odex") + ".art", "--image-format=lz4"]
        else:
            amount = "speed"
    code, text = dex2oat([jar], ":".join(ALL), versions(ALL), out, more + ["--compiler-filter=" + amount, "-j2"])
    if not code and was.get("classpath") == "&" and context(odex, was) != "&":
        server_path.hide(odex)
    return odex.name, code, text


CORE_JARS, REST_JARS = libraries()
ALL = CORE_JARS + REST_JARS
# The second image has the name of its first library in its own, the runtime wants it so
SECOND = "/system/framework/arm64/boot-" + pathlib.Path(REST_JARS[0]).stem if REST_JARS else None
IMAGES = "/system/framework/boot.art" + (":" + SECOND.replace("/arm64", "") + ".art" if SECOND else "")


def add_server_parts():
    """The parts of Android 10's and 11's system server that come in packages of their own."""
    path = re.search(r"SYSTEMSERVERCLASSPATH (\S+)", (ROOT / "init.environ.rc").read_text())[1].split(":")
    path = [jar for jar in path if jar != RULE]  # context() puts it in again
    for i, jar in enumerate(path):
        if jar.startswith("/apex/"):
            ADDED[jar] = "speed", "PCL[" + ":".join(path[:i]) + "]"


def main():
    if API < 31:
        add_server_parts()
    again = "all" in sys.argv
    done = [host(name + ".oat") for name in (CORE, SECOND) if name]
    if again or not all(f.exists() and settings(f)[1] for f in done):
        boot()
        again = True  # the rest relies on it
    todo = []
    for f in sorted(f for part in PARTS for f in host(part).rglob("*/oat/arm64/*.odex*")):
        odex = f.with_name(f.name.removesuffix(".orig"))
        if odex not in todo and (again or not current(odex)):
            todo.append(odex)
    for jar in ADDED:
        odex = host(jar).parent / "oat/arm64" / (pathlib.Path(jar).stem + ".odex")
        if host(jar).exists() and odex not in todo and (again or not current(odex)):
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
