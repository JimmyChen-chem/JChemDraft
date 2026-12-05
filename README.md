# JChemDraft

**Native Cross-Platform C++20 & Instanced Vulkan SDF 2D Chemical Structure and Reaction Mechanism Editor**

[![License: GPL v3+](https://img.shields.io/badge/License-GPLv3%2B-blue.svg)](LICENSE)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C.svg)](CMakeLists.txt)
[![Platforms](https://img.shields.io/badge/Platforms-Linux%20%7C%20macOS%20arm64%20%7C%20Windows%20x64-brightgreen.svg)](#building-from-source)

[中文说明 (README_ZH.md)](README_ZH.md) | [User Manual (EN PDF)](docs/manual/JChemDraft_EN_Manual_0.7.0.pdf) | [用户手册 (中文 PDF)](docs/manual/JChemDraft_CN_Manual_0.7.0.pdf) | [Changelog](CHANGELOG.md) | [Third-Party Licenses](THIRD_PARTY_LICENSES.md) | [Source Availability](SOURCE-AVAILABILITY.md)

---

## Overview

**JChemDraft** is a native, open-source desktop application for drawing publication-quality 2D chemical structures, stereochemical conformations, reaction mechanisms, and experimental TLC plates on **Linux**, **macOS (Apple Silicon)**, and **Windows**.

Written in modern **C++20** with **Qt 6**, JChemDraft pairs a **multi-core scene batching pipeline** (`ParallelExecutor`) with an **instanced Vulkan 1.2 (with 1.1 fallback; MoltenVK on macOS) Signed Distance Field (SDF) renderer** and a rendering-matched Qt `QPainter` software fallback (`--software-canvas`). Chemical primitives (bonds, wedges, ring fills, reaction arrows, brackets, and SDF glyphs) are packed into a compact **64-byte `SdfInstance`** record and submitted in a single instanced draw call on the GPU path, paired with a 4096 × 4096 16-bit anti-aliased SDF glyph atlas (32 MiB uncompressed) and adaptive GPU memory budgeting.

---

## Key Features

- **Native Multi-Core + Instanced Vulkan SDF Rendering**
  - Single-draw-call instanced SDF GPU path (64 bytes per `SdfInstance`) with unified-memory vs. discrete-GPU buffer strategy and automatic `QPainter` software fallback.
  - Headless CLI batch export (`jchemdraft in.cdxml --export out.svg|pdf|png|jpg`).
- **Publication-Oriented Organic Chemistry & Mechanism Drawing**
  - Full bond and stereochemistry palette: single/double/triple/aromatic, solid/hashed/hollow/wavy/dative/bold wedges, continuous outer miter joints on bold/perspective double bonds, automatic 3D crossing-bond gaps, and aromatic ring fusion yielding canonical naphthalene (`C10H8`).
  - Curved 2e⁻ / 1e⁻ fishhook arrows, retrosynthetic, hollow block, and equilibrium arrows; solid/shaded/faded ring and closed-pen fills; rotatable arrows and captions; brackets, orbitals, and interactive TLC plates with live $R_f$ editing.
  - Smooth Hand / Pan tool (`PanCanvas`): single-click or drag any atom **or single bond** directly, click blank space or press `Esc` to clear selection, double-click to select connected fragments, or drag blank canvas / two-finger trackpad pan.
- **Built-in Cheminformatics & Bilingual UX**
  - Native Cahn–Ingold–Prelog `(R)/(S)/(E)/(Z)` stereochemistry perception, rational Gaussian-elimination reaction balancer, first-order ¹H NMR multiplet simulator, native IUPAC parser using an OPSIN-derived lexicon (MIT) + IUPAC Blue Book rules, 14 journal style presets (ACS 1996, Nature, RSC, Wiley, Angewandte Chemie, Science of Synthesis, etc.), and 25 categories totaling 372 open-source 2D templates (including mathematically verified trivalent fullerene cages C20/C26/C60/C70).
  - Bilingual English / Chinese interface (`Edit → Settings…` / `Ctrl+,`) with embedded DejaVu Sans and Droid Sans CJK fallback fonts.

---

## Format Support Matrix & Known Boundaries

| Format | Open / Import | Save / Export | Clipboard Copy | Requires `obabel`? | Notes & Current Boundaries |
|---|---|---|---|---|---|
| **CDXML** (`.cdxml`) | Yes (GUI & CLI) | Yes (GUI) | Yes (`chemical/x-cdxml`) | No | Native bidirectional XML reader/writer; supports common ChemDraw styles, wedges, arrows, brackets, highlights, and shaded rings. Binary `.cdx` is **not** supported. |
| **MDL V2000 MOL** (`.mol`) | Yes (GUI & CLI) | Yes (GUI) | Yes (text) | No (fallback only for non-V2000) | Native C++20 V2000 parser/writer preserving wedges, `M  CHG`, `M  ISO`, and aromatic bond type `4`. |
| **MDL SDF** (`.sdf`) | Single record (GUI & CLI) | Single record (GUI) | Yes (text) | No (fallback only for non-V2000) | **Boundary:** Only the first molecular record is imported; multi-record files and SD data fields (`> <...>`) emit a `stderr` warning and are not preserved. |
| **SMILES** (`.smi` / string) | Yes (`Ctrl+Shift+V` / menu) | Yes (export/copy) | Yes | **Yes** | Via external `obabel -ismi -omol --gen2d` / `-imol -ocan`. |
| **InChI / InChIKey** | — | — | Yes (Copy) | **Yes** | Copy-only via external `obabel -imol -oinchi` / `-oinchikey`. |
| **ChemDoodle XML styles/templates** (`.cds`, `.cdt`) | Yes (style/template loader) | No | No | No | XML `.cds`/`.cdt` import only; generic ChemDoodle JSON is **not** supported. |
| **W3C SVG 1.1** (`.svg`) | No | Yes (GUI & CLI `--export`) | Yes | No | File export writes exact **1:1 physical `pt`** (`width`/`height` matching `viewBox` and journal presets); text is outlined as `<path>` geometry for cross-platform typography invariance. Clipboard SVG uses 2.4× presentation scale for slide pasting. |
| **Multi-Page PDF** (`.pdf`) | No | Yes (GUI & CLI `--export`) | No | No | Generated natively via Qt `QPdfWriter` at 72 pt/in. |
| **Raster PNG / JPG** (`.png`, `.jpg`) | No | Yes (GUI & CLI `--export`, up to 1200 DPI) | Yes (4K transparent PNG) | No | Unsupported CLI `--export` extensions (e.g. `.eps`) are rejected with a non-zero exit code. |

**Additional computational boundaries:**
- **Exact mass:** Uses standard IUPAC monoisotopic masses for common elements/isotopes and falls back to an approximate integer/mass formula for unlisted exotic isotopes.
- **CIP `(R)/(S)` perception:** Uses a bounded 7-level ligand comparison tree for interactive responsiveness on cyclic/complex graphs.
- **IUPAC Name-to-Structure:** Direct lexicon lookups that return SMILES and 2D coordinate layout require `obabel` for `--gen2d` layout; without `obabel`, native `.cdxml`/`.mol` drawing, editing, and vector/raster export remain fully functional.

---

## Building from Source

### Prerequisites

- C++20 compiler (GCC 12+, Clang 16+, Apple Clang, or MinGW-w64)
- CMake ≥ 3.22, Ninja (recommended)
- Qt 6 (`Core`, `Gui`, `Widgets`, `Svg`, `PrintSupport`, `Test`, and `qsb` shader baker)
- Vulkan headers / loader (`libvulkan`) and `zlib`
- *(Optional runtime tool)* Open Babel CLI (`obabel`) on `PATH` or via `JCHEMDRAFT_OBABEL_BIN`. Required for SMILES/InChI conversion, 2D/3D coordinate layout, and the full 13-suite regression test executable.

### Build & Run Tests (Linux / macOS)

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DJCHEMDRAFT_BUILD_TESTS=ON
cmake --build build --parallel
QT_QPA_PLATFORM=offscreen ctest --test-dir build --output-on-failure -V
```

Launch the GUI or CLI:

```bash
./build/jchemdraft
./build/jchemdraft --software-canvas
./build/jchemdraft --probe-gpu
./build/jchemdraft docs/manual/structure.cdxml --export out.svg
```

### Reproducing Built-In Data Tables

Both compressed data tables in `resources/` are deterministically reproducible from public open-source inputs:

```bash
# 1. Built-in 14 journal presets + 25 categories / 372 templates
#    Verified uncompressed JSON SHA-256: d3b01761675467b29b3d2fc8cf3051c200114a4899aaf014441c76d70e55b45d
python3 tools/build_open_templates.py --obabel obabel

# 2. Built-in IUPAC lexicon from official Maven Central OPSIN 2.9.0 (MIT)
#    Official JAR: https://repo1.maven.org/maven2/uk/ac/cam/ch/opsin/opsin-core/2.9.0/opsin-core-2.9.0.jar
#    Expected JAR SHA-256: 2158f88cf55bd81e3fa73fde25e8cb888ed6362f6374653973d8832b9a06becd
#    Verified uncompressed JSON SHA-256: f174b4023da2511626b32ebb75381bcf5d640e071ab64225f5e53f923e225ac7
python3 tools/compile_iupac_lexicon.py --opsin-jar /path/to/opsin-core-2.9.0.jar
```

---

## Packaging Release Bundles

Self-contained packaging scripts live in `packaging/` (see [`SOURCE-AVAILABILITY.md`](SOURCE-AVAILABILITY.md) for binary distribution source-compliance obligations):

- **Linux (`x86_64`):** `python3 packaging/build_linux.py` → `dist/JChemDraft-<ver>-Linux-x86_64.tar.gz` (note: check the reported `glibc >= ...` floor printed at build time)
- **macOS (`arm64`):** `python3 packaging/build_macos_native.py` → `dist/JChemDraft-<ver>-macOS-arm64.dmg` (ad-hoc signed; see script header for `micromamba` env setup)
- **Windows (`x86_64` cross-build):** `python3 packaging/build_windows.py --test` → `dist/JChemDraft-<ver>-Windows-x86_64-Setup.exe` (unsigned unless a signing key is configured locally)

---

## License, Contributing & Citation

- **License:** **GNU General Public License v3.0 or later (`GPL-3.0-or-later`)** — see [`LICENSE`](LICENSE), [`LICENSES/`](LICENSES/), [`THIRD_PARTY_LICENSES.md`](THIRD_PARTY_LICENSES.md), and [`SOURCE-AVAILABILITY.md`](SOURCE-AVAILABILITY.md).
- **Contributing & Security:** See [`CONTRIBUTING.md`](CONTRIBUTING.md) and [`SECURITY.md`](SECURITY.md).
- **Author & Citation:** **Jimmy Chen** ([https://www.hajimmy.top/](https://www.hajimmy.top/)) — machine-readable metadata in [`CITATION.cff`](CITATION.cff).
