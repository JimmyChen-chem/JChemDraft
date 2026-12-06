# Third-Party Licenses, Attributions, and Asset Provenance

**JChemDraft** itself is copyright © 2026 **Jimmy Chen** and licensed under the **GNU General Public License v3.0 or later (`GPL-3.0-or-later`)** — see [`LICENSE`](LICENSE).

Full verbatim license texts for third-party components referenced or embedded in this repository are provided under [`LICENSES/`](LICENSES/). For corresponding source-code distribution rules applicable to prebuilt binary releases (GPLv3 §6(d), LGPLv3 §4, GPLv2 §3), see [`SOURCE-AVAILABILITY.md`](SOURCE-AVAILABILITY.md).

---

## 1. Original Project Assets (GPL-3.0-or-later)

Unless explicitly noted below, all source code (`src/`, `tests/`, `shaders/`, `cmake/`, `tools/`, `packaging/`), application icons (`resources/icons/`), user manuals (`docs/manual/`), and example structures (`docs/manual/structure.cdxml`) were authored by **Jimmy Chen** and are distributed under **`GPL-3.0-or-later`**.

The built-in template and journal style resource (`resources/templates/builtin_templates_and_styles.jctz`) is generated from scratch by `tools/build_open_templates.py` using textbook SMILES strings (laid out via `obabel --gen2d`), elementary mathematical 2D/3D geometry, and publicly available journal artwork parameters.

---

## 2. In-Process Linked Dependencies

### Qt 6 (`Qt6Core`, `Qt6Gui`, `Qt6Widgets`, `Qt6Svg`, `Qt6PrintSupport`, `Qt6Test`)
- **Upstream:** The Qt Company Ltd. — https://www.qt.io/
- **License:** `LGPL-3.0-only OR GPL-3.0-only WITH Qt-GPL-exception-1.0` (verbatim text: [`LICENSES/LGPL-3.0-only.txt`](LICENSES/LGPL-3.0-only.txt))
- **Usage:** Dynamically linked cross-platform GUI, 2D vector export (`QPainter` and PDF), and Vulkan surface hosting. In prebuilt distributions, Qt 6 shared libraries are distributed dynamically so users may inspect or replace them in accordance with LGPL-3.0 and GPL-3.0 (see [`SOURCE-AVAILABILITY.md`](SOURCE-AVAILABILITY.md)).

### Vulkan Loader and Headers
- **Upstream:** The Khronos Group Inc. — https://www.khronos.org/vulkan/
- **License:** `Apache-2.0`
- **Usage:** Hardware-accelerated instanced SDF GPU rendering backend.

### MoltenVK (MacOS binary distributions)
- **Upstream:** The Brenwill Workshop Ltd. and The Khronos Group — https://github.com/KhronosGroup/MoltenVK
- **License:** `Apache-2.0`
- **Usage:** Vulkan-to-Metal portability layer bundled in MacOS `.app` and `.dmg` distributions.

### zlib
- **Upstream:** Jean-loup Gailly and Mark Adler — https://zlib.net/
- **License:** `Zlib`
- **Usage:** Decompression of built-in compressed template, journal style, and IUPAC lexicon tables.

---

## 3. Embedded Source-Tree Fonts (`resources/fonts/`)

### DejaVu Sans (`DejaVuSans.ttf`, `DejaVuSans-Bold.ttf`, `DejaVuSans-Oblique.ttf`, `DejaVuSans-BoldOblique.ttf`)
- **Upstream:** DejaVu Fonts Project (based on Bitstream Vera Fonts and Arev Fonts) — https://dejavu-fonts.github.io/
- **License:** Bitstream Vera / Arev / DejaVu Fonts License (verbatim text: [`LICENSES/DejaVu-Fonts.txt`](LICENSES/DejaVu-Fonts.txt))
- **Usage:** Embedded Latin, Greek, and chemical/mathematical symbol typography via Qt resources (`resources/jchemdraft.qrc`).

### Droid Sans Fallback (`DroidSansFallbackFull.ttf`)
- **Upstream:** Ascender Corporation and The Android Open Source Project
- **License:** `Apache-2.0` (verbatim license and copyright NOTICE: [`LICENSES/Droid-Sans-Apache-2.0-NOTICE.txt`](LICENSES/Droid-Sans-Apache-2.0-NOTICE.txt))
- **Usage:** Embedded CJK glyph fallback for Chinese, Japanese, and Korean annotations.

---

## 4. Embedded Open-Source Chemical Data Sources

### OPSIN (Open Parser for Systematic IUPAC Nomenclature)
- **Upstream:** Daniel M. Lowe, Peter T. Corbett, Peter Murray-Rust, and Robert C. Glen (University of Cambridge) — https://github.com/dan2097/opsin (v2.9.0 release: https://github.com/dan2097/opsin/releases/tag/2.9.0)
- **Copyright and License:** `Copyright 2017 Daniel Lowe`, `MIT` (verbatim text: [`LICENSES/MIT-OPSIN.txt`](LICENSES/MIT-OPSIN.txt))
- **Citation:** Lowe, D. M.; Corbett, P. T.; Murray-Rust, P.; Glen, R. C. Chemical Name to Structure: OPSIN, an Open Source Solution. *J. Chem. Inf. Model.* **2011**, *51* (3), 739–753. https://doi.org/10.1021/ci100384d
- **Usage in Embedded Fallback Table:** `resources/iupac/builtin_iupac_lexicon.jclz` is compiled by `tools/compile_iupac_lexicon.py` from 13 MIT-licensed XML token tables extracted from official Maven Central `opsin-core-2.9.0.jar` (`SHA-256: 2158f88cf55bd81e3fa73fde25e8cb888ed6362f6374653973d8832b9a06becd`), combined with hand-authored IUPAC Blue Book (2013) retained ring mappings and common reagent aliases.

---

## 5. Standalone External Helper Programs (Process-Isolated Aggregates)

### 5.1 `jchemdraft-opsin` (OPSIN 2.9.0 compiled via GraalVM Community Edition Native Image)
- **Upstreams:**
  - **OPSIN 2.9.0 (`uk.ac.cam.ch.opsin:opsin-core:2.9.0`):** University of Cambridge — https://github.com/dan2097/opsin (`MIT`, verbatim text: [`LICENSES/MIT-OPSIN.txt`](LICENSES/MIT-OPSIN.txt); permissive `Apache-2.0`, `BSD`, and `MIT` notices for transitive XML and finite-state automaton libraries inside `opsin-core-2.9.0-jar-with-dependencies.jar`: [`LICENSES/OPSIN-Transitive-Apache-BSD-Notices.txt`](LICENSES/OPSIN-Transitive-Apache-BSD-Notices.txt)).
  - **GraalVM Community Edition (`GraalVM CE 21` SubstrateVM Native Image runtime):** GraalVM Project / OpenJDK — https://github.com/graalvm/graalvm-ce-builds (`GPL-2.0-only WITH Classpath-exception-2.0`, verbatim text: [`LICENSES/GPL-2.0-with-Classpath-exception-GraalVM-CE.txt`](LICENSES/GPL-2.0-with-Classpath-exception-GraalVM-CE.txt)).
  - **CLI Wrapper (`tools/opsin/JChemDraftOpsinMain.java` and `tools/build_opsin_native.py`):** Jimmy Chen (`MIT` and `GPL-3.0-or-later`).
- **Process Boundary and Redistribution Compliance:** `jchemdraft-opsin` is compiled exclusively with open-source **GraalVM Community Edition** (never proprietary Oracle GraalVM GFTC). Under the GNU GPL v2 **Classpath Exception**, linking SubstrateVM with independent `MIT`, `BSD`, and `Apache-2.0` modules (`opsin-core` and `JChemDraftOpsinMain`) produces a freely redistributable standalone executable without requiring a Java Virtual Machine on user machines. JChemDraft invokes `jchemdraft-opsin` in a separate OS subprocess (`tools/opsin/jchemdraft-opsin` on Linux, `Contents/MacOS/jchemdraft-opsin` on MacOS, and `tools/opsin/jchemdraft-opsin.exe` when compiled on Windows x64) over standard input and output; whenever the external helper is absent, JChemDraft falls back automatically to its built-in C++20 lexicon parser.

### 5.2 Open Babel (`obabel` command-line executable)
- **Upstream:** The Open Babel Project — https://openbabel.org/ / https://github.com/openbabel/openbabel
- **Citation:** O'Boyle, N. M.; Banck, M.; James, C. A.; Morley, C.; Vandermeersch, T.; Hutchison, G. R. Open Babel: An Open Chemical Toolbox. *J. Cheminf.* **2011**, *3*, 33. https://doi.org/10.1186/1758-2946-3-33
- **License:** `GPL-2.0-only` (verbatim text: [`LICENSES/GPL-2.0-only.txt`](LICENSES/GPL-2.0-only.txt))
- **Process Boundary:** JChemDraft **does not `#include` Open Babel headers and does not link against `libopenbabel`**. Instead, JChemDraft optionally executes an external, user-replaceable `obabel` CLI executable in a separate OS process via `QProcess` standard input/output (configured via `JCHEMDRAFT_OBABEL_BIN`, bundled directory lookup, or `PATH`) for SMILES/InChI conversion and 2D/3D coordinate layout (`--gen2d`, `--gen3d`). Native `.cdxml` and `.mol`/`.sdf` (V2000) I/O, CIP perception, ¹H NMR simulation, reaction balancing, Vulkan SDF rendering, and SVG/PDF/PNG export operate natively without invoking `obabel`.
- **Binary Release Packaging Details:**
  - **Linux and Windows packages** place the standalone `obabel` / `obabel.exe` executable and its own runtime libraries, plugins, and data in a separate `tools/openbabel/` directory.
  - **MacOS `.app` bundles** place the standalone `obabel` executable in `Contents/MacOS/obabel` (with bundle-relative `@executable_path` / `@rpath` load paths adjusted via `install_name_tool`), its format plugins in `Contents/Frameworks/openbabel/`, and its data files in `Contents/Resources/openbabel/`.
  - In all binary releases that include `obabel`, that standalone executable and its libraries remain separately licensed under **`GPL-2.0-only`**, and exact corresponding source archives and package manifests are published alongside each binary release (see [`SOURCE-AVAILABILITY.md`](SOURCE-AVAILABILITY.md)).
