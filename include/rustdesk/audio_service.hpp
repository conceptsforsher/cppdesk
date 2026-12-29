// audio_service.hpp — translation of src/server/audio_service.rs (step 19, part 16 d1013487).
//
// On Linux, connects to the IPC daemon "_pa" (which reads the PulseAudio monitor
// via libpulse-simple), encodes f32 PCM to Opus (magnum_opus::Encoder,
// 24 kHz Stereo LowDelay), and broadcasts AudioFormat + AudioFrame to subscribers.
#pragma once

#include <rustdesk/service.hpp>

#include <magnum_opus/opus.hpp>

#include <cstddef>
#include <cstdint>

#include "message.pb.h"

namespace rustdesk::audio_service {

inline constexpr char kName[] = "audio";

GenericService create();

// Helper functions (create_format_msg / send_f32 parity), exposed for tests.
hbb::Message create_format_msg(uint32_t sample_rate, uint16_t channels);
void send_f32(const float* data, size_t len, magnum_opus::Encoder& encoder, GenericService& sp);

}  // namespace rustdesk::audio_service
