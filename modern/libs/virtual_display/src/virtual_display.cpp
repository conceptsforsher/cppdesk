// SPDX-License-Identifier: AGPL-3.0-only
// virtual_display.cpp — C++20 translation of modern libs/virtual_display
// (8cf2266, 1.5.5) plus X11/RandR, Wayland, and Windows IDD backend abstractions.

#include <virtual_display/virtual_display.hpp>

#include <algorithm>
#include <cstdlib>
#include <stdexcept>
#include <utility>

#if !defined(_WIN32)
#include <dlfcn.h>
#endif

namespace virtual_display {
namespace {

template <typename Fn>
Fn load_symbol(void* handle, const char* name) {
    if (handle == nullptr) return nullptr;
#if !defined(_WIN32)
    return reinterpret_cast<Fn>(dlsym(handle, name));
#else
    (void)name;
    return nullptr;
#endif
}

std::string env_non_empty(const char* key) {
    const char* val = std::getenv(key);
    return (val != nullptr) ? std::string(val) : std::string();
}

bool is_backend_available_env(const std::string& explicit_name, const char* env_key) {
    if (!explicit_name.empty()) return true;
    return !env_non_empty(env_key).empty();
}

void upsert_output(std::vector<X11RandRBackend::OutputState>& outputs, uint32_t index,
                   uint32_t width, uint32_t height) {
    for (auto& out : outputs) {
        if (out.index == index) {
            out.width = width;
            out.height = height;
            out.active = true;
            return;
        }
    }
    X11RandRBackend::OutputState state{};
    state.index = index;
    state.width = width;
    state.height = height;
    state.active = true;
    state.modes.push_back(MonitorMode{width, height, 60});
    outputs.push_back(std::move(state));
}

void deactivate_output(std::vector<X11RandRBackend::OutputState>& outputs, uint32_t index) {
    for (auto& out : outputs) {
        if (out.index == index) {
            out.active = false;
            return;
        }
    }
    throw std::runtime_error("monitor index not found: " + std::to_string(index));
}

void set_output_modes(std::vector<X11RandRBackend::OutputState>& outputs, uint32_t index,
                      const std::vector<MonitorMode>& modes) {
    for (auto& out : outputs) {
        if (out.index == index) {
            out.modes = modes;
            return;
        }
    }
    throw std::runtime_error("monitor index not found: " + std::to_string(index));
}

void upsert_wayland_output(std::vector<WaylandVirtualDisplayBackend::OutputState>& outputs,
                           uint32_t index, uint32_t width, uint32_t height) {
    for (auto& out : outputs) {
        if (out.index == index) {
            out.width = width;
            out.height = height;
            out.active = true;
            return;
        }
    }
    WaylandVirtualDisplayBackend::OutputState state{};
    state.index = index;
    state.width = width;
    state.height = height;
    state.active = true;
    state.modes.push_back(MonitorMode{width, height, 60});
    outputs.push_back(std::move(state));
}

void deactivate_wayland_output(std::vector<WaylandVirtualDisplayBackend::OutputState>& outputs,
                               uint32_t index) {
    for (auto& out : outputs) {
        if (out.index == index) {
            out.active = false;
            return;
        }
    }
    throw std::runtime_error("wayland output index not found: " + std::to_string(index));
}

void set_wayland_output_modes(std::vector<WaylandVirtualDisplayBackend::OutputState>& outputs,
                              uint32_t index, const std::vector<MonitorMode>& modes) {
    for (auto& out : outputs) {
        if (out.index == index) {
            out.modes = modes;
            return;
        }
    }
    throw std::runtime_error("wayland output index not found: " + std::to_string(index));
}

// Global state mirroring LIB_WRAPPER and MONITOR_INDICES from lib.rs.
std::mutex g_state_mutex;
std::shared_ptr<VirtualDisplayBackend> g_backend;
std::set<uint32_t> g_monitor_indices;

std::shared_ptr<VirtualDisplayBackend>& ensure_backend_locked() {
    if (!g_backend) {
        g_backend = make_platform_backend();
    }
    return g_backend;
}

}  // namespace

std::string get_lib_name() {
#if defined(_WIN32)
    return "dylib_virtual_display.dll";
#elif defined(__APPLE__)
    return "libdylib_virtual_display.dylib";
#else
    return "libdylib_virtual_display.so";
#endif
}

// --- DynamicLibraryBackend ---------------------------------------------------

DynamicLibraryBackend::DynamicLibraryBackend(std::string lib_path)
    : lib_path_(std::move(lib_path)) {
#if !defined(_WIN32)
    handle_ = dlopen(lib_path_.c_str(), RTLD_LAZY | RTLD_LOCAL);
    if (handle_ != nullptr) {
        get_driver_install_path_ =
            load_symbol<GetDriverInstallPathFn>(handle_, "get_driver_install_path");
        is_device_created_ = load_symbol<IsDeviceCreatedFn>(handle_, "is_device_created");
        close_device_ = load_symbol<CloseDeviceFn>(handle_, "close_device");
        download_driver_ = load_symbol<DownLoadDriverFn>(handle_, "download_driver");
        create_device_ = load_symbol<CreateDeviceFn>(handle_, "create_device");
        install_update_driver_ =
            load_symbol<InstallUpdateDriverFn>(handle_, "install_update_driver");
        uninstall_driver_ = load_symbol<UninstallDriverFn>(handle_, "uninstall_driver");
        plug_in_monitor_ = load_symbol<PlugInMonitorFn>(handle_, "plug_in_monitor");
        plug_out_monitor_ = load_symbol<PlugOutMonitorFn>(handle_, "plug_out_monitor");
        update_monitor_modes_ =
            load_symbol<UpdateMonitorModesFn>(handle_, "update_monitor_modes");
    }
#endif
}

DynamicLibraryBackend::~DynamicLibraryBackend() {
#if !defined(_WIN32)
    if (handle_ != nullptr) {
        dlclose(handle_);
        handle_ = nullptr;
    }
#endif
}

std::string DynamicLibraryBackend::name() const {
    return "dynamic_library:" + lib_path_;
}

bool DynamicLibraryBackend::is_available() const {
    return handle_ != nullptr;
}

std::optional<std::string> DynamicLibraryBackend::get_driver_install_path() const {
    if (get_driver_install_path_ == nullptr) return std::nullopt;
    const char* path = get_driver_install_path_();
    if (path == nullptr) return std::nullopt;
    return std::string(path);
}

bool DynamicLibraryBackend::is_device_created() const {
    if (is_device_created_ == nullptr) return false;
    return is_device_created_();
}

void DynamicLibraryBackend::close_device() {
    if (close_device_ != nullptr) {
        close_device_();
    }
}

void DynamicLibraryBackend::download_driver() {
    if (download_driver_ == nullptr) {
        throw std::runtime_error("download_driver method not found");
    }
    if (download_driver_() != 0) {
        throw std::runtime_error("download_driver failed");
    }
}

void DynamicLibraryBackend::create_device() {
    if (create_device_ == nullptr) {
        throw std::runtime_error("create_device method not found");
    }
    if (create_device_() != 0) {
        throw std::runtime_error("create_device failed");
    }
}

void DynamicLibraryBackend::install_update_driver(bool& reboot_required) {
    if (install_update_driver_ == nullptr) {
        throw std::runtime_error("install_update_driver method not found");
    }
    if (install_update_driver_(&reboot_required) != 0) {
        throw std::runtime_error("install_update_driver failed");
    }
}

void DynamicLibraryBackend::uninstall_driver(bool& reboot_required) {
    if (uninstall_driver_ == nullptr) {
        throw std::runtime_error("uninstall_driver method not found");
    }
    if (uninstall_driver_(&reboot_required) != 0) {
        throw std::runtime_error("uninstall_driver failed");
    }
}

void DynamicLibraryBackend::plug_in_monitor(uint32_t monitor_index, uint32_t width,
                                            uint32_t height) {
    if (plug_in_monitor_ == nullptr) {
        throw std::runtime_error("plug_in_monitor method not found");
    }
    if (plug_in_monitor_(monitor_index, width, height) != 0) {
        throw std::runtime_error("plug_in_monitor failed");
    }
}

void DynamicLibraryBackend::plug_out_monitor(uint32_t monitor_index) {
    if (plug_out_monitor_ == nullptr) {
        throw std::runtime_error("plug_out_monitor method not found");
    }
    if (plug_out_monitor_(monitor_index) != 0) {
        throw std::runtime_error("plug_out_monitor failed");
    }
}

void DynamicLibraryBackend::update_monitor_modes(uint32_t monitor_index,
                                                 const std::vector<MonitorMode>& modes) {
    if (update_monitor_modes_ == nullptr) {
        throw std::runtime_error("update_monitor_modes method not found");
    }
    const MonitorMode* data = modes.empty() ? nullptr : modes.data();
    if (update_monitor_modes_(monitor_index, static_cast<uint32_t>(modes.size()), data) != 0) {
        throw std::runtime_error("update_monitor_modes failed");
    }
}

// --- X11RandRBackend ---------------------------------------------------------

X11RandRBackend::X11RandRBackend(std::string display_name)
    : display_name_(std::move(display_name)) {}

bool X11RandRBackend::is_available() const {
    return is_backend_available_env(display_name_, "DISPLAY");
}

std::optional<std::string> X11RandRBackend::get_driver_install_path() const {
    return std::nullopt;
}

bool X11RandRBackend::is_device_created() const {
    return device_created_;
}

void X11RandRBackend::close_device() {
    device_created_ = false;
    outputs_.clear();
}

void X11RandRBackend::download_driver() {
    // Built-in X11 RandR backend has no external driver download.
}

void X11RandRBackend::create_device() {
    device_created_ = true;
}

void X11RandRBackend::install_update_driver(bool& reboot_required) {
    (void)reboot_required;
    device_created_ = true;
}

void X11RandRBackend::uninstall_driver(bool& reboot_required) {
    (void)reboot_required;
    device_created_ = false;
    outputs_.clear();
}

void X11RandRBackend::plug_in_monitor(uint32_t monitor_index, uint32_t width, uint32_t height) {
    device_created_ = true;
    upsert_output(outputs_, monitor_index, width, height);
}

void X11RandRBackend::plug_out_monitor(uint32_t monitor_index) {
    deactivate_output(outputs_, monitor_index);
}

void X11RandRBackend::update_monitor_modes(uint32_t monitor_index,
                                           const std::vector<MonitorMode>& modes) {
    set_output_modes(outputs_, monitor_index, modes);
}

// --- WaylandVirtualDisplayBackend --------------------------------------------

WaylandVirtualDisplayBackend::WaylandVirtualDisplayBackend(std::string socket_name)
    : socket_name_(std::move(socket_name)) {}

bool WaylandVirtualDisplayBackend::is_available() const {
    return is_backend_available_env(socket_name_, "WAYLAND_DISPLAY");
}

std::optional<std::string> WaylandVirtualDisplayBackend::get_driver_install_path() const {
    return std::nullopt;
}

bool WaylandVirtualDisplayBackend::is_device_created() const {
    return device_created_;
}

void WaylandVirtualDisplayBackend::close_device() {
    device_created_ = false;
    outputs_.clear();
}

void WaylandVirtualDisplayBackend::download_driver() {}

void WaylandVirtualDisplayBackend::create_device() {
    device_created_ = true;
}

void WaylandVirtualDisplayBackend::install_update_driver(bool& reboot_required) {
    (void)reboot_required;
    device_created_ = true;
}

void WaylandVirtualDisplayBackend::uninstall_driver(bool& reboot_required) {
    (void)reboot_required;
    device_created_ = false;
    outputs_.clear();
}

void WaylandVirtualDisplayBackend::plug_in_monitor(uint32_t monitor_index, uint32_t width,
                                                   uint32_t height) {
    device_created_ = true;
    upsert_wayland_output(outputs_, monitor_index, width, height);
}

void WaylandVirtualDisplayBackend::plug_out_monitor(uint32_t monitor_index) {
    deactivate_wayland_output(outputs_, monitor_index);
}

void WaylandVirtualDisplayBackend::update_monitor_modes(uint32_t monitor_index,
                                                        const std::vector<MonitorMode>& modes) {
    set_wayland_output_modes(outputs_, monitor_index, modes);
}

// --- WindowsIddBackend -------------------------------------------------------

WindowsIddBackend::WindowsIddBackend(std::string lib_path)
    : delegate_(std::make_shared<DynamicLibraryBackend>(std::move(lib_path))) {}

WindowsIddBackend::WindowsIddBackend(std::shared_ptr<DynamicLibraryBackend> delegate)
    : delegate_(std::move(delegate)) {}

bool WindowsIddBackend::is_available() const {
    return delegate_ != nullptr && delegate_->is_available();
}

std::optional<std::string> WindowsIddBackend::get_driver_install_path() const {
    return delegate_ ? delegate_->get_driver_install_path() : std::nullopt;
}

bool WindowsIddBackend::is_device_created() const {
    return delegate_ ? delegate_->is_device_created() : false;
}

void WindowsIddBackend::close_device() {
    if (delegate_) delegate_->close_device();
}

void WindowsIddBackend::download_driver() {
    if (!delegate_) throw std::runtime_error("download_driver method not found");
    delegate_->download_driver();
}

void WindowsIddBackend::create_device() {
    if (!delegate_) throw std::runtime_error("create_device method not found");
    delegate_->create_device();
}

void WindowsIddBackend::install_update_driver(bool& reboot_required) {
    if (!delegate_) throw std::runtime_error("install_update_driver method not found");
    delegate_->install_update_driver(reboot_required);
}

void WindowsIddBackend::uninstall_driver(bool& reboot_required) {
    if (!delegate_) throw std::runtime_error("uninstall_driver method not found");
    delegate_->uninstall_driver(reboot_required);
}

void WindowsIddBackend::plug_in_monitor(uint32_t monitor_index, uint32_t width, uint32_t height) {
    if (!delegate_) throw std::runtime_error("plug_in_monitor method not found");
    delegate_->plug_in_monitor(monitor_index, width, height);
}

void WindowsIddBackend::plug_out_monitor(uint32_t monitor_index) {
    if (!delegate_) throw std::runtime_error("plug_out_monitor method not found");
    delegate_->plug_out_monitor(monitor_index);
}

void WindowsIddBackend::update_monitor_modes(uint32_t monitor_index,
                                             const std::vector<MonitorMode>& modes) {
    if (!delegate_) throw std::runtime_error("update_monitor_modes method not found");
    delegate_->update_monitor_modes(monitor_index, modes);
}

// --- Platform backend factory ------------------------------------------------

std::shared_ptr<VirtualDisplayBackend> make_platform_backend() {
#if defined(_WIN32)
    return std::make_shared<WindowsIddBackend>();
#elif defined(__APPLE__)
    return std::make_shared<DynamicLibraryBackend>();
#else
    if (!env_non_empty("WAYLAND_DISPLAY").empty()) {
        return std::make_shared<WaylandVirtualDisplayBackend>();
    }
    if (!env_non_empty("DISPLAY").empty()) {
        return std::make_shared<X11RandRBackend>();
    }
    return std::make_shared<DynamicLibraryBackend>();
#endif
}

// --- VirtualDisplayManager ---------------------------------------------------

VirtualDisplayManager::VirtualDisplayManager(std::shared_ptr<VirtualDisplayBackend> backend)
    : backend_(backend ? std::move(backend) : make_platform_backend()) {}

std::optional<std::string> VirtualDisplayManager::get_driver_install_path() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return backend_->get_driver_install_path();
}

bool VirtualDisplayManager::is_device_created() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return backend_->is_device_created();
}

void VirtualDisplayManager::close_device() {
    std::lock_guard<std::mutex> lock(mutex_);
    backend_->close_device();
}

void VirtualDisplayManager::download_driver() {
    std::lock_guard<std::mutex> lock(mutex_);
    backend_->download_driver();
}

void VirtualDisplayManager::create_device() {
    std::lock_guard<std::mutex> lock(mutex_);
    backend_->create_device();
}

void VirtualDisplayManager::install_update_driver(bool& reboot_required) {
    std::lock_guard<std::mutex> lock(mutex_);
    backend_->install_update_driver(reboot_required);
}

void VirtualDisplayManager::uninstall_driver(bool& reboot_required) {
    std::lock_guard<std::mutex> lock(mutex_);
    backend_->uninstall_driver(reboot_required);
}

void VirtualDisplayManager::plug_in_monitor(uint32_t monitor_index) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (monitor_indices_.count(monitor_index) > 0) {
        return;
    }
    backend_->plug_in_monitor(monitor_index, 0, 20);
    monitor_indices_.insert(monitor_index);
}

void VirtualDisplayManager::plug_out_monitor(uint32_t monitor_index) {
    std::lock_guard<std::mutex> lock(mutex_);
    backend_->plug_out_monitor(monitor_index);
    monitor_indices_.erase(monitor_index);
}

void VirtualDisplayManager::update_monitor_modes(uint32_t monitor_index,
                                                 const std::vector<MonitorMode>& modes) {
    std::lock_guard<std::mutex> lock(mutex_);
    backend_->update_monitor_modes(monitor_index, modes);
}

bool VirtualDisplayManager::is_monitor_plugged_in(uint32_t monitor_index) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return monitor_indices_.count(monitor_index) > 0;
}

std::vector<uint32_t> VirtualDisplayManager::active_monitors() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return std::vector<uint32_t>(monitor_indices_.begin(), monitor_indices_.end());
}

void VirtualDisplayManager::reset_monitor_state() {
    std::lock_guard<std::mutex> lock(mutex_);
    monitor_indices_.clear();
}

// --- Global free functions (lib.rs parity) -----------------------------------

std::shared_ptr<VirtualDisplayBackend> get_default_backend() {
    std::lock_guard<std::mutex> lock(g_state_mutex);
    return ensure_backend_locked();
}

void set_default_backend(std::shared_ptr<VirtualDisplayBackend> backend) {
    std::lock_guard<std::mutex> lock(g_state_mutex);
    g_backend = backend ? std::move(backend) : make_platform_backend();
    g_monitor_indices.clear();
}

std::optional<std::string> get_driver_install_path() {
    std::lock_guard<std::mutex> lock(g_state_mutex);
    return ensure_backend_locked()->get_driver_install_path();
}

bool is_device_created() {
    std::lock_guard<std::mutex> lock(g_state_mutex);
    auto& backend = ensure_backend_locked();
    return backend ? backend->is_device_created() : false;
}

void close_device() {
    std::lock_guard<std::mutex> lock(g_state_mutex);
    auto& backend = ensure_backend_locked();
    if (backend) backend->close_device();
}

void download_driver() {
    std::lock_guard<std::mutex> lock(g_state_mutex);
    ensure_backend_locked()->download_driver();
}

void create_device() {
    std::lock_guard<std::mutex> lock(g_state_mutex);
    ensure_backend_locked()->create_device();
}

void install_update_driver(bool& reboot_required) {
    std::lock_guard<std::mutex> lock(g_state_mutex);
    ensure_backend_locked()->install_update_driver(reboot_required);
}

void uninstall_driver(bool& reboot_required) {
    std::lock_guard<std::mutex> lock(g_state_mutex);
    ensure_backend_locked()->uninstall_driver(reboot_required);
}

void plug_in_monitor(uint32_t monitor_index) {
    std::lock_guard<std::mutex> lock(g_state_mutex);
    if (g_monitor_indices.count(monitor_index) > 0) {
        return;
    }
    ensure_backend_locked()->plug_in_monitor(monitor_index, 0, 20);
    g_monitor_indices.insert(monitor_index);
}

void plug_out_monitor(uint32_t monitor_index) {
    std::lock_guard<std::mutex> lock(g_state_mutex);
    ensure_backend_locked()->plug_out_monitor(monitor_index);
    g_monitor_indices.erase(monitor_index);
}

void update_monitor_modes(uint32_t monitor_index, const std::vector<MonitorMode>& modes) {
    std::lock_guard<std::mutex> lock(g_state_mutex);
    ensure_backend_locked()->update_monitor_modes(monitor_index, modes);
}

bool is_monitor_plugged_in(uint32_t monitor_index) {
    std::lock_guard<std::mutex> lock(g_state_mutex);
    return g_monitor_indices.count(monitor_index) > 0;
}

std::vector<uint32_t> active_monitors() {
    std::lock_guard<std::mutex> lock(g_state_mutex);
    return std::vector<uint32_t>(g_monitor_indices.begin(), g_monitor_indices.end());
}

void reset_default_monitor_state() {
    std::lock_guard<std::mutex> lock(g_state_mutex);
    g_monitor_indices.clear();
}

}  // namespace virtual_display
