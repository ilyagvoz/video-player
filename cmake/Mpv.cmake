# Locates libmpv and exposes it as the imported target `mpv::mpv`.
#
# Windows: point MPV_DIR at an unpacked "mpv-dev" package (see
#          scripts/ci/get-libmpv-windows.ps1). It must contain include/mpv/*.h,
#          libmpv-2.dll and an import library (mpv.lib for MSVC, libmpv.dll.a
#          for MinGW).
# macOS / Linux: found through pkg-config (Homebrew `mpv`, apt `libmpv-dev`).
#          MPV_DIR may also be used there to point at a custom prefix.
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
    list(GET _mpv_dlls 0 MPV_RUNTIME_DLL)
    find_path(MPV_INCLUDE_DIR mpv/client.h PATHS "${MPV_DIR}/include" NO_DEFAULT_PATH REQUIRED)
    if(MSVC)
        find_file(MPV_IMPLIB NAMES mpv.lib libmpv.lib PATHS "${MPV_DIR}" NO_DEFAULT_PATH REQUIRED)
    else()
        find_file(MPV_IMPLIB NAMES libmpv.dll.a PATHS "${MPV_DIR}" NO_DEFAULT_PATH REQUIRED)
    endif()
    if(NOT MPV_RUNTIME_DLL)
        message(FATAL_ERROR "No libmpv DLL found in ${MPV_DIR}")
    endif()
    add_library(mpv::mpv SHARED IMPORTED GLOBAL)
    set_target_properties(mpv::mpv PROPERTIES
        IMPORTED_LOCATION "${MPV_RUNTIME_DLL}"
        IMPORTED_IMPLIB "${MPV_IMPLIB}"
        INTERFACE_INCLUDE_DIRECTORIES "${MPV_INCLUDE_DIR}")
    message(STATUS "libmpv: ${MPV_RUNTIME_DLL}")
else()
    if(MPV_DIR)
        list(PREPEND CMAKE_PREFIX_PATH "${MPV_DIR}")
    endif()
    find_package(PkgConfig REQUIRED)
    # pkg-config reports the client API version: 1.108 = mpv 0.33.
    pkg_check_modules(MPV REQUIRED IMPORTED_TARGET GLOBAL mpv>=1.108)
    add_library(mpv::mpv ALIAS PkgConfig::MPV)
    message(STATUS "libmpv: ${MPV_VERSION} (${MPV_LINK_LIBRARIES})")
endif()

# Copies libmpv's DLL next to an executable on Windows; no-op elsewhere.
function(vp_copy_mpv_runtime target)
    if(WIN32)
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${MPV_RUNTIME_DLL}" "$<TARGET_FILE_DIR:${target}>"
            VERBATIM)
    endif()
endfunction()
