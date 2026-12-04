#!/bin/bash
# Compiles the given sources with Zig's C++ compiler and runs their tests,
# while the whole app does not build yet. Git Bash on Windows, bash on Linux.
#
#   bash tools/check.sh src/keys.cpp src/theme.cpp        build + run tests
#   SYNTAX=1 bash tools/check.sh src/a.hpp src/b.cpp      compile only
#   NAME=mine bash tools/check.sh src/keys.cpp -- -tc=*theme*   own build dir, test filter
#
# Pass every `.cpp` the test binary needs to link. Objects go to
# ~/whisker-check/<NAME>, so parallel runs need different names.
set -u
root="$(cd "$(dirname "$0")/.." && pwd)"
dir="$HOME/whisker-check/${NAME:-default}"
zig="$(command -v zig || echo "$HOME/zig/zig")"
rm -rf "$dir"; mkdir -p "$dir"

files=(); args=()
while [ $# -gt 0 ]; do
    if [ "$1" = "--" ]; then shift; args=("$@"); break; fi
    files+=("$1"); shift
done
[ ${#files[@]} -gt 0 ] || { echo "no files given"; exit 2; }
[ -n "${SYNTAX:-}" ] || files+=("tests/test_main.cpp")

version="$(grep -m1 '\.version' "$root/build.zig.zon" | cut -d'"' -f2)"
flags="-std=c++23 -fno-exceptions -fno-rtti -Wall -Wextra -Wno-c23-extensions -O0 -DWHISKER_TESTS -DWHISKER_VERSION=\"$version\" -I$root/src --embed-dir=$root"
case "$(uname -s)" in
    Linux)
        flags="$flags $(pkg-config --cflags gtk+-3.0 fontconfig)"
        libs="$(pkg-config --libs gtk+-3.0 fontconfig)"
        exe="$dir/tests" ;;
    *)
        flags="$flags -DNOMINMAX -DWIN32_LEAN_AND_MEAN -DUNICODE -D_UNICODE"
        libs="$(sed -n '/^const WINDOWS_LIBS/,/^};/p' "$root/build.zig" | grep -o '"[a-z0-9]*"' | tr -d '"' | sed 's/^/-l/' | tr '\n' ' ')"
        exe="$dir/tests.exe" ;;
esac

compile() { # $1 = source; a header becomes a unit through a wrapper
    stem="$dir/$(echo "$1" | tr '/.' '__')"
    echo "#include \"$1\"" > "$stem.cpp"
    "$zig" c++ $flags -I"$root" -c -o "$stem.o" "$stem.cpp" || echo "$1" >> "$dir/failed"
}
export -f compile; export dir root flags zig SYNTAX
printf '%s\n' "${files[@]}" | xargs -P "$(nproc)" -I{} bash -c 'compile {}'
[ ! -f "$dir/failed" ] || { echo "BUILD FAILED: $(tr '\n' ' ' < "$dir/failed")"; exit 1; }
[ -z "${SYNTAX:-}" ] || { echo "syntax ok"; exit 0; }

"$zig" c++ -o "$exe" "$dir"/*.o $libs || { echo "LINK FAILED"; exit 1; }
"$exe" "${args[@]}"
