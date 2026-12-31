#!/bin/bash
# Make the download that droidcrate installs: the compiled engine, signed, and what its setup needs.
#   scripts/dist.sh                                      signed only for this Mac, to test it
#   scripts/dist.sh "Developer ID Application: …" PROFILE  signed for everyone, and notarized by Apple.
#                    PROFILE is what `xcrun notarytool store-credentials PROFILE` saved.
set -euo pipefail
cd "$(dirname "$0")/.."
identity="${1:--}" profile="${2:-}" version="$(cat VERSION)"
name="droidcrate-engine-$version" out=build/dist
top="$out/$name"
make >/dev/null
rm -rf build/dist
mkdir -p "$top/bin" "$top/scripts" "$top/art" "$top/camera" "$top/phone" "$top/google" "$top/drivers" "$top/versions" "$top/tools"

stamp=(--timestamp); [[ "$identity" != - ]] || stamp=(--timestamp=none)
for f in droidcrate-engine droidcrate-engine-old; do
  cp "build/$f" "$top/bin/"
  strip -S -x "$top/bin/$f" 2>/dev/null
  codesign --force --sign "$identity" --identifier "$f" --options runtime "${stamp[@]}" --entitlements dist/entitlements.plist "$top/bin/$f"
  codesign --verify --strict "$top/bin/$f"
done
cp -R build/droidcrate.app "$top/bin/"
codesign --force --sign "$identity" --options runtime "${stamp[@]}" --entitlements mac-camera/entitlements.plist "$top/bin/droidcrate.app"
codesign --verify --strict "$top/bin/droidcrate.app"
if [[ -n "$profile" ]]; then
  ditto -c -k "$top/bin" "$out/notarize.zip"
  xcrun notarytool submit "$out/notarize.zip" --keychain-profile "$profile" --wait | tee "$out/notarize.log"
  grep -q "status: Accepted" "$out/notarize.log" || { echo "Apple didn't accept it: xcrun notarytool log ID --keychain-profile $profile" >&2; exit 1; }
  xcrun stapler staple -q "$top/bin/droidcrate.app"    # so that a Mac without internet knows it, too; programs alone can't carry that
fi

cp LICENSE THIRD-PARTY.md VERSION dist/README.md "$top/"
cp scripts/{setup,license,get-android,install-parts,google}.sh scripts/{unpack,precompile,compile-old,get-dex,move-device,server_path}.py "$top/scripts/"
cp -R art/prebuilt "$top/art/"
for v in 24 29 30 36; do mkdir "$top/art/$v"; cp -R "art/$v/prebuilt" "$top/art/$v/"; done
cp -R openjdk-source "$top/"    # the source of the libraries under the GPL has to go out with them
cp camera/LICENSE camera/NOTICE camera/droidcrate-camera camera/*.{so,rc,xml} "$top/camera/"
cp phone/droidcrate* "$top/phone/"
cp google/*.xml "$top/google/"
cp drivers/NOTICE drivers/droidcrate-* drivers/*.so "$top/drivers/"
cp tools/droidcrate* "$top/tools/"
cp -R versions/* "$top/versions/"

if grep -rlE "/Users/[a-z]" "$top" | grep .; then echo "the files above name a folder of this Mac" >&2; exit 1; fi
tar --format ustar --no-xattrs --uid 0 --gid 0 -czf "$out/$name-arm64.tar.gz" -C "$out" "$name"
(cd "$out" && shasum -a 256 "$name-arm64.tar.gz" | tee "$name-arm64.tar.gz.sha256" && du -h "$name-arm64.tar.gz")
