# Source of libopenjdkjvm.so and libopenjdkjvmti.so

These libraries are parts of Android's runtime that implement OpenJDK interfaces. They are under the GNU General Public
License, version 2, with the Classpath exception: `LICENSE.txt`. This folder is their complete source, as built for
droidcrate-engine from Android 15 (tag `android-15.0.0_r1`), Android 16 (tag `android-16.0.0_r1`), Android 11 (tag
`android-11.0.0_r40`), Android 10 (tag `android-10.0.0_r2`) and Android 7.0 (tag `android-7.0.0_r36`, only the first one).

- `openjdkjvm/` and `openjdkjvmti/`: the source files for Android 15. `OpenjdkJvm.cc` was changed in December 2026; the change is in
  `art/droidcrate.patch`.
- `openjdkjvm-36/`, `openjdkjvmti-36/` and `art/36/droidcrate.patch`: the same for Android 16.
- `art/droidcrate.patch`: also the changes to the Android headers that they include. Those headers are Apache-2.0.
- `art/stubs/`, `art/Makefile` and `scripts/fetch-art.sh`: what is used to build them, Apache-2.0 too.
- `openjdkjvm-30/`, `openjdkjvmti-30/`, `openjdkjvm-29/`, `openjdkjvmti-29/`: the source files for Android 11 and 10. `OpenjdkJvm.cc`
  and `ti_method.cc` were changed in December 2026. `art/30/` has the build file for the whole runtime of both, and with `art/29/` all
  of our changes to it, these two files included. `art/sources.py` reads Android's lists of files for it. Apache-2.0.
- `openjdkjvm-24/`: the source file for Android 7.0, not changed. `art/24/` has what is used to build it: the build file of
  the whole runtime of Android 7.0, and all of our changes to it. Apache-2.0.

To build them you need the Android NDK, and the folder of droidcrate-engine that this one is in, after its setup: they
are linked against the libraries in `art/prebuilt/` and `rootfs-35/`, or `art/36/prebuilt/` and `rootfs-36/`, or `rootfs-30/`, `rootfs-29/`
and `rootfs-24/`.

```sh
scripts/fetch-art.sh                  # Android's headers from Google, about 45 MB, with the patch applied
make -C art NDK=/path/to/android-ndk  # writes art/out/

scripts/fetch-art.sh 36               # the same for Android 16
make -C art API=36 NDK=/path/to/android-ndk  # writes art/out-36/

scripts/fetch-art.sh 30               # the same for Android 11
make -C art/30 NDK=/path/to/android-ndk ROOT=../../../rootfs-30  # writes build/art-30/out/, with the rest of the runtime

scripts/fetch-art.sh 29               # the same for Android 10
make -C art/30 API=29 NDK=/path/to/android-ndk ROOT=../../../rootfs-29  # writes build/art-29/out/

scripts/fetch-art.sh 24               # the same for Android 7.0
make -C art/24 NDK=/path/to/android-ndk ROOT=../../../rootfs-24  # writes build/art-24/out/, with the rest of the runtime
```
