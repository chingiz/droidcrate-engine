#!/bin/bash
# Make the packages that fit Android to the phone that it is in. Only numbers, no code.
# droidcrate-phone.apk, for Android itself:
# - The screen has round corners, so that the clock and the icons keep clear of them. src/frame.c draws the same.
# - Holding the power button opens the power menu. Without this it calls an assistant, and there is none.
# droidcrate-camera-app.apk, for Android's camera app: it is made for short screens. On a long one its bar with the
# button stays small, and the rest is black, above the picture. With this the bar takes the rest.
# droidcrate-ethernet.apk, for older versions of Android itself: Google's images don't expect a phone with a cable, and
# that is what ours looks like. A list in an overlay replaces all of it, so this is Android's own plus one.
# droidcrate-cable.apk, the same for Android 12 and 12L, whose emulator has a cable, but only for itself: apps may use ours.
# droidcrate-lan.apk, both of it, for Android 10 and 11.
# droidcrate-bar.apk, for the status bar of Android 10 to 12L, which has the distance to round corners by itself.
# droidcrate-clock.apk, for the status bar of older versions, which know nothing of round corners: it moves the clock.
# droidcrate-bluetooth.apk, for Android's settings: Bluetooth is off on a new device. Our chip finds nobody, and Android's
# program for it takes memory.
# droidcrate-google.apk, for Android 7 and 10 with Google Play services (scripts/google.sh): they only take places and
# addresses from apps that are signed like Android itself, or like one of this list.
# ONLY=NAME makes just one of them. Needs aapt2 and apksigner from the Android SDK's build tools, Java, and rootfs-35/.
set -euo pipefail
cd "$(dirname "$0")"
sdk="${ANDROID_HOME:-$HOME/Library/Android/sdk}" out="$PWD/../build/phone" system="$PWD/../rootfs-35/system"
tools="$(ls -d "$sdk"/build-tools/* | tail -1)"
export JAVA_HOME="${JAVA_HOME:-/Applications/Android Studio.app/Contents/jbr/Contents/Home}"
rm -rf "$out"; mkdir -p "$out"
"$JAVA_HOME/bin/keytool" -genkeypair -keystore "$out/key" -storepass droidcrate -alias key -keyalg EC -validity 36500 -dname CN=droidcrate 2>/dev/null
values() {   # values NAME QUALIFIER RESOURCES
  mkdir -p "$out/$1/values$2"; echo "<resources>$3</resources>" > "$out/$1/values$2/values.xml"
}
package() {   # package NAME TARGET [API] [PRIORITY]: from the values. Android 7 only takes one of each priority for itself
  [[ "${ONLY:-$1}" == "$1" ]] || return 0
  cat > "$out/$1.xml" <<END
<manifest xmlns:android="http://schemas.android.com/apk/res/android" package="io.github.chingiz.droidcrate.${1//-/_}">
    <application android:hasCode="false" />
    <overlay android:targetPackage="$2" android:isStatic="true" android:priority="${4:-1}" />
</manifest>
END
  "$tools/aapt2" compile --dir "$out/$1" -o "$out/$1.zip"
  "$tools/aapt2" link -I "$system/framework/framework-res.apk" --manifest "$out/$1.xml" --min-sdk-version "${3:-35}" --target-sdk-version 35 \
    --version-code 1 --version-name 1 -o "$out/$1.apk" "$out/$1.zip"
  # Android wants a signature, but on its system partition any will do
  "$tools/apksigner" sign --ks "$out/key" --ks-pass pass:droidcrate --min-sdk-version "${3:-35}" --v4-signing-enabled false --out "droidcrate-$1.apk" "$out/$1.apk"
  ls -l "droidcrate-$1.apk"
}

corners() { echo "<dimen name=\"rounded_corner_radius\">$1dp</dimen><dimen name=\"rounded_corner_content_padding\">$2dp</dimen>"; }
values phone "" "$(corners 40 26)<integer name=\"config_longPressOnPowerBehavior\">1</integer>"    # 26: also the green sign that the camera is on isn't cut
values phone -sw500dp "$(corners 0 0)"      # TV, which is 540 dp high
values phone -sw600dp "$(corners 16 10)"    # tablets and foldables
package phone android 29

values camera-app "" "<dimen name=\"bottom_bar_height_max\">${BAR:-400}dp</dimen>"
package camera-app com.android.camera2 24

items() { local i; for i in "$@"; do echo "<item>$i</item>"; done; }
values ethernet "" "<string-array name=\"networkAttributes\">$(items ethernet,9,9,9,-1,true wifi,1,1,1,-1,true mobile,0,0,0,-1,true mobile_mms,2,0,2,60000,true \
  mobile_supl,3,0,2,60000,true mobile_hipri,5,0,3,60000,true mobile_fota,10,0,2,60000,true mobile_ims,11,0,2,60000,true mobile_cbs,12,0,2,60000,true \
  wifi_p2p,13,1,0,-1,true mobile_ia,14,0,2,-1,true mobile_emergency,15,0,2,-1,true)</string-array><string-array name=\"radioAttributes\">$(items 9,1 1,1 0,1)</string-array>"
package ethernet android 24

# not metered, internet, unrestricted, trusted, no VPN, not roaming, not congested, not suspended, not from an operator
values cable "" "<string-array name=\"config_ethernet_interfaces\">$(items 'eth0;11,12,13,14,15,18,20,21,28;;')</string-array>"
package cable android 31

cable="$(cat "$out/cable/values/values.xml")" cable="${cable#<resources>}"
values lan "" "${cable%</resources>}<string-array name=\"networkAttributes\">$(items ethernet,9,9,9,-1,true wifi,1,1,1,-1,true mobile,0,0,0,-1,true mobile_mms,2,0,2,60000,true \
  mobile_supl,3,0,2,60000,true mobile_dun,4,0,2,60000,true mobile_hipri,5,0,3,60000,true mobile_fota,10,0,2,60000,true mobile_ims,11,0,2,60000,true mobile_cbs,12,0,2,60000,true \
  wifi_p2p,13,1,0,-1,true mobile_ia,14,0,2,-1,true mobile_emergency,15,0,2,-1,true)</string-array><string-array name=\"radioAttributes\">$(items 9,1 1,1 0,1)</string-array>"
package lan android 29

clock() { echo "<dimen name=\"status_bar_clock_end_padding\">$1dp</dimen>"; }    # the bar has 8 dp by itself
values clock "" "$(clock 14)"
values clock -sw500dp "$(clock 0)"
values clock -sw600dp "$(clock 2)"
package clock com.android.systemui 24

padding() { echo "<dimen name=\"rounded_corner_content_padding\">$1dp</dimen>"; }    # as above
values bar "" "$(padding 26)"
values bar -sw500dp "$(padding 0)"
values bar -sw600dp "$(padding 10)"
package bar com.android.systemui 29

values bluetooth "" "<bool name=\"def_bluetooth_on\">false</bool>"
package bluetooth com.android.providers.settings 31

values google "" "<string-array name=\"config_locationProviderPackageNames\">$(items com.google.android.gms com.android.location.fused)</string-array>"
package google android 24 2
