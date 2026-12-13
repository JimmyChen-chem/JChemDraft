// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "ChemGraph.hpp"
#include "PageGrid.hpp"
#include "Stoichiometry.hpp"
#include "StyleSheet.hpp"

#include <QString>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace xdc {

// Writes a strict, DTD-compliant CDXML 1.0 document interoperable with standard external CDXML editors:
// - Standard CreationProgram="JChemDraft", zero <xdc_*> tags, zero Xdc* attributes
// - Strictly monotonic globally unique XML IDs in document emission order
// - Separate <fragment> per molecule (keeping multicenter/variable attachments with their host atoms)
// - Visible grouped primitives + hidden persistent <objecttag Name="JChemDraftStoichiometryTableV1"> for tables
// - Hidden persistent <objecttag Name="JChemDraftExtensionV1"> on <CDXML> for lossless JChemDraft round-trips
std::string writeStrictCdxmlString(const ChemGraph& graph, const StyleSheet& style, const PageGrid& pages,
                                   bool omitImages = false, bool* outOk = nullptr);

struct CdxmlReadIdMaps {
    std::unordered_map<uint32_t, uint32_t> nodeToAtom;
    std::unordered_map<uint32_t, uint32_t> bondToBond;
    std::unordered_map<uint32_t, uint32_t> arrowToArrow;
    std::unordered_map<uint32_t, uint32_t> curveToCurve;
    std::unordered_map<uint32_t, uint32_t> boxToBox;
    std::unordered_map<uint32_t, uint32_t> bracketToBracket;
    std::unordered_map<uint32_t, uint32_t> captionToCaption;
    std::unordered_map<uint32_t, uint32_t> tlcToTlc;
    std::unordered_map<uint32_t, uint32_t> cmaToRingFill;
    std::unordered_map<uint32_t, uint32_t> imageToImage;
    std::unordered_map<uint32_t, uint32_t> symbolToSymbol;
};

struct DecodedStoichTableEntry {
    StoichiometryTableAnnotation table;
    Rect2D encodedGroupBox{};
    bool hasEncodedGroupBox = false;
    uint32_t rawSourceArrowXmlId = 0;
    std::vector<std::vector<uint32_t>> rawReactantAtomXmlIds;
    std::vector<std::vector<uint32_t>> rawProductAtomXmlIds;
    std::unordered_set<uint32_t> fallbackLineXmlIds;
    std::unordered_set<uint32_t> fallbackTextXmlIds;
};

// Decodes a JChemDraftStoichiometryTableV1 JSON payload stored in a persistent CDXML <objecttag>.
bool decodeStoichiometryTablePayloadV1(const QString& jsonPayload, DecodedStoichTableEntry& outEntry);

// Remaps raw XML IDs (sourceArrowId & sourceAtomIds) once all molecules and arrows are loaded.
void resolveDecodedStoichiometryTableRefs(DecodedStoichTableEntry& entry, const CdxmlReadIdMaps& maps);

// Applies JChemDraftExtensionV1 per-object lossless enrichments onto already-parsed standard CDXML objects.
// If the payload is absent or stripped by a foreign editor, all standard CDXML objects still remain intact!
bool applyCdxmlExtensionPayloadV1(const QString& jsonPayload,
                                  ChemGraph& graph,
                                  const CdxmlReadIdMaps& maps);

} // namespace xdc
