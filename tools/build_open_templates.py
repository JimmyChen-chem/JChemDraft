#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# SPDX-FileCopyrightText: 2026 Jimmy Chen
# SPDX-License-Identifier: GPL-3.0-or-later
"""
Generator for JChemDraft's built-in journal style presets and 2D chemical template
library (`resources/templates/builtin_templates_and_styles.jctz`).

All templates are authored directly in this script from textbook SMILES strings (laid out via
external `obabel --gen2d`) and elementary 2D/3D mathematical geometry (polygons, perspective
projections, Fischer/Haworth scaffolds, VSEPR coordination diagrams, Platonic polyhedra, and
mathematically verified trivalent fullerene cages).
All journal style presets are encoded from publicly available publisher artwork guidelines.
"""

from __future__ import annotations

import argparse
from collections import deque
import hashlib
import json
import math
import pathlib
import subprocess
import sys
import zlib


# ---------------------------------------------------------------------------
# 1. Publicly published journal style presets (14 standard publication styles)
# ---------------------------------------------------------------------------
JOURNAL_STYLES = [
    {"id": "ACSDocument1996", "name": "ACS Document 1996", "bonds_length": 14.4, "bonds_line_thickness": 0.6, "bonds_bold_thickness": 2.0, "bonds_hash_spacing": 2.5, "bonds_unsaturated_spacing_relative": 0.18, "atoms_label_buffer": 1.6, "font_family": "Helvetica", "font_size": 10.0},
    {"id": "AdvSynthCatal", "name": "Adv. Synth. Catal. Document", "bonds_length": 17.0, "bonds_line_thickness": 1.0, "bonds_bold_thickness": 2.0, "bonds_hash_spacing": 2.5, "bonds_unsaturated_spacing_relative": 0.18, "atoms_label_buffer": 1.6, "font_family": "Arial", "font_size": 10.0},
    {"id": "JChinChemSoc", "name": "J. Chin. Chem. Soc. Document", "bonds_length": 18.0, "bonds_line_thickness": 1.0, "bonds_bold_thickness": 2.5, "bonds_hash_spacing": 2.5, "bonds_unsaturated_spacing_relative": 0.18, "atoms_label_buffer": 1.8, "font_family": "Arial", "font_size": 12.0},
    {"id": "JHetChem", "name": "J. Het. Chem. Document", "bonds_length": 10.8, "bonds_line_thickness": 0.6, "bonds_bold_thickness": 2.06, "bonds_hash_spacing": 2.2, "bonds_unsaturated_spacing_relative": 0.18, "atoms_label_buffer": 1.4, "font_family": "Times", "font_size": 7.0},
    {"id": "JMolMod1Col", "name": "J. Mol. Mod. Document (1 Column)", "bonds_length": 14.4, "bonds_line_thickness": 0.6, "bonds_bold_thickness": 2.0, "bonds_hash_spacing": 2.5, "bonds_unsaturated_spacing_relative": 0.18, "atoms_label_buffer": 1.6, "font_family": "Times", "font_size": 10.0},
    {"id": "JMolMod2Col", "name": "J. Mol. Mod. Document (2 Column)", "bonds_length": 14.4, "bonds_line_thickness": 0.6, "bonds_bold_thickness": 2.0, "bonds_hash_spacing": 2.5, "bonds_unsaturated_spacing_relative": 0.18, "atoms_label_buffer": 1.6, "font_family": "Times", "font_size": 10.0},
    {"id": "Nature", "name": "Nature", "bonds_length": 10.8, "bonds_line_thickness": 0.6, "bonds_bold_thickness": 1.56, "bonds_hash_spacing": 2.0, "bonds_unsaturated_spacing_relative": 0.18, "atoms_label_buffer": 1.3, "font_family": "Helvetica", "font_size": 6.0},
    {"id": "PhytomedicineDocument", "name": "Phytomedicine Document", "bonds_length": 20.0, "bonds_line_thickness": 1.0, "bonds_bold_thickness": 1.33, "bonds_hash_spacing": 2.5, "bonds_unsaturated_spacing_relative": 0.18, "atoms_label_buffer": 1.8, "font_family": "Arial", "font_size": 12.0},
    {"id": "RSC1Col", "name": "RSC Document (1 Column)", "bonds_length": 12.2, "bonds_line_thickness": 0.45, "bonds_bold_thickness": 1.6, "bonds_hash_spacing": 2.2, "bonds_unsaturated_spacing_relative": 0.18, "atoms_label_buffer": 1.4, "font_family": "Helvetica", "font_size": 7.0},
    {"id": "RSC2Col", "name": "RSC Document (2 Column)", "bonds_length": 12.2, "bonds_line_thickness": 0.45, "bonds_bold_thickness": 1.6, "bonds_hash_spacing": 2.2, "bonds_unsaturated_spacing_relative": 0.18, "atoms_label_buffer": 1.4, "font_family": "Helvetica", "font_size": 7.0},
    {"id": "SYNTHESISSYNLETTDocument", "name": "SYNTHESIS, SYNLETT Document", "bonds_length": 17.0, "bonds_line_thickness": 0.8, "bonds_bold_thickness": 2.0, "bonds_hash_spacing": 2.5, "bonds_unsaturated_spacing_relative": 0.18, "atoms_label_buffer": 1.6, "font_family": "Helvetica", "font_size": 10.0},
    {"id": "ScienceOfSynthesisDocument", "name": "Science of Synthesis Document", "bonds_length": 17.0, "bonds_line_thickness": 0.8, "bonds_bold_thickness": 2.0, "bonds_hash_spacing": 2.5, "bonds_unsaturated_spacing_relative": 0.18, "atoms_label_buffer": 1.6, "font_family": "Arial", "font_size": 10.0},
    {"id": "VerlagHelvChim", "name": "Verlag Helv. Chim. Acta Document", "bonds_length": 17.0, "bonds_line_thickness": 0.6, "bonds_bold_thickness": 2.0, "bonds_hash_spacing": 2.5, "bonds_unsaturated_spacing_relative": 0.18, "atoms_label_buffer": 1.6, "font_family": "Helvetica", "font_size": 10.0},
    {"id": "WileyDocument", "name": "Wiley Document", "bonds_length": 17.0, "bonds_line_thickness": 0.75, "bonds_bold_thickness": 2.6, "bonds_hash_spacing": 2.5, "bonds_unsaturated_spacing_relative": 0.18, "atoms_label_buffer": 1.8, "font_family": "Arial", "font_size": 12.0},
]


# ---------------------------------------------------------------------------
# 2. Batch SMILES -> 2D template layout helper using external `obabel` CLI
# ---------------------------------------------------------------------------
def parse_v2000_blocks(sdf_text: str) -> list[dict]:
    """Parse concatenated V2000 MOL blocks produced by `obabel -ismi -osdf --gen2d`."""
    blocks = sdf_text.split("$$$$")
    out: list[dict] = []
    for blk in blocks:
        lines = blk.splitlines()
        counts_idx = -1
        for i, ln in enumerate(lines):
            if "V2000" in ln and len(ln) >= 6:
                counts_idx = i
                break
        if counts_idx < 0:
            continue
        na = int(lines[counts_idx][0:3].strip())
        nb = int(lines[counts_idx][3:6].strip())
        atoms = []
        charges: dict[int, int] = {}
        isotopes: dict[int, int] = {}
        for i in range(na):
            ln = lines[counts_idx + 1 + i]
            x = float(ln[0:10].strip())
            y = -float(ln[10:20].strip())  # page Y-down
            sym = ln[31:34].strip()
            chg_code = int(ln[36:39].strip()) if len(ln) >= 39 and ln[36:39].strip().isdigit() else 0
            chg_map = {1: 3, 2: 2, 3: 1, 5: -1, 6: -2, 7: -3}
            atoms.append([round(x, 3), round(y, 3), sym, chg_map.get(chg_code, 0), 0])
        bonds = []
        for i in range(nb):
            ln = lines[counts_idx + 1 + na + i]
            u = int(ln[0:3].strip()) - 1
            v = int(ln[3:6].strip()) - 1
            bo = int(ln[6:9].strip())
            st = int(ln[9:12].strip()) if len(ln) >= 12 and ln[9:12].strip().isdigit() else 0
            bt = "Single"
            if bo == 2:
                bt = "Double"
            elif bo == 3:
                bt = "Triple"
            elif st == 1:
                bt = "Protruding"
            elif st == 6:
                bt = "Recessed"
            elif st == 4:
                bt = "Wavy Wedge"
            bonds.append([u, v, bt])
        for ln in lines[counts_idx + 1 + na + nb :]:
            if ln.startswith("M  CHG"):
                parts = ln[6:].split()
                if parts:
                    cnt = int(parts[0])
                    for k in range(cnt):
                        idx = int(parts[1 + 2 * k]) - 1
                        val = int(parts[2 + 2 * k])
                        if 0 <= idx < len(atoms):
                            charges[idx] = val
            elif ln.startswith("M  ISO"):
                parts = ln[6:].split()
                if parts:
                    cnt = int(parts[0])
                    for k in range(cnt):
                        idx = int(parts[1 + 2 * k]) - 1
                        val = int(parts[2 + 2 * k])
                        if 0 <= idx < len(atoms):
                            isotopes[idx] = val
        for idx, val in charges.items():
            atoms[idx][3] = val
        for idx, val in isotopes.items():
            atoms[idx][4] = val
        # Trim trailing default zeros for compact JSON
        compact_atoms = []
        for a in atoms:
            if a[4] != 0:
                compact_atoms.append(a)
            elif a[3] != 0:
                compact_atoms.append(a[:4])
            else:
                compact_atoms.append(a[:3])
        out.append({"a": compact_atoms, "b": bonds})
    return out


def smiles_batch_to_templates(entries: list[tuple[str, str]], obabel_bin: str) -> list[dict]:
    """Convert [(name, smiles), ...] into clean 2D template dicts in one obabel invocation."""
    if not entries:
        return []
    inp = "\n".join(f"{smi} {i}" for i, (_, smi) in enumerate(entries)) + "\n"
    proc = subprocess.run([obabel_bin, "-ismi", "-osdf", "--gen2d"], input=inp, text=True, capture_output=True, check=True)
    parsed = parse_v2000_blocks(proc.stdout)
    if len(parsed) != len(entries):
        raise RuntimeError(f"obabel converted {len(parsed)} of {len(entries)} SMILES entries: {proc.stderr}")
    res = []
    for (name, _), mol in zip(entries, parsed):
        mol["n"] = name
        res.append(mol)
    return res


def make_tpl(name: str, atoms: list[list], bonds: list[list]) -> dict:
    clean_a = []
    for a in atoms:
        entry = [round(float(a[0]), 3), round(float(a[1]), 3), str(a[2])]
        if len(a) >= 4 and a[3] != 0:
            entry.append(int(a[3]))
        if len(a) >= 5 and a[4] != 0:
            if len(entry) < 4:
                entry.append(0)
            entry.append(int(a[4]))
        clean_a.append(entry)
    return {"n": name, "a": clean_a, "b": bonds}


# ---------------------------------------------------------------------------
# 3. Mathematical 2D/3D procedural geometry builders (rings, conformers, cages)
# ---------------------------------------------------------------------------
def regular_polygon(n: int, radius: float = 1.0, start_deg: float = -90.0) -> list[tuple[float, float]]:
    return [
        (radius * math.cos(math.radians(start_deg + 360.0 * k / n)),
         radius * math.sin(math.radians(start_deg + 360.0 * k / n)))
        for k in range(n)
    ]


def tilted_ring_series(base_pts: list[tuple[float, float]], base_bonds: list[list], labels: list[str],
                       orientations: tuple[str, str], extra_charge: int = 0) -> list[dict]:
    """Generate 16 planar + perspective-tilted templates (2 orientations x 8 views)."""
    items = []
    # Planar views
    for orient_idx, orient in enumerate(orientations):
        rot = 0.0 if orient_idx == 0 else math.pi / 2.0
        ca, sa = math.cos(rot), math.sin(rot)
        atoms = [[x * ca - y * sa, x * sa + y * ca, labels[i], extra_charge if i == 0 else 0]
                 for i, (x, y) in enumerate(base_pts)]
        items.append(make_tpl(f"{orient} (planar)", atoms, base_bonds))
    # Perspective views at tilt angles 0..90 deg (foreshortened Y + front bold cue)
    for deg in (0, 15, 30, 45, 60, 75, 90):
        for orient_idx, orient in enumerate(orientations):
            rot = math.radians(deg + (180 if orient_idx == 1 else 0))
            ca, sa = math.cos(rot), math.sin(rot)
            tilt_y = 0.42
            pts = []
            for x, y in base_pts:
                rx = x * ca - y * sa
                ry = x * sa + y * ca
                pts.append((rx, ry * tilt_y))
            atoms = [[pts[i][0], pts[i][1], labels[i], extra_charge if i == 0 else 0] for i in range(len(pts))]
            # Highlight frontmost edge (largest average Y) with Bold Single when planar single
            bonds = [list(b) for b in base_bonds]
            if bonds:
                front_i = max(range(len(bonds)), key=lambda idx: pts[bonds[idx][0]][1] + pts[bonds[idx][1]][1])
                if bonds[front_i][2] == "Single":
                    bonds[front_i][2] = "Bold Single"
            items.append(make_tpl(f"{orient} ({deg}°)", atoms, bonds))
    return items


def build_ring_perspective_categories() -> list[dict]:
    # 1. Benzene (6-ring)
    b6_pts = regular_polygon(6, 1.0, -90.0)
    b6_bonds = [[0, 1, "Double"], [1, 2, "Single"], [2, 3, "Double"], [3, 4, "Single"], [4, 5, "Double"], [5, 0, "Single"]]
    # 2. Cp- (5-ring)
    cp_pts = regular_polygon(5, 0.92, -90.0)
    cp_bonds = [[0, 1, "Double"], [1, 2, "Single"], [2, 3, "Double"], [3, 4, "Single"], [4, 0, "Single"]]
    # 3. Indenyl- (5+6 fused)
    s = 1.0
    h = s * math.sqrt(3.0) / 2.0
    ind_pts = [
        (0.0, -0.5 * s), (0.0, 0.5 * s), (-h, s), (-2 * h, 0.5 * s), (-2 * h, -0.5 * s), (-h, -s),
        (0.95 * s, -0.81 * s), (1.54 * s, 0.0), (0.95 * s, 0.81 * s),
    ]
    ind_bonds = [
        [0, 1, "Double"], [1, 2, "Single"], [2, 3, "Double"], [3, 4, "Single"], [4, 5, "Double"], [5, 0, "Single"],
        [0, 6, "Single"], [6, 7, "Double"], [7, 8, "Single"], [8, 1, "Single"],
    ]
    # 4. Fluorenyl- (6+5+6 fused)
    flu_pts = [
        (-0.5, 0.0), (0.5, 0.0), (0.81, -0.95), (0.0, -1.54), (-0.81, -0.95),
        (-1.45, 0.31), (-1.76, -0.64), (-1.12, -1.42), (-0.30, -1.78),
        (1.45, 0.31), (1.76, -0.64), (1.12, -1.42), (0.30, -1.78),
    ]
    flu_bonds = [
        [0, 1, "Single"], [1, 2, "Double"], [2, 3, "Single"], [3, 4, "Single"], [4, 0, "Double"],
        [0, 5, "Single"], [5, 6, "Double"], [6, 7, "Single"], [7, 4, "Double"],
        [1, 9, "Single"], [9, 10, "Double"], [10, 11, "Single"], [11, 2, "Single"],
    ]
    # Trim unused helper vertices 8, 12 cleanly -> use 13-atom canonical fluorene topology
    flu_pts = [
        (-0.5, 0.4), (0.5, 0.4), (0.81, -0.55), (0.0, -1.14), (-0.81, -0.55),
        (-1.20, 1.12), (-2.18, 0.90), (-2.49, -0.05), (-1.79, -0.77),
        (1.20, 1.12), (2.18, 0.90), (2.49, -0.05), (1.79, -0.77),
    ]
    flu_bonds = [
        [0, 1, "Single"], [1, 2, "Double"], [2, 3, "Single"], [3, 4, "Single"], [4, 0, "Double"],
        [0, 5, "Single"], [5, 6, "Double"], [6, 7, "Single"], [7, 8, "Double"], [8, 4, "Single"],
        [1, 9, "Single"], [9, 10, "Double"], [10, 11, "Single"], [11, 12, "Double"], [12, 2, "Single"],
    ]
    # 5. Tropylium (7-ring)
    t7_pts = regular_polygon(7, 1.15, -90.0)
    t7_bonds = [[0, 1, "Double"], [1, 2, "Single"], [2, 3, "Double"], [3, 4, "Single"], [4, 5, "Double"], [5, 6, "Single"], [6, 0, "Single"]]

    return [
        {"cat": "RingsBenzene", "items": tilted_ring_series(b6_pts, b6_bonds, ["C"] * 6, ("up", "side"), 0)},
        {"cat": "RingsCp-", "items": tilted_ring_series(cp_pts, cp_bonds, ["C"] * 5, ("down", "up"), -1)},
        {"cat": "RingsInd-", "items": tilted_ring_series(ind_pts, ind_bonds, ["C"] * len(ind_pts), ("down", "up"), -1)},
        {"cat": "RingsFlu-", "items": tilted_ring_series(flu_pts, flu_bonds, ["C"] * len(flu_pts), ("down", "up"), -1)},
        {"cat": "RingsTropylium", "items": tilted_ring_series(t7_pts, t7_bonds, ["C"] * 7, ("down", "up"), 1)},
    ]


def build_cycloalkanes() -> dict:
    items = []
    # 9..20 macrocycles in packed & unpacked variants (12 sizes x 2 = 24 items)
    names = {
        9: "Nonane", 10: "Decane", 11: "Undecane", 12: "Dodecane",
        13: "Tridecane", 14: "Tetradecane", 15: "Pentadecane", 16: "Hexadecane",
        17: "Heptadecane", 18: "Octadecane", 19: "Nonadecane", 20: "Icosane",
    }
    for n, nm in names.items():
        # Unpacked regular polygon
        r = 0.5 / math.sin(math.pi / n)
        pts = regular_polygon(n, r, -90.0)
        bonds = [[i, (i + 1) % n, "Single"] for i in range(n)]
        items.append(make_tpl(f"{n} {nm} unpacked", [[x, y, "C"] for x, y in pts], bonds))
        # Packed zig-zag macrocycle (elliptical modulation)
        pts_p = []
        for i in range(n):
            ang = -math.pi / 2 + 2.0 * math.pi * i / n
            rm = r * (0.92 if i % 2 == 0 else 0.72)
            pts_p.append((rm * 1.15 * math.cos(ang), rm * 0.85 * math.sin(ang)))
        items.append(make_tpl(f"{n} {nm} packed", [[x, y, "C"] for x, y in pts_p], bonds))
    return {"cat": "Cycloalkanes", "items": items}


def build_ring_conformers() -> dict:
    items = [
        make_tpl("4 Cyclobutane", [[-0.8, 0.2, "C"], [0.4, 0.4, "C"], [0.9, -0.3, "C"], [-0.3, -0.5, "C"]],
                 [[0, 1, "Bold Single"], [1, 2, "Single"], [2, 3, "Single"], [3, 0, "Single"]]),
        make_tpl("5 Cyclopentane Parallel Pentagon", [[-0.9, 0.4, "C"], [0.9, 0.4, "C"], [1.2, -0.3, "C"], [0.0, -0.9, "C"], [-1.2, -0.3, "C"]],
                 [[0, 1, "Bold Single"], [1, 2, "Single"], [2, 3, "Single"], [3, 4, "Single"], [4, 0, "Single"]]),
        make_tpl("5 Cyclopentane Envelope", [[-0.8, 0.3, "C"], [0.8, 0.3, "C"], [1.1, -0.3, "C"], [0.0, -1.0, "C"], [-1.1, -0.3, "C"]],
                 [[0, 1, "Bold Single"], [1, 2, "Protruding"], [2, 3, "Single"], [3, 4, "Single"], [4, 0, "Single"]]),
        make_tpl("6 Cyclohexane Boat", [[-1.2, -0.5, "C"], [-0.6, 0.4, "C"], [0.6, 0.4, "C"], [1.2, -0.5, "C"], [0.6, -0.1, "C"], [-0.6, -0.1, "C"]],
                 [[0, 1, "Single"], [1, 2, "Bold Single"], [2, 3, "Single"], [3, 4, "Single"], [4, 5, "Single"], [5, 0, "Single"]]),
        make_tpl("6 Cyclohexane Chair 1", [[-1.3, 0.2, "C"], [-0.45, 0.65, "C"], [0.45, 0.15, "C"], [1.3, -0.2, "C"], [0.45, -0.65, "C"], [-0.45, -0.15, "C"]],
                 [[0, 1, "Single"], [1, 2, "Single"], [2, 3, "Single"], [3, 4, "Single"], [4, 5, "Single"], [5, 0, "Single"]]),
        make_tpl("6 Cyclohexane Chair 2", [[1.3, 0.2, "C"], [0.45, 0.65, "C"], [-0.45, 0.15, "C"], [-1.3, -0.2, "C"], [-0.45, -0.65, "C"], [0.45, -0.15, "C"]],
                 [[0, 1, "Single"], [1, 2, "Single"], [2, 3, "Single"], [3, 4, "Single"], [4, 5, "Single"], [5, 0, "Single"]]),
        make_tpl("6 Cyclohexane Half-Chair", [[-1.2, 0.1, "C"], [-0.4, 0.55, "C"], [0.6, 0.55, "C"], [1.3, 0.0, "C"], [0.5, -0.55, "C"], [-0.5, -0.35, "C"]],
                 [[0, 1, "Single"], [1, 2, "Double"], [2, 3, "Single"], [3, 4, "Single"], [4, 5, "Single"], [5, 0, "Single"]]),
        make_tpl("6 Cyclohexane Twist-Boat", [[-1.1, -0.4, "C"], [-0.4, 0.5, "C"], [0.6, 0.2, "C"], [1.1, -0.4, "C"], [0.4, -0.6, "C"], [-0.5, -0.1, "C"]],
                 [[0, 1, "Single"], [1, 2, "Bold Single"], [2, 3, "Single"], [3, 4, "Single"], [4, 5, "Single"], [5, 0, "Single"]]),
        make_tpl("7 Cycloheptane Chair", [[-1.4, 0.2, "C"], [-0.7, 0.7, "C"], [0.3, 0.7, "C"], [1.1, 0.2, "C"], [1.3, -0.5, "C"], [0.2, -0.8, "C"], [-0.9, -0.5, "C"]],
                 [[0, 1, "Single"], [1, 2, "Bold Single"], [2, 3, "Single"], [3, 4, "Single"], [4, 5, "Single"], [5, 6, "Single"], [6, 0, "Single"]]),
    ]
    return {"cat": "RingConformers", "items": items}


def build_rotational_conformations() -> dict:
    # Staggered & Eclipsed Sawhorse + Newman-style views (4 items)
    items = [
        make_tpl("Sawhorse Staggered", [[-0.6, 0.4, "C"], [0.6, -0.4, "C"], [-0.6, 1.4, "H"], [-1.45, -0.1, "H"], [0.25, -0.1, "H"], [0.6, -1.4, "H"], [1.45, 0.1, "H"], [-0.25, 0.1, "H"]],
                 [[0, 1, "Single"], [0, 2, "Single"], [0, 3, "Single"], [0, 4, "Single"], [1, 5, "Single"], [1, 6, "Single"], [1, 7, "Single"]]),
        make_tpl("Sawhorse Eclipsed", [[-0.6, 0.4, "C"], [0.6, -0.4, "C"], [-0.6, 1.4, "H"], [-1.45, -0.1, "H"], [0.25, -0.1, "H"], [0.6, 0.6, "H"], [-0.25, -0.9, "H"], [1.45, -0.9, "H"]],
                 [[0, 1, "Single"], [0, 2, "Single"], [0, 3, "Single"], [0, 4, "Single"], [1, 5, "Single"], [1, 6, "Single"], [1, 7, "Single"]]),
        make_tpl("Newman Staggered", [[0.0, 0.0, "C"], [0.0, -1.0, "H"], [0.87, 0.5, "H"], [-0.87, 0.5, "H"], [0.0, 1.0, "H"], [0.87, -0.5, "H"], [-0.87, -0.5, "H"]],
                 [[0, 1, "Single"], [0, 2, "Single"], [0, 3, "Single"], [0, 4, "Dative"], [0, 5, "Dative"], [0, 6, "Dative"]]),
        make_tpl("Newman Eclipsed", [[0.0, 0.0, "C"], [0.0, -1.0, "H"], [0.87, 0.5, "H"], [-0.87, 0.5, "H"], [0.18, -0.98, "H"], [0.95, 0.34, "H"], [-0.77, 0.64, "H"]],
                 [[0, 1, "Single"], [0, 2, "Single"], [0, 3, "Single"], [0, 4, "Dative"], [0, 5, "Dative"], [0, 6, "Dative"]]),
    ]
    return {"cat": "RotationalConformations", "items": items}


def build_stereochem_configurations() -> dict:
    # 20 standard VSEPR & stereo coordination templates
    specs = [
        ("Linear", [[0, 0, "M"], [-1, 0, "L"], [1, 0, "L"]], [[0, 1, "Single"], [0, 2, "Single"]]),
        ("Bent", [[0, 0, "M"], [-0.87, 0.5, "L"], [0.87, 0.5, "L"]], [[0, 1, "Single"], [0, 2, "Single"]]),
        ("Trigonal Planar", [[0, 0, "M"], [0, -1, "L"], [0.87, 0.5, "L"], [-0.87, 0.5, "L"]], [[0, 1, "Single"], [0, 2, "Single"], [0, 3, "Single"]]),
        ("Trigonal Pyramidal", [[0, 0, "M"], [0, 0.9, "L"], [-0.85, 0.5, "L"], [0.85, 0.5, "L"]], [[0, 1, "Protruding"], [0, 2, "Single"], [0, 3, "Recessed"]]),
        ("T-Shaped", [[0, 0, "M"], [0, -1, "L"], [0, 1, "L"], [1, 0, "L"]], [[0, 1, "Single"], [0, 2, "Single"], [0, 3, "Single"]]),
        ("Tetrahedral 1", [[0, 0, "C"], [0, -1, "R1"], [-0.87, 0.5, "R2"], [0.87, 0.5, "R3"], [0.45, 0.85, "R4"]], [[0, 1, "Single"], [0, 2, "Single"], [0, 3, "Protruding"], [0, 4, "Recessed"]]),
        ("Tetrahedral 2", [[0, 0, "C"], [0, 1, "R1"], [-0.87, -0.5, "R2"], [0.87, -0.5, "R3"], [0.45, -0.85, "R4"]], [[0, 1, "Single"], [0, 2, "Single"], [0, 3, "Protruding"], [0, 4, "Recessed"]]),
        ("Square Planar", [[0, 0, "M"], [-0.85, -0.55, "L"], [0.85, -0.55, "L"], [0.85, 0.55, "L"], [-0.85, 0.55, "L"]], [[0, 1, "Recessed"], [0, 2, "Recessed"], [0, 3, "Protruding"], [0, 4, "Protruding"]]),
        ("See-Saw", [[0, 0, "M"], [0, -1, "L"], [0, 1, "L"], [0.87, 0.4, "L"], [0.87, -0.4, "L"]], [[0, 1, "Single"], [0, 2, "Single"], [0, 3, "Protruding"], [0, 4, "Recessed"]]),
        ("Trigonal Bipyramidal", [[0, 0, "M"], [0, -1, "L"], [0, 1, "L"], [-1, 0, "L"], [0.75, 0.45, "L"], [0.75, -0.45, "L"]], [[0, 1, "Single"], [0, 2, "Single"], [0, 3, "Single"], [0, 4, "Protruding"], [0, 5, "Recessed"]]),
        ("Square Pyramidal", [[0, 0, "M"], [0, -1, "L"], [-0.85, -0.25, "L"], [0.85, -0.25, "L"], [0.85, 0.55, "L"], [-0.85, 0.55, "L"]], [[0, 1, "Single"], [0, 2, "Recessed"], [0, 3, "Recessed"], [0, 4, "Protruding"], [0, 5, "Protruding"]]),
        ("Octahedral", [[0, 0, "M"], [0, -1, "L"], [0, 1, "L"], [-0.85, -0.4, "L"], [0.85, -0.4, "L"], [0.85, 0.4, "L"], [-0.85, 0.4, "L"]], [[0, 1, "Single"], [0, 2, "Single"], [0, 3, "Recessed"], [0, 4, "Recessed"], [0, 5, "Protruding"], [0, 6, "Protruding"]]),
        ("Pentagonal Planar", [[0, 0, "M"]] + [[x, y, "L"] for x, y in regular_polygon(5, 1.0, -90.0)], [[0, i + 1, "Single"] for i in range(5)]),
        ("Pentagonal Bipyramidal", [[0, 0, "M"], [0, -1.1, "L"], [0, 1.1, "L"], [-1, 0, "L"], [-0.45, -0.45, "L"], [0.75, -0.45, "L"], [0.85, 0.4, "L"], [-0.3, 0.5, "L"]], [[0, 1, "Single"], [0, 2, "Single"], [0, 3, "Single"], [0, 4, "Recessed"], [0, 5, "Recessed"], [0, 6, "Protruding"], [0, 7, "Protruding"]]),
        ("E-Alkene", [[-0.5, 0, "C"], [0.5, 0, "C"], [-1.0, -0.87, "R1"], [-1.0, 0.87, "H"], [1.0, 0.87, "R2"], [1.0, -0.87, "H"]], [[0, 1, "Double"], [0, 2, "Single"], [0, 3, "Single"], [1, 4, "Single"], [1, 5, "Single"]]),
        ("Z-Alkene", [[-0.5, 0, "C"], [0.5, 0, "C"], [-1.0, -0.87, "R1"], [-1.0, 0.87, "H"], [1.0, -0.87, "R2"], [1.0, 0.87, "H"]], [[0, 1, "Double"], [0, 2, "Single"], [0, 3, "Single"], [1, 4, "Single"], [1, 5, "Single"]]),
        ("Allene Axial Chiral", [[-1, 0, "C"], [0, 0, "C"], [1, 0, "C"], [-1.5, -0.87, "R1"], [-1.5, 0.87, "R2"], [1.6, -0.5, "R3"], [1.6, 0.5, "R4"]], [[0, 1, "Double"], [1, 2, "Double"], [0, 3, "Single"], [0, 4, "Single"], [2, 5, "Protruding"], [2, 6, "Recessed"]]),
        ("Fischer Cross", [[0, 0, "C"], [0, -1, "R1"], [0, 1, "R2"], [-1, 0, "R3"], [1, 0, "R4"]], [[0, 1, "Single"], [0, 2, "Single"], [0, 3, "Single"], [0, 4, "Single"]]),
        ("Syn-Diol", [[-1, 0, "C"], [0, -0.5, "C"], [1, 0, "C"], [2, -0.5, "C"], [0, -1.5, "O"], [1, 1.0, "O"]], [[0, 1, "Single"], [1, 2, "Single"], [2, 3, "Single"], [1, 4, "Protruding"], [2, 5, "Protruding"]]),
        ("Anti-Diol", [[-1, 0, "C"], [0, -0.5, "C"], [1, 0, "C"], [2, -0.5, "C"], [0, -1.5, "O"], [1, 1.0, "O"]], [[0, 1, "Single"], [1, 2, "Single"], [2, 3, "Single"], [1, 4, "Protruding"], [2, 5, "Recessed"]]),
    ]
    return {"cat": "StereochemicalConfigurations", "items": [make_tpl(n, a, b) for n, a, b in specs]}


def project_3d(pts3: list[tuple[float, float, float]], rx_deg: float = 20.0, ry_deg: float = 28.0) -> list[tuple[float, float]]:
    rx, ry = math.radians(rx_deg), math.radians(ry_deg)
    cx, sx = math.cos(rx), math.sin(rx)
    cy, sy = math.cos(ry), math.sin(ry)
    out = []
    for x, y, z in pts3:
        x1 = x * cy + z * sy
        z1 = -x * sy + z * cy
        y2 = y * cx - z1 * sx
        out.append((x1, y2))
    return out


def build_platonic_and_fullerenes() -> tuple[dict, dict]:
    # Platonic solids (5 items)
    tet3 = [(1, 1, 1), (1, -1, -1), (-1, 1, -1), (-1, -1, 1)]
    tet_b = [[i, j, "Single"] for i in range(4) for j in range(i + 1, 4)]
    cub3 = [(x, y, z) for x in (-1, 1) for y in (-1, 1) for z in (-1, 1)]
    cub_b = [[i, j, "Single"] for i in range(8) for j in range(i + 1, 8) if sum(abs(cub3[i][k] - cub3[j][k]) for k in range(3)) == 2]
    oct3 = [(1, 0, 0), (-1, 0, 0), (0, 1, 0), (0, -1, 0), (0, 0, 1), (0, 0, -1)]
    oct_b = [[i, j, "Single"] for i in range(6) for j in range(i + 1, 6) if sum(abs(oct3[i][k] - oct3[j][k]) for k in range(3)) == 2]
    phi = (1.0 + math.sqrt(5.0)) / 2.0
    dod3 = [(x, y, z) for x in (-1, 1) for y in (-1, 1) for z in (-1, 1)]
    dod3 += [(0, y / phi, z * phi) for y in (-1, 1) for z in (-1, 1)]
    dod3 += [(x / phi, y * phi, 0) for x in (-1, 1) for y in (-1, 1)]
    dod3 += [(x * phi, 0, z / phi) for x in (-1, 1) for z in (-1, 1)]
    d_edge = 2.0 / phi
    dod_b = [[i, j, "Single"] for i in range(len(dod3)) for j in range(i + 1, len(dod3))
             if abs(math.dist(dod3[i], dod3[j]) - d_edge) < 0.08]
    ico3 = [(0, y, z * phi) for y in (-1, 1) for z in (-1, 1)]
    ico3 += [(x, y * phi, 0) for x in (-1, 1) for y in (-1, 1)]
    ico3 += [(x * phi, 0, z) for x in (-1, 1) for z in (-1, 1)]
    ico_b = [[i, j, "Single"] for i in range(len(ico3)) for j in range(i + 1, len(ico3))
             if abs(math.dist(ico3[i], ico3[j]) - 2.0) < 0.08]

    platonic = {"cat": "PlatonicSolids", "items": [
        make_tpl("Tetrahedrane", [[x, y, "C"] for x, y in project_3d(tet3, 18, 26)], tet_b),
        make_tpl("Cubane", [[x, y, "C"] for x, y in project_3d(cub3, 20, 32)], cub_b),
        make_tpl("Octahedrane", [[x, y, "C"] for x, y in project_3d(oct3, 20, 28)], oct_b),
        make_tpl("Dodecahedrane", [[x, y, "C"] for x, y in project_3d(dod3, 18, 24)], dod_b),
        make_tpl("Icosahedrane", [[x, y, "C"] for x, y in project_3d(ico3, 18, 24)], ico_b),
    ]}

    def verify_and_relax_fullerene(
        name: str,
        pts3: list[tuple[float, float, float]],
        bonds: list[list],
        relax_iters: int = 0,
    ) -> list[tuple[float, float, float]]:
        """Verify strict IUPAC fullerene graph invariants: connected, 3-regular, E == 3*V/2."""
        n = len(pts3)
        adj = [set() for _ in range(n)]
        seen_edges: set[tuple[int, int]] = set()
        for u, v, _ in bonds:
            if not (0 <= u < n and 0 <= v < n and u != v):
                raise AssertionError(f"{name}: invalid bond ({u}, {v})")
            edge = (min(u, v), max(u, v))
            if edge in seen_edges:
                raise AssertionError(f"{name}: duplicate bond {edge}")
            seen_edges.add(edge)
            adj[u].add(v)
            adj[v].add(u)
        if len(bonds) != 3 * n // 2:
            raise AssertionError(f"{name}: expected {3 * n // 2} edges, got {len(bonds)}")
        bad_deg = [(i, len(adj[i])) for i in range(n) if len(adj[i]) != 3]
        if bad_deg:
            raise AssertionError(f"{name}: non-trivalent vertices {bad_deg[:5]}")
        visited = {0}
        q = deque([0])
        while q:
            cur = q.popleft()
            for nb in adj[cur]:
                if nb not in visited:
                    visited.add(nb)
                    q.append(nb)
        if len(visited) != n:
            raise AssertionError(f"{name}: disconnected cage ({len(visited)}/{n} reachable)")

        pts = [list(p) for p in pts3]
        target_len = 2.0
        for _ in range(relax_iters):
            forces = [[0.0, 0.0, 0.0] for _ in range(n)]
            for u, v, _ in bonds:
                dx = pts[v][0] - pts[u][0]
                dy = pts[v][1] - pts[u][1]
                dz = pts[v][2] - pts[u][2]
                d = math.sqrt(dx * dx + dy * dy + dz * dz) + 1e-9
                f = 0.25 * (d - target_len) / d
                forces[u][0] += f * dx; forces[u][1] += f * dy; forces[u][2] += f * dz
                forces[v][0] -= f * dx; forces[v][1] -= f * dy; forces[v][2] -= f * dz
            cutoff2 = (2.4 * target_len) ** 2
            for i in range(n):
                for j in range(i + 1, n):
                    if j in adj[i]:
                        continue
                    dx = pts[j][0] - pts[i][0]
                    dy = pts[j][1] - pts[i][1]
                    dz = pts[j][2] - pts[i][2]
                    d2 = dx * dx + dy * dy + dz * dz + 1e-6
                    if d2 < cutoff2:
                        d = math.sqrt(d2)
                        f = 0.12 / (d2 * d)
                        forces[i][0] -= f * dx; forces[i][1] -= f * dy; forces[i][2] -= f * dz
                        forces[j][0] += f * dx; forces[j][1] += f * dy; forces[j][2] += f * dz
            for i in range(n):
                pts[i][0] += forces[i][0]
                pts[i][1] += forces[i][1]
                pts[i][2] += forces[i][2]
            cx = sum(p[0] for p in pts) / n
            cy = sum(p[1] for p in pts) / n
            cz = sum(p[2] for p in pts) / n
            for p in pts:
                p[0] -= cx; p[1] -= cy; p[2] -= cz
        return [(p[0], p[1], p[2]) for p in pts]

    # Fullerenes: exact trivalent closed cages — C20 (Ih), C26 (D3h), C60 (Ih), C70 (D5h)
    c60_set: set[tuple[float, float, float]] = set()
    def add_even_perms(t):
        a, b, c = t
        for p in ((a, b, c), (b, c, a), (c, a, b)):
            for sa in (-1, 1):
                for sb in (-1, 1):
                    for sc in (-1, 1):
                        c60_set.add((round(sa * p[0], 6), round(sb * p[1], 6), round(sc * p[2], 6)))
    add_even_perms((0.0, 1.0, 3.0 * phi))
    add_even_perms((2.0, 1.0 + 2.0 * phi, phi))
    add_even_perms((1.0, 2.0 + phi, 2.0 * phi))
    c60_raw = sorted(c60_set)
    # Align a 5-fold symmetry axis (0, 1, phi) to +z so the equator cleanly splits two 30-atom caps
    norm5 = math.hypot(1.0, phi)
    ct5, st5 = phi / norm5, 1.0 / norm5
    c60_3 = [(x, ct5 * y - st5 * z, st5 * y + ct5 * z) for x, y, z in c60_raw]
    c60_b = [[i, j, "Single"] for i in range(len(c60_3)) for j in range(i + 1, len(c60_3))
             if abs(math.dist(c60_3[i], c60_3[j]) - 2.0) < 0.12]
    c60_3 = verify_and_relax_fullerene("C60", c60_3, c60_b, relax_iters=0)

    # C70 (D5h): mirror the 30-atom 5-fold polar cap of C60 across z=0 and insert a 10-atom equatorial belt
    # yielding V=70, E=105, 12 pentagons + 25 hexagons, every vertex strictly trivalent.
    top_idx = [i for i in range(60) if c60_3[i][2] > 0.0]
    top_set = set(top_idx)
    top_adj: dict[int, list[int]] = {i: [] for i in top_idx}
    for u, v, _ in c60_b:
        if u in top_set and v in top_set:
            top_adj[u].append(v)
            top_adj[v].append(u)
    top_rim = sorted(
        [i for i in top_idx if len(top_adj[i]) == 2],
        key=lambda i: math.atan2(c60_3[i][1], c60_3[i][0]),
    )
    if top_rim[1] not in top_adj[top_rim[0]]:
        top_rim = top_rim[1:] + top_rim[:1]
    dz70 = 1.0
    top_map = {i: k for k, i in enumerate(top_idx)}
    c70_init: list[tuple[float, float, float]] = [
        (c60_3[i][0], c60_3[i][1], c60_3[i][2] + dz70) for i in top_idx
    ]
    c70_init += [
        (c60_3[i][0], c60_3[i][1], -(c60_3[i][2] + dz70)) for i in top_idx
    ]
    for i in top_rim:
        c70_init.append((1.03 * c60_3[i][0], 1.03 * c60_3[i][1], 0.0))
    c70_b: list[list] = []
    for u, v, _ in c60_b:
        if u in top_set and v in top_set:
            tu, tv = top_map[u], top_map[v]
            c70_b.append([tu, tv, "Single"])
            c70_b.append([30 + tu, 30 + tv, "Single"])
    for k, i in enumerate(top_rim):
        tk = top_map[i]
        ek = 60 + k
        c70_b.append([tk, ek, "Single"])
        c70_b.append([30 + tk, ek, "Single"])
    for m in range(5):
        c70_b.append([60 + 2 * m + 1, 60 + ((2 * m + 2) % 10), "Single"])
    c70_3 = verify_and_relax_fullerene("C70", c70_init, c70_b, relax_iters=250)

    # C26 (D3h): exact 26-vertex fullerene cage (1 + 3 + 6 + 6 + 6 + 3 + 1), V=26, E=39,
    # 12 pentagons + 3 equatorial hexagons, every vertex strictly trivalent.
    c26_init: list[tuple[float, float, float]] = [(0.0, 0.0, 2.15)]
    for i in range(3):
        ang = math.radians(120.0 * i)
        c26_init.append((1.28 * math.cos(ang), 1.28 * math.sin(ang), 1.65))
    for i in range(3):
        for off in (-32.0, 32.0):
            ang = math.radians(120.0 * i + off)
            c26_init.append((2.10 * math.cos(ang), 2.10 * math.sin(ang), 0.72))
    for i in range(3):
        for off in (-22.0, 22.0):
            ang = math.radians(120.0 * i + off)
            c26_init.append((2.32 * math.cos(ang), 2.32 * math.sin(ang), 0.0))
    for i in range(3):
        for off in (-32.0, 32.0):
            ang = math.radians(120.0 * i + off)
            c26_init.append((2.10 * math.cos(ang), 2.10 * math.sin(ang), -0.72))
    for i in range(3):
        ang = math.radians(120.0 * i)
        c26_init.append((1.28 * math.cos(ang), 1.28 * math.sin(ang), -1.65))
    c26_init.append((0.0, 0.0, -2.15))
    c26_b: list[list] = []
    for i in range(3):
        a, b0, b1 = 1 + i, 4 + 2 * i, 4 + 2 * i + 1
        c0, c1 = 10 + 2 * i, 10 + 2 * i + 1
        bp0, bp1, ap = 16 + 2 * i, 16 + 2 * i + 1, 22 + i
        c26_b += [
            [0, a, "Single"], [a, b0, "Single"], [a, b1, "Single"],
            [b1, 4 + ((2 * i + 2) % 6), "Single"],
            [b0, c0, "Single"], [b1, c1, "Single"], [c0, c1, "Single"],
            [c0, bp0, "Single"], [c1, bp1, "Single"],
            [bp1, 16 + ((2 * i + 2) % 6), "Single"],
            [ap, bp0, "Single"], [ap, bp1, "Single"], [25, ap, "Single"],
        ]
    c26_3 = verify_and_relax_fullerene("C26", c26_init, c26_b, relax_iters=250)
    dod3_verified = verify_and_relax_fullerene("C20", dod3, dod_b, relax_iters=0)

    fullerenes = {"cat": "Fullerenes", "items": [
        make_tpl("C20", [[x, y, "C"] for x, y in project_3d(dod3_verified, 15, 22)], dod_b),
        make_tpl("C26", [[x, y, "C"] for x, y in project_3d(c26_3, 20, 25)], c26_b),
        make_tpl("C60", [[x, y, "C"] for x, y in project_3d(c60_3, 18, 25)], c60_b),
        make_tpl("C70", [[x, y, "C"] for x, y in project_3d(c70_3, 22, 30)], c70_b),
    ]}
    return platonic, fullerenes


def build_metallocenes() -> tuple[dict, dict]:
    def cp_ring(cy: float, w: float = 1.0, h: float = 0.34, flip: bool = False):
        pts = regular_polygon(5, 1.0, 90.0 if flip else -90.0)
        return [(x * w, cy + y * h) for x, y in pts]

    def make_set(ionic: bool) -> list[dict]:
        bond_t = "Dative" if ionic else "Single"
        m_chg = 2 if ionic else 0
        c_chg = -1 if ionic else 0
        items = []
        # 1. Half-sandwich
        top = cp_ring(-0.9)
        atoms = [[x, y, "C", c_chg if i == 0 else 0] for i, (x, y) in enumerate(top)] + [[0.0, 0.5, "M", m_chg]]
        bonds = [[i, (i + 1) % 5, "Single"] for i in range(5)] + [[5, 0, bond_t], [5, 2, bond_t], [5, 3, bond_t]]
        items.append(make_tpl("Half-Sandwich", atoms, bonds))
        # 2..10 variants (Ferrocene Staggered, Eclipsed, Bent, Ansa, Titanocene, Zirconocene, Cobaltocene, Nickelocene, Chromocene)
        for nm, metal, tilt, bent in [
            ("Ferrocene Staggered", "Fe", True, False),
            ("Ferrocene Eclipsed", "Fe", False, False),
            ("Bent Metallocene (Front)", "Ti", False, True),
            ("Bent Metallocene (Side)", "Zr", True, True),
            ("Ansa-bis(Cp)", "Ti", False, True),
            ("Cobaltocene", "Co", True, False),
            ("Nickelocene", "Ni", True, False),
            ("Chromocene", "Cr", True, False),
            ("Manganocene", "Mn", False, False),
        ]:
            r1 = cp_ring(-1.05, 1.0, 0.32, flip=False)
            r2 = cp_ring(1.05, 1.0, 0.32, flip=tilt)
            if bent:
                r1 = [(x - 0.35, y) for x, y in r1]
                r2 = [(x - 0.35, y) for x, y in r2]
            a_list = [[x, y, "C", c_chg if i == 0 else 0] for i, (x, y) in enumerate(r1)]
            a_list += [[x, y, "C", c_chg if i == 0 else 0] for i, (x, y) in enumerate(r2)]
            a_list += [[0.0, 0.0, metal, m_chg]]
            b_list = [[i, (i + 1) % 5, "Single"] for i in range(5)] + [[5 + i, 5 + (i + 1) % 5, "Single"] for i in range(5)]
            b_list += [[10, 0, bond_t], [10, 2, bond_t], [10, 5, bond_t], [10, 7, bond_t]]
            if bent:
                a_list += [[1.0, -0.5, "Cl"], [1.0, 0.5, "Cl"]]
                b_list += [[10, 11, "Single"], [10, 12, "Single"]]
            items.append(make_tpl(nm, a_list, b_list))
        return items

    return (
        {"cat": "MetallocenesCovalent", "items": make_set(False)},
        {"cat": "MetallocenesIonic", "items": make_set(True)},
    )


def build_fischer_sugar(name: str, oh_right_flags: list[bool]) -> dict:
    """Build a crisp Fischer projection for an aldose with len(oh_right_flags) chiral carbons."""
    n = len(oh_right_flags)
    atoms = [[0.0, 0.0, "C"], [0.85, -0.5, "O"]]  # C1=O (CHO)
    bonds = [[0, 1, "Double"]]
    prev = 0
    for k, oh_right in enumerate(oh_right_flags):
        y = float(k + 1)
        ci = len(atoms)
        atoms.append([0.0, y, "C"])
        bonds.append([prev, ci, "Single"])
        oi = len(atoms)
        hi = len(atoms) + 1
        if oh_right:
            atoms.append([1.0, y, "O"])
            atoms.append([-1.0, y, "H"])
        else:
            atoms.append([-1.0, y, "O"])
            atoms.append([1.0, y, "H"])
        bonds.append([ci, oi, "Single"])
        bonds.append([ci, hi, "Single"])
        prev = ci
    # Terminal CH2OH
    clast = len(atoms)
    atoms.append([0.0, float(n + 1), "C"])
    bonds.append([prev, clast, "Single"])
    olast = len(atoms)
    atoms.append([1.0, float(n + 1), "O"])
    bonds.append([clast, olast, "Single"])
    return make_tpl(name, atoms, bonds)


def build_sugars_categories(obabel_bin: str) -> list[dict]:
    # 8 D-aldohexoses x 3 forms (Fischer, Furanose, Pyranose) = 24 items
    hexoses = [
        ("Allose",    [True, True, True, True],   "OC[C@H]1O[C@H](O)[C@H](O)[C@@H](O)[C@@H]1O", "OC[C@@H](O)[C@H]1O[C@H](O)[C@H](O)[C@@H]1O"),
        ("Altrose",   [False, True, True, True],  "OC[C@H]1O[C@H](O)[C@@H](O)[C@@H](O)[C@@H]1O", "OC[C@@H](O)[C@H]1O[C@H](O)[C@@H](O)[C@@H]1O"),
        ("Glucose",   [True, False, True, True],  "OC[C@H]1O[C@H](O)[C@H](O)[C@@H](O)[C@H]1O",  "OC[C@@H](O)[C@H]1O[C@H](O)[C@H](O)[C@H]1O"),
        ("Mannose",   [False, False, True, True], "OC[C@H]1O[C@H](O)[C@@H](O)[C@@H](O)[C@H]1O", "OC[C@@H](O)[C@H]1O[C@H](O)[C@@H](O)[C@H]1O"),
        ("Gulose",    [True, True, False, True],  "OC[C@H]1O[C@H](O)[C@H](O)[C@H](O)[C@@H]1O",  "OC[C@@H](O)[C@@H]1O[C@H](O)[C@H](O)[C@@H]1O"),
        ("Idose",     [False, True, False, True], "OC[C@H]1O[C@H](O)[C@@H](O)[C@H](O)[C@@H]1O", "OC[C@@H](O)[C@@H]1O[C@H](O)[C@@H](O)[C@@H]1O"),
        ("Galactose", [True, False, False, True], "OC[C@H]1O[C@H](O)[C@H](O)[C@H](O)[C@H]1O",   "OC[C@@H](O)[C@@H]1O[C@H](O)[C@H](O)[C@H]1O"),
        ("Talose",    [False, False, False, True],"OC[C@H]1O[C@H](O)[C@@H](O)[C@H](O)[C@H]1O",  "OC[C@@H](O)[C@@H]1O[C@H](O)[C@@H](O)[C@H]1O"),
    ]
    smi_entries = []
    for nm, _, pyr, fur in hexoses:
        smi_entries.append((f"D-{nm} Furanose", fur))
        smi_entries.append((f"D-{nm} Pyranose", pyr))
    ring_tpls = smiles_batch_to_templates(smi_entries, obabel_bin)

    sugars_items = []
    for idx, (nm, flags, _, _) in enumerate(hexoses):
        sugars_items.append(build_fischer_sugar(f"D-{nm} Fischer Projection", flags))
        sugars_items.append(ring_tpls[2 * idx])
        sugars_items.append(ring_tpls[2 * idx + 1])

    polyoses_items = [
        build_fischer_sugar("D-Glyceraldehyde Fischer", [True]),
        build_fischer_sugar("D-Erythrose Fischer", [True, True]),
        build_fischer_sugar("D-Threose Fischer", [False, True]),
        build_fischer_sugar("D-Ribose Fischer", [True, True, True]),
        build_fischer_sugar("D-Arabinose Fischer", [False, True, True]),
        build_fischer_sugar("D-Xylose Fischer", [True, False, True]),
        build_fischer_sugar("D-Lyxose Fischer", [False, False, True]),
    ]

    sugars_base = [
        build_fischer_sugar("Fischer Base", [True, True, True]),
        make_tpl("Pyranose Haworth Base",
                 [[-1.1, 0.2, "C"], [-0.55, 0.65, "C"], [0.55, 0.65, "C"], [1.1, 0.2, "C"], [0.55, -0.4, "O"], [-0.55, -0.4, "C"]],
                 [[0, 1, "Single"], [1, 2, "Bold Single"], [2, 3, "Single"], [3, 4, "Single"], [4, 5, "Single"], [5, 0, "Single"]]),
        make_tpl("Furanose Haworth Base (Right)",
                 [[-0.95, 0.2, "C"], [-0.55, 0.75, "C"], [0.55, 0.75, "C"], [0.95, 0.2, "C"], [0.0, -0.45, "O"]],
                 [[0, 1, "Single"], [1, 2, "Bold Single"], [2, 3, "Single"], [3, 4, "Single"], [4, 0, "Single"]]),
        make_tpl("Furanose Haworth Base (Left)",
                 [[0.95, 0.2, "C"], [0.55, 0.75, "C"], [-0.55, 0.75, "C"], [-0.95, 0.2, "C"], [0.0, -0.45, "O"]],
                 [[0, 1, "Single"], [1, 2, "Bold Single"], [2, 3, "Single"], [3, 4, "Single"], [4, 0, "Single"]]),
    ]
    return [
        {"cat": "Sugars", "items": sugars_items},
        {"cat": "SugarsBase", "items": sugars_base},
        {"cat": "Polyoses", "items": polyoses_items},
    ]


def build_amino_acids(obabel_bin: str) -> dict:
    # Exact 20 standard proteinogenic L-amino acids: L-Alanine FIRST so CIP == (S)!
    # Each has 3 variants (Full molecule, Peptide chain residue, Side chain) = 60 items.
    aas = [
        ("Alanine Ala A",       "C[C@H](N)C(=O)O",                    "C[C@H](N)C=O",                     "C"),
        ("Arginine Arg R",      "N=C(N)NCCC[C@H](N)C(=O)O",           "N=C(N)NCCC[C@H](N)C=O",            "CCCNC(=N)N"),
        ("Asparagine Asn N",    "NC(=O)C[C@H](N)C(=O)O",              "NC(=O)C[C@H](N)C=O",               "CC(=O)N"),
        ("Aspartic acid Asp D", "OC(=O)C[C@H](N)C(=O)O",              "OC(=O)C[C@H](N)C=O",               "CC(=O)O"),
        ("Cysteine Cys C",      "SC[C@H](N)C(=O)O",                   "SC[C@H](N)C=O",                    "CS"),
        ("Glutamine Gln Q",     "NC(=O)CC[C@H](N)C(=O)O",             "NC(=O)CC[C@H](N)C=O",              "CCC(=O)N"),
        ("Glutamic acid Glu E", "OC(=O)CC[C@H](N)C(=O)O",             "OC(=O)CC[C@H](N)C=O",              "CCC(=O)O"),
        ("Glycine Gly G",       "NCC(=O)O",                           "NCC=O",                            "C"),
        ("Histidine His H",     "N[C@@H](Cc1c[nH]cn1)C(=O)O",         "N[C@@H](Cc1c[nH]cn1)C=O",          "Cc1c[nH]cn1"),
        ("Isoleucine Ile I",    "CC[C@H](C)[C@H](N)C(=O)O",           "CC[C@H](C)[C@H](N)C=O",            "C[C@@H](C)CC"),
        ("Leucine Leu L",       "CC(C)C[C@H](N)C(=O)O",               "CC(C)C[C@H](N)C=O",                "CC(C)C"),
        ("Lysine Lys K",        "NCCCC[C@H](N)C(=O)O",                "NCCCC[C@H](N)C=O",                 "CCCCN"),
        ("Methionine Met M",    "CSCC[C@H](N)C(=O)O",                 "CSCC[C@H](N)C=O",                  "CCSC"),
        ("Phenylalanine Phe F", "N[C@@H](Cc1ccccc1)C(=O)O",           "N[C@@H](Cc1ccccc1)C=O",            "Cc1ccccc1"),
        ("Proline Pro P",       "O=C(O)[C@@H]1CCCN1",                 "O=C[C@@H]1CCCN1",                  "C1CCNC1"),
        ("Serine Ser S",        "OC[C@H](N)C(=O)O",                   "OC[C@H](N)C=O",                    "CO"),
        ("Threonine Thr T",     "C[C@@H](O)[C@H](N)C(=O)O",           "C[C@@H](O)[C@H](N)C=O",            "C[C@@H](O)C"),
        ("Tryptophan Trp W",    "N[C@@H](Cc1c[nH]c2ccccc12)C(=O)O",   "N[C@@H](Cc1c[nH]c2ccccc12)C=O",    "Cc1c[nH]c2ccccc12"),
        ("Tyrosine Tyr Y",      "N[C@@H](Cc1ccc(O)cc1)C(=O)O",        "N[C@@H](Cc1ccc(O)cc1)C=O",         "Cc1ccc(O)cc1"),
        ("Valine Val V",        "CC(C)[C@H](N)C(=O)O",                "CC(C)[C@H](N)C=O",                 "C(C)C"),
    ]
    entries = []
    for label, full_s, chain_s, side_s in aas:
        base = label.split()[0]
        entries.append((label, full_s))
        entries.append((f"{base} chain", chain_s))
        entries.append((f"{base} side chain", side_s))
    return {"cat": "AminoAcids", "items": smiles_batch_to_templates(entries, obabel_bin)}


def build_smiles_categories(obabel_bin: str) -> list[dict]:
    cat_specs = [
        ("Nucleotides", [
            ("Adenine", "Nc1ncnc2[nH]cnc12"),
            ("Guanine", "Nc1nc2[nH]cnc2c(=O)[nH]1"),
            ("Cytosine", "Nc1cc[nH]c(=O)n1"),
            ("Thymine", "Cc1c[nH]c(=O)[nH]c1=O"),
            ("Uracil", "O=c1cc[nH]c(=O)[nH]1"),
            ("Adenosine", "Nc1ncnc2c1ncn2[C@@H]1O[C@H](CO)[C@@H](O)[C@H]1O"),
            ("Guanosine", "Nc1nc2c(ncn2[C@@H]2O[C@H](CO)[C@@H](O)[C@H]2O)c(=O)[nH]1"),
            ("Cytidine", "Nc1ccn([C@@H]2O[C@H](CO)[C@@H](O)[C@H]2O)c(=O)n1"),
            ("Thymidine", "Cc1cn([C@H]2C[C@H](O)[C@@H](CO)O2)c(=O)[nH]c1=O"),
            ("Uridine", "O=c1ccn([C@@H]2O[C@H](CO)[C@@H](O)[C@H]2O)c(=O)[nH]1"),
            ("AMP", "Nc1ncnc2c1ncn2[C@@H]1O[C@H](COP(=O)(O)O)[C@@H](O)[C@H]1O"),
            ("GMP", "Nc1nc2c(ncn2[C@@H]2O[C@H](COP(=O)(O)O)[C@@H](O)[C@H]2O)c(=O)[nH]1"),
            ("CMP", "Nc1ccn([C@@H]2O[C@H](COP(=O)(O)O)[C@@H](O)[C@H]2O)c(=O)n1"),
            ("TMP", "Cc1cn([C@H]2C[C@H](O)[C@@H](COP(=O)(O)O)O2)c(=O)[nH]c1=O"),
            ("UMP", "O=c1ccn([C@@H]2O[C@H](COP(=O)(O)O)[C@@H](O)[C@H]2O)c(=O)[nH]1"),
            ("ATP", "Nc1ncnc2c1ncn2[C@@H]1O[C@H](COP(=O)(O)OP(=O)(O)OP(=O)(O)O)[C@@H](O)[C@H]1O"),
        ]),
        ("Vitamins", [
            ("Vitamin A (Retinol)", "CC1=C(/C=C/C(C)=C/C=C/C(C)=C/CO)C(C)(C)CCC1"),
            ("Vitamin B1 (Thiamine)", "Cc1ncc(C[n+]2csc(CCO)c2C)c(N)n1"),
            ("Vitamin B2 (Riboflavin)", "Cc1cc2nc3c(=O)[nH]c(=O)nc3n(C[C@H](O)[C@H](O)[C@H](O)CO)c2cc1C"),
            ("Vitamin B3 (Niacin)", "O=C(O)c1cccnc1"),
            ("Vitamin B5 (Pantothenic acid)", "CC(C)(CO)[C@@H](O)C(=O)NCCC(=O)O"),
            ("Vitamin B6 (Pyridoxine)", "Cc1ncc(CO)c(CO)c1O"),
            ("Vitamin B7 (Biotin)", "O=C(O)CCCC[C@@H]1SC[C@@H]2NC(=O)N[C@H]12"),
            ("Vitamin B9 (Folic acid)", "Nc1nc2ncc(CNc3ccc(C(=O)N[C@@H](CCC(=O)O)C(=O)O)cc3)nc2c(=O)[nH]1"),
            ("Vitamin C (Ascorbic acid)", "OC[C@H](O)[C@H]1OC(=O)C(O)=C1O"),
            ("Vitamin D2", "CC(C)[C@@H](C)/C=C/[C@@H](C)[C@H]1CC[C@H]2/C(=C/C=C3\\C[C@@H](O)CCC3=C)CCC[C@@]12C"),
            ("Vitamin D3", "CC(C)CCC[C@@H](C)[C@H]1CC[C@H]2/C(=C/C=C3\\C[C@@H](O)CCC3=C)CCC[C@@]12C"),
            ("Vitamin E (alpha-Tocopherol)", "Cc1c(C)c2c(c(C)c1O)CC[C@@](C)(CCC[C@H](C)CCC[C@H](C)CCCC(C)C)O2"),
            ("Vitamin K1", "CC1=C(C/C=C(\\C)CCC[C@H](C)CCC[C@H](C)CCCC(C)C)C(=O)c2ccccc2C1=O"),
            ("Vitamin K3 (Menadione)", "CC1=CC(=O)c2ccccc2C1=O"),
        ]),
        ("FunctionalGroups", [
            ("Alkenyl", "CC=CC"), ("Alkynyl", "CC#CC"), ("Amine", "CN"), ("Ammonium", "C[NH3+]"),
            ("Azide", "CN=[N+]=[N-]"), ("Nitrile", "CC#N"), ("Nitro", "C[N+](=O)[O-]"), ("Nitroso", "CN=O"),
            ("Aldehyde", "CC=O"), ("Ketone", "CC(=O)C"), ("Carboxylic Acid", "CC(=O)O"), ("Ester", "CC(=O)OC"),
            ("Amide", "CC(=O)N"), ("Acyl Chloride", "CC(=O)Cl"), ("Anhydride", "CC(=O)OC(=O)C"), ("Carbamate", "CNC(=O)OC"),
            ("Urea", "CNC(=O)NC"), ("Guanidine", "CNC(=N)N"), ("Sulfonic Acid", "CS(=O)(=O)O"), ("Sulfonamide", "CS(=O)(=O)N"),
            ("Sulfoxide", "CS(=O)C"), ("Sulfone", "CS(=O)(=O)C"), ("Thiol", "CS"), ("Disulfide", "CSSC"),
            ("Ether", "COC"), ("Epoxide", "C1CO1"), ("Alcohol", "CO"), ("Phosphate", "COP(=O)(O)O"),
            ("Boronic Acid", "CB(O)O"), ("Boc", "CC(C)(C)OC(=O)N"), ("Tosyl", "Cc1ccc(S(=O)(=O)Cl)cc1"), ("Trimethylsilyl", "C[Si](C)(C)C"),
        ]),
        ("PAH", [
            ("Naphthalene", "c1ccc2ccccc2c1"),
            ("Anthracene", "c1ccc2cc3ccccc3cc2c1"),
            ("Phenanthrene", "c1ccc2c(c1)ccc1ccccc12"),
            ("Naphthacene", "c1ccc2cc3cc4ccccc4cc3cc2c1"),
            ("Pyrene", "c1cc2ccc3cccc4ccc(c1)c2c34"),
            ("Chrysene", "c1ccc2c(c1)ccc1c2ccc2ccccc21"),
            ("Triphenylene", "c1ccc2c(c1)c1ccccc1c1ccccc21"),
            ("Perylene", "c1cc2cccc3c4cccc5cccc(c(c1)c23)c45"),
            ("Benzo[a]pyrene", "c1ccc2c(c1)cc1ccc3cccc4ccc2c1c34"),
            ("Coronene", "c1cc2ccc3ccc4ccc5ccc6ccc1c1c2c3c4c5c61"),
            ("Pentacene", "c1ccc2cc3cc4cc5ccccc5cc4cc3cc2c1"),
        ]),
        ("CyclicTerpenes", [
            ("Bornane", "CC1(C)C2CCC1(C)CC2"),
            ("Carane", "CC1CCC2C(C1)C2(C)C"),
            ("Menthane", "CC1CCC(C(C)C)CC1"),
            ("Norbornane", "C1CC2CCC1C2"),
            ("Pinane", "CC1CCC2CC1C2(C)C"),
            ("Thujane", "CC(C)C12CCC(C)C1C2"),
            ("Camphor", "CC1(C)C2CCC1(C)C(=O)C2"),
            ("Limonene", "CC1=CCC(C(=C)C)CC1"),
            ("Menthol", "CC1CCC(C(C)C)C(O)C1"),
        ]),
        ("Polycycles", [
            ("Decahydronaphthalene", "C1CCC2CCCCC2C1"),
            ("Hydrindane", "C1CCC2CCCC2C1"),
            ("Tetradecahydroanthracene", "C1CCC2CC3CCCCC3CC2C1"),
            ("Tetradecahydrophenanthrene", "C1CCC2C(C1)CCC1CCCCC21"),
            ("Dodecahydro-1H-fluorene", "C1CCC2C(C1)CC1CCCCC21"),
            ("Bicyclo[2.2.2]octane", "C1CC2CCC1CC2"),
            ("Bicyclo[3.3.1]nonane", "C1CC2CCCC(C1)C2"),
            ("Spiro[4.5]decane", "C1CCC2(C1)CCCCC2"),
            ("Gonane (Steroid Core)", "C1CCC2C(C1)CCC1C2CCC2CCCC12"),
        ]),
        ("Diamondoids", [
            ("Adamantane", "C1C2CC3CC1CC(C2)C3"),
            ("Diamantane", "C1C2CC3CC1C1CC4CC(C2)C3C4C1"),
            ("Triamantane", "C1C2CC3C4CC5CC(C2)C1C1CC2CC(C41)C5C32"),
        ]),
        ("OtherCages", [
            ("Basketane", "C1CC2C3C4C1C1C2C3C41"),
            ("Barrelene", "C1=CC2C=CC1C=C2"),
            ("Bullvalene", "C1=CC2C3C2C=CC1C=C3"),
            ("Cuneane", "C12C3C4C1C1C2C3C41"),
            ("Twistane", "C1CC2CC3CCC1C3C2"),
            ("Noradamantane", "C1CC2CC3CC1C3C2"),
            ("Bicyclo[1.1.1]pentane", "C1C2CC1C2"),
            ("Bicyclo[2.1.1]hexane", "C1CC2CC1C2"),
            ("Bicyclo[3.2.1]octane", "C1CCC2CCC(C1)C2"),
            ("Housane", "C1CC2CC12"),
            ("Quadricyclane", "C1C2C3C1C1C2C31"),
            ("Prismane", "C12C3C1C1C2C31"),
            ("Dewar Benzene", "C1=CC2C=CC12"),
            ("Benzvalene", "C1=CC2C3C1C23"),
            ("Propellane", "C1CC23CCC12CC3"),
            ("Fenestrane", "C1CC23CCC24CCC42CCC132"),
            ("Tricyclodecane", "C1CC2C3CCC(C3)C2C1"),
        ]),
    ]
    out = []
    for cat_id, entries in cat_specs:
        out.append({"cat": cat_id, "items": smiles_batch_to_templates(entries, obabel_bin)})
    return out


def main() -> int:
    ap = argparse.ArgumentParser(description="Build clean-room open-source JChemDraft template & style library (.jctz)")
    ap.add_argument("--obabel", default="obabel", help="Path to open-source obabel CLI")
    ap.add_argument("--out", type=pathlib.Path,
                    default=pathlib.Path(__file__).resolve().parent.parent / "resources" / "templates" / "builtin_templates_and_styles.jctz")
    args = ap.parse_args()

    platonic, fullerenes = build_platonic_and_fullerenes()
    met_cov, met_ion = build_metallocenes()

    categories = (
        [build_amino_acids(args.obabel)]
        + build_sugars_categories(args.obabel)
        + build_smiles_categories(args.obabel)
        + build_ring_perspective_categories()
        + [build_cycloalkanes(), build_ring_conformers(), build_rotational_conformations(),
           build_stereochem_configurations(), met_cov, met_ion, fullerenes, platonic]
    )
    # Sort categories alphabetically by ID for deterministic output
    categories.sort(key=lambda c: c["cat"])

    payload = {
        "version": 1,
        "styles": JOURNAL_STYLES,
        "categories": categories,
    }
    raw = json.dumps(payload, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
    comp = zlib.compress(raw, level=9)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_bytes(comp)

    total_tpl = sum(len(c["items"]) for c in categories)
    json_sha = hashlib.sha256(raw).hexdigest()
    comp_sha = hashlib.sha256(comp).hexdigest()
    print(
        f"Wrote {args.out} ({len(comp) / 1024:.1f} KiB compressed from {len(raw) / 1024:.1f} KiB): "
        f"styles={len(JOURNAL_STYLES)}, categories={len(categories)}, templates={total_tpl}\n"
        f"  json_sha256={json_sha}\n"
        f"  jctz_sha256={comp_sha}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
