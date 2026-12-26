#!/bin/bash
# Make google/droidcrate-google.jar: the rule that lets microG stand in for Google Play services (GoogleSignature.java),
# and the one class of Android's server that asks for it (Patch.java). Android loads it before services.jar.
# Needs the Android SDK, Android Studio (its Java, and dexlib2 to write the class) and rootfs/.
set -euo pipefail
cd "$(dirname "$0")"
studio="/Applications/Android Studio.app/Contents" sdk="${ANDROID_HOME:-$HOME/Library/Android/sdk}" out="$PWD/../build/google"
export JAVA_HOME="${JAVA_HOME:-$studio/jbr/Contents/Home}"
tools="$(ls -d "$sdk"/build-tools/* | sort -V | tail -1)" android="$(ls -d "$sdk"/platforms/android-*/android.jar | sort -V | tail -1)"
rm -rf "$out"; mkdir -p "$out/classes"
"$JAVA_HOME/bin/java" -cp "$(printf '%s:' "$studio"/plugins/android/lib/smali-*.jar "$studio"/lib/*guava*.jar)" Patch.java ../rootfs/system/framework/services.jar "$out/info.dex"
"$JAVA_HOME/bin/javac" --release 17 -Xlint:-deprecation -nowarn -cp "$android" -d "$out/classes" GoogleSignature.java 2>&1 | { grep -v "^Note" || true; }
find "$out/classes" -name '*.class' -print0 | xargs -0 "$tools/d8" --release --min-api 35 --lib "$android" --output "$out" "$out/info.dex"
touch -t 200801010000 "$out/classes.dex"
rm -f droidcrate-google.jar
(cd "$out" && zip -q -X ../../google/droidcrate-google.jar classes.dex)
ls -l droidcrate-google.jar
