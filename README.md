# Whisker (C++)

The C++23 port of [Whisker](https://github.com/Emlynix/whisker), a
lightweight control app for gaming mice. Same look and behaviour as the
Rust version; `PORTING.md` holds the rules the port follows.

## Build

Needs [Zig](https://ziglang.org) 0.17; on Linux also the GTK 3 headers
(`libgtk-3-dev`).

| What | Command | Result |
|---|---|---|
| This system, debug | `zig build` | `zig-out/bin/whisker` |
| Release | `zig build -Doptimize=ReleaseSmall` | the same, small |
| Windows exe from Linux | `zig build -Dtarget=x86_64-windows-gnu` | `zig-out/bin/whisker.exe` |
| Linux for glibc 2.35+ | `zig build -Dtarget=x86_64-linux-gnu.2.35` | `zig-out/bin/whisker` |
| Unit tests | `zig build test` | |

The version is in `build.zig.zon`.

## Tools

- `tools/check.sh`: compile chosen files and run their tests.
- `tools/shots.ps1`, `tools/shots.sh`: screenshots of a debug build in demo mode.
- `tools/diff.ps1`, `tools/pngdiff.py`: pixel comparison of two screenshot sets.
- `tools/broadway_click.py`: clicks into a window on a GTK Broadway display (`shots.sh`).

Licensed under GPL-3.0-or-later. © 2026 Emlynix s.r.o.
