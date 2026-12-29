# Translation Completeness Audit: `rustdesk@d1013487` -> `cppdesk`

This document audits the completeness of the historical `d1013487` (v1.1.2, 2021-03-29)
translation track at the repository root and explains how it relates to the modern
RustDesk v1.5.5 (`8cf2266`) translation track under [`modern/`](modern/) (tracked in
[MODERN.md](MODERN.md)).

**License**: `AGPL-3.0-only` (see [`LICENSE`](LICENSE), matching upstream RustDesk).

## 1. Historical Baseline Scope (`d1013487`, v1.1.2)

The root repository tree translates upstream commit
[`d1013487`](https://github.com/rustdesk/rustdesk/commit/d1013487e2f3862e2f801ef1a704bb61fdff8bbb)
(v1.1.2, 2021-03-29), which consisted of 176 files and 35,276 total lines:

| Upstream category (`d1013487`) | Lines |
|---|---:|
| Rust source (`*.rs`, including inline tests) | 22,691 |
| Sciter UI (`*.tis` / `*.css` / `*.html`, 22 files) | 4,833 |
| `Cargo.lock` (425 external crates) | 4,296 |
| `LICENSE` | 674 |
| Protobuf schemas (`*.proto`) | 534 |
| C/C++ snippets (`src/windows.cc`, `vpx_ffi.h`, `opus_ffi.h`) | 376 |
| Other (README, `.ico`, CI, TOML, `build.rs`) | ~1,900 |

Authored application and library code in `d1013487` totals **27,041 lines** (Rust + Sciter UI,
excluding `Cargo.lock`, license text, and packaging metadata).

## 2. Size Comparison (`d1013487` Track)

Generated protobuf sources (`protos/gen`, 57,747 lines) are excluded because upstream generates
them at build time rather than committing them.

| Module | Upstream (`d1013487`) | `cppdesk` (C++20) | Notes |
|---|---:|---:|---|
| Application `src/` (logic) | 10,732 | 14,341 | `src/**` + `include/rustdesk/**`, including GTK3 frontend |
| UI (Sciter -> GTK3+Cairo) | 4,833 | included above | 22 Sciter assets replaced by native `src/ui/gtk_ui.cpp` |
| `libs/hbb_common` | 2,146 | 5,291 | Native TOML/JSON/mpsc/codec replacing Rust crates |
| `libs/scrap` | 3,164 | 1,438 | Direct libvpx/libyuv/X11 integration without FFI glue |
| `libs/enigo` | 2,330 | 1,070 | Direct libxdo/X11/Win32/Cocoa integration |
| `libs/pulsectl` | 1,220 | 870 | PulseAudio API subset used by the application |
| `libs/magnum-opus` | 938 | 738 | Wrapper over system `libopus` |
| `libs/systray-rs` | 873 | 800 | GTK3 / `Shell_NotifyIconW` / Cocoa |
| `libs/parity-tokio-ipc` | 805 | 719 | Unix domain sockets + Windows named pipes |
| Protobuf schemas | 534 | 539 | Identical `.proto` files with C++ scoping |
| **Total authored code** | **27,041** | **25,267** | **93.4%** |
| Standalone tests (`tests/`) | inline in `.rs` | 7,987 | 27 CTest suites |

## 3. File Mapping (`d1013487` Track)

| Upstream | C++ |
|---|---|
| `src/main.rs` | `src/main.cpp` |
| `src/lib.rs` (module map) | `CMakeLists.txt` |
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
| `src/ui/*.tis`, `*.css`, `*.html` (22 files) | `src/ui/gtk_ui.cpp` (GTK3 + Cairo) |
| `libs/hbb_common/src/*.rs` | `libs/hbb_common/src/*.cpp` |
| `libs/scrap/src/{common,x11,dxgi,quartz}/*.rs` | `libs/scrap/src/*.cpp` |
| `libs/enigo/src/*.rs` | `libs/enigo/src/*.cpp` |
| `libs/pulsectl/src/*.rs` | `libs/pulsectl/src/pulsectl.cpp` |
| `libs/magnum-opus/src/*.rs` | `libs/magnum-opus/src/opus.cpp` |
| `libs/systray-rs/src/**` | `libs/systray-rs/src/*.cpp` |
| `libs/parity-tokio-ipc/src/*.rs` | `libs/parity-tokio-ipc/src/{unix,win}.cpp` |
| `src/windows.cc` | `src/platform/windows.cc` (verbatim) |

## 4. External Crate Replacements

| Rust crate | C++ replacement |
|---|---|
| `tokio`, `futures` | `std::thread`, `poll()`, `hbb_common/mpsc.hpp` |
| `protobuf` | `libprotobuf` (`protoc` generates wire-identical messages) |
| `sodiumoxide` | `libsodium` |
| `vpx-sys`, `libyuv-sys` | System `libvpx`, `libyuv` |
| `cpal`, `oboe` | PulseAudio (`libpulse-simple`) directly |
| `copypasta` | X11 ICCCM / Win32 Clipboard / `pbcopy`/`pbpaste` |
| `enigo`, `libxdo` | `libxdo` + X11/XFixes + Win32 + Cocoa |
| `systray-rs` | GTK3 `GtkStatusIcon` / `Shell_NotifyIconW` / Cocoa |
| `parity-tokio-ipc` | Unix domain sockets + Windows named pipes |
| `tokio::sync::mpsc` | `hbb_common/mpsc.hpp` |
| `serde_json` | Native `hbb_common/json.hpp` |
| `toml` / `confy` | Native `hbb_common/toml.hpp` |
| `zstd` | `libzstd` |
| `sciter` (proprietary) | **GTK3 + Cairo** (open-source native UI) |

## 5. Present-Day RustDesk (`8cf2266`, v1.5.5) Track

Present-day RustDesk has grown to **~334,000+ lines** across Rust `src/` (~168k),
workspace `libs/` (~58k), and Flutter/Dart UI (~92k) plus 55+ locale translation tables,
WebRTC/WebSocket/TLS/proxy transports, multi-codec video (VP8/VP9/AV1/H.264/H.265/I444),
Wayland/PipeWire/DRM capture, uinput, multi-format clipboard + file copy-paste,
trusted devices v2, 2FA TOTP, whiteboard, remote printing, PTY terminal, privacy mode,
virtual displays, and HTTP API sync.

That full present-day C++20 port lives in [`modern/`](modern/) and is tracked milestone-by-milestone
in [MODERN.md](MODERN.md).

## 6. Verification

All builds and tests run exclusively in GitHub Actions CI ([`.github/workflows/ci.yml`](.github/workflows/ci.yml)).
Every run on `stepbystep` builds both tracks and publishes downloadable Linux binaries as CI artifacts.
