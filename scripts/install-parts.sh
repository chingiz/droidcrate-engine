#!/bin/bash
# Put what is ours into Android's files: the rebuilt ART (Android's runtime), and what versions/N/install.sh lists: drivers,
# the camera, what Android knows about the phone. Then its name. Can be repeated.
# The files of the runtime that this replaces are kept next to ours as *.orig.
#   scripts/install-parts.sh [FOLDER]       FOLDER: with the runtime, if it isn't the one in the version's file
set -euo pipefail
cd "$(dirname "$0")/.."
API="${API:-35}"; . "versions/$API/version"
from="$(cd "${1:-$ART}" && pwd)"
top="$PWD" camera="$PWD/camera" phone="$PWD/phone" drivers="$PWD/drivers" tools="$PWD/tools" version="$PWD/versions/${LIKE:-$API}"
cd "${ROOT:-rootfs-$API}"
put() {   # put FILE TARGET [MODE]
  mkdir -p "$(dirname "$2")"
  cp "$1" "$2.new"; chmod "${3:-644}" "$2.new"
  mv "$2.new" "$2"    # a running Android keeps the file it has open
}
runtime=apex/com.android.art; if (( API == 29 )); then runtime=apex/com.android.runtime; elif (( API < 29 )); then runtime=system; fi
for f in "$from"/lib*.so "$from"/dex2oat*; do
  to="$runtime/lib64/$(basename "$f")"; [[ "$f" == *.so ]] || to="$runtime/bin/$(basename "$f")"
  [[ -e "$to.orig" ]] || cp "$to" "$to.orig"
  put "$f" "$to" 755
done
echo "Android's runtime: installed"

. "$version/install.sh"
# The cameras of Android 7 to 12L. The driver is the same, and who loads it differs: Android 7's camera service itself, or a
# service between them. Newer versions have another driver, see their install.sh.
if (( API < 33 )); then
  vendor=vendor etc=vendor/etc profiles=media_profiles_V1_0.xml
  if (( API < 29 )); then vendor=system/vendor etc=system/etc profiles=media_profiles.xml; fi
  put "$camera/camera.droidcrate.so" "$vendor/lib64/hw/camera.droidcrate.so"
  put "$camera/droidcrate_camera_features.xml" "$etc/permissions/droidcrate_camera_features.xml"
  put "$camera/media_profiles_V1_0.xml" "$etc/$profiles"
  if (( API >= 29 )); then
    rc=droidcrate_camera_hidl.rc; (( API != 30 )) || rc=droidcrate_camera_hidl_30.rc
    put "$camera/$rc" vendor/etc/init/droidcrate_camera.rc
  fi
  overlay=product/overlay    # Android's camera app: picture at the top, buttons above Android's own (see phone/build.sh)
  if (( API == 29 )); then overlay=system/product/overlay; fi
  if (( API < 29 )); then put "$phone/droidcrate-camera-app.apk" system/vendor/overlay/droidcrate-camera-app.apk
  else put "$phone/droidcrate-camera-app.apk" "$overlay/DroidcrateCameraApp/droidcrate-camera-app.apk"; fi
  if (( API >= 30 )); then put "$camera/droidcrate_camera_hidl.xml" vendor/etc/vintf/manifest/droidcrate_camera.xml
  elif (( API == 29 )) && ! grep -q "camera.provider" vendor/manifest.xml; then    # Android 10 has all in one file
    { sed '/^<\/manifest>/d' vendor/manifest.xml; sed -e 1d "$camera/droidcrate_camera_hidl.xml"; } > vendor/manifest.new
    mv vendor/manifest.new vendor/manifest.xml
  fi
fi
# Bluetooth, from Android 12 on: Google's driver is in all of these images, and src/bluetooth.c plays the chip. Off by
# default. Older versions do without, and nothing of theirs minds.
if (( API >= 31 )); then
  kind=aidl; if (( API < 34 )); then kind=hidl; fi
  put "$phone/droidcrate_bluetooth_$kind.rc" vendor/etc/init/droidcrate_bluetooth.rc
  put "$phone/droidcrate_bluetooth_$kind.xml" vendor/etc/vintf/manifest/droidcrate_bluetooth.xml
  put "$phone/droidcrate_bluetooth.xml" vendor/etc/permissions/droidcrate_bluetooth.xml
  put "$phone/droidcrate-bluetooth.apk" product/overlay/DroidcrateBluetooth/droidcrate-bluetooth.apk
fi
# The wallpaper of a new device, and of one whose owner hasn't chosen another
put "$phone/droidcrate-wallpaper.jpg" system/media/droidcrate-wallpaper.jpg
if (( API < 29 )); then sips -z 2400 1080 system/media/droidcrate-wallpaper.jpg >/dev/null; fi    # Android 7 never makes one smaller
grep -q "^ro.config.wallpaper=" system/build.prop || echo "ro.config.wallpaper=/system/media/droidcrate-wallpaper.jpg" >> system/build.prop
echo "drivers and settings: installed"

# Android Studio shows "MANUFACTURER MODEL"
for f in system/build.prop default.prop system/etc/prop.default {system/,}{product,system_ext}/build.prop {product,system_ext}/etc/build.prop vendor/build.prop vendor/odm/etc/build.prop; do
  [[ -f "$f" && ! -L "$f" ]] || continue
  sed -i '' -E -e '/^ro\.product\.([a-z_]+\.)?(brand|manufacturer)=/s/=.*/=droidcrate/' -e '/^ro\.product\.([a-z_]+\.)?model=/s/=.*/=native/' \
    -e '/^ro\.product\.([a-z_]+\.)?(device|name)=/s/=.*/=droidcrate/' -e '/fingerprint=/s#=Android/(sdk_phone64_arm64/emu64a|sdk_phone_arm64/(generic|emulator)_arm64|sdk_phone64_arm64/emulator64_arm64)#=droidcrate/droidcrate/droidcrate#' \
    -e '/^ro\.(build|[a-z_]+\.build)\./s/sdk_phone(64)?_arm64|emu64a|(generic|emulator)(64)?_arm64/droidcrate/g' -e '/^ro\.product\.board=/s/=.*/=droidcrate/' "$f"
done
