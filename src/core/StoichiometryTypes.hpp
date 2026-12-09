// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "ChemTypes.hpp"
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace xdc {

enum class StoichiometryBasisAnchor : uint8_t {
    SampleMass = 0,  // Limiting reactant anchored by weighed gross Sample Mass (g)
    ActiveMoles = 1, // Limiting reactant anchored by pure Reactant Moles (mol)
    Volume = 2,      // Limiting reactant anchored by liquid/solution Volume (mL)
    ActiveMass = 3   // Limiting reactant anchored by pure Reactant Mass (g)
};

enum class ProductYieldSource : uint8_t {
    None = 0,
    MeasuredMass = 1, // Measured mass directly entered by user
    TargetYield = 2   // Measured mass derived from user-entered %Yield
};

enum class ReactionArrowSourceKind : uint8_t {
    None = 0,
    ReactionArrow = 1,
    PenCurve = 2,
    TextCaption = 3
};

struct StoichiometryReactant {
    std::string label;             // Compound label or reagent identifier (e.g., "4", "DIPEA", "A")
    std::string formula;           // Hill formula (e.g., "C8H6N4O2"), empty if unresolved
    std::string resolvedFullName;  // Full chemical name when mapped from local reagent library
    std::string sourceAbbrev;      // Raw reagent abbreviation when parsed from text (e.g., "DIPEA", "TEA")
    bool fromCondition = false;    // True when parsed from above/below reaction arrow
    bool fromAbbreviation = false; // True when resolved via local abbreviation library
    bool wasAmbiguous = false;     // True when abbreviation matched >= 2 reagents
    bool unresolved = false;       // True when abbreviation has no formula/MW yet

    std::vector<uint32_t> sourceAtomIds; // Optional linked structure atom IDs from reaction perception
    double mw = 0.0;               // Molecular weight (g/mol)
    bool isLimiting = false;       // Exactly one reactant is limiting when reactants is non-empty
    double equivalents = 1.0;      // Stoichiometric equivalents relative to limiting basis (> 0)
    bool showEquivalents = true;   // Limiting row typically leaves Equivalents blank unless != 1.0

    // Optional physical & purity parameters (nullopt = unspecified / 100% pure solid)
    std::optional<double> weightPercent; // %Weight assay / mass fraction in (0, 100]
    std::optional<double> molarityM;     // Solution molarity in mol/L (M)
    std::optional<double> densityGPerMl; // Liquid/solution density in g/mL
    std::optional<double> acceptedReferenceDensityGPerMl; // Provenance of library-suggested density (invalidated on formula replacement)

    // Quantities stored in canonical base units: grams (g), moles (mol), milliliters (mL)
    std::optional<double> sampleMassG;   // Gross weighed mass (g)
    std::optional<double> reactantMassG; // Pure active mass (g) = sampleMassG * (%Weight / 100)
    std::optional<double> reactantMoles; // Pure active amount (mol) = reactantMassG / mw
    std::optional<double> volumeMl;      // Liquid/solution volume (mL)

    // Tracks which unscaled quantity the user entered when no global reaction scale exists yet
    StoichiometryBasisAnchor unscaledEntryKind = StoichiometryBasisAnchor::SampleMass;
    std::optional<double> unscaledEntryValue;
};

struct StoichiometryProduct {
    std::string label;             // Product label (e.g., "7", "D")
    std::string formula;           // Hill formula (e.g., "C17H22N6O3")
    std::string resolvedFullName;
    std::string sourceAbbrev;
    bool fromAbbreviation = false;
    bool wasAmbiguous = false;
    bool unresolved = false;

    std::vector<uint32_t> sourceAtomIds; // Optional linked structure atom IDs from reaction perception
    double mw = 0.0;               // Molecular weight (g/mol)
    double equivalents = 1.0;      // Stoichiometric equivalents relative to limiting basis (default 1.0)
    bool showEquivalents = false;  // Blank by default when 1.00 (matches publication ELN style)
    std::optional<double> completionPercent; // %Completion in (0, 100], nullopt => 100%

    // Calculated theoretical quantities
    std::optional<double> expectedMoles; // mol
    std::optional<double> expectedMassG; // g

    // User-measured isolated product & purity
    std::optional<double> measuredMassG; // Gross isolated mass (g)
    std::optional<double> purityPercent; // Purity in (0, 100], nullopt => 100%

    // Calculated actual product quantities & yield
    std::optional<double> productMassG;  // Pure isolated mass (g) = measuredMassG * (Purity / 100)
    std::optional<double> productMoles;  // Pure isolated moles (mol) = productMassG / mw
    std::optional<double> yieldPercent;  // %Yield = (productMoles / expectedMoles) * 100
    ProductYieldSource yieldSource = ProductYieldSource::None;
};

// First-class GPU-accelerated interactive Reaction Stoichiometry Table canvas object!
struct StoichiometryTableAnnotation {
    uint32_t id = 0;
    Rect2D rect{}; // Outer table box in document points (excluding the Reactants/Products headers above top edge)
    std::string fontFamily = "Arial";
    float fontSizePt = 8.5f;
    float borderWidthPt = 0.65f;
    ColorRGBA borderColor = ColorRGBA::fromHex(0x111111);
    ColorRGBA textColor = ColorRGBA::fromHex(0x111111);
    bool showAbbrevTags = false; // When true, appends "(ABBR)" after formula for abbreviation-derived columns

    std::string experimentNumber;
    std::string dateText;
    uint32_t sourceArrowId = 0; // Optional linked primary reaction arrow/curve/caption ID
    ReactionArrowSourceKind sourceArrowKind = ReactionArrowSourceKind::None;

    StoichiometryBasisAnchor basisAnchor = StoichiometryBasisAnchor::SampleMass;
    std::optional<double> anchorQuantityValue; // Limiting reactant's anchored gross mass (g), active mass (g), moles (mol), or volume (mL)
    double limitingBasisMoles = 0.0; // Moles per 1.00 equivalent (<= 0 means unscaled)

    std::vector<StoichiometryReactant> reactants;
    std::vector<StoichiometryProduct> products;
};

} // namespace xdc
