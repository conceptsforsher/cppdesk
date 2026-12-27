# cppdesk-modern — C++20 port of present-day RustDesk

This directory is a **new translation track**: it targets the current
`rustdesk/rustdesk` `master` (frozen at commit `8cf22665d2fa4023bfb2f04767f30cfae449d244`,
2026-12-27), not the historical `d1013487` (v1.1.2) commit that the rest of the
repository translates step by step.

## Why a separate tree

The 2021 port under `src/`, `libs/` and `include/` is a complete, CI-verified
translation of `d1013487` (25 267 authored LOC + 7 987 test LOC). Present-day
RustDesk is a different codebase:

| Part | Upstream LOC (2026-12-27) |
|---|---:|
| Rust in `src/` | 202 029 |
| Dart in `flutter/` | 92 002 |
| `libs/hbb_common` (submodule `4aa4ed2`) | 14 193 |
| Other `libs/` (Rust + native) | ~25 000 |
| Kotlin/Swift/Python/C-C++ glue | ~17 000 |
| **Total source** | **~337 000** |

Rebuilding the modern app on top of the frozen 2021 tree would mix two
incompatible protocols and architectures; keeping it separate lets both build
in CI at the same time.

## Status

`M01` (done): modern protobuf schemas (1 355 lines), the first foundation slice
of `libs/hbb_common` (`lib`, `bytes_codec`, `compress`, `mem`, `sh`,
`log_throttle`, `rx_probe`), generated `base` option keys and `KeyboardMode`,
with upstream-derived tests.

The progress table and the module-by-module plan live in `MODERN.md` at the
repository root. Nothing here claims feature parity yet.

## Build

```bash
cmake -B build-modern -S modern -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-modern --parallel 3
ctest --test-dir build-modern --output-on-failure
```

Dependencies: `cmake ninja-build g++ libprotobuf-dev protobuf-compiler libzstd-dev`.
