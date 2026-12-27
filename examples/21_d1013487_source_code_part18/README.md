# Step 21 — "source code", part 18 (RustDesk `d1013487`)

Source: [`rustdesk/rustdesk@d1013487`](https://github.com/rustdesk/rustdesk/commit/d1013487e2f3862e2f801ef1a704bb61fdff8bbb)
(AuthorDate 2021-03-29; parent `002fce13`.)

Это **часть 18 upstream-коммита `d1013487`**: завершение платформенного слоя (Linux `start_os_service`, `get_cm`, `get_display`, `is_login_wayland`, `fix_login_wayland`; полные модули Windows и macOS; Windows Named Pipes IPC; MAC-адресный `get_auto_id`) и библиотека системного трея `libs/systray-rs`.

## Что изменилось по сравнению со step 20

| Upstream | Перевод на C++ |
|---|---|
| `src/platform/linux.rs` (`start_os_service`, `get_cm`, `get_display`, `is_login_wayland`, `fix_login_wayland`, `_get_display_manager`) | `include/rustdesk/platform.hpp`, `src/platform/linux.cpp`: супервизор `--service` с обработкой `SIGINT`/`SIGTERM` и перезапуском `--server`, определение `DISPLAY`, проверка GDM/Wayland |
| `src/platform/windows.rs` (981 строка) | `src/platform/windows.cpp`: курсор (`windows.cc`), Windows Service Control Manager, `try_change_desktop`, `install_me`/`uninstall_me`/`update_me`, `toggle_privacy_mode`, `block_input` |
| `src/platform/macos.rs` (335 строк) | `src/platform/macos.cpp`: Accessibility (`AXIsProcessTrustedWithOptions`), Screen Recording, курсор, `launchctl asuser`, `CGSession -suspend`, `start_os_service` |
| `libs/parity-tokio-ipc/src/win.rs` (488 строк) | `libs/parity-tokio-ipc/src/win.cpp`: Windows Named Pipes с SID/ACL/DACL атрибутами безопасности |
| `libs/systray-rs/src/{lib.rs,api/*}` | `libs/systray-rs/{include/systray/systray.hpp,src/{systray,linux,win,macos}.cpp}`: GTK3 системный трей на Linux, Win32 `Shell_NotifyIconW` на Windows, меню, иконка, таймер |
| `libs/hbb_common/src/config.rs` (`get_auto_id`) | `libs/hbb_common/src/config.cpp`: генерация ID по MAC-адресу первого не-loopback интерфейса (`/sys/class/net/*/address`) |

## Тесты

- `test_platform`: расширен проверками `get_cm()`, `get_display()` (`w` и фоллбек `ls`), `is_login_wayland_file()`, `get_display_manager()`, а также запуском и остановкой `start_os_service()` с реальным дочерним `--server`.
- `test_systray`: headless-проверка ошибки инициализации без `DISPLAY` и живой запуск GTK3-трея под `Xvfb` с пунктами меню, разделителем, таймером и диспетчеризацией событий.

## Сборка и запуск (GitHub Actions)

```console
$ cmake -B build -S examples/21_d1013487_source_code_part18 -G Ninja -DCMAKE_BUILD_TYPE=Release
$ cmake --build build --parallel 3
$ ./build/cppdesk
cppdesk 1.1.2 step 21 (d1013487 part 18): + platform + systray + win IPC — ui/entry pending.
```
