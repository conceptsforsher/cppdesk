// SPDX-License-Identifier: AGPL-3.0-only
// mem.hpp — translation of modern libs/hbb_common/src/mem.rs.
// An owned byte buffer with caller-specified alignment (video/codec paths use
// it to satisfy SIMD loads).
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace hbb_common {

class AlignedU8Vec {
public:
    AlignedU8Vec() = default;
    ~AlignedU8Vec();
    AlignedU8Vec(const AlignedU8Vec&) = delete;
    AlignedU8Vec& operator=(const AlignedU8Vec&) = delete;
    AlignedU8Vec(AlignedU8Vec&& other) noexcept;
    AlignedU8Vec& operator=(AlignedU8Vec&& other) noexcept;

    // Appends without exceeding the capacity requested at allocation.
    void extend_from_slice(const uint8_t* data, size_t len);
    void extend_from_slice(const std::vector<uint8_t>& data) {
        extend_from_slice(data.data(), data.size());
    }

    uint8_t* data() { return ptr_; }
    const uint8_t* data() const { return ptr_; }
    size_t size() const { return len_; }
    size_t capacity() const { return capacity_; }
    bool empty() const { return len_ == 0; }
    uint8_t& operator[](size_t i) { return ptr_[i]; }
    const uint8_t& operator[](size_t i) const { return ptr_[i]; }

private:
    friend AlignedU8Vec aligned_u8_vec(size_t cap, size_t align);
    AlignedU8Vec(uint8_t* ptr, size_t len, size_t capacity) noexcept
        : ptr_(ptr), len_(len), capacity_(capacity) {}

    uint8_t* ptr_ = nullptr;
    size_t len_ = 0;
    size_t capacity_ = 0;
};

// `aligned_u8_vec(cap, align)` parity; align must be a power of two.
AlignedU8Vec aligned_u8_vec(size_t cap, size_t align);

}  // namespace hbb_common
