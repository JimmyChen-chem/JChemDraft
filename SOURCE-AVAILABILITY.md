# Source Availability & Binary Release Compliance

This document explains how **JChemDraft** satisfies the corresponding-source and library-replacement requirements of **GNU GPL-3.0-or-later** (§6(d)), **GNU LGPL-3.0-only** (§4), and **GNU GPL-2.0-only** (§3) whenever prebuilt binary packages are published on GitHub Releases.

## 1. JChemDraft Source Code (`GPL-3.0-or-later`)

Every tagged binary release (`vX.Y.Z`) on GitHub Releases is built directly from the tagged Git commit in this repository. Complete source code, build scripts (`CMakeLists.txt`, `packaging/`), and reproducible resource generators (`tools/compile_iupac_lexicon.py`, `tools/build_open_templates.py`) are available directly from the same release tag.

## 2. Corresponding Source for Bundled Third-Party Binaries

Self-contained binary packages (Linux `.tar.gz`, Windows `Setup.exe`, macOS `.dmg`) bundle dynamically linked third-party runtime libraries (such as Qt 6, GCC/MinGW C++ runtime libraries, ICU/OpenSSL on Linux, Vulkan/MoltenVK) and an optional standalone `obabel` CLI executable (`GPL-2.0-only`).

To comply with GPLv3 §6(d), LGPLv3 §4, and GPLv2 §3 **at the same network distribution point**, every official binary release published on GitHub Releases must either:

1. Attach matching corresponding source archives (`JChemDraft-<ver>-corresponding-source-<platform>.tar.gz`) together with a per-platform binary component manifest listing exact upstream package names, versions/build strings, patches, licenses, and build recipes (Fedora SRPMs for Linux, MSYS2/MinGW + Open Babel sources for Windows, conda-forge recipes & source tarballs for macOS); **or**
2. Omit any third-party copyleft binary whose exact corresponding source archive is not yet attached, letting users install that runtime dependency from their OS package manager (`qt6`, `openbabel`, etc.).

## 3. Replacing Dynamically Linked LGPL / External Components

- **Replacing `obabel` (all platforms):** Set the environment variable `JCHEMDRAFT_OBABEL_BIN=/path/to/obabel` (or replace the binary in `tools/openbabel/` on Linux/Windows, or `JChemDraft.app/Contents/MacOS/obabel` on macOS).
- **Replacing Qt 6 shared libraries (LGPL-3.0-only):**
  - **Linux:** Replace `libQt6*.so*` in `<extract_dir>/lib/` and plugins in `<extract_dir>/plugins/` with ABI-compatible Qt 6 builds, or remove them to resolve against system Qt 6.
  - **Windows:** Replace `Qt6*.dll` in the installation folder and `platforms/*.dll` with ABI-compatible MinGW-w64 Qt 6 builds.
  - **macOS:** Replace `libQt6*.dylib` in `JChemDraft.app/Contents/Frameworks/` and re-seal the bundle ad-hoc with:
    ```bash
    codesign --force --deep --sign - --timestamp=none /Applications/JChemDraft.app
    ```
- Reverse engineering for debugging user-supplied modifications to LGPL-3.0 libraries is explicitly permitted under LGPL-3.0 §4(a).

## 4. Contact

For source-code or licensing inquiries, please open an issue on GitHub or email **Jimmy Chen** at `jimmy@hajimmy.top`.
