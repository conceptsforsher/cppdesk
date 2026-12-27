# Step 17 — "source code", part 14 (RustDesk `d1013487`)

Source: [`rustdesk/rustdesk@d1013487`](https://github.com/rustdesk/rustdesk/commit/d1013487e2f3862e2f801ef1a704bb61fdff8bbb)
(AuthorDate 2021-03-29; parent `002fce13`.)

Это **часть 14 upstream-коммита `d1013487`**: библиотека захвата экрана и видеокодека `libs/scrap`, полный цикл захвата/кодирования в `src/video_service.cpp` и клиентский декодер `VideoHandler` в `src/client.cpp`.

## Что изменилось по сравнению со step 16

| Upstream | Перевод на C++ |
|---|---|
| `libs/scrap/src/common/codec.rs` (`Encoder`, `Decoder`, `Image`, `Config`, `VideoCodecId`) | `libs/scrap/include/scrap/scrap.hpp`, `libs/scrap/src/codec.cpp`: реальный `libvpx` VP8/VP9 кодер и декодер (`VPX_CBR`, `VPX_KF_DISABLED`, `VP8E_SET_CPUUSED`, `VP9E_SET_ROW_MT`, `VP9E_SET_TILE_COLUMNS`) |
| `libs/scrap/src/common/convert.rs` (`bgra_to_i420`, `i420_to_rgb`, `nv12_to_i420`, `ARGBMirror`, `ARGBRotate`) | `libs/scrap/src/convert.cpp`: конвертация через `libyuv` при наличии, иначе точная BT.601-реализация на C++ |
| `libs/scrap/src/{x11,dxgi,quartz}/*` (`Display`, `Capturer`) | `libs/scrap/src/x11.cpp` (XCB + RandR + MIT-SHM с фоллбеком `xcb_get_image` и исправлением UAF из `iter.rs`), `libs/scrap/src/dxgi.cpp` (DXGI + GDI для Windows), `libs/scrap/src/quartz.cpp` (CoreGraphics для macOS) |
| `src/server/video_service.rs` (`run`, `handle_one_frame`, `get_current_display`, `get_quality`) | `src/video_service.cpp`: захват кадров 30 FPS, IEEE CRC-32 дедупликация, переключение дисплеев и рассылка `SwitchDisplay`, кодирование в `VideoFrame::vp9s` |
| `src/client.rs` (`VideoHandler`) | `include/rustdesk/client.hpp`, `src/client.cpp`: декодирование `VP9s` в BGRA-буфер (`handle_vp9s`, `reset`, `rgb`, `width`, `height`) |

## Тесты

- `test_scrap`: конвертация BGRA↔I420↔RGB, зеркалирование и поворот, полный цикл `scrap::Encoder` → `scrap::Decoder` → `client::VideoHandler`, проверка отказа `"connection refused"` без `DISPLAY` и живой захват экрана под `Xvfb` с передачей VP9 через `video_service::create()` и декодированием в `VideoHandler`.

## Сборка и запуск (GitHub Actions)

```console
$ cmake -B build -S examples/17_d1013487_source_code_part14 -G Ninja -DCMAKE_BUILD_TYPE=Release
$ cmake --build build --parallel 3
$ ./build/cppdesk
cppdesk 1.1.2 step 17 (d1013487 part 14): + scrap + VP9 video — input/audio/ui pending.
```
