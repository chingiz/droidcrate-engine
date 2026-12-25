#!/bin/bash
# Make the packages that fit Android to the phone that it is in. Only numbers, no code.
# droidcrate-phone.apk, for Android itself:
# - The screen has round corners, so that the clock and the icons keep clear of them. src/frame.c draws the same.
# - Holding the power button opens the power menu. Without this it calls an assistant, and there is none.
# droidcrate-camera-app.apk, for Android's camera app: it is made for short screens. On a long one its bar with the
# button stays small, and the rest is black, above the picture. With this the bar takes the rest.
# Needs aapt2 and apksigner from the Android SDK's build tools, Java, and rootfs/.
set -euo pipefail
cd "$(dirname "$0")"
sdk="${ANDROID_HOME:-$HOME/Library/Android/sdk}" out="$PWD/../build/phone" system="$PWD/../rootfs/system"
tools="$(ls -d "$sdk"/build-tools/* | tail -1)"
export JAVA_HOME="${JAVA_HOME:-/Applications/Android Studio.app/Contents/jbr/Contents/Home}"
rm -rf "$out"; mkdir -p "$out"
"$JAVA_HOME/bin/keytool" -genkeypair -keystore "$out/key" -storepass droidcrate -alias key -keyalg EC -validity 36500 -dname CN=droidcrate 2>/dev/null
values() {   # values NAME QUALIFIER RESOURCES
  mkdir -p "$out/$1/values$2"; echo "<resources>$3</resources>" > "$out/$1/values$2/values.xml"
}
package() {   # package NAME TARGET: from the values
  cat > "$out/$1.xml" <<END
<manifest xmlns:android="http://schemas.android.com/apk/res/android" package="io.github.chingiz.droidcrate.${1//-/_}">
    <application android:hasCode="false" />
    <overlay android:targetPackage="$2" android:isStatic="true" android:priority="1" />
</manifest>
END
  "$tools/aapt2" compile --dir "$out/$1" -o "$out/$1.zip"
  "$tools/aapt2" link -I "$system/framework/framework-res.apk" --manifest "$out/$1.xml" --min-sdk-version 35 --target-sdk-version 35 \
    --version-code 1 --version-name 1 -o "$out/$1.apk" "$out/$1.zip"
  # Android wants a signature, but on its system partition any will do
  "$tools/apksigner" sign --ks "$out/key" --ks-pass pass:droidcrate --min-sdk-version 35 --v4-signing-enabled false --out "droidcrate-$1.apk" "$out/$1.apk"
  ls -l "droidcrate-$1.apk"
}

corners() { echo "<dimen name=\"rounded_corner_radius\">$1dp</dimen><dimen name=\"rounded_corner_content_padding\">$2dp</dimen>"; }
values phone "" "$(corners 40 26)<integer name=\"config_longPressOnPowerBehavior\">1</integer>"    # 26: also the green sign that the camera is on isn't cut
values phone -sw500dp "$(corners 0 0)"      # TV, which is 540 dp high
values phone -sw600dp "$(corners 16 10)"    # tablets and foldables
package phone android

values camera-app "" "<dimen name=\"bottom_bar_height_max\">${BAR:-400}dp</dimen>"
package camera-app com.android.camera2
