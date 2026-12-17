# Locates libmpv and exposes it as the imported target `mpv::mpv`.
#
# Windows: point MPV_DIR at an unpacked "mpv-dev" package (see
#          scripts/ci/get-libmpv-windows.ps1). It must contain include/mpv/*.h,
#          libmpv-2.dll and an import library (mpv.lib for MSVC, libmpv.dll.a
#          for MinGW).
# macOS / Linux: the header and library are searched for in pkg-config's
#          answer (apt `libmpv-dev`), Homebrew's prefix (`brew install mpv`),
#          MPV_DIR if set, and the usual system places.
#
# libmpv must offer client API 1.108 or newer (mpv 0.33+).
#
# On Windows the variable MPV_RUNTIME_DLL is set to the DLL path so targets can
# copy it next to their executables (see vp_copy_mpv_runtime()).

set(MPV_DIR "" CACHE PATH "Root of a libmpv dev package (required on Windows)")

if(WIN32)
    if(NOT MPV_DIR)
        message(FATAL_ERROR
            "MPV_DIR is not set. Download a libmpv dev package first:\n"
            "  pwsh scripts/ci/get-libmpv-windows.ps1 -Dest deps/mpv\n"
            "then configure with -DMPV_DIR=deps/mpv (see BUILDING.md).")
    endif()
    file(GLOB _mpv_dlls "${MPV_DIR}/libmpv*.dll" "${MPV_DIR}/mpv*.dll")
    if(NOT _mpv_dlls)
        message(FATAL_ERROR "No libmpv DLL found in ${MPV_DIR}")
    endif()
    list(GET _mpv_dlls 0 MPV_RUNTIME_DLL)
    # A build folder configured before with another MPV_DIR (another engine
    # or pin) looks for the headers and import library again.
    if(NOT "${MPV_DIR}" STREQUAL "${_VP_MPV_DIR_SEARCHED}")
        unset(MPV_INCLUDE_DIR CACHE)
        unset(MPV_IMPLIB CACHE)
        set(_VP_MPV_DIR_SEARCHED "${MPV_DIR}" CACHE INTERNAL "")
    endif()
    find_path(MPV_INCLUDE_DIR mpv/client.h PATHS "${MPV_DIR}/include" NO_DEFAULT_PATH REQUIRED)
    if(MSVC)
        find_file(MPV_IMPLIB NAMES mpv.lib libmpv.lib PATHS "${MPV_DIR}" NO_DEFAULT_PATH REQUIRED)
    else()
        find_file(MPV_IMPLIB NAMES libmpv.dll.a PATHS "${MPV_DIR}" NO_DEFAULT_PATH REQUIRED)
    endif()
    add_library(mpv::mpv SHARED IMPORTED GLOBAL)
    set_target_properties(mpv::mpv PROPERTIES
        IMPORTED_LOCATION "${MPV_RUNTIME_DLL}"
        IMPORTED_IMPLIB "${MPV_IMPLIB}"
        INTERFACE_INCLUDE_DIRECTORIES "${MPV_INCLUDE_DIR}")
    # Which engine: Video Player's own (packaging/windows/build-libmpv.sh,
    # whose package has VIDEO-PLAYER-ENGINE.txt) or shinchiro's ready-made
    # one. Each has its own third-party notices (packaging/third-party), and
    # the app and installer carry the ones that match the DLL.
    if(EXISTS "${MPV_DIR}/VIDEO-PLAYER-ENGINE.txt")
        set(VP_LIBMPV_ENGINE "own")
        set(VP_WINDOWS_NOTICES "${PROJECT_SOURCE_DIR}/packaging/third-party/THIRD-PARTY-NOTICES-windows-own-engine.txt")
    else()
        set(VP_LIBMPV_ENGINE "shinchiro")
        set(VP_WINDOWS_NOTICES "${PROJECT_SOURCE_DIR}/packaging/third-party/THIRD-PARTY-NOTICES-windows.txt")
    endif()
else()
    # pkg-config is only a source of hints: it can fail although libmpv is
    # installed, e.g. Homebrew's mpv.pc names keg-only packages (libarchive)
    # that are not on pkg-config's path. Linking needs just the header and
    # the library.
    set(_mpv_hints "")
    if(MPV_DIR)
        list(APPEND _mpv_hints "${MPV_DIR}")
    endif()
    find_package(PkgConfig QUIET)
    if(PKG_CONFIG_FOUND)
        pkg_check_modules(PC_MPV QUIET mpv)
        list(APPEND _mpv_hints ${PC_MPV_INCLUDE_DIRS} ${PC_MPV_LIBRARY_DIRS})
    endif()
    if(APPLE)
        find_program(BREW_EXECUTABLE brew)
        if(BREW_EXECUTABLE)
            execute_process(COMMAND "${BREW_EXECUTABLE}" --prefix mpv
                OUTPUT_VARIABLE _brew_mpv OUTPUT_STRIP_TRAILING_WHITESPACE
                ERROR_QUIET RESULT_VARIABLE _brew_rc)
            if(_brew_rc EQUAL 0 AND _brew_mpv)
                list(APPEND _mpv_hints "${_brew_mpv}")
            endif()
        endif()
        list(APPEND _mpv_hints /opt/homebrew /usr/local)
    endif()
    find_path(MPV_INCLUDE_DIR mpv/client.h
        HINTS ${_mpv_hints} PATH_SUFFIXES include REQUIRED)
    find_library(MPV_LIBRARY NAMES mpv libmpv
        HINTS ${_mpv_hints} PATH_SUFFIXES lib REQUIRED)
    add_library(mpv::mpv UNKNOWN IMPORTED GLOBAL)
    set_target_properties(mpv::mpv PROPERTIES
        IMPORTED_LOCATION "${MPV_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${MPV_INCLUDE_DIR}")
endif()

# Check the client API version in the header we will compile against.
file(STRINGS "${MPV_INCLUDE_DIR}/mpv/client.h" _mpv_api_line
     REGEX "^#define MPV_CLIENT_API_VERSION MPV_MAKE_VERSION\\(")
if(_mpv_api_line MATCHES "MPV_MAKE_VERSION\\(([0-9]+), *([0-9]+)\\)")
    set(MPV_API_VERSION "${CMAKE_MATCH_1}.${CMAKE_MATCH_2}")
    if(MPV_API_VERSION VERSION_LESS 1.108)
        message(FATAL_ERROR "libmpv client API ${MPV_API_VERSION} is too old; need 1.108 (mpv 0.33) or newer.")
    endif()
else()
    set(MPV_API_VERSION "unknown")
endif()
if(WIN32)
    message(STATUS "libmpv: API ${MPV_API_VERSION}, ${MPV_RUNTIME_DLL} (engine: ${VP_LIBMPV_ENGINE})")
else()
    message(STATUS "libmpv: API ${MPV_API_VERSION}, ${MPV_LIBRARY} (headers in ${MPV_INCLUDE_DIR})")
endif()

# Windows: one target copies libmpv's DLL into the shared output folder, and
# every executable depends on it (a POST_BUILD copy per executable would make
# parallel links race on the same file).
if(WIN32)
    get_property(_vp_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
    if(_vp_multi_config)
        set(_vp_runtime_dir "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/$<CONFIG>")
    else()
        set(_vp_runtime_dir "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
    endif()
    add_custom_target(vp_mpv_runtime
        COMMAND ${CMAKE_COMMAND} -E make_directory "${_vp_runtime_dir}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${MPV_RUNTIME_DLL}" "${_vp_runtime_dir}"
        COMMENT "Copying libmpv DLL"
        VERBATIM)
endif()

# Makes sure libmpv's DLL sits next to `target` on Windows; no-op elsewhere.
function(vp_copy_mpv_runtime target)
    if(WIN32)
        add_dependencies(${target} vp_mpv_runtime)
    endif()
endfunction()
