# vp_add_app_resources(<target>)
#
# Bundles the look of the app into <target>:
#   - resources/resources.qrc: stylesheet, control icons, window icon
#     (":/style/style.qss", ":/icons/<name>.png", ":/icons/app.png")
#   - Windows: icon.ico embedded in the .exe (Explorer, taskbar, Alt+Tab)
#   - macOS:   icon.icns in the bundle's Resources (Finder, Dock)
# Artwork sources and the script that regenerates these files:
# resources/icons/*/ and scripts/design/make_icons.py.
function(vp_add_app_resources target)
    set(res_dir "${PROJECT_SOURCE_DIR}/resources")

    set_target_properties(${target} PROPERTIES AUTORCC ON)
    target_sources(${target} PRIVATE "${res_dir}/resources.qrc")

    if(WIN32)
        set(rc_file "${CMAKE_CURRENT_BINARY_DIR}/${target}_icon.rc")
        file(WRITE "${rc_file}"
            "IDI_ICON1 ICON \"${res_dir}/icons/app/icon.ico\"\n")
        target_sources(${target} PRIVATE "${rc_file}")
    endif()

    if(APPLE)
        set(icns "${res_dir}/icons/app/icon.icns")
        set_source_files_properties("${icns}" PROPERTIES
            MACOSX_PACKAGE_LOCATION "Resources")
        target_sources(${target} PRIVATE "${icns}")
        set_target_properties(${target} PROPERTIES
            MACOSX_BUNDLE_ICON_FILE "icon.icns")
    endif()
endfunction()
