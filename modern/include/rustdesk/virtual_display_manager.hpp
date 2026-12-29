// SPDX-License-Identifier: AGPL-3.0-only
// virtual_display_manager.hpp — C++20 translation of modern
// src/virtual_display_manager.rs (rustdesk@8cf2266, v1.5.5).
#pragma once

#include <virtual_display/virtual_display.hpp>

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace rustdesk {

struct VirtualDisplaySlot {
    uint32_t index = 0;
    uint32_t width = 1920;
    uint32_t height = 1080;
    uint32_t refresh_rate = 60;
    int32_t owner_conn_id = 0;
    bool active = false;
};

class VirtualDisplayManager {
public:
    static VirtualDisplayManager& instance();

    explicit VirtualDisplayManager(
        std::shared_ptr<virtual_display::VirtualDisplayBackend> backend = nullptr);
    ~VirtualDisplayManager();

    void set_backend(std::shared_ptr<virtual_display::VirtualDisplayBackend> backend);
    bool is_supported() const;

    // Creates a virtual monitor for `conn_id` at `width x height @ refresh_rate` and returns its index.
    std::optional<uint32_t> plug_in(int32_t conn_id, uint32_t width, uint32_t height,
                                    uint32_t refresh_rate, std::string& err_out);

    // Updates modes for an active virtual monitor.
    bool change_resolution(uint32_t index, uint32_t width, uint32_t height,
                           uint32_t refresh_rate, std::string& err_out);

    // Unplugs a single virtual monitor by index.
    bool plug_out(uint32_t index, std::string& err_out);

    // Unplugs all virtual monitors created by `conn_id`.
    size_t plug_out_for_connection(int32_t conn_id);

    // Unplugs all active virtual monitors and closes the device.
    void plug_out_all();

    std::vector<VirtualDisplaySlot> active_displays() const;

private:
    mutable std::mutex mu_;
    std::shared_ptr<virtual_display::VirtualDisplayBackend> backend_;
    bool device_open_ = false;
    uint32_t next_index_ = 0;
    std::unordered_map<uint32_t, VirtualDisplaySlot> slots_;
};

}  // namespace rustdesk
