# Step 22 — `d1013487` part 19: полный UI, нативный GTK3+Cairo фронтенд и финальный `main.cpp`

Заключительная 19-я часть перевода коммита [`d1013487`](https://github.com/rustdesk/rustdesk/commit/d1013487e2f3862e2f801ef1a704bb61fdff8bbb) (`rustdesk` v1.1.2) на C++20. Завершает полный перенос приложения: слой пользовательского интерфейса, нативный открытый GUI на GTK3 + Cairo (замена проприетарного Sciter) и полную точку входа `src/main.cpp`.

## Что перенесено в этом шаге

- **`include/rustdesk/ui.hpp`, `src/ui/ui.cpp`** (перевод `src/ui.rs`):
  - Контроллер `UI`: ID/пароль через IPC, настройки, список аудиовходов (`get_sound_inputs`), `test_if_valid_server`, сохранение/чтение размеров окна, история недавних сессий (`get_recent_sessions`, `remove_peer`), запуск дочерних окон (`new_remote`), диагностика Wayland (`get_error`, `is_login_wayland`, `fix_login_wayland`), проверка обновлений.
  - Фоновый цикл статуса подключения к локальному IPC-серверу (`check_connect_status_loop`), очистка завершившихся дочерних процессов (`check_zombie`), системный трей (`start_tray` поверх `libs/systray-rs`) и маршрутизация окон `ui::start(args)`.
- **`include/rustdesk/ui_cm.hpp`, `src/ui/cm.cpp`** (перевод `src/ui/cm.rs`):
  - Контроллер `ConnectionManager` и абстрактный интерфейс `CmView`: сервер входящих IPC-соединений (`_cm`), управление правами (`switch_permission`), авторизация (`authorize`), чат (`send_msg`), закрытие сеансов (`close`), полная обработка файловых команд `ipc::FS::*` (`ReadDir`, `CreateDir`, `NewWrite`, `WriteBlock`, `WriteDone`, `CancelWrite`, `RemoveFile`, `RemoveDir`) и поток захвата аудио PulseAudio (`_pa`) на Linux.
- **`include/rustdesk/ui_remote.hpp`, `src/ui/remote.cpp`** (перевод `src/ui/remote.rs`):
  - Контроллер `RemoteHandler` (реализует `client::Interface`) и абстрактный интерфейс `RemoteView`:
  - Полный `Remote::io_loop` (`poll` поверх `TcpFramedStream` и `mpsc::UnboundedReceiver`), фоновый поток клиентского буфера обмена, декодирование VP9 (`VideoHandler`) и Opus (`AudioHandler`), курсор (`CursorData`/`CursorId`/`CursorPosition`), чат, переключение дисплеев, качество изображения и опции, двунаправленная передача и удаление файлов (`read_jobs`/`write_jobs`/`remove_jobs`), а также цикл проброса портов и RDP (`run_port_forward_loop`).
- **`src/ui/macos.cpp`** (перевод `src/ui/macos.rs` для macOS).
- **`include/rustdesk/gtk_ui.hpp`, `src/ui/gtk_ui.cpp`** (нативный GTK3 + Cairo фронтенд вместо закрытого Sciter):
  - Все четыре окна приложения: главное окно (`index`), установщик (`--install`), менеджер входящих подключений (`--cm`) и окно удалённого сеанса (`--connect`, `--file-transfer`, `--port-forward`, `--rdp`) с видеохолстом Cairo `RGB24` (BGRA), обработкой мыши/клавиатуры/колеса, кастомным `GdkCursor`, панелью инструментов, двухпанельным файловым менеджером и `gdk_keyval_to_vk`.
- **`src/main.cpp`** (полный перевод `src/main.rs`):
  - Поддержка всех флагов CLI/демона/GUI: `--version`/`-V`, `--help`/`-h`, `--service`, `--server`/`-s`, `--import-config`, `--remove`, `--uninstall`/`--update`/`--reinstall`, `-p <id:local:remote[:host]>`, `--cm`, `--connect`, `--file-transfer`, `--port-forward`, `--rdp`, `--play`, `--install`, `--tray` и режим запуска по умолчанию (фоновый `start_server(false, false)` + главное окно GTK3).
- **`tests/test_ui.cpp`**:
  - Юнит- и интеграционные тесты `UI`, `ConnectionManager` (живой `_cm` IPC + чат + права + все `ipc::FS` операции), сквозного `RemoteHandler` + `Remote::io_loop` (SHA-256 логин, реальный VP9 кадр, курсор, чат, ввод, передача файла), `gdk_keyval_to_vk` и живой smoke-тест всех GTK3 + Cairo окон под `Xvfb`.

## Сборка и проверка

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 3
ctest --test-dir build --output-on-failure
./build/cppdesk --version
```
