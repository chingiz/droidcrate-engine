#!/bin/bash
# Development only: run programs and shell commands in the engine, without starting Android, and compare what they say
# with what Android 15 said on real Linux (tests/expected, recorded on kernel 6.8; names and checksums of files are those
# of Google's image).
#   scripts/test.sh [PART...]       PART: commands guest binder sockets own tail pages trace x18 (default: all)
# ENGINE=build/droidcrate-engine-old tests the one for Android 7 to 9.
# All but "commands" need the Android NDK, to compile the programs in tests/.
set -uo pipefail
cd "$(dirname "$0")/.."
NDK="${ANDROID_NDK_HOME:-/opt/homebrew/share/android-ndk}" T=/data/local/tmp
[[ "${ENGINE:-}" == *-old ]] && out=build/test-old || out=build/test
within() { perl -e 'alarm shift; exec @ARGV' "$@"; }
ENGINE="${ENGINE:-build/droidcrate-engine}"
engine() { within "$1" "$ENGINE" "${@:2}" < /dev/null; }
cc() {   # cc PROGRAM SOURCE [OPTION...]
  "$NDK"/toolchains/llvm/prebuilt/darwin-x86_64/bin/aarch64-linux-android35-clang -O2 -Wno-unused-result \
    -Wl,-z,max-page-size=16384 -o "$out/$1" "tests/$2" "${@:3}" && cp "$out/$1" "rootfs-35$T/test-$1"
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
own() {   # programs and libraries that make their own system calls
  cc own own.c && cc own.so own.c -DLIB -shared && engine 30 $T/test-own - $T/test-own.so > "$out/own.txt"; check own
}
tail_() {   # the end of a library's code in one page with its data
  cc tail tail.c tests/tail.S -Wl,-z,max-page-size=4096 && cc tail.so tail.c tests/tail.S -DLIB -shared -fPIC -Wl,-z,max-page-size=4096 \
    && engine 30 $T/test-tail $T/test-tail.so > "$out/tail.txt" 2>&1; check tail || return 1
  # The same if the engine can't store its rewritten code
  HOME=/nowhere engine 30 $T/test-tail $T/test-tail.so 2>&1 | diff "$out/tail.txt" - || { echo "FAIL  tail, without a folder for its code"; return 1; }
}
pages() {   # the rules about pages are the same for both sizes. (Only newer versions than Android 7 to 9 can have 16 KB)
  local kb sizes="4 16"; [[ "$ENGINE" != *-old ]] || sizes=4
  cc pages pages.c || return 1
  for kb in $sizes; do engine 20 --pages $kb $T/test-pages $kb > "$out/pages.txt" 2>&1; check pages || return 1; done
}
trace() {   # what debuggers do
  cc trace trace.c tests/trace.S && engine 60 $T/test-trace > "$out/trace.txt"; check trace
}
x18() {   # only the engine for Android 7 to 9 keeps it
  [[ "$ENGINE" == *-old ]] || { echo "SKIP  x18"; return; }
  cc x18 x18.c && engine 40 $T/test-x18 > "$out/x18.txt"; check x18
}

make -s || exit 1
mkdir -p "$out" "rootfs-35$T"
[[ $# -gt 0 ]] || set -- commands guest binder sockets own tail pages trace x18
one() { "${1/#tail/tail_}" > "$out/$1.log" 2>&1 || touch "$out/$1.failed"; rm -f "rootfs-35$T/test-$1"*; }
rm -f "$out"/*.failed
for part in "$@"; do one "$part" & done
wait
for part in "$@"; do grep -v "clobber\|inline-asm\|^ .*|\|warnings\? generated" "$out/$part.log"; done
! ls "$out"/*.failed > /dev/null 2>&1
