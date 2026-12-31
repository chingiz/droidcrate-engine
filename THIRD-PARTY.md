# Third-party components

droidcrate-engine itself is under its own [license](LICENSE). What is listed here isn't: it is other people's work, or made
from it, and you may use, copy and pass it on under the licenses named here.

## Android's runtime

`art/droidcrate.patch` changes files of the Android Open Source Project (Apache-2.0), VIXL (BSD 3-clause) and OpenJDK
(GPL version 2 with the Classpath exception). The changes are under the same licenses as the files they change. The rest of
`art/`, outside `art/prebuilt/`, is under the Apache-2.0 license too.

`art/36/droidcrate.patch`, `art/30/droidcrate.patch` and `art/29/droidcrate.patch` do the same for Android 16, 11 and 10, and
`art/24/droidcrate.patch` for Android 7.0, where it changes no file of OpenJDK.

The files in `art/prebuilt/` are the result: Android's runtime (ART) and its compiler `dex2oat64`, built from Google's
source for Android 15 (tag `android-15.0.0_r1`) with that patch, so that they run on macOS:

| Files | Made from | License |
| --- | --- | --- |
| `libart.so`, `libartbase.so`, `libdexfile.so`, `libprofile.so`, `libadbconnection.so`, `dex2oat64` | Android Open Source Project: ART, libziparchive and the headers of other parts | [Apache-2.0](art/prebuilt/licenses/Apache-2.0.txt) |
| `libart.so`, `dex2oat64` also contain | VIXL, Copyright 2014-2020 VIXL authors | BSD 3-clause, below |
| `libartbase.so` also contains | TinyXML-2, by Lee Thomason (www.grinninglizard.com) | zlib, below |
| `libart.so` also contains | dlmalloc, by Doug Lea | public domain |
| `libopenjdkjvm.so`, `libopenjdkjvmti.so` | ART's implementation of OpenJDK's `jvm.h` and `jvmti.h`, Copyright Oracle and the Android Open Source Project | [GPL version 2 with the Classpath exception](art/prebuilt/licenses/GPL-2.0-with-classpath-exception.txt), [notices](art/prebuilt/LICENSE.openjdk) |

The files in `art/36/prebuilt/` have the same names and are the same for Android 16 (tag `android-16.0.0_r1`). What the table says
is true for them, too.

The files in `art/30/prebuilt/` and `art/29/prebuilt/` are the same for Android 11 (tag `android-11.0.0_r40`) and Android 10 (tag
`android-10.0.0_r2`):

| Files | Made from | License |
| --- | --- | --- |
| `libart.so`, `libart-compiler.so`, `libartbase.so`, `libdexfile.so`, `libprofile.so`, `libadbconnection.so`, `dex2oat64` or `dex2oat` | Android Open Source Project: ART and the headers of other parts | [Apache-2.0](art/prebuilt/licenses/Apache-2.0.txt) |
| `libart-compiler.so` also contains | VIXL, Copyright 2014-2020 VIXL authors | BSD 3-clause, below |
| `libartbase.so` also contains | LZ4, by Yann Collet | BSD 2-clause, below |
| `libartbase.so` also contains | the LZMA SDK, by Igor Pavlov | public domain |
| `libart.so` also contains | dlmalloc, by Doug Lea | public domain |
| `libopenjdkjvm.so`, `libopenjdkjvmti.so` | ART's implementation of OpenJDK's `jvm.h` and `jvmti.h`, Copyright Oracle and the Android Open Source Project | [GPL version 2 with the Classpath exception](art/prebuilt/licenses/GPL-2.0-with-classpath-exception.txt), [notices](art/prebuilt/LICENSE.openjdk) |
| all of them also contain | the C++ library of the Android NDK (libc++ and libc++abi), part of LLVM | Apache-2.0 with [LLVM Exceptions](https://llvm.org/LICENSE.txt) |

The files in `art/24/prebuilt/` are the same for Android 7.0 (tag `android-7.0.0_r36`):

| Files | Made from | License |
| --- | --- | --- |
| `libart.so`, `libart-compiler.so`, `dex2oat` | Android Open Source Project: ART, libbase, libziparchive and the headers of other parts | [Apache-2.0](art/prebuilt/licenses/Apache-2.0.txt) |
| `libart-compiler.so` also contains | VIXL, Copyright 2014-2015 ARM Limited | BSD 3-clause, below |
| `libart.so` also contains | dlmalloc, by Doug Lea | public domain |
| `libopenjdkjvm.so` | ART's implementation of OpenJDK's `jvm.h`, Copyright Oracle and the Android Open Source Project | [GPL version 2 with the Classpath exception](art/prebuilt/licenses/GPL-2.0-with-classpath-exception.txt), [notices](art/prebuilt/LICENSE.openjdk) |
| all four also contain | the C++ library of the Android NDK (libc++ and libc++abi), part of LLVM | Apache-2.0 with [LLVM Exceptions](https://llvm.org/LICENSE.txt) |

All of them were built in December 2026, from sources changed as described, and are stripped of debug information. The complete
source of the nine files under the GPL, and what is needed to build them, is in [openjdk-source/](openjdk-source/README.md).

## The camera

`camera/` is droidcrate's camera for Android, under the [Apache-2.0](camera/LICENSE) license. The built program contains
code from the Android Open Source Project and LLVM's C++ library: see [camera/NOTICE](camera/NOTICE).

## The drivers

`drivers/` has droidcrate's drivers for Android's screen, graphics memory, sound and drawing. The two that draw,
`vulkan.droidcrate.so` and, for Android 7, 10 and 11, `libGLES_swiftshader.so`, are Google's
[SwiftShader](https://github.com/google/swiftshader) (Apache-2.0) with small changes, built with LLVM, and the first one also with
marl, SPIRV-Tools and astc-encoder. [drivers/NOTICE](drivers/NOTICE) has all licenses.

## Google Play services

`droidcrate-google.jar`, one in each folder of `versions/`, contains one class of the Android Open Source Project, `PackageInfoUtils`
(`PackageManagerService` for Android 7 and 10), taken from the Android below with one call added in December 2026. It is under the
[Apache-2.0](art/prebuilt/licenses/Apache-2.0.txt) license.

`scripts/google.sh` downloads [microG](https://github.com/microg/GmsCore)'s apps, by the microG project team (Apache-2.0). They
aren't part of droidcrate-engine. Google Play is a trademark of Google LLC; neither project is connected with Google.

## Android itself

The setup downloads the version of Android that you choose from Google, as it is published for Android's own emulator, under the
[license of the Android SDK](https://developer.android.com/studio/terms). It isn't part of droidcrate-engine, and the open
source parts in it keep the licenses of their authors.

## VIXL's license

Copyright 2014-2020, VIXL authors. All rights reserved.
Copyright 2014-2015, ARM Limited. All rights reserved. (the version in Android 7.0's runtime)

Redistribution and use in source and binary forms, with or without modification, are permitted provided that the
following conditions are met:

- Redistributions of source code must retain the above copyright notice, this list of conditions and the following
  disclaimer.
- Redistributions in binary form must reproduce the above copyright notice, this list of conditions and the following
  disclaimer in the documentation and/or other materials provided with the distribution.
- Neither the name of ARM Limited nor the names of its contributors may be used to endorse or promote products derived
  from this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING,
BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO
EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
POSSIBILITY OF SUCH DAMAGE.

## LZ4's license

Copyright (c) 2011-2016, Yann Collet. All rights reserved.

Redistribution and use in source and binary forms, with or without modification, are permitted provided that the following
conditions are met:

- Redistributions of source code must retain the above copyright notice, this list of conditions and the following disclaimer.
- Redistributions in binary form must reproduce the above copyright notice, this list of conditions and the following disclaimer
  in the documentation and/or other materials provided with the distribution.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING,
BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT
SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

## TinyXML-2's license

This software is provided 'as-is', without any express or implied warranty. In no event will the authors be held liable
for any damages arising from the use of this software.

Permission is granted to anyone to use this software for any purpose, including commercial applications, and to alter it
and redistribute it freely, subject to the following restrictions:

1. The origin of this software must not be misrepresented; you must not claim that you wrote the original software. If
   you use this software in a product, an acknowledgment in the product documentation would be appreciated but is not
   required.
2. Altered source versions must be plainly marked as such, and must not be misrepresented as being the original software.
3. This notice may not be removed or altered from any source distribution.
