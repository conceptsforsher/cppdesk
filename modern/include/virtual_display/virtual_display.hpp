// SPDX-License-Identifier: AGPL-3.0-only
// virtual_display.hpp — C++20 translation of modern libs/virtual_display
// (8cf2266, 1.5.5) plus cross-platform X11/RandR, Wayland, and Windows IDD
// backend abstractions.
#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace virtual_display {

inline constexpr const char* kLibNameVirtualDisplay = "dylib_virtual_display";

using DWORD = uint32_t;

struct MonitorMode {
    DWORD width = 0;
    DWORD height = 0;
    DWORD sync = 0;

    bool operator==(const MonitorMode&) const = default;
};

// C ABI function pointer types matching libs/virtual_display/src/lib.rs.
// Rust ResultType<()> maps to 0 = success, non-zero = error here.
using GetDriverInstallPathFn = const char* (*)();
using IsDeviceCreatedFn = bool (*)();
using CloseDeviceFn = void (*)();
using DownLoadDriverFn = int (*)();
using CreateDeviceFn = int (*)();
using InstallUpdateDriverFn = int (*)(bool* reboot_required);
using UninstallDriverFn = int (*)(bool* reboot_required);
using PlugInMonitorFn = int (*)(uint32_t monitor_index, uint32_t width, uint32_t height);
using PlugOutMonitorFn = int (*)(uint32_t monitor_index);
using UpdateMonitorModesFn = int (*)(uint32_t monitor_index, uint32_t count,
                                    const MonitorMode* modes);

enum class BackendKind {
    Auto,
    DynamicLibrary,
    X11RandR,
    Wayland,
    WindowsIdd,
    Mock,
};

// Returns the platform-specific dynamic library file name ("libdylib_virtual_display.so"
// on Linux, "dylib_virtual_display.dll" on Windows, "libdylib_virtual_display.dylib" on
// macOS), matching get_lib_name() in lib.rs.
std::string get_lib_name();

// Abstract virtual display backend.
class VirtualDisplayBackend {
public:
    virtual ~VirtualDisplayBackend() = default;

    virtual BackendKind kind() const = 0;
    virtual std::string name() const = 0;
    virtual bool is_available() const = 0;

    virtual std::optional<std::string> get_driver_install_path() const = 0;
    virtual bool is_device_created() const = 0;
    virtual void close_device() = 0;
    virtual void download_driver() = 0;
    virtual void create_device() = 0;
    virtual void install_update_driver(bool& reboot_required) = 0;
    virtual void uninstall_driver(bool& reboot_required) = 0;
    virtual void plug_in_monitor(uint32_t monitor_index, uint32_t width, uint32_t height) = 0;
    virtual void plug_out_monitor(uint32_t monitor_index) = 0;
    virtual void update_monitor_modes(uint32_t monitor_index,
                                      const std::vector<MonitorMode>& modes) = 0;
};

// Dynamic library wrapper mirroring LibWrapper from lib.rs.
class DynamicLibraryBackend : public VirtualDisplayBackend {
public:
    explicit DynamicLibraryBackend(std::string lib_path = get_lib_name());
    ~DynamicLibraryBackend() override;

    DynamicLibraryBackend(const DynamicLibraryBackend&) = delete;
    DynamicLibraryBackend& operator=(const DynamicLibraryBackend&) = delete;

    BackendKind kind() const override { return BackendKind::DynamicLibrary; }
    std::string name() const override;
    bool is_available() const override;

    std::optional<std::string> get_driver_install_path() const override;
    bool is_device_created() const override;
    void close_device() override;
    void download_driver() override;
    void create_device() override;
    void install_update_driver(bool& reboot_required) override;
    void uninstall_driver(bool& reboot_required) override;
    void plug_in_monitor(uint32_t monitor_index, uint32_t width, uint32_t height) override;
    void plug_out_monitor(uint32_t monitor_index) override;
    void update_monitor_modes(uint32_t monitor_index,
                              const std::vector<MonitorMode>& modes) override;

private:
    void* handle_ = nullptr;
    std::string lib_path_;

    GetDriverInstallPathFn get_driver_install_path_ = nullptr;
    IsDeviceCreatedFn is_device_created_ = nullptr;
    CloseDeviceFn close_device_ = nullptr;
    DownLoadDriverFn download_driver_ = nullptr;
    CreateDeviceFn create_device_ = nullptr;
    InstallUpdateDriverFn install_update_driver_ = nullptr;
    UninstallDriverFn uninstall_driver_ = nullptr;
    PlugInMonitorFn plug_in_monitor_ = nullptr;
    PlugOutMonitorFn plug_out_monitor_ = nullptr;
    UpdateMonitorModesFn update_monitor_modes_ = nullptr;
};

// Linux X11 RandR virtual display backend abstraction.
class X11RandRBackend : public VirtualDisplayBackend {
public:
    struct OutputState {
        uint32_t index = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        bool active = true;
        std::vector<MonitorMode> modes;
    };

    X11RandRBackend() = default;
    explicit X11RandRBackend(std::string display_name);

    BackendKind kind() const override { return BackendKind::X11RandR; }
    std::string name() const override { return "x11_randr"; }
    bool is_available() const override;

    std::optional<std::string> get_driver_install_path() const override;
    bool is_device_created() const override;
    void close_device() override;
    void download_driver() override;
    void create_device() override;
    void install_update_driver(bool& reboot_required) override;
    void uninstall_driver(bool& reboot_required) override;
    void plug_in_monitor(uint32_t monitor_index, uint32_t width, uint32_t height) override;
    void plug_out_monitor(uint32_t monitor_index) override;
    void update_monitor_modes(uint32_t monitor_index,
                              const std::vector<MonitorMode>& modes) override;

    const std::vector<OutputState>& outputs() const { return outputs_; }

private:
    std::string display_name_;
    bool device_created_ = false;
    std::vector<OutputState> outputs_;
};

// Linux Wayland headless virtual output backend abstraction.
class WaylandVirtualDisplayBackend : public VirtualDisplayBackend {
public:
    struct OutputState {
        uint32_t index = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        bool active = true;
        std::vector<MonitorMode> modes;
    };

    WaylandVirtualDisplayBackend() = default;
    explicit WaylandVirtualDisplayBackend(std::string socket_name);

    BackendKind kind() const override { return BackendKind::Wayland; }
    std::string name() const override { return "wayland_headless"; }
    bool is_available() const override;

    std::optional<std::string> get_driver_install_path() const override;
    bool is_device_created() const override;
    void close_device() override;
    void download_driver() override;
    void create_device() override;
    void install_update_driver(bool& reboot_required) override;
    void uninstall_driver(bool& reboot_required) override;
    void plug_in_monitor(uint32_t monitor_index, uint32_t width, uint32_t height) override;
    void plug_out_monitor(uint32_t monitor_index) override;
    void update_monitor_modes(uint32_t monitor_index,
                              const std::vector<MonitorMode>& modes) override;

    const std::vector<OutputState>& outputs() const { return outputs_; }

private:
    std::string socket_name_;
    bool device_created_ = false;
    std::vector<OutputState> outputs_;
};

// Windows Indirect Display Driver (IDD) backend abstraction.
class WindowsIddBackend : public VirtualDisplayBackend {
public:
    explicit WindowsIddBackend(std::string lib_path = get_lib_name());
    explicit WindowsIddBackend(std::shared_ptr<DynamicLibraryBackend> delegate);

    BackendKind kind() const override { return BackendKind::WindowsIdd; }
    std::string name() const override { return "windows_idd"; }
    bool is_available() const override;

    std::optional<std::string> get_driver_install_path() const override;
    bool is_device_created() const override;
    void close_device() override;
    void download_driver() override;
    void create_device() override;
    void install_update_driver(bool& reboot_required) override;
    void uninstall_driver(bool& reboot_required) override;
    void plug_in_monitor(uint32_t monitor_index, uint32_t width, uint32_t height) override;
    void plug_out_monitor(uint32_t monitor_index) override;
    void update_monitor_modes(uint32_t monitor_index,
                              const std::vector<MonitorMode>& modes) override;

private:
    std::shared_ptr<DynamicLibraryBackend> delegate_;
};

// Returns the default backend for the current platform (DynamicLibrary on Windows/macOS,
// Wayland or X11 RandR on Linux based on environment, falling back to DynamicLibrary).
std::shared_ptr<VirtualDisplayBackend> make_platform_backend();

// Manages monitor indices and delegates to a VirtualDisplayBackend.
class VirtualDisplayManager {
public:
    explicit VirtualDisplayManager(std::shared_ptr<VirtualDisplayBackend> backend = nullptr);

    const VirtualDisplayBackend& backend() const { return *backend_; }
    std::shared_ptr<VirtualDisplayBackend> backend_ptr() const { return backend_; }

    std::optional<std::string> get_driver_install_path() const;
    bool is_device_created() const;
    void close_device();
    void download_driver();
    void create_device();
    void install_update_driver(bool& reboot_required);
    void uninstall_driver(bool& reboot_required);
    void plug_in_monitor(uint32_t monitor_index);
    void plug_out_monitor(uint32_t monitor_index);
    void update_monitor_modes(uint32_t monitor_index, const std::vector<MonitorMode>& modes);

    bool is_monitor_plugged_in(uint32_t monitor_index) const;
    std::vector<uint32_t> active_monitors() const;
    void reset_monitor_state();

private:
    mutable std::mutex mutex_;
    std::shared_ptr<VirtualDisplayBackend> backend_;
    std::set<uint32_t> monitor_indices_;
};

// Free functions mirroring libs/virtual_display/src/lib.rs using a global backend.
std::shared_ptr<VirtualDisplayBackend> get_default_backend();
void set_default_backend(std::shared_ptr<VirtualDisplayBackend> backend);

std::optional<std::string> get_driver_install_path();
bool is_device_created();
void close_device();
void download_driver();
void create_device();
void install_update_driver(bool& reboot_required);
void uninstall_driver(bool& reboot_required);
void plug_in_monitor(uint32_t monitor_index);
void plug_out_monitor(uint32_t monitor_index);
void update_monitor_modes(uint32_t monitor_index, const std::vector<MonitorMode>& modes);
bool is_monitor_plugged_in(uint32_t monitor_index);
std::vector<uint32_t> active_monitors();
void reset_default_monitor_state();

}  // namespace virtual_display
