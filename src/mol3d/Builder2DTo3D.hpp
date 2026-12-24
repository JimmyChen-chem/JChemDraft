// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "Mol3DTypes.hpp"
#include "../core/ChemGraph.hpp"
#include <string>
#include <unordered_set>
#include <vector>

namespace xdc::mol3d {

struct Build3DOptions {
    bool addExplicitHydrogens = true;
    bool capSeveredSelectionBondsWithHydrogen = true;
    bool enforce2DStereo = true;
    bool allowImperfectStereoFallback = false;
    bool optimizeWithUff = true;
    int maxEmbeddingSeeds = 6;
    int uffMaxSteps = 260;
};

struct Build3DResult {
    bool success = false;
    bool allStereoVerified = true;
    Mol3DDocument document;
    int severedBondsCapped = 0;
    int stereoCentersTotal = 0;
    int stereoCentersPreserved = 0;
    int alkeneBondsTotal = 0;
    int alkeneBondsPreserved = 0;
    double finalUffEnergyKcal = 0.0;
    std::string warningMessage;
    std::string errorMessage;
};

class Builder2DTo3D {
public:
    // Converts selected 2D atoms (or all valid molecules on canvas if selectedAtomIds is empty)
    // into a physical double-precision Angstrom 3D document with explicit hydrogens, multihapto handling,
    // ordered 4-ligand tetrahedral volume & E/Z constraints, and UFF-Conj3D optimization.
    static Build3DResult convertFrom2D(const ChemGraph& graph2D,
                                       const std::unordered_set<uint32_t>& selectedAtomIds = {},
                                       const Build3DOptions& opts = {});

    // Projects optimized 3D coordinates from Mol3DDocument back onto a 2D ChemGraph (updating matching sourceAtomIds
    // or creating a new 2D structure with perspective Z depth).
    static bool projectBackTo2D(const Mol3DDocument& doc3D,
                                ChemGraph& targetGraph2D,
                                Vec2 targetCenterPt,
                                float targetBondLengthPt = 14.4f);
};

} // namespace xdc::mol3d
