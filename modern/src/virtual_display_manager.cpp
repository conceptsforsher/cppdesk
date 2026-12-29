// SPDX-License-Identifier: AGPL-3.0-only
// virtual_display_manager.cpp — C++20 implementation of modern
// src/virtual_display_manager.rs (rustdesk@8cf2266, v1.5.5).
#include <rustdesk/virtual_display_manager.hpp>

#include <algorithm>

namespace rustdesk {

VirtualDisplayManager& VirtualDisplayManager::instance() {
    static VirtualDisplayManager mgr;
    return mgr;
}

VirtualDisplayManager::VirtualDisplayManager(
    std::shared_ptr<virtual_display::VirtualDisplayBackend> backend)
    : backend_(std::move(backend)) {
    if (!backend_) {
        backend_ = std::make_shared<virtual_display::X11RandRBackend>();
    }
}

VirtualDisplayManager::~VirtualDisplayManager() {
    plug_out_all();
}

void VirtualDisplayManager::set_backend(
    std::shared_ptr<virtual_display::VirtualDisplayBackend> backend) {
    std::lock_guard<std::mutex> lk(mu_);
    backend_ = std::move(backend);
    device_open_ = false;
    slots_.clear();
}

bool VirtualDisplayManager::is_supported() const {
    std::lock_guard<std::mutex> lk(mu_);
    return backend_ && backend_->is_available();
}

std::optional<uint32_t> VirtualDisplayManager::plug_in(int32_t conn_id, uint32_t width,
                                                       uint32_t height, uint32_t refresh_rate,
                                                       std::string& err_out) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!backend_ || !backend_->is_available()) {
        err_out = "Virtual display backend unavailable";
        return std::nullopt;
    }
    try {
        if (!device_open_) {
            backend_->create_device();
            device_open_ = true;
        }
        const uint32_t idx = next_index_++;
        backend_->plug_in_monitor(idx, width, height);
        const std::vector<virtual_display::MonitorMode> modes = {
            virtual_display::MonitorMode{width, height, refresh_rate > 0 ? refresh_rate : 60u}};
        backend_->update_monitor_modes(idx, modes);

        VirtualDisplaySlot slot;
        slot.index = idx;
        slot.width = width;
        slot.height = height;
        slot.refresh_rate = refresh_rate > 0 ? refresh_rate : 60u;
        slot.owner_conn_id = conn_id;
        slot.active = true;
        slots_[idx] = slot;
        return idx;
    } catch (const std::exception& e) {
        err_out = e.what();
        return std::nullopt;
    }
}

bool VirtualDisplayManager::change_resolution(uint32_t index, uint32_t width, uint32_t height,
                                              uint32_t refresh_rate, std::string& err_out) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = slots_.find(index);
    if (it == slots_.end() || !backend_) {
        err_out = "Virtual display index not found";
        return false;
    }
    try {
        const uint32_t rr = refresh_rate > 0 ? refresh_rate : 60u;
        backend_->update_monitor_modes(index, {virtual_display::MonitorMode{width, height, rr}});
        it->second.width = width;
        it->second.height = height;
        it->second.refresh_rate = rr;
        return true;
    } catch (const std::exception& e) {
        err_out = e.what();
        return false;
    }
}

bool VirtualDisplayManager::plug_out(uint32_t index, std::string& err_out) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = slots_.find(index);
    if (it == slots_.end()) {
        err_out = "Virtual display index not found";
        return false;
    }
    try {
        if (backend_) backend_->plug_out_monitor(index);
    } catch (const std::exception& e) {
        err_out = e.what();
    }
    slots_.erase(it);
    if (slots_.empty() && device_open_ && backend_) {
        try {
            backend_->close_device();
        } catch (...) {
        }
        device_open_ = false;
    }
    return true;
}

size_t VirtualDisplayManager::plug_out_for_connection(int32_t conn_id) {
    std::vector<uint32_t> to_remove;
    {
        std::lock_guard<std::mutex> lk(mu_);
        for (const auto& [idx, slot] : slots_) {
            if (slot.owner_conn_id == conn_id) to_remove.push_back(idx);
        }
    }
    std::string ignored;
    for (uint32_t idx : to_remove) {
        (void)plug_out(idx, ignored);
    }
    return to_remove.size();
}

void VirtualDisplayManager::plug_out_all() {
    std::lock_guard<std::mutex> lk(mu_);
    if (backend_) {
        for (const auto& [idx, slot] : slots_) {
            try {
                backend_->plug_out_monitor(idx);
            } catch (...) {
            }
        }
        if (device_open_) {
            try {
                backend_->close_device();
            } catch (...) {
            }
        }
    }
    slots_.clear();
    device_open_ = false;
}

std::vector<VirtualDisplaySlot> VirtualDisplayManager::active_displays() const {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<VirtualDisplaySlot> out;
    out.reserve(slots_.size());
    for (const auto& [idx, slot] : slots_) {
        out.push_back(slot);
    }
    std::sort(out.begin(), out.end(),
              [](const VirtualDisplaySlot& a, const VirtualDisplaySlot& b) {
                  return a.index < b.index;
              });
    return out;
}

}  // namespace rustdesk
