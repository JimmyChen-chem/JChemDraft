// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "ChemTypes.hpp"
#include <string>
#include <vector>

namespace xdc {

enum class JournalPreset : uint8_t {
    ACS_1996 = 0, // JACS, JOC, Org. Lett., Chem. Rev.
    RSC = 1,      // Chem. Sci., Chem. Commun., Org. Biomol. Chem.
    Nature = 2,   // Nature, Nature Chemistry, Nature Catalysis
    Science = 3,  // Science, Science Advances
    Wiley = 4,    // Angew. Chem. Int. Ed., Chem. Eur. J.
    Custom = 5
};

// All physical dimensions are stored in typographic points (1 pt = 1/72 inch = 0.352778 mm).
// This guarantees 1:1 WYSIWYG fidelity across GPU viewport, multi-page paper layout, PDF, and SVG.
struct StyleSheet {
    JournalPreset preset = JournalPreset::ACS_1996;
    std::string name = "ACS Document 1996 (JACS)";

    float fixedBondLengthPt = 14.4f;  // 0.508 cm (ACS standard)
    float lineWidthPt = 0.60f;        // 0.021 cm
    float boldWidthPt = 2.00f;        // Wedge wide end / bold bond width
    float bondSpacingRatio = 0.18f;   // 18% of bond length for double/triple bond offset
    float hashSpacingPt = 2.50f;      // Spacing between hash bars in hashed wedges
    float atomMarginPt = 1.60f;       // Clearance gap around heteroatom text
    float chainAngleDeg = 120.0f;     // Default alkane sprout angle

    std::string fontFamily = "Arial";
    float fontSizePt = 10.0f;

    ColorRGBA defaultInkColor = ColorRGBA::fromHex(0x111111);
    bool colorHeteroatoms = false;    // Publication default is monochrome; toggleable for CPK

    float doubleBondOffsetPt() const { return fixedBondLengthPt * bondSpacingRatio; }

    static StyleSheet fromPreset(JournalPreset preset);
    static const std::vector<StyleSheet>& builtInPresets();
};

} // namespace xdc
