#!/bin/bash
# Development only: start a new Android, and check a service with its clients (tests/services.c), and with the app in
# tests/camera shared storage, sound, the internet, colors, the cameras, recording and playing, WebGL and Bluetooth. Needs adb, the Android SDK and NDK, and Android
# Studio's Java. Takes half a minute.
#   scripts/test-android.sh [PORT]
# API=24 tests Android 7 (or ROOT=FOLDER), with what it has. PAGES=4 gives Android 15 or 16 memory pages of 4 KB.
set -uo pipefail
cd "$(dirname "$0")/.."
port="${1:-5669}" serial="127.0.0.1:${1:-5669}" engine=build/droidcrate-engine
root="${ROOT:-rootfs-${API:-35}}" api="$(sed -n 's/^ro\.build\.version\.sdk=//p' "${ROOT:-rootfs-${API:-35}}/system/build.prop")"
usual=4; (( api < 35 )) || usual=16; pages_kb="${PAGES:-$usual}"
out="$PWD/build/test-android${root#rootfs}"; [[ "$pages_kb" == "$usual" ]] || out="$out-${pages_kb}k"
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
  "$engine" boot --instance "$out/a" --root "$root" --port "$port" ${PAGES:+--pages "$PAGES"} --certificates "$out/ca" >"$out/boot.log" 2>&1 &
android=$!
trap '"$engine" stop "$out/a" >/dev/null' EXIT

"$JAVA_HOME/bin/javac" --release 17 -nowarn -cp "$jar" -d "$out/classes" tests/camera/*.java 2>&1 | grep -v "^Note"
"$tools/d8" --min-api 24 --lib "$jar" --output "$out" "$out"/classes/dce/camera/*.class || exit 1
"$tools/aapt2" link -o "$out/test.apk" -I "$jar" --manifest tests/camera/AndroidManifest.xml || exit 1
mkdir -p "$out/assets"; cp tests/webgl.html "$out/assets/"
(cd "$out" && zip -q test.apk classes.dex assets/webgl.html)
"$JAVA_HOME/bin/keytool" -genkeypair -keystore "$out/key" -storepass testtest -alias a -keyalg RSA -dname CN=test >/dev/null 2>&1
"$tools/apksigner" sign --ks "$out/key" --ks-pass pass:testtest "$out/test.apk" 2>/dev/null || exit 1

cp tests/services.sh "$out/services.sh"
services="$api"; (( api >= 35 )) || services=""    # tests/services.c needs calls that older versions don't have
# A class of a running program gets other code, as in apps that Android Studio has installed (from Android 8 on)
if (( api >= 28 )); then
  mkdir -p "$out"/{one,two,other,word}
  sed 's/"before"/"after"/' tests/java/Redefine.java >"$out/other/Redefine.java"
  "$JAVA_HOME/bin/javac" --release 17 -d "$out/one" tests/java/Redefine.java && "$JAVA_HOME/bin/javac" --release 17 -d "$out/two" "$out/other/Redefine.java" \
    && "$tools/d8" --min-api 24 --lib "$jar" --output "$out/redefine.jar" "$out"/one/*.class && "$tools/d8" --min-api 24 --lib "$jar" --output "$out/word" "$out/two/Word.class" \
    && "$clang" -shared -fPIC -O2 -Wl,-z,max-page-size=16384 -Iopenjdk-source/openjdkjvmti/include -o "$out/redefine.so" tests/redefine.c || exit 1
fi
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
if (( api >= 31 )); then
  if [[ "$(sh_ 'settings get global bluetooth_on; dumpsys bluetooth_manager | grep -c "enabled: false"')" == $'0\n1' ]]; then echo "ok    bluetooth is off at first"
  else echo "FAIL  bluetooth is off at first"; fi | tee -a "$out/first.txt"
  sh_ svc bluetooth enable >/dev/null 2>&1
fi
# Libraries for 4 KB pages, and for 16: a phone with the larger pages loads only the second
for kb in 4 16; do
  "${clang/android35/android24}" -shared -fPIC -O2 -Wl,-z,max-page-size=$((kb * 1024)) -o "$out/pages$kb.so" -x c - <<<'int pages(void) { return 1; }' && within 20 adb -s "$serial" push -q "$out/pages$kb.so" /data/local/tmp/
done
"${clang/android35/android24}" -O2 -Wl,-z,max-page-size=16384 -o "$out/pages" -x c - <<<'#include <dlfcn.h>
#include <stdio.h>
#include <unistd.h>
int main(int n, char **v) { printf("%ld", sysconf(_SC_PAGESIZE) / 1024); while (*++v) printf(" %s", dlopen(*v, RTLD_NOW) ? "yes" : "no"); }' -ldl
within 20 adb -s "$serial" push -q "$out/pages" /data/local/tmp/
said="$(sh_ 'cd /data/local/tmp; chmod 755 pages; ./pages ./pages4.so ./pages16.so 2>/dev/null')" want="4 yes yes"; [[ "$pages_kb" == 4 ]] || want="16 no yes"
if [[ "$said" == "$want" ]]; then echo "ok    pages of $pages_kb KB"; else echo "FAIL  pages of $pages_kb KB: $said"; fi | tee -a "$out/first.txt"
sh_ am start -W -n dce.camera/.Check $( (( api < 31 )) || echo --ez bluetooth true) >/dev/null
for _ in $(seq 60); do sh_ logcat -d -s dcecheck:I -v raw >"$out/log.txt"; grep -q "^done" "$out/log.txt" && break; sleep 0.5; done
grep -v "^-----\|^done" "$out/log.txt"
[[ ! -e "$out/first.txt" ]] || cat "$out/first.txt" >>"$out/log.txt"
grep -q "^done" "$out/log.txt" || { echo "FAIL  it didn't get to the end"; sh_ logcat -d -b crash | tail -20; }
if (( api >= 33 )); then   # otherwise a photo is missing now and then
  lost="$(sh_ 'logcat -d | grep -c "dequeue next output buffer"')"
  if [[ "$lost" == 0 ]]; then echo "ok    no picture is given up for want of memory"; else echo "FAIL  no picture is given up for want of memory: $lost"; fi | tee -a "$out/log.txt"
fi
if [[ -z "$services" ]]; then true
elif diff tests/expected/services.txt "$out/services.txt" >"$out/services.diff"; then echo "ok    a service and its clients"
else echo "FAIL  a service and its clients"; head -20 "$out/services.diff"; fi | tee -a "$out/log.txt"
if (( api >= 28 )); then
  within 20 adb -s "$serial" push -q "$out/redefine.jar" "$out/redefine.so" "$out/word/classes.dex" /data/local/tmp/
  said="$(sh_ 'cd /data/local/tmp; CLASSPATH=$PWD/redefine.jar app_process -Xcompiler-option --debuggable / Redefine $PWD/redefine.so $PWD/classes.dex 2>&1' | tail -1)"
  if [[ "$said" == "before1a after1a" ]]; then echo "ok    a class gets other code while it runs"; else echo "FAIL  a class gets other code while it runs: $said"; fi | tee -a "$out/log.txt"
fi
# Android's report about a crash in native code: a program of its own stops the threads and reads their memory (ptrace)
"${clang/android35/android24}" -O0 -Wl,-z,max-page-size=16384 -o "$out/crash" -x c - <<<'
void third(int *at) { *at = 1; }
void second(int *at) { third(at); }
int main(void) { second(0); return 0; }'
within 20 adb -s "$serial" push -q "$out/crash" /data/local/tmp/
sh_ 'cd /data/local/tmp; logcat -c; chmod 755 crash; ./crash; sleep 0.3; for i in 1 2 3 4 5 6 7 8; do logcat -d | grep -q "DEBUG.*#02" && break; sleep 0.3; done; logcat -d' >"$out/crash.txt" 2>&1
said="$(grep -oE 'DEBUG *: +#0[0-9] pc .*\((third|second|main)\+' "$out/crash.txt" | sed 's/.*(//' | tr -d '\n')"
if [[ "$said" == *third+second+main+ ]]; then echo "ok    a report about a crash, with its callers"; else echo "FAIL  a report about a crash, with its callers: $said"; fi | tee -a "$out/log.txt"
# Android compiles the apps that are used often, by itself, at night. A program of its own does that, with rights of its own
said="$(within 60 adb -s "$serial" shell 'cmd package compile -m speed -f dce.camera' 2>&1 | tr -d '\r' | tail -1)"
if [[ "$said" == Success ]]; then echo "ok    an installed app gets compiled"; else echo "FAIL  an installed app gets compiled: $said"; fi | tee -a "$out/log.txt"
lists=/system/etc/security/cacerts; (( api < 34 )) || lists="$lists /apex/com.android.conscrypt/cacerts"
if [[ "$(sh_ "for d in $lists; do cmp \$d/$authority - </dev/null 2>&1 | grep -c EOF; ls \$d | wc -l; done" | tr -d ' ' | sort -u | wc -l)" -eq 2 ]] \
  && [[ "$(sh_ "ls /system/etc/security/cacerts | wc -l")" -eq $(($(ls "$root"/system/etc/security/cacerts | wc -l) + 1)) ]]; then echo "ok    an authority besides Android's own"
else echo "FAIL  an authority besides Android's own"; fi | tee -a "$out/log.txt"
pages="" bad=""    # Android's Settings asks for more of the phone than any app
for page in "" DISPLAY_ INTERNAL_STORAGE_ APPLICATION_ SOUND_ LOCATION_SOURCE_ DEVICE_INFO_ DATE_; do
  pages="$pages am start -a android.settings.${page}SETTINGS >/dev/null; sleep 1.2;"
done
if (( api >= 31 )); then    # these need Bluetooth
  sh_ settings put global development_settings_enabled 1
  for page in "-a android.settings.ACCESSIBILITY_SETTINGS" "-a android.settings.APPLICATION_DEVELOPMENT_SETTINGS" \
    "-a android.settings.BLUETOOTH_SETTINGS" '-n com.android.settings/.Settings\$ConnectedDeviceDashboardActivity'; do
    pages="$pages am start $page >/dev/null; sleep 1.2;"
  done
fi
bad="$(sh_ "logcat -b crash -c; $pages input keyevent 3; logcat -d -b crash" | grep -v "^-----")"
if [[ -z "$bad" ]]; then echo "ok    pages of Settings"; else echo "FAIL  pages of Settings"; head -8 <<<"$bad"; fi | tee -a "$out/log.txt"
# strace, over a new program and a call that a signal interrupts
sh_ 'cd /data/local/tmp; strace -f -o strace.txt sh -c "toybox sleep 0.1; toybox echo word"; cat strace.txt' >"$out/strace.txt" 2>&1
if grep -Eq 'write\(1, "word' "$out/strace.txt" && grep -q "ERESTARTNOHAND" "$out/strace.txt" && ! grep -Eq '^[0-9]+ (execve|wait4)\(.*= [0-9]{10}' "$out/strace.txt"; then echo "ok    strace"
else echo "FAIL  strace"; grep -E "execve|write|wait4" "$out/strace.txt" | head -5; fi | tee -a "$out/log.txt"
# Our wallpaper, behind the home screen: many green points. (Now and then Android 11 starts without its launcher, and then
# the Home key does nothing; droidcrate starts it in that case, too)
sh_ am start -a android.intent.action.MAIN -c android.intent.category.HOME >/dev/null 2>&1
for _ in 1 2 3 4; do
  sleep 0.7; within 20 adb -s "$serial" exec-out screencap >"$out/home.raw"
  green="$(python3 -c '
import sys; d = open(sys.argv[1], "rb").read(); n = 4 * 1080 * 2400; d = d[len(d) - n:]
print(sum(g > 60 and g > 1.4 * r and g > 1.3 * b for r, g, b in zip(d[0::16], d[1::16], d[2::16])) * 4)' "$out/home.raw" 2>/dev/null)"
  [[ "${green:-0}" -lt 30000 ]] || break
done
if [[ "${green:-0}" -ge 30000 ]]; then echo "ok    the wallpaper"; else echo "FAIL  the wallpaper: ${green:-no} green points"; fi | tee -a "$out/log.txt"
sh_ setprop sys.powerctl shutdown,userrequested >/dev/null 2>&1    # "Power off"
for i in $(seq 60); do kill -0 "$android" 2>/dev/null || break; sleep 0.25; done
if (( i == 60 )); then echo "FAIL  power off: it still runs"
else
  for i in $(seq 40); do left="$(pgrep -f "$out/a( |$)" | wc -l)"; (( left )) || break; sleep 0.25; done    # a helper stays for 5 s
  if (( left )); then echo "FAIL  power off: $left programs are left"; else echo "ok    power off"; fi
fi | tee -a "$out/log.txt"
echo "$(grep -c "^ok" "$out/log.txt") ok, $(grep -c "^FAIL" "$out/log.txt") failed"
grep -q "^done" "$out/log.txt" && ! grep -q "^FAIL" "$out/log.txt"
