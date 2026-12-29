// SPDX-License-Identifier: AGPL-3.0-only
// sh.hpp — translation of modern libs/hbb_common/src/sh.rs (Linux).
//
// Command paths are resolved ahead of time to avoid audit-log noise on some
// distributions (see the upstream comment in sh.rs).
#pragma once

#include <string>

namespace hbb_common::sh {

std::string cmd_loginctl();
std::string cmd_ps();
std::string cmd_sh();

// `sh -c <cmds>`, stdout with exactly one trailing newline removed.
std::string run_cmds_trim_newline(const std::string& cmds);

}  // namespace hbb_common::sh
