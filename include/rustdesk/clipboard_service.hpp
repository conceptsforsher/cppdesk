// clipboard_service.hpp — full translation of src/server/clipboard_service.rs (step 20).
#pragma once

#include <rustdesk/common.hpp>
#include <rustdesk/service.hpp>

namespace rustdesk::clipboard_service {

// NAME / INTERVAL re-export parity (common::CLIPBOARD_NAME / CLIPBOARD_INTERVAL).
inline constexpr char kName[] = "clipboard";
inline constexpr uint64_t kIntervalMs = kClipboardIntervalMs;

GenericService create();

}  // namespace rustdesk::clipboard_service
