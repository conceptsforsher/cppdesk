// SPDX-License-Identifier: AGPL-3.0-only
// common.hpp — translation of modern src/common.rs (capability gates).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "message.pb.h"

namespace rustdesk {

inline constexpr char kMinVerMultiUiSession[] = "1.2.4";
inline constexpr char kMinVerRemotePrint[] = "1.3.9";
inline constexpr char kMinVerScreenshot[] = "1.4.0";
inline constexpr char kMinVerFileTransferResume[] = "1.4.2";
inline constexpr char kMinVerRelativeMouseMode[] = "1.4.5";
inline constexpr char kMinVerCursorContent[] = "1.5.0";

void set_server_running(bool b);
bool is_server_running();

bool is_support_multi_ui_session(const std::string& ver);
bool is_support_multi_ui_session_num(int64_t ver);
bool is_peer_naming_cursors_by_content(int64_t ver);
bool is_support_file_copy_paste_num(int64_t ver);
bool is_support_remote_print(const std::string& ver);
bool is_support_screenshot(const std::string& ver);
bool is_support_screenshot_num(int64_t ver);
bool is_support_file_transfer_resume(const std::string& ver);
bool is_support_file_transfer_resume_num(int64_t ver);
bool is_support_relative_mouse_mode(const std::string& ver);
bool is_support_relative_mouse_mode_num(int64_t ver);

bool valid_for_numlock(const hbb::KeyEvent& evt);

// Identity helpers (whoami crate parity).
std::string username();
std::string whoami_hostname();
std::string hostname();

// Spawns the current executable with args (std::process::Command parity from
// run_me); throws std::system_error on spawn failure.
int run_me(const std::vector<std::string>& args);

}  // namespace rustdesk
