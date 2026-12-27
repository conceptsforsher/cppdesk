#include <rustdesk/common.hpp>

#include <hbb_common/lib.hpp>

#include <atomic>

namespace rustdesk {
namespace {

std::atomic<bool> g_server_running{false};

}  // namespace

void set_server_running(bool b) { g_server_running.store(b); }
bool is_server_running() { return g_server_running.load(); }

bool is_support_multi_ui_session(const std::string& ver) {
    return is_support_multi_ui_session_num(hbb_common::get_version_number(ver));
}

bool is_support_multi_ui_session_num(int64_t ver) {
    return ver >= hbb_common::get_version_number(kMinVerMultiUiSession);
}

bool is_peer_naming_cursors_by_content(int64_t ver) {
    return ver >= hbb_common::get_version_number(kMinVerCursorContent);
}

bool is_support_file_copy_paste_num(int64_t ver) {
    return ver >= hbb_common::get_version_number("1.3.8");
}

bool is_support_remote_print(const std::string& ver) {
    return hbb_common::get_version_number(ver) >=
           hbb_common::get_version_number(kMinVerRemotePrint);
}

bool is_support_screenshot(const std::string& ver) {
    return is_support_screenshot_num(hbb_common::get_version_number(ver));
}

bool is_support_screenshot_num(int64_t ver) {
    return ver >= hbb_common::get_version_number(kMinVerScreenshot);
}

bool is_support_file_transfer_resume(const std::string& ver) {
    return is_support_file_transfer_resume_num(hbb_common::get_version_number(ver));
}

bool is_support_file_transfer_resume_num(int64_t ver) {
    return ver >= hbb_common::get_version_number(kMinVerFileTransferResume);
}

bool is_support_relative_mouse_mode(const std::string& ver) {
    return is_support_relative_mouse_mode_num(hbb_common::get_version_number(ver));
}

bool is_support_relative_mouse_mode_num(int64_t ver) {
    return ver >= hbb_common::get_version_number(kMinVerRelativeMouseMode);
}

bool valid_for_numlock(const hbb::KeyEvent& evt) {
    if (evt.union_case() != hbb::KeyEvent::kControlKey) return false;
    const int v = static_cast<int>(evt.control_key());
    return (v >= hbb::Numpad0 && v <= hbb::Numpad9) || v == hbb::Decimal;
}

}  // namespace rustdesk
