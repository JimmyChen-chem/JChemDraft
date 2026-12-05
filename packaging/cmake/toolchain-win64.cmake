# SPDX-FileCopyrightText: 2026 Jimmy Chen
# SPDX-License-Identifier: GPL-3.0-or-later

# Windows x86_64 cross toolchain (host Clang/LLD + MSYS2 MinGW-w64 Qt6 sysroot) — shared at /opt/xbuild
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)

if(DEFINED ENV{XBUILD_ROOT})
    set(XBUILD_ROOT "$ENV{XBUILD_ROOT}")
else()
    set(XBUILD_ROOT "/opt/xbuild")
endif()
set(WIN_SYSROOT "${XBUILD_ROOT}/sysroot-win64/mingw64")

set(CMAKE_C_COMPILER   "${XBUILD_ROOT}/bin/win64-cc")
set(CMAKE_CXX_COMPILER "${XBUILD_ROOT}/bin/win64-cxx")
set(CMAKE_RC_COMPILER  "/usr/lib64/rocm/llvm/bin/llvm-windres")
set(CMAKE_RC_FLAGS     "--target=pe-x86-64")
set(CMAKE_AR           "/usr/lib64/rocm/llvm/bin/llvm-ar")
set(CMAKE_RANLIB       "/usr/lib64/rocm/llvm/bin/llvm-ranlib")

set(CMAKE_FIND_ROOT_PATH "${WIN_SYSROOT}" "${XBUILD_ROOT}/openbabel-win64")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# Host Qt tools (moc / rcc / qsb) come from the Linux Qt6 install
set(QT_HOST_PATH "/usr")
set(QT_HOST_PATH_CMAKE_DIR "/usr/lib64/cmake")
