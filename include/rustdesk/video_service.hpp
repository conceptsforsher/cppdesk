// video_service.hpp — полный перевод src/server/video_service.rs (step 17, часть 14 d1013487).
//
// Использует libs/scrap (Display::all, Capturer, Encoder VP9) и CRC32-дедупликацию
// кадров для потоковой передачи видеопотока всем подписанным клиентам.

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

// (индекс текущего дисплея, список дисплеев). Бросает исключение, если Display::all() падает.
std::pair<size_t, std::vector<hbb::DisplayInfo>> get_displays();
void switch_display(int32_t i);
void refresh();  // SWITCH = true: перезапуск цикла захвата и рассылка SwitchDisplay
void switch_to_primary();

// latency <= 0 удаляет запись для соединения.
void update_test_latency(int32_t id, int64_t latency);
void update_internal_latency(int32_t id, int64_t latency);
int64_t get_latency();  // максимальная внутренняя задержка, 0 если пусто
void update_image_quality(int32_t id, std::optional<int32_t> q);

// Вспомогательные функции (в upstream приватные; открыты для тестов).
int32_t convert_quality(int32_t q);
int32_t get_image_quality();  // минимум по соединениям, иначе Balanced
std::tuple<uint32_t, uint32_t, uint32_t, int32_t> get_quality(size_t w, size_t h, int32_t q);
size_t current_display();     // *CURRENT_DISPLAY (SIZE_MAX = "выбрать первичный")
bool switch_pending();        // *SWITCH

}  // namespace rustdesk::video_service
