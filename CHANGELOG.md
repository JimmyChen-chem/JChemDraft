# Changelog

All notable changes to **JChemDraft** are documented in this file.

## [1.0.1] - 2026-12-13

### Added
- **Interactive Circular-Arc Midpoint Curvature Handle:** Sole-selected circular-arc arrows (`90°`, `120°`, `180°`, `270°`, CW/CCW) display an interactive midpoint handle directly on the curve; dragging it smoothly reshapes the arc sweep across both sides of the chord (hold `Shift` to snap to preset sweep angles), with full Undo and attached reaction-condition tracking.
- **Word-Wrap Text Box Reflow (Canvas Selection & Live Inline Editor):**
  - Dragging corners or edges of a sole-selected text box on the canvas adjusts `wrapWidthPt` and/or `boxHeightPt` and reflows existing written text without changing font size (preserving opposite-corner/opposite-edge pinning even when rotated), while multi-object selection scaling continues to scale font size and box geometry proportionally.
  - Dragging the right, bottom, or bottom-right resize grips of the live inline text editor sets wrap width and box height dynamically for ongoing typing, decoupled from the top formatting toolbar width, with single-step Undo/Redo and `Esc` discard.
  - Full CDXML `<t WordWrapWidth="..." LineStarts="...">` export and import interoperability.
- **Element-Aware Charge & Symbol Targeting on Multi-Element Labels:** Placing charges, radicals, lone pairs, or symbols (`PlaceSymbol`) on multi-element atom labels (such as `HI3`, `COOH`, `NH2`, `BF4`) recognizes individual chemical elements, highlights the targeted element on hover, places symbols collision-free over that element, tracks bidirectional condensed-group flips (`COOH` ↔ `HOOC`) across rotation, mirroring, bond edits, and partial-molecule drags, and round-trips via standard CDXML `<graphic GraphicType="Symbol">`.

### Improved & Fixed
- **Smooth Arrow Drawing Finish & Instant Blank-Click Release:** Completing an arrow drag now finishes cleanly without auto-selecting the arrow or leaving sticky selection handles; explicitly selected arrows also release immediately on a single blank-canvas click across `DrawArrow`, `PanCanvas`, `SelectMarquee`, and `SelectLasso`.
- **Selection, Export & CDXML Hardening:** Prevented external CDXML `<graphic GraphicType="Symbol">` elements carrying `<represent attribute="Charge|Radical"/>` from duplicating atom formal charges, preserved external symbol resizes during extension reconciliation, fixed blank-paragraph `LineStarts` indexing, aligned cropped SVG/PNG bounds and marquee/lasso queries with inherited caption font families and auto-subscript settings, prevented selected box inner corners from intercepting visible selection-frame corners, and matched software arrow previews for resonance and equilibrium arrows.

## [1.0.0] - 2026-12-11

### Added
- **Interactive Image Insertion, GPU Rendering & Transform/Crop Tools:** Drag-and-drop or insert PNG/JPG/BMP/GIF/SVG/TIFF images onto the canvas (`File → Insert Image…`), rendered via the instanced Vulkan GPU pipeline (with software fallback and CDXML `<embeddedobject>` / SVG / PDF export). Supports top-handle free rotation (with `Shift` 15° snap and right-click quick angles), 4-corner resize & 4-edge independent stretching (opposite-edge pinning when rotated), interactive on-canvas crop mode (`Enter` to apply, `Esc` to cancel, full Undo), and `Ctrl+X` cut/copy/paste.
- **Seamless Cross-Window & External Clipboard Interoperability:** Preserves editable chemistry across windows (via app-owned lossless snapshots), external CDXML/CDX/MDL clipboard formats, and embedded PNG `iTXt` / SVG `<metadata>` recovery (double-click embedded-chemistry PNGs to unpack in place), with background multi-core clipboard staging.
- **Clockwise & Counter-Clockwise Arc Arrows and 1e⁻ / 2e⁻ Pushers:** Expanded the Arrow & Atom Mapping palette (`3×6`) with dedicated clockwise and counter-clockwise `270°/180°/120°/90°` circular arc arrows as well as clockwise and counter-clockwise single-electron (`•`) and lone-pair (`••`) curved electron-pushing arrows, all supporting live `Shift` direction flipping.
- **Universal Horizontal & Vertical Mirror Flip (`Ctrl+Shift+H` / `Ctrl+Shift+V`):** Extended horizontal and vertical mirror flipping across all canvas objects—atoms/bonds (including explicit double-bond alignment), reaction arrows (`arcFlip` and fishhook handedness), pen curves, boxes, brackets, orbitals (including `d`/`f` phase masks), symbols, captions, TLC plates (reversing lanes horizontally), stoichiometry tables, and rotated images.
- **Editable Explicit Hydrogen Overrides:** Kept automatic implicit-hydrogen addition intact while allowing users to freely edit or delete displayed auto-added hydrogens in the inline atom text editor (e.g., dashed transition-state `BrH → Br`, `OH/HO → O`, `NH2/H2N → NH/N`, `15NH2 → 15NH`, charged `NH3+ → N+`), persisted natively via CDXML `NumHydrogens` and V2000 explicit valence.
- **Reduce Pages & Bidirectional Canvas Scrollbars:** Added `- Right` and `- Below` page-reduction controls (with content-protection confirmation and 100-page total cap) alongside synchronized horizontal and vertical canvas scrollbars.
- **Configurable Update Checker:** Added startup and manual (`Edit → Settings…`) update checks against a configurable HTTPS GitHub Releases API endpoint, with network/proxy guidance for users in restricted regions.

### Fixed
- **Right Sidebar Overflow:** Fixed multi-page `.cdxml` loading overflowing or compressing the right quick-access drawer.
- **CDXML, Clipboard & Export Hardening:** Fixed 180° semicircle arc direction round-tripping, preserved `atomMapNumber` and `ignoreValenceWarning` across cut/copy/paste, aligned Windows PE version resources to `PROJECT_VERSION`, and tightened VRAM budget, font-metrics page-content detection, and PDF/SVG/PNG export validation.

## [0.9.0] - 2026-12-09

### Added
- **GPU-Accelerated Interactive Reaction Stoichiometry Table Tool (TLC Lab Palette):** Added a marquee-selection and selection-based reaction stoichiometry table generator (`src/core/Stoichiometry.cpp`, `src/core/StoichiometryTypes.hpp`) directly under the TLC laboratory recording flyout.
  - **Direction- & Thickness-Agnostic Arrow Perception:** Recognizes reaction arrows of arbitrary stroke width, style, and orientation (straight, curved, start-tip-only, `PenCurve` arrows, retrosynthetic reversed-flow arrows, and rotated Unicode arrow captions) while excluding resonance arrows (`↔`, double-headed straight arrows) and electron-pushing/fishhook curved arrows; places all above/below arrow conditions on the `Reactants` side and sorts species strictly along reaction flow.
  - **Local Chemical Reagent Abbreviation Library & Disambiguation Dialog:** Includes a built-in library of ~200 organic reagents, catalysts, bases, and solvents with explicit ambiguity detection, full-name and Hill-formula display, opt-in reference density provenance, and manual formula editing.
  - **Global Reactive Stoichiometry Calculator & Progressive Unit Ladders:** Dynamically links `Equivalents`, `Sample Mass`, `%Weight` (assay purity compensation), `Molarity`, `Density`, `Volume`, `Reactant Moles`, `Reactant Mass`, `Limiting?`, `%Completion`, `Measured Mass`, `Purity`, `Product Mass/Moles`, and `%Yield` across all columns, with bounded progressive display/input units (`kg–g–mg`, `mol–mmol`, `L–mL–μL` using Greek `μ`, `g/mL`, `M`).
  - **Vulkan GPU SDF Table Rendering & Publication ELN Export:** Renders publication-formatted English `Arial` 8.5 pt tables (`Reactants` | `Products`) via single-draw-call Vulkan SDF instancing (and clipped SVG 1.1 / PDF / PNG export), with double-click / `Enter` editing and one-click Word/Excel/ELN clipboard export.
- **Strict CDXML DTD Bidirectional Interoperability Module (`src/core/CdxmlCompat.cpp`):** Replaced legacy non-standard XML tags and attributes with strict CDXML DTD output using strictly monotonic XML IDs, standard `<group>` fallback geometry for stoichiometry tables, hidden persistent `<objecttag>` payloads, native `<stoichiometrygrid>` import, and strict precedence for external editor modifications.

### Changed
- **Complete Z=1–92 Periodic Table & Enhanced Chemical Formula Parser:** Expanded element symbol and IUPAC atomic-weight tables across all elements Z=1–92 (including full lanthanide support such as `PrCl3`), added exact isotopic mass parsing (`<sup>13</sup>CH4`, `¹³CH4`, `D`, `T`), monatomic metal cation charge handling (`Fe3+`, `Cu2+`, `Al3+`), hyphenated alkyl superatoms (`i-PrOH`, `t-BuOK`, `n-BuLi`), and improved charged-ion implicit hydrogen counting (`Na+ Cl-` → `ClNa`).
- **SVG 1.1 Vector Engine Cell Clipping & Explicit White Ink Round-Trip:** Added `<clipPath>` emission and geometric filled-glyph clipping to `Svg11PaintEngine`, and preserved explicit white ink (`color="2"`) across atoms, bonds, arrows, captions, TLC spots, and table borders during CDXML round-trip.

### Fixed
- **Interactive Stoichiometry & Canvas Ergonomics:** Hardened underdetermined scale invalidation, pending non-limiting entry resolution, sub-`1e-6` catalytic equivalent precision and overflow guards, manual table resize stability, `Escape` marquee/lasso selection rollback, and `Enter` single-selected table editing.
- **External CDXML Edit Preservation:** Ensured external modifications to bond orders, arrowhead tips, interior curve points, removed nickname labels, deleted ring fills, edited TLC spots, shifted stoichiometry table groups (with zero duplicate fallback artifacts), and stale `SupersededBy` legacy graphics survive round-trip reload intact.

## [0.8.0] - 2026-12-06

### Added
- **Zero-JVM Native OPSIN 2.9.0 Integration (`jchemdraft-opsin`):** Integrated MIT-licensed Cambridge OPSIN 2.9.0 compiled ahead-of-time via open-source GraalVM Community Edition (`GPL-2.0-only WITH Classpath-exception-2.0`) into a standalone native helper subprocess on Linux and MacOS (with native `jchemdraft-opsin.exe` discovery on Windows and automatic fallback to the built-in C++20 parser when absent), delivering sub-10 ms systematic IUPAC name-to-structure conversion without requiring a Java runtime installation.
- **References Documentation:** Added dedicated open-source and literature attribution sections (`References` and `参考文献`) to `README.md` and `README_ZH.md`.

### Changed
- **Adaptive GPU Memory Ceiling with Compact 64-Byte Primitives:** Raised the 64-bit Vulkan SDF VRAM budget ceiling from 1 GiB to at least 2 GiB (or half of device-local VRAM on higher-capacity GPUs, accommodating over 33.5 million 64-byte `SdfInstance` primitives) while keeping initial per-frame instance allocations at 512 KiB.
- **Spatial-Grid Bond-Crossing Acceleration and Multi-Core Layered Batching:** Replaced quadratic whole-document bond-crossing scans with a lazy spatial grid in `ChemGraph` and preserved `ParallelExecutor` multi-core worker dispatch across layered (`zLayer != 0`) bonds while strictly maintaining back-to-front draw order.

### Fixed
- **Stereochemical and CDXML Round-Trip Fidelity:** Preserved chiral explicit-hydrogen wedges in MDL V2000 import and export, mapped unspecified `CrossedDouble` alkenes to V2000 bond stereo code `3` and CDXML `DoubleBondPosition="Crossing"` while suppressing false `(E)/(Z)` labels on crossed or wavy-substituted alkenes, emitted standard expanded child `<fragment>` subgraphs inside CDXML `Nickname` nodes alongside standard `<t>` and `<tlcplate>` elements for external ChemDraw and RDKit interoperability, and prioritized acyclic alkane stems ahead of monosaccharide ring stems in the built-in C++20 nomenclature fallback.

## [0.7.0] - 2026-12-06

- Initial public open-source release under `GPL-3.0-or-later` across Linux (`x86_64`), MacOS (`arm64`), and Windows (`x86_64`), archived on Zenodo (`10.5281/zenodo.24877398`).
