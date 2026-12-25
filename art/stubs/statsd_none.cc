// Written for droidcrate-engine: stands in for a header that Android's own build generates or keeps elsewhere.
// Reporting to Android's statistics service: not available.
#include "metrics/statsd.h"
#include "base/metrics/metrics.h"
namespace art HIDDEN {
namespace metrics {
std::unique_ptr<MetricsBackend> CreateStatsdBackend() { return nullptr; }
void SetupCallbackForDeviceStatus() {}
void ReportDeviceMetrics() {}
}  // namespace metrics
}  // namespace art
