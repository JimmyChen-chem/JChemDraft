// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "ChemGraph.hpp"
#include "StoichiometryTypes.hpp"
#include "StyleSheet.hpp"

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace xdc {

// ============================================================================
// 1. Progressive Lab Unit Parsing & Formatting
//    - Mass ladder:   kg — g — mg  (default input unit: g)
//    - Moles ladder:  mol — mmol   (default input unit: mol)
//    - Volume ladder: L — mL — μL  (default input unit: mL; Greek μ U+03BC)
//    - Density:       g/mL         (default input unit: g/mL)
//    - Molarity:      M (mol/L)    (default input unit: M)
// ============================================================================
std::optional<double> parseMassToGrams(std::string_view input);
std::optional<double> parseMolesToMol(std::string_view input);
std::optional<double> parseVolumeToMl(std::string_view input);
std::optional<double> parseDensityToGPerMl(std::string_view input);
std::optional<double> parseMolarityToM(std::string_view input);
std::optional<double> parsePercentValue(std::string_view input, bool allowOver100 = false, bool allowZero = false);
std::optional<double> parsePositiveDouble(std::string_view input);

std::string formatMassSmart(double grams);
std::string formatMolesSmart(double moles);
std::string formatVolumeSmart(double ml);
std::string formatDensity(double gPerMl);
std::string formatMolarity(double molarityM);
std::string formatPercent(double pct);
std::string formatEquivalents(double eq);
std::string formatMW(double mw);

// ============================================================================
// 2. Chemical Formula Parser & Local Reagent Abbreviation Library
// ============================================================================
struct FormulaParseResult {
    bool valid = false;
    std::string hillFormula;
    double mw = 0.0;
    std::map<uint8_t, int> elementCounts;
};

struct ReagentCandidate {
    std::string abbrev;
    std::string fullName;
    std::string hillFormula;
    double mw = 0.0;
    std::optional<double> referenceDensityGPerMl;
    bool isSolvent = false;
};

FormulaParseResult parseChemicalFormula(std::string_view rawFormula);
std::string formatHillFormulaFromCounts(const std::map<uint8_t, int>& elemCounts, double* outMw = nullptr);
std::string formatFormulaRichMarkup(std::string_view hillFormula);

// Returns 0, 1, or >=2 candidates (ordered by synthetic-chemistry prevalence, [0] = default).
std::vector<ReagentCandidate> lookupReagentAbbreviation(std::string_view abbrev);
const std::vector<ReagentCandidate>& allBuiltinReagents();

// ============================================================================
// 3. Reaction Scheme Perception Engine (Arrow-Direction & Thickness Agnostic)
// ============================================================================
enum class DetectedSpeciesSource : uint8_t {
    DrawnStructure = 0,
    ExplicitFormula = 1,
    ReagentAbbreviation = 2,
    AmbiguousAbbreviation = 3,
    IupacName = 4,
    UnresolvedText = 5
};

enum class DetectedReactionRole : uint8_t {
    Reactant = 0,
    ConditionAbove = 1,
    ConditionBelow = 2,
    Product = 3
};

struct DetectedReactionSpecies {
    DetectedReactionRole role = DetectedReactionRole::Reactant;
    DetectedSpeciesSource source = DetectedSpeciesSource::DrawnStructure;
    std::string rawText;
    std::string label;
    std::string hillFormula;
    std::string resolvedFullName;
    double mw = 0.0;

    std::optional<double> hintedEquivalents;
    std::optional<double> hintedWeightPercent;
    std::optional<double> hintedMolarityM;
    std::optional<double> hintedYieldPercent;
    std::optional<double> hintedCompletionPercent; // From e.g. "60% conv." (populates %Completion, NEVER %Yield!)
    std::optional<double> hintedPurityPercent;     // From explicit product "wt%" (populates Purity, NEVER %Yield!)
    std::optional<double> referenceDensityGPerMl;
    std::optional<double> acceptedDensityGPerMl; // Set ONLY when user explicitly accepts density in confirmation dialog!

    bool isSolvent = false;
    bool includeInTable = true;
    std::vector<ReagentCandidate> candidates;
    int selectedCandidateIdx = 0;

    Vec2 centroid{};
    Rect2D bbox{};
    std::vector<uint32_t> atomIds;
};

struct ReactionDetectionResult {
    bool foundArrow = false;
    uint32_t primaryArrowId = 0;
    bool arrowFromPenCurve = false;
    ReactionArrowSourceKind arrowSourceKind = ReactionArrowSourceKind::None;
    Vec2 arrowTailPt{};
    Vec2 arrowHeadPt{};
    Vec2 arrowDirUnit{1.0f, 0.0f};
    Rect2D reactionBounds{};
    std::vector<DetectedReactionSpecies> reactants; // Tail-side reactants + arrow conditions (above then below)
    std::vector<DetectedReactionSpecies> products;  // Head-side products in arrow direction
    std::string diagnosticMessage;

    bool needsAbbreviationConfirmation() const;
};

ReactionDetectionResult analyzeReactionInRect(const ChemGraph& graph,
                                              const Rect2D& marqueeRectPt,
                                              float bondLengthPt = 14.4f);

ReactionDetectionResult analyzeReactionFromSelection(const ChemGraph& graph,
                                                     const GraphSelectionSet& sel,
                                                     float bondLengthPt = 14.4f);

StoichiometryTableAnnotation buildStoichiometryTableFromDetection(const ReactionDetectionResult& det,
                                                                  const StyleSheet& style);

// ============================================================================
// 4. Reactive Global Stoichiometry Calculator Engine
// ============================================================================
void recalculateStoichiometryTable(StoichiometryTableAnnotation& table);
void setStoichiometryLimitingReactant(StoichiometryTableAnnotation& table, size_t idx);
void removeStoichiometryReactant(StoichiometryTableAnnotation& table, size_t idx);
void removeStoichiometryProduct(StoichiometryTableAnnotation& table, size_t idx);

void editReactantFormula(StoichiometryTableAnnotation& table, size_t idx, std::string_view formulaOrAbbrev);
void editReactantMW(StoichiometryTableAnnotation& table, size_t idx, double mw);
void editReactantEquivalents(StoichiometryTableAnnotation& table, size_t idx, double eq);
void editReactantSampleMass(StoichiometryTableAnnotation& table, size_t idx, std::optional<double> grams);
void editReactantWeightPercent(StoichiometryTableAnnotation& table, size_t idx, std::optional<double> pct);
void editReactantMolarity(StoichiometryTableAnnotation& table, size_t idx, std::optional<double> molarityM);
void editReactantDensity(StoichiometryTableAnnotation& table, size_t idx, std::optional<double> densityGPerMl);
void editReactantVolume(StoichiometryTableAnnotation& table, size_t idx, std::optional<double> volumeMl);
void editReactantMoles(StoichiometryTableAnnotation& table, size_t idx, std::optional<double> moles);
void editReactantMass(StoichiometryTableAnnotation& table, size_t idx, std::optional<double> pureGrams);

void editProductFormula(StoichiometryTableAnnotation& table, size_t idx, std::string_view formulaOrAbbrev);
void editProductMW(StoichiometryTableAnnotation& table, size_t idx, double mw);
void editProductEquivalents(StoichiometryTableAnnotation& table, size_t idx, std::optional<double> eq);
void editProductCompletion(StoichiometryTableAnnotation& table, size_t idx, std::optional<double> pct);
void editProductMeasuredMass(StoichiometryTableAnnotation& table, size_t idx, std::optional<double> grams);
void editProductPurity(StoichiometryTableAnnotation& table, size_t idx, std::optional<double> pct);
void editProductYield(StoichiometryTableAnnotation& table, size_t idx, std::optional<double> yieldPct);

// ============================================================================
// 5. Shared Publication Table Layout (Vulkan SDF GPU + QPainter + SVG + PDF)
// ============================================================================
inline constexpr int kStoichRowCount = 11;

struct StoichiometryTableCellRender {
    Rect2D cellRect{};
    std::string markupText;
    bool autoSubscript = false;
};

struct StoichiometryTableLayout {
    Rect2D outerRect{};
    Rect2D totalBoundsWithHeaders{};
    float headerBaselineY = 0.0f;
    float reactantsHeaderX = 0.0f;
    float productsHeaderX = 0.0f;
    float fontSizePt = 8.5f;
    float headerFontSizePt = 9.5f;
    float rowHeightPt = 13.0f;
    float cellPadXPt = 4.5f;
    size_t productsSplitColIdx = 0; // Index in colX dividing Reactants | Products
    std::vector<float> colX;        // Left-to-right vertical gridline coordinates
    std::vector<float> rowBaselineY;// 11 text baselines (top to bottom)
    std::vector<StoichiometryTableCellRender> cells;
};

StoichiometryTableLayout computeStoichiometryTableLayout(const StoichiometryTableAnnotation& table,
                                                         const std::string& fallbackFontFamily = "Arial");

void autoSizeStoichiometryTableRect(StoichiometryTableAnnotation& table,
                                    Vec2 topLeftPt,
                                    const std::string& fallbackFontFamily = "Arial");

std::string exportStoichiometryTableHtml(const StoichiometryTableAnnotation& table, bool includeElnTemplate = false);
std::string exportStoichiometryTableTsv(const StoichiometryTableAnnotation& table);

} // namespace xdc
