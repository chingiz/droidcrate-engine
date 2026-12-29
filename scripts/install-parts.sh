#!/bin/bash
# Put what is ours into Android's files: the rebuilt ART (Android's runtime), and what versions/N/install.sh lists: drivers,
# the camera, what Android knows about the phone. Then its name. Can be repeated.
# The files of the runtime that this replaces are kept next to ours as *.orig.
#   scripts/install-parts.sh [FOLDER]       FOLDER: with the runtime, if it isn't the one in the version's file
set -euo pipefail
cd "$(dirname "$0")/.."
API="${API:-35}"; . "versions/$API/version"
from="$(cd "${1:-$ART}" && pwd)"
top="$PWD" camera="$PWD/camera" phone="$PWD/phone" drivers="$PWD/drivers" tools="$PWD/tools" version="$PWD/versions/${LIKE:-$API}"
cd "${ROOT:-rootfs-$API}"
put() {   # put FILE TARGET [MODE]
  mkdir -p "$(dirname "$2")"
  cp "$1" "$2.new"; chmod "${3:-644}" "$2.new"
  mv "$2.new" "$2"    # a running Android keeps the file it has open
}
runtime=apex/com.android.art; if (( API == 29 )); then runtime=apex/com.android.runtime; elif (( API < 29 )); then runtime=system; fi
for f in "$from"/lib*.so "$from"/dex2oat*; do
  to="$runtime/lib64/$(basename "$f")"; [[ "$f" == *.so ]] || to="$runtime/bin/$(basename "$f")"
  [[ -e "$to.orig" ]] || cp "$to" "$to.orig"
  put "$f" "$to" 755
done
echo "Android's runtime: installed"

. "$version/install.sh"
echo "drivers and settings: installed"

# Android Studio shows "MANUFACTURER MODEL"
for f in system/build.prop default.prop system/etc/prop.default {system/,}{product,system_ext}/build.prop {product,system_ext}/etc/build.prop vendor/build.prop vendor/odm/etc/build.prop; do
  [[ -f "$f" && ! -L "$f" ]] || continue
  sed -i '' -E -e '/^ro\.product\.([a-z_]+\.)?(brand|manufacturer)=/s/=.*/=droidcrate/' -e '/^ro\.product\.([a-z_]+\.)?model=/s/=.*/=native/' \
    -e '/^ro\.product\.([a-z_]+\.)?(device|name)=/s/=.*/=droidcrate/' -e '/fingerprint=/s#=Android/(sdk_phone64_arm64/emu64a|sdk_phone_arm64/(generic|emulator)_arm64|sdk_phone64_arm64/emulator64_arm64)#=droidcrate/droidcrate/droidcrate#' \
    -e '/^ro\.(build|[a-z_]+\.build)\./s/sdk_phone(64)?_arm64|emu64a|(generic|emulator)(64)?_arm64/droidcrate/g' -e '/^ro\.product\.board=/s/=.*/=droidcrate/' "$f"
done
