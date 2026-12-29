// SPDX-License-Identifier: AGPL-3.0-only
// rx_probe.hpp — translation of modern libs/hbb_common/src/rx_probe.rs.
// Counts bytes received before framing so liveness stays observable while a
// large message (a clipboard image) is in flight.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace hbb_common {

class RxProbe {
public:
    RxProbe() : counter_(std::make_shared<std::atomic<uint64_t>>(0)) {}

    void add(size_t n) { counter_->fetch_add(static_cast<uint64_t>(n), std::memory_order_relaxed); }
    uint64_t get() const { return counter_->load(std::memory_order_relaxed); }

private:
    std::shared_ptr<std::atomic<uint64_t>> counter_;
};

}  // namespace hbb_common
