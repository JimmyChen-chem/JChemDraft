# JChemDraft

**Native Cross-Platform C++20 and Vulkan 1.2 Suite for 2D Chemical Structure Drawing, 3D Quantum Chemistry Modeling, GPU Orbital/ESP Visualization, and Spectroscopy**

[![ChemRxiv Preprint](https://img.shields.io/badge/ChemRxiv-10.26434%2Fchemrxiv.15013510%2Fv2-2b6cb0.svg)](https://doi.org/10.26434/chemrxiv.15013510/v2)
[![Zenodo](https://zenodo.org/badge/DOI/10.5281/zenodo.25634958.svg)](https://doi.org/10.5281/zenodo.25634958)
[![License: GPL v3+](https://img.shields.io/badge/License-GPLv3%2B-blue.svg)](LICENSE)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C.svg)](CMakeLists.txt)
[![Platforms](https://img.shields.io/badge/Platforms-Linux%20%7C%20MacOS%20arm64%20%7C%20Windows%20x64-brightgreen.svg)](#building-from-source-and-running-tests)

[中文说明 (README_ZH.md)](README_ZH.md) | [User Manual (EN PDF)](docs/manual/JChemDraft_EN_Manual_2.0.1.pdf) | [User Manual (EN MD)](docs/manual/JChemDraft_EN_Manual_2.0.1.md) | [用户手册 (中文 PDF)](docs/manual/JChemDraft_CN_Manual_2.0.1.pdf) | [用户手册 (中文 MD)](docs/manual/JChemDraft_CN_Manual_2.0.1.md) | [Changelog](CHANGELOG.md) | [Third-Party Licenses](THIRD_PARTY_LICENSES.md) | [Source Availability](SOURCE-AVAILABILITY.md)

<p align="center">
  <img src="docs/manual/figures/main_window.png" alt="JChemDraft 2.0 MacOS Main Interface" width="100%">
  <br>
  <sub><b>MacOS Main Interface (v2.0.1 — 2D Canvas with Direct 3D Lab &amp; Quantum Workbench Launch)</b></sub>
</p>

<p align="center">
  <img src="docs/manual/figures/feature_overview.png" alt="JChemDraft 2.0 2D Interface and Feature Overview" width="100%">
  <br>
  <sub><b>2D Interface &amp; Feature Overview</b></sub>
</p>

<p align="center">
  <img src="docs/manual/figures/feature_overview_3d.png" alt="JChemDraft 2.0 3D Quantum Workbench and VMD GPU Rendering Overview" width="100%">
  <br>
  <sub><b>3D Quantum Chemistry Workbench &amp; VMD GPU Rendering Overview</b></sub>
</p>

---

## Overview

**JChemDraft** is an open-source, native cross-platform (**Linux**, **MacOS**, and **Windows**) bilingual (English/Chinese) desktop environment unifying publication-grade **2D chemical structure and reaction-mechanism drawing** with a full-stack **3D quantum chemistry modeling, Vulkan GPU orbital/ESP visualization, and spectroscopy workbench**.

Implemented in modern **C++20** with **Qt 6**, JChemDraft pairs a multi-core parallel execution pipeline (`ParallelExecutor`) with two dedicated **Vulkan 1.2** GPU engines (via MoltenVK on MacOS, with automatic multi-core CPU/software fallbacks):
1. **2D Instanced Vulkan SDF Vector Canvas:** Packs bonds, stereochemical wedges, ring fills, curved arrows, brackets, stoichiometry tables, embedded images, and anti-aliased SDF glyphs into compact 64-byte `SdfInstance` records submitted in a single instanced draw call;
2. **3D Quantum Chemistry & Orbital Workbench:** Combines analytical ray-cast sphere/cylinder impostors with hardware Vulkan 1.2 compute shaders (`orbital_grid.comp`, `esp_surface.comp`) for real-time Molecular Orbital (MO), Electron Density, Multi-Shell Electron Cloud, and Electrostatic Potential (ESP) isosurfaces, unrestricted 3D fragment/coordination building, editable Cartesian & Internal (`Z-Matrix`) coordinates, Gaussian 16 (`.gjf`) and ORCA 6 (`.inp`) input generation, Opt/IRC/PES/Freq trajectory playback, and FWHM-adjustable IR/UV-Vis/ECD spectroscopy.

---

## What's New in v2.0.1

- **Accurate Formal-Charge & Radical Binding for 2D `⊕` / `⊖` / `•` Graphical Symbols Across SMILES, V2000, CDXML, and 2D→3D:** Floating (`attachedAtomId == 0`) and atom-attached (`attachedAtomId != 0`) circled/plain charge symbols (`⊕`, `⊖`, `+`, `−`), radical dots (`•`), carbenes (`:`), and radical ions (`•+`, `•−`) are now bound directly to effective atomic formal charge and radical electron count across implicit-hydrogen valence calculation, SMILES/InChI export (`[C+]`, `[O-]`, `[OH+]`, `[CH3]`), MDL V2000 `.mol` `M  CHG` & `M  RAD` (`1`/`2`/`3`) round-trip, condensed group expansion (`-COO⊖`, `-CO2⊖`, `-SO3⊖`, `-NMe2⊕`), external CDXML `<graphic GraphicType="Symbol">` / `<represent attribute="Charge|Radical"/>` import (with caption & reaction-`+` disambiguation), molecular formula/mass & reaction balancing, IUPAC naming, and 1-click 2D→3D conversion (preserving exact closed-shell electron counts, net charge, spin multiplicity parity, and 2D visual symbols).

---

## What's New in v2.0.0

<p align="center">
  <img src="docs/manual/figures/feature_overview_toolbox_3d.png" alt="JChemDraft 2.0 Auto-Sinking 3D Modeling Toolbox and Visual Coordination Fragments" width="100%">
  <br>
  <sub><b>Auto-Sinking 3D Modeling Toolbox, Adaptive Periodic Table, Visual Coordination Strip &amp; Golden Link-Point Preview</b></sub>
</p>

### 3D Quantum Chemistry Modeling, GPU Orbital & Spectroscopy Workbench
- **1-Click 2D-to-3D Stereochemical Launching (`Ctrl+Shift+3` / `⌘⇧3` or Left-Toolbar `3D Lab` Button):** Select any 2D molecule (or convert the whole canvas) into a dedicated 3D workbench window while preserving `(R)/(S)` wedge configurations and `(E)/(Z)` double-bond stereochemistry via analytical UFF optimization, automatically capping severed subgraph bonds with hydrogens.
- **Main-Viewport-First UI, Auto-Sinking Peer Tool Windows (`Pin on Top`), Full 3D Adaptive Resizing & Unified `4×4` Icon Modeling Toolbox:** Dedicates **100% of the central window** to the 3D modeling viewport beneath a compact, two-row adaptive header bar with quick-access mode buttons (`Inquire`, `Build`, `Lasso`, `Delete`) and zero toolbar `»` overflow glitches even down to 580 px width. Every secondary 3D tool window (Modeling Toolbox, Render & Material Studio, Coordinate Editor, Orbital/ESP Window, Curves/Spectra Window) runs as an independent top-level peer that **automatically sinks behind the main 3D window** when you click back to the canvas—each with a per-window **`Pin on Top`** toggle (default off)—and scales/resizes adaptively across every dialog just like the 2D `MainWindow`:
  - **Unified `4×4` Rounded-Square Icon 3D Modeling & SmartSlide Toolbox:** Integrates all 16 core actions (`Inquire`, **`Lasso +` (`L`)**, **`Lasso −` (`Shift+L`)**, **`All / Clear` (`⌘A`/`Esc`)**, `Elements`, `Fragments`, `Bond/Order`, `Angle/Dihed`, `Add H`, `Strip H`, `Ghost Bq`, `Delete`, `UFF Clean`, `Symmetry`, `Cluster`, `XYZ/Z-Mat`) and a quick bulk-selection strip (`Select All`, `Invert`, `Clear`, `Delete Sel`) into one palette switching smoothly across the adaptive `Z=1–118` Periodic Table (highlighted active element + clickable **visual coordination-geometry fragment strip** + **Common Valences** card + golden **Link-Point** 3D preview), Rings/R-Groups library, **SmartSlide** live bond/angle/dihedral/bond-order (`0.0–3.0`) sliders, and Hydrogen & **NICS(0) / NICS(1) / NICS($d$) / BSSE `Bq`** actions.
  - **VMD-Style Vulkan 1.2 GPU Rendering, `CPK` / `Lines` & Live Material Studio:** Hardware Vulkan 1.2 sphere, cylinder, and mesh shaders provide **`CPK`**, **`Lines`**, **`Ball & Stick`**, **`Licorice`**, **`VDW Space-Filling`**, and **`Backbone Tube`** display modes with live **`Sphere Scale`**, **`Bond Radius`**, **`Multiple Bonds`**, **`Show H`**, and **`Show H-Bonds`** controls; 5 coloring methods (**`Element (CPK)`**, **`VMD Classic` (cyan carbon)**, **`Partial Charge`**, **`Atom Index`**, **`Fragment`**); and **13 GPU surface materials** (`AOChalky`, `AOShiny`, `AOEdgy`, `Opaque`, `Glossy`, `HardPlastic`, `BrushedMetal`, `MetallicPastel`, `Edgy`, `EdgyShiny`, `Goodsell`, `Glass`, `Custom`) with real-time `Ambient / Diffuse / Specular / Shininess / Metallic / Outline / Opacity` sliders, analytical GPU steric Ambient Occlusion (AO), Fresnel angle-modulated Glass translucency with unified back-to-front depth sorting, Depth Cueing Fog, and interactive key-light azimuth/elevation controls.
  - **Exact Depth-Prioritized Picking, Displayed-Frame Interaction, Right-Click Atom Labels (`C` / `(7,C)`) & `Settings → Color`:** Picking, deletion, and lasso selection operate directly on the displayed trajectory or vibrational normal-mode frame with exact rendered-stick multiple-bond geometry, inside-VDW exit-hit support, and depth-prioritized atom vs. bond arbitration. Right-click anywhere in the 3D viewport to toggle global element symbols (`C`) or 1-based file atom serial indices (`(7,C)`), and customize label text color, high-contrast halo outline, font size, and per-element 3D rendering colors (`Z=1–118`, `Bq`, `X`) under `Settings → Color` (`⌘,` / `Ctrl+,` or 3D header `Colors…`).
  - **Camera View vs. Real `Option/Alt` 3D Coordinate Editing & Live `XYZ` / `Z-Matrix` Editor:** Clearly separates camera orbit/pan/zoom from `Option/Alt`-modified real 3D coordinate rotation, plane translation, and depth shift on selected atoms (including lasso-selected subsets) or fragments, paired with an editable **Cartesian `XYZ` & Internal `Z-Matrix` Coordinate Inspector** (exact in-frame NeRF reconstruction, `Center at Origin`, `Align Principal Axes`, and `Bake Camera View into Real XYZ`). Metadata-only undo/redo (isotopes, fragment IDs, freeze flags) preserves attached wavefunctions, ESP cubes, and orbital surfaces.
- **Vulkan 1.2 Compute-Shader MO / Density / ESP Surfaces & Plugin Wavefunction Loader:** Hardware compute-shader evaluation of Cartesian and pure spherical (`5D`/`7F`/`9G`) shells for MOs ($\alpha/\beta$, HOMO/LUMO), Total/Spin Density, Multi-Shell Cloud, and Boys-function ESP-mapped surfaces; built-in instant Extended Hückel (EHT) preview, optional `xtb` (`GFN2-xTB`/`GFN-FF`) runner, and plugin loaders for `.fchk`/`.fch`, `.molden`/`.molden.input`, `.cub`/`.cube`, and `.chk`/`.gbw` (via local `formchk`/`orca_2mkl`) with Kabsch $SO(3)$ structure-first attachment.
- **Editable Gaussian 16 (`.gjf`) & ORCA 6 (`.inp`) Input Generator & Real-World Output I/O:** Generates and parses both **Cartesian `XYZ`** and **Internal `Z-Matrix`** (`* gzmt`) inputs with isotopes, multi-fragment `Fragment=k` charge/spin pairs, frozen atoms, `ModRedundant`/`%geom` constraints and scans, automatic `GenECP`/`def2-ECP`, and live editable route/script text; loads Gaussian/ORCA `.out`/`.log`, `Z-Matrix orientation:`, `QST2/QST3`, rigid/relaxed PES scans, IRC paths, and `.hess` files.
- **Full Opt / IRC / PES / Freq Trajectory Player, Autonomous Dipole `μ` Toggle & FWHM Spectroscopy:** Forward (`1→N`), Reverse (`N→1`), and Bounce (`1↔N`) playback with Loop, `1–120 FPS`, `1–50` frame stride, interactive scrubbing, and undoable **Adopt Frame**; user-controlled **`Dipole μ`** visibility toggle (default off); live isotope Eckart Hessian recomputation, imaginary-mode TS displacement nudging, and FWHM-adjustable **IR**, **UV-Vis**, and **ECD** spectra with CSV/PNG export.

*(For earlier v1.x and v0.x release history, see [`CHANGELOG.md`](CHANGELOG.md).)*

---

## Key Features

- **Native Multi-Core Support and Instanced Vulkan SDF Rendering**
  - Submits 2D chemical primitives in a single instanced draw call (64 bytes per `SdfInstance`, with a lean 512 KiB initial per-frame instance buffer and an adaptive 64-bit VRAM ceiling of at least 2 GiB accommodating over 33.5 million primitives), supporting zero-copy unified memory on integrated GPUs and buffer streaming on discrete GPUs, with automatic fallback to the `QPainter` software canvas when Vulkan is unavailable;
  - Supports headless command-line batch export (`jchemdraft in.cdxml --export out.svg|pdf|png|jpg`).
- **High-Fidelity Strict ChemDraw CDXML Bidirectional Interoperability**
  - Dependency-free native bidirectional `.cdxml` parsing and strict DTD serialization (proprietary binary `.cdx` is not supported), faithfully preserving:
    - **Layout, Color, and Rich-Text Reflow:** Exact physical `pt` and 3D `xyz` coordinates, multi-page grids (`HeightPages`/`WidthPages`), global bond-length/line-width/spacing presets, `<colortable>` ink & highlight colors, `<fonttable>` rich-text runs, and `<t WordWrapWidth="..." LineStarts="...">` text-box word-wrap reflow;
    - **Atoms, Symbols, Group Abbreviations & Stereochemistry:** Isotopes, formal charges, editable auto-added hydrogens (`NumHydrogens`), element-aware charge/radical/lone-pair targeting on multi-element labels (`HI3`, `COOH` ↔ `HOOC`), visible `(R)/(S)` stereolabels and `<objecttag>` atom numbers, collapsed `Nickname` functional groups (`Boc`, `OTs`, `CF3`), multicenter coordination nodes ($\eta^n$ `MultiAttachment`), and variable attachment points;
    - **Bonds, Mechanism Arrows & Vector Shading:** Single, double, centered-double, triple, aromatic, and dashed partial-double bonds, solid/hashed/hollow wedges, parallel hashes, wavy bonds, front-bold perspective double bonds, bond-crossing masks, all straight/arc/curved/fishhook/retrosynthetic/hollow-block/equilibrium/resonance/no-go reaction arrows, closed cubic Bézier `Solid`/`Shaded`/`Faded` fills, `<ColoredMolecularArea>` ring fills, square/round/curly brackets, shadowed frames, embedded images (`<embeddedobject>`), and stoichiometry tables.
- **Publication-Grade Organic Chemistry Drawing, Mechanism Arrows & On-Canvas Editing**
  - Expanded `3×6` Arrows & Atom Mapping palette featuring clockwise and counter-clockwise `90°`/`120°`/`180°`/`270°` circular arcs with **interactive midpoint curvature handles** (hold `Shift` to snap), CW/CCW `1e⁻` radical (`•`) and `2e⁻` lone-pair (`••`) pushers, smooth drag finish, and instant single-click blank-canvas release;
  - **Text Box Word-Wrap Reflow** on both canvas-selected boxes and the live inline editor (without changing font size, keeping opposite-edge pinning when rotated), **element-aware multi-element charge/symbol targeting**, **editable auto-added hydrogens** (e.g., `BrH → Br`, `OH → O`, `NH2 → NH`), and **universal horizontal/vertical mirror flip** (`Ctrl+Shift+H` / `Ctrl+Shift+V`) covering structures, arrows, curves, orbitals, brackets, TLC plates, stoichiometry tables, and rotated images;
  - **Drag-and-Drop GPU Embedded Image Editing & Seamless Clipboard Interop:** Drag or insert PNG/JPG/BMP/GIF/SVG/TIFF images with Vulkan GPU rendering, rotation (`Shift` 15° snap), proportional scaling, free 4-edge stretching, and on-canvas interactive cropping; copy/paste editable chemistry across windows and external tools (CDXML / MDL / native MacOS Cocoa clipboard) with PNG `iTXt` and SVG `<metadata>` double-click recovery;
  - **Interactive Lab Recording & Multi-Page Ergonomics:** Interactive thin-layer chromatography (**TLC**) plates with live $R_f$ editing, GPU-accelerated **Interactive Reaction Stoichiometry Tables** (direction-agnostic arrow perception, ~200-entry reagent abbreviation library, reactive equivalents/mass/purity/density/volume calculator, Word/Excel/ELN export), `+`/`- Right` & `+`/`- Below` multi-page management (up to 100 pages), synchronized bidirectional scrollbars, and a configurable GitHub Releases update checker.
- **Built-In Cheminformatics, Naming & Bilingual Support**
  - Native Cahn–Ingold–Prelog (CIP) `(R)/(S)/(E)/(Z)` stereodescriptor perception, rational Gaussian-elimination reaction balancing, first-order ¹H NMR multiplet simulation, exact mass & elemental analysis (`Z=1–92` + isotopes), MIT-licensed Cambridge OPSIN 2.9.0 systematic IUPAC name-to-structure parsing compiled ahead-of-time via open-source GraalVM Community Edition into a zero-JVM native helper (`jchemdraft-opsin`, paired with a C++20 lexicon fallback and reverse `Ctrl+N` structure-to-IUPAC naming), 14 journal style presets (ACS 1996, Nature, RSC, Wiley, Angewandte Chemie, Science of Synthesis, etc.), and 25 categories comprising 372 open-source 2D templates (including trivalent C20/C26/C60/C70 fullerene cages);
  - Built-in English/Chinese interface switching (`Edit → Settings…` / `Ctrl+,`) with embedded DejaVu Sans and Droid Sans CJK fonts.

<p align="center">
  <img src="docs/manual/figures/structure_menu.png" alt="JChemDraft 2.0 Structure Menu and Cheminformatics Suite" width="80%">
  <br>
  <sub><b>Structure Menu — Built-In Cheminformatics, Reaction Tools &amp; Direct 3D Quantum Workbench Entry</b></sub>
</p>

---

## Format Support and Operational Boundaries

| Format | Open / Import | Save / Export | Clipboard Copy | Requires `obabel`? | Notes |
|---|---|---|---|---|---|
| **CDXML** (`.cdxml`) | Supported (GUI & CLI) | Supported (GUI) | Supported (`chemical/x-cdxml`) | No | Native bidirectional XML reader/writer supporting common ChemDraw styles, wedges, arrows, brackets, ring shading, images, and stoichiometry tables. Binary `.cdx` is **not** supported. |
| **MDL V2000 MOL** (`.mol`) | Supported (GUI & CLI) | Supported (GUI) | Supported (text) | No (fallback only for non-V2000) | Native C++20 V2000 reader/writer preserving stereochemical wedges, `M  CHG`, `M  RAD`, `M  ISO`, and aromatic bond type `4`. |
| **MDL SDF** (`.sdf`) | Single record (GUI & CLI) | Single record (GUI) | Supported (text) | No (fallback only for non-V2000) | Imports only the first molecular record; multi-record SDF files or SD data blocks (`> <...>`) emit explicit `stderr` warnings and non-structural fields are not retained. |
| **SMILES** | Supported (paste / menu) | Supported | Supported | **Yes** | Invokes the standalone external `obabel` subprocess via `-ismi -omol --gen2d` and `-imol -ocan`. |
| **InChI / InChIKey** | — | — | Supported | **Yes** | Copy-only export generated via the standalone external `obabel` subprocess. |
| **ChemDoodle XML Styles / Templates** (`.cds`, `.cdt`) | Supported (style / template loader) | No | No | No | XML `.cds`/`.cdt` import only; generic ChemDoodle JSON is **not** supported. |
| **W3C SVG 1.1** (`.svg`) | No | Supported (GUI & CLI `--export`) | Supported | No | File export outputs exact **1:1 physical `pt`** dimensions (`width`/`height` strictly matching `viewBox` and journal bond-length presets) with text converted to `<path>` outlines by default; clipboard SVG uses a 2.4× presentation scale for direct pasting into manuscripts or slides. |
| **Multi-Page Vector PDF** (`.pdf`) | No | Supported (GUI & CLI `--export`) | No | No | Natively generated via Qt `QPdfWriter` at 72 pt/in. |
| **Raster PNG / JPG** | No | Supported (GUI & CLI, up to 1200 DPI) | Supported (4K transparent PNG) | No | Unsupported CLI `--export` extensions (e.g., `.eps`) terminate with a diagnostic error and a non-zero exit code. |
| **Gaussian Input** (`.gjf`, `.com`) | Supported (3D Workbench) | Supported (Cartesian `XYZ` & symbolic `Z-Matrix`) | Supported (live text) | No | Supports `Bq` / `El-Bq` / `X`, `Iso=`, `Fragment=k`, `-1` freeze flags, `ModRedundant` constraints/scans, `GenECP`, `geom=connectivity`, symbolic variables, and `QST2`/`QST3`. |
| **ORCA Input** (`.inp`) | Supported (`* xyz` & `* gzmt`) | Supported (`* xyz` & `* gzmt`) | Supported (live text) | No | Supports `DA` / `El:`, `Sym(frag)`, `M = <mass>`, `%pal`, per-core `%maxcore`, `%geom` 0-based constraints/scans, and `def2-ECP`. |
| **Gaussian / ORCA Outputs & Trajectories** (`.out`, `.log`, `.xyz`, `.hess`) | Supported (3D Workbench) | `.xyz` export | — | No | Parses Opt (4-criterion convergence), rigid/relaxed PES Scan, IRC, vibrational modes, analytical `.hess`, Mulliken charges, dipole vector, and TD-DFT UV-Vis/ECD states. |
| **Wavefunction & Volumetric Files** (`.fchk`, `.fch`, `.molden`, `.molden.input`, `.cub`, `.cube`, `.chk`, `.gbw`) | Supported (Plugin Architecture) | — | — | No | Native C++20 readers for `.fchk`, `.molden`, and `.cube`; binary `.chk` and `.gbw` automatically invoke local `formchk` or version-matched `orca_2mkl` when installed. |

**Additional Technical Notes:**
- **Exact Mass:** Uses standard IUPAC monoisotopic atomic masses for common elements and isotopes, falling back to an approximate formula for unlisted rare isotopes.
- **CIP Stereochemistry Perception:** Ligand comparison trees are bounded to a depth of 7 layers to maintain interactive responsiveness on complex cyclic systems.
- **External `obabel` Invocation:** JChemDraft's core codebase does not include or link against `GPL-2.0-only` Open Babel. JChemDraft natively supports `.cdxml`/`.mol` drawing, editing, 3D quantum modeling, and SVG/PDF/PNG export; external `obabel` is invoked exclusively for SMILES/InChI conversion, 2D/3D coordinate layout, and 2D layout following nomenclature-lexicon hits.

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

JChemDraft builds upon, interfaces with, or draws architectural and scientific inspiration from the following open-source projects, software packages, computational algorithms, and IUPAC standards:

1. **OPSIN (Systematic IUPAC Name-to-Structure Parsing):** Lowe, D. M.; Corbett, P. T.; Murray-Rust, P.; Glen, R. C. Chemical Name to Structure: OPSIN, an Open Source Solution. *J. Chem. Inf. Model.* **2011**, *51* (3), 739–753. https://doi.org/10.1021/ci100384d (`MIT` License, https://github.com/dan2097/opsin)
2. **GraalVM Community Edition (Zero-JVM Ahead-of-Time Native Compilation):** Wimmer, C.; Stancu, C.; Hofer, P.; Jovanovic, V.; Wögerer, P.; Kessler, P. B.; Pliss, O.; Würthinger, T. Initialize Once, Start Fast: Application Initialization at Build Time. *Proc. ACM Program. Lang.* **2019**, *3* (OOPSLA), 184. https://doi.org/10.1145/3360610 (OpenJDK GraalVM Community Edition, https://github.com/graalvm/graalvm-ce-builds, `GPL-2.0-only WITH Classpath-exception-2.0`)
3. **Open Babel (Process-Isolated External Format and Conformer Utility):** O'Boyle, N. M.; Banck, M.; James, C. A.; Morley, C.; Vandermeersch, T.; Hutchison, G. R. Open Babel: An Open Chemical Toolbox. *J. Cheminf.* **2011**, *3*, 33. https://doi.org/10.1186/1758-2946-3-33 (standalone external `obabel` subprocess, `GPL-2.0-only`)
4. **SDF Anti-Aliased Vector and Glyph Rendering:** Green, C. Improved Alpha-Tested Magnification for Vector Textures and Special Effects. In *ACM SIGGRAPH 2007 Courses*; ACM, 2007; pp 9–18. https://doi.org/10.1145/1281500.1281665
5. **IUPAC 2D Chemical Structure and Stereochemical Graphical Standards:**
   - Brecher, J. Graphical Representation of Stereochemical Configuration (IUPAC Recommendations 2006). *Pure Appl. Chem.* **2006**, *78* (10), 1897–1970. https://doi.org/10.1351/pac200678101897
   - Brecher, J. Graphical Representation Standards for Chemical Structure Diagrams (IUPAC Recommendations 2008). *Pure Appl. Chem.* **2008**, *80* (2), 277–410. https://doi.org/10.1351/pac200880020277
6. **Cross-Platform Windowing, GPU, and Open-Source Font Infrastructure:** Qt 6 (https://www.qt.io/, `LGPL-3.0-only` / `GPL-3.0-only`), Khronos Vulkan 1.2 and MoltenVK (https://github.com/KhronosGroup/MoltenVK, `Apache-2.0`), DejaVu Fonts, and Android Droid Sans Fallback.
7. **Open-Source 3D Molecular Modeling & Quantum Workbench Repositories Referenced in v2.0.0:**
   - **ReShiki** (https://github.com/Ameyanagi/ReShiki) — referenced for 2D-to-3D `xTB` integration and interactive molecular orbital/density/ESP workbench workflows.
   - **GXNU-MolStudio** (https://github.com/houcheng-gxnu/GXNU-MolStudio) — referenced for bilingual Chinese/English wavefunction analysis ergonomics (MO level browser, HOMO/LUMO jumping, partial-charge coloring, dipole visualization, and ESP mapping).
   - **SEQCROW / AaronTools** (https://github.com/QChASM/SEQCROW) — referenced for quantum chemistry input generation workflows (Gaussian/ORCA task templates, heavy-atom ECP suggestions, charge/multiplicity parity checks, and frozen/scan coordinate handling) and ambient-occlusion/silhouette visual design.
   - **Avogadro 2** (https://github.com/OpenChemistry/avogadrolibs): Hanwell, M. D.; Curtis, D. E.; Lonie, D. C.; Vandermeersch, T.; Zurek, E.; Hutchison, G. R. Avogadro: An Advanced Semantic Chemical Editor, Visualization, and Analysis Platform. *J. Cheminf.* **2012**, *4*, 17. https://doi.org/10.1186/1758-2946-4-17
8. **Molecular Graphics, Interactive Builder & Wavefunction Analysis Conventions (VMD, GaussView 6 & Multiwfn):**
   - **VMD (Visual Molecular Dynamics):** Humphrey, W.; Dalke, A.; Schulten, K. VMD: Visual Molecular Dynamics. *J. Mol. Graph.* **1996**, *14* (1), 33–38. https://doi.org/10.1016/0263-7855(96)00018-5 (https://www.ks.uiuc.edu/Research/vmd/) — referenced for `CPK`/`Lines`/`Licorice`/`VDW` representations, VMD Classic cyan-carbon coloring, analytical ray-cast GPU shading, and the 13 GPU surface materials (`AOChalky`, `AOShiny`, `Goodsell`, Fresnel `Glass`, etc.).
   - **GaussView 6:** Dennington, R.; Keith, T. A.; Millam, J. M. *GaussView*, Version 6; Semichem Inc.: Shawnee Mission, KS, 2016 (https://gaussian.com/gaussview6/) — referenced for floating pinnable tool palettes, clickable visual coordination-geometry fragment strips, SmartSlide internal-coordinate controls, and Gaussian workflow ergonomics.
   - **Multiwfn:** Lu, T.; Chen, F. Multiwfn: A Multifunctional Wavefunction Analyzer. *J. Comput. Chem.* **2012**, *33* (5), 580–592. https://doi.org/10.1002/jcc.22885 (http://sobereva.com/multiwfn/) — referenced for wavefunction plugin (`formchk`/`orca_2mkl`) conventions, spherical-harmonic normalization/phase conventions, ESP surface evaluation, and adjustable-FWHM IR/UV-Vis/ECD spectral broadening.
9. **Optional External Semi-Empirical Engine & Interoperable Quantum Chemistry Programs/Formats:**
   - **xTB (`grimme-lab/xtb`):** Bannwarth, C.; Caldeweyher, E.; Ehlert, S.; Hansen, A.; Pracht, P.; Seibert, J.; Spicher, S.; Grimme, S. Extended Tight-Binding Quantum Chemistry Methods. *WIREs Comput. Mol. Sci.* **2021**, *11* (2), e1493. https://doi.org/10.1002/wcms.1493 (https://github.com/grimme-lab/xtb) — optional process-isolated external `GFN2-xTB`/`GFN-FF` runner.
   - **Gaussian 16, ORCA & Molden Format:** Frisch, M. J. et al. *Gaussian 16*; Gaussian, Inc.: Wallingford, CT, 2016 (https://gaussian.com/); Neese, F. Software Update: The ORCA Program System—Version 5.0. *WIREs Comput. Mol. Sci.* **2022**, *12* (5), e1606. https://doi.org/10.1002/wcms.1606 (https://orcaforum.kofo.mpg.de/); Schaftenaar, G.; Noordik, J. H. Molden: A Pre- and Post-Processing Program for Molecular and Electronic Structures. *J. Comput.-Aided Mol. Des.* **2000**, *14* (2), 123–134. https://doi.org/10.1023/A:1008193805436.
10. **Core 3D Force-Field, Electronic-Structure, Geometry & Isosurface Algorithms:**
    - **UFF:** Rappé, A. K.; Casewit, C. J.; Colwell, K. S.; Goddard, W. A., III; Skiff, W. M. UFF, a Full Periodic Table Force Field for Molecular Mechanics and Molecular Dynamics Simulations. *J. Am. Chem. Soc.* **1992**, *114* (25), 10024–10035. https://doi.org/10.1021/ja00051a040
    - **Extended Hückel Theory & STO-3G:** Hoffmann, R. An Extended Hückel Theory. I. Hydrocarbons. *J. Chem. Phys.* **1963**, *39* (6), 1397–1412. https://doi.org/10.1063/1.1734456; Hehre, W. J.; Stewart, R. F.; Pople, J. A. Self-Consistent Molecular-Orbital Methods. I. Use of Gaussian Expansions of Slater-Type Atomic Orbitals. *J. Chem. Phys.* **1969**, *51* (6), 2657–2664. https://doi.org/10.1063/1.1672392
    - **Kabsch $SO(3)$ Alignment & NeRF Z-Matrix Reconstruction:** Kabsch, W. A Solution for the Best Rotation to Relate Two Sets of Vectors. *Acta Crystallogr. A* **1976**, *32* (5), 922–923. https://doi.org/10.1107/S0567739476001873; Parsons, J.; Holmes, J. B.; Rojas, J. M.; Tsai, J.; Strauss, C. E. M. Practical Conversion from Torsion Space to Cartesian Space for *In Silico* Protein Synthesis. *J. Comput. Chem.* **2005**, *26* (10), 1063–1068. https://doi.org/10.1002/jcc.20237
    - **Marching Tetrahedra Isosurface Extraction:** Doi, A.; Koide, A. An Efficient Method of Triangulating Equi-Valued Surfaces by Using Tetrahedral Cells. *IEICE Trans. Inf. Syst.* **1991**, *E74-D* (1), 214–224.

---

## License and Author

- **License:** **GNU General Public License v3.0 or later (`GPL-3.0-or-later`)**. Full license text is provided in [`LICENSE`](LICENSE); verbatim third-party license texts reside in [`LICENSES/`](LICENSES/); component attributions and the process-isolated `obabel` and `jchemdraft-opsin` boundaries are documented in [`THIRD_PARTY_LICENSES.md`](THIRD_PARTY_LICENSES.md); binary-release corresponding-source procedures are described in [`SOURCE-AVAILABILITY.md`](SOURCE-AVAILABILITY.md).
- **Contributing & Security:** See [`CONTRIBUTING.md`](CONTRIBUTING.md) and [`SECURITY.md`](SECURITY.md).
- **Author:** **Jimmy Chen** (Project Page: [www.hajimmy.top/jchemdraft](https://www.hajimmy.top/jchemdraft)); Preprint DOI: [10.26434/chemrxiv.15013510/v2](https://doi.org/10.26434/chemrxiv.15013510/v2); Zenodo software archive (v2.0.0): [10.5281/zenodo.25634958](https://doi.org/10.5281/zenodo.25634958) (Concept DOI: [10.5281/zenodo.24877397](https://doi.org/10.5281/zenodo.24877397)); machine-readable citation metadata is provided in [`CITATION.cff`](CITATION.cff).

---

## Cite

If JChemDraft is helpful in your research, teaching, or publications, **please cite the ChemRxiv preprint first**; you may also cite the Zenodo software archive for a specific release version:

**Preferred Citation (ChemRxiv Preprint v2):**

```bibtex
@article{chen2026jchemdraft_preprint,
  author       = {Chen, Jingming},
  title        = {{JChemDraft: A Native Cross-Platform 2D Chemical Structure Editor with Instanced Vulkan SDF Rendering}},
  year         = {2026},
  journal      = {ChemRxiv},
  doi          = {10.26434/chemrxiv.15013510/v2},
  url          = {https://doi.org/10.26434/chemrxiv.15013510/v2}
}
```

**Software Archive Citation (Zenodo v2.0.0):**

```bibtex
@software{chen2026jchemdraft,
  author       = {Chen, Jingming},
  title        = {{JChemDraft: Native Cross-Platform C++20 and Vulkan 1.2 Suite for 2D Chemical Structure Drawing and 3D Quantum Chemistry Modeling}},
  year         = {2026},
  publisher    = {Zenodo},
  version      = {2.0.0},
  doi          = {10.5281/zenodo.25634958},
  url          = {https://doi.org/10.5281/zenodo.25634958}
}
```
