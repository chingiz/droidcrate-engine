#!/bin/bash
# Development only: run programs and shell commands in the engine, without starting Android, and compare what they say
# with what the same Android 15 said on real Linux (tests/expected, recorded on kernel 6.8).
#   scripts/test.sh [PART...]       PART: commands guest binder sockets services own (default: all)
# All but "commands" need the Android NDK, to compile the programs in tests/.
set -uo pipefail
cd "$(dirname "$0")/.."
NDK="${ANDROID_NDK_HOME:-/opt/homebrew/share/android-ndk}" T=/data/local/tmp out=build/test
within() { perl -e 'alarm shift; exec @ARGV' "$@"; }
engine() { within "$1" ./build/droidcrate-engine "${@:2}" < /dev/null; }
cc() {   # cc PROGRAM SOURCE [OPTION...]
  "$NDK"/toolchains/llvm/prebuilt/darwin-x86_64/bin/aarch64-linux-android35-clang -O2 -Wno-unused-result \
    -Wl,-z,max-page-size=16384 -o "$out/$1" "tests/$2" "${@:3}" && cp "$out/$1" "rootfs$T/test-$1"
}
check() {   # check NAME: compares $out/NAME.txt
  if diff "tests/expected/$1.txt" "$out/$1.txt" > "$out/$1.diff"; then echo "PASS  $1  ($(wc -l < "$out/$1.txt" | tr -d ' ') lines)"
  else echo "FAIL  $1"; head -20 "$out/$1.diff" | cut -c1-200; return 1; fi
}

commands() {
  local n=0 c dir="$out/commands"
  rm -rf "$dir"; mkdir -p "$dir"
  while IFS= read -r c; do
    n=$((n + 1))
    { printf '$ %s\n' "$c"; engine 60 sh -c "exec 2>&1; $c"; echo "exit $?"; } > "$dir/$(printf %02d $n)" 2>&1 &
    ((n % 6 == 0)) && wait   # a few at a time
  done < tests/commands.txt
  wait; cat "$dir"/* > "$out/commands.txt"; check commands
}
guest() { cc guest guest.c && engine 90 $T/test-guest > "$out/guest.txt" 2>&1; check guest; }
binder() { cc binder binder.c && engine 60 $T/test-binder > "$out/binder.txt"; check binder; }
sockets() { cc sockets sockets.c && engine 25 $T/test-sockets > "$out/sockets.txt" 2>&1; check sockets; }
services() {
  cc services services.c -lbinder_ndk && cp tests/services.sh rootfs$T/test-services.sh && cp tests/hwservices.sh rootfs$T/test-hwservices.sh
  engine 60 sh $T/test-services.sh $T/test-services > "$out/services.txt"; check services || return 1
  engine 30 sh $T/test-hwservices.sh 2> /dev/null | grep -v "isn't supported" > "$out/hwservices.txt"; check hwservices
}
own() {   # programs and libraries that make their own system calls
  cc own own.c && cc own.so own.c -DLIB -shared && engine 30 $T/test-own - $T/test-own.so > "$out/own.txt"; check own
}

make -s || exit 1
mkdir -p "$out" "rootfs$T"
[[ $# -gt 0 ]] || set -- commands guest binder sockets services own
failed=0
for part in "$@"; do "$part" || failed=$((failed + 1)); done
rm -f rootfs$T/test-*
((failed == 0))
