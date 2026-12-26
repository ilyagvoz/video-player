# CI's build only (ci.yml sets VP_QT_HEADERS_ONCE): the Qt headers that nearly
# every file includes, and what those include, are read once per build and not
# once per file (Clang's precompiled headers).
#
# A precompiled header usually hides a missing #include: every file sees all
# that is in it. So these hold little, and a file is given one only if it
# includes the same headers itself, or through its own headers: then it sees
# nothing that it wouldn't see anyway. The test ci_qt_headers_hide_nothing
# (tests/tools/qt_headers_once_test.py) holds every file to that, from the
# compiler's own list of the headers each one asked for. What is still hidden
# is the order: a header that uses QString above the line that includes it.
# Every other build (the owner's computers, scripts/local, formats.yml) reads
# the headers in each file and sees that.
option(VP_QT_HEADERS_ONCE "Clang: read Qt's most used headers once per build (CI)" OFF)
if(VP_QT_HEADERS_ONCE AND NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    message(FATAL_ERROR "VP_QT_HEADERS_ONCE needs Clang.")
endif()

# vp_qt_headers(<name> "<headers>" <Qt libraries>...)
# Reads the headers for the targets of this folder. It is the "object" of a
# library that nothing links, so it gets this folder's flags and definitions,
# and the compiler cache keeps it like any object (with CCACHE_SLOPPINESS,
# ci.yml). -fno-pch-timestamp: the same headers make the same bytes whatever
# their dates; without it, every file that uses it would miss the cache.
function(vp_qt_headers name headers)
    if(NOT VP_QT_HEADERS_ONCE)
        return()
    endif()
    set(source "${CMAKE_CURRENT_BINARY_DIR}/qt-headers/${name}.cpp")
    list(TRANSFORM headers REPLACE "(.+)" "#include <\\1>\n" OUTPUT_VARIABLE lines)
    list(JOIN lines "" lines)
    file(CONFIGURE OUTPUT "${source}" CONTENT "${lines}")
    add_library(vp_qt_headers_${name} OBJECT "${source}")
    set_target_properties(vp_qt_headers_${name} PROPERTIES AUTOMOC OFF)
    target_link_libraries(vp_qt_headers_${name} PRIVATE ${ARGN})
    target_compile_options(vp_qt_headers_${name} PRIVATE
        -Xclang -fno-pch-timestamp -fpch-instantiate-templates -x c++-header)
endfunction()

# vp_use_qt_headers(<name> <target of the same folder> [EXCEPT <source>...])
# The target's sources, but those after EXCEPT, are compiled with them.
function(vp_use_qt_headers name target)
    cmake_parse_arguments(PARSE_ARGV 2 arg "" "" "EXCEPT")
    if(NOT VP_QT_HEADERS_ONCE OR NOT TARGET ${target})
        return()
    endif()
    set(made "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/vp_qt_headers_${name}.dir/qt-headers/${name}.cpp.o")
    get_target_property(sources ${target} SOURCES)
    list(FILTER sources INCLUDE REGEX "\\.cpp$")
    list(REMOVE_ITEM sources ${arg_EXCEPT})
    set_property(SOURCE ${sources} APPEND PROPERTY COMPILE_OPTIONS -include-pch "${made}")
    set_property(SOURCE ${sources} APPEND PROPERTY OBJECT_DEPENDS "${made}")
endfunction()
