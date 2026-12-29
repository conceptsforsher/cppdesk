// SPDX-License-Identifier: AGPL-3.0-only
// log_throttle.hpp — translation of modern libs/hbb_common/src/log_throttle.rs.
//
// Collapses a log site whose rate is controlled by a peer (or a retry loop) to
// at most one line per interval, carrying the number of suppressed events.
#pragma once

#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>

namespace hbb_common {

class LogThrottle {
public:
    explicit LogThrottle(std::chrono::milliseconds interval) : interval_(interval) {}

    // Records one occurrence. Returns the number to report (including this one)
    // when a line is due, or nullopt while inside the interval.
    std::optional<uint64_t> due();

private:
    std::chrono::milliseconds interval_;
    std::mutex mutex_;
    uint64_t suppressed_ = 0;
    std::optional<std::chrono::steady_clock::time_point> last_;
};

}  // namespace hbb_common
