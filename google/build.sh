#!/bin/bash
# Make versions/N/droidcrate-google.jar: the rule that lets microG stand in for Google Play services (GoogleSignature.java),
# and the one class of Android's server that asks for it (Patch.java). Android loads it before services.jar.
# Needs the Android SDK, Android Studio (its Java, and dexlib2 to write the class) and that version's files:
#   google/build.sh ROOT      (default: rootfs-35)
set -euo pipefail
cd "$(dirname "$0")"
root="$PWD/../${1:-rootfs-35}"
api="$(sed -n 's/^ro\.build\.version\.sdk=//p' "$root/system/build.prop")"
jar="$PWD/../versions/$api/droidcrate-google.jar"
studio="/Applications/Android Studio.app/Contents" sdk="${ANDROID_HOME:-$HOME/Library/Android/sdk}" out="$PWD/../build/google"
export JAVA_HOME="${JAVA_HOME:-$studio/jbr/Contents/Home}"
tools="$(ls -d "$sdk"/build-tools/* | sort -V | tail -1)" android="$(ls -d "$sdk"/platforms/android-*/android.jar | sort -V | tail -1)"
rm -rf "$out"; mkdir -p "$out/classes"
services="$root/system/framework/services.jar"
if (( api < 29 )); then    # Android 7's jar is empty: only the compiled file has the code
  python3 -I ../scripts/get-dex.py "$out/dex" "$root/system/framework/oat/arm64/services.odex.orig"
  services="$out/dex/system/framework/services.jar"
fi
"$JAVA_HOME/bin/java" -cp "$(printf '%s:' "$studio"/plugins/android/lib/smali-*.jar "$studio"/lib/*guava*.jar)" Patch.java "$api" "$services" "$out/info.dex"
"$JAVA_HOME/bin/javac" --release 17 -Xlint:-deprecation -nowarn -cp "$android" -d "$out/classes" GoogleSignature.java 2>&1 | { grep -v "^Note" || true; }
find "$out/classes" -name '*.class' -print0 | xargs -0 "$tools/d8" --release --min-api "$api" --lib "$android" --output "$out" "$out/info.dex"
touch -t 200801010000 "$out/classes.dex"
rm -f "$jar"
(cd "$out" && zip -q -X "$jar" classes.dex)
ls -l "$jar"
