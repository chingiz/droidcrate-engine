#!/bin/bash
# Put what is ours into rootfs/: the rebuilt ART (Android's runtime), the camera, what Android knows about the phone and its name.
# The files of Android that this replaces are kept next to ours as *.orig.
#   scripts/install-parts.sh FOLDER       art/prebuilt, or build/art/out after building it
set -euo pipefail
from="$(cd "$1" && pwd)"
cd "$(dirname "$0")/.."
camera="$PWD/camera" phone="$PWD/phone"
cd rootfs
put() {   # put FILE TARGET [MODE]
  cp "$1" "$2.new"; chmod "${3:-644}" "$2.new"
  mv "$2.new" "$2"    # a running Android keeps the file it has open
}
for f in "$from"/lib*.so "$from/dex2oat64"; do
  to="apex/com.android.art/lib64/$(basename "$f")"; [[ "$f" == *.so ]] || to="apex/com.android.art/bin/dex2oat64"
  [[ -e "$to.orig" ]] || cp "$to" "$to.orig"
  put "$f" "$to" 755
done
echo "Android's runtime: installed"

put "$camera/droidcrate-camera" system/bin/droidcrate-camera 755
put "$camera/droidcrate_camera.rc" vendor/etc/init/droidcrate_camera.rc
mkdir -p vendor/etc/vintf/manifest vendor/odm/lib64/hw
put "$camera/droidcrate_camera.xml" vendor/etc/vintf/manifest/droidcrate_camera.xml
put "$camera/droidcrate_camera_features.xml" vendor/etc/permissions/droidcrate_camera_features.xml
put "$camera/media_profiles_V1_0.xml" vendor/etc/media_profiles_V1_0.xml
# libhardware looks in /odm (a link to /vendor/odm) before /vendor, so this one loads instead of the image's own
# gralloc and forwards to it. It adds the buffers that a camera needs.
put "$camera/droidcrate-gralloc.so" vendor/odm/lib64/hw/gralloc.redroid.so
echo "camera: installed"

# The phone that the window draws: its screen has round corners, and a held power button opens the power menu
mkdir -p system/product/overlay/DroidcratePhone system/product/overlay/DroidcrateCameraApp system/product/etc/appcompat
put "$phone/droidcrate-phone.apk" system/product/overlay/DroidcratePhone/droidcrate-phone.apk
# Android's camera app: picture at the top, buttons above Android's own (see phone/build.sh)
put "$phone/droidcrate-camera-app.apk" system/product/overlay/DroidcrateCameraApp/droidcrate-camera-app.apk
put "$phone/droidcrate_app_exemptions.xml" system/product/etc/appcompat/compat_framework_overrides.xml

# The image switches off the codecs that Android brings, in favor of others that it doesn't have. 4 is Android's default.
sed -i '' 's/setprop debug.stagefright.ccodec 0/setprop debug.stagefright.ccodec 4/' vendor/etc/init/redroid.common.rc

# Android allows these to its shell user, by group. Here all files belong to the person at the Mac. (run-as itself
# refuses other users.)
chmod o+x system/bin/run-as system/bin/simpleperf_app_runner

# Android Studio shows "MANUFACTURER MODEL"
for f in system/build.prop system/product/etc/build.prop system/system_ext/etc/build.prop vendor/build.prop vendor/odm/etc/build.prop; do
  sed -i '' -E -e '/^ro\.product\.[a-z_]+\.(brand|manufacturer)=/s/=.*/=droidcrate/' -e '/^ro\.product\.[a-z_]+\.model=/s/=.*/=native/' \
    -e '/^ro\.product\.[a-z_]+\.(device|name)=/s/=.*/=droidcrate/' -e '/fingerprint=/s|=redroid/|=droidcrate/|' \
    -e '/^ro\.(build|[a-z_]+\.build)\./s/redroid_arm64_only/droidcrate/g' "$f"
done
