// What the C++ library of 2016 included by itself, or still had
#pragma once
#include <algorithm>
#include <functional>
#include <memory>
#include <string>
#include <limits>
#include <utility>
#include <cstdlib>
#include <cstring>
#include <math.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <unistd.h>
// The linker of Android 7 knows these; newer NDKs don't name them any more
#include <android/dlext.h>
enum { ANDROID_DLEXT_FORCE_FIXED_VADDR = 0x80, ANDROID_DLEXT_LOAD_AT_FIXED_ADDRESS = 0x100 };
