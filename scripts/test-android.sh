#!/bin/bash
# Development only: start a new Android, and check shared storage, the cameras, recording and playing with the app in
# tests/camera. Needs adb, the Android SDK and Android Studio's Java. Takes half a minute.
#   scripts/test-android.sh [PORT]
set -uo pipefail
cd "$(dirname "$0")/.."
port="${1:-5669}" serial="127.0.0.1:${1:-5669}" out="$PWD/build/test-android" engine=./build/droidcrate-engine
export JAVA_HOME="${JAVA_HOME:-/Applications/Android Studio.app/Contents/jbr/Contents/Home}"
SDK="${ANDROID_HOME:-$HOME/Library/Android/sdk}"
jar="$(ls -d "$SDK"/platforms/android-*/android.jar | sort -V | tail -1)" tools="$(ls -d "$SDK"/build-tools/* | sort -V | tail -1)"
within() { perl -e 'alarm shift; exec @ARGV' "$@"; }
sh_() { within 20 adb -s "$serial" shell "$@"; }

make -s || exit 1
if [[ -d "$out/a" ]]; then "$engine" stop "$out/a" >/dev/null; fi
rm -rf "$out"; mkdir -p "$out/classes" "$out/a"
"$engine" boot --instance "$out/a" --port "$port" >"$out/boot.log" 2>&1 &
trap '"$engine" stop "$out/a" >/dev/null' EXIT

"$JAVA_HOME/bin/javac" --release 17 -nowarn -cp "$jar" -d "$out/classes" tests/camera/*.java 2>&1 | grep -v "^Note"
"$tools/d8" --min-api 35 --lib "$jar" --output "$out" "$out"/classes/dce/camera/*.class || exit 1
"$tools/aapt2" link -o "$out/test.apk" -I "$jar" --manifest tests/camera/AndroidManifest.xml || exit 1
(cd "$out" && zip -q test.apk classes.dex)
"$JAVA_HOME/bin/keytool" -genkeypair -keystore "$out/key" -storepass testtest -alias a -keyalg RSA -dname CN=test >/dev/null 2>&1
"$tools/apksigner" sign --ks "$out/key" --ks-pass pass:testtest "$out/test.apk" 2>/dev/null || exit 1

for _ in $(seq 60); do within 5 adb connect "$serial" >/dev/null 2>&1; [[ "$(sh_ getprop sys.boot_completed 2>/dev/null)" == 1 ]] && break; sleep 0.5; done
for _ in $(seq 20); do sh_ sm list-volumes all 2>/dev/null | grep -q "emulated;0 mounted" && break; sleep 0.5; done
within 30 adb -s "$serial" install -r -g "$out/test.apk" >/dev/null || { echo "FAIL  the app can't be installed"; exit 1; }
sh_ am start -W -n dce.camera/.Check >/dev/null
for _ in $(seq 60); do sh_ logcat -d -s dcecheck:I -v raw >"$out/log.txt"; grep -q "^done" "$out/log.txt" && break; sleep 0.5; done
grep -v "^-----\|^done" "$out/log.txt"
grep -q "^done" "$out/log.txt" || { echo "FAIL  it didn't get to the end"; sh_ logcat -d -b crash | tail -20; }
echo "$(grep -c "^ok" "$out/log.txt") ok, $(grep -c "^FAIL" "$out/log.txt") failed"
grep -q "^done" "$out/log.txt" && ! grep -q "^FAIL" "$out/log.txt"
