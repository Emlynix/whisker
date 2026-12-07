# Linux binary with Zig that runs on glibc 2.35 and newer, whatever the
# building system has:
#   cmake --preset zig-linux
set(CMAKE_SYSTEM_NAME Linux)
set(ZIG_TARGET x86_64-linux-gnu.2.35)
include("${CMAKE_CURRENT_LIST_DIR}/zig.cmake")

# With a glibc version in the target Zig no longer looks into the
# system's own folders, where GTK is.
set(CMAKE_LIBRARY_ARCHITECTURE x86_64-linux-gnu)

# The system's header folders hold its glibc headers too. pkg-config may
# name them among GTK's (Ubuntu 22.04: -I/usr/include/x86_64-linux-gnu),
# and then they replace half of Zig's:
#
#   Zig's <stdio.h> ──► <bits/types/...>  found in /usr/include first
#                                         = another glibc version
#
# So CMake drops them wherever they turn up, as it does for a
# compiler's own folders, and they are searched once, after Zig's.
set(zig_system_includes /usr/include /usr/include/x86_64-linux-gnu)
list(APPEND CMAKE_CXX_IMPLICIT_INCLUDE_DIRECTORIES ${zig_system_includes})
foreach(dir IN LISTS zig_system_includes)
    string(APPEND CMAKE_CXX_FLAGS_INIT " -idirafter ${dir}")
endforeach()
