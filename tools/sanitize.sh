#!/bin/bash
# Builds the unit tests with GCC under a sanitizer and runs them (Linux).
#
#   bash tools/sanitize.sh asan              AddressSanitizer + UBSan
#   bash tools/sanitize.sh tsan              ThreadSanitizer
#   bash tools/sanitize.sh tsan -tc=*log*    with doctest arguments
#   EXTRA="a.cpp b.cpp" bash tools/sanitize.sh asan   more sources (stress tests)
#
# GCC, not Zig: Zig ships no AddressSanitizer runtime. Objects go to
# ~/whisker-san/<mode>; only changed sources are compiled again.
set -u
mode="${1:?asan or tsan}"; shift
root="$(cd "$(dirname "$0")/.." && pwd)"
dir="$HOME/whisker-san/$mode"
mkdir -p "$dir"

case "$mode" in
    asan) san="-fsanitize=address,undefined -fno-sanitize-recover=undefined" ;;
    tsan) san="-fsanitize=thread" ;;
    *) echo "asan or tsan"; exit 2 ;;
esac

version="$(grep -m1 '\.version' "$root/build.zig.zon" | cut -d'"' -f2)"
# _GLIBCXX_ASSERTIONS: bounds checks in the standard containers.
flags="-std=c++23 -fno-exceptions -fno-rtti -O1 -g -fno-omit-frame-pointer $san -D_GLIBCXX_ASSERTIONS -DWHISKER_TESTS -DWHISKER_VERSION=\"$version\" -I$root/src --embed-dir=$root $(pkg-config --cflags gtk+-3.0 fontconfig)"
libs="$(pkg-config --libs gtk+-3.0 fontconfig) -ldl -lpthread"

compile() { # $1 = source, relative to the root
    obj="$dir/$(echo "$1" | tr '/.' '__').o"
    [ "$obj" -nt "$root/$1" ] && [ -z "${ALL:-}" ] && return
    g++ $flags -w -c -o "$obj" "$root/$1" || echo "$1" >> "$dir/failed"
}
export -f compile; export dir root flags ALL

rm -f "$dir/failed"
cd "$root"
ls src/*.cpp src/app/*.cpp src/devices/*.cpp src/drivers/*.cpp src/protocol/*.cpp src/update/*.cpp src/view/*.cpp \
    src/platform/linux/*.cpp tests/*.cpp ${EXTRA:-} | grep -v '^src/main.cpp$' > "$dir/sources"
# A sanitized unit needs about 1 GB to compile: few at a time.
xargs -P "${JOBS:-4}" -I{} bash -c 'compile {}' < "$dir/sources"
[ ! -f "$dir/failed" ] || { echo "BUILD FAILED: $(tr '\n' ' ' < "$dir/failed")"; exit 1; }

objs="$(sed 's|[/.]|_|g; s|^|'"$dir"'/|; s|$|.o|' "$dir/sources")"
g++ $san -o "$dir/tests" $objs $libs || { echo "LINK FAILED"; exit 1; }
"$dir/tests" "$@"
