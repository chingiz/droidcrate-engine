#!/bin/bash
# Development only: download the source of Android's runtime (ART) and the headers it includes, about
# 45 MB, from Google's public Android repositories into ./art-src (never committed).
# The tag is the one that the Android in rootfs/ was built from (BP1A.250505.005.D1).
set -euo pipefail
cd "$(dirname "$0")/.."
TAG=android-15.0.0_r36
[[ -e art-src ]] && { echo "art-src/ already exists; move it away first" >&2; exit 1; }
mkdir art-src.tmp
get() {  # get PROJECT FOLDER...
  local project="$1" dir; shift
  for dir in "$@"; do
    mkdir -p "art-src.tmp/$project/$dir"
    curl -fsSL --retry 3 -m 120 "https://android.googlesource.com/platform/$project/+archive/refs/tags/$TAG/$dir.tar.gz" \
      | tar -xz -f - -C "art-src.tmp/$project/$dir" || { echo "failed: $project/$dir" >&2; return 1; }
  done
}
pids=()
get art runtime & pids+=($!)
get art compiler libartbase libdexfile libprofile libelffile cmdline dalvikvm & pids+=($!)
get art dex2oat sigchainlib libartpalette libnativebridge libnativeloader openjdkjvm openjdkjvmti disassembler & pids+=($!)
get art libarttools odrefresh tools/cpp-define-generator build adbconnection & pids+=($!)
get external/vixl src & pids+=($!)
{ get system/libbase include; get libnativehelper include include_jni include_platform include_platform_header_only header_only_include
  get system/unwinding libunwindstack/include; get system/libprocinfo include; } & pids+=($!)
{ get system/logging liblog/include; get system/core libcutils/include libutils/include libsystem/include libprocessgroup/include
  get external/lz4 lib; get external/lzma C; get external/fmtlib include; } & pids+=($!)
{ get external/cpu_features include; get bionic libc/platform libc/private
  mkdir -p art-src.tmp/external/dlmalloc art-src.tmp/external/tinyxml2
  curl -fsSL -m 60 "https://android.googlesource.com/platform/external/dlmalloc/+archive/refs/tags/$TAG.tar.gz" | tar -xz -f - -C art-src.tmp/external/dlmalloc
  for f in tinyxml2.h tinyxml2.cpp; do
    curl -fsSL -m 60 "https://android.googlesource.com/platform/external/tinyxml2/+/refs/tags/$TAG/$f?format=TEXT" | base64 -d > "art-src.tmp/external/tinyxml2/$f"
  done; } & pids+=($!)
for p in "${pids[@]}"; do wait "$p"; done
sleep 30   # the server refuses more requests for a moment after a burst
mkdir -p art-src.tmp/system/libziparchive
curl -fsSL --retry 5 --retry-delay 20 -m 60 "https://android.googlesource.com/platform/system/libziparchive/+archive/refs/tags/$TAG.tar.gz" | tar -xz -f - -C art-src.tmp/system/libziparchive --exclude testdata
curl -fsSL --retry 5 --retry-delay 20 -m 60 "https://android.googlesource.com/platform/art/+/refs/tags/$TAG/tools/generate_operator_out.py?format=TEXT" | base64 -d > art-src.tmp/art/tools/generate_operator_out.py
one() {  # one PROJECT FOLDER FILE
  mkdir -p "art-src.tmp/$1/$2"
  curl -fsSL --retry 5 --retry-delay 20 -m 60 "https://android.googlesource.com/platform/$1/+/refs/tags/$TAG/$2/$3?format=TEXT" | base64 -d > "art-src.tmp/$1/$2/$3"
}
one packages/modules/adb libs/adbconnection/include/adbconnection client.h
one art dt_fd_forward/export fd_transport.h
# Keep Google's version as a commit of a git repository of its own, with our change on top (art/README.md).
git -C art-src.tmp init -q
git -C art-src.tmp add -A
git -C art-src.tmp -c user.name=fetch-art -c user.email=none -c commit.gpgsign=false commit -qm "$TAG, as downloaded"
git -C art-src.tmp apply "$PWD/art/droidcrate.patch"
mv art-src.tmp art-src
du -sh art-src; find art-src -type f | wc -l
