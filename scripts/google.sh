#!/bin/bash
# Make rootfs-35-google/: the same Android with microG, the open replacement for Google Play services. It is a copy of
# rootfs-35/, which takes almost no space on a Mac's disk, so an Android without it stays exactly as it is.
#   scripts/google.sh           ROOT=FOLDER: of other files than rootfs-35/; the copy is then FOLDER-google/
# Downloads microG's two apps from its page on GitHub (113 MB, only once; kept in google/apps). What is done already is
# skipped, so run it again after an update.
set -euo pipefail
cd "$(dirname "$0")/.."
VERSION=v0.3.19.252432    # microG's version and the checksums of its files
GMS=com.google.android.gms-252432038.apk    GMS_SHA256=9538d04e2a9dec0d4bc6bf1fdc6f10fa1d538633b5c2bef828f4225ab3fe2390
STORE=com.android.vending-85222538.apk      STORE_SHA256=8d4cd000ea32321e6a26f5aa81781d38f9a245420a46061122564b7d284fc82e

root="${ROOT:-rootfs-35}" google="$PWD/google"; new="$root-google"
[[ -e "$root.ready" ]] || { echo "Android's files aren't ready; run scripts/setup.sh first" >&2; exit 1; }
jar="$PWD/versions/$(sed -n 's/^ro\.build\.version\.sdk=//p' "$root/system/build.prop")/droidcrate-google.jar"
want="$(cat "$root.ready" "$jar" google/*.xml scripts/google.sh scripts/precompile.py | shasum -a 256)"
if [[ "$(cat "$new.ready" 2>/dev/null)" == "$want" ]]; then echo "Google Play services: ready"; exit 0; fi

is() { [[ -f "$1" && "$(shasum -a 256 < "$1" | cut -d' ' -f1)" == "$2" ]]; }
get() {   # get FILE SHA256
  local file="google/apps/$1" failed=0
  if is "$file" "$2"; then return; fi
  if ! is "$file.part" "$2"; then
    curl -fL --retry 3 --progress-bar -C - -o "$file.part" "https://github.com/microg/GmsCore/releases/download/$VERSION/$1" || failed=$?
    if [[ $failed != 0 && $failed != 22 && $failed != 33 ]]; then   # those two: GitHub can't continue it, so it is no good
      echo "the download stopped; run this again to continue it" >&2; exit 1
    fi
    is "$file.part" "$2" || { rm -f "$file.part"; echo "$1 isn't the expected file; run this again to download it anew" >&2; exit 1; }
  fi
  mv "$file.part" "$file"
}
mkdir -p google/apps
if ! { is "google/apps/$GMS" $GMS_SHA256 && is "google/apps/$STORE" $STORE_SHA256; }; then
  echo "downloading microG, the open replacement for Google Play services, from GitHub (113 MB, only once)"
fi
get "$STORE" $STORE_SHA256
get "$GMS" $GMS_SHA256
for old in google/apps/*; do [[ "$old" == "google/apps/$GMS" || "$old" == "google/apps/$STORE" ]] || rm -f "$old"; done   # of another version

rm -rf "$new.tmp" "$new.old"
# macOS's own clone of a whole folder: unlike cp it keeps the owners that Android's files have, see src/path.c
python3 -I -c 'import ctypes, os, sys
libc = ctypes.CDLL(None, use_errno=True)
if libc.clonefile(os.fsencode(sys.argv[1]), os.fsencode(sys.argv[2]), 0): sys.exit("copying " + sys.argv[1] + ": " + os.strerror(ctypes.get_errno()))' "$root" "$new.tmp"
cd "$new.tmp"
if [[ -L system/product ]]; then product="$PWD/product"; else product="$PWD/system/product"; fi   # a partition of its own?
cd system
cp "$jar" framework/
# The server's class path: a list of files. Ours comes before services.jar.
python3 -I - etc/classpaths/systemserverclasspath.pb <<'END'
import sys
path, rule, services = sys.argv[1], b"/system/framework/droidcrate-google.jar", b"/system/framework/services.jar"
def entry(name): return bytes([10, len(name) + 4, 10, len(name)]) + name + bytes([16, 2])
data = open(path, "rb").read()
assert data.count(entry(services)) == 1
open(path, "wb").write(data.replace(entry(services), entry(rule) + entry(services)))
END
mkdir -p "$product"/priv-app/{GmsCore,Phonesky} "$product"/etc/{permissions,sysconfig,default-permissions}
cp -c "$google/apps/$GMS" "$product/priv-app/GmsCore/GmsCore.apk"
cp -c "$google/apps/$STORE" "$product/priv-app/Phonesky/Phonesky.apk"
# Android doesn't unpack the libraries of an app that it comes with
mkdir -p "$product/priv-app/GmsCore/lib/arm64"
unzip -q -j "$product/priv-app/GmsCore/GmsCore.apk" 'lib/arm64-v8a/*' -d "$product/priv-app/GmsCore/lib/arm64"
cp "$google/privapp-permissions-google.xml" "$product/etc/permissions/"
cp "$google/sysconfig-google.xml" "$product/etc/sysconfig/"
cp "$google/default-permissions-google.xml" "$product/etc/default-permissions/"
cp "$google/microg.xml" "$product/etc/"
# Another fingerprint: so Android takes switching for an update of itself, and looks at its apps and their permissions again
sed -i '' -E '/^ro\.product\.build\.fingerprint=/s|/[^/:]+:userdebug|/google:userdebug|' "$product/etc/build.prop"
cd ../..
./scripts/precompile.py --root "$new.tmp"
if [[ -e "$new" ]]; then mv "$new" "$new.old"; fi
mv "$new.tmp" "$new"
rm -rf "$new.old"
echo "$want" > "$new.ready"
echo "Google Play services: ready"
