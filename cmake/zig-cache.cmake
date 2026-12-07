# Removes Zig's cache once everything else is built: it grows by
# hundreds of megabytes per build and nothing in it is needed afterwards.
# The price is that the next build compiles Zig's C++ library again;
# -DZIG_KEEP_CACHE=ON keeps it.
#
# Included by the first project() call (CMAKE_PROJECT_INCLUDE in
# zig.cmake), when no target exists yet, so the work waits for the end
# of the top folder's CMakeLists.txt.
# Nor in the small projects CMake compiles while configuring: they read
# the toolchain file too.
get_property(checking GLOBAL PROPERTY IN_TRY_COMPILE)
if(ZIG_KEEP_CACHE OR checking OR NOT PROJECT_IS_TOP_LEVEL)
    return()
endif()

# The folder is removed whole: never one outside the build folder.
cmake_path(IS_PREFIX CMAKE_BINARY_DIR "${ZIG_CACHE}" NORMALIZE inside)
if(NOT inside)
    message(FATAL_ERROR "ZIG_CACHE (${ZIG_CACHE}) must be inside the build folder, or set ZIG_KEEP_CACHE=ON")
endif()

function(zig_drop_cache)
    get_property(targets DIRECTORY "${CMAKE_SOURCE_DIR}" PROPERTY BUILDSYSTEM_TARGETS)
    set(built "")
    foreach(target IN LISTS targets)
        get_target_property(type ${target} TYPE)
        if(type MATCHES "EXECUTABLE|STATIC_LIBRARY")
            list(APPEND built ${target})
        endif()
    endforeach()

    add_custom_target(zig_drop_cache ALL
        COMMAND "${CMAKE_COMMAND}" -E rm -rf "${ZIG_CACHE}"
        COMMENT "Removing Zig's cache")
    add_dependencies(zig_drop_cache ${built})
endfunction()

cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL zig_drop_cache)
