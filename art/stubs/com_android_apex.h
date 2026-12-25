// Written for droidcrate-engine: stands in for a header that Android's own build generates or keeps elsewhere.
#pragma once
#include <stdint.h>
#include <optional>
#include <string>
#include <vector>
// Which system modules were updated since the phone was made: here, none ever are.
namespace com::android::apex {
class ApexInfo {
 public:
  bool getIsActive() const { return true; }
  bool getIsFactory() const { return true; }
  bool hasLastUpdateMillis() const { return false; }
  int64_t getLastUpdateMillis() const { return 0; }
  int64_t getVersionCode() const { return 0; }
  std::string getModuleName() const { return {}; }
};
class ApexInfoList {
 public:
  const std::vector<ApexInfo>& getApexInfo() const { return list_; }
 private:
  std::vector<ApexInfo> list_;
};
inline std::optional<ApexInfoList> readApexInfoList(const char*) { return ApexInfoList(); }
}  // namespace com::android::apex
