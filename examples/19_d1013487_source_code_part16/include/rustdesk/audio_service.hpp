// audio_service.hpp — перевод src/server/audio_service.rs (step 19, часть 16 d1013487).
//
// На Linux подключается к IPC-демону "_pa" (который читает PulseAudio-монитор
// через libpulse-simple), кодирует PCM f32 в Opus (magnum_opus::Encoder,
// 24 kHz Stereo LowDelay) и рассылает AudioFormat + AudioFrame подписчикам.
#pragma once

#include <rustdesk/service.hpp>

#include <magnum_opus/opus.hpp>

#include <cstddef>
#include <cstdint>

#include "message.pb.h"

namespace rustdesk::audio_service {

inline constexpr char kName[] = "audio";

GenericService create();

// Вспомогательные функции (create_format_msg / send_f32 parity), открыты для тестов.
hbb::Message create_format_msg(uint32_t sample_rate, uint16_t channels);
void send_f32(const float* data, size_t len, magnum_opus::Encoder& encoder, GenericService& sp);

}  // namespace rustdesk::audio_service
