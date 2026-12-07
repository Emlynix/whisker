# Windows exe with Zig, from any host:
#   cmake --preset zig-windows
set(CMAKE_SYSTEM_NAME Windows)
set(ZIG_TARGET x86_64-windows-gnu)
include("${CMAKE_CURRENT_LIST_DIR}/zig.cmake")
