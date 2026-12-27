# Modern RustDesk translation plan (`modern/`)

Target frozen at `rustdesk/rustdesk@8cf22665d2fa4023bfb2f04767f30cfae449d244`
(2026-12-27, v1.5.5), including the `libs/hbb_common` submodule at
`4aa4ed26519b15ede45ca3fa5b955c687b4cd3ae`.

This file tracks the long-running goal: **translate present-day RustDesk to
C++20, fully functional, with LOC close to the original**. It is separate from
the completed `d1013487` (v1.1.2) port documented in [PARITY.md](PARITY.md).

## Upstream size (the target)

| Part | LOC |
|---|---:|
| `src/` Rust | 202 029 |
| `flutter/` Dart | 92 002 |
| `libs/hbb_common` Rust | 14 193 |
| other `libs/` (Rust + native) | ~25 000 |
| Kotlin/Swift/Python/C-C++ glue | ~17 000 |
| **Total source** | **~350 000** |

`src/lang/*.rs` alone is 45 762 lines (translations). The C++ port has to reach
the same order of magnitude; progress is measured against the table below.

## Milestones

| # | Scope | Upstream refs | Status |
|---|---|---|---|
| M01 | Modern protos + `hbb_common` foundation (`lib`, `bytes_codec`, `compress`, `mem`, `sh`, `log_throttle`, `rx_probe`) + `base` keys/KeyboardMode | `libs/base/protos/*`, `libs/hbb_common/src/*`, `libs/base/src/config/keys.rs`, `keyboard.rs` | **done** (18/18 CI jobs green, run #76) |
| M02 | `hbb_common` config, password security, fingerprint, verifier | `config.rs` 3 884, `password_security.rs` 651, `fingerprint.rs` 381, `verifier.rs` 257 | **in progress** |
| M03 | `hbb_common` transport: tcp/udp/stream/socket_client/proxy/tls/websocket | 3 600+ | pending |
| M04 | `hbb_common` webrtc + `libs/base` (fs, config/keys, platform probes) | 2 844 + 5 800 | pending |
| M05 | `src` foundation: main/core_main/common/config/ipc/rendezvous | ~15 000 | pending |
| M06 | client (io_loop, login, audio playback, screenshots) | 4 771 | pending |
| M07 | server (connection, services, video/audio/input/display, Wayland, uinput) | 29 468 | pending |
| M08 | platform (Linux/Windows/macOS, privacy mode, virtual display) | 13 272 + 2 420 | pending |
| M09 | UI feature parity (Flutter → GTK3/Cairo desktop frontend) | 92 002 (Dart) | pending |
| M10 | extras: trusted devices, whiteboard, hbbs_http, updater, lang tables | ~11 000 + 45 762 | pending |
| M11 | parity pass: LOC accounting, tests, cross-platform CI | — | pending |

## M01 contents

- `modern/protos/message.proto` (1 045 lines) and `rendezvous.proto` (310),
  copied verbatim from the frozen upstream and compiled by protoc in CI.
- `modern/libs/hbb_common/src/`: `lib.cpp` (AddrMangle incl. IPv6, version
  helpers, regex predicates, timestamps, machine id), `bytes_codec.cpp`
  (modern frame limits), `compress.cpp` (256 MiB decompression cap),
  `mem.cpp` (aligned buffers), `sh.cpp`, `log_throttle.cpp`, `rx_probe.cpp`.
- `modern/tests/test_hbb_common.cpp`: upstream `#[cfg(test)]` cases ported
  one-for-one, plus the compress limit tests.
- `modern/include/base/config/keys.hpp` (generated from `keys.rs` +
  `hbb_common` keys module, 166 + 34 constants, 4 option-key arrays) and
  `modern/include/base/keyboard.hpp` + `libs/base/src/keyboard.cpp`
  (`KeyboardMode` Display/FromStr/iter parity), tested in
  `modern/tests/test_base.cpp`.
- CI job `modern` builds and runs it alongside the 2021 job.

## Rules

- CI is the only build environment. No local compilation.
- Every milestone lands through a `wip/*` branch with a green 17+ job run.
- Line counts are measured with `find … | xargs wc -l`, excluding generated
  protobuf (`protos_gen`/`protos/gen`).
- Behavioural divergences are documented in the header of the affected file
  and in this table; no silent stubs.
