// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "SpatialIndex.hpp"
#include "Stoichiometry.hpp"
#include <algorithm>
#include <cmath>
#include <limits>

namespace xdc {

Rect2D estimateCaptionRect(const TextCaption& cap) {
    std::string clean = stripChemMarkup(cap.text);
    int lines = 1;
    float maxEm = 0.0f, curEm = 0.0f;
    for (size_t i = 0; i < clean.size(); ++i) {
        unsigned char uch = static_cast<unsigned char>(clean[i]);
        if (uch == '\n') {
            ++lines;
            maxEm = std::max(maxEm, curEm);
            curEm = 0.0f;
        } else if (uch < 0x80) {
            curEm += 0.56f;
        } else if ((uch & 0xC0) != 0x80) {
            // UTF-8 multi-byte codepoint start (CJK / Greek / symbol -> full-width ~1.0 em)
            curEm += (uch >= 0xE0) ? 1.02f : 0.65f;
        }
    }
    maxEm = std::max(maxEm, std::max(curEm, 1.2f));
    float w = maxEm * cap.fontSizePt + 6.0f;
    float h = float(lines) * cap.fontSizePt * 1.32f;
    return {
        cap.pos.x - 2.0f,
        cap.pos.y - cap.fontSizePt * 0.90f,
        cap.pos.x + w,
        cap.pos.y - cap.fontSizePt * 0.90f + h
    };
}

Rect2D estimateCaptionWorldBounds(const TextCaption& cap) {
    Rect2D local = estimateCaptionRect(cap);
    if (std::abs(cap.angleRad) <= 1e-4f) return local;
    Vec2 piv = local.center();
    const Vec2 corners[4] = {
        {local.minX, local.minY}, {local.maxX, local.minY},
        {local.maxX, local.maxY}, {local.minX, local.maxY}
    };
    Vec2 c0 = piv + (corners[0] - piv).rotated(cap.angleRad);
    Rect2D out{c0.x, c0.y, c0.x, c0.y};
    for (int i = 1; i < 4; ++i) {
        out.include(piv + (corners[i] - piv).rotated(cap.angleRad));
    }
    return out;
}

Rect2D estimateArrowBounds(const ReactionArrow& ar) {
    Rect2D box{ar.p0.x, ar.p0.y, ar.p0.x, ar.p0.y};
    box.include(ar.p3);
    if (ar.kind == ArrowKind::CircularArc && ar.arcAngleRad > 0.05f) {
        CircularArcGeom cg = computeChordCircularArc(ar.p0, ar.p3, ar.arcAngleRad, ar.arcFlip);
        if (cg.valid) {
            constexpr int kN = 16;
            for (int i = 1; i < kN; ++i) {
                float a = cg.startAngleRad + cg.signedSweepRad * (float(i) / float(kN));
                box.include(cg.center + Vec2{std::cos(a), std::sin(a)} * cg.radius);
            }
            return box;
        }
    }
    box.include(ar.p1);
    box.include(ar.p2);
    return box;
}

static void fillSingleTipBarbs(Vec2 tip, Vec2 outwardDir, float baseHeadLen, float hScale, ArrowTipStyle ts,
                               int baseSlot, Vec2 outPts[4], Vec2 outBaseV0[4], Vec2 outTips[4], bool outValid[4]) {
    outValid[baseSlot] = false;
    outValid[baseSlot + 1] = false;
    if (ts == ArrowTipStyle::None) return;
    Vec2 dir = outwardDir.normalized();
    Vec2 nrm = dir.perp();
    float wFactor = (ts == ArrowTipStyle::HollowOpen) ? (0.36f * 1.35f)
                  : ((ts == ArrowTipStyle::Chevron || ts == ArrowTipStyle::FilledTriangle) ? (0.36f * 1.25f) : 0.36f);
    if (ts == ArrowTipStyle::FishhookLeft || ts == ArrowTipStyle::FishhookRight) {
        float sgn = (ts == ArrowTipStyle::FishhookLeft) ? 1.0f : -1.0f;
        Vec2 v0 = dir * (-baseHeadLen * 0.92f) + nrm * (baseHeadLen * 0.36f * 1.65f * sgn);
        outPts[baseSlot]    = tip + v0 * hScale;
        outBaseV0[baseSlot] = v0;
        outTips[baseSlot]   = tip;
        outValid[baseSlot]  = true;
        return;
    }
    Vec2 vL = dir * (-baseHeadLen) + nrm * (baseHeadLen * wFactor);
    Vec2 vR = dir * (-baseHeadLen) - nrm * (baseHeadLen * wFactor);
    outPts[baseSlot]        = tip + vL * hScale;
    outBaseV0[baseSlot]     = vL;
    outTips[baseSlot]       = tip;
    outValid[baseSlot]      = true;
    outPts[baseSlot + 1]    = tip + vR * hScale;
    outBaseV0[baseSlot + 1] = vR;
    outTips[baseSlot + 1]   = tip;
    outValid[baseSlot + 1]  = true;
}

void computeArrowHeadBarbHandles(const ReactionArrow& ar, float defaultLwPt, Vec2 outPts[4], Vec2 outBaseV0[4], Vec2 outTips[4], bool outValid[4]) {
    for (int i = 0; i < 4; ++i) outValid[i] = false;
    float lw = ar.customLineWidthPt.value_or(defaultLwPt);
    float baseHeadLen = std::max(5.0f, lw * 8.0f);
    float hScale = std::clamp(ar.headScale, 0.35f, 4.5f);

    if (ar.kind == ArrowKind::Retrosynthetic || ar.kind == ArrowKind::HollowBlock) {
        Vec2 tipTan = (ar.p3 - ar.p0).normalized();
        Vec2 tipNorm = tipTan.perp();
        float wf = (ar.kind == ArrowKind::HollowBlock) ? (0.36f * 1.55f) : (0.36f * 1.60f);
        Vec2 vL = tipTan * (-baseHeadLen) + tipNorm * (baseHeadLen * wf);
        Vec2 vR = tipTan * (-baseHeadLen) - tipNorm * (baseHeadLen * wf);
        outPts[2] = ar.p3 + vL * hScale; outBaseV0[2] = vL; outTips[2] = ar.p3; outValid[2] = true;
        outPts[3] = ar.p3 + vR * hScale; outBaseV0[3] = vR; outTips[3] = ar.p3; outValid[3] = true;
        return;
    }
    if (ar.kind == ArrowKind::Equilibrium) {
        Vec2 tipTan = (ar.p3 - ar.p0).normalized();
        Vec2 tipNorm = tipTan.perp();
        Vec2 off = tipNorm * (lw * 2.0f);
        Vec2 vE = tipTan * (-baseHeadLen * 0.85f) + tipNorm * (baseHeadLen * 0.36f * 1.25f);
        Vec2 vS = tipTan * (+baseHeadLen * 0.85f) - tipNorm * (baseHeadLen * 0.36f * 1.25f);
        outPts[0] = (ar.p0 - off) + vS * hScale; outBaseV0[0] = vS; outTips[0] = ar.p0 - off; outValid[0] = true;
        outPts[2] = (ar.p3 + off) + vE * hScale; outBaseV0[2] = vE; outTips[2] = ar.p3 + off; outValid[2] = true;
        return;
    }

    Vec2 dStart{}, dEnd{};
    if (ar.kind == ArrowKind::CircularArc && ar.arcAngleRad > 0.05f) {
        CircularArcGeom cg = computeChordCircularArc(ar.p0, ar.p3, ar.arcAngleRad, ar.arcFlip);
        if (cg.valid) { dStart = cg.startTangentOut; dEnd = cg.endTangentOut; }
        else { dEnd = (ar.p3 - ar.p0).normalized(); dStart = dEnd * -1.0f; }
    } else {
        dStart = evalCubicBezierTangent(ar.p0, ar.p1, ar.p2, ar.p3, 0.0f) * -1.0f;
        dEnd   = evalCubicBezierTangent(ar.p0, ar.p1, ar.p2, ar.p3, 1.0f);
    }
    fillSingleTipBarbs(ar.p0, dStart, baseHeadLen, hScale, ar.startTip, 0, outPts, outBaseV0, outTips, outValid);
    fillSingleTipBarbs(ar.p3, dEnd,   baseHeadLen, hScale, ar.endTip,   2, outPts, outBaseV0, outTips, outValid);
}

void computeCurveHeadBarbHandles(const PenCurve& cv, Vec2 outPts[4], Vec2 outBaseV0[4], Vec2 outTips[4], bool outValid[4]) {
    for (int i = 0; i < 4; ++i) outValid[i] = false;
    if (cv.closed || cv.anchors.size() < 2) return;
    auto poly = samplePenCurvePolyline(cv, 8);
    if (poly.size() < 2) return;
    float baseHeadLen = std::max(5.0f, cv.lineWidthPt * 8.0f);
    float hScale = std::clamp(cv.headScale, 0.35f, 4.5f);
    Vec2 dStart = (poly[0] - poly[1]).normalized();
    Vec2 dEnd   = (poly.back() - poly[poly.size() - 2]).normalized();
    fillSingleTipBarbs(poly.front(), dStart, baseHeadLen, hScale, cv.startTip, 0, outPts, outBaseV0, outTips, outValid);
    fillSingleTipBarbs(poly.back(),  dEnd,   baseHeadLen, hScale, cv.endTip,   2, outPts, outBaseV0, outTips, outValid);
}

static Rect2D estimateAtomLabelLineRect(const std::string& lbl, Vec2 center, float fs,
                                        const ChemGraph::AtomAnchorLayout& anchor) {
    std::string plain = stripChemMarkup(lbl);
    std::vector<float> cpEm;
    for (size_t i = 0; i < plain.size(); ++i) {
        unsigned char uch = static_cast<unsigned char>(plain[i]);
        if (uch < 0x80) {
            bool isDigit = (uch >= '0' && uch <= '9') || uch == '+' || uch == '-';
            cpEm.push_back(isDigit ? 0.42f : 0.58f);
        } else if ((uch & 0xC0) != 0x80) {
            cpEm.push_back((uch >= 0xE0) ? 1.02f : 0.65f);
        }
    }
    float totalW = 0.0f;
    for (float w : cpEm) totalW += w * fs;
    float startX = center.x - totalW * 0.5f;
    if (anchor.anchorPlainStart >= 0 && anchor.anchorPlainStart < int(cpEm.size())) {
        float x0 = 0.0f;
        for (int k = 0; k < anchor.anchorPlainStart; ++k) x0 += cpEm[size_t(k)] * fs;
        float spanW = 0.0f;
        int endIdx = std::min<int>(int(cpEm.size()), anchor.anchorPlainStart + std::max(1, anchor.anchorPlainLen));
        for (int k = anchor.anchorPlainStart; k < endIdx; ++k) spanW += cpEm[size_t(k)] * fs;
        startX = center.x - (x0 + spanW * 0.5f);
    }
    float halfH = fs * 0.52f;
    return {startX - 1.5f, center.y - halfH, startX + totalW + 1.5f, center.y + halfH};
}

Rect2D estimateAtomLabelRect(const ChemGraph& graph, const Atom& atom, float defaultFontSizePt) {
    float fs = (atom.customFontSizePt > 1.0f) ? atom.customFontSizePt : defaultFontSizePt;
    std::string lbl;
    ChemGraph::AtomAnchorLayout anchor;
    if (!graph.formatAtomLabel(atom.id, lbl, nullptr, &anchor) || lbl.empty()) {
        float r = fs * 0.42f;
        return {atom.pos.x - r, atom.pos.y - r, atom.pos.x + r, atom.pos.y + r};
    }
    Rect2D box = estimateAtomLabelLineRect(lbl, atom.pos, fs, anchor);
    if (anchor.stackedHydrogenSide != 0) {
        Rect2D hBox = estimateAtomLabelLineRect(anchor.stackedHydrogenMarkup,
                                                anchor.stackedHydrogenCenter(atom.pos, fs), fs, {});
        box.include({hBox.minX, hBox.minY});
        box.include({hBox.maxX, hBox.maxY});
    }
    return box;
}

SpatialIndex::CellCoord SpatialIndex::toCell(Vec2 p) const {
    return {
        static_cast<int32_t>(std::floor(p.x / cellSizePt_)),
        static_cast<int32_t>(std::floor(p.y / cellSizePt_))
    };
}

void SpatialIndex::insertRectList(const Rect2D& r, uint32_t id, int bucketType) {
    CellCoord c0 = toCell({r.minX, r.minY});
    CellCoord c1 = toCell({r.maxX, r.maxY});
    for (int32_t cy = c0.cy; cy <= c1.cy; ++cy) {
        for (int32_t cx = c0.cx; cx <= c1.cx; ++cx) {
            auto& b = cells_[{cx, cy}];
            if (bucketType == 0) b.atoms.push_back(id);
            else if (bucketType == 1) b.bonds.push_back(id);
            else if (bucketType == 2) b.arrows.push_back(id);
            else if (bucketType == 3) b.curves.push_back(id);
            else if (bucketType == 4) b.boxes.push_back(id);
        }
    }
}

void SpatialIndex::syncWithGraph(const ChemGraph& graph) {
    if (cachedRevision_ == graph.revision()) return;
    cachedRevision_ = graph.revision();
    cells_.clear();
    cells_.reserve(graph.atoms().size() / 4 + 16);
    stoichBoundsCache_.clear();
    for (const auto& st : graph.stoichiometryTables()) {
        stoichBoundsCache_[st.id] = computeStoichiometryTableLayout(st, "Arial").totalBoundsWithHeaders;
    }

    for (const auto& a : graph.atoms()) {
        if (!a.customLabel.empty() || a.atomicNumber != 6 || a.isotope > 0 || a.charge != 0) {
            insertRectList(estimateAtomLabelRect(graph, a), a.id, 0);
        } else {
            cells_[toCell(a.pos)].atoms.push_back(a.id);
        }
    }

    for (const auto& b : graph.bonds()) {
        const Atom* a0 = graph.findAtom(b.atomA);
        const Atom* a1 = graph.findAtom(b.atomB);
        if (!a0 || !a1) continue;
        Rect2D box{
            std::min(a0->pos.x, a1->pos.x), std::min(a0->pos.y, a1->pos.y),
            std::max(a0->pos.x, a1->pos.x), std::max(a0->pos.y, a1->pos.y)
        };
        insertRectList(box.expanded(4.0f), b.id, 1);
    }

    for (const auto& ar : graph.arrows()) {
        Rect2D box = estimateArrowBounds(ar);
        insertRectList(box.expanded(12.0f), ar.id, 2);
    }

    for (const auto& cv : graph.curves()) {
        if (cv.anchors.empty()) continue;
        Rect2D box{cv.anchors[0].x, cv.anchors[0].y, cv.anchors[0].x, cv.anchors[0].y};
        for (const auto& pt : cv.anchors) box.include(pt);
        insertRectList(box.expanded(10.0f), cv.id, 3);
    }

    for (const auto& bx : graph.boxes()) {
        insertRectList(bx.rect.expanded(6.0f), bx.id, 4);
    }
}

void computeImageHandlesWorld(const CanvasImageAnnotation& im,
                              float rotHandleStemPt,
                              Vec2 outCorners[4],
                              Vec2 outEdges[4],
                              Vec2& outRotateHandle) {
    const Rect2D& r = im.rect;
    const Vec2 ctr = r.center();
    const bool rotated = (std::abs(im.rotationDeg) >= 1e-3f);
    const float rad = im.rotationDeg * (kPi / 180.0f);
    const float cs = rotated ? std::cos(rad) : 1.0f;
    const float sn = rotated ? std::sin(rad) : 0.0f;
    auto toWorld = [&](Vec2 localPt) -> Vec2 {
        if (!rotated) return localPt;
        Vec2 d = localPt - ctr;
        return {ctr.x + d.x * cs - d.y * sn, ctr.y + d.x * sn + d.y * cs};
    };
    outCorners[0] = toWorld({r.minX, r.minY}); // TL
    outCorners[1] = toWorld({r.maxX, r.minY}); // TR
    outCorners[2] = toWorld({r.maxX, r.maxY}); // BR
    outCorners[3] = toWorld({r.minX, r.maxY}); // BL

    outEdges[0] = toWorld({ctr.x, r.minY}); // Top
    outEdges[1] = toWorld({r.maxX, ctr.y}); // Right
    outEdges[2] = toWorld({ctr.x, r.maxY}); // Bottom
    outEdges[3] = toWorld({r.minX, ctr.y}); // Left

    outRotateHandle = toWorld({ctr.x, r.minY - std::max(4.0f, rotHandleStemPt)});
}

void computeImageCropHandlesWorld(const CanvasImageAnnotation& im,
                                  const Rect2D& cropUv,
                                  Vec2 outCorners[4],
                                  Vec2 outEdges[4]) {
    const Rect2D& r = im.rect;
    const Vec2 ctr = r.center();
    const bool rotated = (std::abs(im.rotationDeg) >= 1e-3f);
    const float rad = im.rotationDeg * (kPi / 180.0f);
    const float cs = rotated ? std::cos(rad) : 1.0f;
    const float sn = rotated ? std::sin(rad) : 0.0f;
    auto toWorld = [&](Vec2 localPt) -> Vec2 {
        if (!rotated) return localPt;
        Vec2 d = localPt - ctr;
        return {ctr.x + d.x * cs - d.y * sn, ctr.y + d.x * sn + d.y * cs};
    };
    const float u0 = std::clamp(cropUv.minX, 0.0f, 1.0f);
    const float v0 = std::clamp(cropUv.minY, 0.0f, 1.0f);
    const float u1 = std::clamp(cropUv.maxX, u0, 1.0f);
    const float v1 = std::clamp(cropUv.maxY, v0, 1.0f);
    const float lx0 = r.minX + r.width() * u0;
    const float ly0 = r.minY + r.height() * v0;
    const float lx1 = r.minX + r.width() * u1;
    const float ly1 = r.minY + r.height() * v1;
    const float lxm = (lx0 + lx1) * 0.5f;
    const float lym = (ly0 + ly1) * 0.5f;

    outCorners[0] = toWorld({lx0, ly0});
    outCorners[1] = toWorld({lx1, ly0});
    outCorners[2] = toWorld({lx1, ly1});
    outCorners[3] = toWorld({lx0, ly1});

    outEdges[0] = toWorld({lxm, ly0});
    outEdges[1] = toWorld({lx1, lym});
    outEdges[2] = toWorld({lxm, ly1});
    outEdges[3] = toWorld({lx0, lym});
}

HitResult SpatialIndex::hitTest(const ChemGraph& graph,
                                Vec2 posPt,
                                float tolerancePt,
                                uint32_t activeArrowForHandles,
                                uint32_t activeBoxForHandles,
                                uint32_t activeCurveForHandles,
                                bool preferTextAndAnnotations,
                                float defaultLineWidthPt,
                                uint32_t activeImageForHandles,
                                float imageRotateStemPt) const {
    HitResult best;

    // 1. Control handles & Barb-Wing Arrowhead Size Handles on currently selected Curve / Arrow / Box
    if (activeCurveForHandles != 0) {
        if (const PenCurve* cv = graph.findCurve(activeCurveForHandles)) {
            Vec2 bPts[4], bV0[4], bTips[4]; bool bVal[4];
            computeCurveHeadBarbHandles(*cv, bPts, bV0, bTips, bVal);
            for (int k = 0; k < 4; ++k) {
                if (!bVal[k]) continue;
                float d = distance(posPt, bPts[k]);
                if (d <= tolerancePt * 1.15f && d < best.distancePt) {
                    best = {HitKind::ArrowHeadSizeHandle, cv->id, 10 + k, d};
                }
            }
            if (best.kind == HitKind::ArrowHeadSizeHandle) return best;

            for (size_t i = 0; i < cv->anchors.size(); ++i) {
                float d = distance(posPt, cv->anchors[i]);
                if (d <= tolerancePt * 1.2f && d < best.distancePt) {
                    best = {HitKind::CurveAnchorPoint, cv->id, int(i), d};
                }
            }
            if (best.kind == HitKind::CurveAnchorPoint) return best;
        }
    }

    if (activeArrowForHandles != 0) {
        if (const ReactionArrow* ar = graph.findArrow(activeArrowForHandles)) {
            Vec2 bPts[4], bV0[4], bTips[4]; bool bVal[4];
            computeArrowHeadBarbHandles(*ar, defaultLineWidthPt, bPts, bV0, bTips, bVal);
            for (int k = 0; k < 4; ++k) {
                if (!bVal[k]) continue;
                float d = distance(posPt, bPts[k]);
                if (d <= tolerancePt * 1.15f && d < best.distancePt) {
                    best = {HitKind::ArrowHeadSizeHandle, ar->id, k, d};
                }
            }
            if (best.kind == HitKind::ArrowHeadSizeHandle) return best;

            const Vec2 pts[4] = {ar->p0, ar->p1, ar->p2, ar->p3};
            for (int i = 0; i < 4; ++i) {
                if (ar->kind == ArrowKind::CircularArc && (i == 1 || i == 2)) continue;
                float d = distance(posPt, pts[i]);
                if (d <= tolerancePt * 1.2f && d < best.distancePt) {
                    best = {HitKind::ArrowControlPoint, ar->id, i, d};
                }
            }
            if (best.kind == HitKind::ArrowControlPoint) return best;
        }
    }

    if (activeBoxForHandles != 0) {
        if (const FrameBox* bx = graph.findBox(activeBoxForHandles)) {
            const Vec2 corners[4] = {
                {bx->rect.minX, bx->rect.minY},
                {bx->rect.maxX, bx->rect.minY},
                {bx->rect.maxX, bx->rect.maxY},
                {bx->rect.minX, bx->rect.maxY}
            };
            for (int i = 0; i < 4; ++i) {
                float d = distance(posPt, corners[i]);
                if (d <= tolerancePt * 1.2f && d < best.distancePt) {
                    best = {HitKind::BoxCorner, bx->id, i, d};
                }
            }
            if (best.kind == HitKind::BoxCorner) return best;
        }
    }

    if (activeImageForHandles != 0) {
        if (const CanvasImageAnnotation* im = graph.findImage(activeImageForHandles);
            im && im->isVisuallyDrawable()) {
            Vec2 corners[4], edges[4], rotHandle{};
            computeImageHandlesWorld(*im, imageRotateStemPt, corners, edges, rotHandle);
            // Compare distances across all 9 handles (rotate, corners, edges) so high-zoom clicks always pick
            // the closest handle rather than letting a farther corner shadow a directly-clicked edge midpoint!
            HitResult bestImgHandle{};
            const float dRot = distance(posPt, rotHandle);
            if (dRot <= tolerancePt * 1.35f) {
                bestImgHandle = {HitKind::ImageRotateHandle, im->id, 0, dRot};
            }
            for (int i = 0; i < 4; ++i) {
                const float d = distance(posPt, corners[i]);
                if (d <= tolerancePt * 1.25f && d + 0.05f < bestImgHandle.distancePt) {
                    bestImgHandle = {HitKind::ImageCorner, im->id, i, d};
                }
            }
            for (int i = 0; i < 4; ++i) {
                const float d = distance(posPt, edges[i]);
                if (d <= tolerancePt * 1.15f && d + 0.05f < bestImgHandle.distancePt) {
                    bestImgHandle = {HitKind::ImageEdge, im->id, i, d};
                }
            }
            if (bestImgHandle.kind != HitKind::None) return bestImgHandle;
        }
    }

    // 1b. Foreground Embedded Raster Images (zOrder > 0, painted on top of chemistry: hit-test in reverse paint order)
    if (!graph.images().empty()) {
        int bestFgIdx = -1;
        int16_t bestFgZ = 0;
        const auto& imgs = graph.images();
        for (int i = int(imgs.size()) - 1; i >= 0; --i) {
            const auto& im = imgs[size_t(i)];
            if (im.zOrder <= 0 || !im.isVisuallyDrawable()) continue;
            if (!im.containsWorldPoint(posPt, 1.5f)) continue;
            if (bestFgIdx < 0 || im.zOrder > bestFgZ) {
                bestFgIdx = i;
                bestFgZ = im.zOrder;
            }
        }
        if (bestFgIdx >= 0) {
            const auto& im = imgs[size_t(bestFgIdx)];
            return {HitKind::ImageBody, im.id, -1, distance(posPt, im.rect.center())};
        }
    }

    CellCoord cMin = toCell({posPt.x - tolerancePt, posPt.y - tolerancePt});
    CellCoord cMax = toCell({posPt.x + tolerancePt, posPt.y + tolerancePt});

    // 2. Arbitrate cleanly between Atom vertex caps / directional condensed labels and Bond middle shafts [0.26, 0.74]
    HitResult bestAtom;
    std::unordered_set<uint32_t> testedAtoms;
    for (int32_t cy = cMin.cy; cy <= cMax.cy; ++cy) {
        for (int32_t cx = cMin.cx; cx <= cMax.cx; ++cx) {
            auto it = cells_.find({cx, cy});
            if (it == cells_.end()) continue;
            for (uint32_t aid : it->second.atoms) {
                if (!testedAtoms.insert(aid).second) continue;
                if (const Atom* a = graph.findAtom(aid)) {
                    float d = distance(posPt, a->pos);
                    if (preferTextAndAnnotations && (!a->customLabel.empty() || a->atomicNumber != 6 || a->isotope > 0 || a->charge != 0)) {
                        Rect2D lbox = estimateAtomLabelRect(graph, *a);
                        if (lbox.expanded(1.5f).contains(posPt)) {
                            d = std::min(d, 2.2f);
                        }
                    }
                    if (d <= tolerancePt && d < bestAtom.distancePt) {
                        bestAtom = {HitKind::Atom, aid, -1, d};
                    }
                }
            }
        }
    }

    HitResult bestBond;
    float bestBondParamT = 0.0f;
    std::unordered_set<uint32_t> testedBonds;
    for (int32_t cy = cMin.cy; cy <= cMax.cy; ++cy) {
        for (int32_t cx = cMin.cx; cx <= cMax.cx; ++cx) {
            auto it = cells_.find({cx, cy});
            if (it == cells_.end()) continue;
            for (uint32_t bid : it->second.bonds) {
                if (!testedBonds.insert(bid).second) continue;
                const Bond* b = graph.findBond(bid);
                if (!b) continue;
                const Atom* a0 = graph.findAtom(b->atomA);
                const Atom* a1 = graph.findAtom(b->atomB);
                if (!a0 || !a1) continue;
                float segT = 0.0f;
                float d = distPointToSegment(posPt, a0->pos, a1->pos, &segT);
                if (d <= tolerancePt * 0.75f && d < bestBond.distancePt) {
                    bestBond = {HitKind::Bond, bid, -1, d};
                    bestBondParamT = segT;
                }
            }
        }
    }

    if (preferTextAndAnnotations) {
        // In Text (`T`), Selection, Pan, and Eraser tools, clicking directly inside a visible caption
        // (including rotated text boxes, `(R)/(S)` stereochemical labels & reaction conditions!) wins unless clicking right on an atom core!
        if (bestAtom.kind != HitKind::Atom || bestAtom.distancePt > 3.2f) {
            for (auto it = graph.captions().rbegin(); it != graph.captions().rend(); ++it) {
                Rect2D localBox = estimateCaptionRect(*it);
                Vec2 piv = localBox.center();
                Vec2 testPt = (std::abs(it->angleRad) > 1e-4f)
                    ? (piv + (posPt - piv).rotated(-it->angleRad))
                    : posPt;
                if (localBox.expanded(1.8f).contains(testPt)) {
                    return {HitKind::Caption, it->id, -1, distance(posPt, piv)};
                }
            }
            for (auto it = graph.symbols().rbegin(); it != graph.symbols().rend(); ++it) {
                float d = distance(posPt, it->pos);
                float symTol = std::max(tolerancePt * 0.85f, it->sizePt * 0.62f);
                if (d <= symTol && (bestAtom.kind != HitKind::Atom || d < bestAtom.distancePt)) {
                    return {HitKind::Symbol, it->id, -1, d};
                }
            }
        }
    }

    if (bestBond.kind == HitKind::Bond && bestBondParamT >= 0.26f && bestBondParamT <= 0.74f) {
        if (bestAtom.kind == HitKind::None || bestBond.distancePt <= bestAtom.distancePt * 0.75f) {
            return bestBond;
        }
    }
    if (bestAtom.kind == HitKind::Atom) return bestAtom;
    if (bestBond.kind == HitKind::Bond) return bestBond;

    // 3. Pen Curves
    std::unordered_set<uint32_t> testedCurves;
    for (int32_t cy = cMin.cy; cy <= cMax.cy; ++cy) {
        for (int32_t cx = cMin.cx; cx <= cMax.cx; ++cx) {
            auto it = cells_.find({cx, cy});
            if (it == cells_.end()) continue;
            for (uint32_t cvid : it->second.curves) {
                if (!testedCurves.insert(cvid).second) continue;
                const PenCurve* cv = graph.findCurve(cvid);
                if (!cv) continue;
                PenCurve hitCv = *cv;
                if (cv->fill != FillStyle::None && cv->anchors.size() >= 3) hitCv.closed = true;
                auto poly = samplePenCurvePolyline(hitCv, 8);
                for (size_t i = 1; i < poly.size(); ++i) {
                    float d = distPointToSegment(posPt, poly[i - 1], poly[i]);
                    if (d <= tolerancePt && d < best.distancePt) {
                        best = {HitKind::Curve, cvid, -1, d};
                    }
                }
                // Filled / shaded shapes are also picked by clicking inside their area
                if (hitCv.closed && cv->fill != FillStyle::None && best.kind != HitKind::Curve && pointInPolygon(poly, posPt)) {
                    best = {HitKind::Curve, cvid, -1, tolerancePt};
                }
            }
        }
    }
    if (best.kind == HitKind::Curve) return best;

    // 4. Arrows
    std::unordered_set<uint32_t> testedArrows;
    for (int32_t cy = cMin.cy; cy <= cMax.cy; ++cy) {
        for (int32_t cx = cMin.cx; cx <= cMax.cx; ++cx) {
            auto it = cells_.find({cx, cy});
            if (it == cells_.end()) continue;
            for (uint32_t arid : it->second.arrows) {
                if (!testedArrows.insert(arid).second) continue;
                const ReactionArrow* ar = graph.findArrow(arid);
                if (!ar) continue;
                if (ar->kind == ArrowKind::CircularArc && ar->arcAngleRad > 0.05f) {
                    CircularArcGeom cg = computeChordCircularArc(ar->p0, ar->p3, ar->arcAngleRad, ar->arcFlip);
                    if (cg.valid) {
                        constexpr int kSamples = 24;
                        Vec2 prev = ar->p0;
                        for (int s = 1; s <= kSamples; ++s) {
                            float ang = cg.startAngleRad + cg.signedSweepRad * (float(s) / float(kSamples));
                            Vec2 cur = cg.center + Vec2{std::cos(ang), std::sin(ang)} * cg.radius;
                            float d = distPointToSegment(posPt, prev, cur);
                            if (d <= tolerancePt && d < best.distancePt) {
                                best = {HitKind::Arrow, arid, -1, d};
                            }
                            prev = cur;
                        }
                        continue;
                    }
                }
                constexpr int kSamples = 16;
                Vec2 prev = ar->p0;
                for (int s = 1; s <= kSamples; ++s) {
                    Vec2 cur = evalCubicBezier(ar->p0, ar->p1, ar->p2, ar->p3, float(s) / float(kSamples));
                    float d = distPointToSegment(posPt, prev, cur);
                    if (d <= tolerancePt && d < best.distancePt) {
                        best = {HitKind::Arrow, arid, -1, d};
                    }
                    prev = cur;
                }
                // Also test arrowhead barb flanks so clicking wide arrowheads hits cleanly!
                Vec2 bPts[4], bV0[4], bTips[4]; bool bVal[4];
                computeArrowHeadBarbHandles(*ar, defaultLineWidthPt, bPts, bV0, bTips, bVal);
                for (int k = 0; k < 4; ++k) {
                    if (!bVal[k]) continue;
                    float d = distPointToSegment(posPt, bTips[k], bPts[k]);
                    if (d <= tolerancePt && d < best.distancePt) {
                        best = {HitKind::Arrow, arid, -1, d};
                    }
                }
            }
        }
    }
    if (best.kind == HitKind::Arrow) return best;

    // 5. Symbols, Captions, Brackets, Orbitals & Interactive TLC Plates
    for (const auto& sym : graph.symbols()) {
        float d = distance(posPt, sym.pos);
        float symTol = std::max(tolerancePt * 0.9f, sym.sizePt * 0.65f);
        if (d <= symTol && d < best.distancePt) {
            best = {HitKind::Symbol, sym.id, -1, d};
        }
    }
    if (best.kind == HitKind::Symbol) return best;

    for (auto it = graph.captions().rbegin(); it != graph.captions().rend(); ++it) {
        Rect2D localBox = estimateCaptionRect(*it);
        Vec2 piv = localBox.center();
        Vec2 testPt = (std::abs(it->angleRad) > 1e-4f)
            ? (piv + (posPt - piv).rotated(-it->angleRad))
            : posPt;
        if (localBox.expanded(2.8f).contains(testPt)) return {HitKind::Caption, it->id, -1, 1.0f};
    }

    for (const auto& br : graph.brackets()) {
        BracketContours contours = buildBracketContours(br, 8);
        float d = 1e9f;
        for (size_t i = 1; i < contours.leftPoly.size(); ++i) {
            d = std::min(d, distPointToSegment(posPt, contours.leftPoly[i - 1], contours.leftPoly[i]));
        }
        for (size_t i = 1; i < contours.rightPoly.size(); ++i) {
            d = std::min(d, distPointToSegment(posPt, contours.rightPoly[i - 1], contours.rightPoly[i]));
        }
        if (d <= tolerancePt && d < best.distancePt) {
            best = {HitKind::Bracket, br.id, -1, d};
        }
    }
    if (best.kind == HitKind::Bracket) return best;

    for (const auto& ob : graph.orbitals()) {
        float d = distance(posPt, ob.center);
        if (d <= ob.lengthPt * 0.95f && d < best.distancePt) {
            best = {HitKind::Orbital, ob.id, -1, d};
        }
    }
    if (best.kind == HitKind::Orbital) return best;

    for (auto it = graph.tlcPlates().rbegin(); it != graph.tlcPlates().rend(); ++it) {
        const auto& tp = *it;
        Rect2D ext = tp.rect;
        ext.minY -= 14.0f; // Include top eluent header!
        ext.maxY += 14.0f; // Include bottom lane labels!
        ext.maxX += 24.0f; // Include rightmost spot Rf labels!
        if (ext.expanded(3.5f).contains(posPt)) {
            int lanes = std::max(1, tp.numLanes);
            float w = tp.rect.width();
            float h = tp.rect.height();
            float yBase = tp.rect.minY + h * tp.baselineRatio;
            float yFront = tp.rect.minY + h * tp.solventFrontRatio;

            // Sub-hit 1: Individual TLC Spot in REVERSE draw order (`subIndex = spots.size()-1 .. 0`) so top spot wins!
            for (int si = int(tp.spots.size()) - 1; si >= 0; --si) {
                const auto& sp = tp.spots[size_t(si)];
                int li = std::clamp(sp.laneIndex, 0, lanes - 1);
                float sx = tp.rect.minX + w * (float(li) + 0.5f) / float(lanes);
                float sy = yBase - std::clamp(sp.rf, 0.0f, 1.0f) * (yBase - yFront);
                float dSpot = distance(posPt, {sx, sy});
                if (sp.tailing > 0.05f) {
                    float tailLen = sp.radiusPt * (1.5f + sp.tailing * 2.2f);
                    dSpot = std::min(dSpot, distPointToSegment(posPt, {sx, sy}, {sx, sy + tailLen}));
                }
                if (dSpot <= std::max(sp.radiusPt + 3.2f, 5.2f)) {
                    return {HitKind::TlcPlate, tp.id, si, dSpot};
                }
            }
            // Sub-hit 2: Spot Rf Label in REVERSE draw order (`subIndex = TlcHitSub::RfLabelBase + si`)!
            if (tp.showRfLabels) {
                for (int si = int(tp.spots.size()) - 1; si >= 0; --si) {
                    const auto& sp = tp.spots[size_t(si)];
                    if (!sp.showRf) continue;
                    int li = std::clamp(sp.laneIndex, 0, lanes - 1);
                    float sx = tp.rect.minX + w * (float(li) + 0.5f) / float(lanes);
                    float sy = yBase - std::clamp(sp.rf, 0.0f, 1.0f) * (yBase - yFront);
                    Rect2D rfBox{sx + sp.radiusPt + 1.2f, sy - 4.8f, sx + sp.radiusPt + 28.0f, sy + 3.8f};
                    if (rfBox.contains(posPt)) {
                        return {HitKind::TlcPlate, tp.id, TlcHitSub::RfLabelBase + si, 1.0f};
                    }
                }
            }
            // Sub-hit 3: Top Eluent Header (`subIndex = TlcHitSub::EluentHeader`)
            if (posPt.y >= tp.rect.minY - 14.0f && posPt.y <= tp.rect.minY + 1.5f &&
                posPt.x >= tp.rect.minX - 4.0f && posPt.x <= tp.rect.maxX + 4.0f) {
                return {HitKind::TlcPlate, tp.id, TlcHitSub::EluentHeader, 1.1f};
            }
            // Sub-hit 4: Lane Caption below bottom edge (`subIndex = TlcHitSub::LaneBase + laneIdx`)
            if (posPt.y >= tp.rect.maxY - 2.0f && posPt.y <= tp.rect.maxY + 14.0f &&
                posPt.x >= tp.rect.minX - 2.0f && posPt.x <= tp.rect.maxX + 2.0f) {
                int li = std::clamp(int(((posPt.x - tp.rect.minX) / std::max(5.0f, w)) * float(lanes)), 0, lanes - 1);
                return {HitKind::TlcPlate, tp.id, TlcHitSub::LaneBase + li, 1.2f};
            }
            // Sub-hit 5: Baseline (`-2`) or Solvent Front (`-3`)
            if (posPt.x >= tp.rect.minX && posPt.x <= tp.rect.maxX) {
                if (std::abs(posPt.y - yBase) <= 3.6f) return {HitKind::TlcPlate, tp.id, TlcHitSub::Baseline, std::abs(posPt.y - yBase)};
                if (std::abs(posPt.y - yFront) <= 3.6f) return {HitKind::TlcPlate, tp.id, TlcHitSub::SolventFront, std::abs(posPt.y - yFront)};
            }
            if (tp.rect.expanded(3.0f).contains(posPt)) {
                return {HitKind::TlcPlate, tp.id, TlcHitSub::Body, 1.5f};
            }
        }
    }

    // 5b. Interactive GPU-Accelerated Reaction Stoichiometry Tables (using cached layout bounds)
    for (auto it = graph.stoichiometryTables().rbegin(); it != graph.stoichiometryTables().rend(); ++it) {
        const auto& st = *it;
        auto cbIt = stoichBoundsCache_.find(st.id);
        Rect2D totalBox = (cbIt != stoichBoundsCache_.end())
            ? cbIt->second
            : computeStoichiometryTableLayout(st, "Arial").totalBoundsWithHeaders;
        if (totalBox.expanded(3.0f).contains(posPt)) {
            StoichiometryTableLayout lay = computeStoichiometryTableLayout(st, "Arial");
            int subCell = -1;
            for (size_t ci = 0; ci < lay.cells.size(); ++ci) {
                if (lay.cells[ci].cellRect.contains(posPt)) {
                    subCell = int(ci);
                    break;
                }
            }
            return {HitKind::StoichiometryTable, st.id, subCell, 1.4f};
        }
    }

    // 6. FrameBoxes
    std::unordered_set<uint32_t> testedBoxes;
    for (int32_t cy = cMin.cy; cy <= cMax.cy; ++cy) {
        for (int32_t cx = cMin.cx; cx <= cMax.cx; ++cx) {
            auto it = cells_.find({cx, cy});
            if (it == cells_.end()) continue;
            for (uint32_t bxid : it->second.boxes) {
                if (!testedBoxes.insert(bxid).second) continue;
                const FrameBox* bx = graph.findBox(bxid);
                if (!bx) continue;
                float d = 1e9f;
                if (bx->shapeKind == BoxShapeKind::Oval) {
                    Vec2 ctr = bx->rect.center();
                    float rx = std::max(1.0f, bx->rect.width() * 0.5f);
                    float ry = std::max(1.0f, bx->rect.height() * 0.5f);
                    Vec2 q{(posPt.x - ctr.x) / rx, (posPt.y - ctr.y) / ry};
                    float rNorm = q.length();
                    float grad = std::max(Vec2{q.x / rx, q.y / ry}.length(), 1e-4f);
                    float ellSigned = (rNorm < 1e-4f) ? (-std::min(rx, ry)) : (rNorm * (rNorm - 1.0f) / grad);
                    d = (bx->visualStyle == BoxVisualStyle::Shaded && ellSigned < 0.0f) ? 0.5f : std::abs(ellSigned);
                } else {
                    Vec2 c0{bx->rect.minX, bx->rect.minY}, c1{bx->rect.maxX, bx->rect.minY};
                    Vec2 c2{bx->rect.maxX, bx->rect.maxY}, c3{bx->rect.minX, bx->rect.maxY};
                    d = std::min({
                        distPointToSegment(posPt, c0, c1), distPointToSegment(posPt, c1, c2),
                        distPointToSegment(posPt, c2, c3), distPointToSegment(posPt, c3, c0)
                    });
                    if (bx->visualStyle == BoxVisualStyle::Shaded && bx->rect.contains(posPt)) d = std::min(d, 0.5f);
                }
                if (d <= tolerancePt && d < best.distancePt) {
                    best = {HitKind::BoxBorder, bxid, -1, d};
                }
            }
        }
    }
    if (best.kind == HitKind::BoxBorder) return best;

    // 7. Background Embedded Raster Images (zOrder <= 0, reverse paint order: highest zOrder, then latest insertion)
    if (!graph.images().empty()) {
        int bestIdx = -1;
        int16_t bestZ = std::numeric_limits<int16_t>::min();
        const auto& imgs = graph.images();
        for (int i = int(imgs.size()) - 1; i >= 0; --i) {
            const auto& im = imgs[size_t(i)];
            if (im.zOrder > 0 || !im.isVisuallyDrawable()) continue;
            if (!im.containsWorldPoint(posPt, 1.5f)) continue;
            if (bestIdx < 0 || im.zOrder > bestZ) {
                bestIdx = i;
                bestZ = im.zOrder;
            }
        }
        if (bestIdx >= 0) {
            const auto& im = imgs[size_t(bestIdx)];
            return {HitKind::ImageBody, im.id, -1, distance(posPt, im.rect.center())};
        }
    }
    return best;
}

HitResult SpatialIndex::hitTestContainerInterior(const ChemGraph& graph, Vec2 posPt) const {
    HitResult best;
    float bestArea = 1e30f;
    for (const auto& bx : graph.boxes()) {
        bool inside = false;
        if (bx.shapeKind == BoxShapeKind::Oval) {
            Vec2 ctr = bx.rect.center();
            float rx = std::max(1.0f, bx.rect.width() * 0.5f);
            float ry = std::max(1.0f, bx.rect.height() * 0.5f);
            float nx = (posPt.x - ctr.x) / rx;
            float ny = (posPt.y - ctr.y) / ry;
            inside = (nx * nx + ny * ny <= 1.04f);
        } else {
            inside = bx.rect.expanded(2.0f).contains(posPt);
        }
        if (inside) {
            float area = std::max(1.0f, bx.rect.width() * bx.rect.height());
            if (area < bestArea) {
                bestArea = area;
                best = {HitKind::BoxBorder, bx.id, -1, 1.0f};
            }
        }
    }
    for (const auto& br : graph.brackets()) {
        if (br.rect.expanded(2.0f).contains(posPt)) {
            float area = std::max(1.0f, br.rect.width() * br.rect.height());
            if (area < bestArea) {
                bestArea = area;
                best = {HitKind::Bracket, br.id, -1, 1.0f};
            }
        }
    }
    return best;
}

ViewportQueryResult SpatialIndex::queryRect(const ChemGraph& graph, const Rect2D& rectPt) const {
    ViewportQueryResult out;

    for (const auto& br : graph.brackets()) {
        if (rectPt.intersects(br.rect)) out.bracketIds.push_back(br.id);
    }
    for (const auto& s : graph.symbols()) {
        if (rectPt.contains(s.pos)) out.symbolIds.push_back(s.id);
    }
    for (const auto& tc : graph.captions()) {
        if (rectPt.intersects(estimateCaptionWorldBounds(tc))) out.captionIds.push_back(tc.id);
    }
    for (const auto& ob : graph.orbitals()) {
        Rect2D orbBox{ob.center.x - ob.lengthPt, ob.center.y - ob.lengthPt,
                      ob.center.x + ob.lengthPt, ob.center.y + ob.lengthPt};
        if (rectPt.intersects(orbBox)) out.orbitalIds.push_back(ob.id);
    }
    for (const auto& tp : graph.tlcPlates()) {
        Rect2D tpBox = tp.rect;
        tpBox.minY -= 14.0f;
        tpBox.maxY += 14.0f;
        tpBox.maxX += 24.0f;
        if (rectPt.intersects(tpBox)) out.tlcPlateIds.push_back(tp.id);
    }
    for (const auto& st : graph.stoichiometryTables()) {
        auto cbIt = stoichBoundsCache_.find(st.id);
        Rect2D stBox = (cbIt != stoichBoundsCache_.end())
            ? cbIt->second
            : computeStoichiometryTableLayout(st, "Arial").totalBoundsWithHeaders;
        if (rectPt.intersects(stBox.expanded(4.0f))) out.stoichiometryTableIds.push_back(st.id);
    }
    for (const auto& im : graph.images()) {
        if (rectPt.intersects(im.rotatedWorldBounds())) out.imageIds.push_back(im.id);
    }

    CellCoord c0 = toCell({rectPt.minX, rectPt.minY});
    CellCoord c1 = toCell({rectPt.maxX, rectPt.maxY});
    int64_t spanCells = int64_t(c1.cx - c0.cx + 1) * int64_t(c1.cy - c0.cy + 1);

    if (spanCells > static_cast<int64_t>(cells_.size() * 2 + 32)) {
        for (const auto& a : graph.atoms()) {
            bool hasLabel = !a.customLabel.empty() || a.atomicNumber != 6 || a.isotope > 0 || a.charge != 0;
            if (rectPt.contains(a.pos) || (hasLabel && rectPt.intersects(estimateAtomLabelRect(graph, a))))
                out.atomIds.push_back(a.id);
        }
        for (const auto& b : graph.bonds()) {
            const Atom* a0 = graph.findAtom(b.atomA);
            const Atom* a1 = graph.findAtom(b.atomB);
            if (!a0 || !a1) continue;
            Rect2D r{std::min(a0->pos.x, a1->pos.x), std::min(a0->pos.y, a1->pos.y),
                     std::max(a0->pos.x, a1->pos.x), std::max(a0->pos.y, a1->pos.y)};
            if (rectPt.intersects(r)) out.bondIds.push_back(b.id);
        }
        for (const auto& ar : graph.arrows()) {
            if (rectPt.intersects(estimateArrowBounds(ar))) out.arrowIds.push_back(ar.id);
        }
        for (const auto& cv : graph.curves()) {
            if (cv.anchors.empty()) continue;
            Rect2D r{cv.anchors[0].x, cv.anchors[0].y, cv.anchors[0].x, cv.anchors[0].y};
            for (const auto& pt : cv.anchors) r.include(pt);
            if (rectPt.intersects(r)) out.curveIds.push_back(cv.id);
        }
        for (const auto& bx : graph.boxes()) {
            if (rectPt.intersects(bx.rect)) out.boxIds.push_back(bx.id);
        }
        return out;
    }

    std::unordered_set<uint32_t> seenAtoms, seenBonds, seenArrows, seenCurves, seenBoxes;
    for (int32_t cy = c0.cy; cy <= c1.cy; ++cy) {
        for (int32_t cx = c0.cx; cx <= c1.cx; ++cx) {
            auto it = cells_.find({cx, cy});
            if (it == cells_.end()) continue;
            for (uint32_t aid : it->second.atoms) {
                if (!seenAtoms.insert(aid).second) continue;
                if (const Atom* a = graph.findAtom(aid)) {
                    if (rectPt.contains(a->pos) || rectPt.intersects(estimateAtomLabelRect(graph, *a))) {
                        out.atomIds.push_back(aid);
                    }
                }
            }
            for (uint32_t bid : it->second.bonds) {
                if (!seenBonds.insert(bid).second) continue;
                const Bond* b = graph.findBond(bid);
                if (!b) continue;
                const Atom* a0 = graph.findAtom(b->atomA);
                const Atom* a1 = graph.findAtom(b->atomB);
                if (!a0 || !a1) continue;
                Rect2D r{std::min(a0->pos.x, a1->pos.x), std::min(a0->pos.y, a1->pos.y),
                         std::max(a0->pos.x, a1->pos.x), std::max(a0->pos.y, a1->pos.y)};
                if (rectPt.intersects(r)) out.bondIds.push_back(bid);
            }
            for (uint32_t arid : it->second.arrows) {
                if (!seenArrows.insert(arid).second) continue;
                if (const ReactionArrow* ar = graph.findArrow(arid)) {
                    if (rectPt.intersects(estimateArrowBounds(*ar))) out.arrowIds.push_back(arid);
                }
            }
            for (uint32_t cvid : it->second.curves) {
                if (!seenCurves.insert(cvid).second) continue;
                if (const PenCurve* cv = graph.findCurve(cvid)) {
                    if (cv->anchors.empty()) continue;
                    Rect2D r{cv->anchors[0].x, cv->anchors[0].y, cv->anchors[0].x, cv->anchors[0].y};
                    for (const auto& pt : cv->anchors) r.include(pt);
                    if (rectPt.intersects(r)) out.curveIds.push_back(cvid);
                }
            }
            for (uint32_t bxid : it->second.boxes) {
                if (!seenBoxes.insert(bxid).second) continue;
                if (const FrameBox* bx = graph.findBox(bxid)) {
                    if (rectPt.intersects(bx->rect)) out.boxIds.push_back(bxid);
                }
            }
        }
    }
    return out;
}

MagneticSnapResult SpatialIndex::computeMagneticSnap(const ChemGraph& graph,
                                                     Vec2 rawPosPt,
                                                     float snapThresholdPt,
                                                     const std::unordered_set<uint32_t>& ignoreAtoms) const {
    MagneticSnapResult res;
    res.snappedPos = rawPosPt;
    if (snapThresholdPt <= 0.0f) return res;

    float bestVertexDist = snapThresholdPt * 1.25f;
    CellCoord cMin = toCell({rawPosPt.x - bestVertexDist, rawPosPt.y - bestVertexDist});
    CellCoord cMax = toCell({rawPosPt.x + bestVertexDist, rawPosPt.y + bestVertexDist});
    for (int32_t cy = cMin.cy; cy <= cMax.cy; ++cy) {
        for (int32_t cx = cMin.cx; cx <= cMax.cx; ++cx) {
            auto it = cells_.find({cx, cy});
            if (it == cells_.end()) continue;
            for (uint32_t aid : it->second.atoms) {
                if (ignoreAtoms.count(aid)) continue;
                if (const Atom* a = graph.findAtom(aid)) {
                    float d = distance(rawPosPt, a->pos);
                    if (d < bestVertexDist) {
                        bestVertexDist = d;
                        res.snappedAtomId = aid;
                        res.snappedPos = a->pos;
                    }
                }
            }
        }
    }
    if (res.snappedAtomId != 0) {
        res.snappedX = true; res.guideX = res.snappedPos.x;
        res.snappedY = true; res.guideY = res.snappedPos.y;
        return res;
    }

    float bestDx = snapThresholdPt;
    float bestDy = snapThresholdPt;
    auto considerRef = [&](Vec2 ref) {
        if (std::abs(rawPosPt.x - ref.x) < bestDx && std::abs(rawPosPt.y - ref.y) < 260.0f) {
            bestDx = std::abs(rawPosPt.x - ref.x);
            res.snappedX = true;
            res.guideX = ref.x;
            res.snappedPos.x = ref.x;
        }
        if (std::abs(rawPosPt.y - ref.y) < bestDy && std::abs(rawPosPt.x - ref.x) < 260.0f) {
            bestDy = std::abs(rawPosPt.y - ref.y);
            res.snappedY = true;
            res.guideY = ref.y;
            res.snappedPos.y = ref.y;
        }
    };

    ViewportQueryResult nearby = queryRect(graph, Rect2D{
        rawPosPt.x - 260.0f, rawPosPt.y - 260.0f,
        rawPosPt.x + 260.0f, rawPosPt.y + 260.0f
    });

    for (uint32_t aid : nearby.atomIds) {
        if (ignoreAtoms.count(aid)) continue;
        if (const Atom* a = graph.findAtom(aid)) considerRef(a->pos);
    }
    for (uint32_t arid : nearby.arrowIds) {
        if (const ReactionArrow* ar = graph.findArrow(arid)) {
            considerRef(ar->p0);
            considerRef(ar->p3);
        }
    }
    for (uint32_t bxid : nearby.boxIds) {
        if (const FrameBox* bx = graph.findBox(bxid)) {
            considerRef({bx->rect.minX, bx->rect.minY});
            considerRef({bx->rect.maxX, bx->rect.maxY});
            considerRef(bx->rect.center());
        }
    }
    return res;
}

} // namespace xdc
