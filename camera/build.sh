#!/usr/bin/env bash
# Development only: build the cameras' drivers.
#   camera/build.sh old     camera.droidcrate.so, for Android 7 to 12L. Needs only the NDK
#   camera/build.sh         that one, and droidcrate-camera for Android 13 and newer
# The second also needs the SDK and Android 15's camera interfaces in camera/aidl-src, or where DROIDCRATE_AIDL_SRC says.
# They are these folders of https://android.googlesource.com/platform/hardware/interfaces (tag android-15.0.0_r36):
# camera/provider/aidl, camera/device/aidl, camera/common/aidl, camera/metadata/aidl, common/aidl, common/fmq/aidl, graphics/common/aidl
# The results are stripped and committed, so nobody else needs the NDK.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
NDK="${ANDROID_NDK_HOME:-${ANDROID_NDK_ROOT:-/opt/homebrew/share/android-ndk}}"
AIDL_SRC="${DROIDCRATE_AIDL_SRC:-$ROOT/aidl-src}"
SDK="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$HOME/Library/Android/sdk}}"
AIDL="$SDK/build-tools/36.0.0/aidl"
BINDER_INC="$SDK/platforms/android-37.0/optional/libbinder_ndk_cpp"
OUT="${DROIDCRATE_HAL_OUT:-$ROOT/../build/camera}"

[[ -x "$NDK/ndk-build" ]] || { echo "NDK not found at $NDK" >&2; exit 1; }
PREBUILT="$NDK/toolchains/llvm/prebuilt/darwin-x86_64"
mkdir -p "$OUT"
"$PREBUILT/bin/aarch64-linux-android24-clang" -std=c11 -O2 -fPIC -fvisibility=hidden -Wall -Wextra -c -o "$OUT/buffer3.o" "$ROOT/../drivers/buffer.c"
"$PREBUILT/bin/aarch64-linux-android24-clang++" -std=c++20 -O2 -fPIC -fvisibility=hidden -fno-rtti -fno-exceptions -Wall -Wextra -Wno-c99-extensions -Wno-c99-designator \
  -shared -static-libstdc++ -ffunction-sections -fdata-sections -Wl,--gc-sections,--exclude-libs,ALL -Wl,-z,max-page-size=16384 -Wl,--build-id=none -s \
  -o "$ROOT/camera.droidcrate.so" "$ROOT/hal3.cpp" "$OUT/buffer3.o" -llog
echo "built $ROOT/camera.droidcrate.so (Android 7 to 12L)"
[[ "${1:-}" != old ]] || exit 0

[[ -d "$AIDL_SRC/camera/device/aidl" ]] || { echo "camera AIDL not found at $AIDL_SRC" >&2; exit 1; }
[[ -x "$AIDL" ]] || { echo "aidl not found at $AIDL" >&2; exit 1; }

CXX="$PREBUILT/bin/aarch64-linux-android35-clang++"
GEN="$OUT/gen"
rm -rf "$GEN"
mkdir -p "$GEN"

python3 - "$AIDL_SRC" "$OUT/aidl.list" <<'PY'
import os, sys
src, dest = sys.argv[1], sys.argv[2]
roots = [
    "camera/provider/aidl", "camera/device/aidl", "camera/common/aidl",
    "camera/metadata/aidl", "common/aidl", "common/fmq/aidl", "graphics/common/aidl",
]
files = []
for rel in roots:
    base = os.path.join(src, rel)
    for dirpath, _, names in os.walk(base):
        if "/aidl_api/" in dirpath + "/":
            continue
        for name in names:
            if name.endswith(".aidl"):
                files.append(os.path.join(dirpath, name))
open(dest, "w").write("\n".join(files) + "\n")
print(len(files), "aidl files")
PY

# shellcheck disable=SC2046
"$AIDL" --lang=ndk --structured -o "$GEN" -h "$GEN" \
  -I "$AIDL_SRC/camera/provider/aidl" \
  -I "$AIDL_SRC/camera/device/aidl" \
  -I "$AIDL_SRC/camera/common/aidl" \
  -I "$AIDL_SRC/camera/metadata/aidl" \
  -I "$AIDL_SRC/common/aidl" \
  -I "$AIDL_SRC/common/fmq/aidl" \
  -I "$AIDL_SRC/graphics/common/aidl" \
  --stability vintf --version 3 \
  $(cat "$OUT/aidl.list")

mapfile_srcs() {
  python3 - "$GEN" <<'PY'
import os, sys
root = sys.argv[1]
for dirpath, _, names in os.walk(root):
    for name in names:
        if name.endswith(".cpp"):
            print(os.path.join(dirpath, name))
PY
}

rm -rf "$OUT/obj"; mkdir -p "$OUT/obj"
compile() {   # compile FILE: its object is named after its path
  "$CXX" -std=c++17 -fPIC -O2 -Wall -Wextra -Wno-unused-parameter -I"$GEN" -I"$BINDER_INC" \
    -ffile-prefix-map="$SDK"=sdk -ffile-prefix-map="$OUT"=out -ffile-prefix-map="$ROOT"=camera \
    -c -o "$OUT/obj/$(echo "${1#"$OUT/"}" | tr / _).o" "$1"
}
export -f compile; export CXX GEN BINDER_INC SDK OUT ROOT
{ echo "$ROOT/droidcrate_camera.cpp"; mapfile_srcs; } | tr '\n' '\0' \
  | xargs -0 -n 1 -P "$(sysctl -n hw.perflevel0.logicalcpu)" bash -c 'compile "$0"'
"${CXX%++}" -std=c11 -O2 -Wall -Wextra -c -o "$OUT/obj/buffer.o" "$ROOT/../drivers/buffer.c"
"$CXX" -static-libstdc++ -Wl,-z,max-page-size=16384 -o "$ROOT/droidcrate-camera" "$OUT"/obj/*.o -lbinder_ndk -llog
"$PREBUILT/bin/llvm-strip" --strip-all "$ROOT/droidcrate-camera"   # ~2.4 MB -> ~0.5 MB; this copy ships in git
chmod +x "$ROOT/droidcrate-camera"
echo "built $ROOT/droidcrate-camera"
