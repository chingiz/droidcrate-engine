#!/bin/bash
# Ask whether Google's license for Android's files is accepted, once. Without a question if Android Studio or its tools have
# recorded that already.
#   scripts/license.sh [--accept-license]
set -euo pipefail
cd "$(dirname "$0")/.."
. "versions/${API:-35}/version"
HASH=24333f8a63b6825ea9c5514f83c2829b004d1fee    # what Android's tools record for the license "android-sdk-license"
ours="$HOME/Library/Application Support/droidcrate-engine"
for sdk in "$ours" "${ANDROID_HOME:-$HOME/Library/Android/sdk}/licenses" "$HOME/Library/Android/sdk/licenses" /opt/homebrew/share/android-commandlinetools/licenses; do
  if grep -qsx "$HASH" "$sdk/android-sdk-license"; then exit 0; fi
done
echo "Android $RELEASE comes from Google: a download of $DOWNLOAD, then $DISK on disk."
echo "It is under the license of the Android SDK: https://developer.android.com/studio/terms"
if [[ "${1:-}" != --accept-license ]]; then
  if ! { : </dev/tty; } 2>/dev/null; then echo "nobody is here to accept it; if you do, add --accept-license" >&2; exit 1; fi
  while true; do
    printf "Do you accept Google's license? [y = yes, r = read it here, N] " >/dev/tty; read -r answer </dev/tty || answer=""
    case "$answer" in
      y|Y|yes) break ;;
      r|R) curl -fsSL --retry 3 https://dl.google.com/android/repository/sys-img/android/sys-img2-3.xml |
             perl -0ne 'print $1 if /<license id="android-sdk-license"[^>]*>(.*?)<\/license>/s' |
             perl -pe 's/&quot;/"/g; s/&lt;/</g; s/&gt;/>/g; s/&amp;/&/g' | fold -s -w 100 | less || true ;;
      *) echo "not accepted, so nothing was downloaded" >&2; exit 1 ;;
    esac
  done
fi
mkdir -p "$ours"; echo "$HASH" >> "$ours/android-sdk-license"
