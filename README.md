# JChemDraft

**Native Cross-Platform C++20 and Fully Instanced Vulkan SDF Editor for drawing 2D Chemical Structures, Stereochemical Conformations, and Reaction Mechanisms**

[![ChemRxiv Preprint](https://img.shields.io/badge/ChemRxiv-10.26434%2Fchemrxiv.15013510%2Fv1-2b6cb0.svg)](https://doi.org/10.26434/chemrxiv.15013510/v1)
[![Zenodo](https://zenodo.org/badge/DOI/10.5281/zenodo.24890029.svg)](https://zenodo.org/records/24890029)
[![License: GPL v3+](https://img.shields.io/badge/License-GPLv3%2B-blue.svg)](LICENSE)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C.svg)](CMakeLists.txt)
[![Platforms](https://img.shields.io/badge/Platforms-Linux%20%7C%20MacOS%20arm64%20%7C%20Windows%20x64-brightgreen.svg)](#building-from-source-and-running-tests)

[中文说明 (README_ZH.md)](README_ZH.md) | [User Manual (EN PDF)](docs/manual/JChemDraft_EN_Manual_0.9.0.pdf) | [用户手册 (中文 PDF)](docs/manual/JChemDraft_CN_Manual_0.9.0.pdf) | [Changelog](CHANGELOG.md) | [Third-Party Licenses](THIRD_PARTY_LICENSES.md) | [Source Availability](SOURCE-AVAILABILITY.md)

<p align="center">
  <img src="docs/manual/figures/main_window.png" alt="JChemDraft MacOS Main Interface" width="100%">
  <br>
  <sub><b>MacOS Main Interface</b></sub>
</p>

<p align="center">
  <img src="docs/manual/figures/structure_menu.png" alt="JChemDraft Comprehensive Feature Interface" width="93%">
  <br>
  <sub><b>Comprehensive Feature Interface</b></sub>
</p>

---

## Overview

**JChemDraft** is an open-source, native cross-platform (**Linux**, **MacOS**, and **Windows**) bilingual (English/Chinese) desktop application for drawing 2D chemical structures, stereochemical conformations, reaction mechanisms, and simulated experimental spectra.

Implemented in modern **C++20** with **Qt 6**, the software combines a multi-core parallel scene-batching pipeline (`ParallelExecutor`) with a single-draw-call instanced **Vulkan 1.2** (via MoltenVK on MacOS) Signed Distance Field (SDF) renderer, alongside a rendering-consistent Qt `QPainter` software canvas fallback (`--software-canvas`). Each chemical primitive—including bonds, stereochemical wedges, ring fills, reaction arrows, brackets, stoichiometry tables, and text glyphs—is compactly packed into a 64-byte `SdfInstance` structure and submitted in a single instanced draw call on the GPU path, paired with an anti-aliased SDF glyph atlas and adaptive GPU memory budgeting.

---

## What's New in v0.9.0

### New Features
- **Interactive Reaction Stoichiometry Table Tool (TLC Lab Palette):** Marquee-select any reaction scheme (or trigger from an existing selection) under the TLC laboratory-recording flyout to automatically generate an editable, publication-formatted (`Arial` 8.5 pt, `Reactants` | `Products`) stoichiometry table rendered natively through the Vulkan SDF instanced GPU pipeline.
- **Direction- & Thickness-Agnostic Reaction Perception:** Recognizes reaction arrows of arbitrary stroke width, style, and orientation (straight, curved, start-tip-only, `PenCurve`, retrosynthetic reversed-flow, and rotated Unicode arrow captions) while excluding resonance arrows and electron-pushing pushers; groups above/below arrow conditions uniformly on the `Reactants` side, sorts species along reaction flow, and merges adjacent opposite-charge ion pairs.
- **Built-in Chemical Reagent Abbreviation Library & Disambiguation Dialog:** Resolves ~200 common organic reagents, bases, catalysts, and solvents with explicit multi-candidate disambiguation (displaying full chemical name, Hill formula, MW, and opt-in reference density) alongside manual formula entry.
- **Global Reactive Stoichiometry Calculator & Progressive Unit Ladders:** Dynamically links `Equivalents`, `Sample Mass`, `%Weight` assay purity compensation, `Molarity`, `Density`, `Volume`, `Reactant Moles`, `Reactant Mass`, `Limiting?`, `%Completion`, `Measured Mass`, `Purity`, `Product Mass/Moles`, and `%Yield`, with automatic bounded unit scaling (`kg–g–mg`, `mol–mmol`, `L–mL–μL` with Greek `μ`) and one-click Word / Excel / ELN clipboard export.

### Improvements & Changes
- **CDXML DTD Bidirectional Interoperability Overhaul:** Eliminated all non-standard custom XML tags and attributes in favor of strict CDXML DTD compliance with monotonic XML IDs, visible `<group>` fallback geometry for stoichiometry tables, hidden persistent `<objecttag>` payloads, native `<stoichiometrygrid>` import, and strict preservation of external editor edits without compromising GPU rendering speed.
- **Complete Z=1–92 Periodic Table & Chemical Formula Parser Upgrades:** Added full lanthanide and heavy-element support (Z=1–92, e.g., `PrCl3`), exact isotopic mass parsing (`<sup>13</sup>CH4`, `¹³CH4`, `D`, `T`), monatomic metal cation charge handling (`Fe3+`, `Cu2+`, `Al3+`), hyphenated alkyl groups (`i-PrOH`, `t-BuOK`, `n-BuLi`), and accurate charged-ion implicit hydrogen counting (`Na+ Cl-` → `ClNa`).
- **SVG 1.1 Cell Clipping & Explicit White Ink Round-Trip:** Added `<clipPath>` and geometric glyph clipping to the native SVG 1.1 exporter for resized stoichiometry tables, preserved explicit white ink (`color="2"`) across CDXML round-trips, and refined `Escape`/`Enter` canvas interaction and manual table sizing stability.

---

## Key Features

- **Native Multi-Core Support and Instanced Vulkan SDF Rendering**
  - Submits chemical primitives in a single instanced draw call (64 bytes per `SdfInstance`, with a lean 512 KiB initial per-frame instance buffer and an adaptive 64-bit VRAM ceiling of at least 2 GiB accommodating over 33.5 million primitives), supporting zero-copy unified memory on integrated GPUs and buffer streaming on discrete GPUs, with automatic fallback to the `QPainter` software canvas when Vulkan is unavailable;
  - Supports headless command-line batch export (`jchemdraft in.cdxml --export out.svg|pdf|png|jpg`).
- **High-Fidelity Native ChemDraw CDXML Bidirectional Compatibility**
  - Dependency-free native bidirectional `.cdxml` parsing and serialization (note: proprietary binary `.cdx` is not supported), accurately recognizing and reconstructing:
    - **Layout, Color, and Rich-Text Fidelity:** Preserves exact physical `pt` coordinates and 3D `xyz` coordinates, multi-page canvas grids (`HeightPages`/`WidthPages`), global bond-length, line-width, and double-bond spacing parameters, `<colortable>` RGB ink colors and atom/bond highlight backgrounds, as well as `<fonttable>` font families, sizes, bold/italic styles, and `<s>` superscript/subscript rich-text runs;
    - **Atom, Group Abbreviation, and Stereolabel Fidelity:** Recognizes isotopic mass numbers, formal charges, visible `(R)/(S)` stereodescriptors and atom-numbering `<objecttag>` labels inherited across nested `<fragment>` hierarchies, common `Nickname` functional-group abbreviations (such as `Boc`, `OTs`, and `CF3`, automatically filtering hidden expansion subgraphs to prevent ghosting), multicenter coordination nodes ($\eta^n$ `MultiAttachment`), and variable attachment points (`VariableAttachment` / `ExternalConnectionPoint`);
    - **Bond, Mechanism Arrow, and Vector Shading Fidelity:** Accurately parses single, double, centered-double, triple, aromatic, and dashed partial-double bonds, solid, hashed, and hollow wedges, parallel hashes, wavy bonds, front-bold perspective double bonds, and front/back bond-crossing mask ordering; faithfully reconstructs straight, arbitrary-arc curved electron-pushing, single-electron fishhook, retrosynthetic, hollow-block, reversible equilibrium, resonance, and no-go (cross or double-slash) reaction arrows, alongside open or closed cubic Bézier curves, `Solid`/`Shaded`/`Faded` gradient fills, `<ColoredMolecularArea>` aromatic ring fills, single or paired square/round/curly brackets, and shadowed rounded-rectangle and oval frames.
- **Publication-Compliant Organic Chemistry Formatting and Reaction Mechanism Drawing**
  - Comprehensive bond and stereochemistry toolkit: single, double, triple, and aromatic bonds, as well as solid-wedge, hashed-wedge, hollow-wedge, wavy, dative, and bold bonds;
  - Curved electron-pushing arrows, single-electron fishhook arrows, retrosynthetic arrows, hollow block arrows, and reversible equilibrium arrows; ring fills and closed-pen curve shading/fading; rotatable arrows and captions; brackets, orbitals, and interactive thin-layer chromatography (TLC) plates with live $R_f$ editing;
  - The canvas panning tool (`PanCanvas`) supports single-clicking or directly dragging individual atoms or single bonds, deselecting via blank-space click or `Esc`, double-clicking to select connected fragments, and panning via blank-canvas drag or two-finger trackpad gestures.
- **Built-in Cheminformatics and Bilingual Support**
  - Native Cahn–Ingold–Prelog (CIP) `(R)/(S)/(E)/(Z)` stereodescriptor perception, rational Gaussian-elimination stoichiometry balancing, first-order ¹H NMR multiplet simulation, MIT-licensed Cambridge OPSIN 2.9.0 systematic IUPAC name-to-structure parsing compiled ahead-of-time via open-source GraalVM Community Edition into a zero-JVM native helper (`jchemdraft-opsin`, paired with a built-in C++20 lexicon fallback and reverse structure-to-IUPAC name generation), 14 journal style presets (ACS 1996, Nature, RSC, Wiley, Angewandte Chemie, Science of Synthesis, etc.), and 25 categories comprising 372 open-source 2D templates (including mathematically validated trivalent C20/C26/C60/C70 fullerene cages);
  - Built-in English/Chinese interface switching (`Edit → Settings…` / `Ctrl+,`) with embedded DejaVu Sans and Droid Sans CJK fonts.
- **More Built-in Tools**
  - 2D cleanup, 2D-projected 3D conformational torsion, perspective rotation, depth shading, stereodescriptor assignment, bond crossing masks, group abbreviation toggling, multicenter coordination, variable attachment points, elements and isotopes, peptide sequence builder, reaction balancing, retrosynthetic disconnection, interactive reaction stoichiometry table & ELN export, ¹H NMR simulation, valence checking, Kekulé toggling, structure flipping, perspective tilting, alignment and distribution, IUPAC naming, name-to-structure, structure template library, journal style presets, TLC plates, molecular orbital templates, exact-mass analysis.

---

## Format Support and Operational Boundaries

| Format | Open / Import | Save / Export | Clipboard Copy | Requires `obabel`? | Notes |
|---|---|---|---|---|---|
| **CDXML** (`.cdxml`) | Supported (GUI & CLI) | Supported (GUI) | Supported (`chemical/x-cdxml`) | No | Native bidirectional XML reader/writer supporting common ChemDraw styles, wedges, arrows, brackets, and ring shading. Binary `.cdx` is **not** supported. |
| **MDL V2000 MOL** (`.mol`) | Supported (GUI & CLI) | Supported (GUI) | Supported (text) | No (fallback only for non-V2000) | Native C++20 V2000 reader/writer preserving stereochemical wedges, `M  CHG`, `M  ISO`, and aromatic bond type `4`. |
| **MDL SDF** (`.sdf`) | Single record (GUI & CLI) | Single record (GUI) | Supported (text) | No (fallback only for non-V2000) | Imports only the first molecular record; multi-record SDF files or SD data blocks (`> <...>`) emit explicit `stderr` warnings and non-structural fields are not retained. |
| **SMILES** | Supported (paste / menu) | Supported | Supported | **Yes** | Invokes the standalone external `obabel` subprocess via `-ismi -omol --gen2d` and `-imol -ocan`. |
| **InChI / InChIKey** | — | — | Supported | **Yes** | Copy-only export generated via the standalone external `obabel` subprocess. |
| **ChemDoodle XML Styles / Templates** (`.cds`, `.cdt`) | Supported (style / template loader) | No | No | No | XML `.cds`/`.cdt` import only; generic ChemDoodle JSON is **not** supported. |
| **W3C SVG 1.1** (`.svg`) | No | Supported (GUI & CLI `--export`) | Supported | No | File export outputs exact **1:1 physical `pt`** dimensions (`width`/`height` strictly matching `viewBox` and journal bond-length presets) with text converted to `<path>` outlines by default; clipboard SVG uses a 2.4× presentation scale for direct pasting into manuscripts or slides. |
| **Multi-Page Vector PDF** (`.pdf`) | No | Supported (GUI & CLI `--export`) | No | No | Natively generated via Qt `QPdfWriter` at 72 pt/in. |
| **Raster PNG / JPG** | No | Supported (GUI & CLI, up to 1200 DPI) | Supported (4K transparent PNG) | No | Unsupported CLI `--export` extensions (e.g., `.eps`) terminate with a diagnostic error and a non-zero exit code. |

**Additional Technical Notes:**
- **Exact Mass:** Uses standard IUPAC monoisotopic atomic masses for common elements and isotopes, falling back to an approximate formula for unlisted rare isotopes.
- **CIP Stereochemistry Perception:** Ligand comparison trees are bounded to a depth of 7 layers to maintain interactive responsiveness on complex cyclic systems.
- **External `obabel` Invocation:** JChemDraft's core codebase does not include or link against `GPL-2.0-only` Open Babel. JChemDraft natively supports `.cdxml`/`.mol` drawing, editing, and SVG/PDF/PNG export; external `obabel` is invoked exclusively for SMILES/InChI conversion, 2D/3D coordinate layout, and 2D layout following nomenclature-lexicon hits.

---

## Building from Source and Running Tests

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DJCHEMDRAFT_BUILD_TESTS=ON
cmake --build build --parallel
QT_QPA_PLATFORM=offscreen ctest --test-dir build --output-on-failure -V
```

Reproducing the built-in open-source data tables and zero-JVM native OPSIN helper:

```bash
# 1. Rebuild the 14 journal presets and 25 categories (372 templates)
python3 tools/build_open_templates.py --obabel obabel

# 2. Compile MIT-licensed OPSIN 2.9.0 into a zero-JVM native executable via GraalVM Community Edition 21
python3 tools/build_opsin_native.py

# 3. Rebuild the built-in fallback IUPAC lexicon from the official Maven Central OPSIN 2.9.0 JAR (MIT)
#    SHA-256: 2158f88cf55bd81e3fa73fde25e8cb888ed6362f6374653973d8832b9a06becd
python3 tools/compile_iupac_lexicon.py --opsin-jar /path/to/opsin-core-2.9.0.jar
```

---

## References

JChemDraft builds upon or acknowledges the following open-source software projects, graphics algorithms, and IUPAC standards:

1. **OPSIN (Systematic IUPAC Name-to-Structure Parsing):** Lowe, D. M.; Corbett, P. T.; Murray-Rust, P.; Glen, R. C. Chemical Name to Structure: OPSIN, an Open Source Solution. *J. Chem. Inf. Model.* **2011**, *51* (3), 739–753. https://doi.org/10.1021/ci100384d (`MIT` License, https://github.com/dan2097/opsin)
2. **GraalVM Community Edition (Zero-JVM Ahead-of-Time Native Compilation):** Wimmer, C.; Stancu, C.; Hofer, P.; Jovanovic, V.; Wögerer, P.; Kessler, P. B.; Pliss, O.; Würthinger, T. Initialize Once, Start Fast: Application Initialization at Build Time. *Proc. ACM Program. Lang.* **2019**, *3* (OOPSLA), 184. https://doi.org/10.1145/3360610 (OpenJDK GraalVM Community Edition, https://github.com/graalvm/graalvm-ce-builds, `GPL-2.0-only WITH Classpath-exception-2.0`)
3. **Open Babel (Process-Isolated External Format and Conformer Utility):** O'Boyle, N. M.; Banck, M.; James, C. A.; Morley, C.; Vandermeersch, T.; Hutchison, G. R. Open Babel: An Open Chemical Toolbox. *J. Cheminf.* **2011**, *3*, 33. https://doi.org/10.1186/1758-2946-3-33 (standalone external `obabel` subprocess, `GPL-2.0-only`)
4. **SDF Anti-Aliased Vector and Glyph Rendering:** Green, C. Improved Alpha-Tested Magnification for Vector Textures and Special Effects. In *ACM SIGGRAPH 2007 Courses*; ACM, 2007; pp 9–18. https://doi.org/10.1145/1281500.1281665
5. **IUPAC 2D Chemical Structure and Stereochemical Graphical Standards:**
   - Brecher, J. Graphical Representation of Stereochemical Configuration (IUPAC Recommendations 2006). *Pure Appl. Chem.* **2006**, *78* (10), 1897–1970. https://doi.org/10.1351/pac200678101897
   - Brecher, J. Graphical Representation Standards for Chemical Structure Diagrams (IUPAC Recommendations 2008). *Pure Appl. Chem.* **2008**, *80* (2), 277–410. https://doi.org/10.1351/pac200880020277
6. **Cross-Platform Windowing, GPU, and Open-Source Font Infrastructure:** Qt 6 (https://www.qt.io/, `LGPL-3.0-only` / `GPL-3.0-only`), Khronos Vulkan 1.2 and MoltenVK (https://github.com/KhronosGroup/MoltenVK, `Apache-2.0`), DejaVu Fonts, and Android Droid Sans Fallback.

---

## License and Author

- **License:** **GNU General Public License v3.0 or later (`GPL-3.0-or-later`)**. Full license text is provided in [`LICENSE`](LICENSE); verbatim third-party license texts reside in [`LICENSES/`](LICENSES/); component attributions and the process-isolated `obabel` and `jchemdraft-opsin` boundaries are documented in [`THIRD_PARTY_LICENSES.md`](THIRD_PARTY_LICENSES.md); binary-release corresponding-source procedures are described in [`SOURCE-AVAILABILITY.md`](SOURCE-AVAILABILITY.md).
- **Contributing & Security:** See [`CONTRIBUTING.md`](CONTRIBUTING.md) and [`SECURITY.md`](SECURITY.md).
- **Author:** **Jimmy Chen** (Project Page: [www.hajimmy.top/jchemdraft](https://www.hajimmy.top/jchemdraft)); Preprint DOI: [10.26434/chemrxiv.15013510/v1](https://doi.org/10.26434/chemrxiv.15013510/v1); Zenodo software archive: [10.5281/zenodo.24890029](https://zenodo.org/records/24890029) (Concept DOI: [10.5281/zenodo.24877397](https://doi.org/10.5281/zenodo.24877397)); machine-readable citation metadata is provided in [`CITATION.cff`](CITATION.cff).

---

## Cite

If JChemDraft is helpful in your research, teaching, or publications, **please cite the ChemRxiv preprint first**; you may also cite the Zenodo software archive for a specific release version:

**Preferred Citation (ChemRxiv Preprint):**

```bibtex
@article{chen2026jchemdraft_preprint,
  author       = {Chen, Jingming},
  title        = {{JChemDraft: A Native Cross-Platform 2D Chemical Structure Editor with Instanced Vulkan SDF Rendering}},
  year         = {2026},
  journal      = {ChemRxiv},
  doi          = {10.26434/chemrxiv.15013510/v1},
  url          = {https://doi.org/10.26434/chemrxiv.15013510/v1}
}
```

**Software Archive Citation (Zenodo v0.9.0):**

```bibtex
@software{chen2026jchemdraft,
  author       = {Chen, Jingming},
  title        = {{JChemDraft: Native Cross-Platform C++20 and Vulkan SDF 2D Chemical Structure Editor}},
  year         = {2026},
  publisher    = {Zenodo},
  version      = {0.9.0},
  doi          = {10.5281/zenodo.24890029},
  url          = {https://zenodo.org/records/24890029}
}
```
