#!/bin/bash
# Compiles the given sources with GCC on Linux and runs their tests.
#
#   bash tools/check.sh src/keys.cpp src/theme.cpp        build + run tests
#   SYNTAX=1 bash tools/check.sh src/a.hpp src/b.cpp      compile only
#   NAME=mine bash tools/check.sh src/keys.cpp -- theme   own build dir, test filter
#
# Objects go to ~/whisker_c-build/<NAME> (the Windows drive is slow from WSL).
set -u
root="$(cd "$(dirname "$0")/.." && pwd)"
dir="$HOME/whisker_c-build/${NAME:-default}"
rm -rf "$dir"; mkdir -p "$dir"

files=(); args=()
while [ $# -gt 0 ]; do
    if [ "$1" = "--" ]; then shift; args=("$@"); break; fi
    files+=("$1"); shift
done
[ ${#files[@]} -gt 0 ] || { echo "no files given"; exit 2; }
[ -n "${SYNTAX:-}" ] || files+=("tests/test_main.cpp")

flags="-std=c++23 -fno-exceptions -fno-rtti -Wall -Wextra -O0 -DWHISKER_TESTS -DWHISKER_VERSION=\"0.9.0\" -I$root/src -I$root/build/gen $(pkg-config --cflags gtk+-3.0)"
compile() { # $1 = source; headers compile as their own unit
    obj="$dir/$(echo "$1" | tr '/.' '__').o"
    mode="-c -o $obj"; [ -n "${SYNTAX:-}" ] && mode="-fsyntax-only"
    g++ $flags -x c++ $mode "$root/$1" || echo "$1" >> "$dir/failed"
}
export -f compile; export dir root flags SYNTAX
printf '%s\n' "${files[@]}" | xargs -P "$(nproc)" -I{} bash -c 'compile {}'
[ ! -f "$dir/failed" ] || { echo "BUILD FAILED: $(tr '\n' ' ' < "$dir/failed")"; exit 1; }
[ -z "${SYNTAX:-}" ] || { echo "syntax ok"; exit 0; }

g++ -o "$dir/tests" "$dir"/*.o $(pkg-config --libs gtk+-3.0) -ldl -lpthread || { echo "LINK FAILED"; exit 1; }
"$dir/tests" "${args[@]}"
