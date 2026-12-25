#!/bin/bash
# Get Android itself: download the system image that redroid publishes on Docker Hub (694 MB) and unpack it into
# ./rootfs (about 2 GB). It is Google's and others' work under their own licenses, so rootfs/ is never committed.
# Needs no Docker: an image is a tar file, which the registry gives to anyone who asks.
#   scripts/get-android.sh [FILE]       FILE: the same tar.gz, downloaded in some other way
set -euo pipefail
cd "$(dirname "$0")/.."
REPO=redroid/redroid                # the arm64 layer of 15.0.0_64only-latest on 2026-12-25
LAYER=698f1d07c642a52dec5d3367772fc438cbefdd253b2442da74d653dc135fefbc SIZE=693612895
[[ -e rootfs ]] && { echo "rootfs/ already exists; move it away first" >&2; exit 1; }
file="${1:-android.tar.gz}"

if [[ $# == 0 && "$(stat -f %z "$file" 2>/dev/null)" != "$SIZE" ]]; then
  echo "downloading Android 15's own files from Docker Hub (694 MB, only once; needs no VM and no Docker)"
  echo "if this is interrupted, run it again and it continues"
  token="$(curl -fsSL --retry 3 "https://auth.docker.io/token?service=registry.docker.io&scope=repository:$REPO:pull" |
    sed -n 's/.*"token" *: *"\([^"]*\)".*/\1/p')"
  [[ -n "$token" ]] || { echo "Docker Hub didn't answer (auth.docker.io)" >&2; exit 1; }
  curl -fL --retry 3 --progress-bar -C - -H "Authorization: Bearer $token" -o "$file" \
    "https://registry-1.docker.io/v2/$REPO/blobs/sha256:$LAYER" || { echo "the download stopped; run this again to continue it" >&2; exit 1; }
fi
if [[ "$(shasum -a 256 < "$file" | cut -d' ' -f1)" != "$LAYER" ]]; then
  [[ $# != 0 ]] || rm -f "$file"
  echo "that isn't the expected file (its checksum differs)" >&2; exit 1
fi

echo "unpacking Android's files"
rm -rf rootfs.tmp; mkdir rootfs.tmp
tar -xzf "$file" -C rootfs.tmp --no-same-owner --no-xattrs system vendor init.environ.rc
chmod -R u+rwX rootfs.tmp
# Android mounts its packages of system files when it starts. Here each one becomes a plain folder.
python3 -I scripts/unpack-apex.py rootfs.tmp/apex rootfs.tmp/system/apex/*.apex rootfs.tmp/vendor/apex/*.apex
# the top-level links and folders Android expects
cd rootfs.tmp
ln -s /system/bin bin; ln -s /system/etc etc; ln -s /system/product product; ln -s /system/system_ext system_ext
ln -s /system/bin/init init; ln -s /sys/kernel/debug d; ln -s /storage/self/primary sdcard
ln -s /data/user_de/0/com.android.shell/files/bugreports bugreports; ln -s /vendor/odm odm
mkdir -p vendor/odm data/local/tmp dev linkerconfig proc sys tmp mnt storage config acct cache metadata odm_dlkm oem vendor_dlkm \
  system_dlkm postinstall data_mirror debug_ramdisk second_stage_resources bootstrap-apex
# redroid's input helper for streaming is built for 4 KB pages, and Android restarts when it fails. The window has
# its own input.
rm -f vendor/etc/init/uinputd.rc
# In a container /dev/input would be the host's, so redroid empties it. Here the devices are the window's.
sed -i '' '/rm -rf \/dev\/input/d' vendor/etc/init/redroid.common.rc
# This garbage collector needs a Linux feature that macOS doesn't have (userfaultfd)
sed -i '' 's/ro.dalvik.vm.enable_uffd_gc=true/ro.dalvik.vm.enable_uffd_gc=false/' system/product/etc/build.prop
# The Bluetooth simulator is a debug build that needs fixed addresses below 4 GB, which macOS keeps free.
rm -f vendor/etc/init/android.hardware.bluetooth@1.1-service.sim.rc
perl -0pi -e 's/\s*<hal format="hidl">\s*<name>android.hardware.bluetooth<.*?<\/hal>//s' vendor/etc/vintf/manifest.xml
sed -i '' '/android.hardware.bluetooth/d' vendor/etc/permissions/handheld_core_hardware.xml
cd ..
# Android writes its linker's settings when it starts. Programs that run without a started Android, such as the
# compiler in precompile.py, need them too.
engine=bin/droidcrate-engine; [[ -x "$engine" ]] || engine=build/droidcrate-engine
"$engine" --root rootfs.tmp /apex/com.android.runtime/bin/linkerconfig --target /linkerconfig 2>/dev/null
rm rootfs.tmp/apex/apex-info-list.xml
[[ -s rootfs.tmp/linkerconfig/com.android.art/ld.config.txt ]] || { echo "could not make the linker's settings" >&2; exit 1; }
mv rootfs.tmp rootfs
[[ $# != 0 ]] || rm -f "$file"
