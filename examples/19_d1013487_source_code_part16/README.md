# Step 19 — "source code", part 16 (RustDesk `d1013487`)

Source: [`rustdesk/rustdesk@d1013487`](https://github.com/rustdesk/rustdesk/commit/d1013487e2f3862e2f801ef1a704bb61fdff8bbb)
(AuthorDate 2021-03-29; parent `002fce13`.)

Это **часть 16 upstream-коммита `d1013487`**: полная подсистема аудио — `libs/magnum-opus` (обёртка над `libopus`), `libs/pulsectl` (`libpulse` контроллеры источников/выходов), линейный ресемплер `common::resample_channels`, серверный сервис `audio_service` и клиентский декодер/проигрыватель `client::AudioHandler`.

## Что изменилось по сравнению со step 18

| Upstream | Перевод на C++ |
|---|---|
| `libs/magnum-opus/src/lib.rs` | `libs/magnum-opus/include/magnum_opus/opus.hpp`, `libs/magnum-opus/src/opus.cpp`: `Encoder`, `Decoder`, `SoftClip`, `Repacketizer`, `packet::*` поверх системного `libopus` |
| `libs/pulsectl/src/{lib,controllers/*}.rs` | `libs/pulsectl/include/pulsectl/pulsectl.hpp`, `libs/pulsectl/src/pulsectl.cpp`: `Handler`, `SinkController`, `SourceController`, `DeviceInfo`, `ApplicationInfo`, `ServerInfo` поверх `libpulse` |
| `src/common.rs` (`resample_channels`) | `include/rustdesk/common.hpp`, `src/common.cpp`: линейный ресемплинг чередующихся `f32`-каналов (`dasp` parity) |
| `src/platform/linux.rs` (`PA_SAMPLE_RATE`, `get_pa_sources`, `get_pa_monitor`, `get_pa_source_name`) | `include/rustdesk/platform.hpp`, `src/platform/linux.cpp`: перебор источников и монитора PulseAudio |
| `src/server/audio_service.rs` | `include/rustdesk/audio_service.hpp`, `src/audio_service.cpp`: подключение к IPC `"_pa"`, отправка `AudioFormat` и кодирование PCM в Opus `AudioFrame` |
| `src/client.rs` (`AudioHandler`) | `include/rustdesk/client.hpp`, `src/client.cpp`: декодирование Opus, ресемплинг и воспроизведение через `libpulse-simple` |

## Тесты

- `test_audio`: все upstream-тесты `magnum-opus` (`strings_ascii`, `encode_mono`, `encode_stereo`, `SoftClip`, `packet::*`, `pad`/`unpad`, `encode_bad_rate`, `encode_bad_buffer`, `repacketizer`), тесты `resample_channels`, headless-проверка `get_pa_sources`/`get_pa_monitor`, а также сквозной тест PCM → IPC `"_pa"` → `audio_service::create()` → Opus `AudioFrame` → `client::AudioHandler`.

## Сборка и запуск (GitHub Actions)

```console
$ cmake -B build -S examples/19_d1013487_source_code_part16 -G Ninja -DCMAKE_BUILD_TYPE=Release
$ cmake --build build --parallel 3
$ ./build/cppdesk
cppdesk 1.1.2 step 19 (d1013487 part 16): + magnum-opus + pulsectl + audio — clipboard/ui pending.
```
