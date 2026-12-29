// video_service.hpp — full translation of src/server/video_service.rs (step 17, part 14 d1013487).
//
// Uses libs/scrap (Display::all, Capturer, Encoder VP9) and CRC32 frame
// deduplication to stream video to all subscribed clients.

#pragma once

#include <rustdesk/service.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <tuple>
#include <utility>
#include <vector>

#include "message.pb.h"

namespace rustdesk::video_service {

inline constexpr char kName[] = "video";

GenericService create();

// (current display index, display list). Throws an exception if Display::all() fails.
std::pair<size_t, std::vector<hbb::DisplayInfo>> get_displays();
void switch_display(int32_t i);
void refresh();  // SWITCH = true: restart capture loop and broadcast SwitchDisplay
void switch_to_primary();

// latency <= 0 removes the entry for the connection.
void update_test_latency(int32_t id, int64_t latency);
void update_internal_latency(int32_t id, int64_t latency);
int64_t get_latency();  // maximum internal latency, 0 if empty
void update_image_quality(int32_t id, std::optional<int32_t> q);

// Helper functions (private upstream; exposed for tests).
int32_t convert_quality(int32_t q);
int32_t get_image_quality();  // minimum across connections, otherwise Balanced
std::tuple<uint32_t, uint32_t, uint32_t, int32_t> get_quality(size_t w, size_t h, int32_t q);
size_t current_display();     // *CURRENT_DISPLAY (SIZE_MAX = "choose primary")
bool switch_pending();        // *SWITCH

}  // namespace rustdesk::video_service
