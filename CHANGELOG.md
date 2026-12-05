# Changelog

All notable changes to **JChemDraft** are documented in this file.

## [0.7.0] - 2026-12-06

### Added
- **Hand / Pan tool single-atom and single-bond interaction**: single-click or directly drag any unselected atom or individual bond to adjust its position (with four-way move cursor feedback, rigid two-endpoint bond translation, magnetic snap exclusion, and single-step undo); click blank space or press `Esc` to clear the selection while preserving blank-space panning and double-click full-fragment selection.
- **Continuous miter joints for perspective rings**: solid wedges and bold/bold-and-thin double bonds form continuous outer bevel/miter joints across shared vertices in both Vulkan GPU rendering and `QPainter` SVG/PDF/PNG export.
- **Bold-and-thin double shortcut (`2`)**: pressing `2` on a hovered bold single bond upgrades it to `BoldAndThinDouble`; pressing `1` reverts cleanly.
- **Open-source licensing & process-isolated Open Babel architecture**:
  - Adopted **`GPL-3.0-or-later`** with full third-party license texts under `LICENSES/`, `THIRD_PARTY_LICENSES.md`, `SOURCE-AVAILABILITY.md`, `CONTRIBUTING.md`, `SECURITY.md`, and `CITATION.cff`.
  - Decoupled Open Babel into a process-isolated external `obabel` CLI bridge (`QProcess` stdin/stdout) plus native C++20 V2000 MOL/SDF and SMILES topology parsers (zero in-process `libopenbabel` headers or linkage).
  - Rebuilt built-in IUPAC nomenclature lexicon (`tools/compile_iupac_lexicon.py`, from official Maven Central OPSIN 2.9.0 MIT XML tables + IUPAC Blue Book rules) and all 14 journal styles / 25 categories / 372 2D templates (`tools/build_open_templates.py`), including mathematically verified trivalent fullerene cages (`C20`, `C26`, `C60`, `C70`).

### Fixed
- **Publication-scale SVG 1.1 export**: separated 1:1 physical-`pt` file export (`exportSvg`) from 2.4× presentation-scale clipboard SVG copy, so exported SVG files match journal bond-length presets directly when printed or imported into layout tools.
- **Transparent clipboard paste in PowerPoint / WPS / LibreOffice**: removed `QMimeData::setImageData()` from transparent `Ctrl+C` (`SmartTransparentHdAndVector`) and transparent PNG copy (`PngTransparent1200Dpi`) so Qt no longer synthesizes opaque `CF_DIB`/`image/bmp` streams that turned transparent pixels solid black on paste (while explicitly registering `"PNG"` on Windows alongside `image/png` and `image/svg+xml`).
- **Strict CLI `--export` format checking**: unsupported output extensions (e.g., `.eps`) now exit non-zero with a clear diagnostic instead of falling back silently to PNG.
- **Transparent SDF import warnings**: loading multi-record SDF files or files with SD data tags (`> <...>`) emits explicit `stderr` warnings instead of silently truncating records/properties, and `.sdf` export writes the `$$$$` record terminator.
- **Aromatic ring fusion to naphthalene**: fusing a 6-membered aromatic ring onto any peripheral edge of benzene consistently produces 5 alternating double bonds (`C10H8`).
- **Reversed wedge round-trip in CDXML**: preserved wide/narrow orientation for reversed solid wedges across CDXML save/reload.
- **Safer Windows uninstaller**: NSIS uninstall removes only JChemDraft's own files and runtime subdirectories rather than recursively deleting arbitrary files inside `$INSTDIR`.

## [0.6.0] - 2026-12-04

### Added
- **Bilingual Chinese / English UI** with language preference in `Edit → Settings…` (`Ctrl+,`) and automated `JCHEMDRAFT_I18N_REPORT=1` coverage check.
- **Responsive layout**: wrapping `FlowLayout` toolbars, collapsible right quick drawer, minimum window ~560 × 420, and blank initial document.
- **Ring & pen-curve shading**: solid, shaded, and faded fill styles rendered identically on Vulkan GPU and SVG/PDF/PNG export.
- **Rotatable pen arrows and reaction arrows** via the unified selection rotation handle.
- **Enhanced CDXML interoperability**: bold-and-thin ring doubles, hollow/retrosynthetic/equilibrium arrows, fluorescent highlights, `ColoredMolecularArea` ring fills, shaded pen shapes, and suppression of hidden atom-number/stereo tags.

## [0.5.0] - 2026-12-03

### Added
- Multi-document windows with independent undo histories and window switcher menu.
- Bidirectional CDXML import/export, implicit hydrogen placement rules, native macOS arm64 / Linux x86_64 / Windows x86_64 packaging scripts, and headless `--export` CLI mode.
