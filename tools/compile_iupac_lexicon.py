#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# SPDX-FileCopyrightText: 2026 Jimmy Chen
# SPDX-License-Identifier: GPL-3.0-or-later
"""
Compile JChemDraft's built-in IUPAC & trivial nomenclature lexicon (`builtin_iupac_lexicon.jclz`)
from the official open-source OPSIN 2.9.0 (MIT license, Copyright 2017 Daniel Lowe) XML token
tables and curated IUPAC Blue Book (2013) retained ring / substituent definitions.

Official upstream artifact:
  URL:     https://repo1.maven.org/maven2/uk/ac/cam/ch/opsin/opsin-core/2.9.0/opsin-core-2.9.0.jar
  Release: https://github.com/dan2097/opsin/releases/tag/2.9.0
  SHA-256: 2158f88cf55bd81e3fa73fde25e8cb888ed6362f6374653973d8832b9a06becd

Consumed OPSIN XML tables (all required; missing any file raises FileNotFoundError):
  simpleGroups.xml, aminoAcids.xml, naturalProducts.xml, carbohydrates.xml,
  nonCarboxylicAcids.xml, atomHydrides.xml, arylGroups.xml, simpleCyclicGroups.xml,
  cyclicUnsaturableHydrocarbon.xml, simpleSubstituents.xml, arylSubstituents.xml,
  substituents.xml, carboxylicAcids.xml

Hand-curated tables in this script:
  - IUPAC_MAPPED_RINGS: retained fused/heterocyclic parent ring numbering per IUPAC Blue Book 2013
    (P-25.1, P-25.2, P-25.3).
  - IUPAC_SUBST_ALIASES & curated_molecules / curated_rings: common textbook organic reagents and
    protecting-group abbreviations authored directly in this repository under GPL-3.0-or-later.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import pathlib
import re
import sys
import xml.etree.ElementTree as ET
import zipfile
import zlib


def find_smiles_atom_tokens(smi: str) -> list[tuple[int, int, str]]:
    """Locate every atom token (start, end_exclusive, token_str) in a SMILES string."""
    tokens: list[tuple[int, int, str]] = []
    i = 0
    n = len(smi)
    two_char = {"Cl", "Br", "Si", "Se", "Te", "As", "Sb", "Bi", "Ge", "Sn", "Pb", "Hg", "Al", "Mg", "Na", "Li", "Ca", "Zn", "Cu", "Fe", "Pd", "Pt", "Rh", "Ir", "Ru", "Os", "Ni", "Co", "Mn", "Cr", "Ti", "Zr"}
    while i < n:
        c = smi[i]
        if c == "[":
            j = smi.find("]", i + 1)
            if j < 0:
                break
            tokens.append((i, j + 1, smi[i : j + 1]))
            i = j + 1
        elif c.isupper():
            if i + 1 < n and smi[i : i + 2] in two_char:
                tokens.append((i, i + 2, smi[i : i + 2]))
                i += 2
            else:
                tokens.append((i, i + 1, c))
                i += 1
        elif c in "bcnops":
            tokens.append((i, i + 1, c))
            i += 1
        elif c == "%" and i + 2 < n:
            i += 3
        else:
            i += 1
    return tokens


def clean_opsin_smiles_and_port(raw_val: str, out_ids: str = "") -> tuple[str, int, int]:
    """Convert OPSIN extended fragment SMILES into standard SMILES plus (attach_atom_0based, attach_bond_order)."""
    s = raw_val.strip()
    if not s:
        return "", -1, 1

    bond_order = 1
    attach_mode = "none"

    if s[0] in "-=#":
        bond_order = {"-": 1, "=": 2, "#": 3}[s[0]]
        s = s[1:]
        attach_mode = "first"
    elif s[-1] in "-=#":
        bond_order = {"-": 1, "=": 2, "#": 3}[s[-1]]
        s = s[:-1]
        attach_mode = "last"
    elif out_ids:
        attach_mode = "out_id"

    s = re.sub(r"\[([^\]|]+)\|[^\]]+\]", r"[\1]", s)
    atom_spans = find_smiles_atom_tokens(s)
    if not atom_spans:
        return "", -1, 1

    if attach_mode == "first":
        att = 0
    elif attach_mode == "last":
        att = len(atom_spans) - 1
    elif attach_mode == "out_id":
        first_part = out_ids.split(",")[0].strip()
        m = re.match(r"(\d+)", first_part)
        att = (int(m.group(1)) - 1) if m else 0
        if ":" in first_part:
            try:
                bond_order = int(first_part.split(":")[1])
            except ValueError:
                bond_order = 1
    else:
        att = -1

    return s, att, bond_order


def splice_after_smiles_atoms(smi: str, atom_1based_list: list[int], suffix: str) -> str:
    """Attach a branch string (e.g. '(=O)O') directly after the given 1-based atom indices."""
    tokens = find_smiles_atom_tokens(smi)
    if not tokens:
        return ""
    out = smi
    for idx1 in sorted(set(atom_1based_list), reverse=True):
        if 1 <= idx1 <= len(tokens):
            _, end = tokens[idx1 - 1][0], tokens[idx1 - 1][1]
            # Insert after any immediately following ring closure digits
            k = end
            while k < len(out):
                if out[k].isdigit():
                    k += 1
                elif out[k] == "%" and k + 2 < len(out):
                    k += 3
                else:
                    break
            out = out[:k] + suffix + out[k:]
    return out


# Standard IUPAC Blue Book (2013) retained ring systems with canonical locant atom-mapping
IUPAC_MAPPED_RINGS: list[list[str]] = [
    # Heterobicyclic & fused systems (higher ring count / heteroatom specificity first)
    ["[c:1]1[c:2][c:3][c:4][c:12]2[c:11]1[n:9][c:10]3[c:5][c:6][c:7][c:8][c:13]23", "carbazol", "carbazol"],
    ["[c:1]1[c:2][c:3][c:4][c:12]2[c:11]1[C:9][c:10]3[c:5][c:6][c:7][c:8][c:13]23", "9H-fluoren", "fluoren"],
    ["[c:1]1[c:2][c:3][c:4][c:11]2[c:12]1[c:10][c:13]3[c:5][c:6][c:7][c:8][c:14]([c:9]2)[c:13]3", "anthracen", "anthracen"],
    ["[c:1]1[c:2][c:3][c:4][c:11]2[c:12]1[c:9][c:10][c:13]3[c:5][c:6][c:7][c:8][c:14]23", "phenanthren", "phenanthren"],
    ["[n:1]1[c:2][c:3][c:4][c:10]2[c:9]1[c:8][c:7][c:6][c:5]2", "quinolin", "quinolin"],
    ["[c:1]1[n:2][c:3][c:4][c:10]2[c:9]1[c:8][c:7][c:6][c:5]2", "isoquinolin", "isoquinolin"],
    ["[n:1]1[c:2][c:3][n:4][c:10]2[c:9]1[c:8][c:7][c:6][c:5]2", "quinoxalin", "quinoxalin"],
    ["[n:1]1[c:2][n:3][c:4][c:10]2[c:9]1[c:8][c:7][c:6][c:5]2", "quinazolin", "quinazolin"],
    ["[n:1]1[n:2][c:3][c:4][c:10]2[c:9]1[c:8][c:7][c:6][c:5]2", "cinnolin", "cinnolin"],
    ["[c:1]1[n:2][n:3][c:4][c:10]2[c:9]1[c:8][c:7][c:6][c:5]2", "phthalazin", "phthalazin"],
    ["[c:1]1[c:2][c:3][c:4][c:10]2[c:9]1[c:8][c:7][c:6][c:5]2", "naphthalen", "naphth"],
    ["[n:1]1[c:2][n:3][c:4]2[n:9][c:8][n:7][c:5]2[c:6]1", "9H-purin", "purin"],
    ["[s:1]1[c:2][c:3][c:4]2[c:5][c:6][c:7][c:8][c:9]12", "benzo[b]thiophen", "benzo[b]thien"],
    ["[o:1]1[c:2][c:3][c:4]2[c:5][c:6][c:7][c:8][c:9]12", "1-benzofuran", "benzofur"],
    ["[n:1]1[c:2][c:3][c:4]2[c:5][c:6][c:7][c:8][c:9]12", "1H-indol", "indol"],
    ["[n:1]1[n:2][c:3][c:4]2[c:5][c:6][c:7][c:8][c:9]12", "1H-indazol", "indazol"],
    ["[n:1]1[c:2][n:3][c:4]2[c:5][c:6][c:7][c:8][c:9]12", "1H-benzimidazol", "benzimidazol"],
    ["[s:1]1[c:2][n:3][c:4]2[c:5][c:6][c:7][c:8][c:9]12", "1,3-benzothiazol", "benzothiazol"],
    ["[o:1]1[c:2][n:3][c:4]2[c:5][c:6][c:7][c:8][c:9]12", "1,3-benzoxazol", "benzoxazol"],
    ["[O:1]1[C:2][O:3][c:4]2[c:5][c:6][c:7][c:8][c:9]12", "1,3-benzodioxol", "1,3-benzodioxol"],
    ["[O:1]1[C:2][C:3][O:4][c:5]2[c:6][c:7][c:8][c:9][c:10]12", "2,3-dihydro-1,4-benzodioxin", "1,4-benzodioxin"],
    ["[C:1]1[C:2][C:3][c:4]2[c:5][c:6][c:7][c:8][c:9]12", "2,3-dihydro-1H-inden", "indan"],
    ["[C:1]1[C:2][C:3][C:4][c:5]2[c:6][c:7][c:8][c:9][c:10]12", "1,2,3,4-tetrahydronaphthalen", "tetralin"],
    # 6-membered aromatic & saturated heterocycles
    ["[n:1]1[c:2][c:3][c:4][c:5][c:6]1", "pyridin", "pyridin"],
    ["[n:1]1[c:2][n:3][c:4][c:5][c:6]1", "pyrimidin", "pyrimidin"],
    ["[n:1]1[c:2][c:3][n:4][c:5][c:6]1", "pyrazin", "pyrazin"],
    ["[n:1]1[n:2][c:3][c:4][c:5][c:6]1", "pyridazin", "pyridazin"],
    ["[n:1]1[c:2][n:3][c:4][n:5][c:6]1", "1,3,5-triazin", "1,3,5-triazin"],
    ["[c:1]1[c:2][c:3][c:4][c:5][c:6]1", "benzen", "phenyl"],
    ["[O:1]1[C:2][C:3][C:4][C:5][C:6]1", "oxan", "oxan"],
    ["[O:1]1[C:2][C:3][O:4][C:5][C:6]1", "1,4-dioxan", "1,4-dioxan"],
    ["[O:1]1[C:2][C:3][N:4][C:5][C:6]1", "morpholin", "morpholin"],
    ["[S:1]1[C:2][C:3][N:4][C:5][C:6]1", "thiomorpholin", "thiomorpholin"],
    ["[N:1]1[C:2][C:3][N:4][C:5][C:6]1", "piperazin", "piperazin"],
    ["[N:1]1[C:2][C:3][C:4][C:5][C:6]1", "piperidin", "piperidin"],
    ["[S:1]1[C:2][C:3][C:4][C:5][C:6]1", "thian", "thian"],
    # 5-membered aromatic & saturated heterocycles
    ["[o:1]1[c:2][c:3][c:4][c:5]1", "furan", "fur"],
    ["[s:1]1[c:2][c:3][c:4][c:5]1", "thiophen", "thien"],
    ["[n:1]1[c:2][c:3][c:4][c:5]1", "1H-pyrrol", "pyrrol"],
    ["[n:1]1[c:2][n:3][c:4][c:5]1", "1H-imidazol", "imidazol"],
    ["[n:1]1[n:2][c:3][c:4][c:5]1", "1H-pyrazol", "pyrazol"],
    ["[o:1]1[c:2][n:3][c:4][c:5]1", "1,3-oxazol", "1,3-oxazol"],
    ["[o:1]1[n:2][c:3][c:4][c:5]1", "1,2-oxazol", "1,2-oxazol"],
    ["[s:1]1[c:2][n:3][c:4][c:5]1", "1,3-thiazol", "1,3-thiazol"],
    ["[s:1]1[n:2][c:3][c:4][c:5]1", "1,2-thiazol", "1,2-thiazol"],
    ["[n:1]1[n:2][n:3][c:4][c:5]1", "1H-1,2,3-triazol", "1,2,3-triazol"],
    ["[n:1]1[c:2][n:3][n:4][c:5]1", "1H-1,2,4-triazol", "1,2,4-triazol"],
    ["[n:1]1[n:2][n:3][n:4][c:5]1", "1H-tetrazol", "tetrazol"],
    ["[O:1]1[C:2][C:3][C:4][C:5]1", "oxolan", "oxolan"],
    ["[S:1]1[C:2][C:3][C:4][C:5]1", "thiolan", "thiolan"],
    ["[N:1]1[C:2][C:3][C:4][C:5]1", "pyrrolidin", "pyrrolidin"],
    ["[O:1]1[C:2][O:3][C:4][C:5]1", "1,3-dioxolan", "1,3-dioxolan"],
    # 3- & 4-membered saturated heterocycles
    ["[O:1]1[C:2][C:3][C:4]1", "oxetan", "oxetan"],
    ["[N:1]1[C:2][C:3][C:4]1", "azetidin", "azetidin"],
    ["[S:1]1[C:2][C:3][C:4]1", "thietan", "thietan"],
    ["[O:1]1[C:2][C:3]1", "oxiran", "oxiran"],
    ["[N:1]1[C:2][C:3]1", "aziridin", "aziridin"],
    ["[S:1]1[C:2][C:3]1", "thiiran", "thiiran"],
]

# Standard IUPAC Blue Book substituent synonym map (retained / traditional -> systematic)
IUPAC_SUBST_ALIASES: dict[str, str] = {
    "isopropyl": "propan-2-yl",
    "isobutyl": "2-methylpropyl",
    "sec-butyl": "butan-2-yl",
    "tert-butyl": "2-methylpropan-2-yl",
    "t-butyl": "2-methylpropan-2-yl",
    "neopentyl": "2,2-dimethylpropyl",
    "isopentyl": "3-methylbutyl",
    "vinyl": "ethenyl",
    "allyl": "prop-2-en-1-yl",
    "propargyl": "prop-2-yn-1-yl",
    "benzyl": "phenylmethyl",
    "acetoxy": "acetyloxy",
    "mercapto": "sulfanyl",
    "hydroxyl": "hydroxy",
    "amyl": "pentyl",
    "isoamyl": "3-methylbutyl",
    "aceto": "acetyl",
    "formamido": "formylamino",
    "acetamido": "acetamido",
    "benzamido": "benzamido",
    "trityl": "triphenylmethyl",
    "mesyl": "methanesulfonyl",
    "tosyl": "4-methylbenzenesulfonyl",
    "triflyl": "trifluoromethanesulfonyl",
    "boc": "tert-butoxycarbonyl",
    "cbz": "benzyloxycarbonyl",
    "tms": "trimethylsilyl",
}


def build_lexicon(opsin_jar: pathlib.Path) -> dict:
    molecules: dict[str, str] = {}
    rings: dict[str, list] = {}
    substituents: dict[str, list] = {}
    acid_stems: dict[str, list] = {}
    mapped_rings: list[list[str]] = list(IUPAC_MAPPED_RINGS)
    subst_aliases: dict[str, str] = dict(IUPAC_SUBST_ALIASES)

    with zipfile.ZipFile(opsin_jar, "r") as zf:
        base = "uk/ac/cam/ch/wwmm/opsin/resources/"
        jar_names = set(zf.namelist())

        mol_files = [
            "simpleGroups.xml",
            "aminoAcids.xml",
            "naturalProducts.xml",
            "carbohydrates.xml",
            "nonCarboxylicAcids.xml",
            "atomHydrides.xml",
        ]
        ring_files = (
            "arylGroups.xml",
            "simpleCyclicGroups.xml",
            "cyclicUnsaturableHydrocarbon.xml",
        )
        subst_files = (
            "simpleSubstituents.xml",
            "arylSubstituents.xml",
            "substituents.xml",
        )
        required_xmls = list(mol_files) + list(ring_files) + list(subst_files) + ["carboxylicAcids.xml"]
        missing = [fn for fn in required_xmls if (base + fn) not in jar_names]
        if missing:
            raise FileNotFoundError(
                f"OPSIN JAR {opsin_jar} is missing required XML resource(s): {', '.join(missing)}"
            )

        # 1. Whole-molecule dictionaries from OPSIN (MIT license)
        for fn in mol_files:
            root = ET.fromstring(zf.read(base + fn))
            for tl in root.iter("tokenList"):
                tl_type = tl.attrib.get("type", "")
                for tok in tl.findall("token"):
                    val = tok.attrib.get("value", "")
                    if not val or not tok.text:
                        continue
                    smi, att, _ = clean_opsin_smiles_and_port(val, tok.attrib.get("outIDs", ""))
                    if not smi:
                        continue
                    labels = tok.attrib.get("labels", "")
                    for spell in tok.text.split("|"):
                        sp = spell.strip().lower()
                        if not sp:
                            continue
                        if att < 0 and "%" not in smi:
                            molecules.setdefault(sp, smi)
                            if tl_type == "acid" or fn == "nonCarboxylicAcids.xml":
                                molecules.setdefault(f"{sp} acid", smi)
                            if not (sp.endswith("e") and len(sp) > 4) and fn in ("simpleGroups.xml", "naturalProducts.xml", "carbohydrates.xml"):
                                molecules.setdefault(f"{sp}e", smi)
                            rings.setdefault(sp, [smi, labels])

        # 2. Ring parent stems
        for fn in ring_files:
            root = ET.fromstring(zf.read(base + fn))
            for tok in root.iter("token"):
                val = tok.attrib.get("value", "")
                if not val or not tok.text:
                    continue
                smi, _, _ = clean_opsin_smiles_and_port(val)
                if not smi:
                    continue
                labels = tok.attrib.get("labels", "")
                for spell in tok.text.split("|"):
                    sp = spell.strip().lower()
                    if not sp:
                        continue
                    rings[sp] = [smi, labels]
                    if sp.endswith(("an", "en", "in", "ol", "on", "un", "yl")):
                        molecules.setdefault(sp + "e", smi)
                    molecules.setdefault(sp, smi)

        # 3. Substituents
        for fn in subst_files:
            root = ET.fromstring(zf.read(base + fn))
            for tok in root.iter("token"):
                val = tok.attrib.get("value", "")
                if not val or not tok.text:
                    continue
                smi, att, bord = clean_opsin_smiles_and_port(val, tok.attrib.get("outIDs", ""))
                if not smi:
                    continue
                if att < 0:
                    suf_app = tok.attrib.get("suffixAppliesTo", "1").split(",")[0].strip()
                    att = (int(suf_app) - 1) if suf_app.isdigit() else 0
                labels = tok.attrib.get("labels", "")
                for spell in tok.text.split("|"):
                    sp = spell.strip().lower()
                    if not sp:
                        continue
                    substituents[sp] = [smi, labels, att, bord]
                    if fn == "arylSubstituents.xml" and not sp.endswith(("yl", "o", "oxy", "amino", "amido")):
                        substituents.setdefault(sp + "yl", [smi, labels, att, bord])

        # 4. Carboxylic Acid Stems
        root = ET.fromstring(zf.read(base + "carboxylicAcids.xml"))
        for tl in root.findall(".//tokenList"):
            sub_type = tl.attrib.get("subType", "ylForNothing")
            for tok in tl.findall("token"):
                val = tok.attrib.get("value", "")
                if not val or not tok.text:
                    continue
                smi, _, _ = clean_opsin_smiles_and_port(val)
                if not smi:
                    continue
                labels = tok.attrib.get("labels", "")
                suf_raw = tok.attrib.get("suffixAppliesTo", "1")
                idxs = [int(x) for x in suf_raw.split(",") if x.strip().isdigit()]
                if not idxs:
                    idxs = [1]

                acid_smi = splice_after_smiles_atoms(smi, idxs, "(=O)O")
                ate_smi = splice_after_smiles_atoms(smi, idxs, "(=O)[O-]")
                ester_tmpl = splice_after_smiles_atoms(smi, idxs, "(=O)O%")
                amide_smi = splice_after_smiles_atoms(smi, idxs, "(=O)N")
                ald_smi = splice_after_smiles_atoms(smi, idxs, "(=O)")
                cl_smi = splice_after_smiles_atoms(smi, idxs, "(=O)Cl")
                br_smi = splice_after_smiles_atoms(smi, idxs, "(=O)Br")

                for spell in tok.text.split("|"):
                    sp = spell.strip().lower()
                    if not sp:
                        continue
                    acid_stems[sp] = [ester_tmpl, labels, len(idxs)]
                    base_no_o = sp[:-1] if sp.endswith("o") else sp
                    if acid_smi:
                        molecules[f"{sp}ic acid"] = acid_smi
                        if not sp.endswith("o"):
                            molecules.setdefault(f"{sp}oic acid", acid_smi)
                    if ate_smi:
                        molecules[f"{sp}ate"] = ate_smi
                    if amide_smi:
                        molecules.setdefault(f"{base_no_o}amide", amide_smi)
                    if ald_smi:
                        molecules.setdefault(f"{base_no_o}aldehyde", ald_smi)
                    if cl_smi:
                        di = "di" if len(idxs) == 2 else ""
                        molecules.setdefault(f"{base_no_o}yl {di}chloride".replace("  ", " "), cl_smi)
                        molecules.setdefault(f"{base_no_o}oyl {di}chloride".replace("  ", " "), cl_smi)
                    if br_smi:
                        di = "di" if len(idxs) == 2 else ""
                        molecules.setdefault(f"{base_no_o}yl {di}bromide".replace("  ", " "), br_smi)
                        molecules.setdefault(f"{base_no_o}oyl {di}bromide".replace("  ", " "), br_smi)
                    if len(idxs) == 1 and ald_smi:
                        att0 = idxs[0] - 1
                        if sub_type == "ylForAcyl":
                            substituents.setdefault(f"{base_no_o}yl", [ald_smi, labels, att0, 1])
                        substituents.setdefault(f"{base_no_o}oyl", [ald_smi, labels, att0, 1])

    # Standard textbook / lab reagents & organic molecules
    curated_molecules = {
        "benzoic acid": "O=C(O)c1ccccc1",
        "benzoate": "[O-]C(=O)c1ccccc1",
        "benzaldehyde": "O=Cc1ccccc1",
        "benzamide": "NC(=O)c1ccccc1",
        "benzonitrile": "N#Cc1ccccc1",
        "benzoyl chloride": "O=C(Cl)c1ccccc1",
        "phthalic acid": "O=C(O)c1ccccc1C(=O)O",
        "isophthalic acid": "O=C(O)c1cccc(C(=O)O)c1",
        "terephthalic acid": "O=C(O)c1ccc(C(=O)O)cc1",
        "salicylic acid": "O=C(O)c1ccccc1O",
        "acetylsalicylic acid": "CC(=O)Oc1ccccc1C(=O)O",
        "aspirin": "CC(=O)Oc1ccccc1C(=O)O",
        "nicotinic acid": "O=C(O)c1cccnc1",
        "isonicotinic acid": "O=C(O)c1ccncc1",
        "picolinic acid": "O=C(O)c1ccccn1",
        "phenylboronic acid": "OB(O)c1ccccc1",
        "methylboronic acid": "CB(O)O",
        "ethyl acetate": "CCOC(=O)C",
        "ethyl ethanoate": "CCOC(=O)C",
        "methyl acetate": "COC(=O)C",
        "methyl benzoate": "COC(=O)c1ccccc1",
        "ethyl benzoate": "CCOC(=O)c1ccccc1",
        "acetic anhydride": "CC(=O)OC(=O)C",
        "trifluoroacetic anhydride": "FC(F)(F)C(=O)OC(=O)C(F)(F)F",
        "succinic anhydride": "O=C1CCC(=O)O1",
        "maleic anhydride": "O=C1C=CC(=O)O1",
        "phthalic anhydride": "O=C1OC(=O)c2ccccc12",
        "boc2o": "CC(C)(C)OC(=O)OC(=O)OC(C)(C)C",
        "di-tert-butyl dicarbonate": "CC(C)(C)OC(=O)OC(=O)OC(C)(C)C",
        "n,n-dimethylformamide": "CN(C)C=O",
        "dimethylformamide": "CN(C)C=O",
        "dmf": "CN(C)C=O",
        "n,n-dimethylacetamide": "CC(=O)N(C)C",
        "n,n-dimethylethanamide": "CC(=O)N(C)C",
        "dma": "CC(=O)N(C)C",
        "n-methyl-2-pyrrolidone": "CN1CCCC1=O",
        "nmp": "CN1CCCC1=O",
        "dimethyl sulfoxide": "CS(=O)C",
        "dmso": "CS(=O)C",
        "tetrahydrofuran": "C1CCOC1",
        "thf": "C1CCOC1",
        "oxolane": "C1CCOC1",
        "oxane": "C1CCOCC1",
        "tetrahydropyran": "C1CCOCC1",
        "1,4-dioxane": "C1COCCO1",
        "dioxane": "C1COCCO1",
        "dichloromethane": "ClCCl",
        "dcm": "ClCCl",
        "chloroform": "ClC(Cl)Cl",
        "carbon tetrachloride": "ClC(Cl)(Cl)Cl",
        "acetonitrile": "CC#N",
        "triethylamine": "CCN(CC)CC",
        "tea": "CCN(CC)CC",
        "n,n-diisopropylethylamine": "CCN(C(C)C)C(C)C",
        "diisopropylethylamine": "CCN(C(C)C)C(C)C",
        "dipea": "CCN(C(C)C)C(C)C",
        "hunig's base": "CCN(C(C)C)C(C)C",
        "4-dimethylaminopyridine": "CN(C)c1ccncc1",
        "dmap": "CN(C)c1ccncc1",
        "pyridine": "c1ccncc1",
        "1h-imidazole": "c1c[nH]cn1",
        "imidazole": "c1c[nH]cn1",
        "1h-pyrrole": "c1cc[nH]c1",
        "pyrrole": "c1cc[nH]c1",
        "1h-indole": "c1ccc2[nH]ccc2c1",
        "indole": "c1ccc2[nH]ccc2c1",
        "benzo[b]thiophene": "c1ccc2sccc2c1",
        "benzothiophene": "c1ccc2sccc2c1",
        "1-benzofuran": "c1ccc2occc2c1",
        "benzofuran": "c1ccc2occc2c1",
        "1,1'-biphenyl": "c1ccc(-c2ccccc2)cc1",
        "biphenyl": "c1ccc(-c2ccccc2)cc1",
        "p-toluenesulfonic acid": "Cc1ccc(S(=O)(=O)O)cc1",
        "tosylic acid": "Cc1ccc(S(=O)(=O)O)cc1",
        "methanesulfonic acid": "CS(=O)(=O)O",
        "trifluoromethanesulfonic acid": "O=S(=O)(O)C(F)(F)F",
        "triflic acid": "O=S(=O)(O)C(F)(F)F",
        "trifluoroacetic acid": "O=C(O)C(F)(F)F",
        "tfa": "O=C(O)C(F)(F)F",
        "potassium carbonate": "[K+].[K+].[O-]C(=O)[O-]",
        "sodium hydride": "[Na+].[H-]",
        "sodium borohydride": "[Na+].[BH4-]",
        "lithium aluminium hydride": "[Li+].[AlH4-]",
        "ferrocene": "[Fe].c1cccc1.c1cccc1",
    }
    molecules.update(curated_molecules)

    curated_acid_stems = {
        "benz": ["c1ccccc1C(=O)O%", "1/2/3/4/5/6/", 1],
        "benzo": ["c1ccccc1C(=O)O%", "1/2/3/4/5/6/", 1],
        "salicyl": ["Oc1ccccc1C(=O)O%", "/2/3/4/5/6/1/", 1],
        "nicotin": ["c1cc(C(=O)O%)cnc1", "4/5/3///2/1/6", 1],
        "isonicotin": ["c1cc(C(=O)O%)ccn1", "3/4/5///6/2/1", 1],
        "cinnam": ["c1ccccc1/C=C/C(=O)O%", "//////3/2/1", 1],
        "form": ["C(=O)O%", "1", 1],
        "acet": ["CC(=O)O%", "2/1", 1],
        "propion": ["CCC(=O)O%", "3/2/1", 1],
        "butyr": ["CCCC(=O)O%", "4/3/2/1", 1],
        "pival": ["CC(C)(C)C(=O)O%", "3/2///1", 1],
        "trifluoroacet": ["FC(F)(F)C(=O)O%", "/2///1", 1],
        "trichloroacet": ["ClC(Cl)(Cl)C(=O)O%", "/2///1", 1],
    }
    acid_stems.update(curated_acid_stems)

    curated_substituents = {
        "fluoro": ["F", "", 0, 1],
        "chloro": ["Cl", "", 0, 1],
        "bromo": ["Br", "", 0, 1],
        "iodo": ["I", "", 0, 1],
        "hydroxy": ["O", "", 0, 1],
        "oxidanyl": ["O", "", 0, 1],
        "amino": ["N", "", 0, 1],
        "azanyl": ["N", "", 0, 1],
        "sulfanyl": ["S", "", 0, 1],
        "mercapto": ["S", "", 0, 1],
        "oxo": ["O", "", 0, 2],
        "thioxo": ["S", "", 0, 2],
        "imino": ["N", "", 0, 2],
        "methylene": ["C", "", 0, 2],
        "methylidene": ["C", "", 0, 2],
        "cyano": ["C#N", "", 0, 1],
        "isocyano": ["[N+]#[C-]", "", 0, 1],
        "nitro": ["[N+](=O)[O-]", "", 0, 1],
        "nitroso": ["N=O", "", 0, 1],
        "azido": ["N=[N+]=[N-]", "", 0, 1],
        "formyl": ["C=O", "1/", 0, 1],
        "carboxy": ["C(=O)O", "", 0, 1],
        "carbamoyl": ["C(=O)N", "", 0, 1],
        "sulfo": ["S(=O)(=O)O", "", 0, 1],
        "sulfamoyl": ["S(=O)(=O)N", "", 0, 1],
        "borono": ["B(O)O", "", 0, 1],
        "dihydroxyboryl": ["B(O)O", "", 0, 1],
        "acetyl": ["C(=O)C", "1//2", 0, 1],
        "ethanoyl": ["C(=O)C", "1//2", 0, 1],
        "acetoxy": ["OC(=O)C", "", 0, 1],
        "acetamido": ["NC(=O)C", "", 0, 1],
        "benzoyl": ["C(=O)c1ccccc1", "//1/2/3/4/5/6", 0, 1],
        "benzoyloxy": ["OC(=O)c1ccccc1", "", 0, 1],
        "benzamido": ["NC(=O)c1ccccc1", "", 0, 1],
        "methoxy": ["OC", "", 0, 1],
        "ethoxy": ["OCC", "", 0, 1],
        "propoxy": ["OCCC", "", 0, 1],
        "isopropoxy": ["OC(C)C", "", 0, 1],
        "butoxy": ["OCCCC", "", 0, 1],
        "tert-butoxy": ["OC(C)(C)C", "", 0, 1],
        "phenoxy": ["Oc1ccccc1", "/1/2/3/4/5/6", 0, 1],
        "benzyloxy": ["OCc1ccccc1", "//1/2/3/4/5/6", 0, 1],
        "trifluoromethyl": ["C(F)(F)F", "1///", 0, 1],
        "trichloromethyl": ["C(Cl)(Cl)Cl", "1///", 0, 1],
        "difluoromethyl": ["C(F)F", "1//", 0, 1],
        "fluoromethyl": ["CF", "1/", 0, 1],
        "chloromethyl": ["CCl", "1/", 0, 1],
        "bromomethyl": ["CBr", "1/", 0, 1],
        "hydroxymethyl": ["CO", "1/", 0, 1],
        "aminomethyl": ["CN", "1/", 0, 1],
        "cyanomethyl": ["CC#N", "1//", 0, 1],
        "methoxycarbonyl": ["C(=O)OC", "", 0, 1],
        "ethoxycarbonyl": ["C(=O)OCC", "", 0, 1],
        "tert-butoxycarbonyl": ["C(=O)OC(C)(C)C", "", 0, 1],
        "boc": ["C(=O)OC(C)(C)C", "", 0, 1],
        "benzyloxycarbonyl": ["C(=O)OCc1ccccc1", "", 0, 1],
        "cbz": ["C(=O)OCc1ccccc1", "", 0, 1],
        "tosyl": ["S(=O)(=O)c1ccc(C)cc1", "", 0, 1],
        "mesyl": ["S(=O)(=O)C", "", 0, 1],
        "triflyl": ["S(=O)(=O)C(F)(F)F", "", 0, 1],
        "trimethylsilyl": ["[Si](C)(C)C", "", 0, 1],
        "tms": ["[Si](C)(C)C", "", 0, 1],
        "methyl": ["C", "1", 0, 1],
        "ethyl": ["CC", "1/2", 0, 1],
        "propyl": ["CCC", "1/2/3", 0, 1],
        "isopropyl": ["C(C)C", "1/2/", 0, 1],
        "propan-2-yl": ["C(C)C", "2/1/3", 0, 1],
        "butyl": ["CCCC", "1/2/3/4", 0, 1],
        "isobutyl": ["CC(C)C", "1/2/3/", 0, 1],
        "2-methylpropyl": ["CC(C)C", "1/2/3/", 0, 1],
        "sec-butyl": ["C(C)CC", "1//2/3", 0, 1],
        "butan-2-yl": ["C(C)CC", "2/1/3/4", 0, 1],
        "tert-butyl": ["C(C)(C)C", "1///", 0, 1],
        "t-butyl": ["C(C)(C)C", "1///", 0, 1],
        "pentyl": ["CCCCC", "1/2/3/4/5", 0, 1],
        "neopentyl": ["CC(C)(C)C", "1/2/3//", 0, 1],
        "isopentyl": ["CCC(C)C", "1/2/3/4/", 0, 1],
        "hexyl": ["CCCCCC", "1/2/3/4/5/6", 0, 1],
        "vinyl": ["C=C", "1/2", 0, 1],
        "ethenyl": ["C=C", "1/2", 0, 1],
        "allyl": ["CC=C", "1/2/3", 0, 1],
        "prop-2-en-1-yl": ["CC=C", "1/2/3", 0, 1],
        "ethynyl": ["C#C", "1/2", 0, 1],
        "propargyl": ["CC#C", "1/2/3", 0, 1],
        "prop-2-yn-1-yl": ["CC#C", "1/2/3", 0, 1],
        "phenyl": ["c1ccccc1", "1/2,ortho/3,meta/4,para/5/6", 0, 1],
        "benzyl": ["Cc1ccccc1", "alpha/1/2,ortho/3,meta/4,para/5/6", 0, 1],
        "phenethyl": ["CCc1ccccc1", "1/2/1'/2'/3'/4'/5'/6'", 0, 1],
        "trityl": ["C(c1ccccc1)(c2ccccc2)c3ccccc3", "", 0, 1],
        "o-tolyl": ["c1ccccc1C", "1/6/5/4/3/2/", 0, 1],
        "m-tolyl": ["c1cccc(C)c1", "1/6/5/4/3//2", 0, 1],
        "p-tolyl": ["c1ccc(C)cc1", "1/2/3/4//5/6", 0, 1],
        "1-naphthyl": ["c1ccc2ccccc2c1", "1/2/3/4/4a/5/6/7/8/8a", 0, 1],
        "naphthalen-1-yl": ["c1ccc2ccccc2c1", "1/2/3/4/4a/5/6/7/8/8a", 0, 1],
        "2-naphthyl": ["c1ccc2cc(ccc2c1)", "6/7/8/8a/1/2/3/4/4a/5", 5, 1],
        "naphthalen-2-yl": ["c1ccc2ccccc2c1", "1/2/3/4/4a/5/6/7/8/8a", 1, 1],
        "2-pyridyl": ["c1ccncc1", "3/4/5/1/6/2", 5, 1],
        "pyridin-2-yl": ["n1ccccc1", "1/2/3/4/5/6", 1, 1],
        "3-pyridyl": ["n1ccccc1", "1/2/3/4/5/6", 2, 1],
        "pyridin-3-yl": ["n1ccccc1", "1/2/3/4/5/6", 2, 1],
        "4-pyridyl": ["n1ccccc1", "1/2/3/4/5/6", 3, 1],
        "pyridin-4-yl": ["n1ccccc1", "1/2/3/4/5/6", 3, 1],
        "2-furyl": ["o1cccc1", "1/2/3/4/5", 1, 1],
        "furan-2-yl": ["o1cccc1", "1/2/3/4/5", 1, 1],
        "3-furyl": ["o1cccc1", "1/2/3/4/5", 2, 1],
        "furan-3-yl": ["o1cccc1", "1/2/3/4/5", 2, 1],
        "2-thienyl": ["s1cccc1", "1/2/3/4/5", 1, 1],
        "thiophen-2-yl": ["s1cccc1", "1/2/3/4/5", 1, 1],
        "3-thienyl": ["s1cccc1", "1/2/3/4/5", 2, 1],
        "thiophen-3-yl": ["s1cccc1", "1/2/3/4/5", 2, 1],
        "cyclopropyl": ["C1CC1", "1/2/3", 0, 1],
        "cyclobutyl": ["C1CCC1", "1/2/3/4", 0, 1],
        "cyclopentyl": ["C1CCCC1", "1/2/3/4/5", 0, 1],
        "cyclohexyl": ["C1CCCCC1", "1/2/3/4/5/6", 0, 1],
        "oxiran-2-yl": ["O1CC1", "1/2/3", 1, 1],
        "oxolan-2-yl": ["O1CCCC1", "1/2/3/4/5", 1, 1],
        "piperidin-1-yl": ["N1CCCCC1", "1/2/3/4/5/6", 0, 1],
        "piperidino": ["N1CCCCC1", "1/2/3/4/5/6", 0, 1],
        "morpholin-4-yl": ["O1CCNCC1", "1/2/3/4/5/6", 3, 1],
        "morpholino": ["O1CCNCC1", "1/2/3/4/5/6", 3, 1],
        "pyrrolidin-1-yl": ["N1CCCC1", "1/2/3/4/5", 0, 1],
        "piperazin-1-yl": ["N1CCNCC1", "1/2/3/4/5/6", 0, 1],
    }
    substituents.update(curated_substituents)

    curated_rings = {
        "benzen": ["c1ccccc1", "1/2,ortho/3,meta/4,para/5/6"],
        "pyridin": ["n1ccccc1", "1/2,ortho/3,meta/4,para/5/6"],
        "pyrimidin": ["n1cnccc1", "1/2/3/4/5/6"],
        "pyrazin": ["n1ccncc1", "1/2/3/4/5/6"],
        "pyridazin": ["n1ncccc1", "1/2/3/4/5/6"],
        "furan": ["o1cccc1", "1/2/3/4/5"],
        "thiophen": ["s1cccc1", "1/2/3/4/5"],
        "pyrrol": ["[nH]1cccc1", "1/2/3/4/5"],
        "imidazol": ["[nH]1cncc1", "1/2/3/4/5"],
        "pyrazol": ["[nH]1nccc1", "1/2/3/4/5"],
        "oxazol": ["o1cncc1", "1/2/3/4/5"],
        "1,3-oxazol": ["o1cncc1", "1/2/3/4/5"],
        "isoxazol": ["o1nccc1", "1/2/3/4/5"],
        "1,2-oxazol": ["o1nccc1", "1/2/3/4/5"],
        "thiazol": ["s1cncc1", "1/2/3/4/5"],
        "1,3-thiazol": ["s1cncc1", "1/2/3/4/5"],
        "isothiazol": ["s1nccc1", "1/2/3/4/5"],
        "naphthalen": ["c1ccc2ccccc2c1", "1/2/3/4/4a/5/6/7/8/8a"],
        "anthracen": ["c1ccc2cc3ccccc3cc2c1", "1/2/3/4/4a/9/9a/8/7/6/5/10a/10/8a"],
        "phenanthren": ["c1ccc2c(c1)ccc3ccccc23", "1/2/3/4/4a/4b/5/6/7/8/8a/9/10/10a"],
        "indol": ["[nH]1ccc2ccccc12", "1/2/3/3a/4/5/6/7/7a"],
        "1h-indol": ["[nH]1ccc2ccccc12", "1/2/3/3a/4/5/6/7/7a"],
        "benzofuran": ["o1ccc2ccccc12", "1/2/3/3a/4/5/6/7/7a"],
        "1-benzofuran": ["o1ccc2ccccc12", "1/2/3/3a/4/5/6/7/7a"],
        "benzo[b]thiophen": ["s1ccc2ccccc12", "1/2/3/3a/4/5/6/7/7a"],
        "benzothiophen": ["s1ccc2ccccc12", "1/2/3/3a/4/5/6/7/7a"],
        "1-benzothiophen": ["s1ccc2ccccc12", "1/2/3/3a/4/5/6/7/7a"],
        "benzo[c]thiophen": ["c1scc2ccccc12", "1/2/3/3a/4/5/6/7/7a"],
        "2-benzothiophen": ["c1scc2ccccc12", "1/2/3/3a/4/5/6/7/7a"],
        "quinolin": ["n1cccc2ccccc12", "1/2/3/4/4a/5/6/7/8/8a"],
        "isoquinolin": ["c1nccc2ccccc12", "1/2/3/4/4a/5/6/7/8/8a"],
        "quinoxalin": ["n1ccnc2ccccc12", "1/2/3/4/4a/5/6/7/8/8a"],
        "quinazolin": ["n1cncc2ccccc12", "1/2/3/4/4a/5/6/7/8/8a"],
        "indazol": ["[nH]1ncc2ccccc12", "1/2/3/3a/4/5/6/7/7a"],
        "benzimidazol": ["[nH]1cnc2ccccc12", "1/2/3/3a/4/5/6/7/7a"],
        "benzothiazol": ["s1cnc2ccccc12", "1/2/3/3a/4/5/6/7/7a"],
        "benzoxazol": ["o1cnc2ccccc12", "1/2/3/3a/4/5/6/7/7a"],
        "carbazol": ["c1ccc2c(c1)[nH]c3ccccc23", "1/2/3/4/4a/4b/9/8a/8/7/6/5/9a"],
        "fluoren": ["c1ccc2c(c1)Cc3ccccc23", "1/2/3/4/4a/4b/9/8a/8/7/6/5/9a"],
        "1,3-benzodioxol": ["O1COc2ccccc12", "1/2/3/3a/4/5/6/7/7a"],
        "oxiran": ["O1CC1", "1/2/3"],
        "oxetan": ["O1CCC1", "1/2/3/4"],
        "oxolan": ["O1CCCC1", "1/2/3/4/5"],
        "oxan": ["O1CCCCC1", "1/2/3/4/5/6"],
        "1,4-dioxan": ["O1CCOCC1", "1/2/3/4/5/6"],
        "aziridin": ["N1CC1", "1/2/3"],
        "azetidin": ["N1CCC1", "1/2/3/4"],
        "pyrrolidin": ["N1CCCC1", "1/2/3/4/5"],
        "piperidin": ["N1CCCCC1", "1/2/3/4/5/6"],
        "piperazin": ["N1CCNCC1", "1/2/3/4/5/6"],
        "morpholin": ["O1CCNCC1", "1/2/3/4/5/6"],
        "1,1'-biphenyl": ["c1ccc(-c2ccccc2)cc1", "4/3/2/1/1'/2'/3'/4'/5'/6'/5/6"],
        "biphenyl": ["c1ccc(-c2ccccc2)cc1", "4/3/2/1/1'/2'/3'/4'/5'/6'/5/6"],
    }
    rings.update(curated_rings)

    return {
        "version": 2,
        "molecules": molecules,
        "rings": rings,
        "substituents": substituents,
        "acid_stems": acid_stems,
        "mapped_rings": mapped_rings,
        "subst_aliases": subst_aliases,
    }


def main() -> int:
    ap = argparse.ArgumentParser(description="Compile JChemDraft built-in IUPAC lexicon (.jclz) from open-source OPSIN (MIT)")
    ap.add_argument("--opsin-jar", type=pathlib.Path, required=True, help="Path to open-source opsin-core-*.jar (MIT license)")
    ap.add_argument("--out", type=pathlib.Path, default=pathlib.Path(__file__).resolve().parent.parent / "resources" / "iupac" / "builtin_iupac_lexicon.jclz")
    args = ap.parse_args()

    jar_sha = hashlib.sha256(args.opsin_jar.read_bytes()).hexdigest()
    data = build_lexicon(args.opsin_jar)
    raw_json = json.dumps(data, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
    compressed = zlib.compress(raw_json, level=9)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_bytes(compressed)
    json_sha = hashlib.sha256(raw_json).hexdigest()
    out_sha = hashlib.sha256(compressed).hexdigest()
    print(
        f"Wrote {args.out} ({len(compressed) / 1024:.1f} KiB compressed from {len(raw_json) / 1024:.1f} KiB): "
        f"molecules={len(data['molecules'])}, rings={len(data['rings'])}, "
        f"substituents={len(data['substituents'])}, acid_stems={len(data['acid_stems'])}, "
        f"mapped_rings={len(data['mapped_rings'])}, subst_aliases={len(data['subst_aliases'])}\n"
        f"  input_jar_sha256={jar_sha}\n"
        f"  json_sha256={json_sha}\n"
        f"  jclz_sha256={out_sha}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
