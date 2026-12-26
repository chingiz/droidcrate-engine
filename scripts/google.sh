#!/bin/bash
# Make rootfs-google/: the same Android with microG, the open replacement for Google Play services. It is a copy of
# rootfs/, which takes almost no space on a Mac's disk, so an Android without it stays exactly as it is.
#   scripts/google.sh
# Downloads microG's two apps from its page on GitHub (113 MB, only once; kept in google/apps). What is done already is
# skipped, so run it again after an update.
set -euo pipefail
cd "$(dirname "$0")/.."
VERSION=v0.3.19.252432    # microG's version and the checksums of its files
GMS=com.google.android.gms-252432038.apk    GMS_SHA256=9538d04e2a9dec0d4bc6bf1fdc6f10fa1d538633b5c2bef828f4225ab3fe2390
STORE=com.android.vending-85222538.apk      STORE_SHA256=8d4cd000ea32321e6a26f5aa81781d38f9a245420a46061122564b7d284fc82e

[[ -e rootfs.ready ]] || { echo "Android's files aren't ready; run scripts/setup.sh first" >&2; exit 1; }
want="$(cat rootfs.ready google/*.jar google/*.xml scripts/google.sh scripts/precompile.py | shasum -a 256)"
if [[ "$(cat rootfs-google.ready 2>/dev/null)" == "$want" ]]; then echo "Google Play services: ready"; exit 0; fi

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

rm -rf rootfs-google.tmp rootfs-google.old
cp -Rc rootfs rootfs-google.tmp
google="$PWD/google"
cd rootfs-google.tmp/system
cp "$google/droidcrate-google.jar" framework/
# The server's class path: a list of files. Ours comes before services.jar.
python3 -I - etc/classpaths/systemserverclasspath.pb <<'END'
import sys
path, rule, services = sys.argv[1], b"/system/framework/droidcrate-google.jar", b"/system/framework/services.jar"
def entry(name): return bytes([10, len(name) + 4, 10, len(name)]) + name + bytes([16, 2])
data = open(path, "rb").read()
assert data.count(entry(services)) == 1
open(path, "wb").write(data.replace(entry(services), entry(rule) + entry(services)))
END
mkdir -p product/priv-app/GmsCore product/priv-app/Phonesky product/etc/{permissions,sysconfig,default-permissions}
cp -c "$google/apps/$GMS" product/priv-app/GmsCore/GmsCore.apk
cp -c "$google/apps/$STORE" product/priv-app/Phonesky/Phonesky.apk
# Android doesn't unpack the libraries of an app that it comes with
mkdir -p product/priv-app/GmsCore/lib/arm64
unzip -q -j product/priv-app/GmsCore/GmsCore.apk 'lib/arm64-v8a/*' -d product/priv-app/GmsCore/lib/arm64
cp "$google/privapp-permissions-google.xml" product/etc/permissions/
cp "$google/sysconfig-google.xml" product/etc/sysconfig/
cp "$google/default-permissions-google.xml" product/etc/default-permissions/
cp "$google/microg.xml" product/etc/
# Another fingerprint: so Android takes switching for an update of itself, and looks at its apps and their permissions again
sed -i '' -E '/^ro\.product\.build\.fingerprint=/s|/eng\.root:|/google:|' product/etc/build.prop
cd ../..
./scripts/precompile.py --root rootfs-google.tmp
if [[ -e rootfs-google ]]; then mv rootfs-google rootfs-google.old; fi
mv rootfs-google.tmp rootfs-google
rm -rf rootfs-google.old
echo "$want" > rootfs-google.ready
echo "Google Play services: ready"
