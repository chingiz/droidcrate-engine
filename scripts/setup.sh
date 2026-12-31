#!/bin/bash
# Make a download or a checkout usable: build the engine if its source is here, download a version of Android from Google, put
# our parts into it and compile its apps and libraries for them. What is done already is skipped, so run it again after an
# update.
#   scripts/setup.sh [--api N] [--accept-license] [FILE]
#     --api N   the version: a folder in versions/, 35 (Android 15) if not given
#     FILE      Android's image, if you have it already (see get-android.sh)
set -euo pipefail
cd "$(dirname "$0")/.."
if [[ "${1:-}" == --api ]]; then API="${2:-}"; shift 2; fi
export API="${API:-35}"; root="rootfs-$API"
[[ -f "versions/$API/version" ]] || { echo "there is no Android with API '$API' here, only: $(cd versions && echo *)" >&2; exit 1; }
. "versions/$API/version"
if [[ -f Makefile ]]; then make -s; fi
if [[ -e "$ART_BUILD/libart.so" ]]; then ART="$ART_BUILD"; fi
sum() { cat "$@" | shasum -a 256; }
runtime="$(sum "$ART"/lib*.so "$ART"/dex2oat* scripts/{precompile,compile-old,get-dex}.py)"
all="$(sum <(echo "$runtime") camera/{droidcrate*,*.so,*.xml} phone/droidcrate* tools/droidcrate* drivers/{droidcrate-*,*.so} $(find "versions/${LIKE:-$API}" -type f | sort) scripts/install-parts.sh)"
if [[ "$(cat "$root.ready" 2>/dev/null)" == "$all"$'\n'"$runtime" ]]; then echo "Android $RELEASE: ready"; exit 0; fi
[[ -e "$root" ]] || ./scripts/get-android.sh "$@"
./scripts/install-parts.sh "$ART"
compile=(scripts/precompile.py --root "$root"); if (( API < 29 )); then compile=(scripts/compile-old.py "$root"); fi
if [[ "$(sed -n 2p "$root.ready" 2>/dev/null)" != "$runtime" ]]; then compile+=(all); fi
rm -f "$root.ready"
"${compile[@]}"
printf '%s\n%s\n' "$all" "$runtime" > "$root.ready"
echo "Android $RELEASE: ready"
