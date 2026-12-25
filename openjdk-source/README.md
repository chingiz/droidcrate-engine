# Source of libopenjdkjvm.so and libopenjdkjvmti.so

These two libraries are parts of Android's runtime that implement OpenJDK interfaces. They are under the GNU General
Public License, version 2, with the Classpath exception: `LICENSE.txt`. This folder is their complete source, as built
for droidcrate-engine from Android 15 (tag `android-15.0.0_r36`).

- `openjdkjvm/` and `openjdkjvmti/`: the source files. `OpenjdkJvm.cc` was changed in December 2026; the change is in
  `art/droidcrate.patch`.
- `art/droidcrate.patch`: also the changes to the Android headers that they include. Those headers are Apache-2.0.
- `art/stubs/`, `art/Makefile` and `scripts/fetch-art.sh`: what is used to build them, Apache-2.0 too.

To build them you need the Android NDK, and the folder of droidcrate-engine that this one is in, after its setup: they
are linked against the libraries in `art/prebuilt/` and `rootfs/`.

```sh
scripts/fetch-art.sh                  # Android's headers from Google, about 45 MB, with the patch applied
make -C art NDK=/path/to/android-ndk  # writes art/out/
```
