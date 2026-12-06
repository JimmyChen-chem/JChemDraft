JChemDraft @VERSION@ — Linux x86_64
Author: Jimmy Chen (https://www.hajimmy.top/jchemdraft)
License: GNU GPL-3.0-or-later (see LICENSE, LICENSES/, THIRD_PARTY_LICENSES.md, SOURCE-AVAILABILITY.md)
======================================================================================================

Run without installing
    Double-click "jchemdraft" in this folder, or in a terminal:
        ./jchemdraft [file.cdxml|file.mol|file.sdf]

Install (application menu, chick icon, .cdxml/.mol/.sdf association)
    ./install.sh               # current user, no root needed (~/JChemDraft)
    ./install.sh --desktop     # also places a JChemDraft shortcut on the desktop
    sudo ./install.sh          # system-wide (/opt/JChemDraft)

Uninstall
    ./uninstall.sh   (or: sudo ./uninstall.sh)

Requirements
    x86_64 Linux with glibc >= 2.42 (check: ldd --version), X11 or Wayland.
    A Vulkan driver gives GPU-accelerated drawing; without one JChemDraft falls back to
    a multi-core software canvas automatically. Qt 6, the C++ runtime, a standalone zero-JVM
    OPSIN 2.9.0 IUPAC helper (tools/opsin/jchemdraft-opsin), and an optional standalone
    Open Babel CLI (tools/openbabel/obabel, invoked via subprocess) are bundled.

GPU check
    ./jchemdraft --probe-gpu
