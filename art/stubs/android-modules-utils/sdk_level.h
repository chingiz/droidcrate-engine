// Written for droidcrate-engine: stands in for a header that Android's own build generates or keeps elsewhere.
#pragma once
// The engine runs Android 15 (API 35) only.
namespace android::modules::sdklevel {
inline bool IsAtLeastR() { return true; }
inline bool IsAtLeastS() { return true; }
inline bool IsAtLeastT() { return true; }
inline bool IsAtLeastU() { return true; }
inline bool IsAtLeastV() { return true; }
}  // namespace android::modules::sdklevel
