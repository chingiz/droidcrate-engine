// Written for droidcrate-engine: stands in for a header that Android's own build generates or keeps elsewhere.
#pragma once
#include <optional>
#include <string>
#include <vector>
// Settings that Android saves about its precompiled code: the engine has none.
namespace com::android::art {
class KeyValuePair {
 public:
  std::string getK() const { return {}; }
  std::string getV() const { return {}; }
};
class KeyValuePairList {
 public:
  const std::vector<KeyValuePair>& getItem() const { return items_; }
 private:
  std::vector<KeyValuePair> items_;
};
class CacheInfo {
 public:
  const KeyValuePairList* getFirstSystemProperties() const { return &properties_; }
 private:
  KeyValuePairList properties_;
};
inline std::optional<CacheInfo> parse(const char*) { return CacheInfo(); }
}  // namespace com::android::art
