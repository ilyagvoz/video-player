# CMake toolchain file: 64-bit Windows programs built on Linux with
# llvm-mingw (clang, lld, libc++, the Universal C runtime).
#
#   cmake -DCMAKE_TOOLCHAIN_FILE=scripts/wine/llvm-mingw.cmake -DLLVM_MINGW=<unpacked llvm-mingw> ...
#
# Used by scripts/wine/build-and-test.sh for Qt and for the app.

set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR AMD64)

if(NOT LLVM_MINGW)
    set(LLVM_MINGW "$ENV{LLVM_MINGW}")
endif()
if(NOT LLVM_MINGW)
    message(FATAL_ERROR "Set LLVM_MINGW (cache variable or environment) to the unpacked llvm-mingw folder")
endif()
# try_compile() projects re-read this file; pass the folder on to them.
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES LLVM_MINGW VP_FIND_ROOTS)

set(_triple x86_64-w64-mingw32)
set(CMAKE_C_COMPILER   "${LLVM_MINGW}/bin/${_triple}-clang")
set(CMAKE_CXX_COMPILER "${LLVM_MINGW}/bin/${_triple}-clang++")
set(CMAKE_RC_COMPILER  "${LLVM_MINGW}/bin/${_triple}-windres")
set(CMAKE_AR           "${LLVM_MINGW}/bin/llvm-ar" CACHE FILEPATH "")
set(CMAKE_RANLIB       "${LLVM_MINGW}/bin/llvm-ranlib" CACHE FILEPATH "")

# Windows libraries and headers come only from the toolchain and from the
# folders in VP_FIND_ROOTS (Qt for Windows, libmpv), never from Linux's /usr.
set(CMAKE_FIND_ROOT_PATH "${LLVM_MINGW}/${_triple}" ${VP_FIND_ROOTS})
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE BOTH)
