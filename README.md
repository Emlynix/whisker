# Whisker (C++)

The C++23 port of [Whisker](https://github.com/Emlynix/whisker), a
lightweight control app for gaming mice. Same look and behaviour as the
Rust version; `PORTING.md` holds the rules the port follows.

## Build

| Platform | Command | Result |
|---|---|---|
| Windows, MSVC (reference) | `pwsh tools/build.ps1` | `build/msvc-release/whisker.exe` |
| Windows, MinGW | `pwsh tools/build.ps1 -MinGW` | `build/mingw-release/whisker.exe` |
| Linux, GCC + GTK 3 | `cmake -B build/linux -DCMAKE_BUILD_TYPE=Release && cmake --build build/linux` | `build/linux/whisker` |

Each build also makes `whisker_tests`, the unit tests carried over from
Rust (`ctest --test-dir <build dir>` or run the binary). Add
`-Config Debug` / `-DCMAKE_BUILD_TYPE=Debug` for a debug build.

## Tools

- `tools/check.ps1`, `tools/check.sh`: compile chosen files and run their tests.
- `tools/shots.ps1`, `tools/shots.sh`: screenshots of a debug build in demo mode.
- `tools/diff.ps1`: pixel comparison of two screenshot sets.

Licensed under GPL-3.0-or-later. © 2026 Emlynix s.r.o.
