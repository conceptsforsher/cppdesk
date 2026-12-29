// SPDX-License-Identifier: AGPL-3.0-only
// dxgi.cpp — port of libs/scrap/src/dxgi/{mod,gdi}.rs for Windows (DXGI + GDI).
#ifdef _WIN32

#include <scrap/scrap.hpp>

#include <d3d11.h>
#include <dxgi1_2.h>
#include <windows.h>

#include <cstring>
#include <memory>
#include <stdexcept>
#include <vector>

namespace scrap {

namespace {

class CapturerGDI {
public:
    CapturerGDI(const std::wstring& device_name, int w, int h) : width_(w), height_(h) {
        if (device_name.empty()) {
            throw std::runtime_error("Empty display name");
        }
        screen_dc_ = CreateDCW(device_name.c_str(), nullptr, nullptr, nullptr);
        if (!screen_dc_) {
            throw std::runtime_error("Failed to create DC from monitor name");
        }
        dc_ = CreateCompatibleDC(screen_dc_);
        if (!dc_) {
            DeleteDC(screen_dc_);
            throw std::runtime_error("CreateCompatibleDC failed");
        }
        bmp_ = CreateCompatibleBitmap(screen_dc_, width_, height_);
        if (!bmp_) {
            DeleteDC(dc_);
            DeleteDC(screen_dc_);
            throw std::runtime_error("CreateCompatibleBitmap failed");
        }
        HGDIOBJ res = SelectObject(dc_, bmp_);
        if (!res || res == HGDI_ERROR) {
            DeleteObject(bmp_);
            DeleteDC(dc_);
            DeleteDC(screen_dc_);
            throw std::runtime_error("SelectObject failed");
        }
    }

    ~CapturerGDI() {
        if (bmp_) DeleteObject(bmp_);
        if (dc_) DeleteDC(dc_);
        if (screen_dc_) DeleteDC(screen_dc_);
    }

    void capture(std::vector<uint8_t>& out) {
        if (!BitBlt(dc_, 0, 0, width_, height_, screen_dc_, 0, 0, SRCCOPY)) {
            throw std::runtime_error("BitBlt failed");
        }
        const int stride = width_ * 4;
        const size_t size = static_cast<size_t>(stride) * static_cast<size_t>(height_);
        std::vector<uint8_t> tmp(size, 0);
        out.resize(size);

        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = width_;
        bmi.bmiHeader.biHeight = height_;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        bmi.bmiHeader.biSizeImage = static_cast<DWORD>(size);

        if (!GetDIBits(dc_, bmp_, 0, static_cast<UINT>(height_), out.data(), &bmi,
                       DIB_RGB_COLORS)) {
            throw std::runtime_error("GetDIBits failed");
        }
        argb_mirror(out.data(), stride, tmp.data(), stride, width_, height_);
        argb_rotate(tmp.data(), stride, out.data(), stride, width_, height_, 180);
    }

private:
    HDC screen_dc_ = nullptr;
    HDC dc_ = nullptr;
    HBITMAP bmp_ = nullptr;
    int width_ = 0;
    int height_ = 0;
};

}  // namespace

struct Display::Impl {
    IDXGIAdapter1* adapter = nullptr;
    IDXGIOutput1* output = nullptr;
    DXGI_OUTPUT_DESC desc{};
    bool primary = false;
    bool online = true;

    ~Impl() {
        if (output) output->Release();
        if (adapter) adapter->Release();
    }
};

Display::Display() = default;
Display::Display(std::shared_ptr<Impl> impl) : impl_(std::move(impl)) {}
Display::~Display() = default;

std::vector<Display> Display::all() {
    IDXGIFactory1* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))) ||
        !factory) {
        throw std::runtime_error("CreateDXGIFactory1 failed");
    }
    std::vector<Display> out;
    for (UINT a = 0;; ++a) {
        IDXGIAdapter1* adapter = nullptr;
        if (factory->EnumAdapters1(a, &adapter) == DXGI_ERROR_NOT_FOUND) {
            break;
        }
        if (!adapter) continue;
        for (UINT o = 0;; ++o) {
            IDXGIOutput* base_out = nullptr;
            if (adapter->EnumOutputs(o, &base_out) == DXGI_ERROR_NOT_FOUND) {
                break;
            }
            if (!base_out) continue;
            DXGI_OUTPUT_DESC desc{};
            if (SUCCEEDED(base_out->GetDesc(&desc)) && desc.AttachedToDesktop) {
                IDXGIOutput1* out1 = nullptr;
                if (SUCCEEDED(base_out->QueryInterface(__uuidof(IDXGIOutput1),
                                                       reinterpret_cast<void**>(&out1)))) {
                    auto impl = std::make_shared<Impl>();
                    adapter->AddRef();
                    impl->adapter = adapter;
                    impl->output = out1;
                    impl->desc = desc;
                    impl->primary = (desc.DesktopCoordinates.left == 0 &&
                                     desc.DesktopCoordinates.top == 0);
                    impl->online = true;
                    out.emplace_back(std::move(impl));
                }
            }
            base_out->Release();
        }
        adapter->Release();
    }
    factory->Release();
    return out;
}

Display Display::primary() {
    auto list = all();
    if (list.empty()) {
        throw std::runtime_error("not found");
    }
    for (auto& d : list) {
        if (d.is_primary()) return d;
    }
    return list.front();
}

size_t Display::width() const {
    if (!impl_) return 0;
    return static_cast<size_t>(impl_->desc.DesktopCoordinates.right -
                               impl_->desc.DesktopCoordinates.left);
}

size_t Display::height() const {
    if (!impl_) return 0;
    return static_cast<size_t>(impl_->desc.DesktopCoordinates.bottom -
                               impl_->desc.DesktopCoordinates.top);
}

std::pair<int64_t, int64_t> Display::origin() const {
    if (!impl_) return {0, 0};
    return {impl_->desc.DesktopCoordinates.left, impl_->desc.DesktopCoordinates.top};
}

bool Display::is_online() const { return impl_ && impl_->online; }
bool Display::is_primary() const { return impl_ && impl_->primary; }

std::string Display::name() const {
    if (!impl_) return "";
    std::string out;
    for (wchar_t ch : impl_->desc.DeviceName) {
        if (ch == 0) break;
        out.push_back(static_cast<char>(ch));
    }
    return out;
}

struct Capturer::Impl {
    Display display;
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    IDXGIOutputDuplication* duplication = nullptr;
    std::unique_ptr<CapturerGDI> gdi;
    bool use_yuv = false;
    std::vector<uint8_t> bgra;
    std::vector<uint8_t> yuv;

    ~Impl() {
        if (duplication) duplication->Release();
        if (context) context->Release();
        if (device) device->Release();
    }
};

Capturer::Capturer(Display display, bool use_yuv) : impl_(std::make_unique<Impl>()) {
    impl_->display = std::move(display);
    impl_->use_yuv = use_yuv;
    const auto& d = *impl_->display.impl();
    HRESULT hr = D3D11CreateDevice(d.adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
                                   D3D11_SDK_VERSION, &impl_->device, nullptr, &impl_->context);
    if (SUCCEEDED(hr)) {
        hr = d.output->DuplicateOutput(impl_->device, &impl_->duplication);
    }
    if (FAILED(hr)) {
        impl_->gdi = std::make_unique<CapturerGDI>(d.desc.DeviceName,
                                                   static_cast<int>(impl_->display.width()),
                                                   static_cast<int>(impl_->display.height()));
    }
}

Capturer::~Capturer() = default;
Capturer::Capturer(Capturer&& other) noexcept = default;
Capturer& Capturer::operator=(Capturer&& other) noexcept = default;

size_t Capturer::width() const { return impl_ ? impl_->display.width() : 0; }
size_t Capturer::height() const { return impl_ ? impl_->display.height() : 0; }

bool Capturer::is_gdi() const { return impl_ && impl_->gdi != nullptr; }

bool Capturer::set_gdi() {
    if (!impl_) return false;
    if (impl_->gdi) return true;
    try {
        const auto& d = *impl_->display.impl();
        impl_->gdi = std::make_unique<CapturerGDI>(d.desc.DeviceName,
                                                   static_cast<int>(impl_->display.width()),
                                                   static_cast<int>(impl_->display.height()));
        return true;
    } catch (...) {
        return false;
    }
}

void Capturer::cancel_gdi() {
    if (impl_) impl_->gdi.reset();
}

FrameView Capturer::frame(uint32_t timeout_ms) {
    const size_t w = width();
    const size_t h = height();
    if (impl_->gdi) {
        impl_->gdi->capture(impl_->bgra);
    } else if (impl_->duplication) {
        DXGI_OUTDUPL_FRAME_INFO info{};
        IDXGIResource* res = nullptr;
        HRESULT hr = impl_->duplication->AcquireNextFrame(timeout_ms, &info, &res);
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
            throw WouldBlockError();
        }
        if (FAILED(hr) || !res) {
            throw std::runtime_error("AcquireNextFrame failed");
        }
        ID3D11Texture2D* tex = nullptr;
        hr = res->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&tex));
        res->Release();
        if (FAILED(hr) || !tex) {
            impl_->duplication->ReleaseFrame();
            throw std::runtime_error("QueryInterface ID3D11Texture2D failed");
        }
        D3D11_TEXTURE2D_DESC td{};
        tex->GetDesc(&td);
        td.Usage = D3D11_USAGE_STAGING;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        td.BindFlags = 0;
        td.MiscFlags = 0;
        ID3D11Texture2D* staging = nullptr;
        hr = impl_->device->CreateTexture2D(&td, nullptr, &staging);
        if (SUCCEEDED(hr) && staging) {
            impl_->context->CopyResource(staging, tex);
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (SUCCEEDED(impl_->context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped))) {
                impl_->bgra.resize(w * h * 4);
                const auto* src = static_cast<const uint8_t*>(mapped.pData);
                for (size_t y = 0; y < h; ++y) {
                    std::memcpy(impl_->bgra.data() + y * w * 4, src + y * mapped.RowPitch, w * 4);
                }
                impl_->context->Unmap(staging, 0);
            }
            staging->Release();
        }
        tex->Release();
        impl_->duplication->ReleaseFrame();
    }
    if (impl_->use_yuv) {
        bgra_to_i420(w, h, impl_->bgra, impl_->yuv);
        return FrameView{impl_->yuv.data(), impl_->yuv.size()};
    }
    return FrameView{impl_->bgra.data(), impl_->bgra.size()};
}

}  // namespace scrap

#endif  // _WIN32
