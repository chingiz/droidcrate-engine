#!/bin/bash
# Development only: make droidcrate-tools.jar from the Java files here, and droidcrate-nowait.so. Needs the Android SDK
# and NDK, and Android Studio's Java.
set -euo pipefail
cd "$(dirname "$0")"
sdk="${ANDROID_HOME:-$HOME/Library/Android/sdk}" out="$PWD/../build/tools"
export JAVA_HOME="${JAVA_HOME:-/Applications/Android Studio.app/Contents/jbr/Contents/Home}"
tools="$(ls -d "$sdk"/build-tools/* | sort -V | tail -1)" android="$(ls -d "$sdk"/platforms/android-*/android.jar | sort -V | tail -1)"
mkdir -p "$out"
"$JAVA_HOME/bin/javac" --release 8 -nowarn -cp "$android" -d "$out" *.java 2>&1 | { grep -v "^warning\|^Note\|^[0-9] warning" || true; }
"$tools/d8" --release --min-api 24 --lib "$android" --output "$out" "$out"/droidcrate/*.class
touch -t 200801010000 "$out/classes.dex"
(cd "$out" && zip -q -X new.jar classes.dex && mv new.jar "$OLDPWD/droidcrate-tools.jar")
ls -l droidcrate-tools.jar
bin="${ANDROID_NDK_HOME:-/opt/homebrew/share/android-ndk}/toolchains/llvm/prebuilt/darwin-x86_64/bin"
"$bin/aarch64-linux-android31-clang" -Os -shared -s -nostartfiles -Wl,-z,max-page-size=16384 -Wl,-soname,droidcrate-nowait.so -o droidcrate-nowait.so nowait.c -lbinder_ndk
ls -l droidcrate-nowait.so
