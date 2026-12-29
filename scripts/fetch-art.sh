#!/bin/bash
# Development only: download the source of Android's runtime (ART) and the headers it includes, about
# 45 MB, from Google's public Android repositories (never committed).
#   scripts/fetch-art.sh       for Android 15, into art-src/. The tag is the one that rootfs-35/ was built from (AE3A.240806.019).
#   scripts/fetch-art.sh 36    for Android 16, into art-src-36/. Google's image (BE2A.250530.026) is from the same months as this tag.
#   scripts/fetch-art.sh 30    for Android 11, into art-src-30/
#   scripts/fetch-art.sh 29    for Android 10, into art-src-29/
#   scripts/fetch-art.sh 24    for Android 7.0, into art-src-24/
set -euo pipefail
cd "$(dirname "$0")/.."
case "${1:-35}" in
  35) TAG=android-15.0.0_r1 src=art-src patch=art/droidcrate.patch ;;
  36) TAG=android-16.0.0_r1 src=art-src-36 patch=art/36/droidcrate.patch ;;
  30) TAG=android-11.0.0_r40 src=art-src-30 patch=art/30/droidcrate.patch ;;
  29) TAG=android-10.0.0_r2 src=art-src-29 patch=art/29/droidcrate.patch ;;
  24) TAG=android-7.0.0_r36 src=art-src-24 patch=art/24/droidcrate.patch ;;
  *) echo "no runtime of ours for API $1" >&2; exit 1 ;;
esac
[[ -e "$src" ]] && { echo "$src/ already exists; move it away first" >&2; exit 1; }
mkdir "$src.tmp"
get() {  # get PROJECT FOLDER...
  local project="$1" dir; shift
  for dir in "$@"; do
    mkdir -p "$src.tmp/$project/$dir"
    curl -fsSL --retry 5 --retry-delay 10 -m 120 "https://android.googlesource.com/platform/$project/+archive/refs/tags/$TAG/$dir.tar.gz" \
      | tar -xz -f - -C "$src.tmp/$project/$dir" --exclude testdata || { echo "failed: $project/$dir" >&2; return 1; }
  done
}
one() {  # one PROJECT FOLDER FILE...
  local project="$1" dir="$2" f; shift 2
  mkdir -p "$src.tmp/$project/$dir"
  for f in "$@"; do
    curl -fsSL --retry 5 --retry-delay 20 -m 60 "https://android.googlesource.com/platform/$project/+/refs/tags/$TAG/$dir/$f?format=TEXT" | base64 -d > "$src.tmp/$project/$dir/$f"
  done
}
whole() {  # whole PROJECT
  mkdir -p "$src.tmp/$1"
  curl -fsSL --retry 5 --retry-delay 20 -m 60 "https://android.googlesource.com/platform/$1/+archive/refs/tags/$TAG.tar.gz" | tar -xz -f - -C "$src.tmp/$1" --exclude testdata
}
pids=()
if [[ "$src" == art-src-24 ]]; then
get art runtime & pids+=($!)
get art compiler dex2oat sigchainlib & pids+=($!)
get art cmdline dalvikvm disassembler patchoat oatdump profman build tools & pids+=($!)
{ get external/vixl src; get external/lz4 lib; get external/lzma C; get libnativehelper include; } & pids+=($!)
{ get system/core include base libnativeloader libnativebridge libziparchive libbacktrace; get bionic libc/private; } & pids+=($!)
for p in "${pids[@]}"; do wait "$p"; done
whole external/dlmalloc
one libcore ojluni/src/main/native jvm.h jvm_md.h classfile_constants.h
elif [[ "$src" == art-src-29 || "$src" == art-src-30 ]]; then
native=(system/core libnativebridge libnativeloader) newer=(); [[ "$src" == art-src-29 ]] || { native=(art libnativebridge libnativeloader); newer=("get system/core adb/libs" "get external/fmtlib include"); }
get art runtime & pids+=($!)
get art compiler libartbase libdexfile libprofile libelffile cmdline & pids+=($!)
get art dex2oat sigchainlib libartpalette openjdkjvm openjdkjvmti disassembler dalvikvm & pids+=($!)
get art tools build adbconnection dt_fd_forward dexlayout & pids+=($!)
{ get external/vixl src; get "${native[@]}"; } & pids+=($!)
{ get system/core base libziparchive libprocinfo libbacktrace liblog/include libunwindstack/include; } & pids+=($!)
{ get system/core include libcutils/include libutils/include libsystem/include libprocessgroup/include; get libnativehelper include include_jni platform_include header_only_include; } & pids+=($!)
{ get external/lz4 lib; get external/lzma C; get external/cpu_features include; get bionic libc/platform libc/private; } & pids+=($!)
for g in ${newer[@]+"${newer[@]}"}; do $g & pids+=($!); done
for p in "${pids[@]}"; do wait "$p"; done
whole external/dlmalloc
one external/tinyxml2 . tinyxml2.h tinyxml2.cpp
one libcore ojluni/src/main/native jvm.h jvm_md.h classfile_constants.h
else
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
  whole external/dlmalloc; one external/tinyxml2 . tinyxml2.h tinyxml2.cpp; } & pids+=($!)
for p in "${pids[@]}"; do wait "$p"; done
sleep 30   # the server refuses more requests for a moment after a burst
whole system/libziparchive
one art tools generate_operator_out.py
one packages/modules/adb libs/adbconnection/include/adbconnection client.h
one art dt_fd_forward/export fd_transport.h
fi
# Keep Google's version as a commit of a git repository of its own, with our change on top (art/README.md).
git -C "$src.tmp" init -q
git -C "$src.tmp" add -A
git -C "$src.tmp" -c user.name=fetch-art -c user.email=none -c commit.gpgsign=false commit -qm "$TAG, as downloaded"
[[ ! -e "$patch" ]] || git -C "$src.tmp" apply "$PWD/$patch"
mv "$src.tmp" "$src"
du -sh "$src"; find "$src" -type f | wc -l
