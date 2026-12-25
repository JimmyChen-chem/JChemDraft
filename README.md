# JChemDraft

**Native Cross-Platform C++20 and Vulkan 1.2 Suite for 2D Chemical Structure Drawing, 3D Quantum Chemistry Modeling, GPU Orbital/ESP Visualization, and Spectroscopy**

[![ChemRxiv Preprint](https://img.shields.io/badge/ChemRxiv-10.26434%2Fchemrxiv.15013510%2Fv2-2b6cb0.svg)](https://doi.org/10.26434/chemrxiv.15013510/v2)
[![Zenodo](https://zenodo.org/badge/DOI/10.5281/zenodo.25185178.svg)](https://doi.org/10.5281/zenodo.25185178)
[![License: GPL v3+](https://img.shields.io/badge/License-GPLv3%2B-blue.svg)](LICENSE)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C.svg)](CMakeLists.txt)
[![Platforms](https://img.shields.io/badge/Platforms-Linux%20%7C%20MacOS%20arm64%20%7C%20Windows%20x64-brightgreen.svg)](#building-from-source-and-running-tests)

[中文说明 (README_ZH.md)](README_ZH.md) | [User Manual (EN PDF)](docs/manual/JChemDraft_EN_Manual_2.0.0.pdf) | [User Manual (EN MD)](docs/manual/JChemDraft_EN_Manual_2.0.0.md) | [用户手册 (中文 PDF)](docs/manual/JChemDraft_CN_Manual_2.0.0.pdf) | [用户手册 (中文 MD)](docs/manual/JChemDraft_CN_Manual_2.0.0.md) | [Changelog](CHANGELOG.md) | [Third-Party Licenses](THIRD_PARTY_LICENSES.md) | [Source Availability](SOURCE-AVAILABILITY.md)

<p align="center">
  <img src="docs/manual/figures/main_window.png" alt="JChemDraft MacOS Main Interface" width="100%">
  <br>
  <sub><b>MacOS Main Interface</b></sub>
</p>

<p align="center">
  <img src="docs/manual/figures/feature_overview.png" alt="JChemDraft Feature Overview" width="100%">
  <br>
  <sub><b>Interface & Feature Overview</b></sub>
</p>

<p align="center">
  <img src="docs/manual/figures/structure_menu.png" alt="JChemDraft Comprehensive Feature Interface" width="93%">
  <br>
  <sub><b>Comprehensive Feature Interface</b></sub>
</p>

---

## Overview

**JChemDraft** is an open-source, native cross-platform (**Linux**, **MacOS**, and **Windows**) bilingual (English/Chinese) desktop environment unifying publication-grade **2D chemical structure and reaction-mechanism drawing** with a full-stack **3D quantum chemistry modeling, Vulkan GPU orbital/ESP visualization, and spectroscopy workbench**.

Implemented in modern **C++20** with **Qt 6**, JChemDraft pairs a multi-core parallel execution pipeline (`ParallelExecutor`) with two dedicated **Vulkan 1.2** GPU engines (via MoltenVK on MacOS, with automatic multi-core CPU/software fallbacks):
1. **2D Instanced Vulkan SDF Vector Canvas:** Packs bonds, stereochemical wedges, ring fills, curved arrows, brackets, stoichiometry tables, embedded images, and anti-aliased SDF glyphs into compact 64-byte `SdfInstance` records submitted in a single instanced draw call;
2. **3D Quantum Chemistry & Orbital Workbench:** Combines analytical ray-cast sphere/cylinder impostors with hardware Vulkan 1.2 compute shaders (`orbital_grid.comp`, `esp_surface.comp`) for real-time Molecular Orbital (MO), Electron Density, Multi-Shell Electron Cloud, and Electrostatic Potential (ESP) isosurfaces, unrestricted 3D fragment/coordination building, editable Cartesian & Internal (`Z-Matrix`) coordinates, Gaussian 16 (`.gjf`) and ORCA 6 (`.inp`) input generation, Opt/IRC/PES/Freq trajectory playback, and FWHM-adjustable IR/UV-Vis/ECD spectroscopy.

---

## What's New in v2.0.0

### 3D Quantum Chemistry Modeling, GPU Orbital & Spectroscopy Workbench
- **1-Click 2D-to-3D Stereochemical Launching (`Ctrl+Shift+3` / `⌘⇧3` or Left-Toolbar `3D` Button):** Select any 2D molecule (or convert the whole canvas) into a dedicated 3D workbench window while preserving `(R)/(S)` wedge configurations and `(E)/(Z)` double-bond stereochemistry via analytical UFF optimization, automatically capping severed subgraph bonds with hydrogens.
- **Main-Viewport-First UI, Auto-Sinking Peer Tool Windows (`Pin on Top`), Full 3D Adaptive Resizing & Unified `4×4` Icon Modeling Toolbox:** Dedicates **100% of the central window** to the 3D modeling viewport beneath a compact, two-row adaptive header bar with quick-access mode buttons (`Inquire`, `Build`, `Lasso`, `Delete`) and zero toolbar `»` overflow glitches even down to 580 px width. Every secondary 3D tool window (Modeling Toolbox, Render & Material Studio, Coordinate Editor, Orbital/ESP Window, Curves/Spectra Window) runs as an independent top-level peer that **automatically sinks behind the main 3D window** when you click back to the canvas—each with a per-window **`Pin on Top`** toggle (default off)—and scales/resizes adaptively across every dialog just like the 2D `MainWindow`:
  - **Unified `4×4` Rounded-Square Icon 3D Modeling & SmartSlide Toolbox:** Integrates all 16 core actions (`Inquire`, **`Lasso +` (`L`)**, **`Lasso −` (`Shift+L`)**, **`All / Clear` (`⌘A`/`Esc`)**, `Elements`, `Fragments`, `Bond/Order`, `Angle/Dihed`, `Add H`, `Strip H`, `Ghost Bq`, `Delete`, `UFF Clean`, `Symmetry`, `Cluster`, `XYZ/Z-Mat`) and a quick bulk-selection strip (`Select All`, `Invert`, `Clear`, `Delete Sel`) into one palette switching smoothly across the adaptive `Z=1–118` Periodic Table (highlighted active element + clickable **visual coordination-geometry fragment strip** + **Common Valences** card + golden **Link-Point** 3D preview), Rings/R-Groups library, **SmartSlide** live bond/angle/dihedral/bond-order (`0.0–3.0`) sliders, and Hydrogen & **NICS(0) / NICS(1) / NICS($d$) / BSSE `Bq`** actions.
  - **VMD-Style Vulkan 1.2 GPU Rendering, `CPK` / `Lines` & Live Material Studio:** Hardware Vulkan 1.2 sphere, cylinder, and mesh shaders provide **`CPK`**, **`Lines`**, **`Ball & Stick`**, **`Licorice`**, **`VDW Space-Filling`**, and **`Backbone Tube`** display modes with live **`Sphere Scale`**, **`Bond Radius`**, **`Multiple Bonds`**, **`Show H`**, and **`Show H-Bonds`** controls; 5 coloring methods (**`Element (CPK)`**, **`VMD Classic` (cyan carbon)**, **`Partial Charge`**, **`Atom Index`**, **`Fragment`**); and **13 GPU surface materials** (`AOChalky`, `AOShiny`, `AOEdgy`, `Opaque`, `Glossy`, `HardPlastic`, `BrushedMetal`, `MetallicPastel`, `Edgy`, `EdgyShiny`, `Goodsell`, `Glass`, `Custom`) with real-time `Ambient / Diffuse / Specular / Shininess / Metallic / Outline / Opacity` sliders, analytical GPU steric Ambient Occlusion (AO), Fresnel angle-modulated Glass translucency with unified back-to-front depth sorting, Depth Cueing Fog, and interactive key-light azimuth/elevation controls.
  - **Exact Depth-Prioritized Picking, Displayed-Frame Interaction, Right-Click Atom Labels (`C` / `(7,C)`) & `Preferences → Color`:** Picking, deletion, and lasso selection operate directly on the displayed trajectory or vibrational normal-mode frame with exact rendered-stick multiple-bond geometry, inside-VDW exit-hit support, and depth-prioritized atom vs. bond arbitration. Right-click anywhere in the 3D viewport to toggle global element symbols (`C`) or 1-based file atom serial indices (`(7,C)`), and customize label text color, high-contrast halo outline, font size, and per-element 3D rendering colors (`Z=1–118`, `Bq`, `X`) under `Settings → Color` (`⌘,` / `Ctrl+,` or 3D header `Colors…`).
  - **Camera View vs. Real `Option/Alt` 3D Coordinate Editing & Live `XYZ` / `Z-Matrix` Editor:** Clearly separates camera orbit/pan/zoom from `Option/Alt`-modified real 3D coordinate rotation, plane translation, and depth shift on selected atoms (including lasso-selected subsets) or fragments, paired with an editable **Cartesian `XYZ` & Internal `Z-Matrix` Coordinate Inspector** (exact in-frame NeRF reconstruction, `Center at Origin`, `Align Principal Axes`, and `Bake Camera View into Real XYZ`). Metadata-only undo/redo (isotopes, fragment IDs, freeze flags) preserves attached wavefunctions, ESP cubes, and orbital surfaces.
- **Vulkan 1.2 Compute-Shader MO / Density / ESP Surfaces & Plugin Wavefunction Loader:** Hardware compute-shader evaluation of Cartesian and pure spherical (`5D`/`7F`/`9G`) shells for MOs ($\alpha/\beta$, HOMO/LUMO), Total/Spin Density, Multi-Shell Cloud, and Boys-function ESP-mapped surfaces; built-in instant Extended Hückel (EHT) preview, optional `xtb` (`GFN2-xTB`/`GFN-FF`) runner, and plugin loaders for `.fchk`/`.fch`, `.molden`/`.molden.input`, `.cub`/`.cube`, and `.chk`/`.gbw` (via local `formchk`/`orca_2mkl`) with Kabsch $SO(3)$ structure-first attachment.
- **Editable Gaussian 16 (`.gjf`) & ORCA 6 (`.inp`) Input Generator & Real-World Output I/O:** Generates and parses both **Cartesian `XYZ`** and **Internal `Z-Matrix`** (`* gzmt`) inputs with isotopes, multi-fragment `Fragment=k` charge/spin pairs, frozen atoms, `ModRedundant`/`%geom` constraints and scans, automatic `GenECP`/`def2-ECP`, and live editable route/script text; loads Gaussian/ORCA `.out`/`.log`, `Z-Matrix orientation:`, `QST2/QST3`, rigid/relaxed PES scans, IRC paths, and `.hess` files.
- **Full Opt / IRC / PES / Freq Trajectory Player, Autonomous Dipole `μ` Toggle & FWHM Spectroscopy:** Forward (`1→N`), Reverse (`N→1`), and Bounce (`1↔N`) playback with Loop, `1–120 FPS`, `1–50` frame stride, interactive scrubbing, and undoable **Adopt Frame**; user-controlled **`Dipole μ`** visibility toggle (default off); live isotope Eckart Hessian recomputation, imaginary-mode TS displacement nudging, and FWHM-adjustable **IR**, **UV-Vis**, and **ECD** spectra with CSV/PNG export.

---

## Previous Release Highlights (v1.0.1)

### New Features
- **Interactive Circular-Arc Midpoint Curvature Handle:** Selecting any preset circular-arc arrow (`90°`/`120°`/`180°`/`270°`, CW/CCW) reveals a midpoint handle directly on the curve so you can smoothly bend the arc across either side of the chord (hold `Shift` to snap to preset sweep angles).
- **Text Box Word-Wrap Reflow (Canvas Selection & Live Inline Editor):** Dragging the corners or edges of a sole-selected text box on the canvas adjusts box width/height and reflows existing text without changing font size (preserving opposite-corner/edge pinning even when rotated); dragging the right, bottom, or corner grips inside the live inline editor reshapes text wrapping for ongoing typing, with full CDXML `WordWrapWidth` / `LineStarts` interoperability.
- **Element-Aware Charge & Symbol Targeting:** When placing formal charges, radicals, lone pairs, or symbols onto multi-element atom labels (such as `HI3` or `COOH`), JChemDraft detects each individual element, highlights the hovered target element, places symbols collision-free over that specific element, tracks bidirectional condensed-group flips (`COOH` ↔ `HOOC`) across edits and transforms, and round-trips via standard CDXML `<graphic GraphicType="Symbol">`.

### Improvements & Fixes
- **Smooth Arrow Finish & Instant Blank-Click Release:** Drawing an arrow now completes cleanly without auto-selecting the new arrow or showing sticky handles, and explicitly selected arrows deselect on a single click on blank canvas.
- **CDXML, Selection & Preview Hardening:** Prevented duplicate charges on external CDXML `<graphic>` elements carrying `<represent attribute="Charge"/>`, preserved external symbol resizes, fixed blank-paragraph CDXML `LineStarts`, aligned cropped export bounds and marquee/lasso selection with inherited caption fonts and auto-subscript settings, fixed box-corner vs selection-frame priority, and updated software previews for resonance and equilibrium arrows.

---

## Previous Release Highlights (v1.0.0)

### New Features
- **Embedded Image Workflow (Drag-and-Drop, GPU Rendering, Rotate, Stretch, Crop & Cut):** Insert images via drag-and-drop or `File → Insert Image…` with instanced Vulkan GPU rendering, top-handle rotation (`Shift` 15° snap), 4-corner proportional resize, 4-edge independent stretching (opposite-edge pinning when rotated), interactive on-canvas crop mode, and full CDXML `<embeddedobject>` / SVG / PDF compatibility.
- **Seamless Cross-Window & External Clipboard Interop:** Copy and paste editable chemistry across windows and external tools via CDXML/CDX/MDL clipboard formats plus PNG `iTXt` and SVG `<metadata>` recovery (double-click embedded-chemistry PNGs to unpack in place).
- **Clockwise & Counter-Clockwise Arc Arrows and 1e⁻ / 2e⁻ Pushers:** Expanded the Arrow & Atom Mapping palette (`3×6`) with dedicated clockwise and counter-clockwise `270°/180°/120°/90°` circular arcs and clockwise/counter-clockwise radical (`•`) and lone-pair (`••`) pushers, plus live `Shift` flip.
- **Universal Horizontal & Vertical Mirror Flip:** `Ctrl+Shift+H` / `Ctrl+Shift+V` (and context menu) now mirror all canvas objects—structures, arrows, curves, boxes, brackets, orbitals, symbols, captions, TLC plates, stoichiometry tables, and rotated images.
- **Reduce Pages, Bidirectional Scrollbars & Configurable Update Checker:** Added `- Right` / `- Below` page removal with content warnings, synchronized canvas scrollbars, and startup/manual update checks against a configurable HTTPS GitHub Releases API endpoint.

### Improvements & Fixes
- **Editable Auto-Added Hydrogens:** Preserves automatic hydrogen addition while letting users delete or adjust displayed hydrogens directly in the inline atom editor (e.g., dashed transition-state `BrH → Br`, `OH/HO → O`, `NH2/H2N → NH`, `15NH2 → 15NH`, charged `NH3+ → N+`), persisted via CDXML `NumHydrogens` and V2000 valence.
- **Layout, CDXML & Reliability Fixes:** Resolved right-drawer compression when opening large multi-page `.cdxml` files, fixed 180° semicircle arc CDXML round-tripping, preserved reaction atom-mapping indices across cut/copy/paste, and hardened GPU VRAM budgeting and multi-page export checks.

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
| **Gaussian Input** (`.gjf`, `.com`) | Supported (3D Workbench) | Supported (Cartesian `XYZ` & symbolic `Z-Matrix`) | Supported (live text) | No | Supports `Bq` / `El-Bq` / `X`, `Iso=`, `Fragment=k`, `-1` freeze flags, `ModRedundant` constraints/scans, `GenECP`, `geom=connectivity`, symbolic variables, and `QST2`/`QST3`. |
| **ORCA Input** (`.inp`) | Supported (`* xyz` & `* gzmt`) | Supported (`* xyz` & `* gzmt`) | Supported (live text) | No | Supports `DA` / `El:`, `Sym(frag)`, `M = <mass>`, `%pal`, per-core `%maxcore`, `%geom` 0-based constraints/scans, and `def2-ECP`. |
| **Gaussian / ORCA Outputs & Trajectories** (`.out`, `.log`, `.xyz`, `.hess`) | Supported (3D Workbench) | `.xyz` export | — | No | Parses Opt (4-criterion convergence), rigid/relaxed PES Scan, IRC, vibrational modes, analytical `.hess`, Mulliken charges, dipole vector, and TD-DFT UV-Vis/ECD states. |
| **Wavefunction & Volumetric Files** (`.fchk`, `.fch`, `.molden`, `.molden.input`, `.cub`, `.cube`, `.chk`, `.gbw`) | Supported (Plugin Architecture) | — | — | No | Native C++20 readers for `.fchk`, `.molden`, and `.cube`; binary `.chk` and `.gbw` automatically invoke local `formchk` or version-matched `orca_2mkl` when installed. |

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
- **Author:** **Jimmy Chen** (Project Page: [www.hajimmy.top/jchemdraft](https://www.hajimmy.top/jchemdraft)); Preprint DOI: [10.26434/chemrxiv.15013510/v2](https://doi.org/10.26434/chemrxiv.15013510/v2); Zenodo software archive: [10.5281/zenodo.25185178](https://doi.org/10.5281/zenodo.25185178) (Concept DOI: [10.5281/zenodo.24877397](https://doi.org/10.5281/zenodo.24877397)); machine-readable citation metadata is provided in [`CITATION.cff`](CITATION.cff).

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

**Software Archive Citation (Zenodo v1.0.1):**

```bibtex
@software{chen2026jchemdraft,
  author       = {Chen, Jingming},
  title        = {{JChemDraft: Native Cross-Platform C++20 and Vulkan SDF 2D Chemical Structure Editor}},
  year         = {2026},
  publisher    = {Zenodo},
  version      = {1.0.1},
  doi          = {10.5281/zenodo.25185178},
  url          = {https://doi.org/10.5281/zenodo.25185178}
}
```
