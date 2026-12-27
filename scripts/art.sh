#!/bin/bash
# Run a dex file with ART in the engine, without a boot image.
#   scripts/art.sh FILE.dex CLASS [dalvikvm options...] [-- program arguments...]
# ENGINE_ARGS=--trace shows system calls.
set -euo pipefail
cd "$(dirname "$0")/.."
dex="$1" class="$2" opts=(); shift 2
while [[ $# -gt 0 && "$1" != -- ]]; do opts+=("$1"); shift; done
[[ $# -eq 0 ]] || shift
mkdir -p rootfs-35/data/local/tmp; : > rootfs-35/dev/pmsg0   # Android's log, see scripts/log.sh
app="data/local/tmp/$(basename "$dex")"
cmp -s "$dex" "rootfs-35/$app" || { cp "$dex" "rootfs-35/$app.$$"; mv "rootfs-35/$app.$$" "rootfs-35/$app"; }
A=/apex/com.android.art/javalib J=
for j in $A/core-oj.jar $A/core-libart.jar $A/okhttp.jar $A/bouncycastle.jar $A/apache-xml.jar /apex/com.android.i18n/javalib/core-icu4j.jar /apex/com.android.conscrypt/javalib/conscrypt.jar; do J="$J${J:+:}$j"; done
exec ./build/droidcrate-engine ${ENGINE_ARGS:-} /apex/com.android.art/bin/dalvikvm64 -Ximage:/nonexistent "-Xbootclasspath:$J" "-Xbootclasspath-locations:$J" \
  ${opts[@]+"${opts[@]}"} -cp "/$app" "$class" "$@"
