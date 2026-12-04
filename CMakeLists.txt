# Whisker: one small native executable per platform, no dependencies
# beyond the OS (Windows) or GTK 3 (Linux).
#
#   Windows, MSVC:   cmake -B build/msvc -G Ninja -DCMAKE_BUILD_TYPE=Release   (from a VS developer prompt)
#   Windows, MinGW:  cmake -B build/mingw -G Ninja -DCMAKE_BUILD_TYPE=Release
#   Linux, GCC:      cmake -B build/linux -G Ninja -DCMAKE_BUILD_TYPE=Release
#   then:            cmake --build build/<dir>   and   ctest --test-dir build/<dir>
cmake_minimum_required(VERSION 3.24)
project(whisker VERSION 0.9.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# Static C runtime: the exe needs no redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
# Link-time optimisation where the toolchain has it (some MinGW builds do not).
include(CheckIPOSupported)
check_ipo_supported(RESULT HAS_IPO OUTPUT IPO_NOTE)
set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ${HAS_IPO})

# CMake's defaults turn exceptions and RTTI on; we build without both.
if(MSVC)
    string(REGEX REPLACE "/EH[a-z]+|/GR" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    # Size before speed: the app idles in the tray.
    string(REPLACE "/O2" "/O1" CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE}")
    # Hybrid C runtime: the C++ library is linked in, the universal CRT
    # comes from Windows itself (part of Windows 10 and later). No
    # redistributable needed, and the exe stays small.
    add_link_options($<$<CONFIG:Release>:/NODEFAULTLIB:libucrt.lib> $<$<CONFIG:Release>:/DEFAULTLIB:ucrt.lib>)
endif()

# ---- files embedded into the binary (Rust include_str! / include_bytes!) ----
set(GEN "${CMAKE_SOURCE_DIR}/build/gen")
set(EMBEDS
    "data/mice.toml|embed_mice_toml.inc"
    "src/devices/snapshot.txt|embed_snapshot_txt.inc"
    "bundle/linux/70-whisker.rules|embed_udev_rules.inc"
    "assets/icon.ico|embed_icon_ico.inc"
    "assets/fonts/Inter-Regular.ttf|embed_inter_regular_ttf.inc"
    "assets/fonts/Inter-Medium.ttf|embed_inter_medium_ttf.inc"
    "assets/fonts/Inter-SemiBold.ttf|embed_inter_semibold_ttf.inc"
    "assets/fonts/JetBrainsMono-Medium.ttf|embed_jetbrainsmono_medium_ttf.inc"
    "assets/fonts/JetBrainsMono-SemiBold.ttf|embed_jetbrainsmono_semibold_ttf.inc")
set(GEN_FILES)
foreach(pair ${EMBEDS})
    string(REPLACE "|" ";" pair "${pair}")
    list(GET pair 0 in)
    list(GET pair 1 out)
    add_custom_command(
        OUTPUT "${GEN}/${out}"
        COMMAND ${CMAKE_COMMAND} -DIN=${CMAKE_SOURCE_DIR}/${in} -DOUT=${GEN}/${out} -P ${CMAKE_SOURCE_DIR}/tools/embed.cmake
        DEPENDS "${CMAKE_SOURCE_DIR}/${in}" "${CMAKE_SOURCE_DIR}/tools/embed.cmake"
        VERBATIM)
    list(APPEND GEN_FILES "${GEN}/${out}")
endforeach()
add_custom_target(whisker_gen DEPENDS ${GEN_FILES})

# ---- sources: the portable core plus one platform backend ----
file(GLOB CORE CONFIGURE_DEPENDS src/*.cpp src/app/*.cpp src/devices/*.cpp src/drivers/*.cpp src/protocol/*.cpp src/update/*.cpp src/view/*.cpp)
if(WIN32)
    file(GLOB BACKEND CONFIGURE_DEPENDS src/platform/windows/*.cpp)
    list(APPEND BACKEND src/platform/windows/whisker.rc)
    enable_language(RC)
else()
    file(GLOB BACKEND CONFIGURE_DEPENDS src/platform/linux/*.cpp)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(GTK REQUIRED IMPORTED_TARGET gtk+-3.0)
endif()

function(whisker_target name)
    add_dependencies(${name} whisker_gen)
    target_include_directories(${name} PRIVATE src "${GEN}")
    target_compile_definitions(${name} PRIVATE WHISKER_VERSION="${PROJECT_VERSION}")
    if(MSVC)
        # No exceptions, no RTTI; small code first.
        target_compile_options(${name} PRIVATE /EHs-c- /GR- /W4 /utf-8 /Zc:preprocessor /Gy /Gw)
        target_compile_definitions(${name} PRIVATE _HAS_EXCEPTIONS=0 _CRT_SECURE_NO_WARNINGS)
        target_link_options(${name} PRIVATE $<$<CONFIG:Release>:/OPT:REF /OPT:ICF>)
    else()
        target_compile_options(${name} PRIVATE -fno-exceptions -fno-rtti -Wall -Wextra -ffunction-sections -fdata-sections $<$<CONFIG:Release>:-Os>)
        target_link_options(${name} PRIVATE -Wl,--gc-sections $<$<CONFIG:Release>:-s>)
    endif()
    if(WIN32)
        target_compile_definitions(${name} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
        target_link_libraries(${name} PRIVATE user32 gdi32 shell32 ole32 oleaut32 uuid advapi32 d2d1 dwrite dwmapi
            winhttp bcrypt hid setupapi cfgmgr32 bthprops shlwapi version comctl32)
        if(MINGW)
            target_link_options(${name} PRIVATE -static)
        endif()
    else()
        target_link_libraries(${name} PRIVATE PkgConfig::GTK dl pthread)
    endif()
endfunction()

# The app: a GUI program whose entry point is still plain main().
add_executable(whisker WIN32 ${CORE} ${BACKEND})
whisker_target(whisker)
if(MSVC)
    target_link_options(whisker PRIVATE /ENTRY:mainCRTStartup)
endif()

# The unit tests: the same sources with their TEST blocks compiled in.
enable_testing()
add_executable(whisker_tests ${CORE} ${BACKEND} tests/test_main.cpp tests/harness_test.cpp)
whisker_target(whisker_tests)
target_compile_definitions(whisker_tests PRIVATE WHISKER_TESTS)
add_test(NAME unit COMMAND whisker_tests)
