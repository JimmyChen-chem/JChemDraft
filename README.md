# JChemDraft

**Native Cross-Platform C++20 and Fully Instanced Vulkan SDF Editor for drawing 2D Chemical Structures, Stereochemical Conformations, and Reaction Mechanisms**

[![DOI](https://zenodo.org/badge/DOI/10.5281/zenodo.24877397.svg)](https://doi.org/10.5281/zenodo.24877397)
[![License: GPL v3+](https://img.shields.io/badge/License-GPLv3%2B-blue.svg)](LICENSE)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C.svg)](CMakeLists.txt)
[![Platforms](https://img.shields.io/badge/Platforms-Linux%20%7C%20macOS%20arm64%20%7C%20Windows%20x64-brightgreen.svg)](#building-from-source-and-running-tests)

[中文说明 (README_ZH.md)](README_ZH.md) | [User Manual (EN PDF)](docs/manual/JChemDraft_EN_Manual_0.7.0.pdf) | [用户手册 (中文 PDF)](docs/manual/JChemDraft_CN_Manual_0.7.0.pdf) | [Changelog](CHANGELOG.md) | [Third-Party Licenses](THIRD_PARTY_LICENSES.md) | [Source Availability](SOURCE-AVAILABILITY.md)

---

## Overview

**JChemDraft** is an open-source, native cross-platform (**Linux**, **macOS Apple Silicon**, and **Windows**) bilingual (English/Chinese) desktop application for authoring 2D chemical structures, stereochemical conformations, reaction mechanisms, and simulated experimental spectra.

Implemented in modern **C++20** with **Qt 6**, the software combines a multi-core parallel scene-batching pipeline (`ParallelExecutor`) with a single-draw-call instanced **Vulkan 1.2** (via MoltenVK on macOS) Signed Distance Field (SDF) renderer, alongside a rendering-consistent Qt `QPainter` software canvas fallback (`--software-canvas`). Each chemical primitive—including bonds, stereochemical wedges, ring fills, reaction arrows, brackets, and text glyphs—is compactly packed into a 64-byte `SdfInstance` structure and submitted in a single instanced draw call on the GPU path, paired with an anti-aliased SDF glyph atlas and adaptive GPU memory budgeting.

---

## Key Features

- **Native Multi-Core Processing and Instanced Vulkan SDF Rendering**
  - Submits chemical primitives in a single instanced draw call (64 bytes per `SdfInstance`), supporting zero-copy unified memory on integrated GPUs and buffer streaming on discrete GPUs, with automatic fallback to the `QPainter` software canvas when Vulkan is unavailable.
  - Supports headless command-line batch export (`jchemdraft in.cdxml --export out.svg|pdf|png|jpg`).
- **Publication-Compliant Organic Chemistry Formatting and Reaction Mechanism Drawing**
  - Comprehensive bond and stereochemistry toolkit: single, double, triple, and aromatic bonds, as well as solid-wedge, hashed-wedge, hollow-wedge, wavy, dative, and bold bonds.
  - Curved electron-pushing arrows, single-electron fishhook arrows, retrosynthetic arrows, hollow block arrows, and reversible equilibrium arrows; ring fills and closed-pen curve shading/fading; rotatable arrows and captions; brackets, orbitals, and interactive thin-layer chromatography (TLC) plates with live $R_f$ editing.
  - The canvas panning tool (`PanCanvas`) supports single-clicking or directly dragging individual atoms or single bonds, deselecting via blank-space click or `Esc`, double-clicking to select connected fragments, and panning via blank-canvas drag or two-finger trackpad gestures.
- **Built-in Cheminformatics and Bilingual Support**
  - Native Cahn–Ingold–Prelog (CIP) `(R)/(S)/(E)/(Z)` stereodescriptor perception, rational Gaussian-elimination stoichiometry balancing, first-order ¹H NMR multiplet simulation, a native nomenclature parser built on an MIT-licensed OPSIN 2.9.0 lexicon and IUPAC rules, 14 journal style presets (ACS 1996, Nature, RSC, Wiley, Angewandte Chemie, Science of Synthesis, etc.), and 25 categories comprising 372 open-source 2D templates (including mathematically validated trivalent C20/C26/C60/C70 fullerene cages).
  - Built-in English/Chinese interface switching (`Edit → Settings…` / `Ctrl+,`) with embedded DejaVu Sans and Droid Sans CJK fonts.

---

## Format Support and Operational Boundaries

| Format | Open / Import | Save / Export | Clipboard Copy | Requires `obabel`? | Notes |
|---|---|---|---|---|---|
| **CDXML** (`.cdxml`) | Supported (GUI & CLI) | Supported (GUI) | Supported (`chemical/x-cdxml`) | No | Native bidirectional XML reader/writer supporting common ChemDraw styles, wedges, arrows, brackets, and ring shading. Binary `.cdx` is **not** supported. |
| **MDL V2000 MOL** (`.mol`) | Supported (GUI & CLI) | Supported (GUI) | Supported (text) | No (fallback only for non-V2000) | Native C++20 V2000 reader/writer preserving stereochemical wedges, `M  CHG`, `M  ISO`, and aromatic bond type `4`. |
| **MDL SDF** (`.sdf`) | Single record (GUI & CLI) | Single record (GUI) | Supported (text) | No (fallback only for non-V2000) | Imports only the first molecular record; multi-record SDF files or SD data blocks (`> <...>`) emit explicit `stderr` warnings and non-structural fields are not retained. |
| **SMILES** | Supported (paste / menu) | Supported | Supported | **Yes** | Invokes the standalone external `obabel` subprocess via `-ismi -omol --gen2d` and `-imol -ocan`. |
| **InChI / InChIKey** | — | — | Supported (copy) | **Yes** | Copy-only export generated via the standalone external `obabel` subprocess. |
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

Reproducing the built-in open-source data tables:

```bash
# 1. Rebuild the 14 journal presets and 25 categories (372 templates)
python3 tools/build_open_templates.py --obabel obabel

# 2. Rebuild the IUPAC lexicon from the official Maven Central OPSIN 2.9.0 JAR (MIT)
#    SHA-256: 2158f88cf55bd81e3fa73fde25e8cb888ed6362f6374653973d8832b9a06becd
python3 tools/compile_iupac_lexicon.py --opsin-jar /path/to/opsin-core-2.9.0.jar
```

---

## License and Author

- **License:** **GNU General Public License v3.0 or later (`GPL-3.0-or-later`)**. Full license text is provided in [`LICENSE`](LICENSE); verbatim third-party license texts reside in [`LICENSES/`](LICENSES/); component attributions and the process-isolated `obabel` boundary are documented in [`THIRD_PARTY_LICENSES.md`](THIRD_PARTY_LICENSES.md); binary-release corresponding-source procedures are described in [`SOURCE-AVAILABILITY.md`](SOURCE-AVAILABILITY.md).
- **Contributing & Security:** See [`CONTRIBUTING.md`](CONTRIBUTING.md) and [`SECURITY.md`](SECURITY.md).
- **Author:** **Jimmy Chen** (Project Page: [www.hajimmy.top/jchemdraft](https://www.hajimmy.top/jchemdraft)); archival DOI: [10.5281/zenodo.24877397](https://doi.org/10.5281/zenodo.24877397); machine-readable citation metadata is provided in [`CITATION.cff`](CITATION.cff).
