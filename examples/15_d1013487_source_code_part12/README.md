# Step 15 — "source code", part 12 (RustDesk `d1013487`)

Source: [`rustdesk/rustdesk@d1013487`](https://github.com/rustdesk/rustdesk/commit/d1013487e2f3862e2f801ef1a704bb61fdff8bbb)
(AuthorDate 2021-03-29; parent `002fce13`.)

Это **часть 12 upstream-коммита `d1013487`**: основной цикл серверного соединения (`src/server/connection.rs`), серверные точки входа (`src/server.rs`), часть `src/platform/linux.rs`, состояние `video_service` / `input_service` и вспомогательные слои `mpsc`, `process`, `whoami`.

## Что изменилось по сравнению со step 14

| Upstream | Перевод на C++ |
|---|---|
| `src/server/connection.rs` (`Connection`, `start`, `start_ipc`, `try_activate_screen`, `CLICK_TIME`, `LOGIN_FAILURES`) | `include/rustdesk/connection.hpp`, `src/connection.cpp`: событийный цикл на `poll()` поверх TCP-потока, wake-каналов `ConnQueue` / `mpsc::UnboundedReceiver` и таймеров `Interval`; полный разбор входящих protobuf-сообщений (логин/SHA-256, файловый менеджер, проброс портов, опции, чат, ввод, задержка), связь с `_cm` по IPC |
| `src/server.rs` (`accept_connection`, `create_tcp_connection_`, `create_relay_connection`, `start_server`) | `include/rustdesk/server.hpp`, `src/server.cpp`: рукопожатие `SignedId` + `PublicKey`/secretbox, прием hole-punched соединений и ретрансляции, запуск IPC-сервера и `RendezvousMediator::start_all()` |
| `src/platform/linux.rs` (часть 1) | `include/rustdesk/platform.hpp`, `src/platform/linux.cpp`: запросы `loginctl` (`seat0`), `get_display_server`, `get_active_username`, `is_prelogin`, `is_root`, `run_as_user`, `lock_screen`, `toggle_privacy_mode`, `block_input`, `is_installed` |
| `src/server/video_service.rs` (состояние) | `include/rustdesk/video_service.hpp`, `src/video_service.cpp`: `CURRENT_DISPLAY`, `LAST_ACTIVE`, `SWITCH`, латентности и качество изображения (`convert_quality`, `get_image_quality`, `update_*_latency`, `get_displays`/`switch_display`/`refresh`/`switch_to_primary`) |
| `src/server/input_service.rs` (обработка событий) | `include/rustdesk/input_service.hpp`, `src/input_service.cpp`: `is_left_up`, `is_enter`, `handle_mouse`, `handle_key`, `KEY_MAP`, `LATEST_INPUT`, `send_sas` |
| `tokio::sync::mpsc` / `std::process` / `whoami` | `libs/hbb_common/include/hbb_common/mpsc.hpp`, `include/rustdesk/process.hpp`, `src/process.cpp`, `include/rustdesk/whoami.hpp`, `src/whoami.cpp` |
| Сборка библиотеки `rustdesk` | `CMakeLists.txt`: статическая библиотека `rustdesk` (аналог `[lib]` в `Cargo.toml`), которую линкуют `cppdesk` и все тесты |

## Тесты

- `test_mpsc`: семантика unbounded-канала и `WakePipe`.
- `test_platform`: `loginctl`/seat0-парсинг, `is_prelogin`, `is_root`, `process::spawn`/`output`.
- `test_connection`: полный протокол серверного соединения, аутентификация, `LOGIN_FAILURES`, проброс портов, передача файлов, взаимодействие с `_cm` по IPC, опции, задержки.
- `test_server`, `test_tcp`, `test_json`: расширены проверками рукопожатий, `try_next()`, `connect_host`, `from_utf8_lossy`.

## Сборка и запуск (GitHub Actions)

```console
$ cmake -B build -S examples/15_d1013487_source_code_part12 -G Ninja -DCMAKE_BUILD_TYPE=Release
$ cmake --build build --parallel 3
$ ./build/cppdesk
cppdesk 1.1.2 step 15 (d1013487 part 12): + server connection — ui/platform pending.
```
