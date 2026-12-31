#!/bin/bash
# Development only: start a new Android, and debug an app with C++ code (tests/native) with the NDK's lldb, connected as
# Android Studio does. Then let the app crash and look at Android's report. Needs adb, the Android SDK and NDK, and
# Android Studio (its Java and its lldb-server).
#   scripts/test-lldb.sh [PORT]          API=24 tests Android 7. KEEP=1 leaves Android running
#   LLDB=studio scripts/test-lldb.sh     with Android Studio's own lldb instead of the NDK's (tests/native/dap.py)
set -uo pipefail
cd "$(dirname "$0")/.."
port="${1:-5667}" serial="127.0.0.1:${1:-5667}" engine=build/droidcrate-engine api="${API:-35}" app=dce.cpp
out="$PWD/build/test-lldb-$api${LLDB:+-$LLDB}" studio="/Applications/Android Studio.app/Contents"
export JAVA_HOME="${JAVA_HOME:-$studio/jbr/Contents/Home}"
SDK="${ANDROID_HOME:-$HOME/Library/Android/sdk}"
jar="$(ls -d "$SDK"/platforms/android-*/android.jar | sort -V | tail -1)" tools="$(ls -d "$SDK"/build-tools/* | sort -V | tail -1)"
ndk="${ANDROID_NDK_HOME:-/opt/homebrew/share/android-ndk}/toolchains/llvm/prebuilt/darwin-x86_64/bin"
within() { perl -e 'alarm shift; exec @ARGV' "$@"; }
sh_() { within "${SECS:-20}" adb -s "$serial" shell "$@"; }
failed=0
check() { if grep -Eq -- "$2" "$3"; then echo "ok    $1"; else echo "FAIL  $1"; failed=1; fi; }   # check WHAT PATTERN FILE

make -s || exit 1
[[ ! -d "$out/a" ]] || "$engine" stop "$out/a" >/dev/null
rm -rf "$out"; mkdir -p "$out/classes" "$out/a" "$out/lib/arm64-v8a"
"$engine" boot --instance "$out/a" --root "rootfs-$api" --port "$port" >"$out/boot.log" 2>&1 &
[[ -n "${KEEP:-}" ]] || trap '"$engine" stop "$out/a" >/dev/null' EXIT

"$JAVA_HOME/bin/javac" --release 17 -nowarn -cp "$jar" -d "$out/classes" tests/native/Main.java 2>&1 | grep -v "^Note"
"$tools/d8" --min-api 24 --lib "$jar" --output "$out" "$out"/classes/dce/cpp/*.class || exit 1
"$ndk/aarch64-linux-android24-clang++" -shared -fPIC -g -O0 -fno-omit-frame-pointer -static-libstdc++ -Wl,-z,max-page-size=16384 -Wl,-soname,libcount.so -Wl,--build-id=sha1 \
  -o "$out/lib/arm64-v8a/libcount.so" "$PWD/tests/native/count.cpp" || exit 1
mkdir "$out/symbols"; cp "$out/lib/arm64-v8a/libcount.so" "$out/symbols/"; "$ndk/llvm-strip" --strip-debug "$out/lib/arm64-v8a/libcount.so"
"$tools/aapt2" link -o "$out/test.apk" -I "$jar" --manifest tests/native/AndroidManifest.xml || exit 1
(cd "$out" && zip -q test.apk classes.dex && zip -q -0 test.apk lib/arm64-v8a/libcount.so && "$tools/zipalign" -P 16 4 test.apk aligned.apk)
"$JAVA_HOME/bin/keytool" -genkeypair -keystore "$out/key" -storepass testtest -alias a -keyalg RSA -dname CN=test >/dev/null 2>&1
"$tools/apksigner" sign --ks "$out/key" --ks-pass pass:testtest "$out/aligned.apk" 2>/dev/null || exit 1

for _ in $(seq 60); do within 5 adb connect "$serial" >/dev/null 2>&1; [[ "$(sh_ getprop sys.boot_completed 2>/dev/null)" == 1 ]] && break; sleep 0.5; done
for _ in $(seq 20); do sh_ sm list-volumes all 2>/dev/null | grep -q "emulated.* mounted" && break; sleep 0.5; done
for _ in $(seq 20); do [[ -n "$(sh_ dumpsys backup 2>/dev/null)" ]] && break; sleep 0.5; done
within 30 adb -s "$serial" install -r "$out/aligned.apk" >/dev/null || { echo "FAIL  the app can't be installed"; exit 1; }
sh_ am start -n $app/.Main >/dev/null
for _ in $(seq 20); do pid="$(sh_ pidof $app)"; [[ -n "$pid" ]] && break; sleep 0.3; done
sleep 1

# As Android Studio does it
lldb="$studio/plugins/android-ndk/resources/lldb/android"
within 20 adb -s "$serial" push -q "$lldb/arm64-v8a/lldb-server" "$lldb/start_lldb_server.sh" /data/local/tmp/
dir="$(sh_ run-as $app pwd)"; dir="${dir%$'\r'}"
sh_ "run-as $app mkdir -p $dir/lldb/bin; for f in lldb-server start_lldb_server.sh; do cat /data/local/tmp/\$f | run-as $app sh -c \"cat > $dir/lldb/bin/\$f && chmod 700 $dir/lldb/bin/\$f\"; done"
SECS=120 sh_ "run-as $app $dir/lldb/bin/start_lldb_server.sh $dir/lldb unix-abstract /$app-0 platform.sock 'lldb process:gdb-remote packets:posix ptrace'" >"$out/server.txt" 2>&1 &
sleep 1.5
if [[ "${LLDB:-ndk}" == studio ]]; then
within 170 python3 -I tests/native/dap.py "$studio/plugins/android-ndk/resources/lldb/bin/lldb-dap" "unix-abstract-connect://[$serial]/$app-0/platform.sock" \
  "$pid" "$out/symbols" "$PWD/tests/native/count.cpp" 2>"$out/dap.txt" || failed=1
else
# (The NDK's lldb 21 crashes if it loads libraries in parallel, with any device)
cat >"$out/commands" <<EOF
settings set target.prefer-dynamic-value no-dynamic-values
settings set target.parallel-module-load false
settings append target.exec-search-paths $out/symbols
platform select remote-android
platform connect unix-abstract-connect://[$serial]/$app-0/platform.sock
process handle SIGSEGV SIGBUS -n false -p true -s false
process attach -p $pid
thread list
breakpoint set --file count.cpp --line 13
continue
thread backtrace
frame variable by before c.value c.name
next
frame variable c.value
expression twice(21)
expression before = 1000
thread step-out
breakpoint delete -f
breakpoint set --name twice
continue
thread backtrace -c 3
breakpoint delete -f
disassemble --name twice
process detach
quit
EOF
within 90 "$ndk/lldb.sh" -b -s "$out/commands" >"$out/lldb.txt" 2>&1
check "attach: all threads stop" "garbage 3" "$out/lldb.txt"
check "a breakpoint in C++" "stop reason = breakpoint 1" "$out/lldb.txt"
check "its callers, up to Java" "Java_dce_cpp_Main_count" "$out/lldb.txt"
check "a variable" "^\(int\) by = 2" "$out/lldb.txt"
check "a C++ string" 'c.name = "droidcrate"' "$out/lldb.txt"
check "next line" "stop reason = step over" "$out/lldb.txt"
check "call a function of the app" "^\(int\) .0 = 42" "$out/lldb.txt"
check "change a variable" "^\(int\) .1 = 1000" "$out/lldb.txt"
check "step out" "stop reason = step out" "$out/lldb.txt"
check "a breakpoint at a function" "count.cpp:18" "$out/lldb.txt"
check "leave it" "detached" "$out/lldb.txt"
fi
sh_ logcat -c; sleep 1; sh_ logcat -d -s Count >"$out/count.txt"
check "the app goes on" "count 1[0-9][0-9][0-9]" "$out/count.txt"
[[ "$(sh_ pidof $app)" == "$pid" ]] && echo "ok    it is the same process" || { echo "FAIL  it is the same process"; failed=1; }

if [[ "${LLDB:-ndk}" == studio ]]; then
  within 60 python3 -I tests/native/dap.py "$studio/plugins/android-ndk/resources/lldb/bin/lldb-dap" "unix-abstract-connect://[$serial]/$app-0/platform.sock" \
    "$pid" "$out/symbols" "$PWD/tests/native/count.cpp" stop 2>"$out/dap2.txt" | tail -1 || failed=1
  [[ -z "$(sh_ pidof $app)" ]] && echo "ok    it has ended" || { echo "FAIL  it has ended"; failed=1; }
fi

sh_ "logcat -c; am force-stop $app; am start -n $app/.Main --es crash yes" >/dev/null
for _ in $(seq 30); do sh_ logcat -d >"$out/log.txt"; grep -q "count.cpp\|#0[34] pc.*libcount\|F DEBUG.*Java_dce" "$out/log.txt" && break; sleep 0.5; done
check "a crash report" "DEBUG *: signal 11 \(SIGSEGV\), code 1 \(SEGV_MAPERR\)" "$out/log.txt"
callers="Java_dce_cpp_Main_crash"
[[ "$api" == 24 ]] && callers="base.apk \\(offset"  # Android 7 doesn't look for names inside an APK
check "with the callers in C++" "DEBUG *: +#0[2-8] pc .*$callers" "$out/log.txt"
[[ "$api" == 24 ]] || check "and Android's" "DEBUG *: +#0[4-9] pc .*(ArtMethod.*Invoke|art_quick_invoke)" "$out/log.txt"
for _ in $(seq 10); do sh_ "ls -l /data/tombstones/tombstone_00 /data/tombstones/tombstone_01" >"$out/tombstones.txt" 2>&1; grep -q "^-.*tombstone_0" "$out/tombstones.txt" && break; sleep 0.3; done
check "and as a file" "^-.*tombstone_0" "$out/tombstones.txt"
exit $failed
