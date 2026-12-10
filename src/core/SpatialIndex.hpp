// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "ChemGraph.hpp"
#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace xdc {

enum class HitKind : uint8_t {
    None = 0,
    Atom = 1,
    Bond = 2,
    Arrow = 3,
    ArrowControlPoint = 4,
    Curve = 5,
    CurveAnchorPoint = 6,
    BoxBorder = 7,
    BoxCorner = 8,
    Bracket = 9,
    Symbol = 10,
    Caption = 11,
    Orbital = 12,
    TlcPlate = 13,
    ArrowHeadSizeHandle = 14,
    StoichiometryTable = 15,
    ImageBody = 16,
    ImageCorner = 17,
    ImageEdge = 18,
    ImageRotateHandle = 19
};

struct HitResult {
    HitKind kind = HitKind::None;
    uint32_t id = 0;
    int subIndex = -1;
    float distancePt = 1e9f;
};

struct MagneticSnapResult {
    Vec2 snappedPos{};
    uint32_t snappedAtomId = 0;
    bool snappedX = false;
    bool snappedY = false;
    float guideX = 0.0f;
    float guideY = 0.0f;
};

struct ViewportQueryResult {
    std::vector<uint32_t> atomIds;
    std::vector<uint32_t> bondIds;
    std::vector<uint32_t> arrowIds;
    std::vector<uint32_t> curveIds;
    std::vector<uint32_t> boxIds;
    std::vector<uint32_t> bracketIds;
    std::vector<uint32_t> symbolIds;
    std::vector<uint32_t> captionIds;
    std::vector<uint32_t> orbitalIds;
    std::vector<uint32_t> tlcPlateIds;
    std::vector<uint32_t> stoichiometryTableIds;
    std::vector<uint32_t> imageIds;
};

namespace TlcHitSub {
constexpr int Body         = -1;
constexpr int Baseline     = -2;
constexpr int SolventFront = -3;
constexpr int EluentHeader = -4;
constexpr int LaneBase     = 10000; // 10000 + laneIdx (never collides even with >1,000 TLC spots!)
constexpr int RfLabelBase  = 20000; // 20000 + spotIdx
} // namespace TlcHitSub

Rect2D estimateCaptionRect(const TextCaption& cap);
Rect2D estimateCaptionWorldBounds(const TextCaption& cap);
Rect2D estimateArrowBounds(const ReactionArrow& ar);
Rect2D estimateAtomLabelRect(const ChemGraph& graph, const Atom& atom, float defaultFontSizePt = 10.0f);
void computeArrowHeadBarbHandles(const ReactionArrow& ar, float defaultLwPt, Vec2 outPts[4], Vec2 outBaseV0[4], Vec2 outTips[4], bool outValid[4]);
void computeCurveHeadBarbHandles(const PenCurve& cv, Vec2 outPts[4], Vec2 outBaseV0[4], Vec2 outTips[4], bool outValid[4]);
void computeImageHandlesWorld(const CanvasImageAnnotation& im,
                              float rotHandleStemPt,
                              Vec2 outCorners[4],
                              Vec2 outEdges[4],
                              Vec2& outRotateHandle);
void computeImageCropHandlesWorld(const CanvasImageAnnotation& im,
                                  const Rect2D& cropUv,
                                  Vec2 outCorners[4],
                                  Vec2 outEdges[4]);

class SpatialIndex {
public:
    explicit SpatialIndex(float cellSizePt = 48.0f) : cellSizePt_(cellSizePt) {}

    void invalidate() { cachedRevision_ = 0; }
    void syncWithGraph(const ChemGraph& graph);

    HitResult hitTest(const ChemGraph& graph,
                      Vec2 posPt,
                      float tolerancePt,
                      uint32_t activeArrowForHandles = 0,
                      uint32_t activeBoxForHandles = 0,
                      uint32_t activeCurveForHandles = 0,
                      bool preferTextAndAnnotations = false,
                      float defaultLineWidthPt = 0.60f,
                      uint32_t activeImageForHandles = 0,
                      float imageRotateStemPt = 14.0f) const;

    // Fallback used ONLY on double-click when no border/atom/caption was directly hit:
    // selects the smallest enclosing FrameBox or BracketAnnotation containing `posPt`!
    HitResult hitTestContainerInterior(const ChemGraph& graph, Vec2 posPt) const;

    ViewportQueryResult queryRect(const ChemGraph& graph, const Rect2D& rectPt) const;

    MagneticSnapResult computeMagneticSnap(const ChemGraph& graph,
                                           Vec2 rawPosPt,
                                           float snapThresholdPt,
                                           const std::unordered_set<uint32_t>& ignoreAtoms = {}) const;

private:
    struct CellCoord {
        int32_t cx;
        int32_t cy;
        bool operator==(const CellCoord& o) const { return cx == o.cx && cy == o.cy; }
    };

    struct CellHash {
        size_t operator()(const CellCoord& c) const noexcept {
            uint64_t ux = static_cast<uint32_t>(c.cx);
            uint64_t uy = static_cast<uint32_t>(c.cy);
            return static_cast<size_t>((ux * 73856093ULL) ^ (uy * 19349663ULL));
        }
    };

    struct CellBucket {
        std::vector<uint32_t> atoms;
        std::vector<uint32_t> bonds;
        std::vector<uint32_t> arrows;
        std::vector<uint32_t> curves;
        std::vector<uint32_t> boxes;
    };

    CellCoord toCell(Vec2 p) const;
    void insertRectList(const Rect2D& r, uint32_t id, int bucketType);

    float cellSizePt_ = 48.0f;
    uint64_t cachedRevision_ = 0;
    std::unordered_map<CellCoord, CellBucket, CellHash> cells_;
    std::unordered_map<uint32_t, Rect2D> stoichBoundsCache_;
};

} // namespace xdc
