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
