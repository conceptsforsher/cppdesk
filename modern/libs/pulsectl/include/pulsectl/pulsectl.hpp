// SPDX-License-Identifier: AGPL-3.0-only
// pulsectl.hpp — C++20 port of libs/pulsectl/src/{lib,errors,controllers/*}.rs.
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

struct pa_mainloop;
struct pa_context;
struct pa_operation;

namespace pulsectl {

enum class ErrorType {
    ConnectError,
    OperationError,
    GetInfoError,
};

class PulseCtlError : public std::runtime_error {
public:
    PulseCtlError(ErrorType type, const std::string& msg)
        : std::runtime_error(msg), type_(type) {}
    ErrorType type() const noexcept { return type_; }

private:
    ErrorType type_;
};

// Device state (SinkState / SourceState).
enum class DevState : int {
    Invalid = -1,
    Running = 0,
    Idle = 1,
    Suspended = 2,
};

struct DevicePortInfo {
    std::optional<std::string> name;
    std::optional<std::string> description;
    uint32_t priority = 0;
    int available = 0;
};

struct ChannelVolumes {
    uint8_t channels = 0;
    std::array<uint32_t, 32> values{};
};

struct SampleSpec {
    int format = 0;
    uint32_t rate = 0;
    uint8_t channels = 0;
};

struct DeviceInfo {
    uint32_t index = 0;
    std::optional<std::string> name;
    std::optional<std::string> description;
    SampleSpec sample_spec;
    std::optional<uint32_t> owner_module;
    ChannelVolumes volume;
    bool mute = false;
    std::optional<uint32_t> monitor;
    std::optional<std::string> monitor_name;
    uint64_t latency = 0;
    std::optional<std::string> driver;
    uint64_t configured_latency = 0;
    uint32_t base_volume = 0;
    DevState state = DevState::Invalid;
    uint32_t n_volume_steps = 0;
    std::optional<uint32_t> card;
    std::vector<DevicePortInfo> ports;
    std::optional<DevicePortInfo> active_port;
};

struct ApplicationInfo {
    uint32_t index = 0;
    std::optional<std::string> name;
    std::optional<uint32_t> owner_module;
    std::optional<uint32_t> client;
    uint32_t connection_id = 0;
    SampleSpec sample_spec;
    ChannelVolumes volume;
    uint64_t buffer_usec = 0;
    uint64_t connection_usec = 0;
    std::optional<std::string> resample_method;
    std::optional<std::string> driver;
    bool mute = false;
    bool corked = false;
    bool has_volume = false;
    bool volume_writable = false;
};

struct ServerInfo {
    std::optional<std::string> user_name;
    std::optional<std::string> host_name;
    std::optional<std::string> server_version;
    std::optional<std::string> server_name;
    SampleSpec sample_spec;
    std::optional<std::string> default_sink_name;
    std::optional<std::string> default_source_name;
    uint32_t cookie = 0;
};

// Low-level PulseAudio connection handler (Handler parity).
class Handler {
public:
    static Handler connect(const std::string& name);

    Handler() = default;
    ~Handler();

    Handler(const Handler&) = delete;
    Handler& operator=(const Handler&) = delete;
    Handler(Handler&& other) noexcept;
    Handler& operator=(Handler&& other) noexcept;

    void wait_for_operation(pa_operation* op);
    pa_context* context() const noexcept { return context_; }

private:
    Handler(pa_mainloop* ml, pa_context* ctx) : mainloop_(ml), context_(ctx) {}

    pa_mainloop* mainloop_ = nullptr;
    pa_context* context_ = nullptr;
};

// Playback device controller (SinkController parity).
class SinkController {
public:
    static SinkController create();

    ServerInfo get_server_info();
    DeviceInfo get_default_device();
    bool set_default_device(const std::string& name);

    std::vector<DeviceInfo> list_devices();
    DeviceInfo get_device_by_index(uint32_t index);
    DeviceInfo get_device_by_name(const std::string& name);
    void set_device_volume_by_index(uint32_t index, const ChannelVolumes& volume);
    void set_device_volume_by_name(const std::string& name, const ChannelVolumes& volume);
    void increase_device_volume_by_percent(uint32_t index, double delta);
    void decrease_device_volume_by_percent(uint32_t index, double delta);

    std::vector<ApplicationInfo> list_applications();
    ApplicationInfo get_app_by_index(uint32_t index);
    void increase_app_volume_by_percent(uint32_t index, double delta);
    void decrease_app_volume_by_percent(uint32_t index, double delta);
    bool move_app_by_index(uint32_t stream_index, uint32_t device_index);
    bool move_app_by_name(uint32_t stream_index, const std::string& device_name);
    bool set_app_mute(uint32_t index, bool mute);

private:
    explicit SinkController(Handler h) : handler_(std::move(h)) {}
    Handler handler_;
};

// Recording device and monitor controller (SourceController parity).
class SourceController {
public:
    static SourceController create();

    ServerInfo get_server_info();
    DeviceInfo get_default_device();
    bool set_default_device(const std::string& name);

    std::vector<DeviceInfo> list_devices();
    DeviceInfo get_device_by_index(uint32_t index);
    DeviceInfo get_device_by_name(const std::string& name);
    void set_device_volume_by_index(uint32_t index, const ChannelVolumes& volume);
    void set_device_volume_by_name(const std::string& name, const ChannelVolumes& volume);
    void increase_device_volume_by_percent(uint32_t index, double delta);
    void decrease_device_volume_by_percent(uint32_t index, double delta);

    std::vector<ApplicationInfo> list_applications();
    ApplicationInfo get_app_by_index(uint32_t index);
    void increase_app_volume_by_percent(uint32_t index, double delta);
    void decrease_app_volume_by_percent(uint32_t index, double delta);
    bool move_app_by_index(uint32_t stream_index, uint32_t device_index);
    bool move_app_by_name(uint32_t stream_index, const std::string& device_name);
    bool set_app_mute(uint32_t index, bool mute);

private:
    explicit SourceController(Handler h) : handler_(std::move(h)) {}
    Handler handler_;
};

}  // namespace pulsectl
