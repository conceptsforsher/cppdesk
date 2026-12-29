# cppdesk-modern — C++20 Port of Present-Day RustDesk (v1.5.5)

**License**: `AGPL-3.0-only` (see [`../LICENSE`](../LICENSE)).

This directory contains the C++20 translation of present-day
[rustdesk/rustdesk](https://github.com/rustdesk/rustdesk) pinned at commit
`8cf22665d2fa4023bfb2f04767f30cfae449d244` (v1.5.5, 2026-12-27) with submodule
`libs/hbb_common` at `4aa4ed26519b15ede45ca3fa5b955c687b4cd3ae`.

## Target Architecture & Upstream Scope

| Upstream Component | Upstream LOC | C++20 Target |
|---|---:|---|
| `libs/hbb_common` | 14,503 | `modern/libs/hbb_common/` |
| `libs/base` | 6,851 | `modern/libs/base/` |
| `libs/scrap` | 17,764 | `modern/libs/scrap/` |
| `libs/clipboard` | 11,459 | `modern/libs/clipboard/` |
| `libs/enigo` + `libxdo-sys-stub` | 3,947 | `modern/libs/enigo/` |
| `libs/virtual_display` | 2,157 | `modern/libs/virtual_display/` |
| `libs/portable` | 1,011 | `modern/libs/portable/` |
| `libs/remote_printer` | 749 | `modern/libs/remote_printer/` |
| `src/lang/` (55 locales + runtime) | 46,266 | `modern/src/lang/` |
| `src/` (core, client, server, IPC, platform, privacy, trusted devices, whiteboard, HTTP, updater, UI interfaces) | ~122,000 | `modern/src/` |
| `flutter/lib/` (Desktop UI) | 92,002 | `modern/ui/` (Native GTK3 + Cairo) |

Progress and per-milestone parity details live in [`../MODERN.md`](../MODERN.md).

## Build & Test (CI-verified)

```bash
cmake -B build-modern -S modern -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-modern --parallel 4
xvfb-run -a ctest --test-dir build-modern --output-on-failure --parallel 4
```

All builds and tests execute in GitHub Actions (`.github/workflows/ci.yml`, `modern` job).
