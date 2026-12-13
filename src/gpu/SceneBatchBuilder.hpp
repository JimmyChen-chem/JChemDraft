// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "../core/ChemGraph.hpp"
#include "../core/PageGrid.hpp"
#include "../core/SpatialIndex.hpp"
#include "../core/StyleSheet.hpp"
#include "GpuTypes.hpp"
#include "SdfGlyphAtlas.hpp"
#include <unordered_set>
#include <vector>

namespace xdc {

struct CanvasOverlayState {
    HitResult hoverHit{};
    bool eraserHoverActive = false;
    bool hoverElementTargetActive = false;
    Rect2D hoverElementTargetRectPt{};
    bool showHoverSproutDot = false;
    Vec2 hoverSproutPosPt{};
    std::vector<Vec2> hoverCandidateDotsPt;

    std::vector<uint32_t> hoverRingAtoms;
    ColorRGBA hoverRingPreviewColor = ColorRGBA::fromHex(0xBAE6FD, 0.45f);
    bool showValenceWarnings = true;
    bool autoFormulaSubscript = true; // Global toggle for automatic chemical-formula digit subscripting!

    // Unified Selection Set across ALL canvas object types!
    GraphSelectionSet sel;

    size_t totalSelectedObjectCount() const {
        return sel.atoms.size() + sel.bonds.size() + sel.arrows.size() + sel.curves.size() +
               sel.boxes.size() + sel.brackets.size() + sel.captions.size() + sel.symbols.size() +
               sel.orbitals.size() + sel.tlcPlates.size() + sel.stoichiometryTables.size() +
               sel.images.size();
    }

    // True sole-selection helpers (guarantee no other object types are selected alongside)
    uint32_t soleSelectedArrowId() const   { return (sel.arrows.size() == 1 && totalSelectedObjectCount() == 1) ? *sel.arrows.begin() : 0; }
    uint32_t soleSelectedCurveId() const   { return (sel.curves.size() == 1 && totalSelectedObjectCount() == 1) ? *sel.curves.begin() : 0; }
    uint32_t soleSelectedBoxId() const     { return (sel.boxes.size() == 1 && totalSelectedObjectCount() == 1) ? *sel.boxes.begin() : 0; }
    uint32_t soleSelectedImageId() const   { return (sel.images.size() == 1 && totalSelectedObjectCount() == 1) ? *sel.images.begin() : 0; }
    uint32_t soleSelectedCaptionId() const { return (sel.captions.size() == 1 && totalSelectedObjectCount() == 1) ? *sel.captions.begin() : 0; }

    // Legacy single-type convenience helpers (retained for callers that only check one set)
    uint32_t singleSelectedArrowId() const { return soleSelectedArrowId(); }
    uint32_t singleSelectedCurveId() const { return soleSelectedCurveId(); }
    uint32_t singleSelectedBoxId() const   { return soleSelectedBoxId(); }
    uint32_t singleSelectedImageId() const { return soleSelectedImageId(); }
    // Objects the top rotation handle can turn (molecules, curves, arrows, captions, symbols, orbitals, images);
    // disabled when the selection includes axis-aligned-only annotations (boxes, brackets, TLC plates, tables).
    bool selectionIsRotatable() const {
        if (!sel.boxes.empty() || !sel.brackets.empty() ||
            !sel.tlcPlates.empty() || !sel.stoichiometryTables.empty()) {
            return false;
        }
        return !sel.atoms.empty() || !sel.bonds.empty() || !sel.orbitals.empty() || !sel.captions.empty() ||
               !sel.symbols.empty() || !sel.curves.empty() || !sel.arrows.empty() || !sel.images.empty();
    }

    // Interactive Image Transform & Crop Mode Overlay State (GPU + software parity)
    float imageRotateHandleStemPt = 14.0f;
    bool imageCropActive = false;
    uint32_t cropImageId = 0;
    Rect2D cropUvRect{0.0f, 0.0f, 1.0f, 1.0f};
    int hoverCropHandle = -1; // 0..3 corners, 4..7 edges, 8 interior move

    // Interactive Selection Bounding Box + Top Rotation Handle + Movable Rotation Pivot Anchor (⊕)!
    bool hasSelectionFrame = false;
    Rect2D selectionFrameRectPt{};
    Vec2 rotationHandlePt{};
    Vec2 rotationPivotPt{};
    bool customRotationPivotSet = false;

    // Live Bond Preview
    bool hasRubberBandLine = false;
    Vec2 rubberStartPt{};
    Vec2 rubberEndPt{};
    BondOrder rubberBondOrder = BondOrder::Single;
    BondStereo rubberBondStereo = BondStereo::Plain;

    // #33 Live Acyclic Zig-Zag Chain Preview + Carbon Count Badge (C1..C32)
    bool hasPreviewChain = false;
    std::vector<Vec2> previewChainPts;

    // #41 Live Mass Spec Cleavage Slash Line Preview
    bool hasPreviewSlash = false;
    Vec2 slashStartPt{};
    Vec2 slashEndPt{};

    bool hasPreviewArrow = false;
    ReactionArrow previewArrow{};

    bool hasPreviewCurve = false;
    PenCurve previewCurve{};

    bool hasPreviewBox = false;
    FrameBox previewBox{};

    bool hasPreviewBracket = false;
    BracketAnnotation previewBracket{};

    bool hasPreviewOrbital = false;
    OrbitalAnnotation previewOrbital{};

    bool hasPreviewTlc = false;
    TlcPlateAnnotation previewTlc{};

    // Live 3-Atom Bond Angle (∠ABC) Arc + Degree Badge!
    bool hasAngleOverlay = false;
    Vec2 angleVertexPt{};
    Vec2 angleArmAPt{};
    Vec2 angleArmCPt{};
    float angleDeg = 0.0f;

    // Live Custom Template Sprout / Outward-Fuse Ghost Preview!
    bool hasPreviewTemplate = false;
    ChemGraph previewTemplateGraph;

    bool hasMarqueeBox = false;
    Rect2D marqueeRectPt{};

    bool hasLassoCurve = false;
    std::vector<Vec2> lassoPointsPt;

    bool snapGuideXActive = false;
    float snapGuideX = 0.0f;
    bool snapGuideYActive = false;
    float snapGuideY = 0.0f;
};

struct BatchBuildStats {
    uint32_t emittedInstances = 0;
    uint32_t culledPrimitives = 0;
    uint32_t cpuThreadsUsed = 1;
    bool hitVramCap = false;
    size_t bgInstanceCount = 0;
    size_t overlayStartInstance = 0;
};

class SceneBatchBuilder {
public:
    static BatchBuildStats buildInstances(const ChemGraph& graph,
                                          const SpatialIndex& spatialIndex,
                                          const StyleSheet& style,
                                          const PageGrid& pages,
                                          const SdfGlyphAtlas& atlas,
                                          const Rect2D& visibleViewportPt,
                                          const CanvasOverlayState& overlay,
                                          uint64_t vramCapBytes,
                                          std::vector<SdfInstance>& outInstances,
                                          std::vector<GpuImageDrawItem>* outImages = nullptr);
};

} // namespace xdc
