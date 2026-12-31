# Android's runtime (ART), adapted to macOS

ART keeps every Java object below 4 GB, so that a reference fits in 32 bits. macOS never lets an arm64
program use memory below 4 GB. `droidcrate.patch` moves ART's heap to 2^39 (0x8000000000) and keeps
references at 32 bits: a reference is now the lower half of the address, and 0 still means null.

`prebuilt/` has the result, so that using the engine doesn't take the source or the NDK. To build it yourself:

```sh
./scripts/fetch-art.sh      # Android 15's ART source, about 45 MB, with droidcrate.patch applied
make -C art                 # builds it with the Android NDK
make -C art install         # puts it into rootfs-35/
./scripts/precompile.py all # compiles Android's own apps and libraries for it
make -C art patch prebuilt  # after changing art-src/: update droidcrate.patch and prebuilt/
```

## The change

- `libartbase/base/heap_base.h` (new) has the address and the two conversions. C++ code already went
  through one class for them.
- Interpreter and compiled code hold a reference in the lower 32 bits of a register, whatever the upper
  half says. Right before using it as an address they set bit 39 (one `orr`). A null reference then
  points at the unmapped start of the heap, so ART's null checks by page fault keep working.
- C++ functions called straight from such code take their references through `FromManaged()`.
- Everything ART used to map below 4 GB, compiled code included, goes to the 4 GB above 2^39.
- The guard at the end of each thread's stack is 16 KB, because macOS can't protect less.
- The version number in compiled files is changed, so ART never loads files made for the old layout.
- ART works with 16 KB pages, the Mac's, although the rest of this Android has 4 KB pages. Its files can then be
  mapped instead of read, and processes share them.
- `dex2oat`, which compiles ahead of time, writes boot images with their objects at the moved heap's addresses.
- `DexFile::FindProtoId` no longer takes the address of the first entry of an empty list. C++ doesn't allow that, and today's
  compiler concludes that no method is without parameters, so the program ended when the code of a class was replaced while it
  ran. Android Studio does that in the apps that it installs. (10, 11 and 15; Android 16's source has it right.)

## Android 12 to 14

They have no runtime of their own here. Since Android 12 the runtime is a package that Google updates on phones by itself, so
Android 15's runs on them as well: `scripts/get-android.sh` puts that package, with our files in it, in place of theirs.

## Android 16

Android 16's libraries need the runtime of Android 16. `36/` has the same change for it, and it is built with the same files:

```sh
./scripts/fetch-art.sh 36
make -C art API=36          # also with install, patch and prebuilt
```

## Android 11 and 10

Their runtimes are a step between those of 7.0 and 12, and close enough to each other to share one build file: `30/` has it, and
`29/` only the change for Android 10. `./scripts/fetch-art.sh 30`, then `make -C art/30`, `make -C art/30 patch prebuilt`; with 29
and `API=29` for Android 10. The idea is the same. What else is special:

- As for 7.0, they are built with today's compiler and its C++ library, whose names are changed to those that Android uses.
- Android 11 divides the boot image into several files, which have to lie in the order that ART expects.
- Their compiled code reads the state of a class with an instruction that takes its address as it is, so the reference becomes an
  address before (`GenerateClassInitializationCheck`).

## Android 7.0

`24/` is the same for Android 7.0: `./scripts/fetch-art.sh 24`, then `make -C art/24`, `make -C art/24 patch prebuilt`. That ART is a
different program in many places, so the patch is one of its own, but the idea is the same: the heap at 2^39, references of
32 bits, and bit 39 set right before one is used as an address. What else is special:

- It is built with today's compiler. `24/stubs/` has what the C++ library of 2016 still brought along.
- Its collector is Android 7's own, "concurrent mark sweep".
- Android 7 keeps the only copy of its own code inside the files that Google compiled. `scripts/get-dex.py` takes it from
  there, and `scripts/compile-old.py` compiles it again with this ART.

## Limits

- The garbage collector is "concurrent copying". Android 15 prefers a newer one, which needs a Linux
  feature (`userfaultfd`) that macOS doesn't have.

## License

The patch changes and quotes files from the Android Open Source Project (Apache-2.0) and VIXL (BSD
3-clause, Copyright ARM Limited). Those files keep their licenses, and so do the changes to them.
[../THIRD-PARTY.md](../THIRD-PARTY.md) says what is inside the prebuilt files.
