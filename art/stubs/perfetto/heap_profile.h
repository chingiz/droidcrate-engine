// Written for droidcrate-engine: stands in for a header that Android's own build generates or keeps elsewhere.
#pragma once
#include <stdint.h>
#include <sys/types.h>
// Heap profiling through Perfetto: not available, so registering a heap does nothing.
typedef struct AHeapInfo AHeapInfo;
typedef struct AHeapProfileEnableCallbackInfo AHeapProfileEnableCallbackInfo;
typedef struct AHeapProfileDisableCallbackInfo AHeapProfileDisableCallbackInfo;
static inline AHeapInfo* AHeapInfo_create(const char*) { return nullptr; }
static inline AHeapInfo* AHeapInfo_setEnabledCallback(AHeapInfo* i, void (*)(void*, const AHeapProfileEnableCallbackInfo*), void*) { return i; }
static inline AHeapInfo* AHeapInfo_setDisabledCallback(AHeapInfo* i, void (*)(void*, const AHeapProfileDisableCallbackInfo*), void*) { return i; }
static inline uint64_t AHeapProfileEnableCallbackInfo_getSamplingInterval(const AHeapProfileEnableCallbackInfo*) { return 0; }
static inline uint32_t AHeapProfile_registerHeap(AHeapInfo*) { return 0; }
static inline bool AHeapProfile_reportSample(uint32_t, uint64_t, uint64_t) { return false; }
