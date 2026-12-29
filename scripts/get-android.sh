#!/bin/bash
# Get Android itself: download the system image that Google publishes for its emulator and unpack it into rootfs-35/, or for
# another version rootfs-$API/. It is Google's and others' work under their own licenses, so these folders are never committed.
#   API=N scripts/get-android.sh [--accept-license] [FILE]       FILE: the same zip, downloaded in some other way
set -euo pipefail
cd "$(dirname "$0")/.."
API="${API:-35}"; . "versions/$API/version"
root="rootfs-$API"
[[ -e "$root" ]] && { echo "$root/ already exists; move it away first" >&2; exit 1; }
license=""; if [[ "${1:-}" == --accept-license ]]; then license="$1"; shift; fi
file="${1:-$IMAGE}"
if [[ -n "${RUNTIME_OF:-}" && ! -e "rootfs-$RUNTIME_OF" ]]; then
  (. "versions/$RUNTIME_OF/version"; echo "Android $(. "versions/$API/version"; echo "$RELEASE") runs with the newer runtime of Android $RELEASE, so that one is needed, too ($DOWNLOAD)")
  API=$RUNTIME_OF scripts/get-android.sh $license
fi
free="$(df -g . | awk 'NR == 2 { print $4 }')"
(( free >= 6 )) || { echo "this needs 6 GB of free space for a moment, and there are $free" >&2; exit 1; }

if [[ $# == 0 && "$(stat -f %z "$file" 2>/dev/null)" != "$SIZE" ]]; then
  API=$API scripts/license.sh $license
  echo "downloading Android $RELEASE from Google ($DOWNLOAD, only once)"
  echo "if this is interrupted, run it again and it continues"
  curl -fL --retry 3 --progress-bar -C - -o "$file" "https://dl.google.com/android/repository/sys-img/android/$IMAGE" ||
    { echo "the download stopped; run this again to continue it" >&2; exit 1; }
fi
if [[ "$(shasum -a 256 < "$file" | cut -d' ' -f1)" != "$SHA256" ]]; then
  [[ $# != 0 ]] || rm -f "$file"
  echo "that isn't the expected file (its checksum differs)" >&2; exit 1
fi

echo "unpacking Android's files"
trap 'rm -rf "$root.img"' EXIT
rm -rf "$root.tmp" "$root.img"; mkdir "$root.img"
if (( API < 29 )); then    # two images: the top folder, which the phone starts from, and /system
  unzip -qj "$file" "*/ramdisk.img" "*/system.img" -d "$root.img"
  python3 -I scripts/unpack.py --ramdisk "$root.img/ramdisk.img" "$root.tmp"
  rmdir "$root.tmp/system"
  python3 -I scripts/unpack.py --image "$root.img/system.img" "$root.tmp/system"
else                       # all of Android's partitions are in one
  unzip -qj "$file" "*/system.img" -d "$root.img"
  python3 -I scripts/unpack.py --super "$root.img/system.img" "$root.tmp"
fi
rm -rf "$root.img"
find "$root.tmp" -type d ! -perm -700 -exec chmod u+rwx {} +
API=$API "versions/${LIKE:-$API}/trim.sh" "$root.tmp"
mkdir -p "$root.tmp/data/local/tmp"
if (( API >= 29 )); then
  # Android mounts its packages of system files when it starts. Here each one becomes a plain folder.
  rmdir "$root.tmp/apex"
  shopt -s nullglob
  python3 -I scripts/unpack.py "$root.tmp/apex" "$root.tmp"/system/apex/*.*apex "$root.tmp"/system/apex/*/ "$root.tmp"/vendor/apex/*.apex
  if [[ -n "${RUNTIME_OF:-}" ]]; then
    # Android's runtime is a package that Google updates on phones since Android 12. So this version gets a newer one, too:
    # that of Android 15, which ours is made from.
    rm -rf "$root.tmp/apex/com.android.art"
    for f in apex/com.android.art system/apex/com.android.art.apex; do cp -Rc "rootfs-$RUNTIME_OF/$f" "$root.tmp/$f"; done
    info='/moduleName="com.android.art"/' list=apex/apex-info-list.xml
    sed -i '' -E "${info}s/versionCode=\"[0-9]+\"/$(sed -nE "${info}s/.*(versionCode=\"[0-9]+\").*/\1/p" "rootfs-$RUNTIME_OF/$list")/" "$root.tmp/$list"
  fi
  # Android writes its linker's settings when it starts. Programs that run without a started Android, such as the
  # compiler in precompile.py, need them too.
  if (( API < 35 )); then    # what makes them asks a started Android for its version
    for f in . com.android.art; do
      mkdir -p "$root.tmp/linkerconfig/$f"
      printf '%s\n' 'dir.art = /apex/com.android.art/bin/' '[art]' 'namespace.default.isolated = false' \
        'namespace.default.search.paths = /apex/com.android.art/lib64:/apex/com.android.i18n/lib64:/system/lib64' > "$root.tmp/linkerconfig/$f/ld.config.txt"
    done
  fi
  engine=bin/droidcrate-engine; [[ -x "$engine" ]] || engine=build/droidcrate-engine
  (( API < 35 )) || "$engine" --root "$root.tmp" /apex/com.android.runtime/bin/linkerconfig --target /linkerconfig 2>/dev/null || true
  [[ -s "$root.tmp/linkerconfig/com.android.art/ld.config.txt" ]] || { echo "could not make the linker's settings" >&2; exit 1; }
fi
mv "$root.tmp" "$root"
[[ $# != 0 ]] || rm -f "$file"
