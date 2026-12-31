#!/bin/bash
# Development only: start a new Android with microG (rootfs-35-google/ from scripts/google.sh, or of another version) and check Google Play services with
# the app in tests/google: Google's own libraries for location, maps and more, and the connection to Google's push server.
# Needs adb, the Android SDK, Android Studio's Java, Gradle and the internet. Takes half a minute.
#   scripts/test-google.sh [PORT]      API=24: with another version than Android 15
set -uo pipefail
cd "$(dirname "$0")/.."
port="${1:-5668}" serial="127.0.0.1:${1:-5668}" api="${API:-35}"; root="rootfs-$api" build="$PWD/build/test-google" out="$PWD/build/test-google/$api" engine=./build/droidcrate-engine
export JAVA_HOME="${JAVA_HOME:-/Applications/Android Studio.app/Contents/jbr/Contents/Home}" ANDROID_HOME="${ANDROID_HOME:-$HOME/Library/Android/sdk}"
gradle="${GRADLE:-$(ls -d "$HOME"/.gradle/wrapper/dists/gradle-*/*/gradle-*/bin/gradle 2>/dev/null | sort -V | tail -1)}"
within() { perl -e 'alarm shift; exec @ARGV' "$@"; }
sh_() { within 20 adb -s "$serial" shell "$@"; }

make -s && ROOT="$root" scripts/google.sh || exit 1
if [[ -d "$out/a" ]]; then "$engine" stop "$out/a" >/dev/null; fi
rm -rf "$out/a"; mkdir -p "$out/a"
"$engine" boot --root "$root-google" --instance "$out/a" --port "$port" >"$out/boot.log" 2>&1 &
trap '"$engine" stop "$out/a" >/dev/null' EXIT
# (one at a time: several versions may be tested at once)
lockf -k "$build/lock" "$gradle" -q -p tests/google --project-cache-dir "$build/cache" assembleDebug 2>&1 | grep -v "^Note"; [[ "${PIPESTATUS[0]}" == 0 ]] || exit 1

for _ in $(seq 60); do within 5 adb connect "$serial" >/dev/null 2>&1; [[ "$(sh_ getprop sys.boot_completed 2>/dev/null)" == 1 ]] && break; sleep 0.5; done
[[ "$api" != 29 ]] || sleep 3    # an app that is installed before Android 10's backup service is up hangs
within 30 adb -s "$serial" install -r -g "$build/app/outputs/apk/debug/google-debug.apk" >/dev/null || { echo "FAIL  the app can't be installed"; exit 1; }
place="droidcrate-location 52.2297 21.0122"
if (( api >= 31 )); then
  sh_ "appops set com.android.shell android:mock_location allow; cmd location providers add-test-provider gps; cmd location providers set-test-provider-enabled gps true" >/dev/null
  place="cmd location providers set-test-provider-location gps --location 52.2297,21.0122 --accuracy 5"
fi
sh_ "$place" >/dev/null 2>&1    # there has to be a GPS before an app asks for it
sh_ am start -W -n dce.google/.Check >/dev/null
for _ in $(seq 100); do
  sh_ "$place" >/dev/null 2>&1
  sh_ logcat -d -s dcecheck:I -v raw >"$out/log.txt"; grep -q "^done" "$out/log.txt" && break
  [[ -n "$(sh_ pidof dce.google)" ]] || break; sleep 0.4
done
for _ in $(seq 40); do push="$(sh_ logcat -d -s GmsGcmMcsSvc:D)"; [[ "$push" == *"Logged in"* ]] && break; sleep 0.5; done
{ if [[ "$push" == *"Logged in"* ]]; then echo "ok    push: connected to Google's server"; else echo "FAIL  push: not connected to Google's server"; fi
  # Somebody else's package under Google's name: Android has to refuse it, whatever signature it shows to apps
  sed 's/package="[^"]*"//; s/<manifest /<manifest package="com.google.android.gms" /' tests/google/src/main/AndroidManifest.xml | sed '/<activity/d; /<meta-data/d' >"$out/fake.xml"
  tools="$(ls -d "$ANDROID_HOME"/build-tools/* | sort -V | tail -1)"
  "$tools/aapt2" link -o "$out/fake.apk" -I "$(ls -d "$ANDROID_HOME"/platforms/android-*/android.jar | sort -V | tail -1)" --min-sdk-version 24 --target-sdk-version 35 --version-code 999999999 --manifest "$out/fake.xml"
  "$tools/apksigner" sign --ks "$HOME/.android/debug.keystore" --ks-pass pass:android "$out/fake.apk" 2>/dev/null
  if [[ "$(within 30 adb -s "$serial" install -r "$out/fake.apk" 2>&1)" == *INSTALL_FAILED_UPDATE_INCOMPATIBLE* ]]; then echo "ok    a false update of Play services is refused"; else echo "FAIL  a false update of Play services"; fi
} >>"$out/log.txt"
grep "^ok\|^FAIL" "$out/log.txt"
grep -q "^done" "$out/log.txt" || { echo "FAIL  it didn't get to the end"; sh_ logcat -d -b crash | tail -20; }
echo "$(grep -c "^ok" "$out/log.txt") ok, $(grep -c "^FAIL" "$out/log.txt") failed"
if [[ -n "${KEEP:-}" ]]; then trap - EXIT; echo "still running: $out/a on $serial"; fi
grep -q "^done" "$out/log.txt" && ! grep -q "^FAIL" "$out/log.txt"
