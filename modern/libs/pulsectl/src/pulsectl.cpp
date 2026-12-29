// SPDX-License-Identifier: AGPL-3.0-only
// pulsectl.cpp — implementation of libs/pulsectl on top of libpulse (Linux).
#include <pulsectl/pulsectl.hpp>

#if defined(__linux__)

#include <pulse/pulseaudio.h>

#include <algorithm>
#include <cmath>

namespace pulsectl {
namespace {

std::optional<std::string> opt_str(const char* s) {
    if (!s) return std::nullopt;
    return std::string(s);
}

std::optional<uint32_t> opt_idx(uint32_t idx) {
    if (idx == PA_INVALID_INDEX) return std::nullopt;
    return idx;
}

SampleSpec to_sample_spec(const pa_sample_spec& s) {
    return SampleSpec{static_cast<int>(s.format), s.rate, s.channels};
}

ChannelVolumes to_channel_volumes(const pa_cvolume& v) {
    ChannelVolumes out;
    out.channels = v.channels;
    const size_t n = std::min<size_t>(v.channels, out.values.size());
    for (size_t i = 0; i < n; ++i) {
        out.values[i] = v.values[i];
    }
    return out;
}

pa_cvolume from_channel_volumes(const ChannelVolumes& v) {
    pa_cvolume out;
    pa_cvolume_init(&out);
    out.channels = std::min<uint8_t>(v.channels, PA_CHANNELS_MAX);
    for (uint8_t i = 0; i < out.channels; ++i) {
        out.values[i] = v.values[i];
    }
    return out;
}

template <typename PortT>
DevicePortInfo to_port_info(const PortT* p) {
    DevicePortInfo out;
    out.name = opt_str(p->name);
    out.description = opt_str(p->description);
    out.priority = p->priority;
    out.available = p->available;
    return out;
}

DevState to_dev_state(pa_sink_state_t s) {
    switch (s) {
        case PA_SINK_RUNNING: return DevState::Running;
        case PA_SINK_IDLE: return DevState::Idle;
        case PA_SINK_SUSPENDED: return DevState::Suspended;
        default: return DevState::Invalid;
    }
}

DevState to_dev_state(pa_source_state_t s) {
    switch (s) {
        case PA_SOURCE_RUNNING: return DevState::Running;
        case PA_SOURCE_IDLE: return DevState::Idle;
        case PA_SOURCE_SUSPENDED: return DevState::Suspended;
        default: return DevState::Invalid;
    }
}

DeviceInfo from_sink(const pa_sink_info* info) {
    DeviceInfo d;
    d.index = info->index;
    d.name = opt_str(info->name);
    d.description = opt_str(info->description);
    d.sample_spec = to_sample_spec(info->sample_spec);
    d.owner_module = opt_idx(info->owner_module);
    d.volume = to_channel_volumes(info->volume);
    d.mute = info->mute != 0;
    d.monitor = info->monitor_source;
    d.monitor_name = opt_str(info->monitor_source_name);
    d.latency = static_cast<uint64_t>(info->latency);
    d.driver = opt_str(info->driver);
    d.configured_latency = static_cast<uint64_t>(info->configured_latency);
    d.base_volume = info->base_volume;
    d.state = to_dev_state(info->state);
    d.n_volume_steps = info->n_volume_steps;
    d.card = opt_idx(info->card);
    for (uint32_t i = 0; i < info->n_ports; ++i) {
        if (info->ports && info->ports[i]) {
            d.ports.push_back(to_port_info(info->ports[i]));
        }
    }
    if (info->active_port) {
        d.active_port = to_port_info(info->active_port);
    }
    return d;
}

DeviceInfo from_source(const pa_source_info* info) {
    DeviceInfo d;
    d.index = info->index;
    d.name = opt_str(info->name);
    d.description = opt_str(info->description);
    d.sample_spec = to_sample_spec(info->sample_spec);
    d.owner_module = opt_idx(info->owner_module);
    d.volume = to_channel_volumes(info->volume);
    d.mute = info->mute != 0;
    d.monitor = opt_idx(info->monitor_of_sink);
    d.monitor_name = opt_str(info->monitor_of_sink_name);
    d.latency = static_cast<uint64_t>(info->latency);
    d.driver = opt_str(info->driver);
    d.configured_latency = static_cast<uint64_t>(info->configured_latency);
    d.base_volume = info->base_volume;
    d.state = to_dev_state(info->state);
    d.n_volume_steps = info->n_volume_steps;
    d.card = opt_idx(info->card);
    for (uint32_t i = 0; i < info->n_ports; ++i) {
        if (info->ports && info->ports[i]) {
            d.ports.push_back(to_port_info(info->ports[i]));
        }
    }
    if (info->active_port) {
        d.active_port = to_port_info(info->active_port);
    }
    return d;
}

ApplicationInfo from_sink_input(const pa_sink_input_info* info) {
    ApplicationInfo a;
    a.index = info->index;
    a.name = opt_str(info->name);
    a.owner_module = opt_idx(info->owner_module);
    a.client = opt_idx(info->client);
    a.connection_id = info->sink;
    a.sample_spec = to_sample_spec(info->sample_spec);
    a.volume = to_channel_volumes(info->volume);
    a.buffer_usec = static_cast<uint64_t>(info->buffer_usec);
    a.connection_usec = static_cast<uint64_t>(info->sink_usec);
    a.resample_method = opt_str(info->resample_method);
    a.driver = opt_str(info->driver);
    a.mute = info->mute != 0;
    a.corked = info->corked != 0;
    a.has_volume = info->has_volume != 0;
    a.volume_writable = info->volume_writable != 0;
    return a;
}

ApplicationInfo from_source_output(const pa_source_output_info* info) {
    ApplicationInfo a;
    a.index = info->index;
    a.name = opt_str(info->name);
    a.owner_module = opt_idx(info->owner_module);
    a.client = opt_idx(info->client);
    a.connection_id = info->source;
    a.sample_spec = to_sample_spec(info->sample_spec);
    a.volume = to_channel_volumes(info->volume);
    a.buffer_usec = static_cast<uint64_t>(info->buffer_usec);
    a.connection_usec = static_cast<uint64_t>(info->source_usec);
    a.resample_method = opt_str(info->resample_method);
    a.driver = opt_str(info->driver);
    a.mute = info->mute != 0;
    a.corked = info->corked != 0;
    a.has_volume = info->has_volume != 0;
    a.volume_writable = info->volume_writable != 0;
    return a;
}

ServerInfo from_server(const pa_server_info* info) {
    ServerInfo s;
    s.user_name = opt_str(info->user_name);
    s.host_name = opt_str(info->host_name);
    s.server_version = opt_str(info->server_version);
    s.server_name = opt_str(info->server_name);
    s.sample_spec = to_sample_spec(info->sample_spec);
    s.default_sink_name = opt_str(info->default_sink_name);
    s.default_source_name = opt_str(info->default_source_name);
    s.cookie = info->cookie;
    return s;
}

pa_volume_t volume_from_percent(double percent) {
    const double v = (percent * 100.0) * (static_cast<double>(PA_VOLUME_NORM) / 100.0);
    return static_cast<pa_volume_t>(std::max(0.0, v));
}

void success_cb(pa_context* /*c*/, int success, void* userdata) {
    if (userdata) {
        *static_cast<bool*>(userdata) = (success != 0);
    }
}

void server_info_cb(pa_context* /*c*/, const pa_server_info* info, void* userdata) {
    if (info && userdata) {
        *static_cast<std::optional<ServerInfo>*>(userdata) = from_server(info);
    }
}

void sink_list_cb(pa_context* /*c*/, const pa_sink_info* info, int eol, void* userdata) {
    if (eol == 0 && info && userdata) {
        static_cast<std::vector<DeviceInfo>*>(userdata)->push_back(from_sink(info));
    }
}

void source_list_cb(pa_context* /*c*/, const pa_source_info* info, int eol, void* userdata) {
    if (eol == 0 && info && userdata) {
        static_cast<std::vector<DeviceInfo>*>(userdata)->push_back(from_source(info));
    }
}

void sink_input_list_cb(pa_context* /*c*/, const pa_sink_input_info* info, int eol, void* userdata) {
    if (eol == 0 && info && userdata) {
        static_cast<std::vector<ApplicationInfo>*>(userdata)->push_back(from_sink_input(info));
    }
}

void source_output_list_cb(pa_context* /*c*/, const pa_source_output_info* info, int eol,
                           void* userdata) {
    if (eol == 0 && info && userdata) {
        static_cast<std::vector<ApplicationInfo>*>(userdata)->push_back(from_source_output(info));
    }
}

}  // namespace

// --- Handler ------------------------------------------------------------------

Handler Handler::connect(const std::string& name) {
    pa_proplist* proplist = pa_proplist_new();
    if (!proplist) {
        throw PulseCtlError(ErrorType::ConnectError, "Failed to create proplist");
    }
    pa_proplist_sets(proplist, PA_PROP_APPLICATION_NAME, name.c_str());

    pa_mainloop* ml = pa_mainloop_new();
    if (!ml) {
        pa_proplist_free(proplist);
        throw PulseCtlError(ErrorType::ConnectError, "Failed to create mainloop");
    }
    pa_context* ctx = pa_context_new_with_proplist(pa_mainloop_get_api(ml), "MainConn", proplist);
    pa_proplist_free(proplist);
    if (!ctx) {
        pa_mainloop_free(ml);
        throw PulseCtlError(ErrorType::ConnectError, "Failed to create new context");
    }

    if (pa_context_connect(ctx, nullptr, PA_CONTEXT_NOFLAGS, nullptr) < 0) {
        pa_context_unref(ctx);
        pa_mainloop_free(ml);
        throw PulseCtlError(ErrorType::ConnectError, "Failed to connect context");
    }

    while (true) {
        int retval = 0;
        const int r = pa_mainloop_iterate(ml, 1, &retval);
        if (r < 0) {
            pa_context_disconnect(ctx);
            pa_context_unref(ctx);
            pa_mainloop_free(ml);
            throw PulseCtlError(ErrorType::ConnectError, "Iterate state was not success");
        }
        const pa_context_state_t st = pa_context_get_state(ctx);
        if (st == PA_CONTEXT_READY) {
            break;
        }
        if (st == PA_CONTEXT_FAILED || st == PA_CONTEXT_TERMINATED) {
            pa_context_disconnect(ctx);
            pa_context_unref(ctx);
            pa_mainloop_free(ml);
            throw PulseCtlError(ErrorType::ConnectError, "Context state failed/terminated");
        }
    }

    return Handler(ml, ctx);
}

Handler::~Handler() {
    if (context_) {
        pa_context_disconnect(context_);
        pa_context_unref(context_);
        context_ = nullptr;
    }
    if (mainloop_) {
        pa_mainloop_quit(mainloop_, 0);
        pa_mainloop_free(mainloop_);
        mainloop_ = nullptr;
    }
}

Handler::Handler(Handler&& other) noexcept
    : mainloop_(other.mainloop_), context_(other.context_) {
    other.mainloop_ = nullptr;
    other.context_ = nullptr;
}

Handler& Handler::operator=(Handler&& other) noexcept {
    if (this != &other) {
        if (context_) {
            pa_context_disconnect(context_);
            pa_context_unref(context_);
        }
        if (mainloop_) {
            pa_mainloop_quit(mainloop_, 0);
            pa_mainloop_free(mainloop_);
        }
        mainloop_ = other.mainloop_;
        context_ = other.context_;
        other.mainloop_ = nullptr;
        other.context_ = nullptr;
    }
    return *this;
}

void Handler::wait_for_operation(pa_operation* op) {
    if (!op) {
        throw PulseCtlError(ErrorType::OperationError, "Null operation");
    }
    while (true) {
        int retval = 0;
        if (pa_mainloop_iterate(mainloop_, 1, &retval) < 0) {
            pa_operation_unref(op);
            throw PulseCtlError(ErrorType::OperationError, "Iterate failed");
        }
        const pa_operation_state_t st = pa_operation_get_state(op);
        if (st == PA_OPERATION_DONE) {
            pa_operation_unref(op);
            return;
        }
        if (st == PA_OPERATION_CANCELLED) {
            pa_operation_unref(op);
            throw PulseCtlError(ErrorType::OperationError, "Operation cancelled");
        }
    }
}

// --- SinkController -----------------------------------------------------------

SinkController SinkController::create() {
    return SinkController(Handler::connect("SinkController"));
}

ServerInfo SinkController::get_server_info() {
    std::optional<ServerInfo> info;
    handler_.wait_for_operation(
        pa_context_get_server_info(handler_.context(), server_info_cb, &info));
    if (!info) {
        throw PulseCtlError(ErrorType::GetInfoError, "Error getting information about the server");
    }
    return *info;
}

DeviceInfo SinkController::get_default_device() {
    const ServerInfo info = get_server_info();
    if (!info.default_sink_name) {
        throw PulseCtlError(ErrorType::GetInfoError, "No default sink");
    }
    return get_device_by_name(*info.default_sink_name);
}

bool SinkController::set_default_device(const std::string& name) {
    bool ok = false;
    handler_.wait_for_operation(
        pa_context_set_default_sink(handler_.context(), name.c_str(), success_cb, &ok));
    return ok;
}

std::vector<DeviceInfo> SinkController::list_devices() {
    std::vector<DeviceInfo> list;
    handler_.wait_for_operation(
        pa_context_get_sink_info_list(handler_.context(), sink_list_cb, &list));
    return list;
}

DeviceInfo SinkController::get_device_by_index(uint32_t index) {
    std::vector<DeviceInfo> list;
    handler_.wait_for_operation(
        pa_context_get_sink_info_by_index(handler_.context(), index, sink_list_cb, &list));
    if (list.empty()) {
        throw PulseCtlError(ErrorType::GetInfoError, "Error getting requested device");
    }
    return std::move(list.front());
}

DeviceInfo SinkController::get_device_by_name(const std::string& name) {
    std::vector<DeviceInfo> list;
    handler_.wait_for_operation(
        pa_context_get_sink_info_by_name(handler_.context(), name.c_str(), sink_list_cb, &list));
    if (list.empty()) {
        throw PulseCtlError(ErrorType::GetInfoError, "Error getting requested device");
    }
    return std::move(list.front());
}

void SinkController::set_device_volume_by_index(uint32_t index, const ChannelVolumes& volume) {
    pa_cvolume cv = from_channel_volumes(volume);
    try {
        handler_.wait_for_operation(
            pa_context_set_sink_volume_by_index(handler_.context(), index, &cv, nullptr, nullptr));
    } catch (...) {}
}

void SinkController::set_device_volume_by_name(const std::string& name,
                                               const ChannelVolumes& volume) {
    pa_cvolume cv = from_channel_volumes(volume);
    try {
        handler_.wait_for_operation(pa_context_set_sink_volume_by_name(
            handler_.context(), name.c_str(), &cv, nullptr, nullptr));
    } catch (...) {}
}

void SinkController::increase_device_volume_by_percent(uint32_t index, double delta) {
    try {
        DeviceInfo dev = get_device_by_index(index);
        pa_cvolume cv = from_channel_volumes(dev.volume);
        if (pa_cvolume_inc(&cv, volume_from_percent(delta))) {
            handler_.wait_for_operation(pa_context_set_sink_volume_by_index(
                handler_.context(), index, &cv, nullptr, nullptr));
        }
    } catch (...) {}
}

void SinkController::decrease_device_volume_by_percent(uint32_t index, double delta) {
    try {
        DeviceInfo dev = get_device_by_index(index);
        pa_cvolume cv = from_channel_volumes(dev.volume);
        if (pa_cvolume_dec(&cv, volume_from_percent(delta))) {
            handler_.wait_for_operation(pa_context_set_sink_volume_by_index(
                handler_.context(), index, &cv, nullptr, nullptr));
        }
    } catch (...) {}
}

std::vector<ApplicationInfo> SinkController::list_applications() {
    std::vector<ApplicationInfo> list;
    handler_.wait_for_operation(
        pa_context_get_sink_input_info_list(handler_.context(), sink_input_list_cb, &list));
    return list;
}

ApplicationInfo SinkController::get_app_by_index(uint32_t index) {
    std::vector<ApplicationInfo> list;
    handler_.wait_for_operation(
        pa_context_get_sink_input_info(handler_.context(), index, sink_input_list_cb, &list));
    if (list.empty()) {
        throw PulseCtlError(ErrorType::GetInfoError, "Error getting requested app");
    }
    return std::move(list.front());
}

void SinkController::increase_app_volume_by_percent(uint32_t index, double delta) {
    try {
        ApplicationInfo app = get_app_by_index(index);
        pa_cvolume cv = from_channel_volumes(app.volume);
        if (pa_cvolume_inc(&cv, volume_from_percent(delta))) {
            handler_.wait_for_operation(pa_context_set_sink_input_volume(
                handler_.context(), index, &cv, nullptr, nullptr));
        }
    } catch (...) {}
}

void SinkController::decrease_app_volume_by_percent(uint32_t index, double delta) {
    try {
        ApplicationInfo app = get_app_by_index(index);
        pa_cvolume cv = from_channel_volumes(app.volume);
        if (pa_cvolume_dec(&cv, volume_from_percent(delta))) {
            handler_.wait_for_operation(pa_context_set_sink_input_volume(
                handler_.context(), index, &cv, nullptr, nullptr));
        }
    } catch (...) {}
}

bool SinkController::move_app_by_index(uint32_t stream_index, uint32_t device_index) {
    bool ok = false;
    handler_.wait_for_operation(pa_context_move_sink_input_by_index(
        handler_.context(), stream_index, device_index, success_cb, &ok));
    return ok;
}

bool SinkController::move_app_by_name(uint32_t stream_index, const std::string& device_name) {
    bool ok = false;
    handler_.wait_for_operation(pa_context_move_sink_input_by_name(
        handler_.context(), stream_index, device_name.c_str(), success_cb, &ok));
    return ok;
}

bool SinkController::set_app_mute(uint32_t index, bool mute) {
    bool ok = false;
    handler_.wait_for_operation(pa_context_set_sink_input_mute(
        handler_.context(), index, mute ? 1 : 0, success_cb, &ok));
    return ok;
}

// --- SourceController ---------------------------------------------------------

SourceController SourceController::create() {
    return SourceController(Handler::connect("SourceController"));
}

ServerInfo SourceController::get_server_info() {
    std::optional<ServerInfo> info;
    handler_.wait_for_operation(
        pa_context_get_server_info(handler_.context(), server_info_cb, &info));
    if (!info) {
        throw PulseCtlError(ErrorType::GetInfoError, "Error getting server info");
    }
    return *info;
}

DeviceInfo SourceController::get_default_device() {
    const ServerInfo info = get_server_info();
    if (!info.default_source_name) {
        throw PulseCtlError(ErrorType::GetInfoError, "No default source");
    }
    return get_device_by_name(*info.default_source_name);
}

bool SourceController::set_default_device(const std::string& name) {
    bool ok = false;
    handler_.wait_for_operation(
        pa_context_set_default_source(handler_.context(), name.c_str(), success_cb, &ok));
    return ok;
}

std::vector<DeviceInfo> SourceController::list_devices() {
    std::vector<DeviceInfo> list;
    handler_.wait_for_operation(
        pa_context_get_source_info_list(handler_.context(), source_list_cb, &list));
    return list;
}

DeviceInfo SourceController::get_device_by_index(uint32_t index) {
    std::vector<DeviceInfo> list;
    handler_.wait_for_operation(
        pa_context_get_source_info_by_index(handler_.context(), index, source_list_cb, &list));
    if (list.empty()) {
        throw PulseCtlError(ErrorType::GetInfoError, "Error getting requested device");
    }
    return std::move(list.front());
}

DeviceInfo SourceController::get_device_by_name(const std::string& name) {
    std::vector<DeviceInfo> list;
    handler_.wait_for_operation(pa_context_get_source_info_by_name(
        handler_.context(), name.c_str(), source_list_cb, &list));
    if (list.empty()) {
        throw PulseCtlError(ErrorType::GetInfoError, "Error getting requested device");
    }
    return std::move(list.front());
}

void SourceController::set_device_volume_by_index(uint32_t index, const ChannelVolumes& volume) {
    pa_cvolume cv = from_channel_volumes(volume);
    try {
        handler_.wait_for_operation(pa_context_set_source_volume_by_index(
            handler_.context(), index, &cv, nullptr, nullptr));
    } catch (...) {}
}

void SourceController::set_device_volume_by_name(const std::string& name,
                                                 const ChannelVolumes& volume) {
    pa_cvolume cv = from_channel_volumes(volume);
    try {
        handler_.wait_for_operation(pa_context_set_source_volume_by_name(
            handler_.context(), name.c_str(), &cv, nullptr, nullptr));
    } catch (...) {}
}

void SourceController::increase_device_volume_by_percent(uint32_t index, double delta) {
    try {
        DeviceInfo dev = get_device_by_index(index);
        pa_cvolume cv = from_channel_volumes(dev.volume);
        if (pa_cvolume_inc(&cv, volume_from_percent(delta))) {
            handler_.wait_for_operation(pa_context_set_source_volume_by_index(
                handler_.context(), index, &cv, nullptr, nullptr));
        }
    } catch (...) {}
}

void SourceController::decrease_device_volume_by_percent(uint32_t index, double delta) {
    try {
        DeviceInfo dev = get_device_by_index(index);
        pa_cvolume cv = from_channel_volumes(dev.volume);
        if (pa_cvolume_dec(&cv, volume_from_percent(delta))) {
            handler_.wait_for_operation(pa_context_set_source_volume_by_index(
                handler_.context(), index, &cv, nullptr, nullptr));
        }
    } catch (...) {}
}

std::vector<ApplicationInfo> SourceController::list_applications() {
    std::vector<ApplicationInfo> list;
    handler_.wait_for_operation(
        pa_context_get_source_output_info_list(handler_.context(), source_output_list_cb, &list));
    return list;
}

ApplicationInfo SourceController::get_app_by_index(uint32_t index) {
    std::vector<ApplicationInfo> list;
    handler_.wait_for_operation(pa_context_get_source_output_info(
        handler_.context(), index, source_output_list_cb, &list));
    if (list.empty()) {
        throw PulseCtlError(ErrorType::GetInfoError, "Error getting requested app");
    }
    return std::move(list.front());
}

void SourceController::increase_app_volume_by_percent(uint32_t index, double delta) {
    try {
        ApplicationInfo app = get_app_by_index(index);
        pa_cvolume cv = from_channel_volumes(app.volume);
        if (pa_cvolume_inc(&cv, volume_from_percent(delta))) {
            handler_.wait_for_operation(pa_context_set_source_output_volume(
                handler_.context(), index, &cv, nullptr, nullptr));
        }
    } catch (...) {}
}

void SourceController::decrease_app_volume_by_percent(uint32_t index, double delta) {
    try {
        ApplicationInfo app = get_app_by_index(index);
        pa_cvolume cv = from_channel_volumes(app.volume);
        if (pa_cvolume_dec(&cv, volume_from_percent(delta))) {
            handler_.wait_for_operation(pa_context_set_source_output_volume(
                handler_.context(), index, &cv, nullptr, nullptr));
        }
    } catch (...) {}
}

bool SourceController::move_app_by_index(uint32_t stream_index, uint32_t device_index) {
    bool ok = false;
    handler_.wait_for_operation(pa_context_move_source_output_by_index(
        handler_.context(), stream_index, device_index, success_cb, &ok));
    return ok;
}

bool SourceController::move_app_by_name(uint32_t stream_index, const std::string& device_name) {
    bool ok = false;
    handler_.wait_for_operation(pa_context_move_source_output_by_name(
        handler_.context(), stream_index, device_name.c_str(), success_cb, &ok));
    return ok;
}

bool SourceController::set_app_mute(uint32_t index, bool mute) {
    bool ok = false;
    handler_.wait_for_operation(pa_context_set_source_mute_by_index(
        handler_.context(), index, mute ? 1 : 0, success_cb, &ok));
    return ok;
}

}  // namespace pulsectl

#else

namespace pulsectl {

Handler Handler::connect(const std::string&) {
    throw PulseCtlError(ErrorType::ConnectError, "PulseAudio is only supported on Linux");
}
Handler::~Handler() = default;
Handler::Handler(Handler&&) noexcept = default;
Handler& Handler::operator=(Handler&&) noexcept = default;
void Handler::wait_for_operation(pa_operation*) {}

SinkController SinkController::create() {
    throw PulseCtlError(ErrorType::ConnectError, "PulseAudio is only supported on Linux");
}
SourceController SourceController::create() {
    throw PulseCtlError(ErrorType::ConnectError, "PulseAudio is only supported on Linux");
}

}  // namespace pulsectl

#endif
