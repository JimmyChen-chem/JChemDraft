![jchemdraft_icon](figures/jchemdraft_icon.png)

# JChemDraft User Manual

Version: 2.0.0

By Jimmy Chen

For Windows x86_64, macOS on Apple Silicon, and Linux x86_64

![main_window](figures/main_window.png)

Just for Chemical Draft.

Copyright © 2026 Jimmy Chen | License: GNU GPL-3.0-or-later | Website: www.hajimmy.top/jchemdraft

## Introduction

![feature_overview](figures/feature_overview.png)

Interface and feature overview of JChemDraft.

JChemDraft is a free, open-source application (GNU GPL-3.0-or-later) for drawing chemical structures, designed for practicing chemists and for teaching. It provides a flexible 2D drawing environment across platforms. Its C++20 rendering engine and Qt 6 interface support Vulkan graphics acceleration. Optional SMILES/InChI conversion and 2D/3D coordinate layout invoke the external Open Babel (`obabel`) command-line tool via process isolation.

- **Publication styles.** Apply the built-in ACS 1996, Nature, Science, RSC or Wiley style to set bond lengths, line widths and type sizes in one step.
- **Copy and paste.** Copy high-resolution vector drawings directly into slides or manuscripts. See the Copy As section for additional export options.
- **Keyboard shortcuts.** Hover over an atom or bond to change an element, add a functional group, change a bond type or fuse a ring without switching tools.
- **Reactions and mechanisms.** Draw reaction arrows, curved electron-pushing arrows, single-electron fishhook arrows, retrosynthetic arrows and transition-state brackets. Add text for reaction conditions.
- **Stereochemistry.** Draw wedge bonds, chair conformations and Newman projections, assign `(R)/(S)` and `(E)/(Z)` descriptors automatically, and rotate a structure in 3D on the page.
- **Chemical calculations and laboratory recording.** Calculate molecular formulas, exact masses (full Z=1–92 periodic table and exact isotopes) and elemental composition, generate GPU-accelerated interactive reaction stoichiometry tables (with a built-in reagent abbreviation library, purity/density/volume coupling and ELN export) and balance equations. Other tools include ¹H NMR previews, TLC plates and mass-spectral fragmentation.
- **Multiple documents.** Open as many documents as needed. Each has its own window and undo history. Windows can be narrowed to about 560 × 420 pixels. Toolbars wrap and the right panel collapses for macOS Split View, Windows Snap or side-by-side work.
- **Language.** Under Settings, open Language and choose Follow system, Chinese or English. Follow system is the default. A system language other than Chinese or English uses the English interface.
- **File formats.** Read and write `.cdxml`, `.mol`, `.sdf` and SMILES. CDXML import preserves ChemDraw subscripts, superscripts, bold text, curved arrows, frames, abbreviated groups, bold ring double bonds, hollow retrosynthetic arrows, highlights, ring colors and shaded pen shapes. Export to SVG, multipage PDF, PNG or JPEG.
- **Graphics acceleration.** The GPU draws the vector graphics in one pass. Discrete GPUs use dedicated video memory. Apple Silicon uses zero-copy access to unified memory. If no suitable GPU is available, the application switches to its multicore software canvas.

| **Platform** | **Package** | **Minimum requirements** |
| --- | --- | --- |
| Windows | `JChemDraft-2.0.0-Windows-x86_64-Setup.exe` | 64-bit Windows 10 or 11 |
| macOS | `JChemDraft-2.0.0-macOS-arm64.dmg` | Apple Silicon (M1 or later), macOS 14 or later |
| Linux | `JChemDraft-2.0.0-Linux-x86_64.tar.gz` | x86_64, X11 or Wayland. See the package notes for the glibc version. |

The Linux package lists its minimum glibc version in README.txt. Ongoing maintenance focuses on Linux and macOS. Future Windows updates are not guaranteed.

### What's New in v2.0.0

- **One-Click 2D → 3D Stereochemical Launching and Dedicated 3D Quantum Workbench.** Click the prominent `3D` button on the left 2D tool palette (or press `Ctrl+Shift+3` / `⌘⇧3`) to convert the selected 2D structure—or the entire canvas, automatically capping severed boundary bonds with hydrogens—into 3D coordinates via analytical UFF optimization while preserving `(R)/(S)` wedges and `(E)/(Z)` double-bond stereochemistry in a new 3D workbench window.
- **Main-Viewport-First Layout, Auto-Sinking Peer Tool Windows (`Pin on Top`), Full 3D Adaptive Resizing, and Unified `4×4` Icon Toolbox.** The central 3D Vulkan viewport occupies **100% of the main workspace** beneath a compact, two-row adaptive native header bar (with quick-access **Inquire**, **Build**, **Lasso**, and **Delete** mode buttons and zero overflow down to 580 px width). All five secondary 3D tool windows (Modeling Toolbox, Render & Material Studio, Coordinate Editor, Orbital/ESP Window, and Curves/Spectra Window) operate as independent top-level peers that **automatically sink behind the main 3D window** when you return to the canvas—each with a per-window **Pin on Top** toggle (default off)—and resize adaptively across split-screen and widescreen layouts just like the 2D main window. The Modeling Toolbox integrates the `4×4` vector-icon grid, adaptive `Z=1–118` Periodic Table (highlighted active element + clickable **visual coordination-geometry fragment strip** + golden **Link-Point** 3D preview), Rings & R-Groups, **SmartSlide** sliders, and Hydrogen/`Bq` actions.
- **VMD-Style Vulkan 1.2 GPU Rendering, `CPK`/`Lines`, and 13 Live GPU Materials.** Hardware Vulkan 1.2 sphere, cylinder, and mesh shaders add VMD `CPK` and `Lines` display modes alongside Ball & Stick, Licorice, Space-Filling VDW, and Backbone Tube, with live Sphere Scale, Bond Radius, Multiple Bonds, and H/H-Bond controls; 5 coloring methods (`Element CPK`, `VMD Classic` cyan carbon, Partial Charge, Atom Index, and Fragment); and **13 GPU surface materials** (`AOChalky`, `AOShiny`, `AOEdgy`, `Opaque`, `Glossy`, `HardPlastic`, `BrushedMetal`, `MetallicPastel`, `Edgy`, `EdgyShiny`, `Goodsell`, `Glass`, and `Custom`) featuring analytical GPU steric Ambient Occlusion (AO), Fresnel angle-modulated Glass translucency, Depth Cueing Fog, and interactive key-light azimuth/elevation controls.
- **Exact Depth-Prioritized Picking, Right-Click Atom Labels (`C` / `(7,C)`), and `Settings → Color` Customization.** Picking, deletion, and lasso selection act on the displayed trajectory or vibrational normal-mode frame with exact rendered multiple-bond stick geometry, inside-VDW exit-hit support, and depth-prioritized atom vs. bond arbitration. Right-clicking anywhere in the 3D viewport toggles global atom element symbols (`C`) or 1-based file atom serial indices (`(7,C)`), while **Settings → Color** (or **Colors…** on the 3D header bar) lets you customize label text color, halo outline, font size, and per-element 3D rendering colors across `Z=1–118`, `Bq`, and `X`.
- **Unrestricted Quantum Chemistry Building, Hydrogen Toolkit, and Ghost/Dummy (`Bq` / `El-Bq` / `X`) Probes.** Splicing imposes zero formal-valence restrictions so pentacoordinate transition states (`0.5` half-bonds), hypervalent main-group centers, quaternary ammoniums, and organometallic complexes can be assembled freely. Dedicated menus provide open-valence H addition (strictly freezing existing heavy-atom coordinates), unrestricted `+1 H` addition, H-only UFF position cleanup, H stripping, 1-click `Bq` placement, **NICS(0)** ring-centroid `Bq`, **NICS(1)/NICS(d)** ring-plane normal ± d twin `Bq` probes, geometric dummy `X` centroids, and `El-Bq` (ORCA `El:`) counterpoise basis-ghost toggling.
- **Camera View vs. Real `Option/Alt` 3D Coordinate Editing and Bidirectional `Z-Matrix` I/O.** Clearly separates camera-only orbit/pan/zoom from `Option/Alt`-modified real 3D coordinate rotation, plane translation, and depth shifting on selected atoms or fragments, paired with live cell editing in both Cartesian `XYZ` and Internal `Z-Matrix` formats (exact in-frame NeRF reconstruction; metadata-only undo/redo for isotopes, fragment IDs, and freeze flags preserves attached wavefunctions and orbital surfaces) and Cartesian/`Z-Matrix` export and import for Gaussian 16 (`.gjf`) and ORCA 6 (`.inp`).
- **Vulkan 1.2 Compute-Shader Orbitals/Density/ESP, Plugin Wavefunctions, Full Trajectory Playback, and Adjustable-FWHM Spectroscopy.** Evaluates molecular orbitals, electron/spin densities, multi-shell clouds, and ESP-mapped surfaces on hardware Vulkan 1.2 compute shaders; includes instant built-in EHT orbital preview, optional `xtb` integration, and plugin loaders for `.fchk`, `.molden`, `.cube`, `.chk`, and `.gbw`; provides synchronized Opt / IRC / PES Scan / Freq playback (**Forward, Reverse, Bounce, Loop, `1–120 FPS`, and `1–50` frame stride**), an autonomous **Dipole μ** visibility toggle (off by default), live isotope Eckart Hessian recomputation, imaginary-mode TS displacement nudging, and broadening-adjustable (**FWHM**) IR, UV-Vis, and ECD spectra.

### Previous Release Highlights (v1.0.1)

- **Smooth Arrow Finish, Instant Blank-Click Release, and Circular-Arc Midpoint Curvature Handle.** Finishing an arrow drag now ends cleanly without auto-selecting the new arrow or leaving sticky selection handles, and explicitly selected arrows deselect on a single click on blank canvas. Selecting any preset circular-arc arrow (CW/CCW `90°/120°/180°/270°`) displays an interactive midpoint handle directly on the curve; dragging it reshapes overall curvature smoothly across both sides of the chord (hold `Shift` to snap to preset sweep angles).
- **Text Box Word-Wrap Reflow (Canvas Selection and Live Inline Editor).** Dragging the corners or edges of a sole-selected text box on the canvas adjusts box width and height and reflows existing written text without scaling font size (pinning the opposite edge or corner even when rotated), while multi-object selection scaling still scales font size and box geometry proportionally. Dragging the right, bottom, or bottom-right grips inside the live inline editor adjusts wrap width and box height for subsequent typing, with full CDXML `WordWrapWidth` and `LineStarts` interoperability.
- **Element-Aware Charge and Symbol Targeting on Multi-Element Atom Labels.** Hovering with a charge, radical, or lone-pair tool over multi-element labels (such as `HI₃`, `COOH`, or `NH₂`) identifies each chemical element and highlights the hovered element. Placed symbols anchor collision-free to that specific element, stay attached through rotation, mirroring, bond edits, and bidirectional condensed-group reversals (`COOH` $\leftrightarrow$ `HOOC`), and round-trip via standard CDXML `<graphic GraphicType="Symbol">`.

### Previous Release Highlights (v1.0.0)

- **Drag-and-Drop Import and On-Canvas Image Editing.** Drag `.cdxml`, `.mol`, `.sdf`, `.svg`, or raster images (PNG, JPG, BMP, GIF, TIFF) directly onto the canvas, or insert images via **File → Insert Image…**. Inserted images render through the Vulkan GPU pipeline and support free rotation via the top handle (`Shift` 15° snap and context-menu quick angles), 4-corner proportional scaling, 4-edge independent stretching (opposite-edge pinning when rotated), interactive on-canvas cropping (`Enter` to apply, `Esc` to cancel, full undo), and `Ctrl+X`/`Ctrl+C`/`Ctrl+V` cut, copy, and paste, with CDXML `<embeddedobject>`, SVG, and PDF export compatibility.
- **Cross-Window and External Clipboard Interoperability.** Copy and paste editable chemistry across JChemDraft windows and external chemical editors (CDXML / MDL), recover embedded structures from PNG `iTXt` and SVG `<metadata>` payloads (double-click embedded-chemistry images on the canvas to unpack them in place), and on macOS publish native Cocoa clipboard images alongside the editable PNG metadata for seamless pasting into Keynote, PowerPoint, and Word.
- **Editable Auto-Added Hydrogens.** Retains automatic implicit-hydrogen placement while letting you delete or adjust displayed hydrogens directly in the inline atom editor (for example `BrH` → `Br` on a dashed transition-state bond, or `OH` → `O` and `NH₂` → `NH`), persisted via CDXML `NumHydrogens` and MDL V2000 explicit valence.
- **Clockwise and Counter-Clockwise Arc Arrows and 1e⁻/2e⁻ Pushers.** Expanded the Arrows and Atom Mapping palette to a `3×6` grid offering both clockwise and counter-clockwise `270°/180°/120°/90°` circular arcs and both clockwise and counter-clockwise single-electron (`•`) and lone-pair (`••`) curved pushers, with live `Shift` direction flip while dragging.
- **Universal Horizontal and Vertical Mirror Flip.** Extended `Ctrl+Shift+H` and `Ctrl+Shift+V` (and the context menu) to mirror non-structure canvas objects—reaction arrows (reversing arc convexity and fishhook handedness), pen curves, frames, brackets, orbitals (including d/f phase masks), symbols, captions, TLC plates (reversing lanes horizontally), stoichiometry tables, and rotated images.
- **Page Reduction, Bidirectional Scrollbars, Configurable Update Checker, and Layout Fix.** Added `- Right` and `- Below` page-reduction controls (with confirmation before deleting non-empty pages and a 100-page ceiling), synchronized horizontal and vertical canvas scrollbars, startup and manual GitHub Releases update checking in Settings (with configurable endpoint and network hints), and fixed right-sidebar compression when opening large multi-page `.cdxml` files.

## Installation and startup

### Windows

1. Double-click `JChemDraft-2.0.0-Windows-x86_64-Setup.exe` and follow the installer. The default installation is under the current user's directory and requires no administrator privileges.
2. The installer creates a Start menu entry and a desktop shortcut, and associates `.cdxml` files with JChemDraft.
3. To uninstall, find JChemDraft under Settings → Apps, or run `Uninstall.exe` in the installation directory.

### macOS

1. Double-click `JChemDraft-2.0.0-macOS-arm64.dmg` and drag JChemDraft onto the Applications folder beside it. If you have an older version, quit it first and choose Replace when prompted.
2. The application carries an ad-hoc signature. On first launch macOS may report that the developer cannot be verified.
    - On macOS 15 or later, double-click JChemDraft once. If macOS blocks it, open System Settings → Privacy & Security, click **Open Anyway** near the bottom of the page and enter your password to confirm.
    - On macOS 14, right-click JChemDraft in Applications, choose **Open**, and click Open in the dialog.
    - After the first launch you can open JChemDraft by double-clicking it.
3. If macOS still blocks the application, you can run this command in Terminal: `xattr -dr com.apple.quarantine /Applications/JChemDraft.app`
4. For macOS equivalents of Windows and Linux shortcuts, see the macOS shortcut reference. For example, `Ctrl` generally corresponds to `⌘` on Mac.

### Linux

1. Extract the package with `tar -xzf JChemDraft-2.0.0-Linux-x86_64.tar.gz`.
2. **Run without installation.** Open the extracted `JChemDraft` folder and double-click `jchemdraft` or `JChemDraft.desktop`. You can also run `./jchemdraft` from a terminal in that folder.
3. **Install for your account (optional).** Run `./install.sh` from the extracted folder. This adds JChemDraft and its chick icon to the applications menu and associates `.cdxml`, `.mol` and `.sdf` files with the program.
4. To uninstall, run `./uninstall.sh`. The uninstaller also supports custom locations, as shown below.

Choose an installation directory and shortcut options to suit your setup.

```bash
# Extract anywhere. To use ~/Apps, create it first with mkdir -p ~/Apps.
tar -xzf JChemDraft-2.0.0-Linux-x86_64.tar.gz -C ~/Apps

# From the extraction directory (~/Apps above), enter the program folder.
cd JChemDraft

# A. Install in ~/JChemDraft for the current user; no administrator needed.
./install.sh

# B. Choose your own destination in place of ~/Apps/JChemDraft.
./install.sh --prefix ~/Apps/JChemDraft

# C. Add the chick desktop shortcut to either installation.
./install.sh --desktop
./install.sh --prefix ~/Apps/JChemDraft --desktop

# D. Install for all users in /opt/JChemDraft (administrator password).
sudo ./install.sh
```

> **Choose the destination carefully.** The `--prefix` directory becomes JChemDraft's application directory. The installer accepts a new directory, an empty directory, or a previous JChemDraft installation. If you select a folder containing other files, such as `~/Documents`, the installer stops before changing or deleting anything. Choose a new folder such as `~/Apps/JChemDraft` and try again.

You can also specify where to uninstall from.

```bash
# Find the installation made by install.sh, including a custom --prefix.
./uninstall.sh
./uninstall.sh --prefix ~/Apps/JChemDraft   # Or specify the directory
```

> **GNOME desktop.** GNOME hides desktop icons by default. Search for JChemDraft in Activities, or right-click its dock icon and choose Pin to Dash.

### Opening files and using the command line

- Double-click a `.cdxml`, `.mol` or `.sdf` file in the file manager. Each document opens in its own window. An untouched blank window is reused. If the document is already open, its window comes to the front.
- Run `jchemdraft filename.cdxml` to open a file. You can supply several filenames, as in `jchemdraft a.cdxml b.mol`. Each opens in a separate window.
- For batch work, use `jchemdraft filename.cdxml --export output.png` to export without opening a window. The output extension selects the format: `.svg`, `.pdf`, `.png` or `.jpg`.
- Run `jchemdraft --probe-gpu` to list Vulkan-capable GPUs, the memory strategy for each and the GPU selected for use.

## The drawing window

The drawing window contains the following controls and work areas.

| **Area** | **Location** | **Contents** |
| --- | --- | --- |
| Menu bar | Top | File, Edit, Structure, Page & View, Window and Help. |
| Line formatting | First toolbar | Start and end arrowheads, line style, arrowhead size, line width, ink color and highlight color. |
| Text and styles | Second toolbar | Font, size, bold, italic, subscript, superscript, automatic formula subscripts, journal style, bond length and angle, Snap, Undo, Redo, Copy As and Export. |
| Tool palette | Left | Drawing and selection tools. A small triangle in the lower-right corner opens the full palette. |
| Canvas | Center | A4 pages with centimeter rulers and synchronized horizontal and vertical scrollbars. Add or remove pages to resize the grid. |
| Quick panel | Right, collapsible | Ring fill colors and Flat, Shaded or Faded styles. Molecular formula, exact mass, elemental analysis, built-in templates, conversion between structures and IUPAC names, and controls for adding or removing pages (`+ Right`/`+ Below`, `- Right`/`- Below`). |
| Status bar | Bottom | Zoom level, page count, tool hints, and the current document's molecular formula and molecular weight. |

The left tool palette contains these tools, from top to bottom.

| **Icon** | **Tool** | **Use** |
| --- | --- | --- |
| Four-way arrow | Hand tool | Drag blank space to pan. Press and drag an atom to move it. Hold `Space` to pan temporarily. |
| Lasso | Lasso | Draw a freehand selection. Click to select one atom or bond, or double-click to select the molecule. |
| Dashed box | Marquee | Drag a rectangle around atoms, bonds, text, arrows, brackets, curves, orbitals and other objects. |
| Globe | 3D rotation | Rotate a molecule in 3D on the page or turn a substituent about a single bond. |
| Eraser | Eraser | Click or drag across atoms, bonds, text, stereochemical labels or TLC spots to erase them. |
| Highlighter | Highlighter | Highlight the area beneath bonds and atom labels. |
| Curved pen | Curve pen | Draw a smooth freehand curve or place spline points individually. |
| A and caret | Text | Click an atom to edit its label. Click blank space to add a text box. |
| Slanted line | Bonds (panel 1) | Draw bonds. Expand the palette for 24 bond types. |
| Zigzag chain | Carbon chain | Drag a chain to the desired length. The carbon count updates as you drag. |
| Hexagon | Rings | Three- to eight-membered rings, benzene, chair forms, Newman and sawhorse projections, norbornane and indole. |
| Filled hexagon | Ring fill | Click inside a ring to give it a soft background color. |
| Circled plus | Charges and symbols (panel 2) | Charges, dipoles, radicals, lone pairs and automatic numbering. |
| Figure eight | Orbitals (panel 3) | 34 atomic, hybrid and bonding orbitals. |
| Arrow | Arrows (panel 4) | Reaction arrows, arc arrows, electron-pushing arrows and atom mapping. |
| Box | Lines, arcs and shapes (panel 5) | Graphic lines, fixed-angle arcs, ovals and rectangular frames. |
| Brackets | Paired brackets | Transition states `[ ]‡`, polymers `[ ]n`, square brackets `[ ]`, curly braces `{ }` and parentheses `( )`. |
| TLC plate | TLC and laboratory recording tools | TLC plates with automatic Rf values, mass-spectral fragmentation, retrosynthetic disconnections, and the GPU-accelerated Reaction Stoichiometry Table marquee tool. |

## Drawing basics

### Drawing bonds and atoms

1. Select Bonds in the left tool palette.
2. Click in blank space to place a bond, or press and drag to set its direction.
3. Click an existing atom to grow a bond according to the 120° rule. Click an existing single bond to change it to a double or triple bond.
4. Hover over an atom and press `1`, `2` or `3` to grow a single, double or triple bond, respectively. These shortcuts work **with any tool selected**.

### Rings and carbon chains

- **Rings.** Click blank space to place a separate ring, an atom to make a spiro connection, or a bond to fuse a ring. Hover over a bond and press `a` to fuse benzene, `z` for cyclopentadiene, or `4`–`8` for a four- to eight-membered ring.
- **Conformations and projections.** The ring palette includes left- and right-leaning cyclohexane chairs, staggered and eclipsed Newman projections, sawhorse projections, norbornane with automatic gaps at 3D bond crossings, and indole.
- **Carbon chains.** Drag to draw the zigzag backbone of a straight-chain alkane. A live label shows the carbon count from `C1` to `C32`.

### Drawing naphthalene and an edge-on six-membered ring

1. Place a benzene ring on the canvas. Hover over the midpoint of any outer bond and press `a`, or click that bond with the benzene tool. The two six-membered rings share two carbon atoms and one bond. Naphthalene has ten carbon atoms and five double bonds in its Kekulé form, with molecular formula C₁₀H₈.
2. To draw the perspective view on the right, start with a six-membered ring. Select the Hand tool (the four-way arrow at upper left) and drag individual unselected vertices to bring the front and back edges closer together. Hover over the middle of the front bond and press `b` to make it bold. Hover over each of the two side bonds in turn and press `w` to make a solid wedge. If a wide end points outward, press `w` on that wedge again to reverse it.
3. Hover over the middle of the bold front bond and press `2`. The front edge keeps its width and a thin line appears inside the ring. Press `2` over the midpoint of the ordinary back bond to add the second double bond.

![fused-perspective](figures/fused-perspective.png)

Kekulé structure of naphthalene (left) and a six-membered ring viewed edge-on (right).

### Atom labels and text

- Select Text, or press `t` over blank space. Click an atom and type its new label, such as `OH`, `NHBoc` or `CO2Et`. Press `Enter` or click outside the editor to confirm. Chinese input methods are supported.
- Click blank space to insert a separate text box for reaction conditions such as `Pd(PPh3)4 (5 mol%)`.
- Enable “Auto-subscript formula digits” to subscript the digits in formulas such as `CO2Et` and `H2O`. Ordinary numbers such as “5 mol%” keep their formatting.
- On the upper toolbar, use `X₂` and `X²` for subscript and superscript, or `B` and `I` for bold and italic.
- Editing an atom label or text box opens a small toolbar on the canvas. Its first row has `B`, `I`, `X₂`, `X²`, font size, ✓ (confirm) and × (cancel). The second row offers Color presets and a Custom… option. Select a range of text to format just those characters. Click the same formatting button again to turn it off.
- The hydrogen label on a heteroatom such as N, O, S or P follows the direction of its bonds. With space on the right the label reads `NH`, and with space on the left it reads `HN`. When bonds occupy both sides, as for nitrogen at the top or bottom of a ring, H appears directly above or below the element on its open side.
- **Editable auto-added hydrogens (1.0.0).** Changing an element or switching a bond to a dashed transition-state bond still adds implicit hydrogens automatically (such as `BrH`). To remove or adjust a displayed hydrogen, click the atom in inline text editing and edit it directly (for example `BrH` → `Br`, `OH` → `O`, `NH₂` → `NH`, `¹⁵NH₂` → `¹⁵NH`, or `NH₃⁺` → `N⁺`). Explicit hydrogen overrides persist across CDXML (`NumHydrogens`) and MDL V2000 files.
- In condensed groups such as a vertically drawn `Ph—B(OH)2`, the attachment atom aligns automatically with the bond endpoint.
- **Text box word-wrap reflow and rotation (1.0.1).** Select a single text box on the canvas to reveal its top rotation handle (hold `Shift` for 15° steps) together with corner and edge reflow handles: dragging them changes box width and height and re-wraps existing text without scaling font size (pinning the opposite edge or corner when rotated), whereas multi-object selection scaling continues to scale font size and box geometry together. While editing inside the live inline text box, drag its right, bottom, or bottom-right resize grips to set wrap width and box height for subsequent typing (independent of the top formatting toolbar width), then press `Enter` to commit or `Esc` to cancel.

### Line styles, colors and arrowheads

The first toolbar row applies its settings to the selection and to objects you draw next.

- **Start and end arrowheads.** Set them independently to draw lines or curves with one arrowhead, two, or none. Choices include solid arrowheads, left and right single-barb heads for one-electron arrows, and hollow retrosynthetic arrowheads.
- **Line style.** Choose solid, dashed, dotted or wavy lines. For curves and curved arrows, dash and dot placement uses **equal divisions of the total arc length**. Stretching the curve or moving its anchors preserves even dashes and spacing without leaving partial dashes at the ends.
- **Arrowhead size.** Set a scale factor, or select an arrow and drag its green wingtip handle to resize the head.
- **Line width.** Choose 0.15–6.00 pt in 0.05 pt steps.
- **Ink color.** Choose black, red, blue, green, purple or orange, or select a custom color.

### Ring fills and highlights

- **Ring fill.** Choose the ring fill tool and click inside a ring, or hover inside it and press `G`. The fill uses the soft color selected in the right-hand palette and moves or rotates with the molecule.
- **Ring shading.** Choose Flat, Shaded or Faded below the palette. Shaded gives a three-dimensional gradient with a highlight at the upper left and color around the edge, as in ChemDraw. Faded keeps the color at the edges and fades toward the center. Select filled rings and click a style to change them together. To change a ring's style or color, or remove its fill, right-click a bond in that ring and open Ring Fill / Ring Shadow.
- **Pen shape shading.** Use the pen curve tool to trace a closed outline around a ring, placing one point at a time. Right-click the curve and choose Pen Shape Fill / Shadow to apply a solid, shaded or faded fill. Set its color and choose whether the outline is visible. The fill appears beneath the structure, leaving bonds and atoms visible.
- **Highlighting.** Select the highlighter and click or brush over bonds or atom labels. On export to an image with a transparent background, overlapping highlights merge without dark patches. Click Clear to remove highlighting.

## Expanded tool palettes

Press and hold a tool button marked with a small triangle on the left toolbar, or click the triangle to open its palette.

### Bond palette (24 types)

| **Category** | **Bond types** |
| --- | --- |
| Standard | Single, double, triple, quadruple, quintuple and sextuple bonds. |
| Stereochemical | Solid wedge, hashed wedge, hollow wedge, zigzag wedge, wavy wedge, bold bond, hollow bold bond and parallel-hashed bond. |
| Special | Zero-order dotted bond, partial single bond, wavy bond, zigzag bond, order-1.5 resonance bond, dashed resonance double bond, bold and thin double bond, and crossed double bond for unspecified cis/trans geometry. |
| Coordination and electrons | Dative bond (→), which preserves the implicit hydrogen count, and electron-pair bond (••). |

### Charges, symbols and numbering (14 tools)

| **Category** | **Tools** |
| --- | --- |
| Charges | Positive (⊕), negative (⊖), partially positive (δ+) and partially negative (δ−). |
| Electrons and symbols | Lone pair (••), radical (•), radical cation (•+), radical anion (•−), rotatable Lewis lone-pair bar and asterisk (`*`). |
| Automatic numbering | Choose a sequence such as 1,2,…, I,II,…, a,b,… or α,β,…. Each click places the next label. |

**Element-aware targeting on multi-element labels (1.0.1):** Hovering over a multi-element atom label (such as `HI₃`, `COOH`, or `NH₂`) with a charge, radical, or lone-pair tool detects each individual chemical element and highlights the hovered target. Clicking anchors the symbol collision-free to that specific element instead of the entire label box, and keeps it pinned to the same logical element across rotation, flipping, bond changes, and bidirectional group reversals (`COOH` $\leftrightarrow$ `HOOC`).

### Orbitals (34 tools)

The palette includes s, p and d orbitals, the d<sub>z²</sub> orbital with its equatorial ring, a six-lobed f orbital, f<sub>z³</sub>, and an sp³ hybrid with major and minor lobes. It also includes a single teardrop lobe and single- or double-ellipse π bonding orbitals. Orbital styles include the following.

- **Hollow** draws the outline only.
- **Shaded** uses a highlighted gradient to convey depth. SVG export preserves the gradient as vector artwork.
- **Solid** fills the orbital with a solid color.

Click and drag to place an orbital and set its orientation and size in one movement.

### Arrows and atom mapping (3×6 palette, 18 tools)

The three menus at the top set the start arrowhead, shaft style and end arrowhead. Shaft styles include the crossed (×) and double-slash (`//`) marks. The `3×6` grid below the menus provides 18 reaction, clockwise/counter-clockwise arc, and electron-pushing arrows:

| **Arrow or tool** | **Use** |
| --- | --- |
| Atom mapping (`[1]`→`[1]`) | Identify corresponding atoms in reactants and products. |
| CW / CCW 270°, 180°, 120° and 90° arc arrows | Show clockwise or counter-clockwise catalytic cycles and curved mechanisms. |
| Straight reaction arrow | Draw a standard reaction step. |
| Retrosynthetic arrow (⇒) | Show a retrosynthetic step. |
| Hollow block arrow | Emphasize a process or its direction. |
| Equilibrium arrow (⇌) | Show a reversible reaction. |
| CW / CCW single-electron fishhook arrows (•) | Track one electron in a radical mechanism in either orientation. |
| CW / CCW lone-pair curved arrows (••) | Track two electrons in a polar mechanism in either orientation. |
| Bond-forming double fishhook arrow | Show two radicals forming a bond together. |

Hold `Shift` while dragging an arc or electron-pushing arrow to flip its curvature live. Releasing the mouse finishes arrow drawing cleanly without auto-selecting the arrow or leaving sticky handles. When an arrow is explicitly selected, clicking blank canvas once releases it immediately; for any preset circular-arc arrow, dragging the midpoint handle on the curve bends its overall sweep smoothly across both sides of the chord (hold `Shift` to snap to preset sweep angles).

### Lines, arcs and frames (20 tools)

| **Category** | **Options** |
| --- | --- |
| Graphic lines | Solid, dashed, wavy and zigzag lines. These are drawing objects and add no bonds or carbon atoms to the structure. |
| Fixed-angle arcs | 90°, 120°, 180° and 270°. Hold `Shift` to reverse the direction of curvature. |
| Frames | Ellipses, rectangles and rounded rectangles. Choose a plain, dashed, drop shadow or shaded gradient style for each. |

## Selecting, moving and arranging objects

### Making a selection

- With the **Hand tool**, click an atom to select it, or drag an unselected atom to reposition it. Double-click an atom to select the connected fragment, then drag the selection to move the fragment. Drag on blank canvas to pan the page.
- With the **Lasso** or **Marquee** tool, click an atom or bond to select it individually.
- Double-click a molecule, text box, frame, bracket, arrow or orbital to select the whole object. An empty frame also responds to a double-click inside it. Keep the button down on the second click to drag immediately.
- Drag a lasso or rectangular marquee around objects to select everything in that region.
- `Shift`-click an object to add it to or remove it from the selection. Click blank space to clear the selection.
- Press `Tab` or `Shift+Tab` to cycle forward or backward through the molecules on the canvas.
- Press `Ctrl+A` to select all objects.

### Moving, rotating and copying

- Drag a selection to move it. Alignment guides appear as it approaches other structures. To turn off snapping, switch off **Snap** in the top toolbar.
- Nudge a selection by 1 pt with an arrow key, or by 10 pt with `Shift` and an arrow key.
- The selection has a rotation handle and a pivot (⊕). Drag the pivot onto any atom. Hold `Shift` while dragging the handle to rotate in 15° increments. `Alt` with ↑ or ↓ rotates by ±15°. `Alt` with ← or → rotates by ±1°.
- **Hinge rotation** uses the attachment point as the pivot when only part of a molecule, such as a substituent, is selected. The connecting bond retains its length and unselected rings keep their shape.
- **Pen curves and arrows** also have a rotation handle above their selection frame (introduced in 0.6.0). Select a pen-drawn curve with an arrowhead or a reaction arrow, then drag the handle. The arrowhead follows the direction of the curve at its end. Hold `Shift` for 15° increments. A curve and a molecule selected together rotate about a common pivot.
- Hold `Ctrl` and drag to duplicate the selection.
- Use `Ctrl+Shift+H` for a horizontal reflection or `Ctrl+Shift+V` for a vertical reflection. Reflecting a chiral structure produces its enantiomer and reverses explicit double-bond side alignment. Since 1.0.0, mirror flipping also applies to all non-structure objects: reaction arrows (reversing arc convexity and fishhook handedness), pen curves, frames, brackets, orbitals (including d/f phase masks), symbols, text boxes, TLC plates (reversing lane order horizontally), stoichiometry tables, and rotated images.

### Alignment and spacing

Open **Structure → Align and Distribute** or use the context menu.

- Align left, right, top or bottom edges, or align centers horizontally (`Ctrl+Shift+M`) or vertically.
- Select at least three objects to distribute them with equal horizontal or vertical gaps.

### Bond lengths and angles

- Select two bonded atoms, then enter the exact bond length in the top toolbar.
- Select three consecutively bonded atoms to display the arc and value of ∠ ABC. Enter a new angle directly. The ring portion stays fixed when the angle is adjusted.

## Keyboard shortcuts

Hover over an atom or bond and press the key without switching tools. The shortcuts follow conventions familiar to ChemDraw users.

### With the pointer over an atom

| **Key** | **Effect** | **Key** | **Effect** |
| --- | --- | --- | --- |
| `1` / `2` / `3` | Add a single, double or triple bond. | `o` or `q` | O |
| `n` | N | `s` | S |
| `p` | P | `f` | F |
| `l` or `Shift+C` | Cl | `b` | Br |
| `Shift+B` | B | `i` | I |
| `h` | H | `d` | D (deuterium) |
| `Shift+S` | Si | `Shift+L` | Li |
| `9` | Add a gem-dimethyl branch. | `0` | Add a cis bond in a ring-like arrangement. |
| `Space` | Enter a custom abbreviation such as `OTBS`. | `G` | Fill the ring at the pointer. |

### Functional group abbreviations

| **Key** | **Group** | **Key** | **Group** |
| --- | --- | --- | --- |
| `m` | Me | `e` | Et |
| `Shift+P` | Ph | `Shift+A` | Ac |
| `Shift+F` | CF₃ | `Shift+N` | NO₂ |
| `Shift+O` | OMe | `Shift+E` | CO₂Me |
| `Shift+Y` | Boc | `Shift+Q` | Fmoc |
| `Shift+H` | Cbz | `Shift+Z` | N₃ |
| `Shift+M` | MgBr |  |  |

Press `Ctrl+Shift+E` to expand abbreviations into full structures. You can also collapse a selected substituent back to an abbreviation.

### With the pointer over a bond

| **Key** | **Effect** | **Key** | **Effect** |
| --- | --- | --- | --- |
| `1` / `2` / `3` | Single, double or triple bond | `d` | Dashed transition-state bond |
| `Shift+D` | Order-1.5 transition-state bond | `w` | Solid wedge bond |
| `h` | Hashed wedge bond | `b` | Bold bond |
| `y` or `~` | Wavy bond | `l` / `c` / `r` | Align the double bond left, center or right. |
| `a` | Fuse a benzene ring. | `z` | Fuse a cyclopentadiene ring. |
| `4`--`8` | Fuse a four- to eight-membered ring. | `9` / `0` | Add a cyclohexane chair in either orientation. |

### Blank canvas and reactions

| **Key** | **Effect** |
| --- | --- |
| `Space` | Return to the selection tool. |
| `x` | Switch to the single bond tool. |
| `t` | Switch to the text tool. |
| `e` | Switch to the reaction arrow tool. |
| `Ctrl` with →, ←, ↑ or ↓ | Use the selected molecule as the reactant. Draw a reaction arrow in that direction and duplicate the molecule on the product side. Repeat to build a multistep synthesis. |

## Stereochemistry and 3D structures

### Wedge bonds and configuration

- For **absolute configuration**, draw a solid wedge (`w` or `Ctrl+B`) or a hashed wedge (`h` or `Ctrl+H`). Both bond types contribute to the assignment of (R) and (S) descriptors.
- For **relative configuration**, use a uniform-width bold bond, a parallel-hashed bond or a hollow wedge. These styles convey relative stereochemistry without assigning an absolute configuration.
- **SMILES import and export** preserve the stereochemistry encoded by `@` and `@@` at chiral centers.

### Assigning (R)/(S) and (E)/(Z)

- Right-click a stereocenter or a double bond to show or toggle its label. To label an entire molecule, choose **Structure → Assign Stereochemistry (R/S, E/Z)**.
- Each configuration label is a separate object. Select or drag it, edit the text, or change its color or font size. Right-click to restore the automatically assigned text and default position.

### Chair conformations, Newman projections and aromatic rings

- Place cyclohexane chairs and Newman projections directly from the ring palette. The foreground disk automatically obscures the rear carbon in a Newman projection.
- Press `Alt+K` to switch a benzene ring between its Kekulé structure and a central aromatic circle.

### Rotating structures in perspective

1. Select a molecule and press `Ctrl+Shift+D` (**Clean Up 3D**) to generate 3D coordinates and activate **3D Structure Perspective**.
2. Drag to rotate the molecule in three dimensions on the page. Hold `Shift` to constrain rotation to one axis. Drag a single bond to rotate the substituent on one side of it.
3. Press `Alt+D` to toggle depth cueing. Features closer to the viewer appear darker and more distant features lighter.
4. Crossing bonds are drawn with a gap in the rear bond. Use `F2` or `F3` to bring the selected bond forward or send it backward.
5. Choose **Flatten to 2D** to return the selected 3D structure to the plane of the page. Use `Ctrl+Shift+P` for a simple tilt that foreshortens the structure.

## Structure cleanup and validation

- **Clean Up 2D** regularizes bond lengths and angles in a hand-drawn structure and scales it to the current journal style. It avoids rotating the whole molecule by 180° and preserves existing `E/Z` and `R/S` configurations. Select a fragment such as `-CMe3` to clean up just that fragment while keeping the rest of the molecule in place.
- **Valence check** (`F7`) marks atoms that exceed their expected valence, such as pentavalent carbon, with a red box. The boxes are hidden on export. To suppress a specific warning, right-click the atom and choose “Ignore Valence Warning for This Atom.”
- **Multicenter coordination and variable attachments.** Add ηⁿ coordination sites for metals or attach a substituent at a variable position in a Markush structure.

## Reactions and mechanisms

- **Reaction arrows.** Choose an arrow type from the Arrows panel and drag to draw it. Use the Text tool to write reaction conditions above or below the arrow.
- **Electron movement.** Draw a curved arrow for a pair of electrons or a fishhook arrow for a single electron. Drag its control points to adjust the curvature.
- **Transition states and grouping brackets.** The Brackets panel offers `[ ]‡` for transition states, `[ ]n` for polymer repeat units, `[ ]` for square brackets, `{ }` for paired braces, and `( )` for parentheses. Paired delimiters are compatible with the ChemDraw CDXML values `BracketType="CurlyPair"`, `RoundPair`, and `SquarePair`. Use `d` or `Shift+D` for dashed or partial bonds in a transition state.
- **Set up a reaction.** Select the substrate and press `Ctrl + arrow key`.
- **Atom mapping.** Use the `[1]→[1]` tool to drag between corresponding reactant and product atoms. The tool assigns the mapping numbers.
- **Retrosynthetic disconnection.** Choose Structure → Retrosynthetic Disconnection and drag across the bond to disconnect. The program draws the two precursors and a retrosynthetic arrow.
- **Mass fragments.** Drag the mass fragmentation tool across a single bond to mark the cleavage and calculate m/z for the fragments on both sides.

## Chemical calculations and specialist tools

| **Tool** | **Where to find it** | **What it does** |
| --- | --- | --- |
| Formula and exact mass | Right sidebar / status bar | Displays the molecular formula, exact mass, [M+H]⁺, [M+Na]⁺, molecular weight, and elemental analysis as you draw. Use “Copy data” to copy the results. |
| Reaction stoichiometry table | TLC lab palette / selection context menu / Structure menu | Marquee-select a reaction (or use the current selection) to perceive arrows, reactants, conditions, and products, resolve reagent abbreviations, calculate linked equivalents, masses, moles, purity, and volumes, render on the GPU canvas, and copy to Word, Excel, or ELN templates. |
| Equation balancing | Structure menu | Calculates balancing coefficients for a reaction on the canvas. |
| Periodic table | Structure menu | Select an element or isotope, including ¹³C, ¹⁵N, D, and T. Mass calculations use the selected isotope. |
| Peptide builder | Structure menu | Builds a peptide with L or D stereochemistry from an amino acid sequence. |
| ¹H NMR preview | Structure menu | Displays chemical shifts and J-coupling patterns using a first-order approximation at 400 MHz. |
| TLC plate | TLC tool on the left | Draw a solvent front, baseline, and spots in multiple lanes. The tool calculates Rf values. Click inside the plate to add spots. Click a blank area to deselect the plate and return to the selection tool. Select TLC again to place another plate. Right-click to change the eluent, lanes, or spot colors, or show UV spots as open circles. |
| Structure to IUPAC name (`Ctrl+N`) | Right sidebar / Structure menu / context menu | Select a compound and press `Ctrl+N` to center its systematic name below the structure, with the appropriate italics. |
| Name or SMILES to structure | “Name / SMILES to structure” in the right sidebar | Enter a SMILES string, an English systematic IUPAC name, or a common compound or reagent name to generate a 2D structure with stereochemistry. |
| 2D molecular templates | Template library in the right sidebar | Choose from 372 structures in 25 categories, including amino acids, sugars, nucleotides, alkaloids, steroids, terpenes, and fullerenes. Choose an attachment atom or a bond for ring fusion and stamp the template onto the drawing. Local `.cdt` templates can also be loaded. |
| Journal styles | Structure → Load Journal Style | Choose from 14 built-in presets, including ACS 1996, Nature, Science of Synthesis, RSC, Wiley, and SYNTHESIS/SYNLETT, or import a local `.cds` style file. |

### Interactive Reaction Stoichiometry Table

Expand the **TLC laboratory-recording flyout** on the left toolbar and choose the **Reaction Stoichiometry Table** tool to drag a selection marquee around any drawn reaction, or select a reaction (or even a single reaction arrow) and right-click “Generate Stoichiometry Table from Selection” to build an editable, publication-formatted stoichiometry table:

- **Direction- and thickness-agnostic arrow perception.** Recognizes reaction arrows regardless of stroke thickness, style, or angle—including straight arrows, curved reaction arrows, start-tip-only arrows, `PenCurve` arrows, retrosynthetic arrows (automatically reversing material flow), and rotated Unicode arrow captions—while excluding resonance arrows (`↔` and double-headed straight arrows) and electron-pushing/fishhook pushers. Species are ordered along the reaction arrow, with `Reactants` on the left, `Products` on the right, all above/below arrow conditions grouped on the `Reactants` side, and adjacent opposite-charge ion pairs (such as `Na⁺` and `Cl⁻`) merged automatically into a single salt (`ClNa`).
- **Built-in reagent abbreviation library and disambiguation dialog.** Molecular weights (MW) are calculated directly from drawn structures or explicit formulas across the complete Z=1–92 periodic table (including lanthanide salts such as `PrCl₃`, exact isotopic masses such as `¹³CH₄`/`D`/`T`, bare metal cations such as `Fe³⁺`, and hyphenated alkyl groups such as `i-PrOH`/`t-BuOK`). Abbreviations (such as `DIPEA`, `HATU`, `TEA`, `TFA`, or `10% Pd/C (5 mol%)`) are looked up against a local library of about 200 organic reagents and solvents. When an abbreviation is unknown, matches multiple reagents, or offers a reference density, a confirmation dialog explicitly displays the mapped full name, Hill formula, MW, and an opt-in reference density checkbox, while allowing manual formula entry.
- **Global reactive stoichiometry calculator.** Designate any reactant as limiting (`Limiting?`) and edit any `Equivalents`, `Sample Mass`, or `Reactant Moles` cell to recalculate the entire table in real time, including theoretical product quantities (`Expected Mass`, `Expected Moles`) and `%Yield`. Entering `%Weight` compensates gross sample mass for reagent assay purity; entering `Density` or `Molarity` computes liquid/solution `Volume` bidirectionally; product columns also track `%Completion`, `Measured Mass`, and `Purity`.
- **Bounded progressive unit ladders.** Default input units are `g` (mass), `mol` (moles), `g/mL` (density), `mL` (volume), and `M` (molarity). Displayed values automatically scale along familiar laboratory ladders: mass `kg–g–mg` (e.g., `0.0001 g` displays as `0.10 mg` and `10000 g` as `10.00 kg`), moles `mol–mmol` (e.g., `0.0089 mol` displays as `8.90 mmol`, keeping `mmol` even for very small amounts), and volume `L–mL–μL` (using Greek `μ`).
- **Vulkan GPU rendering, canvas editing, and ELN export.** Inserted canvas tables use English headers and `Arial` 8.5 pt typography (thin outer border, vertical column dividers, and tracked italic `Reactants` / `Products` headers above the top rule) rendered natively through the single-draw-call Vulkan SDF pipeline with SVG 1.1 cell clipping. Drag to reposition, resize via corner handles, double-click (or press `Enter` when a single table is selected) to reopen the editor, or right-click to copy as a formatted Word table, Excel tab-separated values, or an ELN experimental template.

### Converting between IUPAC names and structures

JChemDraft integrates MIT-licensed Cambridge OPSIN 2.9.0 compiled ahead-of-time via open-source GraalVM Community Edition into a zero-JVM native helper (`jchemdraft-opsin`, bundled in Linux and macOS packages and automatically discovered at `tools/opsin/jchemdraft-opsin.exe` on Windows) for systematic name-to-structure parsing, paired with a C++20 bidirectional naming engine and an offline fallback dictionary of nearly 8,000 entries.

- **Name a selected structure (`Ctrl+N`).** Select an organic molecule with a selection box or a double-click, then press **`Ctrl+N`** or choose “Generate IUPAC Name Below Structure” in the right sidebar. The engine considers functional-group priorities, parent structures including fused, biphenyl, bridged, and spiro systems, the lowest set of locants, and `(R)/(S)` and `(E)/(Z)` stereodescriptors. It **centers the systematic name directly below the molecule**, italicizing stereodescriptors, heteroatom locants such as `N`, and prefixes such as `tert-`.
- **Draw a structure from an English name.** Accepted names include systematic substitutive names such as `(2R)-butan-2-ol`, `(2Z)-but-2-enoic acid`, `1,4-bis(2-chloroethyl)benzene`, `4-chloro-4'-methyl-1,1'-biphenyl`, and `N,N-dimethylethanamide`. Other examples include functional-class names such as `ethyl ethanoate` and `phenylboronic acid`, and common names of drugs, natural products, amino acids, and laboratory solvents.

## Pages, files, and export

### Pages and views

- Press `F5` for actual size (100%) or `F6` to fit the entire page in the window.
- Use the right sidebar or the Page & View menu to add pages (`+ Right` / `+ Below`) or remove trailing columns and rows (`- Right` / `- Below`, up to 100 pages total; a confirmation prompt protects non-empty pages from accidental deletion). You can also switch between A4 portrait and landscape.
- Synchronized horizontal and vertical scrollbars run along the canvas edges for navigating multi-page sheets. On a trackpad, pan with a two-finger swipe and zoom by pinching. With a mouse, zoom with `Ctrl + wheel` (`⌘ + wheel` on macOS).
- The style selector in the top toolbar switches between journal styles such as ACS 1996, Nature, Science, RSC, and Wiley. It scales bond lengths, line widths, and font sizes to match.

### Documents and windows

- **New.** File → New Document (`Ctrl+Shift+N`) opens a blank document in a new window. The current document stays open.
- **Open.** File → Open (`Ctrl+O`) opens the file in a new window. An untouched blank window is reused.
- **Save and Save As.** For an existing `.cdxml` document, `Ctrl+S` saves to its original file. A new document, or one opened from `.mol` or `.sdf`, prompts for a save location. File → Save As always prompts for a filename. The window title shows the current filename.
- **Window menu.** Choose an open document to switch to its window. Press `Ctrl+M` to minimize the current window.
- **Window size and split screen.** You can make the window narrow. The two toolbar rows wrap as needed, and the right sidebar collapses below about 1100 pixels. Toggle it with the arrow at the right end of the status bar or Page & View → Show Right Sidebar. The program remembers this choice and the previous window size and position, and keeps the window within the current screen.
- **Close.** File → Close Window (`Ctrl+W`) closes the current window. Quit (`Ctrl+Q`) closes all windows.
- **Undo and redo.** Each window maintains its own history. The left and right arrow buttons at the right end of the second toolbar undo and redo an action. A button is dimmed when its history is empty.

### Interface language and update checks

JChemDraft has Chinese and English interfaces. On macOS, open JChemDraft → Settings (`⌘,`). On Windows and Linux, open Edit → Settings (`Ctrl+,`). The selector is labeled “语言 / Language” in both interfaces.

- **Follow system** (default) uses Chinese for Simplified or Traditional Chinese systems and English for other system languages.
- Select **中文** or **English** to use that language explicitly.

New windows use the chosen language immediately. Restart to apply it to existing windows. The confirmation dialog offers “Restart now.” If any documents have unsaved changes, the program asks you to save them first. Element symbols, molecular formulas, IUPAC names, and template names are independent of the interface language.

**Online update checker (1.0.0):**

- Enable automatic startup update checks or click “Check for Updates” in Settings to query the latest release manually.
- Checks query the GitHub Releases API by default and support a customizable HTTPS endpoint in Settings or via the `JCHEMDRAFT_UPDATE_URL` environment variable.
- When a request times out or cannot reach GitHub, the dialog provides localized network and proxy guidance.

### Drag-and-drop import and on-canvas image editing

- **Drag-and-drop import.** Drag `.cdxml`, `.mol`, `.sdf`, `.svg`, or raster image files (PNG, JPG, BMP, GIF, TIFF) directly from your file manager onto the canvas, or use **File → Insert Image…** to insert a local image.
- **Vulkan GPU rendering and export.** Inserted images render through the Vulkan GPU pipeline (with software-canvas fallback), serialize as standard `<embeddedobject>` records when saving `.cdxml`, and export cleanly to SVG, multipage PDF, PNG, and JPG.
- **Rotate, scale, stretch, crop, and cut.** Select an image and drag its top circular handle to rotate freely (hold `Shift` for 15° snapping, or choose quick 90°/180° rotations from the context menu). Drag any corner handle to scale proportionally, or drag any of the four edge midpoints to stretch independently (with opposite-edge pinning even when rotated). Right-click and choose “Crop Image” to adjust the crop box directly on the canvas (`Enter` to apply, `Esc` to cancel, full undo/redo). Images also support `Ctrl+X`/`Ctrl+C`/`Ctrl+V` and horizontal/vertical mirror flipping.
- **Double-click embedded chemistry recovery.** Images copied or exported from JChemDraft carry embedded structural payloads (PNG `iTXt` or SVG `<metadata>`). After dragging or pasting such an image onto the canvas, **double-click** it to unpack it in place into fully editable chemistry.

### File formats

| **Action** | **Formats** |
| --- | --- |
| Open / drag-and-drop | `.cdxml`, `.mol`, or `.sdf`. Paths may contain Chinese characters. |
| Insert / drag-and-drop images | PNG, JPG, BMP, GIF, SVG, TIFF |
| Save / Save As | `.cdxml`, `.mol` |
| Export (`Ctrl+Shift+S`) | SVG, multipage PDF, PNG (72–1200 DPI, optional transparent background), JPG |
| Paste | Cross-window editable structures, external CDXML / MDL, SMILES text, raster images, and embedded-chemistry PNG / SVG |

### ChemDraw file compatibility

Open a ChemDraw `.cdxml` file directly to display the following features.

- **Text.** Reaction conditions, compound numbers, and other text retain the original font, size, color, bold or italic styling, and subscripts or superscripts (for example, `K₂CO₃` and `CF₃COOAg`). Multiline text retains center or left alignment.
- **Abbreviated groups.** Labels such as `Boc`, `Ts`, and `CF3` stay abbreviated. Their hidden structures remain collapsed.
- **Arrows.** Reaction, equilibrium, retrosynthetic, hollow block (often retrosynthetic), and no-reaction arrows are supported. Curved electron-pushing arrows keep their shape and color. Since 0.6.0, hollow arrows are recognized separately from reversible arrows.
- **Bonds.** A bold-and-thin ring double bond in a perspective drawing or on the front edge of a Haworth projection keeps both its bold stroke and its thin inner line.
- **Colors and fills.** Features include highlighting, ring background colors, and solid, shaded, or faded fills on pen curves.
- **Graphics.** Supported objects include square-cornered, rounded, and shadowed boxes, ellipses, paired brackets, and freehand curves. A closed curve reconnects to its starting point.
- **Stereo labels and atom numbers.** Configurational labels such as `(R)` and `(S)`, and atom numbers, follow the ChemDraw visibility settings. Hidden numbers stay hidden. Numbering text boxes added by the user keep their positions.

    Beginning with 0.9.0, saving to `.cdxml` uses **strict CDXML DTD bidirectional serialization** with no custom non-standard tags or attributes, monotonically increasing XML IDs, explicit white ink (`color="2"`) preservation, and standard geometry and styling attributes. Canvas stoichiometry tables are exported as visible standard `<group>` borders and cell text alongside a hidden persistent `<objecttag>` payload, and external native `<stoichiometrygrid>` tables are imported automatically. Edits made in external CDXML editors—to bond orders, arrowhead styles, interior curve points, ring fills, TLC spots, captions, or translated stoichiometry table groups—take strict precedence when reopened in JChemDraft without producing duplicate graphics.

### Copy As and cross-window clipboard interoperability

`Ctrl+C` places an app-owned lossless snapshot, CDXML, MDL Molfile, vector SVG (with embedded `<metadata>` chemistry), and a 1200 DPI transparent PNG (with embedded `iTXt` chemistry) on the clipboard together, upgrading high-resolution raster payloads asynchronously across CPU cores:

- **Cross-window and external chemical editors.** Copy and paste directly between separate JChemDraft document windows with full editable fidelity (including atom-mapping numbers and styling), or paste editable structures copied from external chemical editors directly into JChemDraft.
- **Slides, documents, and native macOS clipboard images.** PowerPoint, Keynote, Word, Illustrator, and WPS automatically pick the high-resolution transparent PNG or vector SVG. On macOS, Cocoa native image data is published alongside the original editable PNG bytes so pasting into presentation and office apps works reliably while preserving full structural recovery when pasted back into JChemDraft.

For a specific format, use Copy As in the top toolbar or Edit → Copy As.

| **Option** | **Use or content** |
| --- | --- |
| Vector SVG (`Ctrl+Shift+C`) | Scales freely in PowerPoint or Illustrator |
| 1200 DPI transparent PNG | For dark or colored slides |
| 600 DPI white-background PNG / JPG | For documents |
| SVG source text | Raw `<svg>` markup |
| IUPAC name text | Systematic chemical name in plain text |
| SMILES (`Ctrl+Alt+C`) | Canonical isomeric SMILES |
| InChI / InChIKey | Standard chemical identifier and search key |
| MDL Molfile | V2000 `.mol` text |
| XYZ | Cartesian coordinates |
| CDXML source | ChemDraw XML text |
| Formula, exact mass, and elemental analysis | Data commonly reported in an experimental section |

## Performance and GPU support

- **GPU rendering.** The GPU draws bonds, text, arrows, orbitals, and reaction stoichiometry tables in a single instanced pass using signed distance fields so every element stays sharp at any zoom level. SVG 1.1 export applies matching cell `<clipPath>` and geometric glyph clipping.
- **Discrete GPUs.** On Windows and Linux, a discrete NVIDIA or AMD GPU stores graphics data in dedicated video memory. The program requests the high-performance GPU on dual-GPU laptops.
- **Integrated GPUs and Apple Silicon.** With zero-copy unified memory, the GPU reads data written by the CPU directly. On macOS, MoltenVK translates Vulkan to Metal.
- **Multicore CPUs.** Geometry calculations for large documents are distributed across CPU cores, with preference for performance cores on Apple Silicon.
- **Software canvas.** If no Vulkan driver is available, as can happen in a remote desktop session or virtual machine, JChemDraft switches to a multicore software canvas. Bond previews, hover direction markers, lassos, selection marquees, and selection frames are all available. To diagnose a graphics issue, start with `--software-canvas` or set `JCHEMDRAFT_SOFTWARE_CANVAS=1`.
- The video memory limit scales automatically with the GPU (providing at least a 2 GiB ceiling on 64-bit systems while keeping initial per-frame instance buffers at 512 KiB), requiring no manual tuning.

## Keyboard shortcut reference

| **Shortcut** | **Action** | **Shortcut** | **Action** |
| --- | --- | --- | --- |
| `Ctrl+N` | Place an IUPAC name below the selection | `Ctrl+Shift+N` | New blank document in a new window |
| `Ctrl+O` | Open a document in a new window | `Ctrl+S` | Save document |
| `Ctrl+W` | Close current window | `Ctrl+M` | Minimize current window |
| `Ctrl+Shift+S` | Export image or vector document | `Ctrl+A` | Select all |
| `Ctrl+Z` | Undo | `Ctrl+Shift+Z` / `Ctrl+Y` | Redo |
| `Ctrl+X` / `Ctrl+C` / `Ctrl+V` | Cut / copy / paste | `Delete` | Delete selection |
| `Ctrl+Shift+C` | Copy vector SVG | `Ctrl+Alt+C` | Copy SMILES |
| `Ctrl+Shift+K` | Clean up 2D structure | `Ctrl+Shift+D` | Generate 3D conformation |
| `Ctrl+Shift+E` | Expand abbreviations | `Ctrl+Shift+M` | Center align |
| `Ctrl+Shift+H` | Flip horizontally | `Ctrl+Shift+V` | Flip vertically |
| `Ctrl+Shift+P` | Flatten in perspective | `Alt+D` | Toggle depth shading |
| `Alt+K` | Toggle benzene between Kekulé bonds and an aromatic circle | `F2` / `F3` | Bring bond forward / send bond backward |
| `F5` | Actual size (100%) | `F6` | Fit page |
| `F7` | Check valence | `Tab` | Cycle through molecules |
| Hold `Space` | Pan temporarily | `Delete` | Delete selection |

### macOS shortcuts

The same actions are available on macOS. Use these Mac keyboard equivalents for the modifiers in the preceding table.

| **In this manual** | **On a Mac** | **Example or result** |
| --- | --- | --- |
| `Ctrl` | `⌘` Command | `Ctrl+Shift+K` becomes `⌘⇧K`, `Ctrl+N` becomes `⌘N`, and `Ctrl + →` becomes `⌘→`. |
| `Alt` | `⌥` Option | `Alt+K` becomes `⌥K`, and `Ctrl+Alt+C` becomes `⌘⌥C`. |
| `Shift` | `⇧` Shift | Same modifier |
| `Delete` | `⌫` Delete key | Delete the selection or the object under the pointer. |
| `Ctrl + drag` (duplicate selection) | `⌘ + drag` |  |
| `Ctrl + wheel` (zoom) | `⌘ + wheel`, or pinch with two fingers | A two-finger swipe pans the canvas. |
| Right-click (context menu) | Two-finger click on the trackpad, or `⌃` Control-click |  |

- **With the canvas focused, `⌘H` selects a hashed wedge** (`Ctrl+H` on Windows and Linux). To hide the app, choose JChemDraft → Hide JChemDraft in the menu bar. When editing a text box, `⌘H` retains its standard macOS behavior.
- **Function keys.** MacBook keyboards normally use the top row for brightness, volume, and other system controls. Hold `fn` to use `F2`, `F3`, `F5`, `F6`, or `F7`. For example, `fn+F5` restores actual size. Alternatively, open System Settings → Keyboard → Keyboard Shortcuts → Function Keys and enable “Use F1, F2, etc. keys as standard function keys.”
- Standard Mac shortcuts include `⌘Q` to quit, `⌘O` to open, `⌘S` to save, `⌘W` to close the window, `⌘M` to minimize, and `⌘Z` / `⌘⇧Z` to undo / redo. Right-click the JChemDraft icon in the Dock to see all open document windows.

## Naming

**Place a systematic name below a compound.** Box-select or double-click the molecule and press `Ctrl+N`, or right-click it and choose “Generate IUPAC Name Below Structure.” The name appears in a centered text box below the structure with the appropriate italics. To open a blank document in a new window, press `Ctrl+Shift+N`. On an empty canvas, `Ctrl+N` also resets the current window to a blank document.

## 3D Molecular Modeling, Vulkan Orbitals, and Quantum Chemistry Workbench (2.0)

JChemDraft 2.0 introduces an integrated 3D molecular modeling, wavefunction visualization, and spectroscopy workbench tailored for computational chemistry and mechanistic research, bridging 2D drawing directly to quantum-chemical input preparation, trajectory inspection, and post-processing.

### Launching the 3D Workbench, Main-Viewport-First Interface, and Auto-Sinking Tool Windows

- **One-click 2D-to-3D launch.** Select a 2D molecule or subgraph on the 2D canvas (or leave nothing selected to convert the entire canvas) and click the **`3D`** badge at the bottom of the left tool palette—or press `Ctrl+Shift+3` (`⌘⇧3` on macOS). JChemDraft preserves `(R)/(S)` wedges and `(E)/(Z)` double-bond stereochemistry during analytical UFF 3D embedding, automatically caps any severed boundary bonds with hydrogens, and opens an independent 3D workbench window.
- **Direct 3D structure and quantum file loading.** Press `Ctrl+O` (`⌘O` on macOS) inside the 3D workbench to open `.gjf`/`.com`, `.inp`, Gaussian and ORCA `.out`/`.log`, single- or multi-frame `.xyz`, `.mol`/`.sdf`/`.cdxml`, or wavefunction/volumetric files (`.fchk`/`.fch`, `.molden`/`.molden.input`, `.cub`/`.cube`, `.chk`, `.gbw`).
- **100% central viewport, two-row adaptive header bar, and unified `4×4` icon toolbox.** No permanent left or right sidebars compress the modeling area: the 3D Vulkan viewport fills the entire central workspace below a two-row adaptive native header bar (zero clipping even at 580 px width, with quick-access **Inquire**, **Build**, **Lasso**, and **Delete** mode buttons, active element summary, Display Style, GPU Material, Coloring Method, **Render & Material Studio**, **Dipole μ**, **Orbitals / ESP**, **Curves / Vib / Spectra**, **.gjf**, **.inp**, and **Colors…**).
- **Auto-sinking peer floating tool windows, per-window `Pin on Top`, and full 3D adaptive resizing.** All five secondary 3D tool windows (Modeling Toolbox, Render & Material Studio, Coordinate Editor, Orbitals/ESP Window, and Curves/Spectra Window) operate as independent top-level peers: **clicking back to the main 3D canvas automatically sinks unpinned palettes behind the main window** without needing to drag them aside. Every floating window provides a GaussView-style **Pin on Top** toggle (off by default) for explicit pinning while keeping minimize/close lifecycle synchronized with the main 3D window. The main 3D workbench and every floating tool window, quantum input generator, and color preferences dialog support full adaptive resizing matching the 2D main window.
- **Freehand Lasso selection, exact picking, right-click `C` / `(7,C)` atom labels, and Color Preferences.** Sweep freehand loops in **Lasso +** (`L`) or **Lasso −** (`Shift+L`) to select or deselect large regions of atoms at once (or use **Select All**, **Invert**, and **Clear**). Clicking, deleting, and lasso selection operate directly on the currently displayed trajectory or vibrational normal-mode frame with exact rendered multiple-bond stick parity, inside-VDW exit-hit support, and depth-prioritized atom vs. bond arbitration so clicking a bond in `Lines` mode never deletes a nearby atom by mistake. Right-click anywhere in the 3D viewport to toggle **Show All Atom Element Labels (`C`)** or **Show File Atom Serial Indices (`(7,C)`)**, and open **Settings → Color** (or **Colors…**) to customize label styling and per-element 3D colors.

### Adaptive Periodic Table, Visual Coordination Strip, Golden Link-Point Preview, and Unrestricted Building

- **Adaptive Periodic Table and clickable visual coordination-geometry strip.** Click **3D Builder Toolbox** or the active element button on the header bar (or press `B`) to open the Modeling Toolbox. The complete `Z=1–118` Periodic Table (with Ghost `Bq` and Dummy `X` tiles) resizes adaptively with the window and highlights the selected element. Directly beneath the Periodic Table, a clickable **visual coordination-geometry fragment strip** displays the element's common bonding templates (such as carbon `C`, `−C≡`, `=C=`, `=C<`, aromatic, and tetrahedral, or square-planar/trigonal-bipyramidal/octahedral templates for transition metals); clicking any geometry tile immediately selects that fragment and activates Build/Splice mode alongside the live **Common Valences** card and link bond orders from `0.0` (unbonded) and `0.5` (TS half-bond) through `3.0` (triple bond).
- **3D Golden Link-Point preview.** The Builder window includes a secondary 3D preview viewport for elements, rings, and R-groups. Click any hydrogen or skeletal heavy atom in the preview viewport to mark it as the golden **Link Point**; toggle “Prefer replacing terminal H on target” to substitute a leaving hydrogen with low-steric dihedral sampling, or “Transmute target atom element in place” to mutate an existing atom without adding ligands.
- **Zero formal-valence blocking.** Splicing never rejects hypervalent, transition-state, or coordination structures: clicking an already-saturated carbon, quaternary nitrogen, `H₂`, or metal center sprouts the new bond or fragment cleanly along the least sterically crowded 3D cone.

### VMD-Style GPU Rendering, `CPK` Representation, and Live Material Studio

Click **Render & Material Studio** on the 3D header bar (or choose **View → VMD-Style Render & GPU Material Studio…**) to open the live GPU rendering palette. Every parameter executes in hardware Vulkan 1.2 sphere, cylinder, and mesh shaders with matching high-resolution transparent PNG export and software fallback:

- **Six molecular representations and live geometry sliders.** Adds VMD **`CPK`** and **`Lines`** representations alongside **Ball & Stick**, **Licorice**, **VDW Space-Filling**, and **Backbone Tube**, paired with real-time **Sphere Scale (`0.15×–1.80×`)** and **Bond Radius (`0.25×–2.20×`)** sliders plus toggles for multiple bonds, hydrogens, and dashed hydrogen bonds.
- **Five scientific coloring methods.** Switch instantaneously among **`Element (CPK)`**, **`VMD Classic` (signature cyan carbon)**, **`Partial Charge` (red–white–blue electrostatic ramp)**, **`Atom Index` (red-to-blue sequence gradient)**, and **`Fragment` (categorical fragment/cluster coloring, updating live when fragment IDs change in the coordinate editor)**.
- **13 VMD GPU material presets and real-time shader tuning.** Includes `AOChalky`, `AOShiny`, `AOEdgy`, `Opaque`, `Glossy`, `HardPlastic`, `BrushedMetal`, `MetallicPastel`, `Edgy`, `EdgyShiny`, `Goodsell` (publication cel-shaded illustration style), `Glass` (Fresnel angle-modulated translucency), and `Custom`, with live sliders for **Ambient**, **Diffuse**, **Specular**, **Shininess**, **Metallic**, analytical **GPU Ambient Occlusion (AO)**, **Outline / Rim**, and **Opacity**. Translucent materials render single-pass artifact-free bonds and unified back-to-front depth sorting across spheres, cylinders, and orbital isosurface meshes.
- **Backdrop theme, Depth Cueing Fog, and key-light direction.** Adjust backdrop-matched **Depth Cueing Fog** (preserved identically on transparent-background PNG exports) and interactive 3D key-light **Azimuth** and **Elevation** angles for publication figures and cover artwork.

### Hydrogen and Ghost / Dummy (`Bq` / `El-Bq` / `X`) Auxiliary Toolkit

- **Hydrogens menu:**
    1. **Auto-Fill Open Valences (Keep Heavy Atoms Fixed):** Satisfies open valences on selected atoms (or the whole molecule) while strictly freezing all existing heavy-atom coordinates during local UFF hydrogen relaxation;
    2. **Append `+1 H` to Selected Atom(s) (Unrestricted):** Sprouts an additional hydrogen along the least-crowded 3D cone regardless of formal valence (ideal for protonated intermediates, bridging hydrides, or carbonium TS structures);
    3. **Clean H Positions Only (Freeze Heavy):** Relaxes only hydrogen positions via analytical UFF while keeping the heavy-atom skeleton 100% stationary;
    4. **Delete Hydrogens on Selected Atoms** and **Remove All Hydrogens in Molecule**: Single-click local or global dehydrogenation with full Undo.
- **Ghost `Bq` & Dummy `X` menu:**
    1. **Place `Bq` Ghost Atom:** Switches into 1-click `Bq` placement mode (rendered in cyan-teal and fully pickable for coordinates and internal-coordinate measurements);
    2. **Add NICS(0) Ghost `Bq` at Ring / Selection Centroid:** Inserts a `Bq` magnetic-shielding probe at the exact geometric centroid of the selected ring or atom set;
    3. **Add NICS(1) / NICS(d) Twin `Bq` Probes (± d Å):** Fits a least-squares plane to ≥ 3 selected ring atoms and places twin `Bq` probes at ± 1.0 Å (or user-specified ± d) along the ring normal;
    4. **Add Geometric Dummy `X` at Selection Centroid:** Places a magenta construction centroid `X` (for example at an η⁵-Cp ring center; retained as `X`/`DA` in `Z-Matrix` export and automatically omitted in Cartesian `XYZ` export to satisfy Gaussian Link 101 rules);
    5. **Toggle Selected Real Atoms ⇌ Basis-Carrying Ghost (`El-Bq` / BSSE):** Converts selected atoms between physical nuclei `El` and counterpoise basis ghosts (exported as `El-Bq` in Gaussian and `El:` in ORCA).

### Camera Navigation vs. Real 3D Coordinate Editing (`XYZ` and `Z-Matrix`)

The 3D workbench clearly distinguishes camera-only viewing from real Cartesian/internal coordinate editing, reporting active coordinate mutations live in the status bar:

| **Mouse / Keyboard Gesture** | **Mutates Coordinates?** | **Action** |
| --- | --- | --- |
| Left-drag (without `Alt/Option`) | **No** (Camera only) | Trackball camera orbit around the view target |
| Middle-drag or `Shift`+Left-drag | **No** (Camera only) | Pan camera target parallel to the screen plane |
| Right-drag / scroll wheel / trackpad pinch | **No** (Camera only) | Right-drag rolls along screen Z (horizontal) and zooms smoothly (vertical); scroll/pinch zooms (`R` or blank double-click resets view) |
| `Option/Alt` + Left-drag | **Yes** (Real 3D rotation) | Rotates real `XYZ` coordinates of selected atoms/fragment around their centroid |
| `Option/Alt` + Right-drag (or `Shift`+Left-drag) | **Yes** (Real translation) | Translates real `XYZ` coordinates of selected atoms/fragment in the screen plane |
| `Option/Alt` + Scroll wheel | **Yes** (Real depth shift) | Shifts real `XYZ` coordinates of selected atoms/fragment along camera depth |

- **SmartSlide internal-coordinate and bond-order palette.** Select 2, 3, or 4 atoms in the main viewport and open **SmartSlide** to scrub bond length (Å), bond angle (°), or dihedral angle (°) smoothly with independent **Fixed**, **Move Atom**, and **Move Group** policies on each end (automatically engaging constrained ring-safe UFF relaxation inside rings), or set any pair's bond order directly to `0.0` (delete bond), `0.5`, `1.0`, `1.5`, `2.0`, or `3.0`.
- **Live Cartesian (`XYZ`) and Internal (`Z-Matrix`) Coordinate Editor.** Click **XYZ / Z-Mat** on the top toolbar to inspect and edit atomic coordinates in two synchronized tabs: edit X,Y,Z or freeze flags directly on the **Cartesian (`XYZ`)** tab, or edit reference atom indices (`NA, NB, NC`) and bond/angle/dihedral values on the **Internal (`Z-Matrix`)** tab (reconstructed instantaneously in-frame via Natural Extension Reference Frame geometry without shifting the anchor orientation), plus one-click **Center at Origin**, **Align Principal Axes**, and **Bake Camera View into Real XYZ**.

### Vulkan GPU Orbitals, Electron Density, ESP Surfaces, and Wavefunction Plugins

- **Three wavefunction sources.** Inside the floating **Orbitals / ESP** window: (1) click **Instant EHT Orbitals** for sub-10 ms built-in Extended Hückel (`STO-3G`) frontier orbitals and Mulliken charges; (2) run external `xtb` (`GFN2-xTB` / `GFN-FF`) optimization and orbital import when installed; or (3) click **Attach .fchk/.chk/.gbw** to load Gaussian `.fchk`/`.fch`, `.molden`/`.molden.input`, or `.cub`/`.cube` natively—and automatically convert binary `.chk` or `.gbw` files via local `formchk` or version-matched `orca_2mkl`.
- **Structure-first Kabsch SO(3) attachment.** Wavefunctions can be attached onto an existing 3D structure (even after adding `Bq`/`X` probes), automatically verifying physical stoichiometry, aligning via proper Kabsch SO(3) rotation (with graph-isomorphism atom remapping if reordered), and congruently rotating analytical dipoles and Cartesian Hessians.
- **Hardware Vulkan 1.2 compute-shader isosurfaces and autonomous Dipole toggle.** Volumetric grids (56³ / 88³ / 120³) and analytical Boys-function ESP potentials evaluate on hardware Vulkan 1.2 compute shaders and extract via manifold Kuhn Marching Tetrahedra for dual-phase MOs (HOMO/LUMO or any α/β level), Total/Spin Density, Multi-Shell Electron Cloud, and red–white–blue ESP-mapped density surfaces. Dipole arrows never auto-enable uninvited: toggle **Dipole μ** on the top toolbar whenever desired.

### Gaussian 16 (`.gjf`) & ORCA 6 (`.inp`) Generation, Trajectory Player, and FWHM Spectra

- **Fully editable quantum input generator.** Click **Gaussian .gjf** or **ORCA .inp** to generate inputs for Single Point, Optimization, Frequency, `Opt+Freq`, Transition State, IRC, Relaxed Scan, TD-DFT, or GIAO NMR jobs in either **Cartesian `XYZ`** or **Internal `Z-Matrix` (`* gzmt`)** format, supporting exact isotopes, multi-fragment `Fragment=k` charge/spin pairs, frozen coordinates, `ModRedundant` (1-based) and ORCA `%geom` (0-based) constraints/scans, and automatic heavy-element `GenECP` / `def2-ECP`. The live preview pane is freely editable before saving or copying.
- **Opt / IRC / PES Scan / Freq Trajectory Player.** Loading any multi-frame optimization, IRC path, rigid/relaxed PES scan, `QST2/QST3` input, or multi-frame `.xyz` reveals the bottom **Trajectory Player** bar (synchronized with **Curves / Vib / Spectra**), offering **Forward (`1 → N`)**, **Reverse (`N → 1`)**, and **Bounce (`1 ⇌ N`)** modes, **Loop**, **`1–120 FPS`** playback rate, **Every `1–50` frames** stride, interactive scrubbing, and undoable **Adopt Frame** promotion into the active modeling workspace.
- **Isotope Hessian recomputation, imaginary-mode TS nudging, and FWHM spectroscopy.** Inspect Opt energy and 4-criterion force/displacement convergence curves or IRC/PES profiles; animate normal modes with adjustable amplitude, `FPS`, and `Hz`, and nudge coordinates positively or negatively along an imaginary mode to refine transition states or escape saddle points; assign custom isotopes via right-click to instantaneously recompute exact mass-weighted Eckart-projected frequencies from stored analytical Hessians (`.fchk` / `.hess`); and simulate **IR** (`cm⁻¹`), **UV-Vis** (`nm`), and **ECD** ($\Delta\varepsilon$, velocity or length gauge) spectra with user-configurable Lorentzian/Gaussian line shapes and **Full Width at Half Maximum (FWHM)**, exporting publication PNG plots or CSV data tables.

## Q&A

**macOS says that the app cannot be opened because the developer cannot be verified.** On macOS 15 or later, double-click the app once, then open System Settings → Privacy & Security and choose “Open Anyway.” On macOS 14, right-click JChemDraft and choose “Open.” The Terminal alternative is `xattr -dr com.apple.quarantine /Applications/JChemDraft.app`.

**On macOS, the bond preview or selection frame is missing, or the app stops responding.** The fix is included in macOS builds from 0.4.0 onward. Replace the installed app with the version in `JChemDraft-2.0.0-macOS-arm64.dmg`. If the problem persists, run `/Applications/JChemDraft.app/Contents/MacOS/JChemDraft --probe-gpu` in Terminal to check GPU detection. You can also start the software canvas using `open -a JChemDraft --args --software-canvas`. Send us the results.

**Pressing `⌘H` on a Mac hides the window.** Earlier versions let macOS interpret `⌘H` as Hide. In the current version, the shortcut selects a hashed wedge when the canvas has focus. Click the JChemDraft icon in the Dock to show hidden windows.

**Linux reports that the GLIBC version is too old.** Check the minimum glibc version listed in the Linux package’s README.txt. Run `ldd --version` to see the installed version.

**At startup, the program says that Vulkan is unavailable and has switched to the software canvas.** The system has no usable Vulkan driver. All features remain available, although large documents may redraw more slowly. Install the latest driver from the GPU vendor to enable acceleration. Use `jchemdraft --probe-gpu` to check device detection.

## Appendix: building JChemDraft from source

The paths below are relative to the **root of the source tree (`./`)**, whether you unpacked a source archive or cloned the Git repository.

### Source tree

| **Relative path** | **Contents** |
| --- | --- |
| `CMakeLists.txt` | Top-level CMake configuration. C++20 and automated tests are enabled by default. |
| `src/core/` | Molecular graph, reaction stoichiometry and reagent abbreviation engine (`Stoichiometry`), strict CDXML bidirectional module (`CdxmlCompat`), cross-app clipboard codec (`ClipboardCodec`), release update checker (`UpdateChecker`), two-way IUPAC naming, Open Babel integration, and SVG/PDF export. |
| `src/gpu/` | Vulkan 1.2+ 2D signed distance field (SDF) and embedded-image renderer, plus embedded glyph atlas. |
| `src/mol3d/` | 3D molecular document and internal-coordinate core, analytical UFF force field, stereochemistry-preserving 2D→3D converter, unrestricted fragment/H/`Bq`-ghost builder, Gaussian/ORCA (`XYZ` & `Z-Matrix`) I/O, wavefunction plugin registry (`.fchk`/`.molden`/`.cube`/`.chk`/`.gbw`), built-in EHT solver, and Eckart Hessian / FWHM spectroscopy engine. |
| `src/gpu3d/` | Vulkan 1.2 ray-cast sphere/cylinder 3D renderer (`VulkanMol3DWindow`) and hardware compute-shader pipeline for molecular orbitals, electron density, and electrostatic potential (`VulkanOrbitalCompute`). |
| `src/ui/` | Qt 6 2D main window, five expandable tool palettes, bilingual internationalization, and interaction controller. |
| `src/ui3d/` | Qt 6 3D quantum workbench (main-viewport-first layout, five auto-sinking/pinnable floating palettes, and VMD GPU Material Studio), quantum input generator dialog, and convergence/vibration/FWHM spectroscopy & trajectory playback window. |
| `shaders/` | 2D SDF/image shaders alongside 3D impostor (`mol3d_*`) and orbital/ESP compute shaders (`orbital_grid.comp`, `esp_surface.comp`), compiled with `qsb` and embedded at build time. |
| `resources/` | Application icons, embedded fonts, 25 categories of molecular templates, 14 journal style presets and the offline IUPAC lexicon. |
| `packaging/` | Packaging scripts and installer templates for Linux, Windows and macOS. `build_macos_native.py` builds the native Mac application and its DMG. |
| `tools/` | Zero-JVM native OPSIN builder (`build_opsin_native.py`), fallback IUPAC lexicon compiler (`compile_iupac_lexicon.py`), and template/style generator (`build_open_templates.py`). The `macos/` subdirectory contains native build and diagnostic scripts. |
| `docs/manual/` | Chinese and English TeX masters, the `tex2md.py` converter and the versioned Markdown and PDF manuals. |

### Build requirements

You can build JChemDraft with the following tools and libraries.

- **Compiler and build tools.** A C++20 compiler (GCC ≥ 12, Clang ≥ 15 or MSVC 2022), CMake ≥ 3.22, and Ninja or Make. Python ≥ 3.9 is optional for building the application and is used by the packaging, resource generation and documentation scripts.
- **Qt 6 (6.5 or later recommended).** Install Core, Gui, Widgets, Svg, PrintSupport and Test, plus Qt6ShaderTools for the `qsb` shader baker.
- **Graphics and compression.** Vulkan Headers, the Vulkan Loader and zlib. On macOS, also install MoltenVK.
- **Cheminformatics (optional runtime CLI).** External Open Babel (`obabel`) ≥ 3.1 on `PATH` (or set `JCHEMDRAFT_OBABEL_BIN`). Building JChemDraft does not require Open Babel development headers or `libopenbabel` linkage; however, `obabel` is required at runtime for SMILES/InChI conversion, 2D/3D coordinate layout and the full automated regression suites (16 2D/GPU suites + 21 3D/QM tests).

The commands below install the build dependencies on common platforms. **We will no longer support development on Windows.**

- **Ubuntu 24.04 / Debian 12 or later**

```bash
sudo apt update
sudo apt install build-essential cmake ninja-build zlib1g-dev \
    libvulkan-dev qt6-base-dev qt6-svg-dev qt6-shader-baker openbabel
```

- **Fedora 40 or later**

```bash
sudo dnf install gcc-c++ cmake ninja-build zlib-devel \
    vulkan-loader-devel vulkan-headers qt6-qtbase-devel qt6-qtsvg-devel \
    qt6-qtshadertools openbabel
```

- **macOS (Apple Silicon).** Use Homebrew for the build tools. Use conda-forge for Qt 6, Open Babel, MoltenVK and the Vulkan Loader. These libraries target older macOS versions so the packaged application runs on macOS 14 and later. Homebrew also offers Qt, but its builds run only on newer versions of macOS. For compatibility, the commands below use conda-forge for Qt.

```bash
brew install cmake ninja micromamba
micromamba create -n jchemdraft-mac -c conda-forge qt6-main openbabel moltenvk \
    libvulkan-loader libvulkan-headers zlib libcxx-devel
# Build, run regression tests, assemble and sign the app, then create the DMG in dist/.
python3 packaging/build_macos_native.py
```

You can also double-click `tools/macos/install_toolchain.command` and then `tools/macos/build_native.command` in Finder. See `tools/macos/README.md` for details.

- **Windows (MSYS2 UCRT64 / MinGW64)**

```bash
pacman -S --needed mingw-w64-ucrt-x86_64-toolchain mingw-w64-ucrt-x86_64-cmake \
    mingw-w64-ucrt-x86_64-ninja mingw-w64-ucrt-x86_64-qt6-base \
    mingw-w64-ucrt-x86_64-qt6-svg mingw-w64-ucrt-x86_64-qt6-shadertools \
    mingw-w64-ucrt-x86_64-vulkan-headers mingw-w64-ucrt-x86_64-vulkan-loader \
    mingw-w64-ucrt-x86_64-openbabel mingw-w64-ucrt-x86_64-nsis
```

### Building, testing and packaging

> **On macOS**, run `python3 packaging/build_macos_native.py` as described above to configure, build, test and package the application. The general CMake procedure below is for Linux and Windows. If using CMake directly on a Mac, launch the resulting bundle with `open build/JChemDraft.app`.

Run the following commands from the repository root. The `build` directory contains intermediate files. You can use a different name or location, such as `my-build` or `~/jchemdraft-build`, provided you use the same path in all four steps. Once finished, you can remove the build directory without affecting the sources.

```bash
# 1. Configure the source tree (.) in the build directory specified by -B.
#    Another valid location is -B ~/jchemdraft-build.
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release

# 2. Build in that directory, using the available CPU cores.
cmake --build build -j

# 3. Optionally run the tests (about one to two minutes).
ctest --test-dir build --output-on-failure

# 4. Launch the executable from the build directory.
./build/jchemdraft
```

To keep a development build at a fixed location, copy the executable after it is built.

```bash
# Replace ~/Apps/JChemDraft-dev with your preferred directory.
mkdir -p ~/Apps/JChemDraft-dev
cp build/jchemdraft ~/Apps/JChemDraft-dev/

# Launch it from the new location.
~/Apps/JChemDraft-dev/jchemdraft
```

> For a desktop icon, a menu entry and `.cdxml` file associations, create the Linux distribution with `packaging/build_linux.py`. Then run `./install.sh --prefix <directory>` as described under Linux installation.

Run the following commands from the repository root. When updating the manuals, edit both TeX masters in TeXstudio. Each uses the language and project version in its filename, as in `JChemDraft_EN_Manual_2.0.0.tex`. For a new release, update the version in both filenames and on both covers to match `CMakeLists.txt`. Each generated Markdown or PDF file takes its name from the corresponding master.

| **Command** | **Result** |
| --- | --- |
| `python3 packaging/build_linux.py` | Creates a self-contained Linux `.tar.gz` in `dist/`. The generated `dist/` and `build-linux-x86_64/` directories can be removed and recreated. |
| `python3 packaging/build_macos_native.py` | Run on a Mac to generate the DMG in `dist/`. The native build cache in `build-macos-native/` can be removed and rebuilt. |
| `python3 docs/manual/tex2md.py` | Updates the Chinese and English Markdown manuals from the TeX masters for the current project version. |
| `python3 docs/manual/tex2md.py --pdf` | Updates both Markdown manuals and uses XeLaTeX to compile both PDFs from the same masters. |

## Acknowledgements and Citation

Jimmy Chen conceived JChemDraft, designed its architecture, authored the Chinese and English user manuals, and directed, debugged, and verified the implementation. AI coding tools (Gemini, Claude, and GPT) were used under the author's direction to assist with code generation; all features were reviewed manually and verified through the automated regression suite. We thank Ning Gao from our lab for testing and Rongchen Liu for financial support. Thank you for using JChemDraft. If it helps your research or teaching, **please cite our ChemRxiv preprint (v2) first** (see also `CITATION.cff`):

- **Preferred Citation (ChemRxiv Preprint v2):** Chen, J. (2026). *JChemDraft: A Native Cross-Platform 2D Chemical Structure Editor with Instanced Vulkan SDF Rendering*. ChemRxiv. DOI: `10.26434/chemrxiv.15013510/v2` (`https://doi.org/10.26434/chemrxiv.15013510/v2`).
- **Software Archive (Zenodo v1.0.1):** Chen, J. (2026). *JChemDraft: Native Cross-Platform C++20 and Vulkan SDF 2D Chemical Structure Editor* (Version 1.0.1) [Computer software]. Zenodo. DOI: `10.5281/zenodo.25185178` (Concept DOI: `10.5281/zenodo.24877397`).

For questions, contact Jimmy Chen at `jimmy@hajimmy.top`.
