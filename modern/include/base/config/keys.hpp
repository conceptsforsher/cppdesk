// SPDX-License-Identifier: AGPL-3.0-only
// config_keys.hpp — GENERATED from rustdesk@8cf2266 (do not hand-edit).
// hbb_common/src/config.rs `pub mod keys` and base/src/config/keys.rs.
#pragma once

#include <cstddef>

#include <hbb_common/config_keys.hpp>

namespace base::config::keys {
using namespace hbb_common::config::keys;
    inline constexpr char OPTION_VIEW_ONLY[] = "view_only";
    inline constexpr char OPTION_SHOW_MONITORS_TOOLBAR[] = "show_monitors_toolbar";
    inline constexpr char OPTION_SHOW_REMOTE_CURSOR[] = "show_remote_cursor";
    inline constexpr char OPTION_FOLLOW_REMOTE_CURSOR[] = "follow_remote_cursor";
    inline constexpr char OPTION_FOLLOW_REMOTE_WINDOW[] = "follow_remote_window";
    inline constexpr char OPTION_SHOW_QUALITY_MONITOR[] = "show_quality_monitor";
    inline constexpr char OPTION_DISABLE_AUDIO[] = "disable_audio";
    inline constexpr char OPTION_ENABLE_REMOTE_PRINTER[] = "enable-remote-printer";
    inline constexpr char OPTION_DISABLE_CLIPBOARD[] = "disable_clipboard";
    inline constexpr char OPTION_LOCK_AFTER_SESSION_END[] = "lock_after_session_end";
    inline constexpr char OPTION_PRIVACY_MODE[] = "privacy_mode";
    inline constexpr char OPTION_REG_RECOVERY[] = "reg_recovery";
    inline constexpr char OPTION_TOUCH_MODE[] = "touch-mode";
    inline constexpr char OPTION_SYNC_INIT_CLIPBOARD[] = "sync-init-clipboard";
    inline constexpr char OPTION_THEME[] = "theme";
    inline constexpr char OPTION_REMOTE_MENUBAR_DRAG_LEFT[] = "remote-menubar-drag-left";
    inline constexpr char OPTION_REMOTE_MENUBAR_DRAG_RIGHT[] = "remote-menubar-drag-right";
    inline constexpr char OPTION_HIDE_AB_TAGS_PANEL[] = "hideAbTagsPanel";
    inline constexpr char OPTION_ENABLE_CONFIRM_CLOSING_TABS[] = "enable-confirm-closing-tabs";
    inline constexpr char OPTION_ALLOW_CLOSE_OTHER_CONNECTIONS_ON_REMOTE_DESKTOP_WINDOW_CLOSE[] = "allow-close-other-connections-on-remote-desktop-window-close";
    inline constexpr char OPTION_ENABLE_OPEN_NEW_CONNECTIONS_IN_TABS[] = "enable-open-new-connections-in-tabs";
    inline constexpr char OPTION_TEXTURE_RENDER[] = "use-texture-render";
    inline constexpr char OPTION_TEXTURE_RENDER_HEALTH[] = "texture-render-health";
    inline constexpr char OPTION_ALLOW_D3D_RENDER[] = "allow-d3d-render";
    inline constexpr char OPTION_ENABLE_CHECK_UPDATE[] = "enable-check-update";
    inline constexpr char OPTION_ALLOW_AUTO_UPDATE[] = "allow-auto-update";
    inline constexpr char OPTION_SYNC_AB_WITH_RECENT_SESSIONS[] = "sync-ab-with-recent-sessions";
    inline constexpr char OPTION_SYNC_AB_TAGS[] = "sync-ab-tags";
    inline constexpr char OPTION_FILTER_AB_BY_INTERSECTION[] = "filter-ab-by-intersection";
    inline constexpr char OPTION_ACCESS_MODE[] = "access-mode";
    inline constexpr char OPTION_ENABLE_KEYBOARD[] = "enable-keyboard";
    inline constexpr char OPTION_ENABLE_CLIPBOARD[] = "enable-clipboard";
    inline constexpr char OPTION_ENABLE_FILE_TRANSFER[] = "enable-file-transfer";
    inline constexpr char OPTION_ENABLE_CAMERA[] = "enable-camera";
    inline constexpr char OPTION_ENABLE_TERMINAL[] = "enable-terminal";
    inline constexpr char OPTION_TERMINAL_PERSISTENT[] = "terminal-persistent";
    inline constexpr char OPTION_ENABLE_AUDIO[] = "enable-audio";
    inline constexpr char OPTION_ENABLE_TUNNEL[] = "enable-tunnel";
    inline constexpr char OPTION_ENABLE_REMOTE_RESTART[] = "enable-remote-restart";
    inline constexpr char OPTION_ENABLE_RECORD_SESSION[] = "enable-record-session";
    inline constexpr char OPTION_ENABLE_BLOCK_INPUT[] = "enable-block-input";
    inline constexpr char OPTION_ENABLE_PRIVACY_MODE[] = "enable-privacy-mode";
    inline constexpr char OPTION_ENABLE_PERM_CHANGE_IN_ACCEPT_WINDOW[] = "enable-perm-change-in-accept-window";
    inline constexpr char OPTION_HIDE_ELEVATE_BUTTON_IN_ACCEPT_WINDOW[] = "hide-elevate-button-in-accept-window";
    inline constexpr char OPTION_ALLOW_SCOPE_VIOLATION_CLOSE[] = "allow-scope-violation-close";
    inline constexpr char OPTION_ALLOW_SCOPE_VIOLATION_ALARM[] = "allow-scope-violation-alarm";
    inline constexpr char OPTION_ALLOW_REMOTE_CONFIG_MODIFICATION[] = "allow-remote-config-modification";
    inline constexpr char OPTION_ENABLE_LAN_DISCOVERY[] = "enable-lan-discovery";
    inline constexpr char OPTION_DIRECT_ACCESS_PORT[] = "direct-access-port";
    inline constexpr char OPTION_WHITELIST[] = "whitelist";
    inline constexpr char OPTION_IP_BLACKLIST[] = "ip-blacklist";
    inline constexpr char OPTION_ID_WHITELIST[] = "id-whitelist";
    inline constexpr char OPTION_ALLOW_AUTO_DISCONNECT[] = "allow-auto-disconnect";
    inline constexpr char OPTION_AUTO_DISCONNECT_TIMEOUT[] = "auto-disconnect-timeout";
    inline constexpr char OPTION_ALLOW_ONLY_CONN_WINDOW_OPEN[] = "allow-only-conn-window-open";
    inline constexpr char OPTION_ALLOW_AUTO_RECORD_INCOMING[] = "allow-auto-record-incoming";
    inline constexpr char OPTION_ALLOW_AUTO_RECORD_OUTGOING[] = "allow-auto-record-outgoing";
    inline constexpr char OPTION_HIDE_RECORDING_BUTTON[] = "hide-recording-button";
    inline constexpr char OPTION_WINDOWS_SERVICE_VIDEO_SAVE_DIRECTORY[] = "windows-service-video-save-directory";
    inline constexpr char OPTION_VIDEO_SAVE_DIRECTORY[] = "video-save-directory";
    inline constexpr char OPTION_ENABLE_ABR[] = "enable-abr";
    inline constexpr char OPTION_ALLOW_REMOVE_WALLPAPER[] = "allow-remove-wallpaper";
    inline constexpr char OPTION_ALLOW_ALWAYS_SOFTWARE_RENDER[] = "allow-always-software-render";
    inline constexpr char OPTION_ENABLE_HWCODEC[] = "enable-hwcodec";
    inline constexpr char OPTION_APPROVE_MODE[] = "approve-mode";
    inline constexpr char OPTION_VERIFICATION_METHOD[] = "verification-method";
    inline constexpr char OPTION_TEMPORARY_PASSWORD_LENGTH[] = "temporary-password-length";
    inline constexpr char OPTION_CUSTOM_RENDEZVOUS_SERVER[] = "custom-rendezvous-server";
    inline constexpr char OPTION_API_SERVER[] = "api-server";
    inline constexpr char OPTION_API_IDLE_HEARTBEAT_INTERVAL_SECONDS[] = "api-idle-heartbeat-interval-seconds";
    inline constexpr char OPTION_KEY[] = "key";
    inline constexpr char OPTION_PRESET_ADDRESS_BOOK_NAME[] = "preset-address-book-name";
    inline constexpr char OPTION_PRESET_ADDRESS_BOOK_TAG[] = "preset-address-book-tag";
    inline constexpr char OPTION_PRESET_ADDRESS_BOOK_ALIAS[] = "preset-address-book-alias";
    inline constexpr char OPTION_PRESET_ADDRESS_BOOK_PASSWORD[] = "preset-address-book-password";
    inline constexpr char OPTION_PRESET_ADDRESS_BOOK_NOTE[] = "preset-address-book-note";
    inline constexpr char OPTION_PRESET_DEVICE_USERNAME[] = "preset-device-username";
    inline constexpr char OPTION_PRESET_DEVICE_NAME[] = "preset-device-name";
    inline constexpr char OPTION_PRESET_NOTE[] = "preset-note";
    inline constexpr char OPTION_ENABLE_DIRECTX_CAPTURE[] = "enable-directx-capture";
    inline constexpr char OPTION_ENABLE_ANDROID_SOFTWARE_ENCODING_HALF_SCALE[] = "enable-android-software-encoding-half-scale";
    inline constexpr char OPTION_ENABLE_TRUSTED_DEVICES[] = "enable-trusted-devices";
    inline constexpr char OPTION_TRUSTED_DEVICE_EXPIRATION[] = "trusted-device-expiration-days";
    inline constexpr char OPTION_ALLOW_DRM_CAPTURE[] = "allow-drm-capture";
    inline constexpr char OPTION_AV1_TEST[] = "av1-test";
    inline constexpr char OPTION_FILE_TRANSFER_MAX_FILES[] = "file-transfer-max-files";
    inline constexpr char OPTION_DISABLE_UDP[] = "disable-udp";
    inline constexpr char OPTION_SHOW_VIRTUAL_MOUSE[] = "show-virtual-mouse";
    inline constexpr char OPTION_SHOW_VIRTUAL_JOYSTICK[] = "show-virtual-joystick";
    inline constexpr char OPTION_ENABLE_FLUTTER_HTTP_ON_RUST[] = "enable-flutter-http-on-rust";
    inline constexpr char OPTION_ALLOW_ASK_FOR_NOTE[] = "allow-ask-for-note";
    inline constexpr char OPTION_DISPLAY_NAME[] = "display-name";
    inline constexpr char OPTION_AVATAR[] = "avatar";
    inline constexpr char OPTION_PRESET_DEVICE_GROUP_NAME[] = "preset-device-group-name";
    inline constexpr char OPTION_PRESET_USERNAME[] = "preset-user-name";
    inline constexpr char OPTION_PRESET_STRATEGY_NAME[] = "preset-strategy-name";
    inline constexpr char OPTION_REMOVE_PRESET_PASSWORD_WARNING[] = "remove-preset-password-warning";
    inline constexpr char OPTION_HIDE_GENERAL_SETTINGS[] = "hide-general-settings";
    inline constexpr char OPTION_HIDE_SECURITY_SETTINGS[] = "hide-security-settings";
    inline constexpr char OPTION_HIDE_NETWORK_SETTINGS[] = "hide-network-settings";
    inline constexpr char OPTION_HIDE_SERVER_SETTINGS[] = "hide-server-settings";
    inline constexpr char OPTION_HIDE_PROXY_SETTINGS[] = "hide-proxy-settings";
    inline constexpr char OPTION_HIDE_REMOTE_PRINTER_SETTINGS[] = "hide-remote-printer-settings";
    inline constexpr char OPTION_HIDE_WEBSOCKET_SETTINGS[] = "hide-websocket-settings";
    inline constexpr char OPTION_HIDE_STOP_SERVICE[] = "hide-stop-service";
    inline constexpr char OPTION_HIDE_ACCOUNT_PASSWORD_LOGIN[] = "hide-account-password-login";
    inline constexpr char OPTION_HIDE_VIEW_CAMERA_MENU[] = "hide-view-camera-menu";
    inline constexpr char OPTION_HIDE_TERMINAL_MENU[] = "hide-terminal-menu";
    inline constexpr char OPTION_HIDE_TCP_TUNNELING_MENU[] = "hide-tcp-tunneling-menu";
    inline constexpr char OPTION_HIDE_TOOLBAR_OS_PASSWORD[] = "hide-toolbar-os-password";
    inline constexpr char OPTION_HIDE_TOOLBAR_SEND_CLIPBOARD_KEYSTROKES[] = "hide-toolbar-send-clipboard-keystrokes";
    inline constexpr char OPTION_HIDE_TOOLBAR_VIEW_CAMERA[] = "hide-toolbar-view-camera";
    inline constexpr char OPTION_HIDE_TOOLBAR_TERMINAL[] = "hide-toolbar-terminal";
    inline constexpr char OPTION_HIDE_TOOLBAR_TCP_TUNNELING[] = "hide-toolbar-tcp-tunneling";
    inline constexpr char OPTION_HIDE_TOOLBAR_SWITCH_SIDES[] = "hide-toolbar-switch-sides";
    inline constexpr char OPTION_HIDE_TOOLBAR_SCREENSHOT[] = "hide-toolbar-screenshot";
    inline constexpr char OPTION_HIDE_TOOLBAR_VOICE_CALL[] = "hide-toolbar-voice-call";
    inline constexpr char OPTION_HIDE_TOOLBAR_DISPLAY_SETTINGS[] = "hide-toolbar-display-settings";
    inline constexpr char OPTION_HIDE_TOOLBAR_KEYBOARD_SETTINGS[] = "hide-toolbar-keyboard-settings";
    inline constexpr char OPTION_QUIT_BUTTON_TEXT[] = "quit-button-text";
    inline constexpr char OPTION_ALLOW_COMMAND_LINE_SETTINGS_WHEN_SETTINGS_DISABLED[] = "allow-command-line-settings-when-settings-disabled";
    inline constexpr char OPTION_ENABLE_TCP_PUNCH[] = "enable-tcp-punch";
    inline constexpr char OPTION_ENABLE_UDP_PUNCH[] = "enable-udp-punch";
    inline constexpr char OPTION_ENABLE_IPV6_PUNCH[] = "enable-ipv6-punch";
    inline constexpr char OPTION_ENABLE_PORT_FORWARD_MUX[] = "enable-port-forward-mux";
    inline constexpr char OPTION_ENABLE_WEBRTC[] = "enable-webrtc";
    inline constexpr char OPTION_RELAY_FALLBACK_DELAY[] = "relay-fallback-delay";
    inline constexpr char OPTION_ALLOW_KCP_CC[] = "allow-kcp-congestion-control";
    inline constexpr char OPTION_HIDE_USERNAME_ON_CARD[] = "hide-username-on-card";
    inline constexpr char OPTION_HIDE_HELP_CARDS[] = "hide-help-cards";
    inline constexpr char OPTION_DEFAULT_CONNECT_PASSWORD[] = "default-connect-password";
    inline constexpr char OPTION_HIDE_TRAY[] = "hide-tray";
    inline constexpr char OPTION_ONE_WAY_CLIPBOARD_REDIRECTION[] = "one-way-clipboard-redirection";
    inline constexpr char OPTION_ALLOW_LOGON_SCREEN_PASSWORD[] = "allow-logon-screen-password";
    inline constexpr char OPTION_ALLOW_DEEP_LINK_PASSWORD[] = "allow-deep-link-password";
    inline constexpr char OPTION_ALLOW_DEEP_LINK_SERVER_SETTINGS[] = "allow-deep-link-server-settings";
    inline constexpr char OPTION_ONE_WAY_FILE_TRANSFER[] = "one-way-file-transfer";
    inline constexpr char OPTION_ALLOW_HTTPS_21114[] = "allow-https-21114";
    inline constexpr char OPTION_USE_RAW_TCP_FOR_API[] = "use-raw-tcp-for-api";
    inline constexpr char OPTION_HIDE_POWERED_BY_ME[] = "hide-powered-by-me";
    inline constexpr char OPTION_MAIN_WINDOW_ALWAYS_ON_TOP[] = "main-window-always-on-top";
    inline constexpr char OPTION_ALLOW_MCP_SERVER[] = "allow-mcp-server";
    inline constexpr char OPTION_FLUTTER_REMOTE_MENUBAR_STATE[] = "remoteMenubarState";
    inline constexpr char OPTION_FLUTTER_PEER_SORTING[] = "peer-sorting";
    inline constexpr char OPTION_FLUTTER_PEER_TAB_INDEX[] = "peer-tab-index";
    inline constexpr char OPTION_FLUTTER_PEER_TAB_ORDER[] = "peer-tab-order";
    inline constexpr char OPTION_FLUTTER_PEER_TAB_VISIBLE[] = "peer-tab-visible";
    inline constexpr char OPTION_FLUTTER_PEER_CARD_UI_TYLE[] = "peer-card-ui-type";
    inline constexpr char OPTION_FLUTTER_CURRENT_AB_NAME[] = "current-ab-name";
    inline constexpr char OPTION_ALLOW_REMOTE_CM_MODIFICATION[] = "allow-remote-cm-modification";
    inline constexpr char OPTION_ALLOW_SYNC_CLIPBOARD_BETWEEN_SESSIONS[] = "allow-sync-clipboard-between-sessions";
    inline constexpr char OPTION_ALLOW_UNICODE_INPUT[] = "allow-unicode-input";
    inline constexpr char OPTION_PRINTER_INCOMING_JOB_ACTION[] = "printer-incomming-job-action";
    inline constexpr char OPTION_PRINTER_ALLOW_AUTO_PRINT[] = "allow-printer-auto-print";
    inline constexpr char OPTION_PRINTER_SELECTED_NAME[] = "printer-selected-name";
    inline constexpr char OPTION_DISABLE_FLOATING_WINDOW[] = "disable-floating-window";
    inline constexpr char OPTION_FLOATING_WINDOW_SIZE[] = "floating-window-size";
    inline constexpr char OPTION_FLOATING_WINDOW_UNTOUCHABLE[] = "floating-window-untouchable";
    inline constexpr char OPTION_FLOATING_WINDOW_TRANSPARENCY[] = "floating-window-transparency";
    inline constexpr char OPTION_FLOATING_WINDOW_SVG[] = "floating-window-svg";
    inline constexpr char OPTION_KEEP_SCREEN_ON[] = "keep-screen-on";
    inline constexpr char OPTION_KEEP_AWAKE_DURING_INCOMING_SESSIONS[] = "keep-awake-during-incoming-sessions";
    inline constexpr char OPTION_KEEP_AWAKE_DURING_OUTGOING_SESSIONS[] = "keep-awake-during-outgoing-sessions";
    inline constexpr char OPTION_DISABLE_GROUP_PANEL[] = "disable-group-panel";
    inline constexpr char OPTION_DISABLE_DISCOVERY_PANEL[] = "disable-discovery-panel";
    inline constexpr char OPTION_PRE_ELEVATE_SERVICE[] = "pre-elevate-service";

    inline constexpr const char* KEYS_DISPLAY_SETTINGS[] = {
        OPTION_VIEW_ONLY,
        OPTION_SHOW_MONITORS_TOOLBAR,
        OPTION_COLLAPSE_TOOLBAR,
        OPTION_SHOW_REMOTE_CURSOR,
        OPTION_FOLLOW_REMOTE_CURSOR,
        OPTION_FOLLOW_REMOTE_WINDOW,
        OPTION_ZOOM_CURSOR,
        OPTION_SHOW_QUALITY_MONITOR,
        OPTION_DISABLE_AUDIO,
        OPTION_ENABLE_FILE_COPY_PASTE,
        OPTION_DISABLE_CLIPBOARD,
        OPTION_LOCK_AFTER_SESSION_END,
        OPTION_PRIVACY_MODE,
        OPTION_TOUCH_MODE,
        OPTION_I444,
        OPTION_REVERSE_MOUSE_WHEEL,
        OPTION_SWAP_LEFT_RIGHT_MOUSE,
        OPTION_DISPLAYS_AS_INDIVIDUAL_WINDOWS,
        OPTION_USE_ALL_MY_DISPLAYS_FOR_THE_REMOTE_SESSION,
        OPTION_VIEW_STYLE,
        OPTION_TERMINAL_PERSISTENT,
        OPTION_KEYBOARD_MODE,
        OPTION_SCROLL_STYLE,
        OPTION_EDGE_SCROLL_EDGE_THICKNESS,
        OPTION_IMAGE_QUALITY,
        OPTION_CUSTOM_IMAGE_QUALITY,
        OPTION_CUSTOM_FPS,
        OPTION_CODEC_PREFERENCE,
        OPTION_SYNC_INIT_CLIPBOARD,
        OPTION_TRACKPAD_SPEED,
    };
    inline constexpr size_t KEYS_DISPLAY_SETTINGS_COUNT = sizeof(KEYS_DISPLAY_SETTINGS) / sizeof(KEYS_DISPLAY_SETTINGS[0]);

    inline constexpr const char* KEYS_LOCAL_SETTINGS[] = {
        OPTION_THEME,
        OPTION_LANGUAGE,
        OPTION_ENABLE_CONFIRM_CLOSING_TABS,
        OPTION_ALLOW_CLOSE_OTHER_CONNECTIONS_ON_REMOTE_DESKTOP_WINDOW_CLOSE,
        OPTION_ENABLE_OPEN_NEW_CONNECTIONS_IN_TABS,
        OPTION_TEXTURE_RENDER,
        OPTION_ALLOW_D3D_RENDER,
        OPTION_SYNC_AB_WITH_RECENT_SESSIONS,
        OPTION_SYNC_AB_TAGS,
        OPTION_FILTER_AB_BY_INTERSECTION,
        OPTION_REMOTE_MENUBAR_DRAG_LEFT,
        OPTION_REMOTE_MENUBAR_DRAG_RIGHT,
        OPTION_HIDE_AB_TAGS_PANEL,
        OPTION_FLUTTER_REMOTE_MENUBAR_STATE,
        OPTION_FLUTTER_PEER_SORTING,
        OPTION_FLUTTER_PEER_TAB_INDEX,
        OPTION_FLUTTER_PEER_TAB_ORDER,
        OPTION_FLUTTER_PEER_TAB_VISIBLE,
        OPTION_FLUTTER_PEER_CARD_UI_TYLE,
        OPTION_FLUTTER_CURRENT_AB_NAME,
        OPTION_DISABLE_FLOATING_WINDOW,
        OPTION_FLOATING_WINDOW_SIZE,
        OPTION_FLOATING_WINDOW_UNTOUCHABLE,
        OPTION_FLOATING_WINDOW_TRANSPARENCY,
        OPTION_FLOATING_WINDOW_SVG,
        OPTION_KEEP_SCREEN_ON,
        OPTION_KEEP_AWAKE_DURING_OUTGOING_SESSIONS,
        OPTION_DISABLE_GROUP_PANEL,
        OPTION_DISABLE_DISCOVERY_PANEL,
        OPTION_PRE_ELEVATE_SERVICE,
        OPTION_ALLOW_REMOTE_CM_MODIFICATION,
        OPTION_ALLOW_SYNC_CLIPBOARD_BETWEEN_SESSIONS,
        OPTION_ENABLE_CHECK_UPDATE,
        OPTION_PRINTER_INCOMING_JOB_ACTION,
        OPTION_PRINTER_ALLOW_AUTO_PRINT,
        OPTION_PRINTER_SELECTED_NAME,
        OPTION_ALLOW_AUTO_RECORD_OUTGOING,
        OPTION_HIDE_RECORDING_BUTTON,
        OPTION_VIDEO_SAVE_DIRECTORY,
        OPTION_ENABLE_TCP_PUNCH,
        OPTION_ENABLE_UDP_PUNCH,
        OPTION_ENABLE_IPV6_PUNCH,
        OPTION_ENABLE_PORT_FORWARD_MUX,
        OPTION_ENABLE_WEBRTC,
        OPTION_RELAY_FALLBACK_DELAY,
        OPTION_TOUCH_MODE,
        OPTION_SHOW_VIRTUAL_MOUSE,
        OPTION_SHOW_VIRTUAL_JOYSTICK,
        OPTION_ENABLE_FLUTTER_HTTP_ON_RUST,
        OPTION_ALLOW_ASK_FOR_NOTE,
    };
    inline constexpr size_t KEYS_LOCAL_SETTINGS_COUNT = sizeof(KEYS_LOCAL_SETTINGS) / sizeof(KEYS_LOCAL_SETTINGS[0]);

    inline constexpr const char* KEYS_SETTINGS[] = {
        OPTION_ACCESS_MODE,
        OPTION_ENABLE_KEYBOARD,
        OPTION_ENABLE_CLIPBOARD,
        OPTION_ENABLE_FILE_TRANSFER,
        OPTION_ENABLE_CAMERA,
        OPTION_ENABLE_TERMINAL,
        OPTION_ENABLE_REMOTE_PRINTER,
        OPTION_ENABLE_AUDIO,
        OPTION_ENABLE_TUNNEL,
        OPTION_ENABLE_REMOTE_RESTART,
        OPTION_ENABLE_RECORD_SESSION,
        OPTION_ENABLE_BLOCK_INPUT,
        OPTION_ENABLE_PRIVACY_MODE,
        OPTION_ALLOW_SCOPE_VIOLATION_CLOSE,
        OPTION_ALLOW_SCOPE_VIOLATION_ALARM,
        OPTION_ALLOW_REMOTE_CONFIG_MODIFICATION,
        OPTION_ALLOW_NUMERNIC_ONE_TIME_PASSWORD,
        OPTION_ENABLE_LAN_DISCOVERY,
        OPTION_DIRECT_SERVER,
        OPTION_DIRECT_ACCESS_PORT,
        OPTION_WHITELIST,
        OPTION_IP_BLACKLIST,
        OPTION_ID_WHITELIST,
        OPTION_ALLOW_AUTO_DISCONNECT,
        OPTION_AUTO_DISCONNECT_TIMEOUT,
        OPTION_ALLOW_ONLY_CONN_WINDOW_OPEN,
        OPTION_ALLOW_AUTO_RECORD_INCOMING,
        OPTION_WINDOWS_SERVICE_VIDEO_SAVE_DIRECTORY,
        OPTION_ENABLE_ABR,
        OPTION_ALLOW_REMOVE_WALLPAPER,
        OPTION_ALLOW_ALWAYS_SOFTWARE_RENDER,
        OPTION_ENABLE_HWCODEC,
        OPTION_APPROVE_MODE,
        OPTION_VERIFICATION_METHOD,
        OPTION_TEMPORARY_PASSWORD_LENGTH,
        OPTION_PROXY_URL,
        OPTION_PROXY_USERNAME,
        OPTION_PROXY_PASSWORD,
        OPTION_CUSTOM_RENDEZVOUS_SERVER,
        OPTION_API_SERVER,
        OPTION_API_IDLE_HEARTBEAT_INTERVAL_SECONDS,
        OPTION_KEY,
        OPTION_ALLOW_WEBSOCKET,
        OPTION_WEBSOCKET_PORT,
        OPTION_PRESET_ADDRESS_BOOK_NAME,
        OPTION_PRESET_ADDRESS_BOOK_TAG,
        OPTION_PRESET_ADDRESS_BOOK_ALIAS,
        OPTION_PRESET_ADDRESS_BOOK_PASSWORD,
        OPTION_PRESET_ADDRESS_BOOK_NOTE,
        OPTION_PRESET_DEVICE_USERNAME,
        OPTION_PRESET_DEVICE_NAME,
        OPTION_PRESET_NOTE,
        OPTION_ENABLE_DIRECTX_CAPTURE,
        OPTION_ENABLE_ANDROID_SOFTWARE_ENCODING_HALF_SCALE,
        OPTION_ENABLE_TRUSTED_DEVICES,
        OPTION_TRUSTED_DEVICE_EXPIRATION,
        OPTION_RELAY_SERVER,
        OPTION_ICE_SERVERS,
        OPTION_DISABLE_UDP,
        OPTION_ALLOW_INSECURE_TLS_FALLBACK,
        OPTION_KEEP_AWAKE_DURING_INCOMING_SESSIONS,
        OPTION_ALLOW_AUTO_UPDATE,
        OPTION_ALLOW_KCP_CC,
        OPTION_ALLOW_WEBRTC_CC,
        OPTION_ALLOW_DRM_CAPTURE,
    };
    inline constexpr size_t KEYS_SETTINGS_COUNT = sizeof(KEYS_SETTINGS) / sizeof(KEYS_SETTINGS[0]);

    inline constexpr const char* KEYS_BUILDIN_SETTINGS[] = {
        OPTION_DISPLAY_NAME,
        OPTION_AVATAR,
        OPTION_PRESET_DEVICE_GROUP_NAME,
        OPTION_PRESET_USERNAME,
        OPTION_PRESET_STRATEGY_NAME,
        OPTION_REMOVE_PRESET_PASSWORD_WARNING,
        OPTION_HIDE_GENERAL_SETTINGS,
        OPTION_HIDE_SECURITY_SETTINGS,
        OPTION_HIDE_NETWORK_SETTINGS,
        OPTION_HIDE_SERVER_SETTINGS,
        OPTION_HIDE_PROXY_SETTINGS,
        OPTION_HIDE_REMOTE_PRINTER_SETTINGS,
        OPTION_HIDE_WEBSOCKET_SETTINGS,
        OPTION_HIDE_STOP_SERVICE,
        OPTION_HIDE_ACCOUNT_PASSWORD_LOGIN,
        OPTION_HIDE_VIEW_CAMERA_MENU,
        OPTION_HIDE_TERMINAL_MENU,
        OPTION_HIDE_TCP_TUNNELING_MENU,
        OPTION_HIDE_TOOLBAR_OS_PASSWORD,
        OPTION_HIDE_TOOLBAR_SEND_CLIPBOARD_KEYSTROKES,
        OPTION_HIDE_TOOLBAR_VIEW_CAMERA,
        OPTION_HIDE_TOOLBAR_TERMINAL,
        OPTION_HIDE_TOOLBAR_TCP_TUNNELING,
        OPTION_HIDE_TOOLBAR_SWITCH_SIDES,
        OPTION_HIDE_TOOLBAR_SCREENSHOT,
        OPTION_HIDE_TOOLBAR_VOICE_CALL,
        OPTION_HIDE_TOOLBAR_DISPLAY_SETTINGS,
        OPTION_HIDE_TOOLBAR_KEYBOARD_SETTINGS,
        OPTION_HIDE_USERNAME_ON_CARD,
        OPTION_HIDE_HELP_CARDS,
        OPTION_DEFAULT_CONNECT_PASSWORD,
        OPTION_HIDE_TRAY,
        OPTION_ONE_WAY_CLIPBOARD_REDIRECTION,
        OPTION_ALLOW_LOGON_SCREEN_PASSWORD,
        OPTION_ALLOW_DEEP_LINK_PASSWORD,
        OPTION_ALLOW_DEEP_LINK_SERVER_SETTINGS,
        OPTION_ONE_WAY_FILE_TRANSFER,
        OPTION_ALLOW_HTTPS_21114,
        OPTION_ALLOW_HOSTNAME_AS_ID,
        OPTION_REGISTER_DEVICE,
        OPTION_HIDE_POWERED_BY_ME,
        OPTION_MAIN_WINDOW_ALWAYS_ON_TOP,
        OPTION_FILE_TRANSFER_MAX_FILES,
        OPTION_DISABLE_CHANGE_PERMANENT_PASSWORD,
        OPTION_DISABLE_CHANGE_ID,
        OPTION_DISABLE_UNLOCK_PIN,
        OPTION_USE_RAW_TCP_FOR_API,
        OPTION_ENABLE_PERM_CHANGE_IN_ACCEPT_WINDOW,
        OPTION_HIDE_ELEVATE_BUTTON_IN_ACCEPT_WINDOW,
        OPTION_ALLOW_COMMAND_LINE_SETTINGS_WHEN_SETTINGS_DISABLED,
        OPTION_QUIT_BUTTON_TEXT,
    };
    inline constexpr size_t KEYS_BUILDIN_SETTINGS_COUNT = sizeof(KEYS_BUILDIN_SETTINGS) / sizeof(KEYS_BUILDIN_SETTINGS[0]);

}  // namespace base::config::keys
