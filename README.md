# cppdesk — C++20 translation of RustDesk

[![License: AGPL v3](https://img.shields.io/badge/License-AGPL%20v3-blue.svg)](LICENSE)

Complete C++20 translation of [rustdesk/rustdesk](https://github.com/rustdesk/rustdesk),
licensed under **AGPL-3.0-only** (matching upstream RustDesk; see [`LICENSE`](LICENSE)).

The repository maintains two tracks built and tested continuously in GitHub Actions CI:

1. **Modern track ([`modern/`](modern/), [MODERN.md](MODERN.md))**: Full C++20 translation
   of present-day RustDesk **v1.5.5** (`8cf22665d2fa4023bfb2f04767f30cfae449d244`, with
   `libs/hbb_common@4aa4ed26519b15ede45ca3fa5b955c687b4cd3ae`), targeting complete feature
   parity and comparable codebase size.
2. **Historical step-by-step track (root + `examples/01..22_*`, [PARITY.md](PARITY.md))**:
   Completed commit-by-commit translation of RustDesk **v1.1.2** (`d1013487`, 25,267 authored
   LOC + 7,987 test LOC, 27/27 CTest suites), with frozen standalone snapshots under
   `examples/NN_<short-hash>_<slug>/`.

## Status

| Step | Upstream commit | Date | Description | Snapshot |
|------|-----------------|------|-------------|----------|
| 01 | [`35b260e1`](https://github.com/rustdesk/rustdesk/commit/35b260e13a7b135f0a9844c27a05316eceeadbcd) | 2020-09-28 | Initial commit (README profile template, no code) | `examples/01_35b260e1_initial_commit/` |
| 02 | [`53495a72`](https://github.com/rustdesk/rustdesk/commit/53495a72e4c215277c192aa0e52522c28d3dc439) | 2020-09-28 | Update README.md (real tagline, still no code) | `examples/02_53495a72_update_readme/` |
| 03 | [`002fce13`](https://github.com/rustdesk/rustdesk/commit/002fce136c5e32e7c1c4b1cf21e834f4b220c0fa) | 2021-03-17 | funnding (adds .github/FUNDING.yml, still no code) | `examples/03_002fce13_funnding/` |
| 04 | [`d1013487`](https://github.com/rustdesk/rustdesk/commit/d1013487e2f3862e2f801ef1a704bb61fdff8bbb) | 2021-03-29 | source code, part 1: workspace + hbb_common core | `examples/04_d1013487_source_code_part1/` |
| 05 | [`d1013487`](https://github.com/rustdesk/rustdesk/commit/d1013487e2f3862e2f801ef1a704bb61fdff8bbb) | 2021-03-29 | source code, part 2: config + fs layer | `examples/05_d1013487_source_code_part2/` |
| 06 | [`d1013487`](https://github.com/rustdesk/rustdesk/commit/d1013487e2f3862e2f801ef1a704bb61fdff8bbb) | 2021-03-29 | source code, part 3: transport (tcp/udp) | `examples/06_d1013487_source_code_part3/` |
| 07 | [`d1013487`](https://github.com/rustdesk/rustdesk/commit/d1013487e2f3862e2f801ef1a704bb61fdff8bbb) | 2021-03-29 | source code, part 4: protobuf structs | `examples/07_d1013487_source_code_part4/` |
| 08 | [`d1013487`](https://github.com/rustdesk/rustdesk/commit/d1013487e2f3862e2f801ef1a704bb61fdff8bbb) | 2021-03-29 | source code, part 5: app common + Config methods | `examples/08_d1013487_source_code_part5/` |
| 09 | [`d1013487`](https://github.com/rustdesk/rustdesk/commit/d1013487e2f3862e2f801ef1a704bb61fdff8bbb) | 2021-03-29 | source code, part 6: fs file-transfer jobs | `examples/09_d1013487_source_code_part6/` |
| 10 | [`d1013487`](https://github.com/rustdesk/rustdesk/commit/d1013487e2f3862e2f801ef1a704bb61fdff8bbb) | 2021-03-29 | source code, part 7: rendezvous mediator | `examples/10_d1013487_source_code_part7/` |
| 11 | [`d1013487`](https://github.com/rustdesk/rustdesk/commit/d1013487e2f3862e2f801ef1a704bb61fdff8bbb) | 2021-03-29 | source code, part 8: client login layer | `examples/11_d1013487_source_code_part8/` |
| 12 | [`d1013487`](https://github.com/rustdesk/rustdesk/commit/d1013487e2f3862e2f801ef1a704bb61fdff8bbb) | 2021-03-29 | source code, part 9: client connection + crypto | `examples/12_d1013487_source_code_part9/` |
| 13 | [`d1013487`](https://github.com/rustdesk/rustdesk/commit/d1013487e2f3862e2f801ef1a704bb61fdff8bbb) | 2021-03-29 | source code, part 10: server foundation | `examples/13_d1013487_source_code_part10/` |
| 14 | [`d1013487`](https://github.com/rustdesk/rustdesk/commit/d1013487e2f3862e2f801ef1a704bb61fdff8bbb) | 2021-03-29 | source code, part 11: ipc (ipc.rs + parity-tokio-ipc) | `examples/14_d1013487_source_code_part11/` |
| 15 | [`d1013487`](https://github.com/rustdesk/rustdesk/commit/d1013487e2f3862e2f801ef1a704bb61fdff8bbb) | 2021-03-29 | source code, part 12: server connection + entry points | `examples/15_d1013487_source_code_part12/` |
| 16 | [`d1013487`](https://github.com/rustdesk/rustdesk/commit/d1013487e2f3862e2f801ef1a704bb61fdff8bbb) | 2021-03-29 | source code, part 13: port_forward + cli | `examples/16_d1013487_source_code_part13/` |
| 17 | [`d1013487`](https://github.com/rustdesk/rustdesk/commit/d1013487e2f3862e2f801ef1a704bb61fdff8bbb) | 2021-03-29 | source code, part 14: scrap capture + VP9 video pipeline | `examples/17_d1013487_source_code_part14/` |
| 18 | [`d1013487`](https://github.com/rustdesk/rustdesk/commit/d1013487e2f3862e2f801ef1a704bb61fdff8bbb) | 2021-03-29 | source code, part 15: enigo input + X11/XFixes cursor capture | `examples/18_d1013487_source_code_part15/` |
| 19 | [`d1013487`](https://github.com/rustdesk/rustdesk/commit/d1013487e2f3862e2f801ef1a704bb61fdff8bbb) | 2021-03-29 | source code, part 16: magnum-opus + pulsectl + audio pipeline | `examples/19_d1013487_source_code_part16/` |
| 20 | [`d1013487`](https://github.com/rustdesk/rustdesk/commit/d1013487e2f3862e2f801ef1a704bb61fdff8bbb) | 2021-03-29 | source code, part 17: X11/Win32/macOS clipboard + clipboard_service | `examples/20_d1013487_source_code_part17/` |
| 21 | [`d1013487`](https://github.com/rustdesk/rustdesk/commit/d1013487e2f3862e2f801ef1a704bb61fdff8bbb) | 2021-03-29 | source code, part 18: full platform layer + systray + Windows IPC | `examples/21_d1013487_source_code_part18/` |
| 22 | [`d1013487`](https://github.com/rustdesk/rustdesk/commit/d1013487e2f3862e2f801ef1a704bb61fdff8bbb) | 2021-03-29 | source code, part 19: full UI, native GTK3+Cairo frontend, complete main.cpp | `examples/22_d1013487_source_code_part19/` |

One upstream commit may span several steps when it is too large for a single
accurate port (here `d1013487`: 176 files). All 19 parts are translated; Linux is
the fully implemented and CI-tested target, and platform-specific status is
recorded in [PARITY.md](PARITY.md).

Full per-step log: [examples/INDEX.md](examples/INDEX.md).

Completeness audit (upstream inventory, per-module mapping, known gaps,
and why the modern RustDesk is much larger than `d1013487`): [PARITY.md](PARITY.md).

A second, still-in-progress track targets present-day RustDesk (v1.5.5,
`8cf2266`); its plan and progress table live in [MODERN.md](MODERN.md) and the
code in [modern/](modern/). The CI job `modern` builds it independently.

Each CI run publishes a downloadable Linux binary as the
`cppdesk-linux-x86_64` artifact.

## Building (root or any snapshot)

GitHub Actions is the build environment
([`.github/workflows/ci.yml`](.github/workflows/ci.yml)). Every push to
`stepbystep` or `wip/**`, and every pull request, builds the root tree and
runs ctest, and also builds each protobuf-era snapshot standalone. Agents do
not build on the development machine (see [AGENTS.md](AGENTS.md)).

Dependencies (Ubuntu): `cmake ninja-build g++ pkg-config libprotobuf-dev
protobuf-compiler libsodium-dev libzstd-dev libssl-dev libvpx-dev libyuv-dev
libxcb1-dev libxcb-shm0-dev libxcb-randr0-dev libxdo-dev libx11-dev
libxfixes-dev libopus-dev libpulse-dev libgtk-3-dev`. CI runs:

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 3
ctest --test-dir build --output-on-failure
./build/cppdesk --version
```

Each `examples/NN_*/` snapshot builds standalone the same way:

```bash
cmake -B build-22 -S examples/22_d1013487_source_code_part19 -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-22 --parallel 3
```

## Layout

```
AGENTS.md                   — agent instructions (CI-only builds; RAM-based -j rule)
CMakeLists.txt              — live build (current step state)
cmake/version.hpp.in        — version template (build.rs gen_version() parity)
LICENSE                     — upstream license, verbatim
libs/hbb_common/
  include/hbb_common/       — ported module headers (addr_mangle, bytes_codec, compress, util,
                              toml, json, config, tcp, udp, fs, crypto)
  src/                      — ported module sources
  protos/                   — upstream .proto files (+ C++ scoping fixes, see step 07)
  protos/gen/               — checked-in protoc output (fallback when protoc is missing;
                              CI generates at build time)
libs/parity-tokio-ipc/      — vendored IPC transport (lib.rs + unix.rs; step 14, MIT/Apache-2.0)
src/main.cpp                — full application entry point (--server/--service/--cm/--connect/-p/GUI, step 22)
src/ui/                     — UI controllers (ui.cpp, cm.cpp, remote.cpp, macos.cpp) + native GTK3+Cairo frontend (gtk_ui.cpp)
src/common.cpp              — app entry-layer impl (NAT/rendezvous/update tasks, step 08)
src/ipc.cpp                 — src/ipc.rs impl (IPC daemon, framing, client helpers, step 14)
src/platform/windows.cc     — upstream Win32 helpers, verbatim (WIN32-only build)
src/tray-icon.ico           — upstream icon, verbatim
include/rustdesk/
  common.hpp                — app entry-layer header (src/common.rs parity, step 08)
  ipc.hpp                   — src/ipc.rs: Data/FS, framed IPC connection, daemon + client
                              helpers (step 14)
tests/                      — CTest parity for upstream #[cfg(test)] modules, plus
                              coverage for modules upstream leaves untested
examples/
  INDEX.md                  — step index (upstream hash, date, subject)
  01_35b260e1_initial_commit/
    CMakeLists.txt          — frozen standalone build for step 01
    README.md               — what upstream changed vs previous step + C++ mapping
    src/main.cpp            — frozen code for step 01
  02_53495a72_update_readme/
    ...                     — same frozen shape for step 02
  03_002fce13_funnding/
    ... + .github/FUNDING.yml — same frozen shape for step 03
  04_d1013487_source_code_part1/
    ... + libs/ tests/ cmake/ LICENSE — full frozen workspace for step 04
  05_d1013487_source_code_part2/
    ... + libs/ tests/ cmake/ LICENSE — full frozen workspace for step 05
  06_d1013487_source_code_part3/
    ... + libs/ tests/ cmake/ LICENSE — full frozen workspace for step 06
  07_d1013487_source_code_part4/
    ... + libs/ tests/ cmake/ LICENSE — full frozen workspace for step 07
  08_d1013487_source_code_part5/
    ... + libs/ src/ include/ tests/ cmake/ LICENSE — full frozen workspace for step 08
  09_d1013487_source_code_part6/
    ... + libs/ src/ include/ tests/ cmake/ LICENSE — full frozen workspace for step 09
  10_d1013487_source_code_part7/
    ... + libs/ src/ include/ tests/ cmake/ LICENSE — full frozen workspace for step 10
  11_d1013487_source_code_part8/
    ... + libs/ src/ include/ tests/ cmake/ LICENSE — full frozen workspace for step 11
  12_d1013487_source_code_part9/
    ... + libs/ src/ include/ tests/ cmake/ LICENSE — full frozen workspace for step 12
  13_d1013487_source_code_part10/
    ... + libs/ src/ include/ tests/ cmake/ LICENSE — full frozen workspace for step 13
  14_d1013487_source_code_part11/
    ... + libs/ src/ include/ tests/ cmake/ LICENSE — full frozen workspace for step 14
  15_d1013487_source_code_part12/
    ... + libs/ src/ include/ tests/ cmake/ LICENSE — full frozen workspace for step 15
  16_d1013487_source_code_part13/
    ... + libs/ src/ include/ tests/ cmake/ LICENSE — full frozen workspace for step 16
  17_d1013487_source_code_part14/
    ... + libs/ src/ include/ tests/ cmake/ LICENSE — full frozen workspace for step 17
  18_d1013487_source_code_part15/
    ... + libs/ src/ include/ tests/ cmake/ LICENSE — full frozen workspace for step 18
  19_d1013487_source_code_part16/
    ... + libs/ src/ include/ tests/ cmake/ LICENSE — full frozen workspace for step 19
  20_d1013487_source_code_part17/
    ... + libs/ src/ include/ tests/ cmake/ LICENSE — full frozen workspace for step 20
  21_d1013487_source_code_part18/
    ... + libs/ src/ include/ tests/ cmake/ LICENSE — full frozen workspace for step 21
  22_d1013487_source_code_part19/
    ... + libs/ src/ include/ tests/ cmake/ LICENSE — full frozen workspace for step 22 (complete d1013487 translation)
```

Rule: the repo root always reflects the latest translated step; `examples/`
copies are frozen and never modified after their step lands.
