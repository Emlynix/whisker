# Zig as the C++ compiler: one download that builds for Windows and for
# an older glibc from any host. Included by zig-windows.cmake and
# zig-linux.cmake, which name the target in ZIG_TARGET.
#
#   zig c++ --target=<ZIG_TARGET>     compile and link
#   zig ar / zig ranlib               whisker_core
#   zig rc                            the exe's icon and version
#
# Zig keeps every object it compiles; that cache goes into the build
# folder and is removed after a build that succeeded (zig-cache.cmake).
find_program(ZIG zig HINTS "${CMAKE_CURRENT_LIST_DIR}/../.zig" REQUIRED)

# Another Zig is another Clang and another libc++: not what was tested.
execute_process(COMMAND "${ZIG}" version OUTPUT_VARIABLE zig_version OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT zig_version MATCHES "^0\\.17\\.")
    message(FATAL_ERROR "${ZIG} is Zig ${zig_version}; the build needs 0.17 (tools/zig.sh fetches it)")
endif()

set(CMAKE_SYSTEM_PROCESSOR x86_64)
set(CMAKE_CXX_COMPILER "${ZIG}" c++)
set(CMAKE_CXX_COMPILER_TARGET "${ZIG_TARGET}")
# Zig adds UBSan to unoptimized builds; its runtime would be the
# largest thing in the exe.
set(CMAKE_CXX_FLAGS_INIT "-fno-sanitize=undefined")

if(NOT DEFINED ZIG_CACHE)
    set(ZIG_CACHE "${CMAKE_BINARY_DIR}/zig-cache")
endif()
# The checks CMake compiles while configuring read this file again from
# their own folders; they share the one cache.
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES ZIG_CACHE)
set(ENV{ZIG_GLOBAL_CACHE_DIR} "${ZIG_CACHE}")
set(ENV{ZIG_LOCAL_CACHE_DIR} "${ZIG_CACHE}")

# The same two variables for the commands the build itself runs.
set(zig_env "${CMAKE_COMMAND}" -E env "ZIG_GLOBAL_CACHE_DIR=${ZIG_CACHE}" "ZIG_LOCAL_CACHE_DIR=${ZIG_CACHE}")
set(CMAKE_CXX_COMPILER_LAUNCHER ${zig_env})
set(CMAKE_CXX_LINKER_LAUNCHER ${zig_env})

list(JOIN zig_env "\" \"" zig_run)
set(zig_run "\"${zig_run}\" \"${ZIG}\"")
set(CMAKE_CXX_ARCHIVE_CREATE "${zig_run} ar qc <TARGET> <LINK_FLAGS> <OBJECTS>")
set(CMAKE_CXX_ARCHIVE_FINISH "${zig_run} ranlib <TARGET>")

set(CMAKE_RC_COMPILER "${ZIG}")
set(CMAKE_RC_OUTPUT_EXTENSION .res)
set(CMAKE_RC_COMPILE_OBJECT "${zig_run} rc <DEFINES> <INCLUDES> <FLAGS> /fo <OBJECT> <SOURCE>")

option(ZIG_KEEP_CACHE "Keep Zig's cache between builds: faster rebuilds, more disk" OFF)
set(CMAKE_PROJECT_INCLUDE "${CMAKE_CURRENT_LIST_DIR}/zig-cache.cmake")
