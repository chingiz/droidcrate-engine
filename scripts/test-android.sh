#!/bin/bash
# Development only: start a new Android, and check a service with its clients (tests/services.c), and with the app in
# tests/camera shared storage, sound, the internet, colors, the cameras, recording and playing. Needs adb, the Android SDK and NDK, and Android
# Studio's Java. Takes half a minute.
#   scripts/test-android.sh [PORT]
# API=24 tests Android 7 (or ROOT=FOLDER), with what it has.
set -uo pipefail
cd "$(dirname "$0")/.."
port="${1:-5669}" serial="127.0.0.1:${1:-5669}" engine=build/droidcrate-engine
root="${ROOT:-rootfs-${API:-35}}" api="$(sed -n 's/^ro\.build\.version\.sdk=//p' "${ROOT:-rootfs-${API:-35}}/system/build.prop")"
out="$PWD/build/test-android${root#rootfs}"
export JAVA_HOME="${JAVA_HOME:-/Applications/Android Studio.app/Contents/jbr/Contents/Home}"
SDK="${ANDROID_HOME:-$HOME/Library/Android/sdk}"
jar="$(ls -d "$SDK"/platforms/android-*/android.jar | sort -V | tail -1)" tools="$(ls -d "$SDK"/build-tools/* | sort -V | tail -1)"
clang="${ANDROID_NDK_HOME:-/opt/homebrew/share/android-ndk}/toolchains/llvm/prebuilt/darwin-x86_64/bin/aarch64-linux-android35-clang"
within() { perl -e 'alarm shift; exec @ARGV' "$@"; }
sh_() { within 20 adb -s "$serial" shell "$@"; }

make -s || exit 1
if [[ -d "$out/a" ]]; then "$engine" stop "$out/a" >/dev/null; fi
rm -rf "$out"; mkdir -p "$out/classes" "$out/a" "$out/ca"
# An authority that Android has to trust besides its own
"$JAVA_HOME/bin/keytool" -genkeypair -keystore "$out/ca.key" -storepass testtest -alias ca -keyalg RSA -dname CN=authority -ext bc=ca:true >/dev/null 2>&1
"$JAVA_HOME/bin/keytool" -exportcert -rfc -keystore "$out/ca.key" -storepass testtest -alias ca 2>/dev/null >"$out/ca.pem"
authority="$(/usr/bin/openssl x509 -in "$out/ca.pem" -noout -subject_hash_old).0"; cp "$out/ca.pem" "$out/ca/$authority"
# Not allowed to ask DNS servers itself, as on some VPNs: names have to come from macOS (src/names.c).
sandbox-exec -p '(version 1)(allow default)(deny network-outbound (remote ip "*:53"))' \
  "$engine" boot --instance "$out/a" --root "$root" --port "$port" --certificates "$out/ca" >"$out/boot.log" 2>&1 &
trap '"$engine" stop "$out/a" >/dev/null' EXIT

"$JAVA_HOME/bin/javac" --release 17 -nowarn -cp "$jar" -d "$out/classes" tests/camera/*.java 2>&1 | grep -v "^Note"
"$tools/d8" --min-api 24 --lib "$jar" --output "$out" "$out"/classes/dce/camera/*.class || exit 1
"$tools/aapt2" link -o "$out/test.apk" -I "$jar" --manifest tests/camera/AndroidManifest.xml || exit 1
(cd "$out" && zip -q test.apk classes.dex)
"$JAVA_HOME/bin/keytool" -genkeypair -keystore "$out/key" -storepass testtest -alias a -keyalg RSA -dname CN=test >/dev/null 2>&1
"$tools/apksigner" sign --ks "$out/key" --ks-pass pass:testtest "$out/test.apk" 2>/dev/null || exit 1

cp tests/services.sh "$out/services.sh"
services="$api"; (( api >= 35 )) || services=""    # tests/services.c needs calls that older versions don't have
[[ -z "$services" ]] || "$clang" -O2 -Wno-unused-result -Wl,-z,max-page-size=16384 -o "$out/services" tests/services.c -lbinder_ndk 2>/dev/null || exit 1

for _ in $(seq 60); do within 5 adb connect "$serial" >/dev/null 2>&1; [[ "$(sh_ getprop sys.boot_completed 2>/dev/null)" == 1 ]] && break; sleep 0.5; done
for _ in $(seq 20); do sh_ sm list-volumes all 2>/dev/null | grep -q "emulated.* mounted" && break; sleep 0.5; done
# An app that is installed before Android 10's backup service runs waits for it forever
[[ "${API:-35}" != 29 ]] || for _ in $(seq 20); do [[ -n "$(sh_ dumpsys backup)" ]] && break; sleep 0.5; done
within 30 adb -s "$serial" install -r -g "$out/test.apk" >/dev/null || { echo "FAIL  the app can't be installed"; exit 1; }
if [[ -n "$services" ]]; then
  within 20 adb -s "$serial" push -q "$out/services" "$out/services.sh" /data/local/tmp/
  sh_ sh /data/local/tmp/services.sh /data/local/tmp/services > "$out/services.txt" 2>&1 &
fi
sh_ am start -W -n dce.camera/.Check >/dev/null
for _ in $(seq 60); do sh_ logcat -d -s dcecheck:I -v raw >"$out/log.txt"; grep -q "^done" "$out/log.txt" && break; sleep 0.5; done
grep -v "^-----\|^done" "$out/log.txt"
grep -q "^done" "$out/log.txt" || { echo "FAIL  it didn't get to the end"; sh_ logcat -d -b crash | tail -20; }
if [[ -z "$services" ]]; then true
elif diff tests/expected/services.txt "$out/services.txt" >"$out/services.diff"; then echo "ok    a service and its clients"
else echo "FAIL  a service and its clients"; head -20 "$out/services.diff"; fi | tee -a "$out/log.txt"
lists=/system/etc/security/cacerts; (( api < 34 )) || lists="$lists /apex/com.android.conscrypt/cacerts"
if [[ "$(sh_ "for d in $lists; do cmp \$d/$authority - </dev/null 2>&1 | grep -c EOF; ls \$d | wc -l; done" | tr -d ' ' | sort -u | wc -l)" -eq 2 ]] \
  && [[ "$(sh_ "ls /system/etc/security/cacerts | wc -l")" -eq $(($(ls "$root"/system/etc/security/cacerts | wc -l) + 1)) ]]; then echo "ok    an authority besides Android's own"
else echo "FAIL  an authority besides Android's own"; fi | tee -a "$out/log.txt"
pages="" bad=""    # Android's Settings asks for more of the phone than any app
for page in "" DISPLAY_ INTERNAL_STORAGE_ APPLICATION_ SOUND_ LOCATION_SOURCE_ DEVICE_INFO_ DATE_; do
  pages="$pages am start -a android.settings.${page}SETTINGS >/dev/null; sleep 1.2;"
done
bad="$(sh_ "logcat -b crash -c; $pages input keyevent 3; logcat -d -b crash" | grep -v "^-----")"
if [[ -z "$bad" ]]; then echo "ok    pages of Settings"; else echo "FAIL  pages of Settings"; head -8 <<<"$bad"; fi | tee -a "$out/log.txt"
echo "$(grep -c "^ok" "$out/log.txt") ok, $(grep -c "^FAIL" "$out/log.txt") failed"
grep -q "^done" "$out/log.txt" && ! grep -q "^FAIL" "$out/log.txt"
