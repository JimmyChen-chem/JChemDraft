# Changelog

All notable changes to **JChemDraft** are documented in this file.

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
