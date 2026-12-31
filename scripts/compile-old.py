#!/usr/bin/env python3
"""Compile the Java code of Android 7 with our ART, for the engine. (scripts/precompile.py does it for Android 15.)

    scripts/compile-old.py ROOTFS        everything that isn't compiled yet
    scripts/compile-old.py ROOTFS all    everything again, after a change to ART

Google's compiled files expect a heap below 4 GB (see art/README.md). They stay next to ours as *.orig, because in
Android 7 only they have the code: scripts/get-dex.py takes it from there.
"""
import concurrent.futures
import os
import pathlib
import shutil
import subprocess
import sys

import server_path

TOP = pathlib.Path(__file__).resolve().parent.parent
ROOT = pathlib.Path(sys.argv[1]).resolve()
ALL = "all" in sys.argv
ENGINE = next(p for p in (TOP / "bin/droidcrate-engine-old", TOP / "build/droidcrate-engine-old") if p.exists())
BOOT = ROOT / "system/framework/arm64"
WORK = ROOT / "dex.tmp"  # inside, because the compiler runs in ROOT
SAME = ["--android-root=/system", "--instruction-set=arm64", "--instruction-set-variant=generic", "--instruction-set-features=default",
        "--runtime-arg", "-Xnorelocate", "--compile-pic", "--no-generate-debug-info", "--generate-mini-debug-info",
        "--abort-on-hard-verifier-error", "--compiler-filter=speed", "--runtime-arg", "-Xms64m", "--runtime-arg", "-Xmx512m"]


def ours(path):
    with open(path, "rb") as f:
        return b"oat\ndc1\0" in f.read(1 << 15)


def dex2oat(arguments, threads):
    command = [str(ENGINE), "--root", str(ROOT), "/system/bin/env", "ART_LOG_TO_STDERR=1", "/system/bin/dex2oat", "-j" + str(threads)] + SAME + arguments
    done = subprocess.run(command, stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=600)
    return "" if not done.returncode else " ".join(command) + "\n" + "\n".join(
        l for l in done.stderr.splitlines() if "Before Android 4.1" not in l)[:3000]


def boot(jars):
    new = WORK / "new"
    new.mkdir()
    arguments = ["--image=/dex.tmp/new/boot.art", "--oat-file=/dex.tmp/new/boot.oat", "--oat-location=/system/framework/arm64/boot.oat",
                 "--base=0x70000000", "--multi-image", "--no-inline-from=core-oj.jar", "--image-classes=/system/etc/preloaded-classes"]
    for jar in jars:
        arguments += ["--dex-file=/dex.tmp" + jar, "--dex-location=" + jar]
    failed = dex2oat(arguments, os.cpu_count())
    if failed:
        sys.exit("the start-up libraries: " + failed)
    for f in new.iterdir():
        f.replace(BOOT / f.name)


def with_rule(odex):
    """Google Play services (scripts/google.sh) put a changed class before services.jar's."""
    return odex.name == "services.odex" and (ROOT / server_path.RULE[1:]).exists()


def app(odex):
    jar = next(f for f in (odex.parent.parent.parent / (odex.stem + kind) for kind in (".apk", ".jar")) if f.exists())
    jar = "/" + str(jar.relative_to(ROOT))
    out = "/" + str(odex.relative_to(ROOT))
    changed = with_rule(odex)
    failed = dex2oat(["--boot-image=/system/framework/boot.art", "--runtime-arg", "-classpath", "--runtime-arg", server_path.RULE if changed else "&",
                      "--dex-file=/dex.tmp" + jar, "--dex-location=" + jar, "--oat-file=" + out + ".new"], 2)
    if not failed:
        if changed:
            server_path.hide(odex.with_name(odex.name + ".new"))
        odex.with_name(odex.name + ".new").replace(odex)
    return jar, failed


def main():
    apps = [f for f in (ROOT / "system").rglob("*.odex")]
    apps += [f.with_suffix("") for f in (ROOT / "system").rglob("*.odex.orig") if not f.with_suffix("").exists()]
    first = BOOT / "boot.oat"
    again = ALL or not first.exists() or not ours(first)
    todo = sorted(f for f in apps if again or not f.exists() or not ours(f) or (with_rule(f) and not server_path.knows_rule(f)))
    if not again and not todo:
        return
    for f in ([f for f in BOOT.iterdir() if f.suffix in (".oat", ".art")] if again else []) + todo:
        if f.exists() and not (f.suffix != ".art" and ours(f)) and not f.with_name(f.name + ".orig").exists():
            f.rename(f.with_name(f.name + ".orig"))
    shutil.rmtree(WORK, ignore_errors=True)
    old = [str(f) for f in sorted(BOOT.glob("*.oat.orig"))] if again else []
    subprocess.run([sys.executable, "-I", str(TOP / "scripts/get-dex.py"), str(WORK)] + old + [str(f) + ".orig" for f in todo], check=True)
    if again:
        order = next(l.split()[2] for l in (ROOT / "init.environ.rc").read_text().splitlines() if "export BOOTCLASSPATH" in l)
        boot(order.split(":"))
        print("libraries: done", flush=True)
    failed = 0
    with concurrent.futures.ThreadPoolExecutor(max(2, os.cpu_count() // 2)) as pool:
        for jar, why in pool.map(app, todo):
            if why:
                failed += 1
                print("not compiled:", jar, why, file=sys.stderr)
    print("apps and services:", len(todo) - failed, "done" + (", %d failed" % failed if failed else ""), flush=True)
    shutil.rmtree(WORK)
    sys.exit(1 if failed else 0)


main()
