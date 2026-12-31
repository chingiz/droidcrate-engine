#!/usr/bin/env python3
"""Take over what belongs to the person from a device of another Android 15: the apps with their data and permissions,
and the files in shared storage. Android can't use the data of a newer edition of itself, so NEW is a new device.
  scripts/move-device.py OLD NEW      two instance folders: OLD is stopped and only read, NEW is started and up
Can be repeated. Copies are clones (APFS), so they take almost no space. What can't be moved: settings, accounts, contacts,
and the keys in Android's key store; an app that has some there starts without its data, because it couldn't read it."""
import ctypes
import glob
import os
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import time
import xml.etree.ElementTree as ET

GRANTED = 16          # in access.abx: the person, or an installer in their name, has allowed it
FIRST_APP = 10000     # user ids below are Android's own
CACHE = 10000         # the group of an app's cache folders is its user id and this
APART = 1000000       # while owners change: old ids and new ones can be the same numbers
KEPT = ("com.google.android.gms", "com.android.vending")    # microG is part of Android, but its registration is the person's

if len(sys.argv) != 3: sys.exit(__doc__)
old, new = (os.path.realpath(p) for p in sys.argv[1:])
engine = next((e for e in (os.path.join(os.path.dirname(os.path.realpath(__file__)), "..", d, "droidcrate-engine") for d in ("bin", "build")) if os.access(e, os.X_OK)), None)
if not engine: sys.exit("the engine isn't built")
libc = ctypes.CDLL(None, use_errno=True)
work = os.path.join(new, "data/local/tmp/move")


def clone(a, b):    # unlike other ways to copy it keeps the owners that Android's files have, see src/path.c
    if libc.clonefile(os.fsencode(a), os.fsencode(b), 1): raise OSError(ctypes.get_errno(), os.strerror(ctypes.get_errno()), a)


def android(script, seconds=300):
    """Run a script in the new device, as root."""
    with open(os.path.join(work, "do.sh"), "w") as f: f.write(script)
    r = subprocess.run([engine, "--instance", new, "sh", "/data/local/tmp/move/do.sh"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, timeout=seconds)
    return r.stdout.decode("utf8", "replace")


def remove(path):
    if os.path.isdir(path) and not os.path.islink(path): shutil.rmtree(path)
    else: os.unlink(path)


def ids(folder):    # package -> user id
    with open(os.path.join(folder, "data/system/packages.list"), encoding="utf8") as f:
        return {w[0]: int(w[1]) for w in (line.split() for line in f) if len(w) > 1}


def apps():         # package -> its APKs, of what was installed (and not part of Android)
    found = {}
    for base in glob.glob(glob.escape(os.path.join(old, "data/app")) + "/*/*/base.apk") + glob.glob(glob.escape(os.path.join(old, "data/app")) + "/*/base.apk"):
        folder = os.path.dirname(base)
        found[os.path.basename(folder).split("-")[0]] = sorted(glob.glob(glob.escape(folder) + "/*.apk"))
    return found


def with_keys():    # the user ids that have keys of their own in Android's key store
    file = os.path.join(old, "data/misc/keystore/persistent.sqlite")
    if not os.path.exists(file): return set()
    with tempfile.TemporaryDirectory() as t:    # a copy, because reading it may write
        for f in glob.glob(glob.escape(file) + "*"): shutil.copyfile(f, os.path.join(t, os.path.basename(f)))
        db = sqlite3.connect(os.path.join(t, "persistent.sqlite"))
        try: return {n for n, in db.execute("select distinct namespace from keyentry where domain = 0") if n >= FIRST_APP}
        finally: db.close()


def permissions():  # user id -> what the person has allowed
    file = os.path.join(old, "data/misc_de/0/apexdata/com.android.permission/access.abx")
    if not os.path.exists(file): return {}
    shutil.copyfile(file, os.path.join(work, "access.abx"))
    android("abx2xml /data/local/tmp/move/access.abx /data/local/tmp/move/access.xml")
    root = ET.parse(os.path.join(work, "access.xml")).getroot()
    return {int(a.get("id")): [p.get("name") for p in a if int(p.get("flags", 0)) & GRANTED] for a in root.iterfind("app-id-permissions/app-id")}


def merge(a, b, skip=()):    # the files of a that b doesn't have
    for name in os.listdir(a):
        x, y = os.path.join(a, name), os.path.join(b, name)
        if name in skip or name.startswith((".thumbnails", ".transforms", ".trashed-")): continue
        if not os.path.lexists(y): clone(x, y)
        elif os.path.isdir(x) and os.path.isdir(y) and not os.path.islink(x): merge(x, y)


if os.path.exists(work): shutil.rmtree(work)
os.mkdir(work)
try:
    # Shared storage comes up a moment after Android itself
    for _ in range(60):
        if "emulated;0 mounted" in android("sm list-volumes all") and os.path.isdir(os.path.join(new, "data/media/0/Android/data")): break
        time.sleep(0.5)
    else: sys.exit("the new device has no shared storage")
    before, there = ids(old), {p[8:] for p in android("pm list packages").split() if p.startswith("package:")}
    wanted = {p: a for p, a in apps().items() if p in before and before[p] >= FIRST_APP}
    system = {line[8:] for line in android("pm list packages -s").split() if line.startswith("package:")}
    wanted = {p: a for p, a in wanted.items() if p not in system}    # newer versions of Android's own apps stay behind

    # Install the apps. -t: Android Studio marks what it builds as a test
    lines = []
    for n, (package, apks) in enumerate(sorted(wanted.items())):
        os.mkdir(os.path.join(work, str(n)))
        for i, apk in enumerate(apks): clone(apk, os.path.join(work, str(n), "%d.apk" % i))
        lines.append("s=$(pm install-create -r -d -t --bypass-low-target-sdk-block | sed 's/.*\\[\\([0-9]*\\)\\].*/\\1/')")
        lines += ["pm install-write $s %d.apk /data/local/tmp/move/%d/%d.apk >/dev/null" % (i, n, i) for i in range(len(apks))]
        lines.append("echo \"%s $(pm install-commit $s 2>&1 | tr '\\n' ' ')\"" % package)
    said = dict(line.split(" ", 1) for line in android("\n".join(lines), 1800).splitlines() if " " in line) if lines else {}
    moved = [p for p in sorted(wanted) if said.get(p, "").startswith("Success")]
    after, keys, allowed = ids(new), with_keys(), permissions()

    # Their data, and what the person has allowed
    data = [p for p in moved if before[p] not in keys] + [p for p in KEPT if p in there and p in before]
    android("\n".join("am force-stop " + p for p in moved + data))
    for package in data:
        for place in "data/data", "data/user_de/0":
            a, b = os.path.join(old, place, package), os.path.join(new, place, package)
            if not os.path.isdir(a) or not os.path.isdir(b): continue
            # Not code_cache: apps keep what they have made for one edition of Android there, and Android empties it when it is updated
            for name in os.listdir(b):
                if name != "code_cache": remove(os.path.join(b, name))
            for name in os.listdir(a):
                if name != "code_cache": clone(os.path.join(a, name), os.path.join(b, name))

    # The files in shared storage; the folders that apps have there only with their apps
    a, b = os.path.join(old, "data/media/0"), os.path.join(new, "data/media/0")
    if os.path.isdir(a):
        merge(a, b, ("Android",))
        for place in "data", "media", "obb":
            for package in data:
                x, y = os.path.join(a, "Android", place, package), os.path.join(b, "Android", place, package)
                if os.path.isdir(x) and os.path.isdir(os.path.dirname(y)):
                    if os.path.lexists(y): merge(x, y)
                    else: clone(x, y)

    # Android gave the apps other user ids, so the files get other owners: first away from the old ids, then to the new ones
    lines = []
    for step in 0, 1:
        for package in data:
            was, now = before[package], after[package]
            if was == now: continue
            places = "/data/data/%s /data/user_de/0/%s /data/media/0" % (package, package)
            for x, y in (was, now), (was + CACHE, now + CACHE):
                x, y = (x, x + APART) if step == 0 else (x + APART, y)
                lines += ["find %s -user %d -exec chown -h %d {} + 2>/dev/null" % (places, x, y), "find %s -group %d -exec chgrp -h %d {} + 2>/dev/null" % (places, x, y)]
    lines += ["pm grant %s %s 2>/dev/null" % (p, name) for p in moved for name in allowed.get(before[p], [])]
    lines.append("content call --uri content://media --method scan_volume --arg external_primary >/dev/null 2>&1")
    android("\n".join(lines), 1800)

    def told(what, names):
        if names: print("%s: %s" % (what, ", ".join(names)))
    told("moved with their data", [p for p in moved if p in data])
    told("moved, but they start anew, because Android can't move the keys they have in its key store", [p for p in moved if p not in data])
    for p in sorted(wanted):
        if p not in moved: print("couldn't install %s: %s" % (p, said.get(p, "no answer").strip()))
    if not wanted: print("no apps to move")
finally:
    shutil.rmtree(work, ignore_errors=True)
