#pragma once
#include <string>

namespace nvr {
// Only the gateway's fixed NVR prefix is accepted; never reflect arbitrary
// forwarded headers into links or Set-Cookie. Direct access keeps root paths.
inline std::string publicPrefix(const std::string &forwardedPrefix) {
  return forwardedPrefix == "/nvr" ? "/nvr" : "";
}
inline std::string publicPath(const std::string &forwardedPrefix,
                              const std::string &path) {
  return publicPrefix(forwardedPrefix) + path;
}
}  // namespace nvr
