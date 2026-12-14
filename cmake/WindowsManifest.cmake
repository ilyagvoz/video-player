# vp_add_windows_manifest(<target>)
#
# On Windows, puts the app's manifest (resources/windows/VideoPlayer.manifest:
# the versions of Windows it was made for) into the program <target>. Does
# nothing elsewhere. The app gets it, and so does every test program
# (tests/CMakeLists.txt), so the tests run the app's code as Windows runs the
# app; tst_manifest checks both.
#
# The same two ways Qt puts a manifest into its own tools
# (_qt_internal_generate_longpath_win32_rc_file_and_manifest, Qt6CoreMacros.cmake):
#   - Microsoft's compiler (the owner's builds): the .manifest file as a
#     source. CMake has the linker's own manifest (the UAC part, "asInvoker")
#     and this one merged by mt.exe into the one manifest of the .exe.
#   - MinGW (llvm-mingw: the Wine test build): a resource file that names
#     the manifest as resource 1 of type 24 (RT_MANIFEST), which Windows
#     reads when it starts the program. The linker adds no manifest there.
# Both at once would give the .exe two manifests, which the linker refuses.
function(vp_add_windows_manifest target)
    if(NOT WIN32)
        return()
    endif()
    set(manifest "${PROJECT_SOURCE_DIR}/resources/windows/VideoPlayer.manifest")
    if(MSVC)
        target_sources(${target} PRIVATE "${manifest}")
    else()
        set(rc_file "${CMAKE_CURRENT_BINARY_DIR}/${target}_manifest.rc")
        file(WRITE "${rc_file}"
            "1 /* CREATEPROCESS_MANIFEST_RESOURCE_ID */ 24 /* RT_MANIFEST */ \"${manifest}\"\n")
        target_sources(${target} PRIVATE "${rc_file}")
        # The resource compiler reads the manifest when it compiles the .rc:
        # an edit to the manifest builds the program again.
        set_source_files_properties("${rc_file}" PROPERTIES OBJECT_DEPENDS "${manifest}")
    endif()
endfunction()
