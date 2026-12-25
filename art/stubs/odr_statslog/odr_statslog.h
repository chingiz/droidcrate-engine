// Written for droidcrate-engine: stands in for a header that Android's own build generates or keeps elsewhere.
#pragma once
#include <string>
// Statistics about precompiling at boot: nothing to report.
namespace art::odrefresh {
inline bool UploadStatsIfAvailable(std::string*) { return true; }
}  // namespace art::odrefresh
