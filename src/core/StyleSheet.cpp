// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "StyleSheet.hpp"

namespace xdc {

StyleSheet StyleSheet::fromPreset(JournalPreset preset) {
    StyleSheet s;
    s.preset = preset;
    switch (preset) {
        case JournalPreset::ACS_1996:
            s.name = "ACS Document 1996 (JACS / JOC / OL)";
            s.fixedBondLengthPt = 14.4f; // 0.508 cm = 0.200 in
            s.lineWidthPt = 0.60f;
            s.boldWidthPt = 2.00f;
            s.bondSpacingRatio = 0.18f;
            s.hashSpacingPt = 2.50f;
            s.atomMarginPt = 1.60f;
            s.chainAngleDeg = 120.0f;
            s.fontFamily = "Arial";
            s.fontSizePt = 10.0f;
            break;

        case JournalPreset::RSC:
            s.name = "RSC (Chem. Sci. / Chem. Commun.)";
            s.fixedBondLengthPt = 12.2f; // 0.430 cm
            s.lineWidthPt = 0.50f;
            s.boldWidthPt = 1.80f;
            s.bondSpacingRatio = 0.18f;
            s.hashSpacingPt = 2.00f;
            s.atomMarginPt = 1.40f;
            s.chainAngleDeg = 120.0f;
            s.fontFamily = "Arial";
            s.fontSizePt = 9.0f;
            break;

        case JournalPreset::Nature:
            s.name = "Nature (Nature / Nat. Chem. / Nat. Catal.)";
            s.fixedBondLengthPt = 10.5f; // 0.370 cm compact figure spec
            s.lineWidthPt = 0.50f;
            s.boldWidthPt = 1.60f;
            s.bondSpacingRatio = 0.18f;
            s.hashSpacingPt = 1.80f;
            s.atomMarginPt = 1.30f;
            s.chainAngleDeg = 120.0f;
            s.fontFamily = "Arial";
            s.fontSizePt = 7.0f;         // Nature specifies 5-7 pt sans-serif
            break;

        case JournalPreset::Science:
            s.name = "Science (AAAS)";
            s.fixedBondLengthPt = 12.0f; // 0.423 cm
            s.lineWidthPt = 0.55f;
            s.boldWidthPt = 1.75f;
            s.bondSpacingRatio = 0.18f;
            s.hashSpacingPt = 2.00f;
            s.atomMarginPt = 1.40f;
            s.chainAngleDeg = 120.0f;
            s.fontFamily = "Helvetica";
            s.fontSizePt = 8.0f;
            break;

        case JournalPreset::Wiley:
            s.name = "Wiley (Angew. Chem. Int. Ed.)";
            s.fixedBondLengthPt = 14.2f; // 0.500 cm
            s.lineWidthPt = 0.60f;
            s.boldWidthPt = 2.00f;
            s.bondSpacingRatio = 0.18f;
            s.hashSpacingPt = 2.40f;
            s.atomMarginPt = 1.60f;
            s.chainAngleDeg = 120.0f;
            s.fontFamily = "Arial";
            s.fontSizePt = 9.5f;
            break;

        case JournalPreset::Custom:
        default:
            s.name = "Custom Style";
            break;
    }
    return s;
}

const std::vector<StyleSheet>& StyleSheet::builtInPresets() {
    static const std::vector<StyleSheet> kPresets = {
        fromPreset(JournalPreset::ACS_1996),
        fromPreset(JournalPreset::RSC),
        fromPreset(JournalPreset::Nature),
        fromPreset(JournalPreset::Science),
        fromPreset(JournalPreset::Wiley)
    };
    return kPresets;
}

} // namespace xdc
