# Step 20 — "source code", part 17 (RustDesk `d1013487`)

Source: [`rustdesk/rustdesk@d1013487`](https://github.com/rustdesk/rustdesk/commit/d1013487e2f3862e2f801ef1a704bb61fdff8bbb)
(AuthorDate 2021-03-29; parent `002fce13`.)

Это **часть 17 upstream-коммита `d1013487`**: кроссплатформенный буфер обмена `ClipboardContext` (полный протокол ICCCM X11 `CLIPBOARD` с фоновым потоком-владельцем и поддержкой `UTF8_STRING`/`TARGETS`/`STRING`/`INCR` на Linux, Win32 `CF_UNICODETEXT` на Windows, `pbcopy`/`pbpaste` на macOS), функции `check_clipboard`/`update_clipboard` и полный сервис `clipboard_service`.

## Что изменилось по сравнению со step 19

| Upstream | Перевод на C++ |
|---|---|
| `copypasta::ClipboardContext` (через `x11-clipboard` на Linux) | `include/rustdesk/clipboard.hpp`, `src/clipboard.cpp`: `ClipboardContext` с фоновым X11-владельцем выделения `CLIPBOARD` и поддержкой `UTF8_STRING`/`INCR`, а также ветками Win32 и macOS |
| `src/common.rs` (`check_clipboard`, `update_clipboard`) | `include/rustdesk/common.hpp`, `src/common.cpp`: дедупликация по `ClipboardState`/`CONTENT`, zstd-сжатие при выигрыше по размеру и проверка UTF-8 |
| `src/server/clipboard_service.rs` (`State`, `run`, `new`) | `include/rustdesk/clipboard_service.hpp`, `src/clipboard_service.cpp`: периодический опрос каждые 333 мс, подавление первого предсуществующего значения и рассылка `Message::Clipboard` |

## Тесты

- `test_clipboard`: безопасный отказ в headless-режиме без `DISPLAY` и отклонение невалидного UTF-8; живой тест под `Xvfb` с UTF-8 round-trip через ICCCM `CLIPBOARD`, сжатием/распаковкой zstd и реальной рассылкой обновлений сервисом `clipboard_service::create()`.

## Сборка и запуск (GitHub Actions)

```console
$ cmake -B build -S examples/20_d1013487_source_code_part17 -G Ninja -DCMAKE_BUILD_TYPE=Release
$ cmake --build build --parallel 3
$ ./build/cppdesk
cppdesk 1.1.2 step 20 (d1013487 part 17): + X11 clipboard + clipboard_service — platform/ui pending.
```
