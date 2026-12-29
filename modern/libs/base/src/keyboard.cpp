// SPDX-License-Identifier: AGPL-3.0-only
#include <base/keyboard.hpp>

namespace base::keyboard {

std::string to_string(hbb::KeyboardMode mode) {
    switch (mode) {
        case hbb::Legacy: return "legacy";
        case hbb::Map: return "map";
        case hbb::Translate: return "translate";
        case hbb::Auto: return "auto";
    }
    return "";
}

std::optional<hbb::KeyboardMode> from_str(const std::string& s) {
    if (s == "legacy") return hbb::Legacy;
    if (s == "map") return hbb::Map;
    if (s == "translate") return hbb::Translate;
    if (s == "auto") return hbb::Auto;
    return std::nullopt;
}

const std::array<hbb::KeyboardMode, 4>& modes() {
    static const std::array<hbb::KeyboardMode, 4> kModes = {hbb::Legacy, hbb::Map,
                                                            hbb::Translate, hbb::Auto};
    return kModes;
}

}  // namespace base::keyboard
