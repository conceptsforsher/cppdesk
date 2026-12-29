// SPDX-License-Identifier: AGPL-3.0-only
// screenshot.cpp — C++20 implementation of client-side PNG (Cairo) and PPM
// framebuffer screenshot export (modern src/client/screenshot.rs parity).
#include <rustdesk/client/client.hpp>

#include <cairo/cairo.h>

#include <fstream>
#include <sstream>

namespace rustdesk::client {

bool save_bgra_as_png(const std::filesystem::path& path, uint32_t width, uint32_t height,
                      const std::vector<uint8_t>& bgra) {
    if (width == 0 || height == 0 ||
        bgra.size() < static_cast<size_t>(width) * static_cast<size_t>(height) * 4) {
        return false;
    }
    std::vector<uint8_t> buf = bgra;
    const int stride = static_cast<int>(width) * 4;
    cairo_surface_t* surface = cairo_image_surface_create_for_data(
        buf.data(), CAIRO_FORMAT_ARGB32, static_cast<int>(width), static_cast<int>(height), stride);
    if (!surface || cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
        if (surface) cairo_surface_destroy(surface);
        return false;
    }
    const cairo_status_t st = cairo_surface_write_to_png(surface, path.c_str());
    cairo_surface_destroy(surface);
    return st == CAIRO_STATUS_SUCCESS;
}

bool save_bgra_as_ppm(const std::filesystem::path& path, uint32_t width, uint32_t height,
                      const std::vector<uint8_t>& bgra) {
    if (width == 0 || height == 0 ||
        bgra.size() < static_cast<size_t>(width) * static_cast<size_t>(height) * 4) {
        return false;
    }
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    std::ostringstream hdr;
    hdr << "P6\n" << width << " " << height << "\n255\n";
    const std::string h = hdr.str();
    ofs.write(h.data(), static_cast<std::streamsize>(h.size()));
    const size_t pixels = static_cast<size_t>(width) * static_cast<size_t>(height);
    std::vector<uint8_t> rgb;
    rgb.reserve(pixels * 3);
    for (size_t i = 0; i < pixels; ++i) {
        rgb.push_back(bgra[i * 4 + 2]);
        rgb.push_back(bgra[i * 4 + 1]);
        rgb.push_back(bgra[i * 4 + 0]);
    }
    ofs.write(reinterpret_cast<const char*>(rgb.data()), static_cast<std::streamsize>(rgb.size()));
    return ofs.good();
}

}  // namespace rustdesk::client
