#!/bin/bash
# Development only: tests/java/NAME.java -> build/java/name.dex, with Android Studio's compiler and
# the SDK's d8 (nothing to install).       scripts/java.sh Name...
set -euo pipefail
cd "$(dirname "$0")/.."
export JAVA_HOME="${JAVA_HOME:-/Applications/Android Studio.app/Contents/jbr/Contents/Home}"
SDK="${ANDROID_HOME:-$HOME/Library/Android/sdk}"
JAR="$(ls -d "$SDK"/platforms/android-*/android.jar | sort -V | tail -1)" D8="$(ls -d "$SDK"/build-tools/*/d8 | sort -V | tail -1)"
for n in "$@"; do
  o="build/java/$n"; rm -rf "$o"; mkdir -p "$o"
  "$JAVA_HOME/bin/javac" --release 17 -nowarn -cp "$JAR" -d "$o" "tests/java/$n.java"
  find "$o" -name '*.class' -print0 | xargs -0 "$D8" --min-api 35 --lib "$JAR" --output "$o"
  mv "$o/classes.dex" "build/java/$(echo "$n" | tr '[:upper:]' '[:lower:]').dex"
done
