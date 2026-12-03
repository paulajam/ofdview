# ofdview

An embeddable OFD document viewer control for Windows (C++20): a platform-independent
parsing/layout static library, a Direct2D/DirectWrite renderer and a Win32 child-window
control, plus a plain C API and a demo host.

This repository currently contains the build skeleton and test harness only; the
document pipeline is added task by task.

## Requirements

- Windows 10 1809 or newer, x64
- Visual Studio 2026 (MSVC toolset v145) with the Windows SDK
- CMake 3.28 or newer (`cmake` must be on `PATH`)

## Dependencies

Vendored as git submodules, pinned to a release tag:

| Path | Version | CMake target |
| --- | --- | --- |
| `third_party/zlib` | 1.3.1 | `ofd_zlib` (STATIC) |
| `third_party/pugixml` | 1.14 | `ofd_pugixml` (STATIC) |

Both are compiled as our own static targets instead of through `add_subdirectory`, so
their CMake options, install rules and shared-library targets never leak into this build
and the CRT choice stays ours. Their warnings are off (`/W0`) and their include
directories are `SYSTEM` (`/external:I`), so `/W4 /WX` applies to this project's code only.
No package manager and no network access are needed to build.

A fresh checkout needs `git submodule update --init --recursive` once.

## Build and test

```bash
cmake --preset vs2026-x64
cmake --build build --config Debug --parallel
ctest --test-dir build -C Debug --output-on-failure
```

The preset configures a multi-config Visual Studio build in `./build`; artifacts land in
`build/Debug` (or `build/Release`).

Run the test executable directly to see individual cases, and use `--filter <substring>`
to run only the cases whose name contains the substring:

```bash
./build/Debug/ofdview_tests.exe
./build/Debug/ofdview_tests.exe --filter deps_
```

The last line of the output is always `N tests, M failures`; the process exit code is
non-zero if any check failed (2 if the command line itself was invalid).

## Layout

```
src/ofd/        platform-independent OFD model, ZIP/DEFLATE, XML, layout
tests/          test harness and test cases
third_party/    vendored dependencies (submodules)
```

Test cases are plain functions registered by name:

```cpp
#include "test_framework.hpp"

TEST(my_case) {
  CHECK(condition);
  REQUIRE(must_hold_or_skip_the_rest);
  CHECK_EQ(actual, expected);
}
```

## Conventions

- C++20, MSVC `/std:c++20 /permissive- /W4 /WX`.
- Internal text encoding is UTF-8; Win32 boundaries are UTF-16.
- Nothing under `src/ofd` may include Windows headers.
