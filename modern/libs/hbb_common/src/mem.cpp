// SPDX-License-Identifier: AGPL-3.0-only
#include <hbb_common/mem.hpp>

#include <cstdlib>
#include <cstring>
#include <stdexcept>

namespace hbb_common {

AlignedU8Vec::~AlignedU8Vec() { std::free(ptr_); }

AlignedU8Vec::AlignedU8Vec(AlignedU8Vec&& other) noexcept
    : ptr_(other.ptr_), len_(other.len_), capacity_(other.capacity_) {
    other.ptr_ = nullptr;
    other.len_ = 0;
    other.capacity_ = 0;
}

AlignedU8Vec& AlignedU8Vec::operator=(AlignedU8Vec&& other) noexcept {
    if (this != &other) {
        std::free(ptr_);
        ptr_ = other.ptr_;
        len_ = other.len_;
        capacity_ = other.capacity_;
        other.ptr_ = nullptr;
        other.len_ = 0;
        other.capacity_ = 0;
    }
    return *this;
}

void AlignedU8Vec::extend_from_slice(const uint8_t* data, size_t len) {
    if (len > capacity_ - len_) throw std::length_error("extend beyond fixed capacity");
    if (len != 0) {
        std::memcpy(ptr_ + len_, data, len);
        len_ += len;
    }
}

AlignedU8Vec aligned_u8_vec(size_t cap, size_t align) {
    if (align == 0 || (align & (align - 1)) != 0) {
        throw std::invalid_argument("invalid aligned value, must be power of 2");
    }
    if (align < sizeof(void*)) align = sizeof(void*);
    const size_t bytes = cap == 0 ? 1 : cap;
    void* p = nullptr;
    if (::posix_memalign(&p, align, bytes) != 0 || p == nullptr) {
        throw std::bad_alloc();
    }
    return AlignedU8Vec(static_cast<uint8_t*>(p), 0, cap);
}

}  // namespace hbb_common
