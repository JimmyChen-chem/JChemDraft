// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "SceneBatchBuilder.hpp"
#include "../core/ParallelExecutor.hpp"
#include "../core/Stoichiometry.hpp"
#include <QList>
#include <QString>
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>

namespace xdc {

namespace {

ColorRGBA opaquePastelOverWhite(ColorRGBA c) {
    float a = std::clamp(c.a, 0.0f, 1.0f);
    return {
        1.0f * (1.0f - a) + c.r * a,
        1.0f * (1.0f - a) + c.g * a,
        1.0f * (1.0f - a) + c.b * a,
        1.0f
    };
}

// Use the shared fill layers for shaded and faded areas. The GPU draws each layer
// as an opaque triangle fan, using the same gradient as the PNG, PDF and SVG exporters.
void emitShadedPolygon(const std::vector<Vec2>& outline, ColorRGBA base, FillStyle style,
                       size_t maxInstances, std::vector<SdfInstance>& out) {
    if (outline.size() < 3 || out.size() >= maxInstances) return;
    const auto layers = buildShadedFillLayers(outline, base, style, 28);
    if (layers.empty()) return;
    // Focal point = where the innermost layer collapses to (scaled outline centroid)
    Vec2 focal{0.0f, 0.0f};
    for (const Vec2& p : layers.back().poly) focal += p;
    focal = focal / float(layers.back().poly.size());
    for (const auto& L : layers) {
        const size_t n = L.poly.size();
        for (size_t i = 0; i < n && out.size() < maxInstances; ++i) {
            out.push_back(SdfInstance::makeTriangle(focal, L.poly[i], L.poly[(i + 1) % n], L.color, true));
        }
    }
}

void emitSolidPolygonFan(const std::vector<Vec2>& pts, ColorRGBA color, size_t maxInstances, std::vector<SdfInstance>& out) {
    if (pts.size() < 3 || out.size() >= maxInstances) return;
    Vec2 centroid{0.0f, 0.0f};
    for (const Vec2& p : pts) centroid += p;
    centroid = centroid / float(pts.size());
    ColorRGBA seamlessCol = opaquePastelOverWhite(color);
    for (size_t i = 0; i < pts.size() && out.size() < maxInstances; ++i) {
        out.push_back(SdfInstance::makeTriangle(centroid, pts[i], pts[(i + 1) % pts.size()], seamlessCol, true));
    }
}

void emitRingPolygonFan(const ChemGraph& graph,
                        const std::vector<uint32_t>& atomIds,
                        ColorRGBA color,
                        size_t maxInstances,
                        std::vector<SdfInstance>& out,
                        FillStyle style = FillStyle::Solid) {
    if (atomIds.size() < 3 || out.size() >= maxInstances) return;
    if (style == FillStyle::Shaded || style == FillStyle::Faded) {
        std::vector<Vec2> outline;
        for (uint32_t aid : atomIds) if (const Atom* a = graph.findAtom(aid)) outline.push_back(a->pos);
        emitShadedPolygon(outline, ColorRGBA{color.r, color.g, color.b, 1.0f}, style, maxInstances, out);
        return;
    }
    std::vector<Vec2> pts;
    pts.reserve(atomIds.size());
    Vec2 centroid{0.0f, 0.0f};
    for (uint32_t aid : atomIds) {
        if (const Atom* a = graph.findAtom(aid)) {
            pts.push_back(a->pos);
            centroid += a->pos;
        }
    }
    if (pts.size() < 3) return;
    centroid = centroid / float(pts.size());
    ColorRGBA seamlessCol = opaquePastelOverWhite(color);
    for (size_t i = 0; i < pts.size() && out.size() < maxInstances; ++i) {
        out.push_back(SdfInstance::makeTriangle(centroid, pts[i], pts[(i + 1) % pts.size()], seamlessCol, true));
    }
}

void emitDoubleDaggerVector(Vec2 center, float heightPt, float halfW, ColorRGBA col,
                            size_t maxInstances, std::vector<SdfInstance>& out) {
    if (out.size() + 3 > maxInstances) return;
    float hh = heightPt * 0.5f;
    float barW = heightPt * 0.30f;
    out.push_back(SdfInstance::makeSegment({center.x, center.y - hh}, {center.x, center.y + hh}, halfW, col));
    out.push_back(SdfInstance::makeSegment({center.x - barW, center.y - hh * 0.45f}, {center.x + barW, center.y - hh * 0.45f}, halfW, col));
    out.push_back(SdfInstance::makeSegment({center.x - barW, center.y + hh * 0.40f}, {center.x + barW, center.y + hh * 0.40f}, halfW, col));
}

// Full-Unicode (Chinese CJK + Greek + Latin) & Rich Subscript/Superscript/Bold/Italic SDF Text Emitter!
void emitRichChemTextLine(std::string_view rawLine,
                          Vec2 anchorPt,
                          bool centerHorizontally,
                          const ChemGraph::AtomAnchorLayout& atomAnchor,
                          const std::string& fontFamily,
                          float baseFontSizePt,
                          bool baseBold,
                          bool baseItalic,
                          TextScriptMode baseScript,
                          bool autoFormulaSubscript,
                          bool isAtomLabelWithCharge,
                          ColorRGBA color,
                          const SdfGlyphAtlas& atlas,
                          size_t maxInstances,
                          std::vector<SdfInstance>& out,
                          float angleRad = 0.0f,
                          Vec2 rotPivotPt = {0.0f, 0.0f}) {
    if (rawLine.empty() || out.size() >= maxInstances) return;
    if (rawLine == "‡" || rawLine == "++") {
        Vec2 p = (std::abs(angleRad) > 1e-4f) ? (rotPivotPt + (anchorPt - rotPivotPt).rotated(angleRad)) : anchorPt;
        emitDoubleDaggerVector(p, baseFontSizePt * 0.85f, std::max(0.28f, baseFontSizePt * 0.048f), color, maxInstances, out);
        return;
    }

    auto runs = parseChemRichTextLine(rawLine, baseBold, baseItalic, baseScript, autoFormulaSubscript);
    if (runs.empty()) return;

    struct PositionedGlyph {
        GlyphMetric gm;
        float scale = 1.0f;
        float yShift = 0.0f;
        bool isSpace = false;
    };
    std::vector<PositionedGlyph> glyphs;
    glyphs.reserve(rawLine.size());

    float totalAdvance = 0.0f;
    for (size_t ri = 0; ri < runs.size(); ++ri) {
        const auto& run = runs[ri];
        QString qstr = QString::fromUtf8(run.utf8Text.data(), static_cast<qsizetype>(run.utf8Text.size()));
        const QList<uint> ucs4 = qstr.toUcs4();
        for (qsizetype ci = 0; ci < ucs4.size(); ++ci) {
            char32_t cp = static_cast<char32_t>(ucs4[ci]);
            bool forceItalic = run.italic;
            // Automatic IUPAC italic 'm' and 'z' in "m/z"
            if (cp == U'm' && ci + 2 < ucs4.size() && ucs4[ci + 1] == U'/' && ucs4[ci + 2] == U'z') forceItalic = true;
            if (cp == U'z' && ci >= 2 && ucs4[ci - 1] == U'/' && ucs4[ci - 2] == U'm') forceItalic = true;

            TextScriptMode scMode = run.script;
            if (isAtomLabelWithCharge && scMode == TextScriptMode::Normal &&
                ri + 1 == runs.size() && ci + 1 == ucs4.size() && (cp == U'+' || cp == U'-')) {
                scMode = TextScriptMode::Superscript;
            }

            float scale = (scMode == TextScriptMode::Normal) ? baseFontSizePt : (baseFontSizePt * 0.72f);
            float yShift = (scMode == TextScriptMode::Subscript) ? (baseFontSizePt * 0.23f)
                         : ((scMode == TextScriptMode::Superscript) ? (-baseFontSizePt * 0.36f) : 0.0f);

            GlyphMetric gm = atlas.ensureGlyph(cp, fontFamily, run.bold, forceItalic);
            bool space = (cp == U' ' || cp == U'\t' || !gm.valid);
            glyphs.push_back({gm, scale, yShift, space});
            totalAdvance += gm.advanceX * scale;
        }
    }

    float penX = anchorPt.x;
    if (centerHorizontally && !glyphs.empty()) {
        if (atomAnchor.anchorPlainStart >= 0 && atomAnchor.anchorPlainStart < int(glyphs.size())) {
            size_t sIdx = static_cast<size_t>(atomAnchor.anchorPlainStart);
            size_t eIdx = std::min(glyphs.size(), sIdx + static_cast<size_t>(std::max(1, atomAnchor.anchorPlainLen)));
            float xBefore = 0.0f;
            for (size_t k = 0; k < sIdx; ++k) xBefore += glyphs[k].gm.advanceX * glyphs[k].scale;
            float spanAdv = 0.0f;
            for (size_t k = sIdx; k < eIdx; ++k) spanAdv += glyphs[k].gm.advanceX * glyphs[k].scale;
            const auto& gFirst = glyphs[sIdx];
            const auto& gLast  = glyphs[eIdx - 1];
            if (!gFirst.isSpace && !gLast.isSpace && gFirst.gm.quadW > 0.0f && gLast.gm.quadW > 0.0f) {
                float inkLeft  = xBefore + gFirst.gm.bearingX * gFirst.scale;
                float lastPen  = xBefore + spanAdv - gLast.gm.advanceX * gLast.scale;
                float inkRight = lastPen + (gLast.gm.bearingX + gLast.gm.quadW) * gLast.scale;
                penX = anchorPt.x - (inkLeft + inkRight) * 0.5f;
            } else {
                penX = anchorPt.x - (xBefore + spanAdv * 0.5f);
            }
        } else if (atomAnchor.align == AtomLabelAlign::FirstAtomAnchor) {
            float firstAdv = glyphs.front().gm.advanceX * glyphs.front().scale;
            penX = anchorPt.x - firstAdv * 0.5f;
        } else if (atomAnchor.align == AtomLabelAlign::LastAtomAnchor) {
            float xBeforeLast = 0.0f;
            float lastAdv = glyphs.back().gm.advanceX * glyphs.back().scale;
            float cur = 0.0f;
            for (const auto& pg : glyphs) {
                float adv = pg.gm.advanceX * pg.scale;
                if (std::abs(pg.yShift) < 0.02f && !pg.isSpace) {
                    xBeforeLast = cur;
                    lastAdv = adv;
                }
                cur += adv;
            }
            penX = anchorPt.x - (xBeforeLast + lastAdv * 0.5f);
        } else {
            penX = anchorPt.x - totalAdvance * 0.5f;
        }
    }
    float baseY = centerHorizontally ? (anchorPt.y + baseFontSizePt * 0.35f) : anchorPt.y;

    for (const auto& pg : glyphs) {
        if (out.size() >= maxInstances) break;
        if (!pg.isSpace) {
            Vec2 qMin{penX + pg.gm.bearingX * pg.scale, baseY + pg.yShift + pg.gm.bearingY * pg.scale};
            Vec2 qMax{qMin.x + pg.gm.quadW * pg.scale, qMin.y + pg.gm.quadH * pg.scale};
            out.push_back(SdfInstance::makeGlyph(qMin, qMax, pg.gm.uvMin, pg.gm.uvMax, color, angleRad, rotPivotPt));
        }
        penX += pg.gm.advanceX * pg.scale;
    }
}

void emitGlyphString(const std::string& text,
                     Vec2 centerPt,
                     float fontSizePt,
                     ColorRGBA color,
                     const SdfGlyphAtlas& atlas,
                     size_t maxInstances,
                     std::vector<SdfInstance>& out,
                     const std::string& fontFamily = {},
                     bool bold = false,
                     bool italic = false,
                     TextScriptMode script = TextScriptMode::Normal,
                     bool autoSub = true,
                     const ChemGraph::AtomAnchorLayout& atomAnchor = {},
                     bool isAtomLabelWithCharge = true) {
    emitRichChemTextLine(text, centerPt, true, atomAnchor, fontFamily, fontSizePt, bold, italic, script,
                         autoSub, isAtomLabelWithCharge, color, atlas, maxInstances, out);
    if (atomAnchor.stackedHydrogenSide != 0) {
        emitRichChemTextLine(atomAnchor.stackedHydrogenMarkup, atomAnchor.stackedHydrogenCenter(centerPt, fontSizePt),
                             true, {}, fontFamily, fontSizePt, bold, italic, script, autoSub, false,
                             color, atlas, maxInstances, out);
    }
}

void emitPlainTextLine(const std::string& line,
                       Vec2 leftBaselinePt,
                       float fontSizePt,
                       ColorRGBA color,
                       const SdfGlyphAtlas& atlas,
                       size_t maxInstances,
                       std::vector<SdfInstance>& out,
                       const std::string& fontFamily = {},
                       bool bold = false,
                       bool italic = false,
                       TextScriptMode script = TextScriptMode::Normal,
                       bool autoSub = true,
                       float angleRad = 0.0f,
                       Vec2 rotPivotPt = {0.0f, 0.0f}) {
    emitRichChemTextLine(line, leftBaselinePt, false, ChemGraph::AtomAnchorLayout{}, fontFamily, fontSizePt, bold, italic, script,
                         autoSub, false, color, atlas, maxInstances, out, angleRad, rotPivotPt);
}

void emitCaptionLayoutLine(const CaptionLayoutLine& line,
                           float capPosX,
                           float baseFontSizePt,
                           ColorRGBA color,
                           const SdfGlyphAtlas& atlas,
                           size_t maxInstances,
                           std::vector<SdfInstance>& out,
                           const std::string& fontFamily,
                           bool constrainRunWidth,
                           float angleRad,
                           Vec2 rotPivotPt) {
    if (out.size() >= maxInstances) return;
    if (line.runs.size() == 1 && (line.runs[0].utf8Text == "‡" || line.runs[0].utf8Text == "++")) {
        Vec2 anchor{capPosX + line.runs[0].xPt, line.baselineY};
        Vec2 p = (std::abs(angleRad) > 1e-4f) ? (rotPivotPt + (anchor - rotPivotPt).rotated(angleRad)) : anchor;
        emitDoubleDaggerVector(p, baseFontSizePt * 0.85f, std::max(0.28f, baseFontSizePt * 0.048f), color, maxInstances, out);
        return;
    }
    for (const auto& run : line.runs) {
        if (run.utf8Text.empty() || out.size() >= maxInstances) continue;
        QString qstr = QString::fromUtf8(run.utf8Text.data(), static_cast<qsizetype>(run.utf8Text.size()));
        const QList<uint> ucs4 = qstr.toUcs4();
        struct RunGlyph {
            GlyphMetric gm;
            bool isSpace = false;
        };
        std::vector<RunGlyph> glyphs;
        glyphs.reserve(size_t(ucs4.size()));
        float sumAdv = 0.0f;
        for (qsizetype ci = 0; ci < ucs4.size(); ++ci) {
            char32_t cp = static_cast<char32_t>(ucs4[ci]);
            GlyphMetric gm = atlas.ensureGlyph(cp, fontFamily, run.bold, run.italic);
            bool space = (cp == U' ' || cp == U'\t' || !gm.valid);
            glyphs.push_back({gm, space});
            sumAdv += gm.advanceX * run.scalePt;
        }
        float advScale = 1.0f;
        if (constrainRunWidth && run.widthPt > 0.2f && sumAdv > run.widthPt + 0.05f) {
            advScale = run.widthPt / sumAdv;
        }
        float penX = capPosX + run.xPt;
        const float baseY = line.baselineY + run.yShiftPt;
        for (const auto& rg : glyphs) {
            if (out.size() >= maxInstances) break;
            if (!rg.isSpace) {
                Vec2 qMin{penX + rg.gm.bearingX * run.scalePt, baseY + rg.gm.bearingY * run.scalePt};
                Vec2 qMax{qMin.x + rg.gm.quadW * run.scalePt, qMin.y + rg.gm.quadH * run.scalePt};
                out.push_back(SdfInstance::makeGlyph(qMin, qMax, rg.gm.uvMin, rg.gm.uvMax, color, angleRad, rotPivotPt));
            }
            penX += rg.gm.advanceX * run.scalePt * advScale;
        }
    }
}

// Render parenthesized italic CIP descriptor: upright '(' + true italic R/S/E/Z + upright ')'!
void emitStereoDescriptor(const std::string& desc,
                          Vec2 centerPt,
                          float fontSizePt,
                          ColorRGBA col,
                          const SdfGlyphAtlas& atlas,
                          size_t maxInstances,
                          std::vector<SdfInstance>& out) {
    if (desc.empty() || out.size() + 3 > maxInstances) return;
    float totalW = 0.0f;
    for (char ch : desc) {
        bool it = (ch == 'R' || ch == 'S' || ch == 'E' || ch == 'Z');
        totalW += atlas.ensureGlyph(static_cast<char32_t>(static_cast<unsigned char>(ch)), {}, false, it).advanceX * fontSizePt;
    }
    float penX = centerPt.x - totalW * 0.5f;
    float baseY = centerPt.y + fontSizePt * 0.34f;
    for (char ch : desc) {
        if (out.size() >= maxInstances) break;
        bool it = (ch == 'R' || ch == 'S' || ch == 'E' || ch == 'Z');
        GlyphMetric gm = atlas.ensureGlyph(static_cast<char32_t>(static_cast<unsigned char>(ch)), {}, false, it);
        if (gm.valid) {
            Vec2 qMin{penX + gm.bearingX * fontSizePt, baseY + gm.bearingY * fontSizePt};
            Vec2 qMax{qMin.x + gm.quadW * fontSizePt, qMin.y + gm.quadH * fontSizePt};
            out.push_back(SdfInstance::makeGlyph(qMin, qMax, gm.uvMin, gm.uvMax, col));
        }
        penX += gm.advanceX * fontSizePt;
    }
}

void emitOrbitalLobeTeardrop(Vec2 nucleus, float angleRad, float lenPt, bool activePhase, bool shadedMode,
                             ColorRGBA posCol, ColorRGBA negCol, ColorRGBA outlineCol,
                             size_t maxInstances, std::vector<SdfInstance>& out) {
    if (out.size() + 2 > maxInstances || lenPt < 1.5f) return;
    Vec2 axis{std::cos(angleRad), std::sin(angleRad)};
    float rTip = std::max(0.42f, lenPt * 0.045f);
    float rBulb = lenPt * 0.31f;
    Vec2 tipCenter = nucleus + axis * rTip;
    Vec2 bulbCenter = nucleus + axis * std::max(rTip + 0.5f, lenPt - rBulb);
    if (!activePhase) {
        out.push_back(SdfInstance::makeOrbitalLobe(tipCenter, bulbCenter, rTip, rBulb, -1.0f, opaquePastelOverWhite(negCol), false));
    } else if (shadedMode) {
        out.push_back(SdfInstance::makeOrbitalLobe(tipCenter, bulbCenter, rTip, rBulb, -1.0f, {1.0f, 1.0f, 1.0f, 1.0f}, false));
        if (out.size() < maxInstances) {
            out.push_back(SdfInstance::makeOrbitalLobe(tipCenter, bulbCenter, rTip, rBulb, -1.0f, posCol, true));
        }
    } else {
        ColorRGBA solid = posCol;
        solid.a = std::max(solid.a, 0.92f);
        out.push_back(SdfInstance::makeOrbitalLobe(tipCenter, bulbCenter, rTip, rBulb, -1.0f, opaquePastelOverWhite(solid), false));
    }
    if (out.size() < maxInstances) {
        out.push_back(SdfInstance::makeOrbitalLobe(tipCenter, bulbCenter, rTip, rBulb, 0.38f, outlineCol, false));
    }
}

void emitOrbitalOvalPart(Vec2 center, Vec2 radii, float angleRad, bool activePhase, bool shadedMode,
                         ColorRGBA posCol, ColorRGBA negCol, ColorRGBA outlineCol,
                         size_t maxInstances, std::vector<SdfInstance>& out) {
    if (out.size() + 2 > maxInstances) return;
    if (!activePhase) {
        out.push_back(SdfInstance::makeEllipse(center, radii, -1.0f, 0.0f, angleRad, opaquePastelOverWhite(negCol), false));
    } else if (shadedMode) {
        out.push_back(SdfInstance::makeEllipse(center, radii, -1.0f, 0.0f, angleRad, {1.0f, 1.0f, 1.0f, 1.0f}, false));
        if (out.size() < maxInstances) {
            out.push_back(SdfInstance::makeEllipse(center, radii, -1.0f, 0.0f, angleRad, posCol, true));
        }
    } else {
        ColorRGBA solid = posCol;
        solid.a = std::max(solid.a, 0.92f);
        out.push_back(SdfInstance::makeEllipse(center, radii, -1.0f, 0.0f, angleRad, opaquePastelOverWhite(solid), false));
    }
    if (out.size() < maxInstances) {
        out.push_back(SdfInstance::makeEllipse(center, radii, 0.38f, 0.0f, angleRad, outlineCol, false));
    }
}

void emitOrbitalAnnotation(const OrbitalAnnotation& ob, size_t maxInstances, std::vector<SdfInstance>& out) {
    if (out.size() >= maxInstances) return;
    auto bitOn = [&](int bit) -> bool { return ((ob.phaseMask >> bit) & 1u) != 0u; };

    if (ob.kind == OrbitalKind::SOrbitalSphere) {
        float r = ob.lengthPt * 0.58f;
        if (!bitOn(0)) {
            out.push_back(SdfInstance::makeCircle(ob.center, r, -1.0f, opaquePastelOverWhite(ob.negColor), false));
        } else if (ob.shaded) {
            out.push_back(SdfInstance::makeCircle(ob.center, r, -1.0f, {1.0f, 1.0f, 1.0f, 1.0f}, false));
            if (out.size() < maxInstances) out.push_back(SdfInstance::makeCircle(ob.center, r, -1.0f, ob.posColor, true));
        } else {
            ColorRGBA solid = ob.posColor;
            solid.a = std::max(solid.a, 0.92f);
            out.push_back(SdfInstance::makeCircle(ob.center, r, -1.0f, opaquePastelOverWhite(solid), false));
        }
        if (out.size() < maxInstances) out.push_back(SdfInstance::makeCircle(ob.center, r, 0.38f, ob.outlineColor, false));
        return;
    }

    if (ob.kind == OrbitalKind::PLobeDumbbell) {
        emitOrbitalLobeTeardrop(ob.center, ob.angleRad, ob.lengthPt, bitOn(0), ob.shaded, ob.posColor, ob.negColor, ob.outlineColor, maxInstances, out);
        emitOrbitalLobeTeardrop(ob.center, ob.angleRad + kPi, ob.lengthPt, bitOn(1), ob.shaded, ob.posColor, ob.negColor, ob.outlineColor, maxInstances, out);
    } else if (ob.kind == OrbitalKind::HybridSp3Lobe) {
        emitOrbitalLobeTeardrop(ob.center, ob.angleRad, ob.lengthPt * 1.12f, bitOn(0), ob.shaded, ob.posColor, ob.negColor, ob.outlineColor, maxInstances, out);
        emitOrbitalLobeTeardrop(ob.center, ob.angleRad + kPi, ob.lengthPt * 0.38f, bitOn(1), ob.shaded, ob.posColor, ob.negColor, ob.outlineColor, maxInstances, out);
    } else if (ob.kind == OrbitalKind::HybridSpSingle) {
        emitOrbitalLobeTeardrop(ob.center, ob.angleRad, ob.lengthPt * 1.05f, bitOn(0), ob.shaded, ob.posColor, ob.negColor, ob.outlineColor, maxInstances, out);
    } else if (ob.kind == OrbitalKind::DOrbitalClover) {
        for (int k = 0; k < 4; ++k) {
            emitOrbitalLobeTeardrop(ob.center, ob.angleRad + float(k) * (kPi * 0.5f), ob.lengthPt * 0.92f,
                                    bitOn(k), ob.shaded, ob.posColor, ob.negColor, ob.outlineColor, maxInstances, out);
        }
    } else if (ob.kind == OrbitalKind::DZ2Collar) {
        emitOrbitalLobeTeardrop(ob.center, ob.angleRad + kPi, ob.lengthPt, bitOn(2), ob.shaded, ob.posColor, ob.negColor, ob.outlineColor, maxInstances, out);
        emitOrbitalOvalPart(ob.center, {ob.lengthPt * 0.48f, ob.lengthPt * 0.18f}, ob.angleRad + kPi * 0.5f,
                            bitOn(1), ob.shaded, ob.posColor, ob.negColor, ob.outlineColor, maxInstances, out);
        emitOrbitalLobeTeardrop(ob.center, ob.angleRad, ob.lengthPt, bitOn(0), ob.shaded, ob.posColor, ob.negColor, ob.outlineColor, maxInstances, out);
    } else if (ob.kind == OrbitalKind::FRosette6) {
        for (int k = 0; k < 6; ++k) {
            emitOrbitalLobeTeardrop(ob.center, ob.angleRad + float(k) * (kPi / 3.0f), ob.lengthPt * 0.88f,
                                    bitOn(k), ob.shaded, ob.posColor, ob.negColor, ob.outlineColor, maxInstances, out);
        }
    } else if (ob.kind == OrbitalKind::FZ3DoubleCollar) {
        Vec2 ax{std::cos(ob.angleRad), std::sin(ob.angleRad)};
        emitOrbitalLobeTeardrop(ob.center, ob.angleRad + kPi, ob.lengthPt, bitOn(3), ob.shaded, ob.posColor, ob.negColor, ob.outlineColor, maxInstances, out);
        emitOrbitalOvalPart(ob.center - ax * (ob.lengthPt * 0.16f), {ob.lengthPt * 0.45f, ob.lengthPt * 0.14f}, ob.angleRad + kPi * 0.5f,
                            bitOn(2), ob.shaded, ob.posColor, ob.negColor, ob.outlineColor, maxInstances, out);
        emitOrbitalOvalPart(ob.center + ax * (ob.lengthPt * 0.16f), {ob.lengthPt * 0.45f, ob.lengthPt * 0.14f}, ob.angleRad + kPi * 0.5f,
                            bitOn(1), ob.shaded, ob.posColor, ob.negColor, ob.outlineColor, maxInstances, out);
        emitOrbitalLobeTeardrop(ob.center, ob.angleRad, ob.lengthPt, bitOn(0), ob.shaded, ob.posColor, ob.negColor, ob.outlineColor, maxInstances, out);
    } else if (ob.kind == OrbitalKind::BondingOvalSingle) {
        emitOrbitalOvalPart(ob.center, {ob.lengthPt * 0.78f, ob.lengthPt * 0.28f}, ob.angleRad + kPi * 0.5f,
                            bitOn(0), ob.shaded, ob.posColor, ob.negColor, ob.outlineColor, maxInstances, out);
    } else if (ob.kind == OrbitalKind::BondingOvalDouble) {
        Vec2 ax{std::cos(ob.angleRad), std::sin(ob.angleRad)};
        emitOrbitalOvalPart(ob.center + ax * (ob.lengthPt * 0.34f), {ob.lengthPt * 0.76f, ob.lengthPt * 0.25f}, ob.angleRad + kPi * 0.5f,
                            bitOn(0), ob.shaded, ob.posColor, ob.negColor, ob.outlineColor, maxInstances, out);
        emitOrbitalOvalPart(ob.center - ax * (ob.lengthPt * 0.34f), {ob.lengthPt * 0.76f, ob.lengthPt * 0.25f}, ob.angleRad + kPi * 0.5f,
                            bitOn(1), ob.shaded, ob.posColor, ob.negColor, ob.outlineColor, maxInstances, out);
    }
}

void emitTlcPlateAnnotation(const TlcPlateAnnotation& tp, const SdfGlyphAtlas& atlas,
                            const std::string& defaultFontFamily,
                            bool showInteractiveHints,
                            size_t maxInstances, std::vector<SdfInstance>& out) {
    if (out.size() + 8 > maxInstances) return;
    ColorRGBA silicaBg = ColorRGBA::fromHex(0xFFFFFF, 1.0f);
    ColorRGBA borderCol = ColorRGBA::fromHex(0x334155, 1.0f);
    ColorRGBA lineCol = ColorRGBA::fromHex(0x64748B, 0.85f);

    out.push_back(SdfInstance::makeRoundedBox({tp.rect.minX, tp.rect.minY}, {tp.rect.maxX, tp.rect.maxY}, 1.5f, -1.0f, 0.0f, silicaBg));
    out.push_back(SdfInstance::makeRoundedBox({tp.rect.minX, tp.rect.minY}, {tp.rect.maxX, tp.rect.maxY}, 1.5f, 0.42f, 0.0f, borderCol));

    float h = tp.rect.height();
    float yBase  = tp.rect.minY + h * tp.baselineRatio;
    float yFront = tp.rect.minY + h * tp.solventFrontRatio;

    out.push_back(SdfInstance::makeSegment({tp.rect.minX + 2.0f, yBase}, {tp.rect.maxX - 2.0f, yBase}, 0.28f, lineCol, false, 4.0f, 0.30f));
    out.push_back(SdfInstance::makeSegment({tp.rect.minX + 2.0f, yFront}, {tp.rect.maxX - 2.0f, yFront}, 0.28f, lineCol, false, 3.0f, 0.25f));

    if (!tp.eluentText.empty() && out.size() < maxInstances) {
        emitGlyphString(tp.eluentText, {(tp.rect.minX + tp.rect.maxX) * 0.5f, tp.rect.minY - 6.0f},
                        7.0f, borderCol, atlas, maxInstances, out, defaultFontFamily,
                        false, false, TextScriptMode::Normal, true, {}, /*isAtomLabelWithCharge=*/false);
    } else if (showInteractiveHints && out.size() < maxInstances) {
        emitGlyphString("点击输入展开剂", {(tp.rect.minX + tp.rect.maxX) * 0.5f, tp.rect.minY - 6.0f},
                        6.3f, ColorRGBA::fromHex(0x94A3B8, 0.80f), atlas, maxInstances, out, defaultFontFamily,
                        false, false, TextScriptMode::Normal, false, {}, /*isAtomLabelWithCharge=*/false);
    }

    int lanes = std::max(1, tp.numLanes);
    float w = tp.rect.width();
    for (int i = 0; i < lanes && out.size() < maxInstances; ++i) {
        float xLane = tp.rect.minX + w * (float(i) + 0.5f) / float(lanes);
        out.push_back(SdfInstance::makeSegment({xLane, yBase - 1.5f}, {xLane, yBase + 1.5f}, 0.30f, borderCol));
        if (i < int(tp.laneCaptions.size()) && !tp.laneCaptions[size_t(i)].empty()) {
            emitGlyphString(tp.laneCaptions[size_t(i)], {xLane, tp.rect.maxY + 7.2f}, 7.2f, borderCol, atlas, maxInstances, out,
                            defaultFontFamily, false, false, TextScriptMode::Normal, true, {}, /*isAtomLabelWithCharge=*/false);
        } else if (showInteractiveHints) {
            emitGlyphString("#" + std::to_string(i + 1), {xLane, tp.rect.maxY + 7.2f}, 6.2f,
                            ColorRGBA::fromHex(0x94A3B8, 0.78f), atlas, maxInstances, out, defaultFontFamily,
                            false, false, TextScriptMode::Normal, false, {}, /*isAtomLabelWithCharge=*/false);
        }
    }

    for (const auto& sp : tp.spots) {
        if (out.size() >= maxInstances) break;
        int li = std::clamp(sp.laneIndex, 0, lanes - 1);
        float x = tp.rect.minX + w * (float(li) + 0.5f) / float(lanes);
        float y = yBase - std::clamp(sp.rf, 0.0f, 1.0f) * (yBase - yFront);
        if (sp.tailing > 0.05f) {
            float tailLen = sp.radiusPt * (1.5f + sp.tailing * 2.2f);
            out.push_back(SdfInstance::makeOrbitalLobe({x, y + tailLen}, {x, y}, sp.radiusPt * 0.25f, sp.radiusPt,
                                                       sp.hollowUv ? 0.42f : -1.0f, sp.color));
        } else {
            out.push_back(SdfInstance::makeCircle({x, y}, sp.radiusPt, sp.hollowUv ? 0.45f : -1.0f, sp.color));
        }
        if (tp.showRfLabels && sp.showRf) {
            std::ostringstream oss;
            oss << std::fixed << std::setprecision(std::clamp(sp.rfDecimals, 2, 4)) << sp.rf;
            std::string rfTxt = "<i>R</i><sub>f</sub>=" + oss.str();
            emitPlainTextLine(rfTxt, {x + sp.radiusPt + 2.2f, y + 2.2f}, 6.6f, sp.color, atlas, maxInstances, out, defaultFontFamily);
        }
    }
}

void emitTrackedItalicHeader(std::string_view word, Vec2 leftBaselinePt, float fontSizePt, float trackingPt,
                             ColorRGBA color, const SdfGlyphAtlas& atlas, const std::string& fontFamily,
                             size_t maxInstances, std::vector<SdfInstance>& out) {
    float penX = leftBaselinePt.x;
    for (char ch : word) {
        if (out.size() >= maxInstances) break;
        GlyphMetric gm = atlas.ensureGlyph(static_cast<char32_t>(static_cast<unsigned char>(ch)), fontFamily, false, true);
        if (gm.valid && ch != ' ') {
            Vec2 qMin{penX + gm.bearingX * fontSizePt, leftBaselinePt.y + gm.bearingY * fontSizePt};
            Vec2 qMax{qMin.x + gm.quadW * fontSizePt, qMin.y + gm.quadH * fontSizePt};
            out.push_back(SdfInstance::makeGlyph(qMin, qMax, gm.uvMin, gm.uvMax, color));
        }
        penX += gm.advanceX * fontSizePt + trackingPt;
    }
}

void emitStoichiometryTableAnnotation(const StoichiometryTableAnnotation& st,
                                      const SdfGlyphAtlas& atlas,
                                      const std::string& defaultFontFamily,
                                      size_t maxInstances,
                                      std::vector<SdfInstance>& out) {
    if (out.size() + 16 > maxInstances) return;
    const std::string fontFam = st.fontFamily.empty() ? defaultFontFamily : st.fontFamily;
    StoichiometryTableLayout lay = computeStoichiometryTableLayout(st, fontFam);

    const Rect2D& r = lay.outerRect;
    const float halfW = std::max(0.25f, st.borderWidthPt * 0.5f);
    const ColorRGBA whiteBg{1.0f, 1.0f, 1.0f, 1.0f};
    const ColorRGBA bCol = st.borderColor;
    const ColorRGBA tCol = st.textColor;

    // 1. Opaque white background & crisp 90-degree outer frame (exact publication ELN look)
    out.push_back(SdfInstance::makeRoundedBox({r.minX, r.minY}, {r.maxX, r.maxY}, 0.0f, -1.0f, 0.0f, whiteBg));
    out.push_back(SdfInstance::makeSegment({r.minX, r.minY}, {r.maxX, r.minY}, halfW, bCol));
    out.push_back(SdfInstance::makeSegment({r.minX, r.maxY}, {r.maxX, r.maxY}, halfW, bCol));
    out.push_back(SdfInstance::makeSegment({r.minX, r.minY}, {r.minX, r.maxY}, halfW, bCol));
    out.push_back(SdfInstance::makeSegment({r.maxX, r.minY}, {r.maxX, r.maxY}, halfW, bCol));

    // 2. Vertical column dividers only (no inner horizontal grid lines, matching reference layout)
    for (size_t ci = 1; ci + 1 < lay.colX.size() && out.size() < maxInstances; ++ci) {
        float x = lay.colX[ci];
        float divHalfW = (ci == lay.productsSplitColIdx) ? (halfW * 1.12f) : halfW;
        out.push_back(SdfInstance::makeSegment({x, r.minY}, {x, r.maxY}, divHalfW, bCol));
    }

    // 3. Italic letter-spaced "Reactants" & "Products" section headers above top edge
    const float trackPt = lay.headerFontSizePt * 0.16f;
    emitTrackedItalicHeader("Reactants", {lay.reactantsHeaderX, lay.headerBaselineY},
                            lay.headerFontSizePt, trackPt, tCol, atlas, fontFam, maxInstances, out);
    emitTrackedItalicHeader("Products", {lay.productsHeaderX, lay.headerBaselineY},
                            lay.headerFontSizePt, trackPt, tCol, atlas, fontFam, maxInstances, out);

    // 4. Cell values rendered directly via GPU R16 SDF glyph atlas (clipped cleanly to each cell rect!)
    const size_t numCols = (lay.colX.size() >= 2) ? (lay.colX.size() - 1) : 0;
    for (size_t idx = 0; idx < lay.cells.size() && out.size() < maxInstances; ++idx) {
        const auto& cell = lay.cells[idx];
        if (cell.markupText.empty() || numCols == 0) continue;
        size_t row = idx / numCols;
        if (row >= lay.rowBaselineY.size()) continue;
        Vec2 basePt{cell.cellRect.minX + lay.cellPadXPt, lay.rowBaselineY[row]};
        const size_t beforeCount = out.size();
        emitPlainTextLine(cell.markupText, basePt, lay.fontSizePt, tCol, atlas, maxInstances, out,
                          fontFam, false, false, TextScriptMode::Normal, false);
        // Exact geometric + UV clip of any overflowing glyph quads against cell boundaries (e.g. shrunk tables)
        const float clipMinX = cell.cellRect.minX + 0.4f;
        const float clipMaxX = cell.cellRect.maxX - 0.4f;
        const float clipMinY = std::max(r.minY + 0.3f, cell.cellRect.minY - 0.5f);
        const float clipMaxY = std::min(r.maxY - 0.3f, cell.cellRect.maxY + 0.5f);
        size_t writePos = beforeCount;
        for (size_t gi = beforeCount; gi < out.size(); ++gi) {
            SdfInstance inst = out[gi];
            if (inst.p0x >= clipMaxX || inst.p1x <= clipMinX ||
                inst.p0y >= clipMaxY || inst.p1y <= clipMinY) {
                continue;
            }
            if (int(std::lround(inst.kind)) == int(SdfKind::SdfGlyph) && std::abs(inst.extra0) < 1e-4f) {
                float origW = inst.p1x - inst.p0x;
                float origH = inst.p1y - inst.p0y;
                if (origW > 1e-4f && origH > 1e-4f) {
                    float nx0 = std::max(inst.p0x, clipMinX);
                    float nx1 = std::min(inst.p1x, clipMaxX);
                    float ny0 = std::max(inst.p0y, clipMinY);
                    float ny1 = std::min(inst.p1y, clipMaxY);
                    if (nx1 <= nx0 || ny1 <= ny0) continue;
                    float tx0 = (nx0 - inst.p0x) / origW;
                    float tx1 = (nx1 - inst.p0x) / origW;
                    float ty0 = (ny0 - inst.p0y) / origH;
                    float ty1 = (ny1 - inst.p0y) / origH;
                    float u0 = inst.aux0, v0 = inst.aux1, u1 = inst.aux2, v1 = inst.aux3;
                    inst.p0x = nx0; inst.p1x = nx1;
                    inst.p0y = ny0; inst.p1y = ny1;
                    inst.aux0 = u0 + (u1 - u0) * tx0;
                    inst.aux2 = u0 + (u1 - u0) * tx1;
                    inst.aux1 = v0 + (v1 - v0) * ty0;
                    inst.aux3 = v0 + (v1 - v0) * ty1;
                }
            }
            out[writePos++] = inst;
        }
        out.resize(writePos);
    }
}

void emitStrokedSegment(Vec2 a, Vec2 b, float halfW, StrokePattern pat, ColorRGBA col,
                        size_t maxInstances, std::vector<SdfInstance>& out) {
    if (out.size() >= maxInstances) return;
    if (pat == StrokePattern::Solid || pat == StrokePattern::NoGoCross || pat == StrokePattern::NoGoSlash) {
        out.push_back(SdfInstance::makeSegment(a, b, halfW, col));
    } else if (pat == StrokePattern::Dashed) {
        out.push_back(SdfInstance::makeSegment(a, b, halfW, col, false, std::max(3.2f, halfW * 11.0f), 0.28f));
    } else if (pat == StrokePattern::Dotted) {
        out.push_back(SdfInstance::makeSegment(a, b, halfW * 1.15f, col, false, std::max(2.0f, halfW * 6.5f), 0.03f));
    } else if (pat == StrokePattern::ZigZag) {
        out.push_back(SdfInstance::makeWavy(a, b, halfW, std::max(1.1f, halfW * 3.0f), std::max(3.8f, halfW * 12.0f), col, false, true));
    } else {
        out.push_back(SdfInstance::makeWavy(a, b, halfW, std::max(0.9f, halfW * 2.6f), std::max(3.8f, halfW * 12.0f), col, false, false));
    }
}

void emitTipStyleHead(Vec2 tip, Vec2 dir, float headLen, float headHalfW, float halfStrokeW,
                      ArrowTipStyle tipStyle, ColorRGBA col, size_t maxInstances, std::vector<SdfInstance>& out) {
    if (tipStyle == ArrowTipStyle::None || out.size() >= maxInstances) return;
    Vec2 nrm = dir.perp();

    if (tipStyle == ArrowTipStyle::Chevron) {
        Vec2 bL = tip - dir * headLen + nrm * (headHalfW * 1.25f);
        Vec2 bR = tip - dir * headLen - nrm * (headHalfW * 1.25f);
        out.push_back(SdfInstance::makeSegment(bL, tip, halfStrokeW, col));
        if (out.size() < maxInstances) out.push_back(SdfInstance::makeSegment(bR, tip, halfStrokeW, col));
        return;
    }

    if (tipStyle == ArrowTipStyle::FishhookLeft || tipStyle == ArrowTipStyle::FishhookRight) {
        float sign = (tipStyle == ArrowTipStyle::FishhookLeft) ? 1.0f : -1.0f;
        Vec2 barbTip = tip - dir * (headLen * 0.92f) + nrm * (headHalfW * 1.65f * sign);
        Vec2 innerRoot = tip - dir * (headLen * 0.62f);
        out.push_back(SdfInstance::makeTriangle(tip, barbTip, innerRoot, col));
        if (out.size() < maxInstances) {
            out.push_back(SdfInstance::makeSegment(tip, barbTip, halfStrokeW * 0.95f, col));
        }
        return;
    }

    if (tipStyle == ArrowTipStyle::HollowOpen) {
        Vec2 bL = tip - dir * headLen + nrm * (headHalfW * 1.35f);
        Vec2 bR = tip - dir * headLen - nrm * (headHalfW * 1.35f);
        out.push_back(SdfInstance::makeSegment(bL, tip, halfStrokeW, col));
        if (out.size() < maxInstances) out.push_back(SdfInstance::makeSegment(bR, tip, halfStrokeW, col));
        if (out.size() < maxInstances) out.push_back(SdfInstance::makeSegment(bL, bR, halfStrokeW * 0.85f, col));
        return;
    }

    if (tipStyle == ArrowTipStyle::FilledTriangle) {
        Vec2 bL = tip - dir * headLen + nrm * (headHalfW * 1.25f);
        Vec2 bR = tip - dir * headLen - nrm * (headHalfW * 1.25f);
        out.push_back(SdfInstance::makeTriangle(tip, bL, bR, col));
        return;
    }

    Vec2 neck = tip - dir * (headLen * 0.76f);
    Vec2 barbL = tip - dir * headLen + nrm * headHalfW;
    Vec2 barbR = tip - dir * headLen - nrm * headHalfW;
    out.push_back(SdfInstance::makeTriangle(tip, barbL, neck, col));
    if (out.size() < maxInstances) {
        out.push_back(SdfInstance::makeTriangle(tip, neck, barbR, col));
    }
}

void emitArcLengthPatternPolyline(const std::vector<Vec2>& poly, bool closedLoop, float lineWidthPt,
                                  StrokePattern pat, ColorRGBA col,
                                  size_t maxInstances, std::vector<SdfInstance>& out) {
    if (poly.size() < 2 || out.size() >= maxInstances) return;
    float halfW = lineWidthPt * 0.5f;
    if (pat == StrokePattern::Dashed || pat == StrokePattern::Dotted) {
        auto pieces = computeArcLengthPatternPieces(poly, closedLoop, pat, lineWidthPt);
        if (pat == StrokePattern::Dashed) {
            for (const auto& sub : pieces.dashes) {
                for (size_t i = 1; i < sub.size() && out.size() < maxInstances; ++i) {
                    out.push_back(SdfInstance::makeSegment(sub[i - 1], sub[i], halfW, col));
                }
            }
        } else {
            float dotR = std::max(0.45f, halfW * 1.18f);
            for (const Vec2& pt : pieces.dots) {
                if (out.size() >= maxInstances) break;
                out.push_back(SdfInstance::makeCircle(pt, dotR, -1.0f, col));
            }
        }
    } else {
        for (size_t i = 1; i < poly.size() && out.size() < maxInstances; ++i) {
            emitStrokedSegment(poly[i - 1], poly[i], halfW, pat, col, maxInstances, out);
        }
    }
}

void emitPenCurveFill(const PenCurve& cv, size_t maxInstances, std::vector<SdfInstance>& out) {
    if (cv.fill == FillStyle::None || cv.anchors.size() < 3 || out.size() >= maxInstances) return;
    const ColorRGBA fc = cv.fillColor.value_or(cv.color);
    const auto outline = penCurveFillOutline(cv);
    if (cv.fill == FillStyle::Solid) emitSolidPolygonFan(outline, ColorRGBA{fc.r, fc.g, fc.b, std::max(0.2f, fc.a)}, maxInstances, out);
    else emitShadedPolygon(outline, fc, cv.fill, maxInstances, out);
}

void emitPenCurve(const PenCurve& cv, ColorRGBA overrideCol, bool useOverrideCol,
                  size_t maxInstances, std::vector<SdfInstance>& out) {
    if (cv.anchors.size() < 2 || out.size() >= maxInstances) return;
    if (cv.fill != FillStyle::None && cv.anchors.size() >= 3) {
        // Closed filled shape: the area is drawn underneath the structures together with the ring fills
        // (emitPenCurveFill); here only the closed outline (unless hidden). Selection / hover halos trace it.
        PenCurve closedCv = cv;
        closedCv.closed = true;
        if (!useOverrideCol && cv.hideOutline) return;
        auto poly = samplePenCurvePolyline(closedCv, 32);
        ColorRGBA col = useOverrideCol ? overrideCol : cv.color;
        emitArcLengthPatternPolyline(poly, true, cv.lineWidthPt, cv.pattern, col, maxInstances, out);
        return;
    }
    ColorRGBA col = useOverrideCol ? overrideCol : cv.color;
    float halfW = cv.lineWidthPt * 0.5f;
    float headLen = std::max(5.0f, cv.lineWidthPt * 8.0f) * std::clamp(cv.headScale, 0.35f, 4.5f);
    float headHalfW = headLen * 0.36f;

    auto rawPoly = samplePenCurvePolyline(cv, 32);
    if (rawPoly.size() < 2) return;

    float trimS = cv.closed ? 0.0f : (headLen * arrowTipNeckTrimRatio(cv.startTip));
    float trimE = cv.closed ? 0.0f : (headLen * arrowTipNeckTrimRatio(cv.endTip));
    Vec2 startOutDir{}, endOutDir{};
    auto poly = trimPolylineForArrowTips(rawPoly, trimS, trimE, &startOutDir, &endOutDir);

    emitArcLengthPatternPolyline(poly, cv.closed, cv.lineWidthPt, cv.pattern, col, maxInstances, out);

    if (!cv.closed) {
        if (cv.startTip != ArrowTipStyle::None) {
            if (!poly.empty() && (cv.startTip == ArrowTipStyle::FishhookLeft || cv.startTip == ArrowTipStyle::FishhookRight)) {
                out.push_back(SdfInstance::makeSegment(poly.front(), rawPoly.front(), halfW, col));
            }
            emitTipStyleHead(rawPoly.front(), startOutDir, headLen, headHalfW, halfW, cv.startTip, col, maxInstances, out);
        }
        if (cv.endTip != ArrowTipStyle::None) {
            if (!poly.empty() && (cv.endTip == ArrowTipStyle::FishhookLeft || cv.endTip == ArrowTipStyle::FishhookRight)) {
                out.push_back(SdfInstance::makeSegment(poly.back(), rawPoly.back(), halfW, col));
            }
            emitTipStyleHead(rawPoly.back(), endOutDir, headLen, headHalfW, halfW, cv.endTip, col, maxInstances, out);
        }
    }
}

void emitReactionArrow(const ReactionArrow& ar,
                       const StyleSheet& style,
                       ColorRGBA overrideCol,
                       bool useOverrideCol,
                       size_t maxInstances,
                       std::vector<SdfInstance>& out) {
    if (out.size() >= maxInstances) return;
    float lw = ar.customLineWidthPt.value_or(style.lineWidthPt);
    float halfW = lw * 0.5f;
    ColorRGBA col = useOverrideCol ? overrideCol : ar.customColor.value_or(style.defaultInkColor);

    Vec2 tipTan = evalCubicBezierTangent(ar.p0, ar.p1, ar.p2, ar.p3, 1.0f);
    Vec2 tipNorm = tipTan.perp();
    float hScale = std::clamp(ar.headScale, 0.35f, 4.5f);
    float headLen = std::max(5.0f, lw * 8.0f) * hScale;
    float headHalfW = headLen * 0.36f;

    if (ar.kind == ArrowKind::HollowBlock) {
        float bodyHalfW = headHalfW * 0.65f;
        float wingHalfW = headHalfW * 1.55f;
        Vec2 neckPt = ar.p3 - tipTan * headLen;
        std::vector<Vec2> ring = {
            ar.p0 + tipNorm * bodyHalfW,
            neckPt + tipNorm * bodyHalfW,
            neckPt + tipNorm * wingHalfW,
            ar.p3,
            neckPt - tipNorm * wingHalfW,
            neckPt - tipNorm * bodyHalfW,
            ar.p0 - tipNorm * bodyHalfW
        };
        emitArcLengthPatternPolyline(ring, true, lw, ar.pattern, col, maxInstances, out);
        return;
    }

    if (ar.kind == ArrowKind::Retrosynthetic) {
        Vec2 off = tipNorm * (lw * 2.2f);
        Vec2 endTrim = ar.p3 - tipTan * (headLen * 0.52f);
        emitArcLengthPatternPolyline({ar.p0 + off, endTrim + off}, false, lw, ar.pattern, col, maxInstances, out);
        emitArcLengthPatternPolyline({ar.p0 - off, endTrim - off}, false, lw, ar.pattern, col, maxInstances, out);
        Vec2 bL = ar.p3 - tipTan * headLen + tipNorm * (headHalfW * 1.60f);
        Vec2 bR = ar.p3 - tipTan * headLen - tipNorm * (headHalfW * 1.60f);
        if (out.size() < maxInstances) out.push_back(SdfInstance::makeSegment(bL, ar.p3, halfW, col));
        if (out.size() < maxInstances) out.push_back(SdfInstance::makeSegment(bR, ar.p3, halfW, col));
        return;
    }

    if (ar.kind == ArrowKind::Equilibrium) {
        Vec2 off = tipNorm * (lw * 2.0f);
        Vec2 topEnd = ar.p3 + off - tipTan * (headLen * 0.56f);
        Vec2 botStart = ar.p0 - off + tipTan * (headLen * 0.56f);
        emitArcLengthPatternPolyline({ar.p0 + off, topEnd}, false, lw, ar.pattern, col, maxInstances, out);
        emitArcLengthPatternPolyline({botStart, ar.p3 - off}, false, lw, ar.pattern, col, maxInstances, out);
        out.push_back(SdfInstance::makeSegment(topEnd, ar.p3 + off, halfW, col));
        out.push_back(SdfInstance::makeSegment(botStart, ar.p0 - off, halfW, col));
        emitTipStyleHead(ar.p3 + off, tipTan, headLen * 0.9f, headHalfW, halfW, ArrowTipStyle::FishhookLeft, col, maxInstances, out);
        emitTipStyleHead(ar.p0 - off, tipTan * -1.0f, headLen * 0.9f, headHalfW, halfW, ArrowTipStyle::FishhookLeft, col, maxInstances, out);
        return;
    }

    bool linear = ar.isLinear();
    std::vector<Vec2> rawPoly;
    if (ar.kind == ArrowKind::CircularArc && ar.arcAngleRad > 0.05f) {
        CircularArcGeom cg = computeChordCircularArc(ar.p0, ar.p3, ar.arcAngleRad, ar.arcFlip);
        if (cg.valid) {
            int segs = std::max(36, int(std::round(std::abs(cg.signedSweepRad) * 24.0f)));
            rawPoly.reserve(size_t(segs + 1));
            for (int i = 0; i <= segs; ++i) {
                float a = cg.startAngleRad + cg.signedSweepRad * (float(i) / float(segs));
                rawPoly.push_back(cg.center + Vec2{std::cos(a), std::sin(a)} * cg.radius);
            }
        }
    }
    if (rawPoly.empty()) {
        int segs = linear ? 2 : 36;
        rawPoly.reserve(size_t(segs + 1));
        for (int i = 0; i <= segs; ++i) {
            rawPoly.push_back(evalCubicBezier(ar.p0, ar.p1, ar.p2, ar.p3, float(i) / float(segs)));
        }
    }
    float trimS = headLen * arrowTipNeckTrimRatio(ar.startTip);
    float trimE = headLen * arrowTipNeckTrimRatio(ar.endTip);
    Vec2 startOutDir{}, endOutDir{};
    auto poly = trimPolylineForArrowTips(rawPoly, trimS, trimE, &startOutDir, &endOutDir);

    if (ar.pattern == StrokePattern::Dashed || ar.pattern == StrokePattern::Dotted) {
        emitArcLengthPatternPolyline(poly, false, lw, ar.pattern, col, maxInstances, out);
    } else if (!linear && (ar.pattern == StrokePattern::Wavy || ar.pattern == StrokePattern::ZigZag)) {
        float amp = std::max(1.1f, lw * 1.8f);
        for (size_t i = 1; i < poly.size() && out.size() < maxInstances; ++i) {
            Vec2 a = poly[i - 1], b = poly[i];
            Vec2 mid = (a + b) * 0.5f + (b - a).normalized().perp() * (((i % 2) == 0) ? amp : -amp);
            out.push_back(SdfInstance::makeSegment(a, mid, halfW, col));
            if (out.size() < maxInstances) out.push_back(SdfInstance::makeSegment(mid, b, halfW, col));
        }
    } else {
        for (size_t i = 1; i < poly.size() && out.size() < maxInstances; ++i) {
            emitStrokedSegment(poly[i - 1], poly[i], halfW, ar.pattern, col, maxInstances, out);
        }
    }

    if (ar.pattern == StrokePattern::NoGoCross || ar.pattern == StrokePattern::NoGoSlash) {
        Vec2 mid = ChemGraph::arrowAnchorMidpoint(ar);
        Vec2 tanM = (ar.p3 - ar.p0).normalized();
        Vec2 nrmM = tanM.perp();
        float sz = std::max(4.0f, lw * 5.2f);
        if (ar.pattern == StrokePattern::NoGoCross && out.size() + 2 <= maxInstances) {
            out.push_back(SdfInstance::makeSegment(mid - tanM * sz - nrmM * sz, mid + tanM * sz + nrmM * sz, halfW * 1.25f, col));
            out.push_back(SdfInstance::makeSegment(mid - tanM * sz + nrmM * sz, mid + tanM * sz - nrmM * sz, halfW * 1.25f, col));
        } else if (ar.pattern == StrokePattern::NoGoSlash && out.size() + 2 <= maxInstances) {
            for (float sOff : {-lw * 1.4f, lw * 1.4f}) {
                Vec2 cM = mid + tanM * sOff;
                out.push_back(SdfInstance::makeSegment(cM - tanM * (sz * 0.45f) + nrmM * sz,
                                                       cM + tanM * (sz * 0.45f) - nrmM * sz, halfW * 1.25f, col));
            }
        }
    }

    if (ar.pusherDots > 0 && out.size() + 2 <= maxInstances) {
        Vec2 srcBack = ar.p0 + startOutDir * (lw * 2.8f);
        float dr = std::max(1.1f, lw * 1.55f);
        if (ar.pusherDots == 1) {
            out.push_back(SdfInstance::makeCircle(srcBack, dr, -1.0f, col));
        } else {
            Vec2 pPerp = startOutDir.perp() * (dr * 1.65f);
            out.push_back(SdfInstance::makeCircle(srcBack - pPerp, dr, -1.0f, col));
            out.push_back(SdfInstance::makeCircle(srcBack + pPerp, dr, -1.0f, col));
        }
    }

    if (ar.startTip != ArrowTipStyle::None) {
        if (!poly.empty() && (ar.startTip == ArrowTipStyle::FishhookLeft || ar.startTip == ArrowTipStyle::FishhookRight)) {
            out.push_back(SdfInstance::makeSegment(poly.front(), ar.p0, halfW, col));
        }
        emitTipStyleHead(ar.p0, startOutDir, headLen, headHalfW, halfW, ar.startTip, col, maxInstances, out);
    }
    if (ar.endTip != ArrowTipStyle::None) {
        if (!poly.empty() && (ar.endTip == ArrowTipStyle::FishhookLeft || ar.endTip == ArrowTipStyle::FishhookRight)) {
            out.push_back(SdfInstance::makeSegment(poly.back(), ar.p3, halfW, col));
        }
        emitTipStyleHead(ar.p3, endOutDir, headLen, headHalfW, halfW, ar.endTip, col, maxInstances, out);
    }
}

void emitBracket(const BracketAnnotation& br, const SdfGlyphAtlas& atlas,
                 size_t maxInstances, std::vector<SdfInstance>& out) {
    if (out.size() + 6 > maxInstances) return;
    float halfW = br.lineWidthPt * 0.5f;
    BracketContours contours = buildBracketContours(br, 14);
    for (size_t i = 1; i < contours.leftPoly.size() && out.size() < maxInstances; ++i) {
        out.push_back(SdfInstance::makeSegment(contours.leftPoly[i - 1], contours.leftPoly[i], halfW, br.color));
    }
    for (size_t i = 1; i < contours.rightPoly.size() && out.size() < maxInstances; ++i) {
        out.push_back(SdfInstance::makeSegment(contours.rightPoly[i - 1], contours.rightPoly[i], halfW, br.color));
    }

    BracketMetrics m = computeBracketMetrics(br);
    if (!br.topRightSuperscript.empty()) {
        emitGlyphString(br.topRightSuperscript, {m.x1 + 5.2f, m.y0 + 2.5f}, 9.0f, br.color, atlas, maxInstances, out);
    }
    if (!br.bottomRightSubscript.empty()) {
        emitGlyphString(br.bottomRightSubscript, {m.x1 + 4.8f, m.y1 - 1.5f}, 8.5f, br.color, atlas, maxInstances, out);
    }
}

void emitChemSymbol(const ChemSymbolAnnotation& sym, const SdfGlyphAtlas& atlas, const std::string& defaultFontFamily,
                    size_t maxInstances, std::vector<SdfInstance>& out) {
    if (out.size() + 4 > maxInstances) return;
    Vec2 c = sym.pos;
    float sc = std::clamp(sym.sizePt / 9.5f, 0.35f, 5.5f);
    float halfW = std::max(0.24f, sym.lineWidthPt * 0.5f * std::sqrt(sc));
    switch (sym.kind) {
        case ChemSymbolKind::PlusCircle: {
            float r = 3.8f * sc;
            out.push_back(SdfInstance::makeCircle(c, r, halfW, sym.color));
            out.push_back(SdfInstance::makeSegment({c.x - r * 0.56f, c.y}, {c.x + r * 0.56f, c.y}, halfW, sym.color));
            out.push_back(SdfInstance::makeSegment({c.x, c.y - r * 0.56f}, {c.x, c.y + r * 0.56f}, halfW, sym.color));
            break;
        }
        case ChemSymbolKind::MinusCircle: {
            float r = 3.8f * sc;
            out.push_back(SdfInstance::makeCircle(c, r, halfW, sym.color));
            out.push_back(SdfInstance::makeSegment({c.x - r * 0.56f, c.y}, {c.x + r * 0.56f, c.y}, halfW, sym.color));
            break;
        }
        case ChemSymbolKind::RadicalDot: {
            out.push_back(SdfInstance::makeCircle(c, 1.35f * sc, -1.0f, sym.color));
            break;
        }
        case ChemSymbolKind::LonePairDots: {
            Vec2 perpDir = Vec2{std::cos(sym.angleRad), std::sin(sym.angleRad)}.perp() * (1.9f * sc);
            out.push_back(SdfInstance::makeCircle(c - perpDir, 1.15f * sc, -1.0f, sym.color));
            out.push_back(SdfInstance::makeCircle(c + perpDir, 1.15f * sc, -1.0f, sym.color));
            break;
        }
        case ChemSymbolKind::DoubleDagger: {
            emitDoubleDaggerVector(c, 8.8f * sc, std::max(halfW, 0.38f * sc), sym.color, maxInstances, out);
            break;
        }
        case ChemSymbolKind::NewmanBackDisc: {
            out.push_back(SdfInstance::makeCircle(c, 7.2f * sc, -1.0f, ColorRGBA::fromHex(0xFFFFFF, 1.0f)));
            out.push_back(SdfInstance::makeCircle(c, 7.2f * sc, halfW, sym.color));
            break;
        }
        case ChemSymbolKind::PartialPlus:
        case ChemSymbolKind::PartialMinus: {
            emitGlyphString((sym.kind == ChemSymbolKind::PartialPlus) ? "δ+" : "δ−", c, sym.sizePt * 0.96f,
                            sym.color, atlas, maxInstances, out, defaultFontFamily, false, false, TextScriptMode::Normal, false, {}, false);
            break;
        }
        case ChemSymbolKind::RadicalCation:
        case ChemSymbolKind::RadicalAnion: {
            out.push_back(SdfInstance::makeCircle({c.x - 2.3f * sc, c.y}, 1.25f * sc, -1.0f, sym.color));
            float px = c.x + 2.3f * sc;
            out.push_back(SdfInstance::makeSegment({px - 2.0f * sc, c.y}, {px + 2.0f * sc, c.y}, halfW, sym.color));
            if (sym.kind == ChemSymbolKind::RadicalCation && out.size() < maxInstances) {
                out.push_back(SdfInstance::makeSegment({px, c.y - 2.0f * sc}, {px, c.y + 2.0f * sc}, halfW, sym.color));
            }
            break;
        }
        case ChemSymbolKind::LonePairBar: {
            Vec2 perpDir = Vec2{std::cos(sym.angleRad), std::sin(sym.angleRad)}.perp() * (3.2f * sc);
            out.push_back(SdfInstance::makeSegment(c - perpDir, c + perpDir, std::max(halfW * 2.1f, 0.72f * sc), sym.color, true));
            break;
        }
        case ChemSymbolKind::Asterisk: {
            float r = 2.9f * sc;
            for (int k = 0; k < 3 && out.size() < maxInstances; ++k) {
                float a = float(k) * (kPi / 3.0f) - kPi * 0.5f;
                Vec2 d{std::cos(a) * r, std::sin(a) * r};
                out.push_back(SdfInstance::makeSegment(c - d, c + d, halfW, sym.color));
            }
            break;
        }
    }
}

void emitBondGeometry(Vec2 s0, Vec2 s1,
                      BondOrder order, BondStereo stereo,
                      float doubleSide, float clip0, float clip1,
                      float lw, const StyleSheet& style, ColorRGBA col,
                      std::vector<SdfInstance>& localOut) {
    Vec2 diff = s1 - s0;
    float len = diff.length();
    if (len < 0.25f) return;
    Vec2 dir = diff / len;
    Vec2 nLeft = dir.perp();
    float halfW = lw * 0.5f;
    float dashPeriod = std::max(2.6f, style.fixedBondLengthPt * 0.22f);

    if (order == BondOrder::Zero) {
        for (int i = 0; i < 4; ++i) {
            float t = 0.14f + 0.72f * (float(i) / 3.0f);
            localOut.push_back(SdfInstance::makeCircle(s0 + (s1 - s0) * t, lw * 1.15f, -1.0f, col));
        }
        return;
    }
    if (stereo == BondStereo::TwoElectronDots) {
        for (float t : {0.28f, 0.72f}) {
            localOut.push_back(SdfInstance::makeCircle(s0 + (s1 - s0) * t, lw * 1.45f, -1.0f, col));
        }
        return;
    }
    if (stereo == BondStereo::Dative || stereo == BondStereo::DativeRev) {
        Vec2 dStart = (stereo == BondStereo::DativeRev) ? s1 : s0;
        Vec2 dEnd   = (stereo == BondStereo::DativeRev) ? s0 : s1;
        Vec2 dDir   = (dEnd - dStart).normalized();
        float hLen  = std::min(len * 0.45f, std::max(3.6f, lw * 5.6f));
        Vec2 shaftEnd = dEnd - dDir * (hLen * 0.72f);
        localOut.push_back(SdfInstance::makeSegment(dStart, shaftEnd, halfW, col));
        emitTipStyleHead(dEnd, dDir, hLen, hLen * 0.40f, halfW, ArrowTipStyle::Full, col, 10000000, localOut);
        return;
    }
    if (stereo == BondStereo::BoldHollow) {
        float hw = std::max(halfW * 2.2f, style.boldWidthPt * 0.48f);
        localOut.push_back(SdfInstance::makeTaperedWedge(s0, s1, hw, hw, col, halfW * 0.88f));
        return;
    }
    if (stereo == BondStereo::DoubleResonance) {
        float off = style.doubleBondOffsetPt() * 0.5f;
        Vec2 shift = nLeft * off;
        localOut.push_back(SdfInstance::makeSegment(s0 + shift, s1 + shift, halfW, col, false, dashPeriod, 0.28f));
        localOut.push_back(SdfInstance::makeSegment(s0 - shift, s1 - shift, halfW, col, false, dashPeriod, 0.28f));
        return;
    }
    if (stereo == BondStereo::BoldAndThinDouble) {
        float off = style.doubleBondOffsetPt();
        float side = (std::abs(doubleSide) < 0.1f) ? 1.0f : doubleSide;
        localOut.push_back(SdfInstance::makeSegment(s0, s1, std::max(halfW, style.boldWidthPt * 0.5f), col, true));
        Vec2 shift = nLeft * (off * 1.15f * side);
        localOut.push_back(SdfInstance::makeSegment(s0 + shift, s1 + shift, halfW, col));
        return;
    }
    if (stereo == BondStereo::CrossedDouble) {
        float off = style.doubleBondOffsetPt() * 0.62f;
        Vec2 shift = nLeft * off;
        localOut.push_back(SdfInstance::makeSegment(s0 + shift, s1 - shift, halfW, col));
        localOut.push_back(SdfInstance::makeSegment(s0 - shift, s1 + shift, halfW, col));
        return;
    }
    if (stereo == BondStereo::ZigZag) {
        localOut.push_back(SdfInstance::makeWavy(s0, s1, halfW, style.boldWidthPt * 0.46f, style.fixedBondLengthPt * 0.28f, col, false, true));
        return;
    }
    if (stereo == BondStereo::ZigZagWedge || stereo == BondStereo::ZigZagWedgeRev) {
        Vec2 wS = (stereo == BondStereo::ZigZagWedgeRev) ? s1 : s0;
        Vec2 wE = (stereo == BondStereo::ZigZagWedgeRev) ? s0 : s1;
        localOut.push_back(SdfInstance::makeWavy(wS, wE, halfW, style.boldWidthPt * 0.52f, style.fixedBondLengthPt * 0.26f, col, true, true));
        return;
    }
    if (stereo == BondStereo::WavyWedge || stereo == BondStereo::WavyWedgeRev) {
        Vec2 wS = (stereo == BondStereo::WavyWedgeRev) ? s1 : s0;
        Vec2 wE = (stereo == BondStereo::WavyWedgeRev) ? s0 : s1;
        localOut.push_back(SdfInstance::makeWavy(wS, wE, halfW, style.boldWidthPt * 0.52f, style.fixedBondLengthPt * 0.26f, col, true, false));
        return;
    }
    if (stereo == BondStereo::Dashed) {
        localOut.push_back(SdfInstance::makeSegment(s0, s1, halfW, col, false, dashPeriod, 0.28f));
        return;
    }
    if (stereo == BondStereo::PartialDouble) {
        float off = style.doubleBondOffsetPt();
        float side = (std::abs(doubleSide) < 0.1f) ? 1.0f : doubleSide;
        localOut.push_back(SdfInstance::makeSegment(s0, s1, halfW, col));
        Vec2 shift = nLeft * (off * side);
        float trim0 = (clip0 > 0.1f) ? 0.0f : off * 0.7f;
        float trim1 = (clip1 > 0.1f) ? 0.0f : off * 0.7f;
        localOut.push_back(SdfInstance::makeSegment(s0 + dir * trim0 + shift, s1 - dir * trim1 + shift, halfW, col, false, dashPeriod, 0.28f));
        return;
    }
    if (stereo == BondStereo::Bold) {
        localOut.push_back(SdfInstance::makeSegment(s0, s1, std::max(halfW, style.boldWidthPt * 0.5f), col, true));
        return;
    }
    if (stereo == BondStereo::HashedParallel) {
        float halfParallel = std::max(halfW * 2.2f, style.boldWidthPt * 0.45f);
        localOut.push_back(SdfInstance::makeHashedWedge(
            s0, s1, halfParallel, halfParallel, style.hashSpacingPt, halfW, col));
        return;
    }

    if (order == BondOrder::Single && stereo != BondStereo::Plain) {
        Vec2 wStart = s0, wEnd = s1;
        if (stereo == BondStereo::SolidWedgeRev || stereo == BondStereo::HashedWedgeRev || stereo == BondStereo::HollowWedgeRev) {
            std::swap(wStart, wEnd);
        }
        float halfWide = std::max(halfW, style.boldWidthPt * 0.5f);
        if (stereo == BondStereo::SolidWedge || stereo == BondStereo::SolidWedgeRev) {
            localOut.push_back(SdfInstance::makeTaperedWedge(wStart, wEnd, halfW, halfWide, col));
        } else if (stereo == BondStereo::HollowWedge || stereo == BondStereo::HollowWedgeRev) {
            localOut.push_back(SdfInstance::makeTaperedWedge(wStart, wEnd, halfW, halfWide, col, halfW * 0.85f));
        } else if (stereo == BondStereo::HashedWedge || stereo == BondStereo::HashedWedgeRev) {
            localOut.push_back(SdfInstance::makeHashedWedge(
                wStart, wEnd, halfW * 1.1f, halfWide, style.hashSpacingPt, halfW, col));
        } else if (stereo == BondStereo::Wavy) {
            localOut.push_back(SdfInstance::makeWavy(
                s0, s1, halfW, style.boldWidthPt * 0.45f, style.fixedBondLengthPt * 0.28f, col));
        }
        return;
    }

    if (order == BondOrder::Single || order == BondOrder::Aromatic) {
        localOut.push_back(SdfInstance::makeSegment(s0, s1, halfW, col));
    } else if (order == BondOrder::Double) {
        float off = style.doubleBondOffsetPt();
        if (std::abs(doubleSide) < 0.1f) {
            Vec2 shift = nLeft * (off * 0.5f);
            localOut.push_back(SdfInstance::makeSegment(s0 + shift, s1 + shift, halfW, col));
            localOut.push_back(SdfInstance::makeSegment(s0 - shift, s1 - shift, halfW, col));
        } else {
            localOut.push_back(SdfInstance::makeSegment(s0, s1, halfW, col));
            Vec2 shift = nLeft * (off * doubleSide);
            float trim0 = (clip0 > 0.1f) ? 0.0f : off * 0.85f;
            float trim1 = (clip1 > 0.1f) ? 0.0f : off * 0.85f;
            localOut.push_back(SdfInstance::makeSegment(
                s0 + dir * trim0 + shift, s1 - dir * trim1 + shift, halfW, col));
        }
    } else if (order == BondOrder::Triple ||
               order == BondOrder::Quadruple ||
               order == BondOrder::Quintuple ||
               order == BondOrder::Sextuple) {
        int nLines = (order == BondOrder::Triple) ? 3
                   : ((order == BondOrder::Quadruple) ? 4
                   : ((order == BondOrder::Quintuple) ? 5 : 6));
        float step = style.doubleBondOffsetPt() * ((nLines <= 3) ? 0.90f : ((nLines == 4) ? 0.72f : 0.60f));
        float startIdx = -0.5f * float(nLines - 1);
        for (int k = 0; k < nLines; ++k) {
            Vec2 shift = nLeft * ((startIdx + float(k)) * step);
            localOut.push_back(SdfInstance::makeSegment(s0 + shift, s1 + shift, halfW, col));
        }
    }
}

float computeDirectionalAtomClip(const ChemGraph& graph,
                                 uint32_t atomId,
                                 Vec2 outwardDir,
                                 const StyleSheet& style,
                                 float bondLen) {
    const Atom* a = graph.findAtom(atomId);
    if (!a) return 0.0f;
    if (a->newmanRingRadiusPt > 0.1f) return std::min(a->newmanRingRadiusPt, bondLen * 0.90f);
    std::string lbl;
    ChemGraph::AtomAnchorLayout anchor;
    if (!graph.formatAtomLabel(atomId, lbl, nullptr, &anchor) || lbl.empty()) return 0.0f;
    float fs = (a->customFontSizePt > 1.0f) ? a->customFontSizePt : style.fontSizePt;
    Rect2D box = estimateAtomLabelRect(graph, *a, fs);
    float halfH = fs * 0.44f + style.atomMarginPt;
    float minX = box.minX - style.atomMarginPt * 0.4f;
    float maxX = box.maxX + style.atomMarginPt * 0.4f;
    float minY = anchor.stackedHydrogenSide != 0 ? box.minY - style.atomMarginPt : a->pos.y - halfH;
    float maxY = anchor.stackedHydrogenSide != 0 ? box.maxY + style.atomMarginPt : a->pos.y + halfH;
    float tx = (outwardDir.x > 1e-4f) ? ((maxX - a->pos.x) / outwardDir.x)
             : ((outwardDir.x < -1e-4f) ? ((minX - a->pos.x) / outwardDir.x) : 1e9f);
    float ty = (outwardDir.y > 1e-4f) ? ((maxY - a->pos.y) / outwardDir.y)
             : ((outwardDir.y < -1e-4f) ? ((minY - a->pos.y) / outwardDir.y) : 1e9f);
    float tExit = std::max(0.0f, std::min(tx, ty));
    return std::min(tExit, bondLen * 0.44f);
}

void emitSingleBondPrimitives(const ChemGraph& graph,
                              const StyleSheet& style,
                              uint32_t bid,
                              float minDepthZ,
                              float maxDepthZ,
                              std::vector<SdfInstance>& localOut) {
    const Bond* b = graph.findBond(bid);
    if (!b) return;
    const Atom* a0 = graph.findAtom(b->atomA);
    const Atom* a1 = graph.findAtom(b->atomB);
    if (!a0 || !a1) return;

    Vec2 diff = a1->pos - a0->pos;
    float len = diff.length();
    if (len < 0.25f) return;
    Vec2 dir = diff / len;

    float clip0 = computeDirectionalAtomClip(graph, b->atomA, dir, style, len);
    float clip1 = computeDirectionalAtomClip(graph, b->atomB, dir * -1.0f, style, len);

    float lw = b->customLineWidthPt.value_or(style.lineWidthPt);
    ColorRGBA col = b->customColor.value_or(style.defaultInkColor);
    bool shadeOn = (a0->depthShade3D || a1->depthShade3D);
    if (shadeOn && (maxDepthZ - minDepthZ) >= 1.0f) {
        float zMid = 0.5f * (a0->posZ + a1->posZ);
        float tZ = std::clamp((zMid - minDepthZ) / (maxDepthZ - minDepthZ), 0.0f, 1.0f);
        lw *= (0.82f + 0.32f * tZ);
        float vis = 0.34f + 0.66f * tZ;
        col = {1.0f * (1.0f - vis) + col.r * vis,
               1.0f * (1.0f - vis) + col.g * vis,
               1.0f * (1.0f - vis) + col.b * vis,
               col.a};
    }
    float dSide = (b->order == BondOrder::Double || b->stereo == BondStereo::PartialDouble || b->stereo == BondStereo::BoldAndThinDouble)
        ? graph.computeDoubleBondSide(b->id)
        : 0.0f;
    float dblOff = style.doubleBondOffsetPt();

    Vec2 s0 = a0->pos + dir * clip0;
    Vec2 s1 = a1->pos - dir * clip1;

    // Adjust the single-bond endpoint at centered double bonds before splitting the stroke at crossings.
    if (b->order == BondOrder::Single && b->stereo == BondStereo::Plain) {
        if (clip0 < 0.05f) s0 = graph.adjustSingleBondEndpointForCenteredDouble(b->id, b->atomA, s0, dblOff);
        if (clip1 < 0.05f) s1 = graph.adjustSingleBondEndpointForCenteredDouble(b->id, b->atomB, s1, dblOff);
        auto subSegs = graph.computeBondVisibleSegmentsWithCrossingGaps(b->id, s0, s1, 3.1f);
        for (const auto& [pA, pB] : subSegs) {
            localOut.push_back(SdfInstance::makeSegment(pA, pB, lw * 0.5f, col));
        }
        return;
    }
    if (b->hasSolidWideStroke()) {
        const auto shape = graph.solidBondGeometry(*b, style, clip0, clip1, lw);
        for (const auto& strip : shape.strips)
            localOut.push_back(SdfInstance::makeTaperedWedge(strip.a, strip.b, strip.halfA, strip.halfB, col));
        for (const auto& join : shape.joins) {
            Vec2 center{};
            for (Vec2 v : join) center += v;
            center = center / float(join.size());
            for (size_t i = 0; i < join.size(); ++i)
                localOut.push_back(SdfInstance::makeTriangle(center, join[i], join[(i + 1) % join.size()], col, true));
        }
        for (const auto& [a, z] : shape.companion)
            localOut.push_back(SdfInstance::makeSegment(a, z, lw * 0.5f, col));
        return;
    }

    if (b->order == BondOrder::Double && b->stereo == BondStereo::Plain) {
        auto emitClippedLine = [&](Vec2 l0, Vec2 l1) {
            auto subSegs = graph.computeBondVisibleSegmentsWithCrossingGaps(b->id, l0, l1, 3.2f);
            for (const auto& [pA, pB] : subSegs) {
                localOut.push_back(SdfInstance::makeSegment(pA, pB, lw * 0.5f, col));
            }
        };
        if (std::abs(dSide) < 0.1f) {
            Vec2 pPlus0, pPlus1, pMinus0, pMinus1;
            graph.computeCenteredDoubleBondEndpoints(b->id, a0->pos, a1->pos, clip0, clip1, dblOff,
                                                     pPlus0, pPlus1, pMinus0, pMinus1);
            emitClippedLine(pPlus0, pPlus1);
            emitClippedLine(pMinus0, pMinus1);
        } else {
            emitClippedLine(s0, s1);
            Vec2 shift = dir.perp() * (dblOff * dSide);
            float trim0 = (clip0 > 0.1f) ? 0.0f : dblOff * 0.85f;
            float trim1 = (clip1 > 0.1f) ? 0.0f : dblOff * 0.85f;
            emitClippedLine(s0 + dir * trim0 + shift, s1 - dir * trim1 + shift);
        }
        return;
    }

    emitBondGeometry(s0, s1, b->order, b->stereo, dSide, clip0, clip1, lw, style, col, localOut);
}

} // namespace

BatchBuildStats SceneBatchBuilder::buildInstances(const ChemGraph& graph,
                                                  const SpatialIndex& spatialIndex,
                                                  const StyleSheet& style,
                                                  const PageGrid& pages,
                                                  const SdfGlyphAtlas& atlas,
                                                  const Rect2D& visibleViewportPt,
                                                  const CanvasOverlayState& overlay,
                                                  uint64_t vramCapBytes,
                                                  std::vector<SdfInstance>& outInstances,
                                                  std::vector<GpuImageDrawItem>* outImages) {
    BatchBuildStats stats{};
    outInstances.clear();
    if (outImages) outImages->clear();
    atlas.beginFrame();

    uint64_t atlasBytes = atlas.vramBytes();
    uint64_t availBytes = (vramCapBytes > atlasBytes + 65536ULL) ? (vramCapBytes - atlasBytes) : 65536ULL;
    size_t maxInstances = static_cast<size_t>(availBytes / sizeof(SdfInstance));

    // 1. Multi-page sheet background & margins
    ColorRGBA shadowCol{0.08f, 0.11f, 0.16f, 0.14f};
    ColorRGBA paperCol{1.0f, 1.0f, 1.0f, 1.0f};
    ColorRGBA pageBorderCol = ColorRGBA::fromHex(0xCBD5E1, 0.95f);
    ColorRGBA marginCol = ColorRGBA::fromHex(0xE2E8F0, 0.75f);
    ColorRGBA pageLabelCol = ColorRGBA::fromHex(0x94A3B8, 0.85f);

    Rect2D totalRect = pages.totalDocumentRect();
    if (visibleViewportPt.intersects(totalRect.expanded(20.0f))) {
        if (outInstances.size() < maxInstances) {
            outInstances.push_back(SdfInstance::makeRoundedBox(
                {totalRect.minX + 5.0f, totalRect.minY + 6.0f},
                {totalRect.maxX + 5.0f, totalRect.maxY + 6.0f},
                3.0f, -1.0f, 0.0f, shadowCol));
        }
        if (outInstances.size() < maxInstances) {
            outInstances.push_back(SdfInstance::makeRoundedBox(
                {totalRect.minX, totalRect.minY},
                {totalRect.maxX, totalRect.maxY},
                2.0f, -1.0f, 0.0f, paperCol));
        }
    }

    for (uint32_t r = 0; r < pages.rows() && outInstances.size() < maxInstances; ++r) {
        for (uint32_t c = 0; c < pages.cols() && outInstances.size() < maxInstances; ++c) {
            Rect2D pr = pages.pageRect(r, c);
            if (!visibleViewportPt.intersects(pr)) continue;
            outInstances.push_back(SdfInstance::makeRoundedBox(
                {pr.minX, pr.minY}, {pr.maxX, pr.maxY}, 0.0f, 0.45f, 0.0f, pageBorderCol));
            Rect2D mr = pages.pageInnerMarginRect(r, c);
            if (outInstances.size() < maxInstances) {
                outInstances.push_back(SdfInstance::makeRoundedBox(
                    {mr.minX, mr.minY}, {mr.maxX, mr.maxY}, 0.0f, 0.30f, 8.0f, marginCol));
            }
            if (pages.rows() > 1 || pages.cols() > 1) {
                std::string badge = std::to_string(r + 1) + "," + std::to_string(c + 1);
                emitGlyphString(badge, {pr.maxX - 16.0f, pr.maxY - 12.0f}, 7.5f, pageLabelCol, atlas, maxInstances, outInstances);
            }
        }
    }
    stats.bgInstanceCount = outInstances.size();

    // 2. Seamless Colored Ring Fills
    for (const auto& rf : graph.ringFills()) {
        if (outInstances.size() >= maxInstances) break;
        if (!rf.atomIds.empty()) {
            if (const Atom* a0 = graph.findAtom(rf.atomIds[0])) {
                if (!visibleViewportPt.expanded(80.0f).contains(a0->pos)) continue;
            }
        }
        emitRingPolygonFan(graph, rf.atomIds, rf.color, maxInstances, outInstances, rf.style);
    }
    // Draw filled pen curves below the bond skeleton.
    for (const auto& cv : graph.curves()) {
        if (outInstances.size() >= maxInstances) break;
        if (cv.fill == FillStyle::None || cv.anchors.empty()) continue;
        Rect2D cb{cv.anchors[0].x, cv.anchors[0].y, cv.anchors[0].x, cv.anchors[0].y};
        for (const Vec2& p : cv.anchors) {
            cb.minX = std::min(cb.minX, p.x); cb.maxX = std::max(cb.maxX, p.x);
            cb.minY = std::min(cb.minY, p.y); cb.maxY = std::max(cb.maxY, p.y);
        }
        if (!visibleViewportPt.expanded(40.0f).intersects(cb)) continue;
        emitPenCurveFill(cv, maxInstances, outInstances);
    }
    if (!overlay.hoverRingAtoms.empty() && outInstances.size() < maxInstances) {
        emitRingPolygonFan(graph, overlay.hoverRingAtoms, overlay.hoverRingPreviewColor, maxInstances, outInstances);
    }

    // 3. Viewport Frustum Query
    ViewportQueryResult vis = spatialIndex.queryRect(
        graph, visibleViewportPt.expanded(style.fixedBondLengthPt * 2.5f),
        style.fontFamily, overlay.autoFormulaSubscript);
    size_t totalGraphPrims = graph.atoms().size() + graph.bonds().size() + graph.arrows().size() +
                             graph.curves().size() + graph.boxes().size() + graph.images().size();
    size_t visGraphPrims = vis.atomIds.size() + vis.bondIds.size() + vis.arrowIds.size() +
                           vis.curveIds.size() + vis.boxIds.size() + vis.imageIds.size();
    if (totalGraphPrims > visGraphPrims) {
        stats.culledPrimitives = static_cast<uint32_t>(totalGraphPrims - visGraphPrims);
    }

    if (outImages && !vis.imageIds.empty()) {
        outImages->reserve(vis.imageIds.size());
        for (uint32_t iid : vis.imageIds) {
            const CanvasImageAnnotation* im = graph.findImage(iid);
            if (!im || !im->isVisuallyDrawable()) continue;
            GpuImageDrawItem item;
            item.id = im->id;
            item.rect = im->rect;
            item.rotationRad = im->rotationDeg * (kPi / 180.0f);
            item.opacity = std::clamp(im->opacity, 0.0f, 1.0f);
            item.zOrder = im->zOrder;
            item.blob = im->blob;
            outImages->push_back(std::move(item));
        }
    }

    // 3b. Fluorescent Skeleton & Atom-Name Marker Highlights (seamless uniform glow underneath bonds & text!)
    float markerHalfW = std::max(3.2f, style.fixedBondLengthPt * 0.24f);
    for (uint32_t bid : vis.bondIds) {
        if (outInstances.size() >= maxInstances) break;
        const Bond* b = graph.findBond(bid);
        if (!b || !b->highlightColor.has_value()) continue;
        const Atom* a0 = graph.findAtom(b->atomA);
        const Atom* a1 = graph.findAtom(b->atomB);
        if (a0 && a1) {
            outInstances.push_back(SdfInstance::makeSegment(a0->pos, a1->pos, markerHalfW, opaquePastelOverWhite(*b->highlightColor)));
        }
    }
    for (uint32_t aid : vis.atomIds) {
        if (outInstances.size() >= maxInstances) break;
        const Atom* a = graph.findAtom(aid);
        if (!a || !a->highlightColor.has_value()) continue;
        ColorRGBA glow = opaquePastelOverWhite(*a->highlightColor);
        std::string lbl;
        if (graph.formatAtomLabel(aid, lbl) && !lbl.empty()) {
            float fs = (a->customFontSizePt > 1.0f) ? a->customFontSizePt : style.fontSizePt;
            Rect2D box = estimateAtomLabelRect(graph, *a, fs);
            float halfH = fs * 0.56f;
            outInstances.push_back(SdfInstance::makeRoundedBox(
                {box.minX - 1.5f, box.minY - fs * 0.04f},
                {box.maxX + 1.5f, box.maxY + fs * 0.04f},
                halfH, -1.0f, 0.0f, glow));
        } else {
            outInstances.push_back(SdfInstance::makeCircle(a->pos, markerHalfW * 1.05f, -1.0f, glow));
        }
    }

    // 3c. #38 Real-Time Valence Error Warning Red Halos (Canvas-only, never exported to PPT/SVG!)
    if (overlay.showValenceWarnings) {
        ColorRGBA warnFill = ColorRGBA::fromHex(0xFCA5A5, 0.36f);
        ColorRGBA warnRim  = ColorRGBA::fromHex(0xDC2626, 0.85f);
        for (uint32_t aid : vis.atomIds) {
            if (outInstances.size() + 2 > maxInstances) break;
            if (graph.hasValenceWarning(aid)) {
                if (const Atom* a = graph.findAtom(aid)) {
                    float r = style.fixedBondLengthPt * 0.38f;
                    outInstances.push_back(SdfInstance::makeRoundedBox({a->pos.x - r, a->pos.y - r}, {a->pos.x + r, a->pos.y + r}, 3.0f, -1.0f, 0.0f, warnFill));
                    outInstances.push_back(SdfInstance::makeRoundedBox({a->pos.x - r, a->pos.y - r}, {a->pos.x + r, a->pos.y + r}, 3.0f, 0.45f, 3.5f, warnRim));
                }
            }
        }
    }

    // 4. FrameBoxes, Brackets, Molecular Orbitals & TLC Plates
    ColorRGBA hoverHaloCol = ColorRGBA::fromHex(0xF59E0B, 0.38f);
    ColorRGBA selHaloCol = ColorRGBA::fromHex(0x3B82F6, 0.28f);

    for (uint32_t tlcid : vis.tlcPlateIds) {
        if (const TlcPlateAnnotation* tp = graph.findTlcPlate(tlcid)) {
            bool isSelectedOrHovered = overlay.sel.tlcPlates.count(tlcid) > 0 ||
                                       (overlay.hoverHit.kind == HitKind::TlcPlate && overlay.hoverHit.id == tlcid);
            if (overlay.sel.tlcPlates.count(tlcid) && outInstances.size() < maxInstances) {
                outInstances.push_back(SdfInstance::makeRoundedBox(
                    {tp->rect.minX - 2.0f, tp->rect.minY - 2.0f},
                    {tp->rect.maxX + 2.0f, tp->rect.maxY + 2.0f}, 2.5f, 1.2f, 0.0f, selHaloCol));
            }
            emitTlcPlateAnnotation(*tp, atlas, style.fontFamily, isSelectedOrHovered, maxInstances, outInstances);
            if (overlay.hoverHit.kind == HitKind::TlcPlate && overlay.hoverHit.id == tlcid &&
                overlay.hoverHit.subIndex >= 0 && overlay.hoverHit.subIndex < int(tp->spots.size()) &&
                outInstances.size() < maxInstances) {
                const auto& sp = tp->spots[size_t(overlay.hoverHit.subIndex)];
                int lanes = std::max(1, tp->numLanes);
                int li = std::clamp(sp.laneIndex, 0, lanes - 1);
                float sx = tp->rect.minX + tp->rect.width() * (float(li) + 0.5f) / float(lanes);
                float yB = tp->rect.minY + tp->rect.height() * tp->baselineRatio;
                float yF = tp->rect.minY + tp->rect.height() * tp->solventFrontRatio;
                float sy = yB - std::clamp(sp.rf, 0.0f, 1.0f) * (yB - yF);
                ColorRGBA spotHot = overlay.eraserHoverActive ? ColorRGBA::fromHex(0xEF4444, 0.85f) : ColorRGBA::fromHex(0x0284C7, 0.85f);
                outInstances.push_back(SdfInstance::makeCircle({sx, sy}, sp.radiusPt + 1.8f, 0.65f, spotHot));
            }
        }
    }

    for (uint32_t stid : vis.stoichiometryTableIds) {
        if (const StoichiometryTableAnnotation* st = graph.findStoichiometryTable(stid)) {
            if (overlay.sel.stoichiometryTables.count(stid) && outInstances.size() < maxInstances) {
                outInstances.push_back(SdfInstance::makeRoundedBox(
                    {st->rect.minX - 2.2f, st->rect.minY - 2.2f},
                    {st->rect.maxX + 2.2f, st->rect.maxY + 2.2f}, 2.0f, 1.2f, 0.0f, selHaloCol));
            } else if (overlay.hoverHit.kind == HitKind::StoichiometryTable && overlay.hoverHit.id == stid &&
                       outInstances.size() < maxInstances) {
                outInstances.push_back(SdfInstance::makeRoundedBox(
                    {st->rect.minX - 1.6f, st->rect.minY - 1.6f},
                    {st->rect.maxX + 1.6f, st->rect.maxY + 1.6f}, 1.5f, 0.85f, 0.0f, hoverHaloCol));
            }
            emitStoichiometryTableAnnotation(*st, atlas, style.fontFamily, maxInstances, outInstances);
        }
    }

    for (uint32_t obid : vis.orbitalIds) {
        if (const OrbitalAnnotation* ob = graph.findOrbital(obid)) {
            if (overlay.sel.orbitals.count(obid) && outInstances.size() < maxInstances) {
                outInstances.push_back(SdfInstance::makeCircle(ob->center, ob->lengthPt * 0.95f, 1.0f, selHaloCol));
            }
            emitOrbitalAnnotation(*ob, maxInstances, outInstances);
        }
    }

    auto emitBoxGeometry = [&](const FrameBox& bx, ColorRGBA strokeCol, bool isPreview) {
        float rx = (bx.shapeKind == BoxShapeKind::Rectangle) ? 0.0f : bx.cornerRadiusPt;
        bool isDash = (bx.visualStyle == BoxVisualStyle::Dashed || bx.pattern == StrokePattern::Dashed || bx.dashed);
        float dashPeriod = isDash ? 6.0f : ((bx.pattern == StrokePattern::Dotted) ? 2.5f : 0.0f);
        Vec2 ctr = bx.rect.center();
        Vec2 rad{std::max(0.5f, bx.rect.width() * 0.5f), std::max(0.5f, bx.rect.height() * 0.5f)};

        if (!isPreview) {
            if (bx.visualStyle == BoxVisualStyle::Shadowed && outInstances.size() + 2 <= maxInstances) {
                ColorRGBA dropCol{0.06f, 0.09f, 0.16f, 0.26f};
                if (bx.shapeKind == BoxShapeKind::Oval) {
                    outInstances.push_back(SdfInstance::makeEllipse(ctr + Vec2{3.2f, 3.2f}, rad, -1.0f, 0.0f, 0.0f, dropCol, false));
                    outInstances.push_back(SdfInstance::makeEllipse(ctr, rad, -1.0f, 0.0f, 0.0f, {1.0f, 1.0f, 1.0f, 1.0f}, false));
                } else {
                    outInstances.push_back(SdfInstance::makeRoundedBox(
                        {bx.rect.minX + 3.2f, bx.rect.minY + 3.2f}, {bx.rect.maxX + 3.2f, bx.rect.maxY + 3.2f}, rx, -1.0f, 0.0f, dropCol));
                    outInstances.push_back(SdfInstance::makeRoundedBox(
                        {bx.rect.minX, bx.rect.minY}, {bx.rect.maxX, bx.rect.maxY}, rx, -1.0f, 0.0f, {1.0f, 1.0f, 1.0f, 1.0f}));
                }
            } else if (bx.visualStyle == BoxVisualStyle::Shaded && outInstances.size() + 2 <= maxInstances) {
                ColorRGBA shadeTint = bx.borderColor;
                shadeTint.a = 0.72f;
                if (bx.shapeKind == BoxShapeKind::Oval) {
                    outInstances.push_back(SdfInstance::makeEllipse(ctr, rad, -1.0f, 0.0f, 0.0f, {1.0f, 1.0f, 1.0f, 1.0f}, false));
                    outInstances.push_back(SdfInstance::makeEllipse(ctr, rad, -1.0f, 0.0f, 0.0f, shadeTint, true));
                } else {
                    outInstances.push_back(SdfInstance::makeRoundedBox(
                        {bx.rect.minX, bx.rect.minY}, {bx.rect.maxX, bx.rect.maxY}, rx, -1.0f, 0.0f, {1.0f, 1.0f, 1.0f, 1.0f}));
                    outInstances.push_back(SdfInstance::makeRoundedBox(
                        {bx.rect.minX, bx.rect.minY}, {bx.rect.maxX, bx.rect.maxY}, rx, -1.0f, 0.0f, shadeTint, true));
                }
            } else if (bx.fillColor.has_value() && outInstances.size() < maxInstances) {
                if (bx.shapeKind == BoxShapeKind::Oval) {
                    outInstances.push_back(SdfInstance::makeEllipse(ctr, rad, -1.0f, 0.0f, 0.0f, *bx.fillColor, false));
                } else {
                    outInstances.push_back(SdfInstance::makeRoundedBox(
                        {bx.rect.minX, bx.rect.minY}, {bx.rect.maxX, bx.rect.maxY}, rx, -1.0f, 0.0f, *bx.fillColor));
                }
            }
        }

        if (outInstances.size() < maxInstances) {
            if (bx.shapeKind == BoxShapeKind::Oval) {
                outInstances.push_back(SdfInstance::makeEllipse(ctr, rad, bx.lineWidthPt * 0.5f, dashPeriod, 0.0f, strokeCol, false));
            } else {
                outInstances.push_back(SdfInstance::makeRoundedBox(
                    {bx.rect.minX, bx.rect.minY}, {bx.rect.maxX, bx.rect.maxY}, rx, bx.lineWidthPt * 0.5f, dashPeriod, strokeCol));
            }
        }
    };

    for (uint32_t bxid : vis.boxIds) {
        if (outInstances.size() >= maxInstances) break;
        const FrameBox* bx = graph.findBox(bxid);
        if (!bx) continue;
        emitBoxGeometry(*bx, bx->borderColor, false);

        bool boxActive = overlay.sel.boxes.count(bxid) ||
                         (overlay.hoverHit.kind == HitKind::BoxBorder && overlay.hoverHit.id == bxid);
        if (boxActive && outInstances.size() + 4 <= maxInstances) {
            ColorRGBA handleCol = ColorRGBA::fromHex(0x2563EB, 0.95f);
            outInstances.push_back(SdfInstance::makeCircle({bx->rect.minX, bx->rect.minY}, 1.7f, -1.0f, handleCol));
            outInstances.push_back(SdfInstance::makeCircle({bx->rect.maxX, bx->rect.minY}, 1.7f, -1.0f, handleCol));
            outInstances.push_back(SdfInstance::makeCircle({bx->rect.maxX, bx->rect.maxY}, 1.7f, -1.0f, handleCol));
            outInstances.push_back(SdfInstance::makeCircle({bx->rect.minX, bx->rect.maxY}, 1.7f, -1.0f, handleCol));
        }
    }

    for (uint32_t brid : vis.bracketIds) {
        if (const BracketAnnotation* br = graph.findBracket(brid)) {
            if ((overlay.sel.brackets.count(brid) ||
                 (overlay.hoverHit.kind == HitKind::Bracket && overlay.hoverHit.id == brid)) &&
                outInstances.size() + 4 <= maxInstances) {
                BracketContours halo = buildBracketContours(*br, 10);
                for (size_t i = 1; i < halo.leftPoly.size() && outInstances.size() < maxInstances; ++i) {
                    outInstances.push_back(SdfInstance::makeSegment(halo.leftPoly[i - 1], halo.leftPoly[i], 2.2f, selHaloCol));
                }
                for (size_t i = 1; i < halo.rightPoly.size() && outInstances.size() < maxInstances; ++i) {
                    outInstances.push_back(SdfInstance::makeSegment(halo.rightPoly[i - 1], halo.rightPoly[i], 2.2f, selHaloCol));
                }
            }
            emitBracket(*br, atlas, maxInstances, outInstances);
        }
    }

    // 5. Selection & Hover Highlights
    for (uint32_t aid : vis.atomIds) {
        if (outInstances.size() >= maxInstances) break;
        if (overlay.sel.atoms.count(aid)) {
            if (const Atom* a = graph.findAtom(aid)) {
                outInstances.push_back(SdfInstance::makeCircle(a->pos, style.fixedBondLengthPt * 0.28f, -1.0f, selHaloCol));
            }
        }
    }
    for (uint32_t bid : vis.bondIds) {
        if (outInstances.size() >= maxInstances) break;
        if (overlay.sel.bonds.count(bid)) {
            if (const Bond* b = graph.findBond(bid)) {
                const Atom* a0 = graph.findAtom(b->atomA);
                const Atom* a1 = graph.findAtom(b->atomB);
                if (a0 && a1) {
                    outInstances.push_back(SdfInstance::makeSegment(a0->pos, a1->pos, style.boldWidthPt * 1.45f, selHaloCol));
                }
            }
        }
    }

    ColorRGBA atomHotspotCol = overlay.eraserHoverActive
        ? ColorRGBA::fromHex(0xEF4444, 0.45f)
        : ColorRGBA::fromHex(0x0EA5E9, 0.36f);
    if (overlay.hoverHit.kind == HitKind::Atom && outInstances.size() < maxInstances) {
        if (const Atom* ha = graph.findAtom(overlay.hoverHit.id)) {
            outInstances.push_back(SdfInstance::makeCircle(ha->pos, style.fixedBondLengthPt * 0.30f, 0.65f, atomHotspotCol));
            if (overlay.showHoverSproutDot && outInstances.size() + 8 <= maxInstances) {
                ColorRGBA ringZoneCol = ColorRGBA::fromHex(0x38BDF8, 0.22f);
                outInstances.push_back(SdfInstance::makeCircle(ha->pos, style.fixedBondLengthPt, 0.28f, ringZoneCol));
                for (const Vec2& candPt : overlay.hoverCandidateDotsPt) {
                    if (outInstances.size() >= maxInstances) break;
                    outInstances.push_back(SdfInstance::makeCircle(candPt, 0.9f, -1.0f, ColorRGBA::fromHex(0x0284C7, 0.32f)));
                }
                ColorRGBA sproutLineCol = ColorRGBA::fromHex(0x10B981, 0.55f);
                ColorRGBA sproutDotCol = ColorRGBA::fromHex(0x10B981, 0.96f);
                emitBondGeometry(ha->pos, overlay.hoverSproutPosPt,
                                 overlay.rubberBondOrder, overlay.rubberBondStereo,
                                 1.0f, 0.0f, 0.0f, style.lineWidthPt, style, sproutLineCol, outInstances);
                if (outInstances.size() < maxInstances) {
                    outInstances.push_back(SdfInstance::makeCircle(overlay.hoverSproutPosPt, 1.55f, -1.0f, sproutDotCol));
                }
            }
        }
    } else if (overlay.hoverHit.kind == HitKind::Bond && outInstances.size() < maxInstances) {
        if (const Bond* hb = graph.findBond(overlay.hoverHit.id)) {
            const Atom* a0 = graph.findAtom(hb->atomA);
            const Atom* a1 = graph.findAtom(hb->atomB);
            if (a0 && a1) {
                outInstances.push_back(SdfInstance::makeSegment(a0->pos, a1->pos, style.boldWidthPt * 1.45f, atomHotspotCol));
            }
        }
    }

    // 6. Multi-Core Parallel Bond Geometry Tessellation + zLayer Front/Back Sorting + 3D Depth Shading + Newman Disc Occlusion!
    float minDepthZ = 1e9f, maxDepthZ = -1e9f;
    bool hasNewmanAtoms = false;
    for (const auto& a : graph.atoms()) {
        if (a.newmanRingRadiusPt > 0.1f) hasNewmanAtoms = true;
        if (a.depthShade3D) {
            minDepthZ = std::min(minDepthZ, a.posZ);
            maxDepthZ = std::max(maxDepthZ, a.posZ);
        }
    }

    bool hasLayeredBonds = false;
    for (uint32_t bid : vis.bondIds) {
        if (const Bond* b = graph.findBond(bid); b && b->zLayer != 0) { hasLayeredBonds = true; break; }
    }
    if (hasLayeredBonds) {
        std::stable_sort(vis.bondIds.begin(), vis.bondIds.end(), [&](uint32_t ba, uint32_t bb) {
            const Bond* pA = graph.findBond(ba);
            const Bond* pB = graph.findBond(bb);
            return (pA ? pA->zLayer : 0) < (pB ? pB->zLayer : 0);
        });
    }

    auto isNewmanBackBond = [&](const Bond* b) -> bool {
        if (!b || b->zLayer >= 0) return false;
        const Atom* a0 = graph.findAtom(b->atomA);
        const Atom* a1 = graph.findAtom(b->atomB);
        return (a0 && a0->newmanRingRadiusPt > 0.1f) || (a1 && a1->newmanRingRadiusPt > 0.1f);
    };

    if (!graph.symbols().empty()) {
        graph.ensureSymbolBindingCache();
    }
    if (vis.bondIds.size() > 96) {
        graph.ensureBondSpatialGrid();
    }

    auto& pool = ParallelExecutor::instance();
    if (!hasNewmanAtoms && vis.bondIds.size() > 384) {
        stats.cpuThreadsUsed = pool.workerCount();
        // `ParallelExecutor::parallelForRange` assigns contiguous index slices `0 .. numTasks - 1`
        // to `threadBuckets[0 .. numTasks - 1]`, so concatenating buckets in slice order strictly
        // preserves the back-to-front `zLayer` sort order established above!
        std::vector<std::vector<SdfInstance>> threadBuckets(pool.workerCount());
        pool.parallelForRange(vis.bondIds.size(), 384, [&](size_t bStart, size_t bEnd, size_t threadIdx) {
            auto& bucket = threadBuckets[threadIdx];
            bucket.reserve((bEnd - bStart) * 2);
            for (size_t i = bStart; i < bEnd; ++i) {
                emitSingleBondPrimitives(graph, style, vis.bondIds[i], minDepthZ, maxDepthZ, bucket);
            }
        });
        for (const auto& bucket : threadBuckets) {
            size_t spaceLeft = (maxInstances > outInstances.size()) ? (maxInstances - outInstances.size()) : 0;
            size_t toCopy = std::min(spaceLeft, bucket.size());
            if (toCopy < bucket.size()) stats.hitVramCap = true;
            outInstances.insert(outInstances.end(), bucket.begin(), bucket.begin() + static_cast<std::ptrdiff_t>(toCopy));
            if (outInstances.size() >= maxInstances) break;
        }
    } else {
        stats.cpuThreadsUsed = 1;
        // Pass 6a: Newman back bonds
        if (hasNewmanAtoms) {
            for (uint32_t bid : vis.bondIds) {
                if (outInstances.size() >= maxInstances) break;
                if (const Bond* b = graph.findBond(bid); isNewmanBackBond(b)) {
                    emitSingleBondPrimitives(graph, style, bid, minDepthZ, maxDepthZ, outInstances);
                }
            }
            for (uint32_t aid : vis.atomIds) {
                const Atom* a = graph.findAtom(aid);
                if (!a || a->newmanRingRadiusPt <= 0.1f || outInstances.size() + 2 > maxInstances) continue;
                outInstances.push_back(SdfInstance::makeCircle(a->pos, a->newmanRingRadiusPt, -1.0f, ColorRGBA::fromHex(0xFFFFFF, 1.0f)));
                outInstances.push_back(SdfInstance::makeCircle(a->pos, a->newmanRingRadiusPt, style.lineWidthPt * 0.5f, style.defaultInkColor));
            }
        }
        // Pass 6c: All remaining bonds sorted strictly back-to-front by zLayer!
        for (uint32_t bid : vis.bondIds) {
            if (outInstances.size() >= maxInstances) { stats.hitVramCap = true; break; }
            const Bond* b = graph.findBond(bid);
            if (b && (!hasNewmanAtoms || !isNewmanBackBond(b))) {
                emitSingleBondPrimitives(graph, style, bid, minDepthZ, maxDepthZ, outInstances);
            }
        }
    }

    // Delocalized Thiele Aromatic Inner Circles (Alt+K)
    for (const auto& aromRing : graph.findAromaticSixRings()) {
        if (outInstances.size() >= maxInstances) break;
        Vec2 sum{0.0f, 0.0f};
        for (uint32_t aid : aromRing) {
            if (const Atom* a = graph.findAtom(aid)) sum += a->pos;
        }
        Vec2 center = sum / 6.0f;
        if (!visibleViewportPt.expanded(40.0f).contains(center)) continue;
        const Atom* a0 = graph.findAtom(aromRing[0]);
        float rOuter = a0 ? distance(center, a0->pos) : style.fixedBondLengthPt;
        outInstances.push_back(SdfInstance::makeCircle(center, rOuter * 0.58f, style.lineWidthPt * 0.5f, style.defaultInkColor));
    }

    // 7. Pen Curves (Freehand & Spline Curves with Trimmed Start/End/Both Arrowheads!) + Control Anchors
    for (uint32_t cvid : vis.curveIds) {
        if (outInstances.size() >= maxInstances) break;
        const PenCurve* cv = graph.findCurve(cvid);
        if (!cv) continue;
        bool hovered = (overlay.hoverHit.kind == HitKind::Curve && overlay.hoverHit.id == cvid);
        bool selected = overlay.sel.curves.count(cvid) > 0;
        if (hovered || selected) {
            emitPenCurve(*cv, selected ? selHaloCol : hoverHaloCol, true, maxInstances, outInstances);
        }
        emitPenCurve(*cv, {}, false, maxInstances, outInstances);
        if (overlay.soleSelectedCurveId() == cvid) {
            for (size_t i = 0; i < cv->anchors.size() && outInstances.size() < maxInstances; ++i) {
                bool hotAnchor = (overlay.hoverHit.kind == HitKind::CurveAnchorPoint &&
                                  overlay.hoverHit.id == cvid && overlay.hoverHit.subIndex == int(i));
                ColorRGBA ac = hotAnchor ? ColorRGBA::fromHex(0xF59E0B, 0.98f) : ColorRGBA::fromHex(0x2563EB, 0.92f);
                outInstances.push_back(SdfInstance::makeCircle(cv->anchors[i], hotAnchor ? 2.1f : 1.65f, -1.0f, ac));
            }
            Vec2 bPts[4], bV0[4], bTips[4]; bool bVal[4];
            computeCurveHeadBarbHandles(*cv, bPts, bV0, bTips, bVal);
            for (int k = 0; k < 4 && outInstances.size() + 2 <= maxInstances; ++k) {
                if (!bVal[k]) continue;
                bool hotBarb = (overlay.hoverHit.kind == HitKind::ArrowHeadSizeHandle &&
                                overlay.hoverHit.id == cvid && overlay.hoverHit.subIndex == 10 + k);
                outInstances.push_back(SdfInstance::makeCircle(bPts[k], hotBarb ? 2.2f : 1.55f, -1.0f, ColorRGBA::fromHex(0xFFFFFF, 1.0f)));
                outInstances.push_back(SdfInstance::makeCircle(bPts[k], hotBarb ? 2.2f : 1.55f, 0.55f, ColorRGBA::fromHex(0x059669, 0.98f)));
            }
        }
    }

    // 8. Reaction, Arced, Block & Pusher Arrows + Interactive Emerald Barb-Wing Resize Handles!
    for (uint32_t arid : vis.arrowIds) {
        if (outInstances.size() >= maxInstances) { stats.hitVramCap = true; break; }
        const ReactionArrow* ar = graph.findArrow(arid);
        if (!ar) continue;
        bool isHovered = (overlay.hoverHit.kind == HitKind::Arrow && overlay.hoverHit.id == arid);
        bool isSelected = overlay.sel.arrows.count(arid) > 0;
        if (isHovered || isSelected) {
            emitReactionArrow(*ar, style, isSelected ? selHaloCol : atomHotspotCol, true, maxInstances, outInstances);
        }
        emitReactionArrow(*ar, style, {}, false, maxInstances, outInstances);

        if (overlay.soleSelectedArrowId() == arid && outInstances.size() + 10 <= maxInstances) {
            ColorRGBA guideCol = ColorRGBA::fromHex(0x6366F1, 0.55f);
            ColorRGBA anchorCol = ColorRGBA::fromHex(0x2563EB, 0.95f);
            ColorRGBA ctrlCol = ColorRGBA::fromHex(0xF59E0B, 0.95f);
            if (ar->kind != ArrowKind::CircularArc) {
                outInstances.push_back(SdfInstance::makeSegment(ar->p0, ar->p1, 0.25f, guideCol));
                outInstances.push_back(SdfInstance::makeSegment(ar->p3, ar->p2, 0.25f, guideCol));
                outInstances.push_back(SdfInstance::makeCircle(ar->p1, 1.7f, -1.0f, ctrlCol));
                outInstances.push_back(SdfInstance::makeCircle(ar->p2, 1.7f, -1.0f, ctrlCol));
            } else if (ar->arcAngleRad > 0.05f && distance(ar->p0, ar->p3) > 1e-2f) {
                Vec2 arcMid = ChemGraph::arrowAnchorMidpoint(*ar);
                bool hotMid = (overlay.hoverHit.kind == HitKind::ArrowControlPoint &&
                               overlay.hoverHit.id == arid && overlay.hoverHit.subIndex == 4);
                float rMid = hotMid ? 2.4f : 1.95f;
                outInstances.push_back(SdfInstance::makeCircle(arcMid, rMid, -1.0f, ColorRGBA::fromHex(0xFFFFFF, 1.0f)));
                outInstances.push_back(SdfInstance::makeCircle(arcMid, rMid, 0.65f, hotMid ? ColorRGBA::fromHex(0xD97706, 1.0f) : ctrlCol));
            }
            outInstances.push_back(SdfInstance::makeCircle(ar->p0, 1.8f, -1.0f, anchorCol));
            outInstances.push_back(SdfInstance::makeCircle(ar->p3, 1.8f, -1.0f, anchorCol));

            Vec2 bPts[4], bV0[4], bTips[4]; bool bVal[4];
            computeArrowHeadBarbHandles(*ar, style.lineWidthPt, bPts, bV0, bTips, bVal);
            for (int k = 0; k < 4 && outInstances.size() + 2 <= maxInstances; ++k) {
                if (!bVal[k]) continue;
                bool hotBarb = (overlay.hoverHit.kind == HitKind::ArrowHeadSizeHandle &&
                                overlay.hoverHit.id == arid && overlay.hoverHit.subIndex == k);
                outInstances.push_back(SdfInstance::makeCircle(bPts[k], hotBarb ? 2.2f : 1.55f, -1.0f, ColorRGBA::fromHex(0xFFFFFF, 1.0f)));
                outInstances.push_back(SdfInstance::makeCircle(bPts[k], hotBarb ? 2.2f : 1.55f, 0.55f, ColorRGBA::fromHex(0x059669, 0.98f)));
            }
        }
    }

    // 9. Chemical Symbols (⊕, ⊖, δ+, δ−, •, ••, •+, •−, ▬, *, ‡) & Rotatable Text Captions!
    for (uint32_t sid : vis.symbolIds) {
        if (const ChemSymbolAnnotation* s = graph.findSymbol(sid)) {
            if (overlay.sel.symbols.count(sid) && outInstances.size() < maxInstances) {
                float sc = std::clamp(s->sizePt / 9.5f, 0.35f, 5.5f);
                outInstances.push_back(SdfInstance::makeCircle(
                    s->pos, 4.8f * sc + 1.8f, 0.65f, ColorRGBA::fromHex(0x2563EB, 0.78f)));
            }
            emitChemSymbol(*s, atlas, style.fontFamily, maxInstances, outInstances);
        }
    }
    for (uint32_t cid : vis.captionIds) {
        if (const TextCaption* tc = graph.findCaption(cid)) {
            const std::string& capFont = tc->fontFamily.empty() ? style.fontFamily : tc->fontFamily;
            CaptionLayout capLay = layoutTextCaption(*tc, style.fontFamily, overlay.autoFormulaSubscript);
            Rect2D cb = capLay.boxRect;
            Vec2 capPivot = cb.center();
            const bool isCapSelected = overlay.sel.captions.count(cid) > 0;
            const bool isCapHovered = (overlay.hoverHit.kind == HitKind::Caption && overlay.hoverHit.id == cid);
            if ((isCapSelected || isCapHovered) && outInstances.size() < maxInstances) {
                ColorRGBA capHalo = (overlay.eraserHoverActive && isCapHovered)
                    ? ColorRGBA::fromHex(0xEF4444, 0.24f)
                    : ColorRGBA::fromHex(0x3B82F6, 0.14f);
                if (std::abs(tc->angleRad) > 1e-4f) {
                    outInstances.push_back(SdfInstance::makeEllipse(
                        capPivot, {cb.width() * 0.58f, cb.height() * 0.62f}, -1.0f, 0.0f, tc->angleRad, capHalo, false));
                } else {
                    outInstances.push_back(SdfInstance::makeRoundedBox(
                        {cb.minX, cb.minY}, {cb.maxX, cb.maxY}, 2.0f, -1.0f, 0.0f, capHalo));
                }
            }
            const bool constrainWrap = (tc->wrapWidthPt > 0.5f);
            for (const auto& ln : capLay.lines) {
                emitCaptionLayoutLine(ln, tc->pos.x, tc->fontSizePt, tc->color, atlas, maxInstances, outInstances,
                                      capFont, constrainWrap, tc->angleRad, capPivot);
            }
        }
    }

    // 10. Multi-Core Parallel Heteroatom Typography + Legacy Fallback (R)/(S)/(E)/(Z) Descriptors!
    if (vis.atomIds.size() > 512) {
        std::vector<std::vector<SdfInstance>> glyphBuckets(pool.workerCount());
        pool.parallelForRange(vis.atomIds.size(), 512, [&](size_t aStart, size_t aEnd, size_t threadIdx) {
            auto& bucket = glyphBuckets[threadIdx];
            for (size_t i = aStart; i < aEnd; ++i) {
                uint32_t aid = vis.atomIds[i];
                const Atom* a = graph.findAtom(aid);
                if (!a) continue;
                std::string label;
                ChemGraph::AtomAnchorLayout anchor;
                if (!graph.formatAtomLabel(aid, label, nullptr, &anchor)) continue;
                ColorRGBA col = a->customColor.value_or(
                    style.colorHeteroatoms ? elementInfo(a->atomicNumber).cpkColor : style.defaultInkColor);
                const std::string& afam = a->customFontFamily.empty() ? style.fontFamily : a->customFontFamily;
                float afs = (a->customFontSizePt > 1.0f) ? a->customFontSizePt : style.fontSizePt;
                bool aAutoSub = a->autoSubscriptOverride.value_or(overlay.autoFormulaSubscript);
                emitGlyphString(label, a->pos, afs, col, atlas, 10000000, bucket,
                                afam, a->bold, a->italic, a->scriptMode, aAutoSub, anchor);
            }
        });
        for (const auto& bucket : glyphBuckets) {
            size_t spaceLeft = (maxInstances > outInstances.size()) ? (maxInstances - outInstances.size()) : 0;
            size_t toCopy = std::min(spaceLeft, bucket.size());
            if (toCopy < bucket.size()) stats.hitVramCap = true;
            outInstances.insert(outInstances.end(), bucket.begin(), bucket.begin() + static_cast<std::ptrdiff_t>(toCopy));
            if (outInstances.size() >= maxInstances) break;
        }
    } else {
        for (uint32_t aid : vis.atomIds) {
            if (outInstances.size() >= maxInstances) { stats.hitVramCap = true; break; }
            const Atom* a = graph.findAtom(aid);
            if (!a) continue;
            if (a->nodeKind != SpecialNodeKind::StandardAtom && outInstances.size() < maxInstances) {
                outInstances.push_back(SdfInstance::makeCircle(a->pos, 1.35f, -1.0f, ColorRGBA::fromHex(0x64748B, 0.72f)));
            }
            if (a->atomMapNumber > 0 && outInstances.size() + 3 <= maxInstances) {
                std::string mapStr = std::to_string(a->atomMapNumber);
                float bw = 6.2f + 4.4f * float(mapStr.size());
                Vec2 bMin{a->pos.x + 3.2f, a->pos.y - 10.5f};
                Vec2 bMax{bMin.x + bw, bMin.y + 8.4f};
                outInstances.push_back(SdfInstance::makeRoundedBox(bMin, bMax, 1.6f, -1.0f, 0.0f, ColorRGBA::fromHex(0xF8FAFC, 0.94f)));
                outInstances.push_back(SdfInstance::makeRoundedBox(bMin, bMax, 1.6f, 0.30f, 0.0f, ColorRGBA::fromHex(0x475569, 0.90f)));
                emitGlyphString(mapStr, {(bMin.x + bMax.x) * 0.5f, (bMin.y + bMax.y) * 0.5f}, 6.6f,
                                ColorRGBA::fromHex(0x0F172A, 1.0f), atlas, maxInstances, outInstances,
                                style.fontFamily, true, false, TextScriptMode::Normal, false, {}, false);
            }
            std::string label;
            ChemGraph::AtomAnchorLayout anchor;
            if (graph.formatAtomLabel(aid, label, nullptr, &anchor)) {
                ColorRGBA col = a->customColor.value_or(
                    style.colorHeteroatoms ? elementInfo(a->atomicNumber).cpkColor : style.defaultInkColor);
                if (a->depthShade3D && (maxDepthZ - minDepthZ) >= 1.0f) {
                    float tZ = std::clamp((a->posZ - minDepthZ) / (maxDepthZ - minDepthZ), 0.0f, 1.0f);
                    float vis = 0.34f + 0.66f * tZ;
                    col = {1.0f * (1.0f - vis) + col.r * vis,
                           1.0f * (1.0f - vis) + col.g * vis,
                           1.0f * (1.0f - vis) + col.b * vis,
                           col.a};
                }
                const std::string& afam = a->customFontFamily.empty() ? style.fontFamily : a->customFontFamily;
                float afs = (a->customFontSizePt > 1.0f) ? a->customFontSizePt : style.fontSizePt;
                bool aAutoSub = a->autoSubscriptOverride.value_or(overlay.autoFormulaSubscript);
                emitGlyphString(label, a->pos, afs, col, atlas, maxInstances, outInstances,
                                afam, a->bold, a->italic, a->scriptMode, aAutoSub, anchor);
            }
        }
    }

    // Emit any legacy unmigrated stereoLabel strings uniformly regardless of atom count (>512 or <=512)
    {
        ColorRGBA cipCol = ColorRGBA::fromHex(0x0369A1, 1.0f);
        for (uint32_t aid : vis.atomIds) {
            if (outInstances.size() >= maxInstances) break;
            const Atom* a = graph.findAtom(aid);
            if (a && !a->hideAutoStereo && !a->stereoLabel.empty() && !graph.findStereoCaptionForAtom(aid)) {
                Vec2 openDir = graph.computeSproutDirection(aid);
                Vec2 descPos = a->pos + openDir * (style.fontSizePt * 0.92f);
                emitStereoDescriptor(a->stereoLabel, descPos, style.fontSizePt * 0.80f, cipCol, atlas, maxInstances, outInstances);
            }
        }
        for (uint32_t bid : vis.bondIds) {
            if (outInstances.size() >= maxInstances) break;
            const Bond* b = graph.findBond(bid);
            if (!b || b->hideAutoStereo || b->stereoLabel.empty() || graph.findStereoCaptionForBond(bid)) continue;
            const Atom* a0 = graph.findAtom(b->atomA);
            const Atom* a1 = graph.findAtom(b->atomB);
            if (a0 && a1) {
                Vec2 mid = (a0->pos + a1->pos) * 0.5f;
                Vec2 nrm = (a1->pos - a0->pos).normalized().perp();
                emitStereoDescriptor(b->stereoLabel, mid - nrm * (style.fontSizePt * 0.85f), style.fontSizePt * 0.78f, cipCol, atlas, maxInstances, outInstances);
            }
        }
    }

    stats.overlayStartInstance = outInstances.size();

    // 10b. Embedded Image Selection Outlines, 8 Resize/Stretch Handles, Top Rotation Handle & Interactive Crop Overlay
    for (uint32_t iid : vis.imageIds) {
        const bool isCroppingThis = (overlay.imageCropActive && overlay.cropImageId == iid);
        const bool isSelected = overlay.sel.images.count(iid) > 0 || isCroppingThis;
        const bool isHovered = (overlay.hoverHit.kind == HitKind::ImageBody && overlay.hoverHit.id == iid) ||
                               (overlay.hoverHit.kind == HitKind::ImageCorner && overlay.hoverHit.id == iid) ||
                               (overlay.hoverHit.kind == HitKind::ImageEdge && overlay.hoverHit.id == iid) ||
                               (overlay.hoverHit.kind == HitKind::ImageRotateHandle && overlay.hoverHit.id == iid);
        if (!isSelected && !isHovered) continue;
        const CanvasImageAnnotation* im = graph.findImage(iid);
        if (!im || !im->isVisuallyDrawable()) continue;

        Vec2 corners[4], edges[4], rotHandle{};
        computeImageHandlesWorld(*im, overlay.imageRotateHandleStemPt, corners, edges, rotHandle);

        if (isCroppingThis) {
            // Dimmed outline of the original image boundary + bold dark crop box & 8 L-bracket/bar crop handles
            const ColorRGBA origCol = ColorRGBA::fromHex(0x64748B, 0.55f);
            for (int e = 0; e < 4 && outInstances.size() < maxInstances; ++e) {
                outInstances.push_back(SdfInstance::makeSegment(corners[e], corners[(e + 1) % 4], 0.35f, origCol, false, 3.0f, 0.50f));
            }
            Vec2 cCorners[4], cEdges[4];
            computeImageCropHandlesWorld(*im, overlay.cropUvRect, cCorners, cEdges);

            // Translucent dark scrim over cropped-away margins using rotated thick segments (works at any rotation angle!)
            const float u0 = std::clamp(overlay.cropUvRect.minX, 0.0f, 1.0f);
            const float v0 = std::clamp(overlay.cropUvRect.minY, 0.0f, 1.0f);
            const float u1 = std::clamp(overlay.cropUvRect.maxX, u0, 1.0f);
            const float v1 = std::clamp(overlay.cropUvRect.maxY, v0, 1.0f);
            const Vec2 ctr = im->rect.center();
            const float rad = im->rotationDeg * (kPi / 180.0f);
            const bool rot = (std::abs(im->rotationDeg) >= 1e-3f);
            const float cs = rot ? std::cos(rad) : 1.0f;
            const float sn = rot ? std::sin(rad) : 0.0f;
            auto toW = [&](Vec2 lp) -> Vec2 {
                if (!rot) return lp;
                Vec2 d = lp - ctr;
                return {ctr.x + d.x * cs - d.y * sn, ctr.y + d.x * sn + d.y * cs};
            };
            const float rw = im->rect.width(), rh = im->rect.height();
            const ColorRGBA scrim = ColorRGBA::fromHex(0x0F172A, 0.48f);
            auto emitScrimStrip = [&](float x0, float y0, float x1, float y1) {
                const float w = x1 - x0, h = y1 - y0;
                if (w <= 1e-3f || h <= 1e-3f || outInstances.size() >= maxInstances) return;
                if (w >= h) {
                    const float ym = (y0 + y1) * 0.5f;
                    outInstances.push_back(SdfInstance::makeSegment(toW({x0, ym}), toW({x1, ym}), h * 0.5f, scrim, true));
                } else {
                    const float xm = (x0 + x1) * 0.5f;
                    outInstances.push_back(SdfInstance::makeSegment(toW({xm, y0}), toW({xm, y1}), w * 0.5f, scrim, true));
                }
            };
            const float lx0 = im->rect.minX + rw * u0, lx1 = im->rect.minX + rw * u1;
            const float ly0 = im->rect.minY + rh * v0, ly1 = im->rect.minY + rh * v1;
            emitScrimStrip(im->rect.minX, im->rect.minY, im->rect.maxX, ly0); // top band
            emitScrimStrip(im->rect.minX, ly1, im->rect.maxX, im->rect.maxY); // bottom band
            emitScrimStrip(im->rect.minX, ly0, lx0, ly1);                     // left middle band
            emitScrimStrip(lx1, ly0, im->rect.maxX, ly1);                     // right middle band

            const ColorRGBA cropBorder = ColorRGBA::fromHex(0xFFFFFF, 0.96f);
            const ColorRGBA cropDash = ColorRGBA::fromHex(0x0F172A, 0.88f);
            for (int e = 0; e < 4 && outInstances.size() + 2 <= maxInstances; ++e) {
                outInstances.push_back(SdfInstance::makeSegment(cCorners[e], cCorners[(e + 1) % 4], 0.55f, cropBorder));
                outInstances.push_back(SdfInstance::makeSegment(cCorners[e], cCorners[(e + 1) % 4], 0.35f, cropDash, false, 4.0f, 0.50f));
            }
            const ColorRGBA cFill = ColorRGBA::fromHex(0x0F172A, 0.95f);
            for (int hi = 0; hi < 8 && outInstances.size() + 2 <= maxInstances; ++hi) {
                const Vec2 pt = (hi < 4) ? cCorners[hi] : cEdges[hi - 4];
                const bool hot = (overlay.hoverCropHandle == hi);
                const float r = (hi < 4) ? (hot ? 2.5f : 2.0f) : (hot ? 2.2f : 1.75f);
                const ColorRGBA fill = hot ? ColorRGBA::fromHex(0xF59E0B, 0.95f) : cFill;
                const ColorRGBA rim = hot ? ColorRGBA::fromHex(0xF59E0B, 0.98f) : cropBorder;
                outInstances.push_back(SdfInstance::makeRoundedBox(
                    {pt.x - r, pt.y - r}, {pt.x + r, pt.y + r}, 0.5f, -1.0f, 0.0f, fill));
                outInstances.push_back(SdfInstance::makeRoundedBox(
                    {pt.x - r, pt.y - r}, {pt.x + r, pt.y + r}, 0.5f, 0.45f, 0.0f, rim));
            }
            continue;
        }

        const ColorRGBA edgeCol = (overlay.eraserHoverActive && isHovered)
            ? ColorRGBA::fromHex(0xEF4444, 0.90f)
            : (isSelected ? ColorRGBA::fromHex(0x2563EB, 0.85f) : ColorRGBA::fromHex(0x3B82F6, 0.55f));
        const float dashP = isSelected ? 4.5f : 3.5f;
        for (int e = 0; e < 4 && outInstances.size() < maxInstances; ++e) {
            outInstances.push_back(SdfInstance::makeSegment(corners[e], corners[(e + 1) % 4], 0.42f, edgeCol, false, dashP, 0.50f));
        }
        if (overlay.singleSelectedImageId() == iid && !overlay.hasSelectionFrame && outInstances.size() + 20 <= maxInstances) {
            const ColorRGBA cFill = ColorRGBA::fromHex(0xFFFFFF, 1.0f);
            // 4 corner resize handles
            for (int ci = 0; ci < 4; ++ci) {
                const bool hotCorner = (overlay.hoverHit.kind == HitKind::ImageCorner &&
                                        overlay.hoverHit.id == iid && overlay.hoverHit.subIndex == ci);
                const float r = hotCorner ? 2.4f : 1.9f;
                const ColorRGBA cRim = hotCorner ? ColorRGBA::fromHex(0xF59E0B, 0.98f) : ColorRGBA::fromHex(0x2563EB, 0.96f);
                outInstances.push_back(SdfInstance::makeRoundedBox(
                    {corners[ci].x - r, corners[ci].y - r}, {corners[ci].x + r, corners[ci].y + r},
                    0.6f, -1.0f, 0.0f, cFill));
                outInstances.push_back(SdfInstance::makeRoundedBox(
                    {corners[ci].x - r, corners[ci].y - r}, {corners[ci].x + r, corners[ci].y + r},
                    0.6f, 0.55f, 0.0f, cRim));
            }
            // 4 edge midpoint stretch handles
            for (int ei = 0; ei < 4; ++ei) {
                const bool hotEdge = (overlay.hoverHit.kind == HitKind::ImageEdge &&
                                      overlay.hoverHit.id == iid && overlay.hoverHit.subIndex == ei);
                const float r = hotEdge ? 2.1f : 1.65f;
                const ColorRGBA eRim = hotEdge ? ColorRGBA::fromHex(0xF59E0B, 0.98f) : ColorRGBA::fromHex(0x0284C7, 0.95f);
                outInstances.push_back(SdfInstance::makeRoundedBox(
                    {edges[ei].x - r, edges[ei].y - r}, {edges[ei].x + r, edges[ei].y + r},
                    0.5f, -1.0f, 0.0f, cFill));
                outInstances.push_back(SdfInstance::makeRoundedBox(
                    {edges[ei].x - r, edges[ei].y - r}, {edges[ei].x + r, edges[ei].y + r},
                    0.5f, 0.50f, 0.0f, eRim));
            }
            // Top stem + circular rotation handle
            const bool hotRot = (overlay.hoverHit.kind == HitKind::ImageRotateHandle && overlay.hoverHit.id == iid);
            const ColorRGBA rotRim = hotRot ? ColorRGBA::fromHex(0xF59E0B, 1.0f) : ColorRGBA::fromHex(0x2563EB, 0.96f);
            outInstances.push_back(SdfInstance::makeSegment(edges[0], rotHandle, 0.35f, edgeCol));
            const float rr = hotRot ? 3.0f : 2.5f;
            outInstances.push_back(SdfInstance::makeCircle(rotHandle, rr, -1.0f, cFill));
            outInstances.push_back(SdfInstance::makeCircle(rotHandle, rr, 0.65f, rotRim));
        }
    }

    // 10c. Sole-Selected Text Caption Reflow Box + 8 Stretch/Reflow Handles + Top Rotation Handle
    if (const uint32_t soleCid = overlay.soleSelectedCaptionId();
        soleCid != 0 && !overlay.hasSelectionFrame && outInstances.size() + 26 <= maxInstances) {
        if (const TextCaption* tc = graph.findCaption(soleCid)) {
            Vec2 corners[4], edges[4], rotHandle{};
            computeCaptionHandlesWorld(*tc, overlay.imageRotateHandleStemPt, corners, edges, rotHandle,
                                       style.fontFamily, overlay.autoFormulaSubscript);
            const ColorRGBA edgeCol = ColorRGBA::fromHex(0x2563EB, 0.85f);
            for (int e = 0; e < 4; ++e) {
                outInstances.push_back(SdfInstance::makeSegment(corners[e], corners[(e + 1) % 4], 0.40f, edgeCol, false, 4.2f, 0.50f));
            }
            const ColorRGBA cFill = ColorRGBA::fromHex(0xFFFFFF, 1.0f);
            for (int ci = 0; ci < 4; ++ci) {
                const bool hotC = (overlay.hoverHit.kind == HitKind::CaptionCorner &&
                                   overlay.hoverHit.id == soleCid && overlay.hoverHit.subIndex == ci);
                const float r = hotC ? 2.3f : 1.85f;
                const ColorRGBA rim = hotC ? ColorRGBA::fromHex(0xF59E0B, 0.98f) : ColorRGBA::fromHex(0x2563EB, 0.96f);
                outInstances.push_back(SdfInstance::makeRoundedBox({corners[ci].x - r, corners[ci].y - r}, {corners[ci].x + r, corners[ci].y + r}, 0.5f, -1.0f, 0.0f, cFill));
                outInstances.push_back(SdfInstance::makeRoundedBox({corners[ci].x - r, corners[ci].y - r}, {corners[ci].x + r, corners[ci].y + r}, 0.5f, 0.52f, 0.0f, rim));
            }
            for (int ei = 0; ei < 4; ++ei) {
                const bool hotE = (overlay.hoverHit.kind == HitKind::CaptionEdge &&
                                   overlay.hoverHit.id == soleCid && overlay.hoverHit.subIndex == ei);
                const float r = hotE ? 2.0f : 1.55f;
                const ColorRGBA rim = hotE ? ColorRGBA::fromHex(0xF59E0B, 0.98f) : ColorRGBA::fromHex(0x0284C7, 0.95f);
                outInstances.push_back(SdfInstance::makeRoundedBox({edges[ei].x - r, edges[ei].y - r}, {edges[ei].x + r, edges[ei].y + r}, 0.45f, -1.0f, 0.0f, cFill));
                outInstances.push_back(SdfInstance::makeRoundedBox({edges[ei].x - r, edges[ei].y - r}, {edges[ei].x + r, edges[ei].y + r}, 0.45f, 0.48f, 0.0f, rim));
            }
            const bool hotR = (overlay.hoverHit.kind == HitKind::CaptionRotateHandle && overlay.hoverHit.id == soleCid);
            const ColorRGBA rotRim = hotR ? ColorRGBA::fromHex(0xF59E0B, 1.0f) : ColorRGBA::fromHex(0x0284C7, 0.98f);
            outInstances.push_back(SdfInstance::makeSegment(edges[0], rotHandle, 0.35f, edgeCol));
            const float rr = hotR ? 2.85f : 2.35f;
            outInstances.push_back(SdfInstance::makeCircle(rotHandle, rr, -1.0f, cFill));
            outInstances.push_back(SdfInstance::makeCircle(rotHandle, rr, 0.62f, rotRim));
        }
    }

    // 10d. Element-Aware Symbol Target Highlight on Multi-Element Atom Labels (e.g. 'I' in 'HI3')
    if (overlay.hoverElementTargetActive && overlay.hoverElementTargetRectPt.isValid() && outInstances.size() + 2 <= maxInstances) {
        const Rect2D er = overlay.hoverElementTargetRectPt.expanded(1.2f);
        outInstances.push_back(SdfInstance::makeRoundedBox(
            {er.minX, er.minY}, {er.maxX, er.maxY}, 1.4f, -1.0f, 0.0f, ColorRGBA::fromHex(0x0EA5E9, 0.16f)));
        outInstances.push_back(SdfInstance::makeRoundedBox(
            {er.minX, er.minY}, {er.maxX, er.maxY}, 1.4f, 0.45f, 0.0f, ColorRGBA::fromHex(0x0284C7, 0.88f)));
    }

    // 11. Selection Bounding Frame + 4 Corner Resize Handles + Top Rotation Handle + Draggable Hinge Pivot (⊕)!
    if (overlay.hasSelectionFrame && outInstances.size() + 16 <= maxInstances) {
        const Rect2D& sf = overlay.selectionFrameRectPt;
        ColorRGBA frameCol = ColorRGBA::fromHex(0x2563EB, 0.72f);
        ColorRGBA cornerFill = ColorRGBA::fromHex(0xFFFFFF, 1.0f);
        ColorRGBA cornerRim  = ColorRGBA::fromHex(0x2563EB, 0.95f);
        outInstances.push_back(SdfInstance::makeRoundedBox(
            {sf.minX, sf.minY}, {sf.maxX, sf.maxY}, 2.0f, 0.35f, 5.0f, frameCol));

        // 4 Corner Proportional Scale Handles (works on Symbols ⊕, Orbitals, Captions, TLC Plates & Molecules!)
        const Vec2 corners[4] = {{sf.minX, sf.minY}, {sf.maxX, sf.minY}, {sf.maxX, sf.maxY}, {sf.minX, sf.maxY}};
        for (Vec2 cp : corners) {
            outInstances.push_back(SdfInstance::makeRoundedBox(
                {cp.x - 1.8f, cp.y - 1.8f}, {cp.x + 1.8f, cp.y + 1.8f}, 0.5f, -1.0f, 0.0f, cornerFill));
            outInstances.push_back(SdfInstance::makeRoundedBox(
                {cp.x - 1.8f, cp.y - 1.8f}, {cp.x + 1.8f, cp.y + 1.8f}, 0.5f, 0.50f, 0.0f, cornerRim));
        }

        if (overlay.selectionIsRotatable()) {
            Vec2 topMid{(sf.minX + sf.maxX) * 0.5f, sf.minY};
            outInstances.push_back(SdfInstance::makeSegment(topMid, overlay.rotationHandlePt, 0.35f, frameCol));
            outInstances.push_back(SdfInstance::makeCircle(overlay.rotationHandlePt, 2.3f, -1.0f, ColorRGBA::fromHex(0xFFFFFF, 1.0f)));
            outInstances.push_back(SdfInstance::makeCircle(overlay.rotationHandlePt, 2.3f, 0.58f, ColorRGBA::fromHex(0x0284C7, 0.98f)));

            if (!overlay.sel.atoms.empty()) {
                ColorRGBA pivCol = overlay.customRotationPivotSet
                    ? ColorRGBA::fromHex(0xD97706, 0.95f)
                    : ColorRGBA::fromHex(0x0284C7, 0.88f);
                Vec2 pv = overlay.rotationPivotPt;
                outInstances.push_back(SdfInstance::makeCircle(pv, 2.2f, 0.42f, pivCol));
                outInstances.push_back(SdfInstance::makeSegment({pv.x - 3.1f, pv.y}, {pv.x + 3.1f, pv.y}, 0.32f, pivCol));
                outInstances.push_back(SdfInstance::makeSegment({pv.x, pv.y - 3.1f}, {pv.x, pv.y + 3.1f}, 0.32f, pivCol));
            }
        }
    }

    // 11b. Live 3-Atom Bond Angle (∠ABC) Arc + Degree Badge!
    if (overlay.hasAngleOverlay && outInstances.size() + 20 <= maxInstances) {
        Vec2 vA = (overlay.angleArmAPt - overlay.angleVertexPt).normalized();
        Vec2 vC = (overlay.angleArmCPt - overlay.angleVertexPt).normalized();
        float a0 = std::atan2(vA.y, vA.x);
        float a1 = std::atan2(vC.y, vC.x);
        float diff = a1 - a0;
        while (diff > kPi) diff -= 2.0f * kPi;
        while (diff < -kPi) diff += 2.0f * kPi;
        float arcR = std::max(7.0f, style.fixedBondLengthPt * 0.52f);
        ColorRGBA arcCol = ColorRGBA::fromHex(0x059669, 0.90f);
        Vec2 prev = overlay.angleVertexPt + Vec2{std::cos(a0), std::sin(a0)} * arcR;
        for (int s = 1; s <= 12; ++s) {
            float ang = a0 + diff * (float(s) / 12.0f);
            Vec2 cur = overlay.angleVertexPt + Vec2{std::cos(ang), std::sin(ang)} * arcR;
            outInstances.push_back(SdfInstance::makeSegment(prev, cur, 0.38f, arcCol));
            prev = cur;
        }
        float midAng = a0 + diff * 0.5f;
        Vec2 badgeCenter = overlay.angleVertexPt + Vec2{std::cos(midAng), std::sin(midAng)} * (arcR + 8.5f);
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(1) << overlay.angleDeg << "°";
        outInstances.push_back(SdfInstance::makeRoundedBox(
            {badgeCenter.x - 13.5f, badgeCenter.y - 5.2f}, {badgeCenter.x + 13.5f, badgeCenter.y + 5.2f},
            2.5f, -1.0f, 0.0f, ColorRGBA::fromHex(0xECFDF5, 0.95f)));
        outInstances.push_back(SdfInstance::makeRoundedBox(
            {badgeCenter.x - 13.5f, badgeCenter.y - 5.2f}, {badgeCenter.x + 13.5f, badgeCenter.y + 5.2f},
            2.5f, 0.35f, 0.0f, arcCol));
        emitGlyphString(oss.str(), badgeCenter, 7.2f, ColorRGBA::fromHex(0x065F46, 1.0f), atlas, maxInstances, outInstances,
                        style.fontFamily, true, false, TextScriptMode::Normal, false, {}, false);
    }

    // 12. Live Previews (Bond, Acyclic Chain C1..C32, Orbital, TLC, Slash, Arrow, Curve, Box, Bracket)
    ColorRGBA previewCol = ColorRGBA::fromHex(0x0284C7, 0.88f);
    if (overlay.hasRubberBandLine && outInstances.size() + 4 <= maxInstances) {
        emitBondGeometry(overlay.rubberStartPt, overlay.rubberEndPt,
                         overlay.rubberBondOrder, overlay.rubberBondStereo,
                         1.0f, 0.0f, 0.0f, style.lineWidthPt, style, previewCol, outInstances);
        outInstances.push_back(SdfInstance::makeCircle(overlay.rubberEndPt, 1.4f, -1.0f, previewCol));
    }
    if (overlay.hasPreviewChain && overlay.previewChainPts.size() >= 2) {
        for (size_t i = 1; i < overlay.previewChainPts.size() && outInstances.size() < maxInstances; ++i) {
            outInstances.push_back(SdfInstance::makeSegment(
                overlay.previewChainPts[i - 1], overlay.previewChainPts[i], style.lineWidthPt * 0.55f, previewCol));
            outInstances.push_back(SdfInstance::makeCircle(overlay.previewChainPts[i], 1.25f, -1.0f, previewCol));
        }
        std::string badge = "C" + std::to_string(overlay.previewChainPts.size());
        Vec2 tip = overlay.previewChainPts.back() + Vec2{10.0f, -8.0f};
        outInstances.push_back(SdfInstance::makeRoundedBox({tip.x - 9.5f, tip.y - 5.5f}, {tip.x + 9.5f, tip.y + 5.5f}, 3.0f, -1.0f, 0.0f, ColorRGBA::fromHex(0x0284C7, 0.92f)));
        emitGlyphString(badge, tip, 8.2f, ColorRGBA::fromHex(0xFFFFFF, 1.0f), atlas, maxInstances, outInstances);
    }
    if (overlay.hasPreviewSlash && outInstances.size() < maxInstances) {
        outInstances.push_back(SdfInstance::makeSegment(
            overlay.slashStartPt, overlay.slashEndPt, 0.55f, ColorRGBA::fromHex(0xDC2626, 0.90f), false, 4.0f, 0.30f));
    }
    if (overlay.hasPreviewOrbital && outInstances.size() < maxInstances) {
        emitOrbitalAnnotation(overlay.previewOrbital, maxInstances, outInstances);
    }
    if (overlay.hasPreviewTlc && outInstances.size() < maxInstances) {
        emitTlcPlateAnnotation(overlay.previewTlc, atlas, style.fontFamily, false, maxInstances, outInstances);
    }
    if (overlay.hasPreviewArrow && outInstances.size() < maxInstances) {
        emitReactionArrow(overlay.previewArrow, style, previewCol, true, maxInstances, outInstances);
    }
    if (overlay.hasPreviewCurve && outInstances.size() < maxInstances) {
        emitPenCurve(overlay.previewCurve, previewCol, true, maxInstances, outInstances);
    }
    if (overlay.hasPreviewBox && outInstances.size() < maxInstances) {
        emitBoxGeometry(overlay.previewBox, previewCol, true);
    }
    if (overlay.hasPreviewTemplate && !overlay.previewTemplateGraph.atoms().empty()) {
        ColorRGBA ghostCol = ColorRGBA::fromHex(0x0284C7, 0.62f);
        for (const auto& tb : overlay.previewTemplateGraph.bonds()) {
            if (outInstances.size() >= maxInstances) break;
            const Atom* ta0 = overlay.previewTemplateGraph.findAtom(tb.atomA);
            const Atom* ta1 = overlay.previewTemplateGraph.findAtom(tb.atomB);
            if (ta0 && ta1) {
                emitBondGeometry(ta0->pos, ta1->pos, tb.order, tb.stereo, 1.0f, 0.0f, 0.0f, style.lineWidthPt, style, ghostCol, outInstances);
            }
        }
        for (const auto& ta : overlay.previewTemplateGraph.atoms()) {
            if (outInstances.size() >= maxInstances) break;
            outInstances.push_back(SdfInstance::makeCircle(ta.pos, 1.3f, -1.0f, ghostCol));
        }
    }
    if (overlay.hasPreviewBracket && outInstances.size() < maxInstances) {
        emitBracket(overlay.previewBracket, atlas, maxInstances, outInstances);
    }
    if (overlay.hasMarqueeBox && outInstances.size() + 2 <= maxInstances) {
        outInstances.push_back(SdfInstance::makeRoundedBox(
            {overlay.marqueeRectPt.minX, overlay.marqueeRectPt.minY},
            {overlay.marqueeRectPt.maxX, overlay.marqueeRectPt.maxY},
            1.0f, -1.0f, 0.0f, ColorRGBA::fromHex(0x3B82F6, 0.08f)));
        outInstances.push_back(SdfInstance::makeRoundedBox(
            {overlay.marqueeRectPt.minX, overlay.marqueeRectPt.minY},
            {overlay.marqueeRectPt.maxX, overlay.marqueeRectPt.maxY},
            1.0f, 0.35f, 5.0f, ColorRGBA::fromHex(0x2563EB, 0.82f)));
    }
    if (overlay.hasLassoCurve && overlay.lassoPointsPt.size() >= 2) {
        ColorRGBA lassoStroke = ColorRGBA::fromHex(0x0284C7, 0.85f);
        ColorRGBA lassoClose = ColorRGBA::fromHex(0x0284C7, 0.38f);
        for (size_t i = 1; i < overlay.lassoPointsPt.size() && outInstances.size() < maxInstances; ++i) {
            outInstances.push_back(SdfInstance::makeSegment(
                overlay.lassoPointsPt[i - 1], overlay.lassoPointsPt[i], 0.42f, lassoStroke));
        }
        if (overlay.lassoPointsPt.size() >= 3 && outInstances.size() < maxInstances) {
            outInstances.push_back(SdfInstance::makeSegment(
                overlay.lassoPointsPt.back(), overlay.lassoPointsPt.front(), 0.32f, lassoClose, false, 4.0f));
        }
    }

    ColorRGBA snapGuideCol = ColorRGBA::fromHex(0xEC4899, 0.65f);
    if (overlay.snapGuideXActive && outInstances.size() < maxInstances) {
        outInstances.push_back(SdfInstance::makeSegment(
            {overlay.snapGuideX, visibleViewportPt.minY},
            {overlay.snapGuideX, visibleViewportPt.maxY},
            0.28f, snapGuideCol));
    }
    if (overlay.snapGuideYActive && outInstances.size() < maxInstances) {
        outInstances.push_back(SdfInstance::makeSegment(
            {visibleViewportPt.minX, overlay.snapGuideY},
            {visibleViewportPt.maxX, overlay.snapGuideY},
            0.28f, snapGuideCol));
    }

    stats.emittedInstances = static_cast<uint32_t>(outInstances.size());
    return stats;
}

} // namespace xdc
