#!/bin/bash
# Make a download or a checkout usable: build the engine if its source is here, download Android (694 MB, 2 GB on disk),
# put our parts into it and compile its apps and libraries for them. What is done already is skipped, so run it again
# after an update.
#   scripts/setup.sh [FILE]       FILE: Android's image, if you have it already (see get-android.sh)
set -euo pipefail
cd "$(dirname "$0")/.."
if [[ -f Makefile ]]; then make -s; fi
art=art/prebuilt
if [[ -e build/art/out/dex2oat64 ]]; then art=build/art/out; fi    # one's own build, if there is one
want="$(cat "$art"/lib*.so "$art/dex2oat64" camera/droidcrate* camera/media_profiles_V1_0.xml phone/droidcrate* scripts/install-parts.sh scripts/precompile.py | shasum -a 256)"
if [[ "$(cat rootfs.ready 2>/dev/null)" == "$want" ]]; then echo "Android's files are ready"; exit 0; fi
[[ -e rootfs ]] || ./scripts/get-android.sh "$@"
if [[ -d rootfs/odm && ! -L rootfs/odm ]]; then rmdir rootfs/odm; ln -s /vendor/odm rootfs/odm; fi    # version 0.1.0 made
find rootfs/system rootfs/apex -name '*.box' -exec bash -c 'mv "$1" "${1%.box}.orig"' _ {} \;          # these two differently
./scripts/install-parts.sh "$art"
./scripts/precompile.py all
echo "$want" > rootfs.ready
