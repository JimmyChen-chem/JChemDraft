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
- **Usage:** Dynamically linked cross-platform GUI, 2D vector export (`QPainter` / PDF), and Vulkan surface hosting. In prebuilt distributions, Qt 6 shared libraries are distributed dynamically so users may inspect or replace them in accordance with LGPL-3.0 / GPL-3.0 (see [`SOURCE-AVAILABILITY.md`](SOURCE-AVAILABILITY.md)).

### Vulkan Loader & Headers
- **Upstream:** The Khronos Group Inc. — https://www.khronos.org/vulkan/
- **License:** `Apache-2.0`
- **Usage:** Hardware-accelerated instanced SDF GPU rendering backend.

### MoltenVK (macOS binary distributions)
- **Upstream:** The Brenwill Workshop Ltd. / Khronos Group — https://github.com/KhronosGroup/MoltenVK
- **License:** `Apache-2.0`
- **Usage:** Vulkan-to-Metal portability layer bundled in macOS `.app` / `.dmg` distributions.

### zlib
- **Upstream:** Jean-loup Gailly and Mark Adler — https://zlib.net/
- **License:** `Zlib`
- **Usage:** Decompression of built-in compressed template, journal style, and IUPAC lexicon tables.

---

## 3. Embedded Source-Tree Fonts (`resources/fonts/`)

### DejaVu Sans (`DejaVuSans.ttf`, `DejaVuSans-Bold.ttf`, `DejaVuSans-Oblique.ttf`, `DejaVuSans-BoldOblique.ttf`)
- **Upstream:** DejaVu Fonts Project (based on Bitstream Vera Fonts & Arev Fonts) — https://dejavu-fonts.github.io/
- **License:** Bitstream Vera / Arev / DejaVu Fonts License (verbatim text: [`LICENSES/DejaVu-Fonts.txt`](LICENSES/DejaVu-Fonts.txt))
- **Usage:** Embedded Latin, Greek, and chemical/mathematical symbol typography via Qt resources (`resources/jchemdraft.qrc`).

### Droid Sans Fallback (`DroidSansFallbackFull.ttf`)
- **Upstream:** Ascender Corporation / The Android Open Source Project
- **License:** `Apache-2.0` (verbatim license & copyright NOTICE: [`LICENSES/Droid-Sans-Apache-2.0-NOTICE.txt`](LICENSES/Droid-Sans-Apache-2.0-NOTICE.txt))
- **Usage:** Embedded CJK glyph fallback for Chinese, Japanese, and Korean annotations.

---

## 4. Embedded Open-Source Chemical Data Sources

### OPSIN (Open Parser for Systematic IUPAC Nomenclature)
- **Upstream:** Daniel M. Lowe, Peter T. Corbett, Peter Murray-Rust, and Robert C. Glen (University of Cambridge) — https://github.com/dan2097/opsin (v2.9.0 release: https://github.com/dan2097/opsin/releases/tag/2.9.0)
- **Copyright & License:** `Copyright 2017 Daniel Lowe`, `MIT` (verbatim text: [`LICENSES/MIT-OPSIN.txt`](LICENSES/MIT-OPSIN.txt))
- **Citation:** Lowe, D. M.; Corbett, P. T.; Murray-Rust, P.; Glen, R. C. Chemical Name to Structure: OPSIN, an Open Source Solution. *J. Chem. Inf. Model.* **2011**, *51* (3), 739–753. https://doi.org/10.1021/ci100384d
- **Usage:** `resources/iupac/builtin_iupac_lexicon.jclz` is compiled by `tools/compile_iupac_lexicon.py` from 13 MIT-licensed XML token tables extracted from official Maven Central `opsin-core-2.9.0.jar` (`SHA-256: 2158f88cf55bd81e3fa73fde25e8cb888ed6362f6374653973d8832b9a06becd`), combined with hand-authored IUPAC Blue Book (2013) retained ring mappings and common reagent aliases.

---

## 5. Optional Standalone External Program (Process-Isolated Aggregate)

### Open Babel (`obabel` command-line executable)
- **Upstream:** The Open Babel Project — https://openbabel.org/ / https://github.com/openbabel/openbabel
- **Citation:** O'Boyle, N. M.; Banck, M.; James, C. A.; Morley, C.; Vandermeersch, T.; Hutchison, G. R. Open Babel: An Open Chemical Toolbox. *J. Cheminf.* **2011**, *3*, 33. https://doi.org/10.1186/1758-2946-3-33
- **License:** `GPL-2.0-only` (verbatim text: [`LICENSES/GPL-2.0-only.txt`](LICENSES/GPL-2.0-only.txt))
- **Process Boundary:** JChemDraft **does not `#include` Open Babel headers and does not link against `libopenbabel`**. Instead, JChemDraft optionally executes an external, user-replaceable `obabel` CLI executable in a separate OS process via `QProcess` standard input/output (configured via `JCHEMDRAFT_OBABEL_BIN`, bundled directory lookup, or `PATH`) for SMILES/InChI conversion and 2D/3D coordinate layout (`--gen2d`, `--gen3d`). Native `.cdxml` and `.mol`/`.sdf` (V2000) I/O, CIP perception, ¹H NMR simulation, reaction balancing, Vulkan SDF rendering, and SVG/PDF/PNG export operate natively without invoking `obabel`.
- **Binary Release Packaging Details:**
  - **Linux & Windows packages** place the standalone `obabel` / `obabel.exe` executable and its own runtime libraries/plugins/data in a separate `tools/openbabel/` directory.
  - **macOS `.app` bundles** place the standalone `obabel` executable in `Contents/MacOS/obabel` (with bundle-relative `@executable_path` / `@rpath` load paths adjusted via `install_name_tool`), its format plugins in `Contents/Frameworks/openbabel/`, and its data files in `Contents/Resources/openbabel/`.
  - In all binary releases that include `obabel`, that standalone executable and its libraries remain separately licensed under **`GPL-2.0-only`**, and exact corresponding source archives / package manifests are published alongside each binary release (see [`SOURCE-AVAILABILITY.md`](SOURCE-AVAILABILITY.md)).
