// SPDX-License-Identifier: AGPL-3.0-only
#include <hbb_common/log_throttle.hpp>

namespace hbb_common {

std::optional<uint64_t> LogThrottle::due() {
    std::lock_guard<std::mutex> lock(mutex_);
    ++suppressed_;
    const auto now = std::chrono::steady_clock::now();
    if (last_ && now - *last_ < interval_) {
        return std::nullopt;
    }
    last_ = now;
    const uint64_t n = suppressed_;
    suppressed_ = 0;
    return n;
}

}  // namespace hbb_common
