// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// Native zero-dependency C++20 Bidirectional IUPAC Nomenclature Engine
// Author: Jimmy

#include "ChemGraph.hpp"
#include <cstdint>
#include <string>
#include <unordered_set>
#include <vector>

namespace xdc {

class IupacNomenclature {
public:
    // Parses an English IUPAC systematic, semi-systematic, functional-class, or retained chemical name
    // directly into a 2D-laid-out ChemGraph centered at `targetCenterPt` with bond length `targetBondLengthPt`,
    // enforcing explicit (R)/(S) tetrahedral wedges and (E)/(Z) alkene geometry.
    static bool parseNameToGraph(ChemGraph& outGraph,
                                 const std::string& chemicalName,
                                 Vec2 targetCenterPt = {0.0f, 0.0f},
                                 float targetBondLengthPt = 14.4f,
                                 std::string* outError = nullptr);

    // Locates the optional standalone zero-JVM `jchemdraft-opsin` helper executable (`OPSIN 2.9.0` MIT,
    // compiled AOT via GraalVM CE), returning an empty string when absent so callers fall back cleanly.
    static std::string locateOpsinExecutable();

    // Resolves an English IUPAC or trivial chemical name into an isomeric SMILES string (zero JVM).
    static bool resolveNameToSmiles(const std::string& chemicalName,
                                    std::string& outIsomericSmiles,
                                    std::string* outError = nullptr);

    // Generates a systematic / IUPAC-retained English chemical name from `graph` (or `subset` of atom IDs).
    // When `richItalicMarkup` is true, stereodescriptors and locant descriptors use `<i>...</i>` tags
    // (e.g. `(2<i>R</i>)-butan-2-ol`, `<i>N</i>,<i>N</i>-dimethylethanamide`, `1<i>H</i>-imidazole`).
    static std::string generateNameFromGraph(const ChemGraph& graph,
                                             const std::unordered_set<uint32_t>& subset = {},
                                             bool richItalicMarkup = true);
};

} // namespace xdc
