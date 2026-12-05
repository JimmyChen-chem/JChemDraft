#!/bin/bash
# SPDX-FileCopyrightText: 2026 Jimmy Chen
# SPDX-License-Identifier: GPL-3.0-or-later
# One-time setup of the macOS toolchain for JChemDraft (log: logs/install_toolchain.log)
#  1. Homebrew GLOBAL development toolchain (/opt/homebrew, usable by any project on this Mac):
#     cmake, ninja, pkgconf, Qt 6 (incl. qsb / macdeployqt), MoltenVK, Vulkan loader + headers + vulkaninfo,
#     OpenBabel 3, micromamba.  -> plain "cmake -S . -B build && cmake --build build" works for development.
#  2. conda-forge env "jchemdraft-mac" used ONLY by packaging/build_macos_native.py for RELEASE dmgs:
#     same Qt/OpenBabel/MoltenVK versions, but built for old macOS (minos 11) so the dmg runs on macOS 14+.
#     (Homebrew bottles target this Mac's own macOS version and must not be bundled into a release.)
HERE="$(cd "$(dirname "$0")" && pwd)"; mkdir -p "$HERE/logs"
export HOMEBREW_NO_AUTO_UPDATE=1 HOMEBREW_NO_ENV_HINTS=1 MAMBA_ROOT_PREFIX="$HOME/micromamba"
export PATH="/opt/homebrew/bin:/opt/homebrew/sbin:/usr/bin:/bin:/usr/sbin:/sbin"
{
  brew install cmake ninja pkgconf qt molten-vk vulkan-loader vulkan-headers vulkan-tools open-babel micromamba
  micromamba create -y -n jchemdraft-mac -c conda-forge \
      qt6-main openbabel moltenvk libvulkan-loader libvulkan-headers zlib libcxx-devel
  brew list --versions cmake ninja pkgconf qt molten-vk vulkan-loader vulkan-headers vulkan-tools open-babel micromamba
  micromamba list -n jchemdraft-mac | grep -Ei "qt6-main|openbabel|moltenvk|vulkan|libcxx"
} > "$HERE/logs/install_toolchain.log" 2>&1
exit 0
