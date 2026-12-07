# Whisker: one small native executable per platform, no dependencies
# beyond the OS (Windows) or GTK 3 (Linux).
#
#   cmake --preset debug && cmake --build --preset debug     your compiler
#   cmake --build --preset debug --target check              unit tests
#   cmake --preset asan && cmake --build --preset asan --target check
#                                                  tests under ASan + UBSan
#   cmake --preset zig-windows && cmake --build --preset zig-windows
#                                                  release exe into release/
#
#   src/*.cpp ──► whisker_core (static lib) ──► whisker        (src/main.cpp)
#                      │                   └──► another edition, which
#                      │                        adds this folder to its build
#   same sources + WHISKER_TESTS ─────────────► whisker_tests  (target check)
#
# Needs a compiler with C++23 and `#embed`: GCC 15, Clang 19 or newer.
cmake_minimum_required(VERSION 3.22)

# The app's version: the one place it is written.
project(whisker VERSION 0.9.3 LANGUAGES CXX)

# No build type is neither optimized nor debuggable: say which.
if(PROJECT_IS_TOP_LEVEL AND NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug)
endif()

# Every `.cpp` directly inside the given folders, so a new file needs no
# change here; one added to a folder configures the build again.
function(whisker_sources out)
    set(found "")
    foreach(dir IN LISTS ARGN)
        file(GLOB files CONFIGURE_DEPENDS "${dir}/*.cpp")
        list(APPEND found ${files})
    endforeach()
    set(${out} "${found}" PARENT_SCOPE)
endfunction()

set(WHISKER_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
set(WHISKER_MAIN "${WHISKER_ROOT}/src/main.cpp")
set(WHISKER_TEST_MAIN "${WHISKER_ROOT}/tests/test_main.cpp")

set(core_dirs src src/app src/devices src/drivers src/protocol src/update src/view)
if(WIN32)
    list(APPEND core_dirs src/platform/windows)
else()
    list(APPEND core_dirs src/platform/linux)
endif()
list(TRANSFORM core_dirs PREPEND "${WHISKER_ROOT}/")
whisker_sources(core_sources ${core_dirs})
list(REMOVE_ITEM core_sources "${WHISKER_MAIN}")

# What every part is compiled and linked with; an edition inherits it
# through whisker_core.
add_library(whisker_build INTERFACE)
target_compile_features(whisker_build INTERFACE cxx_std_23)
target_include_directories(whisker_build INTERFACE "${WHISKER_ROOT}/src")
# No exceptions, no RTTI (PORTING.md). `#embed` is the stand-in for
# Rust's include_str!, resolved from the source root.
target_compile_options(whisker_build INTERFACE
    -fno-exceptions -fno-rtti -Wall -Wextra -Wno-c23-extensions
    -ffunction-sections -fdata-sections "--embed-dir=${WHISKER_ROOT}")
target_compile_definitions(whisker_build INTERFACE
    WHISKER_VERSION="${PROJECT_VERSION}"
    # `#ifndef NDEBUG` is Rust's cfg(debug_assertions): the demo and test
    # switches exist in debug builds only.
    $<$<NOT:$<CONFIG:Debug>>:NDEBUG>)
target_link_options(whisker_build INTERFACE
    -Wl,--gc-sections $<$<NOT:$<CONFIG:Debug>>:-s>)

# The tests under a sanitizer (presets asan and tsan). With GCC or
# Clang, not Zig: Zig ships no AddressSanitizer runtime.
set(WHISKER_SANITIZE "" CACHE STRING "address or thread: build under that sanitizer")
set(sanitizer "")
if(WHISKER_SANITIZE STREQUAL "address")
    set(sanitizer -fsanitize=address,undefined -fno-sanitize-recover=undefined)
elseif(WHISKER_SANITIZE STREQUAL "thread")
    set(sanitizer -fsanitize=thread)
elseif(WHISKER_SANITIZE)
    message(FATAL_ERROR "WHISKER_SANITIZE is '${WHISKER_SANITIZE}': address or thread")
endif()
if(sanitizer)
    target_compile_options(whisker_build INTERFACE ${sanitizer} -O1 -fno-omit-frame-pointer)
    # Bounds checks in the standard containers.
    target_compile_definitions(whisker_build INTERFACE _GLIBCXX_ASSERTIONS)
    target_link_options(whisker_build INTERFACE ${sanitizer})
    # What the sanitizers report from system libraries (tools/*.supp).
    set(WHISKER_TEST_ENV "${CMAKE_COMMAND}" -E env
        "LSAN_OPTIONS=suppressions=${WHISKER_ROOT}/tools/lsan.supp"
        "TSAN_OPTIONS=suppressions=${WHISKER_ROOT}/tools/tsan.supp"
        CACHE INTERNAL "Prefix of a test run under a sanitizer")
else()
    set(WHISKER_TEST_ENV "" CACHE INTERNAL "Prefix of a test run under a sanitizer")
endif()

if(WIN32)
    target_compile_definitions(whisker_build INTERFACE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
    target_link_libraries(whisker_build INTERFACE
        user32 gdi32 shell32 ole32 oleaut32 uuid advapi32 d2d1 dwrite dwmapi
        winhttp bcrypt hid setupapi cfgmgr32 bthprops shlwapi version comctl32 comdlg32
        dbghelp imm32)
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(WHISKER_GTK REQUIRED IMPORTED_TARGET gtk+-3.0 fontconfig)
    target_link_libraries(whisker_build INTERFACE PkgConfig::WHISKER_GTK)
endif()

# The library an edition links: everything but `main`.
add_library(whisker_core STATIC ${core_sources})
target_link_libraries(whisker_core PUBLIC whisker_build)

# The rest is this app's own: an edition builds its exe and tests itself.
if(NOT PROJECT_IS_TOP_LEVEL)
    return()
endif()

add_executable(whisker "${WHISKER_MAIN}")
target_link_libraries(whisker PRIVATE whisker_core)

if(WIN32)
    # Icon and version resource; no console window.
    enable_language(RC)
    string(REPLACE "." "," version_commas "${PROJECT_VERSION}.0")
    file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/rc/version.h" CONTENT
        "#define VERSION_COMMAS ${version_commas}\n#define VERSION_TEXT \"${PROJECT_VERSION}\"\n")
    target_sources(whisker PRIVATE src/platform/windows/whisker.rc)
    target_include_directories(whisker PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/rc" "${WHISKER_ROOT}/assets")
    # Said to the linker itself: `zig c++` takes -mwindows, CMake's way
    # of asking, and still links a console program.
    target_link_options(whisker PRIVATE -Wl,--subsystem,windows)
endif()

# The unit tests: the same sources with their TEST blocks compiled in.
whisker_sources(test_sources "${WHISKER_ROOT}/tests")
add_executable(whisker_tests ${core_sources} ${test_sources})
target_link_libraries(whisker_tests PRIVATE whisker_build)
target_compile_definitions(whisker_tests PRIVATE WHISKER_TESTS=1)

# The tests read files by paths from the source root. The file, not the
# target's name: a build for another system leaves the name as it is.
enable_testing()
add_test(NAME whisker_tests COMMAND ${WHISKER_TEST_ENV} "$<TARGET_FILE:whisker_tests>" WORKING_DIRECTORY "${WHISKER_ROOT}")
add_custom_target(check COMMAND ${WHISKER_TEST_ENV} "$<TARGET_FILE:whisker_tests>" WORKING_DIRECTORY "${WHISKER_ROOT}" USES_TERMINAL)

install(TARGETS whisker RUNTIME DESTINATION bin)

# A release preset also leaves the exe in release/ under the name the
# release carries: whisker-windows-x86_64.exe, whisker-linux-x86_64.
set(WHISKER_RELEASE_DIR "" CACHE PATH "Folder that receives the exe under its release name")
# A release folder never receives a debug build: those carry the demo and test switches.
if(WHISKER_RELEASE_DIR AND CMAKE_BUILD_TYPE STREQUAL "Debug")
    message(FATAL_ERROR "WHISKER_RELEASE_DIR is set in a Debug build")
endif()
if(WHISKER_RELEASE_DIR)
    string(TOLOWER "${CMAKE_SYSTEM_NAME}" system)
    set(asset "whisker-${system}-x86_64$<TARGET_FILE_SUFFIX:whisker>")
    add_custom_command(TARGET whisker POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${WHISKER_RELEASE_DIR}"
        COMMAND "${CMAKE_COMMAND}" -E copy "$<TARGET_FILE:whisker>" "${WHISKER_RELEASE_DIR}/${asset}")
endif()
