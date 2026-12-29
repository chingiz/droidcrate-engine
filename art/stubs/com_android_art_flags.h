// Written for droidcrate-engine: stands in for a header that Android's own build generates or keeps elsewhere.
#pragma once
namespace com::android::art::flags {
inline bool always_enable_profile_code() { return false; }
inline bool fast_baseline_compiler() { return false; }  // it doesn't know where our objects are
inline bool use_generational_cmc() { return false; }
}  // namespace com::android::art::flags
