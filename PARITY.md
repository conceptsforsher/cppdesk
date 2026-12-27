# Полнота перевода: `rustdesk@d1013487` → `cppdesk`

Этот документ отвечает на вопрос «насколько перевод полон» и «почему LOC меньше,
чем у современного RustDesk». Все цифры воспроизводимы: они посчитаны по дереву
upstream-коммита [`d1013487`](https://github.com/rustdesk/rustdesk/commit/d1013487e2f3862e2f801ef1a704bb61fdff8bbb)
(v1.1.2, 2021-03-29) и по текущему дереву этого репозитория.

## 1. Что именно переводится

Цель проекта — не сегодняшний RustDesk, а **конкретный коммит `d1013487`**
(первый коммит с исходным кодом, v1.1.2). На этот момент репозиторий upstream
состоит из 176 файлов и **35 276 строк всего**, в том числе:

| Категория upstream | Строк |
|---|---:|
| Rust-код (`*.rs`, включая in-file тесты) | 22 691 |
| Sciter UI (`*.tis` / `*.css` / `*.html`, 22 файла) | 4 833 |
| `Cargo.lock` (425 пакетов зависимостей) | 4 296 |
| `LICENSE` | 674 |
| Protobuf-схемы (`*.proto`) | 534 |
| C/C++ вставки (`src/windows.cc`, `vpx_ffi.h`, `opus_ffi.h`) | 376 |
| Прочее (README, `.ico`, CI, TOML, build.rs) | ~1 900 |

То есть **весь** upstream-коммит — это ~35k строк, из них «авторского» кода
приложения и библиотек — **27 041 строка** (Rust + Sciter UI, без `Cargo.lock`,
LICENSE и метаданных).

## 2. Сравнение объёма

Подсчёт: все строки файлов (включая комментарии и пустые), `protos/gen`
(57 747 строк сгенерированного protoc-кода) исключён — upstream его не хранит,
он генерируется при сборке.

| Модуль | upstream (`d1013487`) | `cppdesk` (C++20) | Комментарий |
|---|---:|---:|---|
| Приложение `src/` (логика) | 10 732 | 14 341 | `src/**` + `include/rustdesk/**`, включая GTK3-фронтенд |
| UI (Sciter → GTK3+Cairo) | 4 833 | ↳ входит выше | 22 ассета Sciter заменены на `src/ui/gtk_ui.cpp` |
| `libs/hbb_common` | 2 146 | 5 291 | свои TOML/JSON/mpsc/codec вместо крейтов |
| `libs/scrap` | 3 164 | 1 438 | libvpx/libyuv/X11 напрямую, без FFI-обёрток |
| `libs/enigo` | 2 330 | 1 070 | libxdo/X11/Win32/Cocoa напрямую |
| `libs/pulsectl` | 1 220 | 870 | только API, нужное приложению |
| `libs/magnum-opus` | 938 | 738 | обёртка над системным libopus |
| `libs/systray-rs` | 873 | 800 | GTK3 / `Shell_NotifyIconW` / Cocoa |
| `libs/parity-tokio-ipc` | 805 | 719 | Unix-сокеты + Windows named pipes |
| Protobuf-схемы | 534 | 539 | те же `.proto` с C++-скоупингом |
| **Итого авторского кода** | **27 041** | **25 267** | **93.4 %** |
| Тесты (`tests/`, отдельные) | встроены в `.rs` | 7 987 | 27 сьютов CTest |

Для сравнения: если считать только Rust (22 691) против нашего C++ без тестов
(25 267), C++-порт даже немного больше — заголовочные файлы и явные
платформенные реализации дают этот прирост.

## 3. Карта соответствия файлов

| Upstream | C++ |
|---|---|
| `src/main.rs` | `src/main.cpp` |
| `src/lib.rs` (карта модулей) | `CMakeLists.txt` (список `src/*.cpp`) |
| `src/client.rs` | `src/client.cpp`, `include/rustdesk/client.hpp` |
| `src/common.rs` | `src/common.cpp`, `include/rustdesk/common.hpp` |
| `src/ipc.rs` | `src/ipc.cpp`, `include/rustdesk/ipc.hpp` |
| `src/rendezvous_mediator.rs` | `src/rendezvous_mediator.cpp` |
| `src/server.rs` | `src/server.cpp` |
| `src/server/connection.rs` | `src/connection.cpp` |
| `src/server/service.rs` | `include/rustdesk/service.hpp` |
| `src/server/{audio,clipboard,input,video}_service.rs` | `src/*_service.cpp` |
| `src/port_forward.rs` | `src/port_forward.cpp` |
| `src/cli.rs` | `src/cli.cpp`, `include/rustdesk/cli.hpp` |
| `src/platform/mod.rs` | `include/rustdesk/platform.hpp` |
| `src/platform/{linux,windows,macos}.rs` | `src/platform/*.cpp` |
| `src/ui.rs` | `src/ui/ui.cpp`, `include/rustdesk/ui.hpp` |
| `src/ui/{cm,remote,macos}.rs` | `src/ui/*.cpp`, `include/rustdesk/ui_*.hpp` |
| `src/ui/*.tis`, `*.css`, `*.html` (22 файла) | `src/ui/gtk_ui.cpp` (GTK3 + Cairo) |
| `libs/hbb_common/src/*.rs` | `libs/hbb_common/src/*.cpp` |
| `libs/scrap/src/{common,x11,dxgi,quartz}/*.rs` | `libs/scrap/src/*.cpp` |
| `libs/enigo/src/*.rs` | `libs/enigo/src/*.cpp` |
| `libs/pulsectl/src/*.rs` | `libs/pulsectl/src/pulsectl.cpp` |
| `libs/magnum-opus/src/*.rs` | `libs/magnum-opus/src/opus.cpp` |
| `libs/systray-rs/src/**` | `libs/systray-rs/src/*.cpp` |
| `libs/parity-tokio-ipc/src/*.rs` | `libs/parity-tokio-ipc/src/{unix,win}.cpp` |
| `src/windows.cc` | `src/platform/windows.cc` (дословно) |

## 4. Замена сторонних крейтов системными библиотеками

Переводятся только исходники RustDesk. Внешние зависимости (они не входят в
репозиторий upstream) заменены системными библиотеками:

| Rust-крейт | Замена в C++ |
|---|---|
| `tokio`, `futures` | `std::thread`, `poll()`, `hbb_common/mpsc.hpp` |
| `protobuf` | `libprotobuf` (protoc генерирует те же сообщения) |
| `sodiumoxide` | `libsodium` |
| `vpx-sys`, `libyuv-sys` | системные `libvpx`, `libyuv` |
| `cpal`, `oboe` | PulseAudio (`libpulse-simple`) напрямую |
| `copypasta` | X11 ICCCM / Win32 Clipboard / `pbcopy`/`pbpaste` |
| `enigo`, `libxdo` | `libxdo` + X11/XFixes + Win32 + Cocoa напрямую |
| `systray-rs` | GTK3 `GtkStatusIcon` / `Shell_NotifyIconW` / Cocoa |
| `parity-tokio-ipc` | Unix domain sockets + Windows named pipes |
| `tokio::sync::mpsc` | `hbb_common/mpsc.hpp` |
| `serde_json` | собственный `hbb_common/json.hpp` |
| `toml`/`confy` | собственный `hbb_common/toml.hpp` |
| `zstd` | `libzstd` |
| `sciter` (закрытый) | **GTK3 + Cairo** (открытая замена) |

## 5. Известные ограничения (честно)

| Что | Объём upstream | Состояние |
|---|---:|---|
| `libs/hbb_common/src/quic.rs` | 135 | Не портирован: модуль за `#[cfg(feature = "quic")]`, в `Cargo.toml` фича выключена и в сборку приложения не входит (используется `tcp::FramedStream`) |
| macOS UI | `src/ui/macos.rs` 145 | `src/ui/macos.cpp` — только меню-бар (30 строк); Cocoa-фронтенд не реализован, на macOS окна не открываются |
| macOS screen capture | `libs/scrap/src/quartz/*` 579 | `quartz.cpp` — 120 строк, частичная заглушка |
| macOS input | `libs/enigo/src/macos/*` 756 | `macos.cpp` — 192 строки, базовые события |
| macOS tray | 28 | `NotImplementedError` |
| Windows | `platform` 981, `dxgi` 751, `enigo` 443, `systray` 460 | Код написан (505/307/208/253 строк), но CI собирает только Linux — Windows-сборка не проверяется |
| GTK3-фронтенд | 4 833 (Sciter) | Все 4 окна (главное, установка, CM, удалённый стол) реализованы и проверяются живым smoke-тестом под Xvfb, но это не побайтовый перенос Sciter-разметки |

**Linux (целевая платформа CI) — полный функционал**: подключение, логин,
VP9-видео, Opus-аудио, ввод, буфер обмена, передача файлов, проброс портов,
трей, сервис, менеджер подключений. Всё это покрыто 27 сьютами CTest, включая
живые Xvfb-тесты.

## 6. Почему «130k LOC» — это про другое

Цифра ~130k (и больше) относится к **современному** RustDesk, а не к
`d1013487`. По GitHub Languages API текущего `master` (2026-12-27):

| Язык | Байт исходников |
|---|---:|
| Rust | 9 416 291 |
| Dart (Flutter UI) | 3 086 049 |
| Python | 239 456 |
| C++ | 206 489 |
| Kotlin / C / Swift / Obj-C++ | ~620 000 |

Это ~13.7 МБ исходников — порядка 400k+ строк, плюс 425 крейтов из `Cargo.lock`
(их исходники лежат в реестре crates.io и в репозиторий не входят). В 2021
году в `d1013487` ничего этого ещё не было: ни Flutter, ни переводов на десятки
языков, ни расширенного `hbb_common`.

## 7. Как проверить самому

```bash
# upstream-дерево нужного коммита
git clone https://github.com/rustdesk/rustdesk && cd rustdesk
git checkout d1013487e2f3862e2f801ef1a704bb61fdff8bbb
find . -name '*.rs' | xargs wc -l | tail -1      # 22 691

# наш порт
cd cppdesk
find src include libs -name '*.cpp' -o -name '*.hpp' | grep -v protos/gen | xargs wc -l | tail -1
```

Сборка и тесты — только в CI: [`.github/workflows/ci.yml`](.github/workflows/ci.yml).
В каждом прогоне `build-and-test` публикует артефакт
`cppdesk-linux-x86_64.tar.gz` (бинарник + `VERSION.txt` + `HELP.txt`).
