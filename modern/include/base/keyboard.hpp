// SPDX-License-Identifier: AGPL-3.0-only
// keyboard.hpp — translation of modern libs/base/src/keyboard.rs.
// Display / FromStr / iter() for the proto KeyboardMode enum.
#pragma once

#include <array>
#include <optional>
#include <string>

#include "message.pb.h"

namespace base::keyboard {

std::string to_string(hbb::KeyboardMode mode);
std::optional<hbb::KeyboardMode> from_str(const std::string& s);
const std::array<hbb::KeyboardMode, 4>& modes();

}  // namespace base::keyboard
