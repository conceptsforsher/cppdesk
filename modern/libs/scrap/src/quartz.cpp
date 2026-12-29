// SPDX-License-Identifier: AGPL-3.0-only
// quartz.cpp — port of libs/scrap/src/quartz/*.rs for macOS (CoreGraphics).
#ifdef __APPLE__

#include <scrap/scrap.hpp>

#include <CoreGraphics/CoreGraphics.h>

#include <cstring>
#include <memory>
#include <stdexcept>
#include <vector>

namespace scrap {

struct Display::Impl {
    CGDirectDisplayID id = 0;
    CGRect bounds{};
    bool primary = false;
    bool online = true;
};

Display::Display() = default;
Display::Display(std::shared_ptr<Impl> impl) : impl_(std::move(impl)) {}
Display::~Display() = default;

std::vector<Display> Display::all() {
    uint32_t count = 0;
    if (CGGetOnlineDisplayList(0, nullptr, &count) != kCGErrorSuccess || count == 0) {
        return {};
    }
    std::vector<CGDirectDisplayID> ids(count);
    if (CGGetOnlineDisplayList(count, ids.data(), &count) != kCGErrorSuccess) {
        return {};
    }
    std::vector<Display> out;
    for (uint32_t i = 0; i < count; ++i) {
        auto impl = std::make_shared<Impl>();
        impl->id = ids[i];
        impl->bounds = CGDisplayBounds(ids[i]);
        impl->primary = CGDisplayIsMain(ids[i]) != 0;
        impl->online = CGDisplayIsOnline(ids[i]) != 0;
        out.emplace_back(std::move(impl));
    }
    return out;
}

Display Display::primary() {
    auto list = all();
    if (list.empty()) throw std::runtime_error("not found");
    for (auto& d : list) {
        if (d.is_primary()) return d;
    }
    return list.front();
}

size_t Display::width() const { return impl_ ? static_cast<size_t>(impl_->bounds.size.width) : 0; }
size_t Display::height() const {
    return impl_ ? static_cast<size_t>(impl_->bounds.size.height) : 0;
}
std::pair<int64_t, int64_t> Display::origin() const {
    return impl_ ? std::make_pair(static_cast<int64_t>(impl_->bounds.origin.x),
                                  static_cast<int64_t>(impl_->bounds.origin.y))
                 : std::make_pair(int64_t(0), int64_t(0));
}
bool Display::is_online() const { return impl_ && impl_->online; }
bool Display::is_primary() const { return impl_ && impl_->primary; }
std::string Display::name() const { return ""; }

struct Capturer::Impl {
    Display display;
    bool use_yuv = false;
    std::vector<uint8_t> bgra;
    std::vector<uint8_t> yuv;
};

Capturer::Capturer(Display display, bool use_yuv) : impl_(std::make_unique<Impl>()) {
    impl_->display = std::move(display);
    impl_->use_yuv = use_yuv;
}

Capturer::~Capturer() = default;
Capturer::Capturer(Capturer&& other) noexcept = default;
Capturer& Capturer::operator=(Capturer&& other) noexcept = default;

size_t Capturer::width() const { return impl_ ? impl_->display.width() : 0; }
size_t Capturer::height() const { return impl_ ? impl_->display.height() : 0; }
bool Capturer::is_gdi() const { return false; }
bool Capturer::set_gdi() { return false; }
void Capturer::cancel_gdi() {}

FrameView Capturer::frame(uint32_t /*timeout_ms*/) {
    CGImageRef image = CGDisplayCreateImage(impl_->display.impl()->id);
    if (!image) {
        throw WouldBlockError();
    }
    const size_t w = CGImageGetWidth(image);
    const size_t h = CGImageGetHeight(image);
    const size_t bpr = CGImageGetBytesPerRow(image);
    CFDataRef data = CGDataProviderCopyData(CGImageGetDataProvider(image));
    if (!data) {
        CGImageRelease(image);
        throw WouldBlockError();
    }
    impl_->bgra.resize(w * h * 4);
    const uint8_t* ptr = CFDataGetBytePtr(data);
    for (size_t y = 0; y < h; ++y) {
        std::memcpy(impl_->bgra.data() + y * w * 4, ptr + y * bpr, w * 4);
    }
    CFRelease(data);
    CGImageRelease(image);
    if (impl_->use_yuv) {
        bgra_to_i420(w, h, impl_->bgra, impl_->yuv);
        return FrameView{impl_->yuv.data(), impl_->yuv.size()};
    }
    return FrameView{impl_->bgra.data(), impl_->bgra.size()};
}

}  // namespace scrap

#endif  // __APPLE__
