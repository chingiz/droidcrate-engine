#!/bin/bash
# Make rootfs-35-google/: the same Android with microG, the open replacement for Google Play services. It is a copy of
# rootfs-35/, which takes almost no space on a Mac's disk, so an Android without it stays exactly as it is.
#   scripts/google.sh           ROOT=rootfs-33: of another version than Android 15; the copy is then rootfs-33-google/
# Downloads microG's two apps from its page on GitHub (113 MB, only once; kept in google/apps). What is done already is
# skipped, so run it again after an update.
set -euo pipefail
cd "$(dirname "$0")/.."
VERSION=v0.3.19.252432    # microG's version and the checksums of its files
GMS=com.google.android.gms-252432038.apk    GMS_SHA256=9538d04e2a9dec0d4bc6bf1fdc6f10fa1d538633b5c2bef828f4225ab3fe2390
STORE=com.android.vending-85222538.apk      STORE_SHA256=8d4cd000ea32321e6a26f5aa81781d38f9a245420a46061122564b7d284fc82e

root="${ROOT:-rootfs-35}" google="$PWD/google" phone="$PWD/phone"; new="$root-google"
[[ -e "$root.ready" ]] || { echo "Android's files aren't ready; run scripts/setup.sh first" >&2; exit 1; }
api="$(sed -n 's/^ro\.build\.version\.sdk=//p' "$root/system/build.prop")"
jar="$PWD/versions/$api/droidcrate-google.jar" compile="$PWD/scripts/precompile.py --root"; (( api >= 29 )) || compile="$PWD/scripts/compile-old.py"
want="$(cat "$root.ready" "$jar" google/*.xml phone/droidcrate-google.apk scripts/google.sh scripts/server_path.py "${compile%% *}" | shasum -a 256)"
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
if [[ -L system/product ]]; then product="$PWD/product"                    # a partition of its own
elif [[ -d system/product ]]; then product="$PWD/system/product"           # Android 10
else product="$PWD/system"; fi                                             # Android 7 has none
cp "$jar" system/framework/
# The server's class path: a list of files. Ours comes before services.jar.
if (( api < 31 )); then sed -i '' '/export SYSTEMSERVERCLASSPATH/s|/system/framework/services.jar|/system/framework/droidcrate-google.jar:&|' init.environ.rc
else python3 -I - system/etc/classpaths/systemserverclasspath.pb <<'END'
import sys
path, rule, services = sys.argv[1], b"/system/framework/droidcrate-google.jar", b"/system/framework/services.jar"
def entry(name): return bytes([10, len(name) + 4, 10, len(name)]) + name + bytes([16, 2])
data = open(path, "rb").read()
assert data.count(entry(services)) == 1
open(path, "wb").write(data.replace(entry(services), entry(rule) + entry(services)))
END
fi
mkdir -p "$product"/priv-app/{GmsCore,Phonesky} "$product"/etc/{permissions,sysconfig,default-permissions}
cp -c "$google/apps/$GMS" "$product/priv-app/GmsCore/GmsCore.apk"
cp -c "$google/apps/$STORE" "$product/priv-app/Phonesky/Phonesky.apk"
# Android doesn't unpack the libraries of an app that it comes with
mkdir -p "$product/priv-app/GmsCore/lib/arm64"
unzip -q -j "$product/priv-app/GmsCore/GmsCore.apk" 'lib/arm64-v8a/*' -d "$product/priv-app/GmsCore/lib/arm64"
cp "$google/privapp-permissions-google.xml" "$product/etc/permissions/"
cp "$google/sysconfig-google.xml" "$product/etc/sysconfig/"
# Only permissions that this version knows: Android 10 doesn't start with others
newer='^$'; if (( api < 33 )); then newer+='|POST_NOTIFICATIONS'; fi; if (( api < 31 )); then newer+='|BLUETOOTH_'; fi
if (( api < 29 )); then newer+='|BACKGROUND_LOCATION|ACTIVITY_RECOGNITION'; fi
grep -vE "$newer" "$google/default-permissions-google.xml" > "$product/etc/default-permissions/default-permissions-google.xml"
if (( api == 29 )); then mkdir -p "$product/overlay/DroidcrateGoogle"; cp "$phone/droidcrate-google.apk" "$product/overlay/DroidcrateGoogle/"; fi
if (( api < 29 )); then
  cp "$phone/droidcrate-google.apk" system/vendor/overlay/
  # Android 7 doesn't know such lists of permissions. So this gives them once, right after the start.
  { echo "# Once for each device: the folder goes when Google Play services are switched off"
    echo "[ -e /data/data/com.google.android.gms/droidcrate-permissions ] && exit"
    sed -nE 's/.*exception package="([^"]*)".*/app=\1/p; s/.*permission name="([^"]*)".*/pm grant $app \1/p' "$product/etc/default-permissions/default-permissions-google.xml"
    echo "echo > /data/data/com.google.android.gms/droidcrate-permissions"; } > system/etc/droidcrate-google.sh
  printf '%s\n' "service droidcrate-gms /system/bin/sh /system/etc/droidcrate-google.sh" "    class late_start" "    disabled" "    oneshot" "    seclabel u:r:su:s0" "" \
    "on property:sys.boot_completed=1" "    start droidcrate-gms" > system/etc/init/droidcrate-google.rc
fi
cp "$google/microg.xml" system/etc/    # microG looks here on all versions, and on its own partition only where Android tells it which that is
# Another fingerprint: so Android takes switching for an update of itself, and looks at its apps and their permissions again
other='s|/[^/:]+:userdebug|/google:userdebug|'
if (( api >= 31 )); then sed -i '' -E "/^ro\.product\.build\.fingerprint=/$other" "$product/etc/build.prop"
elif (( api < 29 )); then sed -i '' -E "/^ro\.build\.fingerprint=/$other" system/build.prop
else sed -n 's/^ro\.system\.build\.fingerprint=/ro.build.fingerprint=/p' system/build.prop | sed -E "$other" > fingerprint.tmp; cat fingerprint.tmp >> system/build.prop; rm fingerprint.tmp; fi
cd ..
$compile "$new.tmp"
if [[ -e "$new" ]]; then mv "$new" "$new.old"; fi
mv "$new.tmp" "$new"
rm -rf "$new.old"
echo "$want" > "$new.ready"
echo "Google Play services: ready"
