// The four things that ART uses of ICU's header: characters outside the first 65536 are two units in UTF-16.
#pragma once
#include <stdint.h>
#define U16_IS_SURROGATE(c) (((c) & 0xfffff800u) == 0xd800u)
#define U16_IS_SURROGATE_LEAD(c) (((c) & 0x400u) == 0u)
#define U16_IS_SURROGATE_TRAIL(c) (((c) & 0x400u) != 0u)
#define U16_GET_SUPPLEMENTARY(lead, trail) \
  (0x10000 + ((static_cast<int32_t>(lead) - 0xd800) << 10) + (static_cast<int32_t>(trail) - 0xdc00))
