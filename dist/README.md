# droidcrate-engine

Runs Android 10 to 16, or Android 7.0, on an Apple Silicon Mac as ordinary macOS processes, without a virtual machine. Experimental.
It needs macOS 14.4 or newer and Apple's command line tools (`xcode-select --install`).

[droidcrate](https://github.com/chingiz/droidcrate) installs and starts it:

```sh
droidcrate up
droidcrate run app.apk --native
```

By hand: `scripts/setup.sh` downloads Android 15 from Google (769 MB, 2 GB on disk; it asks
whether you accept the license) and prepares it, and `bin/droidcrate-engine --help`
lists the commands. For another version it is `scripts/setup.sh --api N`, with 24 for Android 7.0 and 29 to 36 for 10 to 16,
then `boot --root rootfs-N`. Android 12 to 14 use the runtime of Android 15, and download that one, too.
`scripts/google.sh` adds microG, the open replacement for Google Play services (113 MB); start Android with
`boot --root rootfs-35-google` to use it.

This version isn't signed by Apple yet. If you downloaded it with a browser, macOS warns about it; `droidcrate up`
installs it without that, and checks that it is the right file.

It is free for personal use, see the [license](LICENSE). Some parts are other people's work under their own licenses:
[THIRD-PARTY.md](THIRD-PARTY.md). The source is at [github.com/chingiz/droidcrate-engine](https://github.com/chingiz/droidcrate-engine).

| Folder | What it is |
| --- | --- |
| `bin/` | the program, the same built for Android 7 (`droidcrate-engine-old`), and `droidcrate.app`, which has the Mac's camera when you switch that on |
| `scripts/` | the setup |
| `art/prebuilt/`, `art/N/prebuilt/` | Android's runtime (ART), changed to run on macOS |
| `camera/` | the camera that Android sees |
| `phone/` | fits Android and its camera app to the phone in the window, for example to its round corners |
| `drivers/` | Android's drivers for the screen, graphics memory, sound and drawing |
| `tools/` | small helpers for Android 7 to 11 and 14 |
| `versions/` | what is special about each version of Android |
| `google/` | what makes microG a part of Android |
| `openjdk-source/` | the source of the nine files in `art/` that are under the GPL |
