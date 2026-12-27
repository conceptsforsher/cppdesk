# Step 18 — "source code", part 15 (RustDesk `d1013487`)

Source: [`rustdesk/rustdesk@d1013487`](https://github.com/rustdesk/rustdesk/commit/d1013487e2f3862e2f801ef1a704bb61fdff8bbb)
(AuthorDate 2021-03-29; parent `002fce13`.)

Это **часть 15 upstream-коммита `d1013487`**: библиотека эмуляции ввода `libs/enigo` (`libxdo` на Linux, `SendInput` на Windows, `CoreGraphics` на macOS, плюс DSL-парсер), захват координат и изображения курсора через X11/`libxdo`/`XFixes`, и полные сервисы `input_service` (`new_pos`, `new_cursor`).

## Что изменилось по сравнению со step 17

| Upstream | Перевод на C++ |
|---|---|
| `libs/enigo/src/{lib,dsl,linux,win,macos}.rs` | `libs/enigo/include/enigo/enigo.hpp`, `libs/enigo/src/{dsl,linux,win,macos}.cpp`: `Enigo`, `MouseButton`, `Key`/`KeyKind`, полный DSL (`tokenize`/`eval`), реальный ввод через `libxdo` (с безопасным no-op при отсутствии `DISPLAY`), Win32 `SendInput`, macOS `CGEvent` |
| `src/platform/linux.rs` (`get_cursor_pos`, `get_cursor`, `get_cursor_data`, `reset_input_cache`) | `include/rustdesk/platform.hpp`, `src/platform/linux.cpp`: `xdo_get_mouse_location` + `XFixesGetCursorImage` с конвертацией ARGB→RGBA |
| `src/server/input_service.rs` (`StateCursor`, `StatePos`, `run_cursor`, `run_pos`, `new_cursor`, `new_pos`) | `src/input_service.cpp`: реальный `enigo::Enigo`, периодический опрос позиции и формы курсора (33 мс) со сжатием zstd и кэшированием `CursorData` |

## Тесты

- `test_enigo`: тесты DSL-парсера (1:1 с `dsl.rs`), проверка безопасной работы без `DISPLAY`, живой запуск под `Xvfb` с перемещением мыши через `Enigo` → `libxdo` → чтение позиции `get_cursor_pos`, рассылка `CursorPosition` через `input_service::new_pos()`, захват `XFixes` курсора (`get_cursor`/`get_cursor_data`), а также `key_down`/`get_key_state`/`key_up` для `Shift`.

## Сборка и запуск (GitHub Actions)

```console
$ cmake -B build -S examples/18_d1013487_source_code_part15 -G Ninja -DCMAKE_BUILD_TYPE=Release
$ cmake --build build --parallel 3
$ ./build/cppdesk
cppdesk 1.1.2 step 18 (d1013487 part 15): + enigo + XFixes cursor — audio/clipboard/ui pending.
```
