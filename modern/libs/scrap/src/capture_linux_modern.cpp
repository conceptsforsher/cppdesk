// SPDX-License-Identifier: AGPL-3.0-only
// capture_linux_modern.cpp — Linux DRM/KMS display enumeration, Wayland Portal/PipeWire probe,
// and V4L2 camera enumeration (libs/scrap/src/{common/drm_reader,wayland/*,common/camera}.rs).
#include <scrap/modern_codecs.hpp>

#if defined(__linux__)
#include <dbus/dbus.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <pipewire/pipewire.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#endif

#include <cstring>
#include <filesystem>
#include <string>

namespace scrap {

std::vector<DrmDisplayInfo> enumerate_drm_displays() {
    std::vector<DrmDisplayInfo> out;
#if defined(__linux__)
    for (int card = 0; card < 8; ++card) {
        const std::string path = "/dev/dri/card" + std::to_string(card);
        const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        drmModeRes* res = drmModeGetResources(fd);
        if (res) {
            for (int i = 0; i < res->count_connectors; ++i) {
                drmModeConnector* conn = drmModeGetConnector(fd, res->connectors[i]);
                if (!conn) continue;
                if (conn->connection == DRM_MODE_CONNECTED && conn->encoder_id != 0) {
                    drmModeEncoder* enc = drmModeGetEncoder(fd, conn->encoder_id);
                    if (enc && enc->crtc_id != 0) {
                        drmModeCrtc* crtc = drmModeGetCrtc(fd, enc->crtc_id);
                        if (crtc && crtc->mode_valid) {
                            DrmDisplayInfo info;
                            info.card_path = path;
                            info.crtc_id = crtc->crtc_id;
                            info.connector_id = conn->connector_id;
                            info.x = static_cast<int32_t>(crtc->x);
                            info.y = static_cast<int32_t>(crtc->y);
                            info.width = crtc->width;
                            info.height = crtc->height;
                            info.fb_id = crtc->buffer_id;
                            info.name = "DRM-" + std::to_string(card) + "-" + std::to_string(conn->connector_id);
                            out.push_back(std::move(info));
                        }
                        if (crtc) drmModeFreeCrtc(crtc);
                    }
                    if (enc) drmModeFreeEncoder(enc);
                }
                drmModeFreeConnector(conn);
            }
            drmModeFreeResources(res);
        }
        ::close(fd);
    }
#endif
    return out;
}

WaylandPortalStatus probe_wayland_portal_and_pipewire() {
    WaylandPortalStatus status;
#if defined(__linux__)
    status.pipewire_linked = true;
    const char* pw_ver = pw_get_library_version();
    status.pipewire_version = pw_ver ? pw_ver : "";

    DBusError err;
    dbus_error_init(&err);
    DBusConnection* conn = dbus_bus_get(DBUS_BUS_SESSION, &err);
    if (conn && !dbus_error_is_set(&err)) {
        status.dbus_available = true;
        dbus_bool_t has_portal = dbus_bus_name_has_owner(conn, "org.freedesktop.portal.Desktop", &err);
        if (!dbus_error_is_set(&err) && has_portal) {
            status.screencast_portal_available = true;
            status.remote_desktop_portal_available = true;
        }
        dbus_connection_unref(conn);
    }
    dbus_error_free(&err);
#endif
    return status;
}

std::vector<CameraInfo> enumerate_v4l2_cameras() {
    std::vector<CameraInfo> out;
#if defined(__linux__)
    for (uint32_t idx = 0; idx < 16; ++idx) {
        const std::string dev = "/dev/video" + std::to_string(idx);
        const int fd = ::open(dev.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        v4l2_capability cap{};
        if (::ioctl(fd, VIDIOC_QUERYCAP, &cap) == 0) {
            const uint32_t caps = (cap.capabilities & V4L2_CAP_DEVICE_CAPS)
                                      ? cap.device_caps
                                      : cap.capabilities;
            if (caps & V4L2_CAP_VIDEO_CAPTURE) {
                CameraInfo info;
                info.index = idx;
                info.device_path = dev;
                info.name = reinterpret_cast<const char*>(cap.card);
                info.driver = reinterpret_cast<const char*>(cap.driver);
                v4l2_format fmt{};
                fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
                if (::ioctl(fd, VIDIOC_G_FMT, &fmt) == 0) {
                    info.width = fmt.fmt.pix.width;
                    info.height = fmt.fmt.pix.height;
                }
                out.push_back(std::move(info));
            }
        }
        ::close(fd);
    }
#endif
    return out;
}

}  // namespace scrap
