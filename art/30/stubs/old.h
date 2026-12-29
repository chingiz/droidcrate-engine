// What the C++ library of 2019 and 2020 included by itself
#pragma once
#include <algorithm>
#include <array>
#include <functional>
#include <memory>
#include <string>
#include <limits>
#include <optional>
#include <utility>
#include <vector>
#include <cstdlib>
#include <cstring>
#include <assert.h>
#include <math.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <unistd.h>
// The NDK no longer names it, because it can be 4 or 16 KB. Here it is only the step for reads across pages.
#ifndef PAGE_SIZE
#define PAGE_SIZE 4096
#endif
