# droidcrate-engine

Runs Android 10 to 16, or Android 7.0, on an Apple Silicon Mac as ordinary macOS processes. No VM, no emulator, no
Hypervisor.framework, no dependencies: C and assembly, built with Apple's command line tools.

It starts Android from a system image in 2 to 4 seconds, with Android's own `init`, `zygote` and `system_server`. `adb`
connects, apps install and open, and the engine shows the screen in a window of its own. An idle Android takes about 1.3 GB
of memory. It is the `native` backend of [droidcrate](https://github.com/chingiz/droidcrate).

**It is an experiment.** Read the [known gaps](#known-gaps) before you rely on it.

Free for personal use: see the [license](LICENSE).

## Install

The easy way is droidcrate, which installs the engine and gives you one command for everything:

```sh
droidcrate up
droidcrate run app.apk --native
```

Or from source. You need an Apple Silicon Mac with macOS 14.4 or newer and Apple's command line tools
(`xcode-select --install`):

```sh
git clone https://github.com/chingiz/droidcrate-engine
cd droidcrate-engine
./scripts/setup.sh
```

This builds the engine, downloads Android 15 from Google (769 MB, 2 GB on disk) and prepares it, which takes some seconds.
Google's image is under the [license of the Android SDK](https://developer.android.com/studio/terms); the setup asks whether you
accept it, unless you did so in Android Studio. To update, run `git pull` and `./scripts/setup.sh` again; Android isn't
downloaded twice.

For another version there is `./scripts/setup.sh --api N`, for example 33 for Android 13, which makes `rootfs-33/` next to
`rootfs-35/`. Start it with `boot --root rootfs-33`. An instance belongs to the version it was started with. Which versions there
are, and what each can do, is [below](#android-versions).

The image is the one that Google makes for its emulator. The setup leaves out what needs the emulator's hardware, and puts in our
own drivers and runtime. Up to version 0.3 it was redroid's build of Android 15, whose data Google's can't use:
`scripts/move-device.py OLD NEW` moves apps, their data and files from an instance of that time to a new one. As when Android is
updated, `code_cache` stays behind: apps keep there what they have made for one edition of Android.

A clone next to a clone of droidcrate is found by it.

## Use it

Boot Android and use it with the `adb` you have:

```sh
mkdir -p ~/my-android
./build/droidcrate-engine boot --instance ~/my-android --port 5650    # --size 1080x2400@420 --fps 30; runs until stopped
./build/droidcrate-engine window ~/my-android                         # show the screen; closing it leaves Android running
adb connect 127.0.0.1:5650
adb -s 127.0.0.1:5650 install app.apk
./build/droidcrate-engine --instance ~/my-android sh                  # a root shell inside
./build/droidcrate-engine --instance ~/my-android ip link set eth0 down   # take it offline
./build/droidcrate-engine boot --instance ~/my-android --certificates ~/my-cas   # it also trusts the authorities in ~/my-cas
./build/droidcrate-engine boot --instance ~/my-android --pages 4                 # memory pages of 4 KB; Android 15 and 16 have 16 KB otherwise
./build/droidcrate-engine camera ~/my-android on                      # apps see what the Mac's camera sees; or off
./build/droidcrate-engine status ~/my-android                         # does it run?
./build/droidcrate-engine stop ~/my-android
```

The folder holds that Android's data. Several can run at the same time, each with its own folder and port.
What went wrong inside is in `run/engine.log`, with the callers of each crash; Android's own reports are
in `/data/tombstones`. `run/kmsg` is Linux's log.
An Android keeps the build of the engine it was started with (`run/droidcrate-engine`), so an update doesn't disturb it.

The window is a phone, or a tablet or TV if the screen has the size of one, with a bar above it. In its screen the mouse is a
finger, scrolling drags, pinching uses two fingers, and a right click or Escape goes back. The buttons at the side are Power
and the volume, and can be held. Drag the frame or the bar to move the phone, and a corner of the frame to change its size.
Command with B, H, S, P is Back, Home, Recent Apps, Power; with R the phone turns, with V it types the clipboard's text, with
the up and down arrows it changes the volume, with Shift-S it saves a screenshot to the Desktop, and with 4 it gets as large
as fits. Window > Show Frame takes the frame away. Size and place are kept in the file `window` in the instance's folder.

For apps that use Google Play services there is [microG](https://microg.org), an open replacement:

```sh
./scripts/google.sh                                                   # once: downloads it (113 MB) and makes rootfs-35-google/
./build/droidcrate-engine boot --root rootfs-35-google --instance ~/my-android --port 5650
ROOT=rootfs-33 ./scripts/google.sh                                    # the same for Android 13, and so for each version
```

An instance can be started with and without it. Its data stays: Android takes the change for an update of itself.

Single Android programs run too, without starting Android:

```sh
./build/droidcrate-engine toybox uname -a
./build/droidcrate-engine sh     # Android's shell
./build/droidcrate-engine --trace toybox true    # every system call
```

## Android versions

| Android | 7.0 | 10 | 11 | 12, 12L | 13, 14 | 15 | 16 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `--api` for the setup | 24 | 29 | 30 | 31, 32 | 33, 34 | 35, or nothing | 36 |
| Download, on disk | 306 MB, 1 GB | 498 MB, 1.2 GB | 548 MB, 1.5 GB | 640 MB, 1.6 GB | 690 MB, 1.7 to 2 GB | 769 MB, 2 GB | 811 MB, 2.2 GB |
| Memory when idle | 1.3 GB | 1.0 GB | 1.1 GB | 1.2 GB | 1.5 GB | 1.7 GB | 1.7 GB |
| Apps, window, adb, internet, files, location, sound, going offline | yes | yes | yes | yes | yes | yes | yes |
| Cameras | yes | yes | yes | yes | yes | yes | yes |
| Memory pages | 4 KB | 4 KB | 4 KB | 4 KB | 4 KB | 16 KB, or 4 | 16 KB, or 4 |
| Google Play services (microG) | yes | yes | yes | yes | yes | yes | yes |
| `lldb`, `strace`, crash reports of native code | yes | yes | yes | yes | yes | yes | yes |
| Recording video (H.264) | yes | yes | yes | yes | yes | yes | yes |
| Screenshots of `FLAG_SECURE` screens | no | no | no | no | no | yes | yes |
| droidcrate's 15 checks: without, and with microG | 14, 15 | 14, 15 | 14, 15 | 14, 15 | 14, 15 | 14, 15 | 14, 15 |

Android 12 to 14 run with the newer runtime of Android 15. On phones Google updates that part by itself since Android 12, and
the one of Android 15 is made for all of them. So their setup downloads Android 15 as well, if it isn't there.

Android 7.0 is as Google left it in 2017: its WebView is version 52, and it doesn't know the certificate authority of Let's
Encrypt, so apps can't open sites that use it (`boot --certificates` can add it). One thing isn't as Google left it: 65
functions of its H.264 encoder, written by hand in assembly, take a number of 32 bits for one of 64. Whatever is in the
other half then becomes part of an address, and the encoder crashed at the first picture. `versions/24/fix-encoder.py` puts
the missing instructions behind the code of the file, as Google did in its source later, and the same for the decoder.

Android 10 and 11 are as they were in 2019 and 2021, with WebView 74 and 83. In Android 10, `am start -W` never returns for
an activity that ends at once, and an app that is installed in the first second or two after the start waits forever for a
service that isn't there yet. Both are bugs of its own; `droidcrate` waits for that service. The very first start of a new
Android 11 ends with a black screen about once in ten times, because its first screen closes in the moment in which Android
restarts it. The launcher then has to be started by hand (`am start -a android.intent.action.MAIN -c
android.intent.category.HOME`), which `droidcrate` does.

An app needs 64-bit Arm code, or none of its own. Macs can't run 32-bit Arm code, whatever the version of Android.

## How it works

- The loader maps the program and Android's `linker64`; the linker loads the libraries as usual.
- As code is mapped, `src/patch.c` rewrites the few instructions that can't work here: system calls,
  and reads of the thread pointer, because macOS overwrites that register (`tests/cpu.c`).
  Everything else runs untouched, at full speed. This includes apps' own libraries, and code that is made while running:
  a page is looked at when it is about to run for the first time.
- `src/cache.c` keeps the rewritten code in `~/Library/Caches/droidcrate-engine` (about 400 MB; it can be deleted
  at any time), so that processes share it and don't start by rewriting it.
- A rewritten system call jumps to `src/entry.S`, then to a C function in `src/sys*.c` that does the
  same thing with macOS calls.
- Android up to 14 has memory pages of 4 KB, and macOS has 16 KB. `src/sys_mem.c` keeps track of the
  quarters of pages that are shared between mappings. Android 15 and 16 have 16 KB by themselves, as new phones do.
  With `--pages 4` they run apps whose libraries aren't built for that, and microG's aren't.
- A compiler needs memory it can write and run. ART maps one file twice, once for each;
  macOS won't run pages of an unsigned file, so `src/sys_mem.c` puts ordinary shared memory behind both.
- Binder, the way Android's processes call each other, is a driver in Linux's kernel. Here it is a
  small process of its own (`src/broker.c`). `src/binder.c` turns what a process asks of `/dev/binder`
  into one Mach message, and the broker puts the contents straight into the receiver's buffer. The first
  process that opens binder starts the broker, and it leaves five seconds after the last one is gone.
- `src/files.c`: `epoll` and timers are macOS kqueues, and an `eventfd` is a FIFO without a name.
- What Linux shares between processes (users, mounts, control groups, the network's state) is in one file
  that every process maps, `src/world.c`. There is no daemon for it.
- `src/mount.c` remembers mounts as "this Android path shows that folder", and `src/path.c` follows them.
  Apexes, Android's packages of system files, are used unpacked. `src/proc.c` makes up `/proc`, `/sys` and control groups.
- `src/socket.c` and `src/netlink.c`: sockets are the Mac's, so Android uses the Mac's network directly. It sees
  one Ethernet card. Its name server is `src/names.c`, which asks macOS's own resolver, so a VPN's rules count. Android's
  `localhost` is the Mac's, and so is its own address 10.0.2.2, which means the Mac on Google's emulator too.
- `boot --certificates DIR` lets Android trust more authorities than its own. The files are PEM, named like Android's: the
  number that `openssl x509 -subject_hash_old` prints, and `.0`. `src/boot.c` makes a list of both for each start, and shows
  it in place of `/system/etc/security/cacerts`, and on Android 14 and up of conscrypt's. `rootfs-35/` and the like stay as they are.
- `src/bluetooth.c` plays a Bluetooth chip, from Android 12 on. Google's driver talks to it through a Linux Bluetooth socket.
  It answers what Android asks while Bluetooth is switched on, has an address of its own in each instance, and hears nobody.
  Settings has pages that crash on a phone without one. `phone/droidcrate_bluetooth*` tells Android that it is there, and
  `phone/droidcrate-bluetooth.apk` that it is off at first.
- `src/bpf.c` accepts Android's network filters and stores their tables, but never runs them.
- `src/trace.c` is `ptrace`, which debuggers, `strace` and Android's own crash reports need. A traced thread stops inside
  the engine, never while it holds a lock, leaves its registers in the shared file, and answers questions about its memory
  until it may go on. So it needs no rights from macOS. The debugger sees Android's code as it was before `src/patch.c`
  changed it, and its breakpoints land in the rewritten copy, too. Single steps are worked out by the engine.
- `src/quirks.c` lists the functions in Android's files that are replaced by a fixed answer.
- `drivers/` has what a phone maker adds to Android: drivers for the screen (`display.cpp`), for graphics memory (`gralloc.c`,
  `mapper.c`) and for drawing. The last one is Google's SwiftShader, a Vulkan that draws with the CPU; its shaders avoid
  register x18, which macOS clears at every context switch. Android's own ANGLE makes OpenGL ES 3.1 of it. Android 14 and
  up draw many equal shapes with one command; `drivers/gles/droidcrate.patch` corrects how SwiftShader reads those. Android 7 has
  other interfaces for all of that: `hwcomposer.c` for the screen, `audio.c` for sound, and an older SwiftShader that is an
  OpenGL ES 3.0 by itself, which 10 and 11 use as well. In between, Android 10 to 13 get their graphics memory from
  `mapper2.cpp`, and 10 to 12 their screen from `hwcomposer2.c`.
- `src/window.c`: the display driver hands every finished picture to the window as shared memory. Nothing is encoded, and
  while no window is open Android doesn't put pictures together. `src/frame.c` draws the phone around the picture.
  `src/input.c` is a touchscreen and a set of keys, as Linux input devices, that the window writes to.
- `phone/` fits Android to that phone, without any code: the size of its round corners, so that the clock keeps clear of
  them, and that holding Power opens the power menu. Android's camera app gets its picture at the top and its buttons above
  Android's own; it was made for shorter screens, and before Android 15 drew apps behind its bars.
- `phone/wallpaper.svg` is the wallpaper, and `phone/droidcrate-wallpaper.jpg` the picture that Android gets (`sips` makes one of
  the other). It is as narrow as a phone, because Android's launcher shows the left side of a wider one. A wallpaper that
  somebody has chosen stays.
- `versions/` has what is special about each version of Android: which image, what is left out of it, and the settings it
  starts with.
- Android 7 uses register x18 for itself. macOS keeps it for programs that were built for macOS 12, so the engine is built
  a second time as such a one, `droidcrate-engine-old`, and starts that by itself when it is needed. macOS decides this when a
  program starts, not when it forks, so there `fork` is a new process that takes over its parent's memory (`src/fork.c`).
  The Bluetooth of newer versions keeps a second copy of its return addresses where x18 points, as a protection. The engine
  leaves those two instructions out (`src/patch.c`), and the first copy, on the normal stack, is used as before.
- `tools/` are two small commands for old versions: one sets the location, which Android 12 can do by itself, and for 7 one hands
  the Mac's proxy to Android, whose Ethernet ignored it then. `nowait.c` spares Android 14 five seconds of waiting at every start.
- `src/selinux.c` answers for SELinux, without which Android's own programs refuse to start. It allows everything.
- `google/` makes microG a part of Android, in a copy of its files. Apps check that Google signed Play services, so Android
  has to show them Google's signature for microG. The rule for that is as narrow as LineageOS's: only for its two packages, and
  only if microG's own key signed them. It is one small file for each version that Android's server loads before its own classes
  (`GoogleSignature.java`, `Patch.java`). The rest are lists of what microG may do, and its settings at the start.

Android's runtime (ART) is a rebuilt one, because macOS doesn't allow its heap where it normally is
([art/README.md](art/README.md)). The back and front camera are a program of ours that Android
starts like a phone maker's (`camera/`). Up to Android 12L they are a library instead (`camera/hal3.cpp`), which Google's
own camera service loads; Android 11 comes without that service, so it has a small one of ours (`drivers/hal-service.cpp`).

- The cameras show a test picture, or what the Mac's camera sees. macOS gives its camera to apps, so a small one,
  `droidcrate.app` (`mac-camera/`), has it, and hands the pictures over in shared memory. It runs the Mac's camera only
  while an Android app uses one.
- Shared storage (`/sdcard`) is a folder of the instance. Android puts a FUSE file system in front of it, which checks
  what each app may see; `src/files.c` answers just enough of `/dev/fuse` for Android to consider it mounted.

## Measurements

On an M5 MacBook Air with macOS 27.2, December 2026. For comparison, Android 15 in a Linux VM on the same Mac
(redroid's build, which the engine ran too until version 0.3).

| | Android in a VM | This engine |
| --- | --- | --- |
| From nothing to a booted Android | 15 s, or 5.3–6.4 s if the VM is up | 2.1 s; 3.5 s with a new instance |
| Open an app (`TotalTime`, not running before) | 340 ms | 385 ms |
| Memory with an app open, idle | 4.2 GB | 1.3 GB |
| CPU when idle, of one core | 2.0 % | 1.9 % |
| Checks passed, of 15 | 14 | 14 |

The checks are droidcrate's: permission dialogs, several processes, WebView, camera, location, deep links, going offline,
tablet size and so on. The one that fails needs Google Play services; with microG it passes, too.

1.3 GB is what the Mac gets back when the engine's Android stops. Adding up its 89 processes with Apple's `footprint` gives
1.9 GB, because pages that several processes share are counted more than once.

Drawing is done by the CPU. With version 0.3, fast scrolling took 0.4 cores at 15 pictures per second, 1.6 at 30 (the default) and 3.1 at 60.
The window itself added 3 % of a core, and nothing when the picture stands still.

<details>
<summary>Single operations (with version 0.3)</summary>

| Android programs, median of 5 | VM | Engine |
| --- | --- | --- |
| gzip 10 MB | 881 ms | 885 ms |
| sort 200,000 lines | 338 ms | 310 ms |
| shell loop, 100,000 steps | 104 ms | 108 ms |
| hash 50 MB through pipes | 29 ms | 42 ms |
| start 50 programs | 81 ms | 327 ms |
| fork 200 times | 45 ms | 113 ms |
| list 1,900 files with details | 6 ms | 21 ms |

| Binder, median of 5 | VM | Engine |
| --- | --- | --- |
| A call and its reply, 100 bytes | 15.3 µs | 13.9 µs |
| Ping through Android's library | 15.9 µs | 14.2 µs |
| 400 KB there and back | 370 µs | 273 µs |

| Java (`tests/java/Speed.java`), best of several rounds | VM | Engine |
| --- | --- | --- |
| Integer loop, per step | 0.9 ns | 0.9 ns |
| Follow a linked list, per item | 0.8 ns | 1.5 ns |
| Create and collect objects, each | 8.1 ns | 6.5 ns |
| HashMap put and get | 20.6 ns | 16.4 ns |
| Build a string | 64 ns | 58 ns |
| Sort, per number | 37 ns | 39 ns |
| Call into C (`System.nanoTime`) | 15 ns | 24 ns |
| Throw and catch an exception | 0.52 µs | 0.56 µs |
| Null pointer exception | 2.1 µs | 5.1 µs |
| Start and join a thread | 40 µs | 48 µs |
| Hand a value to another thread and back | 15 µs | 10 µs |
| Write and read a 4 KB file | 51 µs | 43 µs |
| Full garbage collection, nearly empty heap | 1.7 ms | 3.0 ms |
| Start, print a line, exit (no boot image) | 65 ms | 172 ms |

The linked list shows what the moved heap costs: one more instruction per step.

</details>

## Known gaps

- Google Play services are microG's, if you switch them on: there is no Play Store, no buying in apps and no Play Integrity, and
  what microG hasn't rebuilt is missing.
- Android 7, 10 and 11 have no OpenGL ES 1.
- In the window, only the letters of an American keyboard can be typed. Pinching and pasting haven't been tried yet.
- Debuggers can't watch a variable (watchpoints). A thread can only be stopped in Android's code or between system calls,
  not in the middle of one.
- System call filters of apps have no effect.
- Programs that aren't position-independent can't run, because macOS doesn't allow their addresses.
- Network filters don't run: data limits, blocking single apps and VPN rules have no effect. `DnsResolver`, a newer
  way to look up names, fails; the usual one works. `ping` doesn't work.
- Every app can see and change all files on shared storage, and see that other apps' folders exist. File systems that apps
  provide themselves (`StorageManager.openProxyFileDescriptor`) aren't supported.
- `inotify` never reports anything. Signals above 31 to other processes are ignored.
- Bluetooth can be switched on from Android 12 on, but nobody is near: a search finds nothing, and connections end as with a
  device that is out of reach. Older versions have none. The cameras have no focus, zoom, flash or exposure to change.
- Android's code is visibly changed in memory, so a program that hashes its own code notices.
  BoringSSL's startup check does and is switched off; anti-tamper code in apps may too.
- A missing system call is reported by name.
- Binder can't freeze processes, doesn't warn about processes that send too many one-way calls, and
  passes on no thread priorities. Callers' security context is always `unconfined`.
  Only one thread of a process can wait for binder with `poll` or `epoll`.
- Timers, epolls and binder descriptors can't be sent to another process. macOS doesn't allow it for kqueues.
- Users are only what Android believes: files aren't protected from other users.
- Memory that is writable and executable at the same time works, but is slow. If new code is written through a second
  view into a page that has run already, it isn't rewritten.
- A signal that arrives just before a blocking call starts is only handled when the call ends. Binder doesn't have this problem.
- With 4 KB pages, a guard page inside one of macOS's 16 KB pages doesn't stop anything. ART's own guards are 16 KB.

## Tests

```sh
./scripts/test.sh                        # compares with what real Linux said (tests/expected); needs the Android NDK
./scripts/test.sh commands               # only shell commands; doesn't need it
./scripts/test-android.sh                # starts a new Android: a service, shared storage, shapes and colors, cameras, video, WebGL, Bluetooth, new code for a class, Settings, a crash report, `strace`, the wallpaper, power off; needs the SDK and NDK
API=33 ./scripts/test-android.sh 5670    # the same with Android 13 on another port, and so for each version
PAGES=4 ./scripts/test-android.sh 5671   # the same with memory pages of 4 KB; also with API=36
ENGINE=build/droidcrate-engine-old ./scripts/test.sh   # the build for Android 7, and that it keeps register x18
./scripts/test-lldb.sh                   # starts a new Android and debugs an app with C++ code in it; needs Android Studio; also with API=33
LLDB=studio ./scripts/test-lldb.sh       # the same with Android Studio's own lldb instead of the NDK's
./scripts/test-google.sh                 # starts a new Android with microG: Google's libraries for maps, location and more; also with API=33
./scripts/probes.sh ~/my-android 5650    # droidcrate's 15 checks on a started Android; needs its test project
./scripts/bench.sh ~/other-android 5651  # boot, app start, install, CPU and memory
```

Java without starting Android:

```sh
./scripts/java.sh Hello                          # tests/java/Hello.java -> build/java/hello.dex
./scripts/art.sh build/java/hello.dex Hello
./scripts/log.sh                                 # what it wrote to Android's log
```

## License

droidcrate-engine is free for personal use under its own [license](LICENSE). For anything else, ask first in an
[issue](https://github.com/chingiz/droidcrate-engine/issues).

`art/`, `openjdk-source/` and `camera/` have licenses of their own, and so do parts of `drivers/`, see
[THIRD-PARTY.md](THIRD-PARTY.md). `rootfs-35/` and the like, which the setup makes, hold Google's and others' files under
their licenses and are never committed.

## Release

```sh
echo 0.4.4 > VERSION
scripts/dist.sh                                                   # build/dist/droidcrate-engine-0.4.4-arm64.tar.gz
scripts/dist.sh "Developer ID Application: NAME (TEAM)" PROFILE   # the same, signed and notarized by Apple
```

Upload it as release `v0.4.4` of this repository, then set `ENGINE_VERSION` and `ENGINE_SHA256` in droidcrate. `PROFILE` is
a login saved by `xcrun notarytool store-credentials PROFILE`. Since 0.4.3 droidcrate only installs an engine that is signed
by its `ENGINE_TEAM`, so upload the signed one.
