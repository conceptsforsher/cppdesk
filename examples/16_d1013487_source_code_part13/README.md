# Step 16 — "source code", part 13 (RustDesk `d1013487`)

Source: [`rustdesk/rustdesk@d1013487`](https://github.com/rustdesk/rustdesk/commit/d1013487e2f3862e2f801ef1a704bb61fdff8bbb)
(AuthorDate 2021-03-29; parent `002fce13`.)

Это **часть 13 upstream-коммита `d1013487`**: проброс TCP/RDP-портов (`src/port_forward.rs`, 163L) и CLI-сессия проброса (`src/cli.rs`, 94L).

## Что изменилось по сравнению со step 15

| Upstream | Перевод на C++ |
|---|---|
| `src/port_forward.rs` (`listen`, `connect_and_login`, `run_forward`, `run_rdp`) | `include/rustdesk/port_forward.hpp`, `src/port_forward.cpp`: локальный `TcpListener`, режим RDP при `port == 0` (`mstsc /v:localhost:<port>`), `poll()`-цикл авторизации с буферизацией ранних байт локального клиента до перехода в raw-режим, двунаправленная пересылка raw-потоков |
| `src/cli.rs` (`Session`, `start_one_port_forward`, `rpassword`) + разбор `-p` из `src/main.rs` | `include/rustdesk/cli.hpp`, `src/cli.cpp`: реализация `client::Interface` для терминала, ввод пароля без эха (`termios` / Win32 `SetConsoleMode`), разбор `remote-id:local-port:remote-port[:remote-host]` |

## Тесты

- `test_port_forward`: разбор аргументов `--port-forward`, сценарии ввода/повторного ввода пароля `cli::Session`, двунаправленный `run_forward` (64 KiB), сквозной тест `port_forward::listen` + `cli::Session` через реальные `rustdesk::Server` и `Connection::start` (включая ранние байты до логина, `DataNewRdp` и `DataClose`).

## Сборка и запуск (GitHub Actions)

```console
$ cmake -B build -S examples/16_d1013487_source_code_part13 -G Ninja -DCMAKE_BUILD_TYPE=Release
$ cmake --build build --parallel 3
$ ./build/cppdesk
cppdesk 1.1.2 step 16 (d1013487 part 13): + port_forward + cli — media/ui pending.
```
