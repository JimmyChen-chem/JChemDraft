// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "IoOpenBabel.hpp"
#include "CdxmlCompat.hpp"
#include "ClipboardCodec.hpp"
#include "IupacNomenclature.hpp"
#include "SpatialIndex.hpp"
#include "Stoichiometry.hpp"
#include "../gpu/SdfGlyphAtlas.hpp"

#include <QBuffer>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QFontMetricsF>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPageLayout>
#include <QPageSize>
#include <QPaintDevice>
#include <QPaintEngine>
#include <QPainter>
#include <QPainterPath>
#include <QPainterPathStroker>
#include <QPdfWriter>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRadialGradient>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <queue>
#include <sstream>
#include <unordered_map>
#include <zlib.h>

namespace xdc {

namespace {

QColor toQColor(const ColorRGBA& c) {
    return QColor::fromRgbF(
        std::clamp(c.r, 0.0f, 1.0f),
        std::clamp(c.g, 0.0f, 1.0f),
        std::clamp(c.b, 0.0f, 1.0f),
        std::clamp(c.a, 0.0f, 1.0f));
}

ColorRGBA blendOverWhite(const ColorRGBA& c) {
    float a = std::clamp(c.a, 0.0f, 1.0f);
    return {
        1.0f * (1.0f - a) + c.r * a,
        1.0f * (1.0f - a) + c.g * a,
        1.0f * (1.0f - a) + c.b * a,
        1.0f
    };
}

// Exact C1-smooth uneven-capsule QPainterPath matching `sdUnevenCapsule` in `sdf_primitive.frag` (ZERO polygon chords!)
QPainterPath buildSmoothUnevenCapsulePath(Vec2 pa, Vec2 pb, float ra, float rb) {
    QPainterPath path;
    Vec2 diff = pb - pa;
    float l = diff.length();
    if (l < 1e-4f || l <= std::abs(rb - ra) + 1e-4f) {
        float rMax = std::max(ra, rb);
        Vec2 c = (rb >= ra) ? pb : pa;
        path.addEllipse(QPointF(c.x, c.y), rMax, rMax);
        return path;
    }
    // Angle of axis from +X in standard Qt screen coordinates (y-down; QPainterPath::arcTo uses counter-clockwise math angles!)
    float axisAngRad = std::atan2(diff.y, diff.x);
    float sinGamma = std::clamp((rb - ra) / l, -0.999f, 0.999f);
    // Outward normal angle relative to `diff` on the two tangent flanks: +/- (pi/2 + asin((ra - rb)/l))
    float phi = std::acos(sinGamma); // Angle from +axis to tangent-point radius vector on both circles!

    Vec2 dir = diff / l;
    Vec2 nLeft = dir.perp(); // (-dir.y, dir.x)

    auto ptOnCircle = [&](Vec2 center, float r, float relAngle) -> QPointF {
        Vec2 v = dir * std::cos(relAngle) + nLeft * std::sin(relAngle);
        return QPointF(center.x + v.x * r, center.y + v.y * r);
    };

    // Note: QPainterPath::arcTo angles are in degrees CCW (screen -Y is +90 deg), so screen angle `theta` -> `-theta * 180 / pi`!
    auto toQtArcDeg = [](float screenRad) -> double {
        return -double(screenRad) * (180.0 / 3.14159265358979323846);
    };

    // Trace clockwise in screen space:
    // 1. Start at +phi on circle B, sweep around outer dome of B from +phi through 0 to -phi (span = +2*phi in Qt CCW? Let's check!)
    // At relAngle = -phi, screen angle is `axisAngRad - phi`; sweeping around outer front (relAngle = 0) to `+phi` increases screenRad by `+2*phi`,
    // which in Qt's CCW angle convention (`qtDeg = -screenDeg`) is `start = toQtArcDeg(axisAngRad - phi)`, `sweep = -2*phi_deg`!
    double degStartB = toQtArcDeg(axisAngRad - phi);
    double sweepB    = -double(2.0f * phi) * (180.0 / 3.14159265358979323846);

    // Around back tip circle A: from `+phi` through `pi` to `2*pi - phi` (`relAngle` increases by `2*(pi - phi)`),
    // which in Qt's CCW angle convention is `start = toQtArcDeg(axisAngRad + phi)`, `sweep = -2*(pi - phi)_deg`!
    double degStartA = toQtArcDeg(axisAngRad + phi);
    double sweepA    = -double(2.0f * (kPi - phi)) * (180.0 / 3.14159265358979323846);

    QPointF startB = ptOnCircle(pb, rb, -phi);
    path.moveTo(startB);
    path.arcTo(QRectF(pb.x - rb, pb.y - rb, 2.0 * rb, 2.0 * rb), degStartB, sweepB);
    path.lineTo(ptOnCircle(pa, ra, +phi));
    path.arcTo(QRectF(pa.x - ra, pa.y - ra, 2.0 * ra, 2.0 * ra), degStartA, sweepA);
    path.closeSubpath();
    return path;
}

void paintVectorScene(QPainter& painter,
                      const ChemGraph& graph,
                      const StyleSheet& style,
                      Vec2 originOffsetPt,
                      bool transparentBackground = true,
                      bool outlineTextAsPaths = false,
                      bool globalAutoSubscript = true,
                      const VectorSceneSkipFilter& skip = {},
                      int maxImageDecodeDimPx = 0) {
    SdfGlyphAtlas::ensureBundledFontsRegistered();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::TextAntialiasing, true);

    auto drawTextOrPath = [&](Vec2 pos, const QFont& fnt, const QString& str, const QColor& col) {
        if (str.isEmpty()) return;
        if (outlineTextAsPaths) {
            QPainterPath tp;
            tp.setFillRule(Qt::OddEvenFill);
            tp.addText(QPointF(pos.x, pos.y), fnt, str);
            painter.setPen(Qt::NoPen);
            painter.setBrush(col);
            painter.drawPath(tp);
        } else {
            painter.setFont(fnt);
            painter.setPen(col);
            painter.drawText(QPointF(pos.x, pos.y), str);
        }
    };

    // Rich Chemical Line Renderer supporting full Chinese/CJK, Greek, Bold, Italic, Subscript & Superscript!
    auto drawRichChemLine = [&](const std::string& rawLine,
                                Vec2 anchorPt,
                                bool centerHoriz,
                                const std::string& fontFam,
                                float fontSizePt,
                                bool baseBold,
                                bool baseItalic,
                                TextScriptMode baseScript,
                                bool autoSub,
                                bool isAtomWithCharge,
                                const QColor& qcol,
                                const ChemGraph::AtomAnchorLayout& atomAnchor = {}) {
        if (rawLine.empty()) return;
        auto runs = parseChemRichTextLine(rawLine, baseBold, baseItalic, baseScript, autoSub);
        if (runs.empty()) return;

        struct SegItem {
            QFont font;
            QString text;
            float adv = 0.0f;
            float yShift = 0.0f;
            float capH = 0.0f;
        };
        constexpr float kFontPrecisionScale = 8.0f; // Exact sub-pt precision (e.g. 8.5 pt -> 68 px / 8.0)
        std::vector<SegItem> items;
        float totalW = 0.0f;
        float mainCapH = fontSizePt * 0.72f;
        const QString qFam = QString::fromStdString(fontFam.empty() ? style.fontFamily : fontFam);

        for (size_t ri = 0; ri < runs.size(); ++ri) {
            const auto& r = runs[ri];
            QString qstr = QString::fromUtf8(r.utf8Text.data(), static_cast<qsizetype>(r.utf8Text.size()));
            if (qstr.isEmpty()) continue;

            // Split trailing +/- formal charge on atom labels if needed
            auto pushPiece = [&](const QString& piece, TextScriptMode scMode, bool forceIt) {
                if (piece.isEmpty()) return;
                float scale = (scMode == TextScriptMode::Normal) ? 1.0f : 0.72f;
                QFont f(qFam);
                f.setPixelSize(std::max(12, int(std::round(fontSizePt * scale * kFontPrecisionScale))));
                f.setBold(r.bold);
                f.setItalic(forceIt);
                QFontMetricsF m(f);
                if (scMode == TextScriptMode::Normal) mainCapH = float(m.capHeight()) / kFontPrecisionScale;
                float ySh = (scMode == TextScriptMode::Subscript) ? (fontSizePt * 0.23f)
                          : ((scMode == TextScriptMode::Superscript) ? (-fontSizePt * 0.36f) : 0.0f);
                float adv = float(m.horizontalAdvance(piece)) / kFontPrecisionScale;
                items.push_back({f, piece, adv, ySh, float(m.capHeight()) / kFontPrecisionScale});
                totalW += adv;
            };

            if (isAtomWithCharge && r.script == TextScriptMode::Normal && ri + 1 == runs.size() &&
                qstr.size() >= 2 && (qstr.back() == QChar('+') || qstr.back() == QChar('-'))) {
                pushPiece(qstr.left(qstr.size() - 1), TextScriptMode::Normal, r.italic);
                pushPiece(qstr.right(1), TextScriptMode::Superscript, r.italic);
            } else if (qstr.contains("m/z")) {
                qsizetype pos = qstr.indexOf("m/z");
                pushPiece(qstr.left(pos), r.script, r.italic);
                pushPiece(QStringLiteral("m"), r.script, true);
                pushPiece(QStringLiteral("/"), r.script, r.italic);
                pushPiece(QStringLiteral("z"), r.script, true);
                pushPiece(qstr.mid(pos + 3), r.script, r.italic);
            } else {
                pushPiece(qstr, r.script, r.italic);
            }
        }

        float curX = anchorPt.x;
        if (centerHoriz && !items.empty()) {
            if (atomAnchor.anchorPlainStart >= 0) {
                int sCp = atomAnchor.anchorPlainStart;
                int eCp = sCp + std::max(1, atomAnchor.anchorPlainLen);
                int cpCursor = 0;
                float xBefore = 0.0f;
                float spanAdv = 0.0f;
                float inkCenterInSpan = -1.0f;
                bool foundSpan = false;
                for (const auto& seg : items) {
                    const QList<uint> ucs4 = seg.text.toUcs4();
                    int segLen = int(ucs4.size());
                    int segEnd = cpCursor + segLen;
                    QFontMetricsF ms(seg.font);
                    if (segEnd <= sCp) {
                        xBefore += seg.adv;
                    } else if (cpCursor < eCp) {
                        int ovStart = std::max(0, sCp - cpCursor);
                        int ovEnd   = std::min(segLen, eCp - cpCursor);
                        if (ovStart > 0) {
                            QString pre = QString::fromUcs4(reinterpret_cast<const char32_t*>(ucs4.data()), ovStart);
                            xBefore += float(ms.horizontalAdvance(pre)) / kFontPrecisionScale;
                        }
                        if (ovEnd > ovStart) {
                            QString mid = QString::fromUcs4(reinterpret_cast<const char32_t*>(ucs4.data() + ovStart), ovEnd - ovStart);
                            float midAdv = float(ms.horizontalAdvance(mid)) / kFontPrecisionScale;
                            if (ovStart == (sCp - cpCursor) && (cpCursor + ovEnd) >= eCp) {
                                QRectF br = ms.tightBoundingRect(mid);
                                if (br.width() > 0.05 * double(kFontPrecisionScale)) {
                                    inkCenterInSpan = float((br.left() + br.width() * 0.5) / double(kFontPrecisionScale));
                                }
                            }
                            spanAdv += midAdv;
                            foundSpan = true;
                        }
                    }
                    cpCursor = segEnd;
                }
                if (foundSpan) {
                    float centerWithinSpan = (inkCenterInSpan >= 0.0f) ? inkCenterInSpan : (spanAdv * 0.5f);
                    curX = anchorPt.x - (xBefore + centerWithinSpan);
                } else {
                    curX = anchorPt.x - totalW * 0.5f;
                }
            } else if (atomAnchor.align == AtomLabelAlign::FirstAtomAnchor) {
                QFontMetricsF m0(items.front().font);
                float firstCharW = float(m0.horizontalAdvance(items.front().text.left(1))) / kFontPrecisionScale;
                curX = anchorPt.x - firstCharW * 0.5f;
            } else if (atomAnchor.align == AtomLabelAlign::LastAtomAnchor) {
                float xBeforeLast = 0.0f;
                float lastCharW = items.back().adv;
                float accum = 0.0f;
                for (const auto& seg : items) {
                    if (std::abs(seg.yShift) < 0.02f && !seg.text.isEmpty()) {
                        QFontMetricsF ms(seg.font);
                        float prefixW = float(ms.horizontalAdvance(seg.text.left(seg.text.size() - 1))) / kFontPrecisionScale;
                        lastCharW = float(ms.horizontalAdvance(seg.text.right(1))) / kFontPrecisionScale;
                        xBeforeLast = accum + prefixW;
                    }
                    accum += seg.adv;
                }
                curX = anchorPt.x - (xBeforeLast + lastCharW * 0.5f);
            } else {
                curX = anchorPt.x - totalW * 0.5f;
            }
        }
        float baseY = centerHoriz ? (anchorPt.y + mainCapH * 0.5f) : anchorPt.y;
        for (const auto& it : items) {
            painter.save();
            painter.translate(curX, baseY + it.yShift);
            painter.scale(1.0 / double(kFontPrecisionScale), 1.0 / double(kFontPrecisionScale));
            drawTextOrPath({0.0f, 0.0f}, it.font, it.text, qcol);
            painter.restore();
            curX += it.adv;
        }
    };

    // Layered opaque polygons of a Shaded / Faded fill (shared with the GPU canvas via buildShadedFillLayers).
    // Slight overdraw of each layer outline hides antialiasing seams between neighbouring layers.
    auto paintShadeLayers = [&](const std::vector<ShadeLayer>& layers) {
        for (const auto& L : layers) {
            QPolygonF qp;
            for (const Vec2& p : L.poly) qp << QPointF(p.x, p.y);
            QColor qc = toQColor(L.color);
            painter.setPen(QPen(qc, 0.35, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter.setBrush(qc);
            painter.drawPolygon(qp);
        }
    };

    // Helper: draw embedded raster images matching layer pass (back: zOrder <= 0; front: zOrder > 0)
    auto paintEmbeddedImages = [&](bool frontPass) {
        if (graph.images().empty()) return;
        std::vector<const CanvasImageAnnotation*> items;
        items.reserve(graph.images().size());
        for (const auto& im : graph.images()) {
            if ((im.zOrder > 0) == frontPass) items.push_back(&im);
        }
        if (items.empty()) return;
        std::stable_sort(items.begin(), items.end(), [](const CanvasImageAnnotation* a, const CanvasImageAnnotation* b) {
            return a->zOrder < b->zOrder;
        });

        QRectF visibleRect;
        bool hasCullRect = false;
        if (painter.hasClipping()) {
            visibleRect = painter.clipBoundingRect();
            hasCullRect = visibleRect.isValid() && !visibleRect.isEmpty();
        } else if (painter.device() && painter.device()->width() > 0 && painter.device()->height() > 0) {
            bool invOk = false;
            const QTransform inv = painter.worldTransform().inverted(&invOk);
            if (invOk) {
                const QRectF devRect(0.0, 0.0, double(painter.device()->width()), double(painter.device()->height()));
                visibleRect = inv.mapRect(devRect);
                hasCullRect = visibleRect.isValid() && !visibleRect.isEmpty();
            }
        }
        if (hasCullRect) visibleRect = visibleRect.adjusted(-2.0, -2.0, 2.0, 2.0);

        for (const CanvasImageAnnotation* im : items) {
            if (!im->isVisuallyDrawable()) continue;
            const float op = std::clamp(im->opacity, 0.0f, 1.0f);

            const QRectF dst(im->rect.minX - originOffsetPt.x,
                             im->rect.minY - originOffsetPt.y,
                             im->rect.width(),
                             im->rect.height());
            if (hasCullRect) {
                QRectF rotBounds = dst;
                if (std::abs(im->rotationDeg) >= 1e-3f) {
                    const QPointF ctr = dst.center();
                    QTransform rt;
                    rt.translate(ctr.x(), ctr.y());
                    rt.rotate(double(im->rotationDeg));
                    rt.translate(-ctr.x(), -ctr.y());
                    rotBounds = rt.mapRect(dst);
                }
                if (!rotBounds.intersects(visibleRect)) continue;
            }

            QImage qimg = ClipboardCodec::decodeImageBlobForPainter(im->blob, maxImageDecodeDimPx);
            if (qimg.isNull()) continue;
            painter.save();
            painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
            if (op < 0.999f) painter.setOpacity(painter.opacity() * double(op));
            if (std::abs(im->rotationDeg) >= 1e-3f) {
                const QPointF ctr = dst.center();
                painter.translate(ctr);
                painter.rotate(double(im->rotationDeg));
                painter.translate(-ctr);
            }
            painter.drawImage(dst, qimg);
            painter.restore();
        }
    };

    // -1. Background embedded raster images (zOrder <= 0, behind chemistry & ring fills)
    paintEmbeddedImages(false);

    // 0. Colored Ring Fills (underneath bonds!)
    for (const auto& rf : graph.ringFills()) {
        if (rf.atomIds.size() < 3) continue;
        QPolygonF poly;
        for (uint32_t aid : rf.atomIds) {
            if (const Atom* a = graph.findAtom(aid)) {
                Vec2 p = a->pos - originOffsetPt;
                poly << QPointF(p.x, p.y);
            }
        }
        if (poly.size() >= 3 && (rf.style == FillStyle::Shaded || rf.style == FillStyle::Faded)) {
            std::vector<Vec2> outline;
            for (const QPointF& q : poly) outline.push_back({float(q.x()), float(q.y())});
            paintShadeLayers(buildShadedFillLayers(outline, ColorRGBA{rf.color.r, rf.color.g, rf.color.b, 1.0f}, rf.style, 40));
        } else if (poly.size() >= 3) {
            painter.setPen(Qt::NoPen);
            ColorRGBA fillC = transparentBackground ? ColorRGBA{rf.color.r, rf.color.g, rf.color.b, std::max(0.38f, rf.color.a)}
                                                    : blendOverWhite(rf.color);
            painter.setBrush(toQColor(fillC));
            painter.drawPolygon(poly);
        }
    }

    // 0c. Filled / shaded closed pen shapes (underneath the structures, like the ring fills)
    for (const auto& cv : graph.curves()) {
        if (cv.fill == FillStyle::None || cv.anchors.size() < 3) continue;
        std::vector<Vec2> outline = penCurveFillOutline(cv);
        for (Vec2& p : outline) p = p - originOffsetPt;
        const ColorRGBA fc = cv.fillColor.value_or(cv.color);
        if (cv.fill == FillStyle::Solid) {
            QPolygonF qp;
            for (const Vec2& p : outline) qp << QPointF(p.x, p.y);
            painter.setPen(Qt::NoPen);
            painter.setBrush(toQColor(ColorRGBA{fc.r, fc.g, fc.b, std::max(0.2f, fc.a)}));
            painter.drawPolygon(qp);
        } else {
            paintShadeLayers(buildShadedFillLayers(outline, fc, cv.fill, 40));
        }
    }

    // 0a. Fluorescent Skeleton & Atom-Name Highlights (Unified QPainterPath per color -> ZERO vertex overlap blotches on transparent PPT!)
    {
        float markerHalfW = std::max(3.2f, style.fixedBondLengthPt * 0.24f);
        std::map<uint32_t, std::pair<ColorRGBA, QPainterPath>> hlPaths;
        for (const auto& b : graph.bonds()) {
            if (!b.highlightColor) continue;
            const Atom* a0 = graph.findAtom(b.atomA);
            const Atom* a1 = graph.findAtom(b.atomB);
            if (!a0 || !a1) continue;
            Vec2 p0 = a0->pos - originOffsetPt;
            Vec2 p1 = a1->pos - originOffsetPt;
            QPainterPath seg;
            seg.moveTo(p0.x, p0.y);
            seg.lineTo(p1.x, p1.y);
            QPainterPathStroker stroker;
            stroker.setWidth(markerHalfW * 2.0f);
            stroker.setCapStyle(Qt::RoundCap);
            stroker.setJoinStyle(Qt::RoundJoin);
            QPainterPath capPoly = stroker.createStroke(seg);
            uint32_t hex = b.highlightColor->toHexRGB();
            auto& entry = hlPaths[hex];
            entry.first = *b.highlightColor;
            entry.second = entry.second.united(capPoly);
        }
        for (const auto& a : graph.atoms()) {
            if (!a.highlightColor) continue;
            Vec2 p = a.pos - originOffsetPt;
            std::string lbl;
            QPainterPath pill;
            if (graph.formatAtomLabel(a.id, lbl) && !lbl.empty()) {
                float fs = (a.customFontSizePt > 1.0f) ? a.customFontSizePt : style.fontSizePt;
                Rect2D box = estimateAtomLabelRect(graph, a, fs);
                float hh = fs * 0.56f;
                pill.addRoundedRect(QRectF(box.minX - originOffsetPt.x - 1.5f, box.minY - originOffsetPt.y - fs * 0.04f,
                                           box.width() + 3.0f, box.height() + fs * 0.08f), hh, hh);
            } else {
                pill.addEllipse(QPointF(p.x, p.y), markerHalfW * 1.05f, markerHalfW * 1.05f);
            }
            uint32_t hex = a.highlightColor->toHexRGB();
            auto& entry = hlPaths[hex];
            entry.first = *a.highlightColor;
            entry.second = entry.second.united(pill);
        }
        for (const auto& [hex, pair] : hlPaths) {
            (void)hex;
            ColorRGBA c = pair.first;
            QColor qc = transparentBackground
                ? QColor::fromRgbF(c.r, c.g, c.b, std::clamp(c.a, 0.45f, 0.65f))
                : toQColor(blendOverWhite(c));
            painter.setPen(Qt::NoPen);
            painter.setBrush(qc);
            painter.drawPath(pair.second);
        }
    }

    // 0b. FrameBoxes (Oval / Rectangle / RoundedRect × Plain / Dashed / Shadowed / Shaded!)
    for (const auto& bx : graph.boxes()) {
        QRectF qr(bx.rect.minX - originOffsetPt.x,
                  bx.rect.minY - originOffsetPt.y,
                  bx.rect.width(),
                  bx.rect.height());
        float rx = (bx.shapeKind == BoxShapeKind::Rectangle) ? 0.0f : bx.cornerRadiusPt;
        auto drawBoxPrim = [&](const QRectF& r) {
            if (bx.shapeKind == BoxShapeKind::Oval) painter.drawEllipse(r);
            else if (rx > 0.05f) painter.drawRoundedRect(r, rx, rx);
            else painter.drawRect(r);
        };

        if (bx.visualStyle == BoxVisualStyle::Shadowed) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(QColor(15, 23, 42, 68));
            drawBoxPrim(qr.translated(3.2, 3.2));
            painter.setBrush(Qt::white);
            drawBoxPrim(qr);
        } else if (bx.visualStyle == BoxVisualStyle::Shaded) {
            QPointF cPt = qr.center();
            double rad = std::max(qr.width(), qr.height()) * 0.68;
            QPointF foc(qr.left() + qr.width() * 0.32, qr.top() + qr.height() * 0.28);
            QRadialGradient rg(cPt, rad, foc);
            QColor edgeC = toQColor(bx.borderColor);
            edgeC.setAlpha(185);
            rg.setColorAt(0.0, QColor(255, 255, 255, 255));
            rg.setColorAt(0.55, QColor((255 + edgeC.red()) / 2, (255 + edgeC.green()) / 2, (255 + edgeC.blue()) / 2, 225));
            rg.setColorAt(1.0, edgeC);
            painter.setPen(Qt::NoPen);
            painter.setBrush(rg);
            drawBoxPrim(qr);
        } else if (bx.fillColor.has_value()) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(toQColor(*bx.fillColor));
            drawBoxPrim(qr);
        }

        bool isDash = (bx.visualStyle == BoxVisualStyle::Dashed || bx.pattern == StrokePattern::Dashed || bx.dashed);
        Qt::PenStyle bps = isDash ? Qt::DashLine : ((bx.pattern == StrokePattern::Dotted) ? Qt::DotLine : Qt::SolidLine);
        painter.setPen(QPen(toQColor(bx.borderColor), bx.lineWidthPt, bps, Qt::RoundCap, Qt::RoundJoin));
        painter.setBrush(Qt::NoBrush);
        drawBoxPrim(qr);
    }

    QFont baseFont(QString::fromStdString(style.fontFamily));
    baseFont.setPixelSize(std::max(4, int(std::round(style.fontSizePt)))); // Exact 1 user-unit = 1 pt regardless of host DPI!
    QFont subFont = baseFont;
    subFont.setPixelSize(std::max(3, int(std::round(style.fontSizePt * 0.75f))));
    QFont italicFont = baseFont;
    italicFont.setPixelSize(std::max(3, int(std::round(style.fontSizePt * 0.80f))));
    italicFont.setItalic(true);
    QFont uprightDescFont = baseFont;
    uprightDescFont.setPixelSize(std::max(3, int(std::round(style.fontSizePt * 0.80f))));
    QFontMetricsF fm(baseFont);

    auto computeDirectionalClip = [&](uint32_t aid, Vec2 outwardDir, float bondLen) -> float {
        const Atom* aa = graph.findAtom(aid);
        if (!aa) return 0.0f;
        if (aa->newmanRingRadiusPt > 0.1f) return std::min(aa->newmanRingRadiusPt, bondLen * 0.90f);
        std::string label;
        ChemGraph::AtomAnchorLayout anchor;
        if (!graph.formatAtomLabel(aid, label, nullptr, &anchor) || label.empty()) return 0.0f;
        float fs = (aa->customFontSizePt > 1.0f) ? aa->customFontSizePt : style.fontSizePt;
        Rect2D box = estimateAtomLabelRect(graph, *aa, fs);
        float halfH = fs * 0.45f + style.atomMarginPt;
        float minX = box.minX - style.atomMarginPt * 0.4f;
        float maxX = box.maxX + style.atomMarginPt * 0.4f;
        float minY = anchor.stackedHydrogenSide != 0 ? box.minY - style.atomMarginPt : aa->pos.y - halfH;
        float maxY = anchor.stackedHydrogenSide != 0 ? box.maxY + style.atomMarginPt : aa->pos.y + halfH;
        float tx = (outwardDir.x > 1e-4f) ? ((maxX - aa->pos.x) / outwardDir.x)
                 : ((outwardDir.x < -1e-4f) ? ((minX - aa->pos.x) / outwardDir.x) : 1e9f);
        float ty = (outwardDir.y > 1e-4f) ? ((maxY - aa->pos.y) / outwardDir.y)
                 : ((outwardDir.y < -1e-4f) ? ((minY - aa->pos.y) / outwardDir.y) : 1e9f);
        float tExit = std::max(0.0f, std::min(tx, ty));
        return std::min(tExit, bondLen * 0.44f);
    };

    // 0c. Smooth Vector Orbitals (all 10 families × Open / 3D Shaded radial-specular gradient / Solid Filled!) & TLC Plates
    auto makeOrbitalBrush = [&](Vec2 centerPt, Vec2 highlightPt, float radiusPt,
                                bool activePhase, bool shadedMode, ColorRGBA posC, ColorRGBA negC) -> QBrush {
        if (!activePhase) {
            return QBrush(toQColor(transparentBackground ? negC : blendOverWhite(negC)));
        }
        if (!shadedMode) {
            ColorRGBA solidC = posC;
            solidC.a = std::max(solidC.a, 0.92f);
            return QBrush(toQColor(transparentBackground ? solidC : blendOverWhite(solidC)));
        }
        QColor rim = toQColor(posC);
        rim.setAlpha(235);
        QColor mid((255 + rim.red() * 2) / 3, (255 + rim.green() * 2) / 3, (255 + rim.blue() * 2) / 3, 240);
        QRadialGradient rg(QPointF(centerPt.x, centerPt.y), std::max(2.0f, radiusPt * 1.18f),
                           QPointF(highlightPt.x, highlightPt.y));
        rg.setColorAt(0.0, QColor(255, 255, 255, 255));
        rg.setColorAt(0.58, mid);
        rg.setColorAt(1.0, rim);
        return QBrush(rg);
    };

    auto paintOrbitalLobe = [&](Vec2 nuc, float angRad, float lenPt, bool activePhase, bool shadedMode,
                                ColorRGBA posC, ColorRGBA negC, ColorRGBA outC) {
        if (lenPt < 1.5f) return;
        Vec2 axis{std::cos(angRad), std::sin(angRad)};
        Vec2 perp = axis.perp();
        float rTip = std::max(0.42f, lenPt * 0.045f);
        float rBulb = lenPt * 0.31f;
        Vec2 tipCenter = nuc + axis * rTip;
        Vec2 bulbCenter = nuc + axis * std::max(rTip + 0.5f, lenPt - rBulb);
        Vec2 hiPt = bulbCenter - perp * (rBulb * 0.30f) + axis * (rBulb * 0.14f);
        QPainterPath lobePath = buildSmoothUnevenCapsulePath(tipCenter, bulbCenter, rTip, rBulb);
        painter.setPen(QPen(toQColor(outC), 0.72, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.setBrush(makeOrbitalBrush((tipCenter + bulbCenter) * 0.55f, hiPt, lenPt * 0.56f,
                                          activePhase, shadedMode, posC, negC));
        painter.drawPath(lobePath);
    };

    auto paintRotatedOvalPart = [&](Vec2 centerPt, float rx, float ry, float rotRad, bool activePhase, bool shadedMode,
                                    ColorRGBA posC, ColorRGBA negC, ColorRGBA outC) {
        painter.save();
        painter.translate(centerPt.x, centerPt.y);
        painter.rotate(double(rotRad * kRadToDeg));
        Vec2 hiLocal{-rx * 0.28f, -ry * 0.28f};
        painter.setPen(QPen(toQColor(outC), 0.72));
        painter.setBrush(makeOrbitalBrush({0.0f, 0.0f}, hiLocal, std::max(rx, ry), activePhase, shadedMode, posC, negC));
        painter.drawEllipse(QPointF(0.0, 0.0), rx, ry);
        painter.restore();
    };

    for (const auto& ob : graph.orbitals()) {
        Vec2 c = ob.center - originOffsetPt;
        auto bitOn = [&](int bit) -> bool { return ((ob.phaseMask >> bit) & 1u) != 0u; };
        if (ob.kind == OrbitalKind::SOrbitalSphere) {
            float r = ob.lengthPt * 0.58f;
            painter.setPen(QPen(toQColor(ob.outlineColor), 0.72));
            painter.setBrush(makeOrbitalBrush(c, c + Vec2{-r * 0.32f, -r * 0.32f}, r,
                                              bitOn(0), ob.shaded, ob.posColor, ob.negColor));
            painter.drawEllipse(QPointF(c.x, c.y), r, r);
        } else if (ob.kind == OrbitalKind::PLobeDumbbell) {
            paintOrbitalLobe(c, ob.angleRad, ob.lengthPt, bitOn(0), ob.shaded, ob.posColor, ob.negColor, ob.outlineColor);
            paintOrbitalLobe(c, ob.angleRad + kPi, ob.lengthPt, bitOn(1), ob.shaded, ob.posColor, ob.negColor, ob.outlineColor);
        } else if (ob.kind == OrbitalKind::HybridSp3Lobe) {
            paintOrbitalLobe(c, ob.angleRad, ob.lengthPt * 1.12f, bitOn(0), ob.shaded, ob.posColor, ob.negColor, ob.outlineColor);
            paintOrbitalLobe(c, ob.angleRad + kPi, ob.lengthPt * 0.38f, bitOn(1), ob.shaded, ob.posColor, ob.negColor, ob.outlineColor);
        } else if (ob.kind == OrbitalKind::HybridSpSingle) {
            paintOrbitalLobe(c, ob.angleRad, ob.lengthPt * 1.05f, bitOn(0), ob.shaded, ob.posColor, ob.negColor, ob.outlineColor);
        } else if (ob.kind == OrbitalKind::DOrbitalClover) {
            for (int k = 0; k < 4; ++k) {
                paintOrbitalLobe(c, ob.angleRad + float(k) * (kPi * 0.5f), ob.lengthPt * 0.92f,
                                 bitOn(k), ob.shaded, ob.posColor, ob.negColor, ob.outlineColor);
            }
        } else if (ob.kind == OrbitalKind::DZ2Collar) {
            paintOrbitalLobe(c, ob.angleRad + kPi, ob.lengthPt, bitOn(2), ob.shaded, ob.posColor, ob.negColor, ob.outlineColor);
            paintRotatedOvalPart(c, ob.lengthPt * 0.48f, ob.lengthPt * 0.18f, ob.angleRad + kPi * 0.5f,
                                 bitOn(1), ob.shaded, ob.posColor, ob.negColor, ob.outlineColor);
            paintOrbitalLobe(c, ob.angleRad, ob.lengthPt, bitOn(0), ob.shaded, ob.posColor, ob.negColor, ob.outlineColor);
        } else if (ob.kind == OrbitalKind::FRosette6) {
            for (int k = 0; k < 6; ++k) {
                paintOrbitalLobe(c, ob.angleRad + float(k) * (kPi / 3.0f), ob.lengthPt * 0.88f,
                                 bitOn(k), ob.shaded, ob.posColor, ob.negColor, ob.outlineColor);
            }
        } else if (ob.kind == OrbitalKind::FZ3DoubleCollar) {
            Vec2 ax{std::cos(ob.angleRad), std::sin(ob.angleRad)};
            paintOrbitalLobe(c, ob.angleRad + kPi, ob.lengthPt, bitOn(3), ob.shaded, ob.posColor, ob.negColor, ob.outlineColor);
            paintRotatedOvalPart(c - ax * (ob.lengthPt * 0.16f), ob.lengthPt * 0.45f, ob.lengthPt * 0.14f, ob.angleRad + kPi * 0.5f,
                                 bitOn(2), ob.shaded, ob.posColor, ob.negColor, ob.outlineColor);
            paintRotatedOvalPart(c + ax * (ob.lengthPt * 0.16f), ob.lengthPt * 0.45f, ob.lengthPt * 0.14f, ob.angleRad + kPi * 0.5f,
                                 bitOn(1), ob.shaded, ob.posColor, ob.negColor, ob.outlineColor);
            paintOrbitalLobe(c, ob.angleRad, ob.lengthPt, bitOn(0), ob.shaded, ob.posColor, ob.negColor, ob.outlineColor);
        } else if (ob.kind == OrbitalKind::BondingOvalSingle) {
            paintRotatedOvalPart(c, ob.lengthPt * 0.78f, ob.lengthPt * 0.28f, ob.angleRad + kPi * 0.5f,
                                 bitOn(0), ob.shaded, ob.posColor, ob.negColor, ob.outlineColor);
        } else if (ob.kind == OrbitalKind::BondingOvalDouble) {
            Vec2 ax{std::cos(ob.angleRad), std::sin(ob.angleRad)};
            paintRotatedOvalPart(c + ax * (ob.lengthPt * 0.34f), ob.lengthPt * 0.76f, ob.lengthPt * 0.25f, ob.angleRad + kPi * 0.5f,
                                 bitOn(0), ob.shaded, ob.posColor, ob.negColor, ob.outlineColor);
            paintRotatedOvalPart(c - ax * (ob.lengthPt * 0.34f), ob.lengthPt * 0.76f, ob.lengthPt * 0.25f, ob.angleRad + kPi * 0.5f,
                                 bitOn(1), ob.shaded, ob.posColor, ob.negColor, ob.outlineColor);
        }
    }
    for (const auto& tp : graph.tlcPlates()) {
        QRectF qr(tp.rect.minX - originOffsetPt.x, tp.rect.minY - originOffsetPt.y, tp.rect.width(), tp.rect.height());
        painter.setPen(QPen(QColor(0x33, 0x41, 0x55), 0.75));
        painter.setBrush(QColor(255, 255, 255, transparentBackground ? 235 : 255));
        painter.drawRoundedRect(qr, 1.5, 1.5);
        if (!tp.eluentText.empty() && !(skip.skipTlcId == tp.id && skip.skipTlcSub == TlcHitSub::EluentHeader)) {
            drawRichChemLine(tp.eluentText, {float(qr.center().x()), float(qr.top() - 5.8)}, true,
                             style.fontFamily, 7.0f, false, false, TextScriptMode::Normal, true, false, QColor(0x33, 0x41, 0x55));
        }
        double yBase = qr.top() + qr.height() * tp.baselineRatio;
        double yFront = qr.top() + qr.height() * tp.solventFrontRatio;
        painter.setPen(QPen(QColor(0x64, 0x74, 0x8B), 0.55, Qt::DashLine));
        painter.drawLine(QPointF(qr.left() + 2.0, yBase), QPointF(qr.right() - 2.0, yBase));
        painter.drawLine(QPointF(qr.left() + 2.0, yFront), QPointF(qr.right() - 2.0, yFront));
        int lanes = std::max(1, tp.numLanes);
        for (int li = 0; li < lanes; ++li) {
            double xLane = qr.left() + qr.width() * (double(li) + 0.5) / double(lanes);
            painter.setPen(QPen(QColor(0x33, 0x41, 0x55), 0.55));
            painter.drawLine(QPointF(xLane, yBase - 1.5), QPointF(xLane, yBase + 1.5));
            if (li < int(tp.laneCaptions.size()) && !tp.laneCaptions[size_t(li)].empty() &&
                !(skip.skipTlcId == tp.id && skip.skipTlcSub == TlcHitSub::LaneBase + li)) {
                drawRichChemLine(tp.laneCaptions[size_t(li)], {float(xLane), float(qr.bottom() + 7.2)}, true,
                                 style.fontFamily, 7.2f, false, false, TextScriptMode::Normal, true, false, QColor(0x33, 0x41, 0x55));
            }
        }
        for (size_t si = 0; si < tp.spots.size(); ++si) {
            const auto& sp = tp.spots[si];
            int li = std::clamp(sp.laneIndex, 0, lanes - 1);
            double x = qr.left() + qr.width() * (double(li) + 0.5) / double(lanes);
            double y = yBase - std::clamp(sp.rf, 0.0f, 1.0f) * (yBase - yFront);
            QColor sc = toQColor(sp.color);
            painter.setPen(sp.hollowUv ? QPen(sc, 0.85) : Qt::NoPen);
            painter.setBrush(sp.hollowUv ? Qt::NoBrush : QBrush(sc));
            if (sp.tailing > 0.05f) {
                float tailLen = sp.radiusPt * (1.5f + sp.tailing * 2.2f);
                painter.drawPath(buildSmoothUnevenCapsulePath({float(x), float(y + tailLen)}, {float(x), float(y)},
                                                              sp.radiusPt * 0.25f, sp.radiusPt));
            } else {
                painter.drawEllipse(QPointF(x, y), sp.radiusPt, sp.radiusPt);
            }
            if (tp.showRfLabels && sp.showRf && !(skip.skipTlcId == tp.id && skip.skipTlcSub == TlcHitSub::RfLabelBase + int(si))) {
                std::ostringstream oss;
                oss << std::fixed << std::setprecision(std::clamp(sp.rfDecimals, 2, 4)) << "<i>R</i><sub>f</sub>=" << sp.rf;
                drawRichChemLine(oss.str(), {float(x + sp.radiusPt + 2.2), float(y + 2.2)}, false,
                                 style.fontFamily, 6.6f, false, false, TextScriptMode::Normal, false, false, sc);
            }
        }
    }

    // 0d. GPU-Matched Vector Reaction Stoichiometry Tables (QPainter / SVG / PDF / PNG / JPG)
    for (const auto& st : graph.stoichiometryTables()) {
        const std::string fontFam = st.fontFamily.empty() ? style.fontFamily : st.fontFamily;
        StoichiometryTableLayout lay = computeStoichiometryTableLayout(st, fontFam);
        const Rect2D& r = lay.outerRect;
        QRectF qr(r.minX - originOffsetPt.x, r.minY - originOffsetPt.y, r.width(), r.height());
        QPen borderPen(toQColor(st.borderColor), std::max(0.45f, st.borderWidthPt), Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin);
        painter.setPen(borderPen);
        painter.setBrush(QColor(255, 255, 255, transparentBackground ? 245 : 255));
        painter.drawRect(qr);

        // Vertical column dividers only (no inner horizontal grid lines, matching reference layout)
        for (size_t ci = 1; ci + 1 < lay.colX.size(); ++ci) {
            double x = lay.colX[ci] - originOffsetPt.x;
            QPen divPen(toQColor(st.borderColor),
                        (ci == lay.productsSplitColIdx) ? std::max(0.50f, st.borderWidthPt * 1.12f) : std::max(0.45f, st.borderWidthPt),
                        Qt::SolidLine, Qt::FlatCap);
            painter.setPen(divPen);
            painter.drawLine(QPointF(x, qr.top()), QPointF(x, qr.bottom()));
        }

        // Italic letter-spaced "Reactants" & "Products" section headers above top border (exact fractional pt precision!)
        constexpr double kHdrPrecisionScale = 8.0;
        QFont hdrFont(QString::fromStdString(fontFam));
        hdrFont.setPixelSize(std::max(12, int(std::round(double(lay.headerFontSizePt) * kHdrPrecisionScale))));
        hdrFont.setItalic(true);
        hdrFont.setLetterSpacing(QFont::AbsoluteSpacing, double(lay.headerFontSizePt) * 0.16 * kHdrPrecisionScale);
        QColor tCol = toQColor(st.textColor);
        auto paintHdr = [&](float x, float y, const QString& txt) {
            painter.save();
            painter.translate(double(x - originOffsetPt.x), double(y - originOffsetPt.y));
            painter.scale(1.0 / kHdrPrecisionScale, 1.0 / kHdrPrecisionScale);
            drawTextOrPath({0.0f, 0.0f}, hdrFont, txt, tCol);
            painter.restore();
        };
        paintHdr(lay.reactantsHeaderX, lay.headerBaselineY, QStringLiteral("Reactants"));
        paintHdr(lay.productsHeaderX, lay.headerBaselineY, QStringLiteral("Products"));

        // Cell text runs with exact bold/italic/subscript styling and strict per-cell clipping!
        const size_t numCols = (lay.colX.size() >= 2) ? (lay.colX.size() - 1) : 0;
        for (size_t idx = 0; idx < lay.cells.size(); ++idx) {
            const auto& cell = lay.cells[idx];
            if (cell.markupText.empty() || numCols == 0) continue;
            size_t row = idx / numCols;
            if (row >= lay.rowBaselineY.size()) continue;
            QRectF clipR(double(cell.cellRect.minX - originOffsetPt.x) + 0.4,
                         double(cell.cellRect.minY - originOffsetPt.y) + 0.2,
                         std::max(0.0, double(cell.cellRect.width()) - 0.8),
                         std::max(0.0, double(cell.cellRect.height()) - 0.4));
            if (clipR.width() <= 0.5 || clipR.height() <= 0.5) continue;
            painter.save();
            QPainterPath clipP;
            clipP.addRect(clipR);
            painter.setClipPath(clipP);
            drawRichChemLine(cell.markupText,
                             {cell.cellRect.minX + lay.cellPadXPt - originOffsetPt.x,
                              lay.rowBaselineY[row] - originOffsetPt.y},
                             /*centerHoriz=*/false, fontFam, lay.fontSizePt,
                             false, false, TextScriptMode::Normal,
                             /*autoSub=*/false, /*isAtomWithCharge=*/false, tCol);
            painter.restore();
        }
    }

    // 1. Bonds (sorted back-to-front by zLayer + Newman disc occlusion + #36 3D Crossing Gaps + Alt+D Depth Shading!)
    float minDepthZ = 1e9f, maxDepthZ = -1e9f;
    for (const auto& a : graph.atoms()) {
        if (a.depthShade3D) {
            minDepthZ = std::min(minDepthZ, a.posZ);
            maxDepthZ = std::max(maxDepthZ, a.posZ);
        }
    }
    auto applyDepthShade = [&](ColorRGBA base, float zVal, bool shadeOn) -> ColorRGBA {
        if (!shadeOn || (maxDepthZ - minDepthZ) < 1.0f) return base;
        float t = std::clamp((zVal - minDepthZ) / (maxDepthZ - minDepthZ), 0.0f, 1.0f);
        float vis = 0.34f + 0.66f * t;
        return {1.0f * (1.0f - vis) + base.r * vis,
                1.0f * (1.0f - vis) + base.g * vis,
                1.0f * (1.0f - vis) + base.b * vis,
                base.a};
    };

    auto paintOneBond = [&](const Bond& b) {
        const Atom* a0 = graph.findAtom(b.atomA);
        const Atom* a1 = graph.findAtom(b.atomB);
        if (!a0 || !a1) return;

        Vec2 p0 = a0->pos - originOffsetPt;
        Vec2 p1 = a1->pos - originOffsetPt;
        Vec2 diff = p1 - p0;
        float len = diff.length();
        if (len < 0.5f) return;
        Vec2 dir = diff / len;
        Vec2 nLeft = dir.perp();

        float clip0 = computeDirectionalClip(b.atomA, dir, len);
        float clip1 = computeDirectionalClip(b.atomB, dir * -1.0f, len);
        Vec2 s0 = p0 + dir * clip0;
        Vec2 s1 = p1 - dir * clip1;

        float lw = b.customLineWidthPt.value_or(style.lineWidthPt);
        bool shadeOn = (a0->depthShade3D || a1->depthShade3D);
        float zMid = 0.5f * (a0->posZ + a1->posZ);
        if (shadeOn && (maxDepthZ - minDepthZ) >= 1.0f) {
            float tZ = std::clamp((zMid - minDepthZ) / (maxDepthZ - minDepthZ), 0.0f, 1.0f);
            lw *= (0.82f + 0.32f * tZ);
        }
        ColorRGBA col = applyDepthShade(b.customColor.value_or(style.defaultInkColor), zMid, shadeOn);
        QPen pen(toQColor(col), lw, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        painter.setPen(pen);
        painter.setBrush(Qt::NoBrush);

        if (b.order == BondOrder::Zero) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(toQColor(col));
            for (int i = 0; i < 4; ++i) {
                float t = 0.14f + 0.72f * (float(i) / 3.0f);
                Vec2 dPt = s0 + (s1 - s0) * t;
                painter.drawEllipse(QPointF(dPt.x, dPt.y), lw * 1.15f, lw * 1.15f);
            }
            return;
        }
        if (b.stereo == BondStereo::TwoElectronDots) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(toQColor(col));
            for (float t : {0.28f, 0.72f}) {
                Vec2 dPt = s0 + (s1 - s0) * t;
                painter.drawEllipse(QPointF(dPt.x, dPt.y), lw * 1.45f, lw * 1.45f);
            }
            return;
        }
        if (b.stereo == BondStereo::Dative || b.stereo == BondStereo::DativeRev) {
            Vec2 dStart = (b.stereo == BondStereo::DativeRev) ? s1 : s0;
            Vec2 dEnd   = (b.stereo == BondStereo::DativeRev) ? s0 : s1;
            Vec2 dDir   = (dEnd - dStart).normalized();
            Vec2 dNorm  = dDir.perp();
            float hLen  = std::min(distance(dStart, dEnd) * 0.45f, std::max(3.6f, lw * 5.6f));
            float hHalf = hLen * 0.40f;
            Vec2 shaftEnd = dEnd - dDir * (hLen * 0.72f);
            painter.drawLine(QPointF(dStart.x, dStart.y), QPointF(shaftEnd.x, shaftEnd.y));
            painter.setPen(Qt::NoPen);
            painter.setBrush(toQColor(col));
            QPolygonF hd;
            hd << QPointF(dEnd.x, dEnd.y)
               << QPointF(dEnd.x - dDir.x * hLen + dNorm.x * hHalf, dEnd.y - dDir.y * hLen + dNorm.y * hHalf)
               << QPointF(shaftEnd.x, shaftEnd.y)
               << QPointF(dEnd.x - dDir.x * hLen - dNorm.x * hHalf, dEnd.y - dDir.y * hLen - dNorm.y * hHalf);
            painter.drawPolygon(hd);
            return;
        }
        if (b.stereo == BondStereo::BoldHollow) {
            float hw = std::max(lw * 1.2f, style.boldWidthPt * 0.48f);
            QPolygonF rectPoly;
            rectPoly << QPointF(s0.x + nLeft.x * hw, s0.y + nLeft.y * hw)
                     << QPointF(s1.x + nLeft.x * hw, s1.y + nLeft.y * hw)
                     << QPointF(s1.x - nLeft.x * hw, s1.y - nLeft.y * hw)
                     << QPointF(s0.x - nLeft.x * hw, s0.y - nLeft.y * hw);
            painter.setPen(pen);
            painter.setBrush(transparentBackground ? Qt::NoBrush : QBrush(Qt::white));
            painter.drawPolygon(rectPoly);
            return;
        }
        if (b.stereo == BondStereo::DoubleResonance) {
            float off = style.doubleBondOffsetPt() * 0.5f;
            Vec2 shift = nLeft * off;
            painter.setPen(QPen(toQColor(col), lw, Qt::DashLine, Qt::RoundCap, Qt::RoundJoin));
            painter.drawLine(QPointF(s0.x + shift.x, s0.y + shift.y), QPointF(s1.x + shift.x, s1.y + shift.y));
            painter.drawLine(QPointF(s0.x - shift.x, s0.y - shift.y), QPointF(s1.x - shift.x, s1.y - shift.y));
            return;
        }
        if (b.hasSolidWideStroke()) {
            const auto shape = graph.solidBondGeometry(b, style, clip0, clip1, lw);
            auto point = [&](Vec2 world) { return QPointF(world.x - originOffsetPt.x, world.y - originOffsetPt.y); };
            painter.setPen(Qt::NoPen);
            painter.setBrush(toQColor(col));
            for (const auto& strip : shape.strips) {
                QPolygonF polygon;
                polygon << point(strip.a + nLeft * strip.halfA) << point(strip.b + nLeft * strip.halfB)
                        << point(strip.b - nLeft * strip.halfB) << point(strip.a - nLeft * strip.halfA);
                painter.drawPolygon(polygon);
            }
            for (const auto& join : shape.joins) {
                QPolygonF polygon;
                for (Vec2 v : join) polygon << point(v);
                painter.drawPolygon(polygon);
            }
            painter.setPen(pen);
            for (const auto& [a, z] : shape.companion) painter.drawLine(point(a), point(z));
            return;
        }
        if (b.stereo == BondStereo::CrossedDouble) {
            float off = style.doubleBondOffsetPt() * 0.62f;
            Vec2 shift = nLeft * off;
            painter.drawLine(QPointF(s0.x + shift.x, s0.y + shift.y), QPointF(s1.x - shift.x, s1.y - shift.y));
            painter.drawLine(QPointF(s0.x - shift.x, s0.y - shift.y), QPointF(s1.x + shift.x, s1.y + shift.y));
            return;
        }
        if (b.stereo == BondStereo::ZigZag ||
            b.stereo == BondStereo::ZigZagWedge || b.stereo == BondStereo::ZigZagWedgeRev ||
            b.stereo == BondStereo::WavyWedge   || b.stereo == BondStereo::WavyWedgeRev) {
            Vec2 wStart = s0, wEnd = s1;
            if (b.stereo == BondStereo::ZigZagWedgeRev || b.stereo == BondStereo::WavyWedgeRev) std::swap(wStart, wEnd);
            Vec2 wAxis = (wEnd - wStart).normalized();
            Vec2 wNorm = wAxis.perp();
            float wLen = distance(wStart, wEnd);
            int teeth = std::max(5, int(std::round(wLen / 2.3f)));
            float maxAmp = style.boldWidthPt * 0.52f;
            QPainterPath zp;
            zp.moveTo(wStart.x, wStart.y);
            bool tapered = (b.stereo != BondStereo::ZigZag);
            bool smoothWave = (b.stereo == BondStereo::WavyWedge || b.stereo == BondStereo::WavyWedgeRev);
            for (int i = 0; i < teeth; ++i) {
                float tMid = (float(i) + 0.5f) / float(teeth);
                float tEnd = float(i + 1) / float(teeth);
                float amp = tapered ? (maxAmp * tMid) : (maxAmp * 0.82f);
                float sgn = (i % 2 == 0) ? 1.0f : -1.0f;
                Vec2 peak = wStart + (wEnd - wStart) * tMid + wNorm * (amp * sgn);
                Vec2 node = wStart + (wEnd - wStart) * tEnd;
                if (smoothWave) zp.quadTo(peak.x, peak.y, node.x, node.y);
                else { zp.lineTo(peak.x, peak.y); if (i + 1 == teeth) zp.lineTo(wEnd.x, wEnd.y); }
            }
            painter.drawPath(zp);
            return;
        }
        if (b.stereo == BondStereo::Dashed) {
            painter.setPen(QPen(toQColor(col), lw, Qt::DashLine, Qt::RoundCap, Qt::RoundJoin));
            painter.drawLine(QPointF(s0.x, s0.y), QPointF(s1.x, s1.y));
            return;
        }
        if (b.stereo == BondStereo::PartialDouble) {
            float off = style.doubleBondOffsetPt();
            float side = graph.computeDoubleBondSide(b.id);
            if (std::abs(side) < 0.1f) side = 1.0f;
            painter.drawLine(QPointF(s0.x, s0.y), QPointF(s1.x, s1.y));
            Vec2 shift = nLeft * (off * side);
            painter.setPen(QPen(toQColor(col), lw, Qt::DashLine, Qt::RoundCap, Qt::RoundJoin));
            painter.drawLine(QPointF(s0.x + shift.x, s0.y + shift.y), QPointF(s1.x + shift.x, s1.y + shift.y));
            return;
        }
        if (b.stereo == BondStereo::HashedParallel) {
            float wLen = distance(s0, s1);
            int nHashes = std::max(3, int(std::round(wLen / std::max(1.0f, style.hashSpacingPt))));
            float hw = std::max(lw * 1.1f, style.boldWidthPt * 0.45f);
            for (int i = 0; i <= nHashes; ++i) {
                float t = float(i) / float(nHashes);
                Vec2 c = s0 + (s1 - s0) * t;
                painter.drawLine(QPointF(c.x - nLeft.x * hw, c.y - nLeft.y * hw),
                                 QPointF(c.x + nLeft.x * hw, c.y + nLeft.y * hw));
            }
            return;
        }

        if (b.order == BondOrder::Single && b.stereo != BondStereo::Plain) {
            Vec2 wStart = s0, wEnd = s1;
            if (b.stereo == BondStereo::HashedWedgeRev || b.stereo == BondStereo::HollowWedgeRev) {
                std::swap(wStart, wEnd);
            }
            Vec2 wAxis = (wEnd - wStart).normalized();
            Vec2 wNorm = wAxis.perp();
            float halfTip = lw * 0.5f;
            float halfWide = style.boldWidthPt * 0.5f;

            if (b.stereo == BondStereo::HollowWedge || b.stereo == BondStereo::HollowWedgeRev) {
                QPolygonF poly;
                poly << QPointF(wStart.x + wNorm.x * halfTip, wStart.y + wNorm.y * halfTip)
                     << QPointF(wStart.x - wNorm.x * halfTip, wStart.y - wNorm.y * halfTip)
                     << QPointF(wEnd.x - wNorm.x * halfWide, wEnd.y - wNorm.y * halfWide)
                     << QPointF(wEnd.x + wNorm.x * halfWide, wEnd.y + wNorm.y * halfWide);
                painter.setPen(pen);
                painter.setBrush(transparentBackground ? Qt::NoBrush : QBrush(Qt::white));
                painter.drawPolygon(poly);
            } else if (b.stereo == BondStereo::HashedWedge || b.stereo == BondStereo::HashedWedgeRev) {
                float wLen = distance(wStart, wEnd);
                int nHashes = std::max(3, int(std::round(wLen / std::max(1.0f, style.hashSpacingPt))));
                for (int i = 0; i <= nHashes; ++i) {
                    float t = float(i) / float(nHashes);
                    Vec2 c = wStart + (wEnd - wStart) * t;
                    float hw = halfTip + (halfWide - halfTip) * t;
                    painter.drawLine(QPointF(c.x - wNorm.x * hw, c.y - wNorm.y * hw),
                                     QPointF(c.x + wNorm.x * hw, c.y + wNorm.y * hw));
                }
            } else if (b.stereo == BondStereo::Wavy) {
                QPainterPath wave;
                wave.moveTo(s0.x, s0.y);
                float wLen = distance(s0, s1);
                int segs = std::max(4, int(std::round(wLen / 2.2f)));
                float amp = style.boldWidthPt * 0.45f;
                for (int i = 0; i < segs; ++i) {
                    float tMid = (float(i) + 0.5f) / float(segs);
                    float tEnd = float(i + 1) / float(segs);
                    float sign = (i % 2 == 0) ? 1.0f : -1.0f;
                    Vec2 ctrl = s0 + (s1 - s0) * tMid + nLeft * (amp * sign);
                    Vec2 endP = s0 + (s1 - s0) * tEnd;
                    wave.quadTo(ctrl.x, ctrl.y, endP.x, endP.y);
                }
                painter.drawPath(wave);
            }
            return;
        }

        if (b.order == BondOrder::Single) {
            float dblOff = style.doubleBondOffsetPt();
            Vec2 wA = a0->pos + dir * clip0;
            Vec2 wB = a1->pos - dir * clip1;
            if (clip0 < 0.05f) wA = graph.adjustSingleBondEndpointForCenteredDouble(b.id, b.atomA, wA, dblOff);
            if (clip1 < 0.05f) wB = graph.adjustSingleBondEndpointForCenteredDouble(b.id, b.atomB, wB, dblOff);
            auto subSegs = graph.computeBondVisibleSegmentsWithCrossingGaps(b.id, wA, wB, 3.1f);
            for (const auto& [gA, gB] : subSegs) {
                Vec2 uA = gA - originOffsetPt;
                Vec2 uB = gB - originOffsetPt;
                painter.drawLine(QPointF(uA.x, uA.y), QPointF(uB.x, uB.y));
            }
        } else if (b.order == BondOrder::Aromatic) {
            painter.drawLine(QPointF(s0.x, s0.y), QPointF(s1.x, s1.y));
        } else if (b.order == BondOrder::Double) {
            float off = style.doubleBondOffsetPt();
            float side = graph.computeDoubleBondSide(b.id);
            auto drawClippedWorldLine = [&](Vec2 w0, Vec2 w1) {
                auto subSegs = graph.computeBondVisibleSegmentsWithCrossingGaps(b.id, w0, w1, 3.2f);
                for (const auto& [gA, gB] : subSegs) {
                    Vec2 uA = gA - originOffsetPt, uB = gB - originOffsetPt;
                    painter.drawLine(QPointF(uA.x, uA.y), QPointF(uB.x, uB.y));
                }
            };
            if (std::abs(side) < 0.1f) {
                Vec2 wPlus0, wPlus1, wMinus0, wMinus1;
                graph.computeCenteredDoubleBondEndpoints(b.id, a0->pos, a1->pos, clip0, clip1, off,
                                                         wPlus0, wPlus1, wMinus0, wMinus1);
                drawClippedWorldLine(wPlus0, wPlus1);
                drawClippedWorldLine(wMinus0, wMinus1);
            } else {
                Vec2 w0 = a0->pos + dir * clip0;
                Vec2 w1 = a1->pos - dir * clip1;
                drawClippedWorldLine(w0, w1);
                Vec2 shift = nLeft * (off * side);
                float trim0 = (clip0 > 0.1f) ? 0.0f : off * 0.85f;
                float trim1 = (clip1 > 0.1f) ? 0.0f : off * 0.85f;
                drawClippedWorldLine(w0 + dir * trim0 + shift, w1 - dir * trim1 + shift);
            }
        } else if (b.order == BondOrder::Triple ||
                   b.order == BondOrder::Quadruple ||
                   b.order == BondOrder::Quintuple ||
                   b.order == BondOrder::Sextuple) {
            int nLines = (b.order == BondOrder::Triple) ? 3
                       : ((b.order == BondOrder::Quadruple) ? 4
                       : ((b.order == BondOrder::Quintuple) ? 5 : 6));
            float step = style.doubleBondOffsetPt() * ((nLines <= 3) ? 0.90f : ((nLines == 4) ? 0.72f : 0.60f));
            float startIdx = -0.5f * float(nLines - 1);
            for (int k = 0; k < nLines; ++k) {
                Vec2 shift = nLeft * ((startIdx + float(k)) * step);
                painter.drawLine(QPointF(s0.x + shift.x, s0.y + shift.y), QPointF(s1.x + shift.x, s1.y + shift.y));
            }
        }
    };

    std::vector<size_t> sortedBondIndices(graph.bonds().size());
    for (size_t i = 0; i < sortedBondIndices.size(); ++i) sortedBondIndices[i] = i;
    std::stable_sort(sortedBondIndices.begin(), sortedBondIndices.end(), [&](size_t ia, size_t ib) {
        return graph.bonds()[ia].zLayer < graph.bonds()[ib].zLayer;
    });

    auto isNewmanBackBond = [&](const Bond& b) -> bool {
        if (b.zLayer >= 0) return false;
        const Atom* a0 = graph.findAtom(b.atomA);
        const Atom* a1 = graph.findAtom(b.atomB);
        return (a0 && a0->newmanRingRadiusPt > 0.1f) || (a1 && a1->newmanRingRadiusPt > 0.1f);
    };

    for (size_t bi : sortedBondIndices) {
        const Bond& b = graph.bonds()[bi];
        if (isNewmanBackBond(b)) paintOneBond(b);
    }
    for (const auto& a : graph.atoms()) {
        if (a.newmanRingRadiusPt > 0.1f) {
            Vec2 p = a.pos - originOffsetPt;
            painter.setBrush(transparentBackground ? Qt::NoBrush : QBrush(Qt::white));
            painter.setPen(QPen(toQColor(style.defaultInkColor), style.lineWidthPt));
            painter.drawEllipse(QPointF(p.x, p.y), a.newmanRingRadiusPt, a.newmanRingRadiusPt);
        }
    }
    for (size_t bi : sortedBondIndices) {
        const Bond& b = graph.bonds()[bi];
        if (!isNewmanBackBond(b)) paintOneBond(b);
    }

    auto paintTip = [&](Vec2 tip, Vec2 dir, float lw, float hScale, ArrowTipStyle ts, QColor qcol) {
        if (ts == ArrowTipStyle::None) return;
        float headLen = std::max(5.0f, lw * 8.0f) * std::clamp(hScale, 0.35f, 4.5f);
        float headHalfW = headLen * 0.36f;
        Vec2 nrm = dir.perp();
        if (ts == ArrowTipStyle::Chevron) {
            painter.setPen(QPen(qcol, lw, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter.setBrush(Qt::NoBrush);
            Vec2 bL = tip - dir * headLen + nrm * (headHalfW * 1.25f);
            Vec2 bR = tip - dir * headLen - nrm * (headHalfW * 1.25f);
            painter.drawLine(QPointF(bL.x, bL.y), QPointF(tip.x, tip.y));
            painter.drawLine(QPointF(bR.x, bR.y), QPointF(tip.x, tip.y));
            return;
        }
        if (ts == ArrowTipStyle::HollowOpen) {
            painter.setPen(QPen(qcol, lw, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter.setBrush(transparentBackground ? Qt::NoBrush : QBrush(Qt::white));
            QPolygonF h;
            h << QPointF(tip.x, tip.y)
              << QPointF(tip.x - dir.x * headLen + nrm.x * headHalfW * 1.3f, tip.y - dir.y * headLen + nrm.y * headHalfW * 1.3f)
              << QPointF(tip.x - dir.x * headLen - nrm.x * headHalfW * 1.3f, tip.y - dir.y * headLen - nrm.y * headHalfW * 1.3f);
            painter.drawPolygon(h);
            return;
        }
        painter.setPen(Qt::NoPen);
        painter.setBrush(qcol);
        QPolygonF h;
        if (ts == ArrowTipStyle::FishhookLeft || ts == ArrowTipStyle::FishhookRight) {
            float sign = (ts == ArrowTipStyle::FishhookLeft) ? 1.0f : -1.0f;
            Vec2 bTip = tip - dir * (headLen * 0.92f) + nrm * (headHalfW * 1.65f * sign);
            Vec2 root = tip - dir * (headLen * 0.62f);
            h << QPointF(tip.x, tip.y) << QPointF(bTip.x, bTip.y) << QPointF(root.x, root.y);
        } else if (ts == ArrowTipStyle::FilledTriangle) {
            h << QPointF(tip.x, tip.y)
              << QPointF(tip.x - dir.x * headLen + nrm.x * headHalfW * 1.25f, tip.y - dir.y * headLen + nrm.y * headHalfW * 1.25f)
              << QPointF(tip.x - dir.x * headLen - nrm.x * headHalfW * 1.25f, tip.y - dir.y * headLen - nrm.y * headHalfW * 1.25f);
        } else {
            Vec2 neck = tip - dir * (headLen * 0.76f);
            h << QPointF(tip.x, tip.y)
              << QPointF(tip.x - dir.x * headLen + nrm.x * headHalfW, tip.y - dir.y * headLen + nrm.y * headHalfW)
              << QPointF(neck.x, neck.y)
              << QPointF(tip.x - dir.x * headLen - nrm.x * headHalfW, tip.y - dir.y * headLen - nrm.y * headHalfW);
        }
        painter.drawPolygon(h);
    };

    // 2. Arrows, Graphic Straight Lines & Fixed-Angle Circular Arcs (90°/120°/180°/270°)!
    auto drawArcLengthPatternWorldPoly = [&](const std::vector<Vec2>& worldPoly,
                                             bool closedLoop,
                                             float lw,
                                             StrokePattern pat,
                                             const QColor& qcol) {
        if (worldPoly.size() < 2) return;
        if (pat == StrokePattern::Dashed) {
            auto pieces = computeArcLengthPatternPieces(worldPoly, closedLoop, pat, lw);
            QPainterPath dPath;
            for (const auto& sub : pieces.dashes) {
                if (sub.size() < 2) continue;
                dPath.moveTo(sub[0].x - originOffsetPt.x, sub[0].y - originOffsetPt.y);
                for (size_t i = 1; i < sub.size(); ++i) {
                    dPath.lineTo(sub[i].x - originOffsetPt.x, sub[i].y - originOffsetPt.y);
                }
            }
            painter.setPen(QPen(qcol, lw, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter.setBrush(Qt::NoBrush);
            painter.drawPath(dPath);
        } else if (pat == StrokePattern::Dotted) {
            auto pieces = computeArcLengthPatternPieces(worldPoly, closedLoop, pat, lw);
            float dotR = std::max(0.45f, lw * 0.59f);
            painter.setPen(Qt::NoPen);
            painter.setBrush(qcol);
            for (const Vec2& pt : pieces.dots) {
                painter.drawEllipse(QPointF(pt.x - originOffsetPt.x, pt.y - originOffsetPt.y), dotR, dotR);
            }
            painter.setBrush(Qt::NoBrush);
        } else {
            QPainterPath sPath;
            sPath.moveTo(worldPoly[0].x - originOffsetPt.x, worldPoly[0].y - originOffsetPt.y);
            for (size_t i = 1; i < worldPoly.size(); ++i) {
                sPath.lineTo(worldPoly[i].x - originOffsetPt.x, worldPoly[i].y - originOffsetPt.y);
            }
            if (closedLoop && worldPoly.size() >= 3) sPath.closeSubpath();
            painter.setPen(QPen(qcol, lw, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter.setBrush(Qt::NoBrush);
            painter.drawPath(sPath);
        }
    };

    for (const auto& ar : graph.arrows()) {
        float lw = ar.customLineWidthPt.value_or(style.lineWidthPt);
        ColorRGBA col = ar.customColor.value_or(style.defaultInkColor);
        QColor qcol = toQColor(col);
        painter.setPen(QPen(qcol, lw, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.setBrush(Qt::NoBrush);

        Vec2 p0 = ar.p0 - originOffsetPt;
        Vec2 p1 = ar.p1 - originOffsetPt;
        Vec2 p2 = ar.p2 - originOffsetPt;
        Vec2 p3 = ar.p3 - originOffsetPt;
        Vec2 tipTan = evalCubicBezierTangent(p0, p1, p2, p3, 1.0f);
        Vec2 tipNorm = tipTan.perp();
        float hScale = std::clamp(ar.headScale, 0.35f, 4.5f);
        float headLen = std::max(5.0f, lw * 8.0f) * hScale;
        float headHalfW = headLen * 0.36f;

        if (ar.kind == ArrowKind::HollowBlock) {
            float bodyHalfW = headHalfW * 0.65f;
            float wingHalfW = headHalfW * 1.55f;
            Vec2 neckPt = p3 - tipTan * headLen;
            QPolygonF blk;
            blk << QPointF(p0.x + tipNorm.x * bodyHalfW, p0.y + tipNorm.y * bodyHalfW)
                << QPointF(neckPt.x + tipNorm.x * bodyHalfW, neckPt.y + tipNorm.y * bodyHalfW)
                << QPointF(neckPt.x + tipNorm.x * wingHalfW, neckPt.y + tipNorm.y * wingHalfW)
                << QPointF(p3.x, p3.y)
                << QPointF(neckPt.x - tipNorm.x * wingHalfW, neckPt.y - tipNorm.y * wingHalfW)
                << QPointF(neckPt.x - tipNorm.x * bodyHalfW, neckPt.y - tipNorm.y * bodyHalfW)
                << QPointF(p0.x - tipNorm.x * bodyHalfW, p0.y - tipNorm.y * bodyHalfW);
            if (!transparentBackground) {
                painter.setPen(Qt::NoPen);
                painter.setBrush(QBrush(Qt::white));
                painter.drawPolygon(blk);
            }
            Vec2 wNeck = ar.p3 - tipTan * headLen;
            std::vector<Vec2> ring = {
                ar.p0 + tipNorm * bodyHalfW,
                wNeck + tipNorm * bodyHalfW,
                wNeck + tipNorm * wingHalfW,
                ar.p3,
                wNeck - tipNorm * wingHalfW,
                wNeck - tipNorm * bodyHalfW,
                ar.p0 - tipNorm * bodyHalfW
            };
            drawArcLengthPatternWorldPoly(ring, true, lw, ar.pattern, qcol);
            continue;
        }
        if (ar.kind == ArrowKind::Retrosynthetic) {
            Vec2 off = tipNorm * (lw * 2.2f);
            Vec2 wEndTrim = ar.p3 - tipTan * (headLen * 0.55f);
            drawArcLengthPatternWorldPoly({ar.p0 + off, wEndTrim + off}, false, lw, ar.pattern, qcol);
            drawArcLengthPatternWorldPoly({ar.p0 - off, wEndTrim - off}, false, lw, ar.pattern, qcol);
            painter.setPen(QPen(qcol, lw, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            Vec2 bL = p3 - tipTan * headLen + tipNorm * (headHalfW * 1.6f);
            Vec2 bR = p3 - tipTan * headLen - tipNorm * (headHalfW * 1.6f);
            painter.drawLine(QPointF(bL.x, bL.y), QPointF(p3.x, p3.y));
            painter.drawLine(QPointF(bR.x, bR.y), QPointF(p3.x, p3.y));
        } else if (ar.kind == ArrowKind::Equilibrium) {
            Vec2 off = tipNorm * (lw * 1.9f);
            drawArcLengthPatternWorldPoly({ar.p0 + off, ar.p3 + off}, false, lw, ar.pattern, qcol);
            drawArcLengthPatternWorldPoly({ar.p0 - off, ar.p3 - off}, false, lw, ar.pattern, qcol);
            painter.setPen(QPen(qcol, lw, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            Vec2 hTop = p3 + off - tipTan * (headLen * 0.85f) + tipNorm * (headHalfW * 1.2f);
            Vec2 hBot = p0 - off + tipTan * (headLen * 0.85f) - tipNorm * (headHalfW * 1.2f);
            painter.drawLine(QPointF(p3.x + off.x, p3.y + off.y), QPointF(hTop.x, hTop.y));
            painter.drawLine(QPointF(p0.x - off.x, p0.y - off.y), QPointF(hBot.x, hBot.y));
        } else {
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
                int segs = (ar.isLinear() && (ar.pattern == StrokePattern::Wavy || ar.pattern == StrokePattern::ZigZag))
                    ? std::max(8, int(std::round(distance(ar.p0, ar.p3) / 3.2f)))
                    : (ar.isLinear() ? 2 : 36);
                rawPoly.reserve(size_t(segs + 1));
                for (int i = 0; i <= segs; ++i) {
                    rawPoly.push_back(evalCubicBezier(ar.p0, ar.p1, ar.p2, ar.p3, float(i) / float(segs)));
                }
            }
            float trimS = headLen * arrowTipNeckTrimRatio(ar.startTip);
            float trimE = headLen * arrowTipNeckTrimRatio(ar.endTip);
            Vec2 dStart{}, dEnd{};
            auto poly = trimPolylineForArrowTips(rawPoly, trimS, trimE, &dStart, &dEnd);

            if ((ar.pattern == StrokePattern::Wavy || ar.pattern == StrokePattern::ZigZag) && poly.size() >= 2) {
                QPainterPath path;
                painter.setPen(QPen(qcol, lw, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                painter.setBrush(Qt::NoBrush);
                path.moveTo(poly[0].x - originOffsetPt.x, poly[0].y - originOffsetPt.y);
                float amp = std::max(1.1f, lw * 1.8f);
                for (size_t i = 1; i < poly.size(); ++i) {
                    Vec2 a = poly[i - 1] - originOffsetPt, b = poly[i] - originOffsetPt;
                    Vec2 mid = (a + b) * 0.5f + (b - a).normalized().perp() * (((i % 2) == 0) ? amp : -amp);
                    if (ar.pattern == StrokePattern::Wavy) path.quadTo(mid.x, mid.y, b.x, b.y);
                    else { path.lineTo(mid.x, mid.y); if (i + 1 == poly.size()) path.lineTo(b.x, b.y); }
                }
                painter.drawPath(path);
            } else if (!poly.empty()) {
                drawArcLengthPatternWorldPoly(poly, false, lw, ar.pattern, qcol);
            }

            if (ar.pattern == StrokePattern::NoGoCross || ar.pattern == StrokePattern::NoGoSlash) {
                Vec2 mid = ChemGraph::arrowAnchorMidpoint(ar) - originOffsetPt;
                Vec2 tanM = (p3 - p0).normalized();
                Vec2 nrmM = tanM.perp();
                float sz = std::max(4.0f, lw * 5.2f);
                painter.setPen(QPen(qcol, lw * 1.25f, Qt::SolidLine, Qt::RoundCap));
                if (ar.pattern == StrokePattern::NoGoCross) {
                    painter.drawLine(QPointF(mid.x - tanM.x * sz - nrmM.x * sz, mid.y - tanM.y * sz - nrmM.y * sz),
                                     QPointF(mid.x + tanM.x * sz + nrmM.x * sz, mid.y + tanM.y * sz + nrmM.y * sz));
                    painter.drawLine(QPointF(mid.x - tanM.x * sz + nrmM.x * sz, mid.y - tanM.y * sz + nrmM.y * sz),
                                     QPointF(mid.x + tanM.x * sz - nrmM.x * sz, mid.y + tanM.y * sz - nrmM.y * sz));
                } else {
                    for (float sOff : {-lw * 1.4f, lw * 1.4f}) {
                        Vec2 cM = mid + tanM * sOff;
                        painter.drawLine(QPointF(cM.x - tanM.x * sz * 0.45f + nrmM.x * sz, cM.y - tanM.y * sz * 0.45f + nrmM.y * sz),
                                         QPointF(cM.x + tanM.x * sz * 0.45f - nrmM.x * sz, cM.y + tanM.y * sz * 0.45f - nrmM.y * sz));
                    }
                }
            }

            if (ar.pusherDots > 0) {
                painter.setPen(Qt::NoPen);
                painter.setBrush(qcol);
                Vec2 srcBack = p0 + dStart * (lw * 2.8f);
                float dr = std::max(1.1f, lw * 1.55f);
                if (ar.pusherDots == 1) {
                    painter.drawEllipse(QPointF(srcBack.x, srcBack.y), dr, dr);
                } else {
                    Vec2 pPerp = dStart.perp() * (dr * 1.65f);
                    painter.drawEllipse(QPointF(srcBack.x - pPerp.x, srcBack.y - pPerp.y), dr, dr);
                    painter.drawEllipse(QPointF(srcBack.x + pPerp.x, srcBack.y + pPerp.y), dr, dr);
                }
            }

            Vec2 pFront = rawPoly.front() - originOffsetPt;
            Vec2 pBack  = rawPoly.back() - originOffsetPt;
            if (!poly.empty() && (ar.startTip == ArrowTipStyle::FishhookLeft || ar.startTip == ArrowTipStyle::FishhookRight)) {
                Vec2 nF = poly.front() - originOffsetPt;
                painter.setPen(QPen(qcol, lw, Qt::SolidLine, Qt::RoundCap));
                painter.drawLine(QPointF(nF.x, nF.y), QPointF(pFront.x, pFront.y));
            }
            if (!poly.empty() && (ar.endTip == ArrowTipStyle::FishhookLeft || ar.endTip == ArrowTipStyle::FishhookRight)) {
                Vec2 nB = poly.back() - originOffsetPt;
                painter.setPen(QPen(qcol, lw, Qt::SolidLine, Qt::RoundCap));
                painter.drawLine(QPointF(nB.x, nB.y), QPointF(pBack.x, pBack.y));
            }
            paintTip(pFront, dStart, lw, hScale, ar.startTip, qcol);
            paintTip(pBack, dEnd, lw, hScale, ar.endTip, qcol);
        }
    }

    // 2b. PenCurves, Brackets, Symbols, Captions & Aromatic Inner Circles for SVG/PDF/PNG/JPG fidelity!
    for (const auto& aromRing : graph.findAromaticSixRings()) {
        Vec2 sum{0.0f, 0.0f};
        for (uint32_t aid : aromRing) {
            if (const Atom* a = graph.findAtom(aid)) sum += (a->pos - originOffsetPt);
        }
        Vec2 c = sum / 6.0f;
        const Atom* a0 = graph.findAtom(aromRing[0]);
        float r = a0 ? distance(c, a0->pos - originOffsetPt) * 0.58f : style.fixedBondLengthPt * 0.58f;
        painter.setPen(QPen(toQColor(style.defaultInkColor), style.lineWidthPt));
        painter.setBrush(Qt::NoBrush);
        painter.drawEllipse(QPointF(c.x, c.y), r, r);
    }

    for (const auto& cvSrc : graph.curves()) {
        // Filled pen shapes: area already painted underneath (section 0c); draw the closed outline unless hidden
        const bool filledShape = (cvSrc.fill != FillStyle::None && cvSrc.anchors.size() >= 3);
        if (filledShape && cvSrc.hideOutline) continue;
        PenCurve cvLocal = cvSrc;
        if (filledShape) {
            cvLocal.closed = true;
            cvLocal.startTip = ArrowTipStyle::None;
            cvLocal.endTip = ArrowTipStyle::None;
        }
        const PenCurve& cv = cvLocal;
        auto rawPoly = samplePenCurvePolyline(cv, 32);
        if (rawPoly.size() < 2) continue;
        QColor qcol = toQColor(cv.color);
        float cvHScale = std::clamp(cv.headScale, 0.35f, 4.5f);
        float headLen = std::max(5.0f, cv.lineWidthPt * 8.0f) * cvHScale;
        float trimS = cv.closed ? 0.0f : (headLen * arrowTipNeckTrimRatio(cv.startTip));
        float trimE = cv.closed ? 0.0f : (headLen * arrowTipNeckTrimRatio(cv.endTip));
        Vec2 dStart{}, dEnd{};
        auto poly = trimPolylineForArrowTips(rawPoly, trimS, trimE, &dStart, &dEnd);

        if (cv.pattern == StrokePattern::Wavy && poly.size() >= 2) {
            painter.setPen(QPen(qcol, cv.lineWidthPt, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter.setBrush(Qt::NoBrush);
            QPainterPath path;
            path.moveTo(poly[0].x - originOffsetPt.x, poly[0].y - originOffsetPt.y);
            float amp = std::max(0.9f, cv.lineWidthPt * 1.3f);
            for (size_t i = 1; i < poly.size(); ++i) {
                Vec2 a = poly[i - 1] - originOffsetPt, b = poly[i] - originOffsetPt;
                Vec2 mid = (a + b) * 0.5f + (b - a).normalized().perp() * (((i % 2) == 0) ? amp : -amp);
                path.quadTo(mid.x, mid.y, b.x, b.y);
            }
            painter.drawPath(path);
        } else if (!poly.empty()) {
            drawArcLengthPatternWorldPoly(poly, cv.closed, cv.lineWidthPt, cv.pattern, qcol);
        }

        if (!cv.closed) {
            Vec2 pFront = rawPoly.front() - originOffsetPt;
            Vec2 pBack = rawPoly.back() - originOffsetPt;
            if (!poly.empty() && (cv.startTip == ArrowTipStyle::FishhookLeft || cv.startTip == ArrowTipStyle::FishhookRight)) {
                Vec2 nF = poly.front() - originOffsetPt;
                painter.setPen(QPen(qcol, cv.lineWidthPt, Qt::SolidLine, Qt::RoundCap));
                painter.drawLine(QPointF(nF.x, nF.y), QPointF(pFront.x, pFront.y));
            }
            if (!poly.empty() && (cv.endTip == ArrowTipStyle::FishhookLeft || cv.endTip == ArrowTipStyle::FishhookRight)) {
                Vec2 nB = poly.back() - originOffsetPt;
                painter.setPen(QPen(qcol, cv.lineWidthPt, Qt::SolidLine, Qt::RoundCap));
                painter.drawLine(QPointF(nB.x, nB.y), QPointF(pBack.x, pBack.y));
            }
            paintTip(pFront, dStart, cv.lineWidthPt, cvHScale, cv.startTip, qcol);
            paintTip(pBack, dEnd, cv.lineWidthPt, cvHScale, cv.endTip, qcol);
        }
    }

    for (const auto& br : graph.brackets()) {
        QColor qcol = toQColor(br.color);
        painter.setBrush(Qt::NoBrush);
        BracketMetrics bm = computeBracketMetrics(br);
        float x0 = bm.x0 - originOffsetPt.x, x1 = bm.x1 - originOffsetPt.x;
        float y0 = bm.y0 - originOffsetPt.y, y1 = bm.y1 - originOffsetPt.y;
        float ym = bm.ym - originOffsetPt.y;

        if (br.style == BracketStyle::Round) {
            painter.setPen(QPen(qcol, br.lineWidthPt, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            float bow = bm.roundBowPt;
            QPainterPath bPath;
            bPath.moveTo(x0 + bow, y0);
            bPath.quadTo(x0 - bow, ym, x0 + bow, y1);
            bPath.moveTo(x1 - bow, y0);
            bPath.quadTo(x1 + bow, ym, x1 - bow, y1);
            painter.drawPath(bPath);
        } else if (br.style == BracketStyle::Curly) {
            painter.setPen(QPen(qcol, br.lineWidthPt, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            float d = bm.curlHalfDepthPt;
            float r = bm.curlCornerRadiusPt;
            float xL = x0 + d;
            float xR = x1 - d;
            QPainterPath bPath;
            // Left curly brace {
            bPath.moveTo(xL + d, y0);
            bPath.quadTo(xL, y0, xL, y0 + r);
            if (ym - r > y0 + r + 1e-3f) bPath.lineTo(xL, ym - r);
            bPath.quadTo(xL, ym, xL - d, ym);
            bPath.quadTo(xL, ym, xL, ym + r);
            if (y1 - r > ym + r + 1e-3f) bPath.lineTo(xL, y1 - r);
            bPath.quadTo(xL, y1, xL + d, y1);
            // Right curly brace }
            bPath.moveTo(xR - d, y0);
            bPath.quadTo(xR, y0, xR, y0 + r);
            if (ym - r > y0 + r + 1e-3f) bPath.lineTo(xR, ym - r);
            bPath.quadTo(xR, ym, xR + d, ym);
            bPath.quadTo(xR, ym, xR, ym + r);
            if (y1 - r > ym + r + 1e-3f) bPath.lineTo(xR, y1 - r);
            bPath.quadTo(xR, y1, xR - d, y1);
            painter.drawPath(bPath);
        } else {
            painter.setPen(QPen(qcol, br.lineWidthPt, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
            float lip = bm.squareLipPt;
            painter.drawLine(QPointF(x0 + lip, y0), QPointF(x0, y0));
            painter.drawLine(QPointF(x0, y0), QPointF(x0, y1));
            painter.drawLine(QPointF(x0, y1), QPointF(x0 + lip, y1));
            painter.drawLine(QPointF(x1 - lip, y0), QPointF(x1, y0));
            painter.drawLine(QPointF(x1, y0), QPointF(x1, y1));
            painter.drawLine(QPointF(x1, y1), QPointF(x1 - lip, y1));
        }
        if (!br.topRightSuperscript.empty()) {
            drawTextOrPath({x1 + 2.5f, y0 + 5.0f}, subFont, QString::fromStdString(br.topRightSuperscript), qcol);
        }
        if (!br.bottomRightSubscript.empty()) {
            drawTextOrPath({x1 + 2.5f, y1 + 1.0f}, subFont, QString::fromStdString(br.bottomRightSubscript), qcol);
        }
    }

    // 2c. Scalable Chemical Symbols (⊕, ⊖, •, ••, ‡)
    for (const auto& sym : graph.symbols()) {
        Vec2 c = sym.pos - originOffsetPt;
        float sc = std::clamp(sym.sizePt / 9.5f, 0.35f, 5.5f);
        float lw = std::max(0.45f, sym.lineWidthPt * std::sqrt(sc));
        QColor qcol = toQColor(sym.color);
        painter.setPen(QPen(qcol, lw, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.setBrush(Qt::NoBrush);
        switch (sym.kind) {
            case ChemSymbolKind::PlusCircle: {
                float r = 3.8f * sc;
                painter.drawEllipse(QPointF(c.x, c.y), r, r);
                painter.drawLine(QPointF(c.x - r * 0.56f, c.y), QPointF(c.x + r * 0.56f, c.y));
                painter.drawLine(QPointF(c.x, c.y - r * 0.56f), QPointF(c.x, c.y + r * 0.56f));
                break;
            }
            case ChemSymbolKind::MinusCircle: {
                float r = 3.8f * sc;
                painter.drawEllipse(QPointF(c.x, c.y), r, r);
                painter.drawLine(QPointF(c.x - r * 0.56f, c.y), QPointF(c.x + r * 0.56f, c.y));
                break;
            }
            case ChemSymbolKind::RadicalDot: {
                painter.setPen(Qt::NoPen);
                painter.setBrush(qcol);
                painter.drawEllipse(QPointF(c.x, c.y), 1.35f * sc, 1.35f * sc);
                break;
            }
            case ChemSymbolKind::LonePairDots: {
                Vec2 perpDir = Vec2{std::cos(sym.angleRad), std::sin(sym.angleRad)}.perp() * (1.9f * sc);
                painter.setPen(Qt::NoPen);
                painter.setBrush(qcol);
                painter.drawEllipse(QPointF(c.x - perpDir.x, c.y - perpDir.y), 1.15f * sc, 1.15f * sc);
                painter.drawEllipse(QPointF(c.x + perpDir.x, c.y + perpDir.y), 1.15f * sc, 1.15f * sc);
                break;
            }
            case ChemSymbolKind::DoubleDagger: {
                float hh = 4.4f * sc, bw = 2.6f * sc;
                painter.drawLine(QPointF(c.x, c.y - hh), QPointF(c.x, c.y + hh));
                painter.drawLine(QPointF(c.x - bw, c.y - hh * 0.45f), QPointF(c.x + bw, c.y - hh * 0.45f));
                painter.drawLine(QPointF(c.x - bw, c.y + hh * 0.40f), QPointF(c.x + bw, c.y + hh * 0.40f));
                break;
            }
            case ChemSymbolKind::NewmanBackDisc: {
                painter.setBrush(transparentBackground ? Qt::NoBrush : QBrush(Qt::white));
                painter.drawEllipse(QPointF(c.x, c.y), 7.2f * sc, 7.2f * sc);
                break;
            }
            case ChemSymbolKind::PartialPlus:
            case ChemSymbolKind::PartialMinus: {
                std::string sTxt = (sym.kind == ChemSymbolKind::PartialPlus) ? "δ+" : "δ−";
                drawRichChemLine(sTxt, c, true, style.fontFamily, sym.sizePt * 0.96f, false, false,
                                 TextScriptMode::Normal, false, false, qcol);
                break;
            }
            case ChemSymbolKind::RadicalCation:
            case ChemSymbolKind::RadicalAnion: {
                painter.setPen(Qt::NoPen);
                painter.setBrush(qcol);
                painter.drawEllipse(QPointF(c.x - 2.3f * sc, c.y), 1.25f * sc, 1.25f * sc);
                painter.setPen(QPen(qcol, lw, Qt::SolidLine, Qt::RoundCap));
                float px = c.x + 2.3f * sc;
                painter.drawLine(QPointF(px - 2.0f * sc, c.y), QPointF(px + 2.0f * sc, c.y));
                if (sym.kind == ChemSymbolKind::RadicalCation) {
                    painter.drawLine(QPointF(px, c.y - 2.0f * sc), QPointF(px, c.y + 2.0f * sc));
                }
                break;
            }
            case ChemSymbolKind::LonePairBar: {
                Vec2 perpDir = Vec2{std::cos(sym.angleRad), std::sin(sym.angleRad)}.perp() * (3.2f * sc);
                painter.setPen(QPen(qcol, std::max(lw * 2.2f, 1.45f * sc), Qt::SolidLine, Qt::FlatCap));
                painter.drawLine(QPointF(c.x - perpDir.x, c.y - perpDir.y), QPointF(c.x + perpDir.x, c.y + perpDir.y));
                break;
            }
            case ChemSymbolKind::Asterisk: {
                float r = 2.9f * sc;
                for (int k = 0; k < 3; ++k) {
                    float a = float(k) * (kPi / 3.0f) - kPi * 0.5f;
                    Vec2 d{std::cos(a) * r, std::sin(a) * r};
                    painter.drawLine(QPointF(c.x - d.x, c.y - d.y), QPointF(c.x + d.x, c.y + d.y));
                }
                break;
            }
        }
    }

    for (const auto& tc : graph.captions()) {
        if (skip.skipCaptionId != 0 && tc.id == skip.skipCaptionId) continue;
        QColor qcol = toQColor(tc.color);
        const std::string& capFam = tc.fontFamily.empty() ? style.fontFamily : tc.fontFamily;
        const QString qFam = QString::fromStdString(capFam.empty() ? "Arial" : capFam);
        const CaptionLayout capLay = layoutTextCaption(tc, style.fontFamily, globalAutoSubscript);
        bool hasRot = std::abs(tc.angleRad) > 1e-4f;
        if (hasRot) {
            Vec2 piv = capLay.boxRect.center() - originOffsetPt;
            painter.save();
            painter.translate(piv.x, piv.y);
            painter.rotate(double(tc.angleRad * kRadToDeg));
            painter.translate(-piv.x, -piv.y);
        }
        constexpr double kCapPrecScale = 8.0;
        for (const auto& ln : capLay.lines) {
            for (const auto& run : ln.runs) {
                if (run.utf8Text.empty()) continue;
                QString piece = QString::fromUtf8(run.utf8Text.data(), static_cast<qsizetype>(run.utf8Text.size()));
                QFont f(qFam);
                f.setPixelSize(std::max(12, int(std::round(double(run.scalePt) * kCapPrecScale))));
                f.setBold(run.bold);
                f.setItalic(run.italic);
                painter.save();
                painter.translate(double(tc.pos.x + run.xPt - originOffsetPt.x),
                                  double(ln.baselineY + run.yShiftPt - originOffsetPt.y));
                painter.scale(1.0 / kCapPrecScale, 1.0 / kCapPrecScale);
                drawTextOrPath({0.0f, 0.0f}, f, piece, qcol);
                painter.restore();
            }
        }
        if (hasRot) painter.restore();
    }

    // Helper for legacy unmigrated upright '(' + italic R/S/E/Z + upright ')'
    auto paintStereoDescriptor = [&](Vec2 centerPt, const std::string& desc) {
        if (desc.empty()) return;
        QColor sc(0x03, 0x69, 0xA1);
        QFontMetricsF ufm(uprightDescFont);
        QFontMetricsF ifm(italicFont);
        float totalW = 0.0f;
        for (char c : desc) {
            bool it = (c == 'R' || c == 'S' || c == 'E' || c == 'Z');
            totalW += float((it ? ifm : ufm).horizontalAdvance(QChar(c)));
        }
        float cx = centerPt.x - totalW * 0.5f;
        float cy = centerPt.y + float(ufm.capHeight()) * 0.5f;
        for (char c : desc) {
            bool it = (c == 'R' || c == 'S' || c == 'E' || c == 'Z');
            drawTextOrPath({cx, cy}, it ? italicFont : uprightDescFont, QString(QChar(c)), sc);
            cx += float((it ? ifm : ufm).horizontalAdvance(QChar(c)));
        }
    };

    // 3. Atom labels, [n] atom-mapping badges & CIP descriptors
    for (const auto& a : graph.atoms()) {
        Vec2 p = a.pos - originOffsetPt;
        if (a.atomMapNumber > 0) {
            QString mapStr = QString::number(a.atomMapNumber);
            QRectF mb(p.x + 3.2f, p.y - 10.5f, 6.2f + 4.4f * mapStr.size(), 8.4f);
            painter.setPen(QPen(QColor(0x47, 0x55, 0x69), 0.55));
            painter.setBrush(QColor(248, 250, 252, 235));
            painter.drawRoundedRect(mb, 1.6, 1.6);
            drawRichChemLine(mapStr.toStdString(), {float(mb.center().x()), float(mb.center().y())}, true,
                             style.fontFamily, 6.6f, true, false, TextScriptMode::Normal, false, false, QColor(0x0F, 0x17, 0x2A));
        }
        if (!a.hideAutoStereo && !a.stereoLabel.empty() && !graph.findStereoCaptionForAtom(a.id)) {
            Vec2 openDir = graph.computeSproutDirection(a.id);
            paintStereoDescriptor(p + openDir * (style.fontSizePt * 0.92f), a.stereoLabel);
        }
        if (skip.skipAtomLabelId != 0 && a.id == skip.skipAtomLabelId) continue;

        std::string label;
        ChemGraph::AtomAnchorLayout anchor;
        if (!graph.formatAtomLabel(a.id, label, nullptr, &anchor)) continue;

        ColorRGBA baseCol = a.customColor.value_or(
            style.colorHeteroatoms ? elementInfo(a.atomicNumber).cpkColor : style.defaultInkColor);
        ColorRGBA col = applyDepthShade(baseCol, a.posZ, a.depthShade3D);
        QColor qcol = toQColor(col);
        const std::string& afam = a.customFontFamily.empty() ? style.fontFamily : a.customFontFamily;
        float afs = (a.customFontSizePt > 1.0f) ? a.customFontSizePt : style.fontSizePt;
        bool aAutoSub = a.autoSubscriptOverride.value_or(globalAutoSubscript);
        drawRichChemLine(label, p, true, afam, afs, a.bold, a.italic, a.scriptMode, aAutoSub, true, qcol, anchor);
        if (anchor.stackedHydrogenSide != 0) {
            drawRichChemLine(anchor.stackedHydrogenMarkup, anchor.stackedHydrogenCenter(p, afs), true,
                             afam, afs, a.bold, a.italic, a.scriptMode, aAutoSub, false, qcol);
        }
    }

    for (const auto& b : graph.bonds()) {
        if (b.hideAutoStereo || b.stereoLabel.empty() || graph.findStereoCaptionForBond(b.id)) continue;
        const Atom* a0 = graph.findAtom(b.atomA);
        const Atom* a1 = graph.findAtom(b.atomB);
        if (a0 && a1) {
            Vec2 mid = ((a0->pos + a1->pos) * 0.5f) - originOffsetPt;
            Vec2 nrm = (a1->pos - a0->pos).normalized().perp();
            paintStereoDescriptor(mid - nrm * (style.fontSizePt * 0.85f), b.stereoLabel);
        }
    }

    // 4. Foreground embedded raster images (zOrder > 0, above chemistry)
    paintEmbeddedImages(true);
}

struct ParsedV2000Atom {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    uint8_t atomicNumber = 6;
    uint8_t isotope = 0;
    int8_t charge = 0;
    uint8_t radicalCode = 0; // MDL V2000 M  RAD (0 = none, 1 = singlet 2e-, 2 = doublet 1e-, 3 = triplet 2e-)
    int valenceCode = 0; // MDL V2000 cols 49..51 (0 = default, 15 = 0 explicit valence, 1..14 = explicit total valence)
};

struct ParsedV2000Bond {
    int a1 = 0; // 0-based
    int a2 = 0; // 0-based
    int order = 1; // 1, 2, 3, 4 (aromatic)
    int stereo = 0; // 0=none, 1=up, 4=either, 6=down
};

struct ParsedV2000Mol {
    std::vector<ParsedV2000Atom> atoms;
    std::vector<ParsedV2000Bond> bonds;
};

static std::string trimMolField(std::string_view sv) {
    size_t b = 0, e = sv.size();
    while (b < e && (sv[b] == ' ' || sv[b] == '\t' || sv[b] == '\r' || sv[b] == '\n')) ++b;
    while (e > b && (sv[e - 1] == ' ' || sv[e - 1] == '\t' || sv[e - 1] == '\r' || sv[e - 1] == '\n')) --e;
    return std::string(sv.substr(b, e - b));
}

static bool parseV2000Mol(const std::string& molText, ParsedV2000Mol& out) {
    out = ParsedV2000Mol{};
    std::vector<std::string> lines;
    std::istringstream iss(molText);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(line);
        if (line == "$$$$") break;
    }

    int countsIdx = -1;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (lines[i].find("V2000") != std::string::npos && lines[i].size() >= 6) {
            countsIdx = int(i);
            break;
        }
    }
    if (countsIdx < 0) return false;

    int na = 0, nb = 0;
    try {
        na = std::stoi(trimMolField(std::string_view(lines[size_t(countsIdx)]).substr(0, 3)));
        nb = std::stoi(trimMolField(std::string_view(lines[size_t(countsIdx)]).substr(3, 3)));
    } catch (...) {
        return false;
    }
    if (na <= 0 || nb < 0 || countsIdx + 1 + na + nb > int(lines.size())) return false;

    out.atoms.resize(size_t(na));
    for (int i = 0; i < na; ++i) {
        const std::string& al = lines[size_t(countsIdx + 1 + i)];
        if (al.size() < 34) return false;
        ParsedV2000Atom pa;
        try {
            pa.x = std::stof(trimMolField(std::string_view(al).substr(0, 10)));
            pa.y = std::stof(trimMolField(std::string_view(al).substr(10, 10)));
            pa.z = std::stof(trimMolField(std::string_view(al).substr(20, 10)));
        } catch (...) {
            return false;
        }
        std::string sym = trimMolField(std::string_view(al).substr(31, std::min<size_t>(3, al.size() - 31)));
        uint8_t z = 6, iso = 0;
        parseElementOrHydrogenIsotope(sym, z, iso);
        pa.atomicNumber = z;
        pa.isotope = iso;
        if (al.size() >= 39) {
            std::string chgStr = trimMolField(std::string_view(al).substr(36, 3));
            if (!chgStr.empty()) {
                int code = std::atoi(chgStr.c_str());
                switch (code) {
                    case 1: pa.charge = +3; break;
                    case 2: pa.charge = +2; break;
                    case 3: pa.charge = +1; break;
                    case 5: pa.charge = -1; break;
                    case 6: pa.charge = -2; break;
                    case 7: pa.charge = -3; break;
                    default: break;
                }
            }
        }
        if (al.size() >= 51) {
            std::string valStr = trimMolField(std::string_view(al).substr(48, 3));
            if (!valStr.empty()) {
                int vcode = std::atoi(valStr.c_str());
                if ((vcode >= 1 && vcode <= 14) || vcode == 15) {
                    pa.valenceCode = vcode;
                }
            }
        }
        out.atoms[size_t(i)] = pa;
    }

    out.bonds.reserve(size_t(nb));
    for (int i = 0; i < nb; ++i) {
        const std::string& bl = lines[size_t(countsIdx + 1 + na + i)];
        if (bl.size() < 9) return false;
        ParsedV2000Bond pb;
        try {
            pb.a1 = std::stoi(trimMolField(std::string_view(bl).substr(0, 3))) - 1;
            pb.a2 = std::stoi(trimMolField(std::string_view(bl).substr(3, 3))) - 1;
            pb.order = std::stoi(trimMolField(std::string_view(bl).substr(6, 3)));
            if (bl.size() >= 12) {
                std::string stStr = trimMolField(std::string_view(bl).substr(9, 3));
                if (!stStr.empty()) pb.stereo = std::stoi(stStr);
            }
        } catch (...) {
            return false;
        }
        if (pb.a1 >= 0 && pb.a1 < na && pb.a2 >= 0 && pb.a2 < na && pb.a1 != pb.a2) {
            out.bonds.push_back(pb);
        }
    }

    bool sawMChg = false;
    for (size_t i = size_t(countsIdx + 1 + na + nb); i < lines.size(); ++i) {
        const std::string& ln = lines[i];
        if (ln.rfind("M  END", 0) == 0) break;
        if (ln.rfind("M  CHG", 0) == 0 && ln.size() >= 9) {
            if (!sawMChg) {
                for (auto& a : out.atoms) a.charge = 0;
                sawMChg = true;
            }
            std::istringstream ls(ln.substr(6));
            int cnt = 0;
            ls >> cnt;
            for (int k = 0; k < cnt; ++k) {
                int idx = 0, val = 0;
                if (ls >> idx >> val && idx >= 1 && idx <= na) {
                    out.atoms[size_t(idx - 1)].charge = static_cast<int8_t>(std::clamp(val, -4, 4));
                }
            }
        } else if (ln.rfind("M  ISO", 0) == 0 && ln.size() >= 9) {
            std::istringstream ls(ln.substr(6));
            int cnt = 0;
            ls >> cnt;
            for (int k = 0; k < cnt; ++k) {
                int idx = 0, val = 0;
                if (ls >> idx >> val && idx >= 1 && idx <= na && val >= 0 && val <= 255) {
                    out.atoms[size_t(idx - 1)].isotope = static_cast<uint8_t>(val);
                }
            }
        } else if (ln.rfind("M  RAD", 0) == 0 && ln.size() >= 9) {
            std::istringstream ls(ln.substr(6));
            int cnt = 0;
            ls >> cnt;
            for (int k = 0; k < cnt; ++k) {
                int idx = 0, val = 0;
                if (ls >> idx >> val && idx >= 1 && idx <= na && val >= 1 && val <= 3) {
                    out.atoms[size_t(idx - 1)].radicalCode = static_cast<uint8_t>(val);
                }
            }
        }
    }
    return !out.atoms.empty();
}

static std::string writeGraphToV2000Mol(const ChemGraph& rawGraph,
                                        float bondLengthPt,
                                        bool expandNicknames,
                                        std::unordered_map<uint32_t, int>* outAtomIdToZeroIdx = nullptr) {
    ChemGraph expandedStorage;
    const ChemGraph* gPtr = &rawGraph;
    if (expandNicknames) {
        expandedStorage = rawGraph;
        expandedStorage.expandAllNicknames(bondLengthPt);
        gPtr = &expandedStorage;
    }
    const ChemGraph& graph = *gPtr;

    const float invScale = 1.5f / std::max(1.0f, bondLengthPt);
    std::vector<const Atom*> stdAtoms;
    std::unordered_map<uint32_t, int> idToIdx1; // 1-based
    for (const auto& a : graph.atoms()) {
        if (a.atomicNumber == 0 || a.nodeKind != SpecialNodeKind::StandardAtom) continue;
        int idx0 = int(stdAtoms.size());
        stdAtoms.push_back(&a);
        idToIdx1[a.id] = idx0 + 1;
        if (outAtomIdToZeroIdx) (*outAtomIdToZeroIdx)[a.id] = idx0;
    }
    if (stdAtoms.empty()) return {};

    struct MolBondOut { int a1; int a2; int ord; int stereo; };
    std::vector<MolBondOut> molBonds;
    std::vector<int> exportedBondSum(stdAtoms.size(), 0);
    std::vector<int> exportedAromCount(stdAtoms.size(), 0);
    for (const auto& b : graph.bonds()) {
        auto it0 = idToIdx1.find(b.atomA);
        auto it1 = idToIdx1.find(b.atomB);
        if (it0 == idToIdx1.end() || it1 == idToIdx1.end()) continue;
        int ord = 1;
        if (b.order == BondOrder::Double) ord = 2;
        else if (b.order == BondOrder::Triple) ord = 3;
        else if (b.order == BondOrder::Aromatic) ord = 4;

        const size_t i0 = size_t(it0->second - 1);
        const size_t i1 = size_t(it1->second - 1);
        if (ord == 4) {
            ++exportedAromCount[i0];
            ++exportedAromCount[i1];
        } else {
            exportedBondSum[i0] += ord;
            exportedBondSum[i1] += ord;
        }

        int beginIdx = it0->second;
        int endIdx = it1->second;
        int stereo = 0;
        if (b.stereo == BondStereo::SolidWedge) {
            stereo = 1;
        } else if (b.stereo == BondStereo::SolidWedgeRev) {
            std::swap(beginIdx, endIdx);
            stereo = 1;
        } else if (b.stereo == BondStereo::HashedWedge) {
            stereo = 6;
        } else if (b.stereo == BondStereo::HashedWedgeRev) {
            std::swap(beginIdx, endIdx);
            stereo = 6;
        } else if (b.stereo == BondStereo::Wavy) {
            stereo = 4;
        } else if (b.stereo == BondStereo::CrossedDouble && b.order == BondOrder::Double) {
            stereo = 3;
        }
        molBonds.push_back({beginIdx, endIdx, ord, stereo});
    }
    for (size_t i = 0; i < stdAtoms.size(); ++i) {
        if (exportedAromCount[i] >= 3) exportedBondSum[i] += 4;
        else if (exportedAromCount[i] == 2) exportedBondSum[i] += 3;
        else if (exportedAromCount[i] == 1) exportedBondSum[i] += 2;
    }

    // For aromatic heteroatoms with explicit hydrogens (e.g. pyrrole [nH] with 2 aromatic bonds and 1 H),
    // MDL V2000 cannot disambiguate lone-pair-donating [nH] from pyridine-like n via bond-type 4 + valence alone;
    // emitting explicit H atom(s) guarantees lossless Open Babel kekulization ([nH]1cccc1) and clean MOL reload!
    struct ExtraExplicitH { Vec2 pos; float posZ; };
    std::vector<ExtraExplicitH> extraHs;
    std::vector<bool> skipValenceField(stdAtoms.size(), false);
    for (size_t i = 0; i < stdAtoms.size(); ++i) {
        const Atom* a = stdAtoms[i];
        if (a->customLabel.empty() && a->explicitHydrogens.has_value() && *a->explicitHydrogens > 0 &&
            a->atomicNumber != 6 && exportedAromCount[i] >= 2) {
            const int nH = std::clamp(int(*a->explicitHydrogens), 1, 4);
            Vec2 nbSum{0.0f, 0.0f};
            int nbCnt = 0;
            for (uint32_t nid : graph.neighborAtoms(a->id)) {
                if (const Atom* na = graph.findAtom(nid)) {
                    nbSum += (na->pos - a->pos);
                    ++nbCnt;
                }
            }
            Vec2 outDir{0.0f, -1.0f};
            if (nbCnt > 0 && nbSum.length() > 1e-3f) {
                outDir = (nbSum * (-1.0f)).normalized();
            }
            const float hLen = (bondLengthPt > 1e-3f) ? bondLengthPt : 14.4f;
            for (int k = 0; k < nH; ++k) {
                const float spread = (nH == 1) ? 0.0f : ((float(k) - 0.5f * float(nH - 1)) * 0.45f);
                const float cs = std::cos(spread), sn = std::sin(spread);
                const Vec2 dir{outDir.x * cs - outDir.y * sn, outDir.x * sn + outDir.y * cs};
                extraHs.push_back({a->pos + dir * hLen, a->posZ});
                const int hIdx1 = int(stdAtoms.size() + extraHs.size());
                molBonds.push_back({int(i + 1), hIdx1, 1, 0});
            }
            skipValenceField[i] = true;
        }
    }

    // MDL V2000 counts line reserves exactly 3 columns (max 999) for atom and bond counts.
    if (stdAtoms.size() + extraHs.size() > 999 || molBonds.size() > 999) {
        return {};
    }

    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss << "\n JChemDraft2D\n\n";
    oss << std::setw(3) << (stdAtoms.size() + extraHs.size())
        << std::setw(3) << molBonds.size()
        << "  0  0  0  0  0  0  0  0999 V2000\n";

    std::vector<std::pair<int, int>> chgEntries;
    std::vector<std::pair<int, int>> radEntries;
    std::vector<std::pair<int, int>> isoEntries;
    oss << std::fixed << std::setprecision(4);
    for (size_t i = 0; i < stdAtoms.size(); ++i) {
        const Atom* a = stdAtoms[i];
        const char* sym = elementInfo(a->atomicNumber).symbol;
        const int effCharge = graph.effectiveAtomCharge(a->id);
        const int radElectrons = graph.effectiveAtomRadicalElectrons(a->id);
        int molValenceField = 0;
        if (!skipValenceField[i] && a->customLabel.empty() && a->explicitHydrogens.has_value()) {
            // Compute V2000 total valence against the ACTUAL exported V2000 bond orders (e.g. dashed bonds
            // serialize as single bonds in V2000) so reload recovers the exact explicit H count!
            const int totalVal = exportedBondSum[i] + std::max(0, int(*a->explicitHydrogens));
            molValenceField = (totalVal == 0) ? 15 : std::clamp(totalVal, 1, 14);
        }
        oss << std::setw(10) << (a->pos.x * invScale)
            << std::setw(10) << (-a->pos.y * invScale)
            << std::setw(10) << (a->posZ * invScale)
            << ' ' << std::left << std::setw(3) << sym << std::right
            << " 0  0  0  0  0" << std::setw(3) << molValenceField << "  0  0  0  0  0  0\n";
        if (effCharge != 0) chgEntries.push_back({int(i + 1), effCharge});
        if (a->radicalSpinCode == 1) {
            radEntries.push_back({int(i + 1), 1});
        } else if (a->radicalSpinCode == 3 || radElectrons >= 2) {
            radEntries.push_back({int(i + 1), 3});
        } else if (radElectrons == 1) {
            radEntries.push_back({int(i + 1), 2});
        }
        if (a->isotope > 0) isoEntries.push_back({int(i + 1), int(a->isotope)});
    }
    for (const auto& eh : extraHs) {
        oss << std::setw(10) << (eh.pos.x * invScale)
            << std::setw(10) << (-eh.pos.y * invScale)
            << std::setw(10) << (eh.posZ * invScale)
            << " H   0  0  0  0  0  0  0  0  0  0  0  0\n";
    }
    for (const auto& mb : molBonds) {
        oss << std::setw(3) << mb.a1
            << std::setw(3) << mb.a2
            << std::setw(3) << mb.ord
            << std::setw(3) << mb.stereo
            << "  0  0  0\n";
    }
    auto writePropLines = [&](const char* tag, const std::vector<std::pair<int, int>>& entries) {
        for (size_t p = 0; p < entries.size(); p += 8) {
            size_t cnt = std::min<size_t>(8, entries.size() - p);
            oss << tag << std::setw(3) << cnt;
            for (size_t k = 0; k < cnt; ++k) {
                oss << std::setw(4) << entries[p + k].first << std::setw(4) << entries[p + k].second;
            }
            oss << '\n';
        }
    };
    writePropLines("M  CHG", chgEntries);
    writePropLines("M  RAD", radEntries);
    writePropLines("M  ISO", isoEntries);
    oss << "M  END\n";
    return oss.str();
}

static bool populateGraphFromV2000Mol(ChemGraph& graph,
                                      const ParsedV2000Mol& parsedIn,
                                      Vec2 targetCenterPt,
                                      float targetBondLengthPt,
                                      std::optional<std::chrono::steady_clock::time_point> layoutDeadline = std::nullopt,
                                      bool failOnZeroDLayoutFailure = false) {
    if (parsedIn.atoms.empty()) return false;

    ParsedV2000Mol mol = parsedIn;
    auto hasNonZero2D = [](const ParsedV2000Mol& m) {
        for (const auto& a : m.atoms) {
            if (std::abs(a.x) > 1e-4f || std::abs(a.y) > 1e-4f) return true;
        }
        return false;
    };
    const bool has2D = hasNonZero2D(mol);
    if (!has2D && mol.atoms.size() > 1) {
        // Generate 2D layout via external obabel CLI when a loaded MOL has 0D coordinates
        ChemGraph tmpG;
        std::vector<uint32_t> tmpIds(mol.atoms.size(), 0);
        for (size_t i = 0; i < mol.atoms.size(); ++i) {
            uint32_t aid = tmpG.addAtom({0.0f, 0.0f}, mol.atoms[i].atomicNumber);
            if (Atom* ma = tmpG.findAtomMutable(aid)) {
                ma->isotope = mol.atoms[i].isotope;
                ma->charge = mol.atoms[i].charge;
            }
            tmpIds[i] = aid;
        }
        for (const auto& b : mol.bonds) {
            BondOrder ord = (b.order == 2) ? BondOrder::Double : ((b.order == 3) ? BondOrder::Triple : ((b.order == 4) ? BondOrder::Aromatic : BondOrder::Single));
            BondStereo st = (b.stereo == 1) ? BondStereo::SolidWedge
                          : ((b.stereo == 6) ? BondStereo::HashedWedge
                          : ((b.stereo == 4) ? BondStereo::Wavy
                          : ((b.order == 2 && b.stereo == 3) ? BondStereo::CrossedDouble : BondStereo::Plain)));
            tmpG.addBond(tmpIds[size_t(b.a1)], tmpIds[size_t(b.a2)], ord, st);
        }
        // Preserve parsed V2000 valence codes when sending 0D MOL to obabel --gen2d
        for (size_t i = 0; i < mol.atoms.size(); ++i) {
            const int vc = mol.atoms[i].valenceCode;
            if (vc == 0) continue;
            if (Atom* ma = tmpG.findAtomMutable(tmpIds[i])) {
                const int targetVal = (vc == 15) ? 0 : std::clamp(vc, 1, 14);
                ma->explicitHydrogens = static_cast<int8_t>(std::clamp(targetVal - tmpG.bondOrderSum(tmpIds[i]), 0, 8));
            }
        }
        const std::string molInput = writeGraphToV2000Mol(tmpG, targetBondLengthPt, false);
        int timeoutMs = 15000;
        if (layoutDeadline) {
            auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(
                *layoutDeadline - std::chrono::steady_clock::now()).count();
            timeoutMs = static_cast<int>(rem);
        }
        bool layoutSucceeded = false;
        std::string molOut;
        if (timeoutMs > 0 && IoChemBridge::runObabelCli({"-imol", "-omol", "--gen2d"}, molInput, molOut, nullptr, timeoutMs)) {
            ParsedV2000Mol laidOut;
            if (parseV2000Mol(molOut, laidOut) && !laidOut.atoms.empty() && hasNonZero2D(laidOut)) {
                if (laidOut.atoms.size() == mol.atoms.size()) {
                    // Copy generated 2D coordinates back onto the parsed atoms without losing parsed valence/isotope/charge!
                    for (size_t i = 0; i < mol.atoms.size(); ++i) {
                        mol.atoms[i].x = laidOut.atoms[i].x;
                        mol.atoms[i].y = laidOut.atoms[i].y;
                        mol.atoms[i].z = laidOut.atoms[i].z;
                    }
                    if (laidOut.bonds.size() == mol.bonds.size()) {
                        for (size_t i = 0; i < mol.bonds.size(); ++i) {
                            if (mol.bonds[i].stereo == 0 && laidOut.bonds[i].stereo != 0) {
                                const bool sameDir = (laidOut.bonds[i].a1 == mol.bonds[i].a1 && laidOut.bonds[i].a2 == mol.bonds[i].a2);
                                const bool revDir  = (laidOut.bonds[i].a1 == mol.bonds[i].a2 && laidOut.bonds[i].a2 == mol.bonds[i].a1);
                                if (sameDir || revDir) {
                                    mol.bonds[i].a1 = laidOut.bonds[i].a1;
                                    mol.bonds[i].a2 = laidOut.bonds[i].a2;
                                    mol.bonds[i].stereo = laidOut.bonds[i].stereo;
                                }
                            }
                        }
                    }
                } else {
                    mol = std::move(laidOut);
                }
                layoutSucceeded = true;
            }
        }
        if (failOnZeroDLayoutFailure && !layoutSucceeded) {
            return false;
        }
    }

    // Strip non-isotopic terminal explicit hydrogens attached to heavy atoms, EXCEPT when the
    // explicit H atom carries a stereobond (solid/hashed wedge or wavy bond) that encodes chirality!
    std::vector<std::vector<int>> adj(mol.atoms.size());
    std::vector<bool> hasStereoBond(mol.atoms.size(), false);
    for (const auto& b : mol.bonds) {
        adj[size_t(b.a1)].push_back(b.a2);
        adj[size_t(b.a2)].push_back(b.a1);
        if (b.stereo != 0) {
            hasStereoBond[size_t(b.a1)] = true;
            hasStereoBond[size_t(b.a2)] = true;
        }
    }
    std::vector<bool> keep(mol.atoms.size(), true);
    std::vector<int> strippedTerminalH(mol.atoms.size(), 0);
    std::vector<int> aromBondCount(mol.atoms.size(), 0);
    for (const auto& b : mol.bonds) {
        if (b.order == 4) {
            ++aromBondCount[size_t(b.a1)];
            ++aromBondCount[size_t(b.a2)];
        }
    }
    for (size_t i = 0; i < mol.atoms.size(); ++i) {
        const auto& a = mol.atoms[i];
        if (a.atomicNumber == 1 && a.isotope == 0 && adj[i].size() == 1 && !hasStereoBond[i]) {
            const size_t nbIdx = size_t(adj[i][0]);
            const auto& nb = mol.atoms[nbIdx];
            if (nb.atomicNumber != 1 || nb.isotope != 0) {
                keep[i] = false;
                ++strippedTerminalH[nbIdx];
            }
        }
    }

    std::vector<float> obLens;
    for (const auto& b : mol.bonds) {
        if (!keep[size_t(b.a1)] || !keep[size_t(b.a2)]) continue;
        float dx = mol.atoms[size_t(b.a2)].x - mol.atoms[size_t(b.a1)].x;
        float dy = mol.atoms[size_t(b.a2)].y - mol.atoms[size_t(b.a1)].y;
        float l = std::sqrt(dx * dx + dy * dy);
        if (l > 1e-3f) obLens.push_back(l);
    }
    float medianObLen = 1.5f;
    if (!obLens.empty()) {
        std::sort(obLens.begin(), obLens.end());
        medianObLen = obLens[obLens.size() / 2];
    }
    const float scale = targetBondLengthPt / std::max(0.1f, medianObLen);

    Vec2 centroidOb{0.0f, 0.0f};
    int count = 0;
    for (size_t i = 0; i < mol.atoms.size(); ++i) {
        if (!keep[i]) continue;
        centroidOb.x += mol.atoms[i].x;
        centroidOb.y += -mol.atoms[i].y;
        ++count;
    }
    if (count > 0) centroidOb = centroidOb / float(count);

    std::unordered_map<int, uint32_t> idxMap;
    for (size_t i = 0; i < mol.atoms.size(); ++i) {
        if (!keep[i]) continue;
        const auto& a = mol.atoms[i];
        Vec2 p{
            targetCenterPt.x + (a.x - centroidOb.x) * scale,
            targetCenterPt.y + (-a.y - centroidOb.y) * scale
        };
        uint32_t newId = graph.addAtom(p, a.atomicNumber);
        if (Atom* mutA = graph.findAtomMutable(newId)) {
            mutA->isotope = a.isotope;
            mutA->charge = a.charge;
        }
        idxMap[int(i)] = newId;
    }

    for (const auto& b : mol.bonds) {
        auto it0 = idxMap.find(b.a1);
        auto it1 = idxMap.find(b.a2);
        if (it0 == idxMap.end() || it1 == idxMap.end()) continue;

        BondOrder order = BondOrder::Single;
        if (b.order == 2) order = BondOrder::Double;
        else if (b.order == 3) order = BondOrder::Triple;
        else if (b.order == 4) order = BondOrder::Aromatic;

        BondStereo stereo = BondStereo::Plain;
        if (b.stereo == 1) stereo = BondStereo::SolidWedge;
        else if (b.stereo == 6) stereo = BondStereo::HashedWedge;
        else if (b.stereo == 4) stereo = BondStereo::Wavy;
        else if (b.order == 2 && b.stereo == 3) stereo = BondStereo::CrossedDouble;

        graph.addBond(it0->second, it1->second, order, stereo);
    }
    // Apply explicit MDL V2000 valence codes (15 = 0 total valence, 1..14 = explicit total valence)
    // and restore explicit H count stripped from aromatic heteroatoms (e.g. pyrrole [nH] with 2 aromatic bonds).
    for (size_t i = 0; i < mol.atoms.size(); ++i) {
        if (!keep[i]) continue;
        const auto& a = mol.atoms[i];
        auto it = idxMap.find(int(i));
        if (it == idxMap.end()) continue;
        if (a.valenceCode != 0) {
            const int targetTotalVal = (a.valenceCode == 15) ? 0 : std::clamp(a.valenceCode, 1, 14);
            int explicitH = targetTotalVal - graph.bondOrderSum(it->second);
            // External aromatic pyrrole MOLs with explicit N-H and V2000 valence 3 have Kekulé bond sum 2 + 1 H = 3,
            // while graph.bondOrderSum counts 2 aromatic bonds as 3; preserve the stripped explicit H count!
            if (strippedTerminalH[i] > 0 && a.atomicNumber != 6 && aromBondCount[i] >= 2) {
                explicitH = std::max(explicitH, strippedTerminalH[i]);
            }
            if (Atom* mutA = graph.findAtomMutable(it->second)) {
                mutA->explicitHydrogens = static_cast<int8_t>(std::clamp(explicitH, 0, 8));
            }
        } else if (strippedTerminalH[i] > 0 && a.atomicNumber != 6 && aromBondCount[i] >= 2) {
            if (Atom* mutA = graph.findAtomMutable(it->second)) {
                mutA->explicitHydrogens = static_cast<int8_t>(std::clamp(strippedTerminalH[i], 0, 8));
            }
        }
        if (a.radicalCode >= 1 && a.radicalCode <= 3) {
            if (Atom* mutA = graph.findAtomMutable(it->second)) {
                if (a.radicalCode == 1) mutA->radicalSpinCode = 1;
                else if (a.radicalCode == 3) mutA->radicalSpinCode = 3;
            }
            if (const Atom* hostA = graph.findAtom(it->second)) {
                Vec2 outDir = graph.computeSproutDirection(hostA->id, hostA->pos + Vec2{0.0f, -10.0f});
                auto emitRadSym = [&](ChemSymbolKind kind, Vec2 lateral) {
                    ChemSymbolAnnotation rs;
                    rs.kind = kind;
                    rs.attachedAtomId = hostA->id;
                    rs.sizePt = 10.0f;
                    rs.offsetFromAtom = outDir * 7.8f + lateral;
                    rs.pos = hostA->pos + rs.offsetFromAtom;
                    rs.angleRad = std::atan2(outDir.y, outDir.x);
                    graph.addSymbol(rs);
                };
                if (a.radicalCode == 2) {
                    emitRadSym(ChemSymbolKind::RadicalDot, {0.0f, 0.0f});
                } else if (a.radicalCode == 1) {
                    emitRadSym(ChemSymbolKind::LonePairDots, {0.0f, 0.0f});
                } else {
                    const Vec2 perp{-outDir.y, outDir.x};
                    emitRadSym(ChemSymbolKind::RadicalDot, perp * 2.2f);
                    emitRadSym(ChemSymbolKind::RadicalDot, perp * (-2.2f));
                }
            }
        }
    }
    return true;
}

// ============================================================================
// Cahn-Ingold-Prelog (CIP) Breadth-First Priority Comparator (with Nickname Support!)
// ============================================================================
using CipAtomKey = std::pair<int, int>; // (AtomicNumber Z, IsotopeMass)

CipAtomKey effectiveRootKey(const Atom& a) {
    if (!a.customLabel.empty()) {
        const std::string s = stripChemMarkup(a.customLabel);
        if (s == "OMe" || s == "MeO" || s == "OEt" || s == "EtO" || s == "OAc" || s == "OTBS" || s == "TBSO" || s == "OH" || s == "HO") return {8, 8};
        if (s == "NO2" || s == "O2N" || s == "N3" || s == "NHBoc" || s == "BocHN" || s == "NH2" || s == "H2N") return {7, 7};
        if (s == "SH" || s == "HS") return {16, 16};
        if (s == "B(OH)2" || s == "(HO)2B") return {5, 5};
        if (s == "MgBr") return {12, 12};
        if (s == "TMS") return {14, 14};
        return {6, 6};
    }
    int z = int(a.atomicNumber);
    int isoKey = (a.isotope > 0) ? int(a.isotope) : z; // Explicit H (Z=1, iso=0) -> {1, 1}, identical to implicit H {1, 1}! D -> {1, 2}!
    return {z, isoKey};
}

std::vector<std::vector<CipAtomKey>> buildCipSpheres(const ChemGraph& g, uint32_t centerId, uint32_t rootId) {
    std::vector<std::vector<CipAtomKey>> spheres(7);
    if (rootId == 0) {
        spheres[0] = {{1, 1}}; // Implicit Hydrogen!
        return spheres;
    }
    const Atom* root = g.findAtom(rootId);
    if (!root) return spheres;
    spheres[0] = {effectiveRootKey(*root)};

    // Virtual CIP expansion for common organic nicknames!
    if (!root->customLabel.empty()) {
        const std::string s = stripChemMarkup(root->customLabel);
        if (s == "Me" || s == "CH3" || s == "H3C") spheres[1] = {{1, 1}, {1, 1}, {1, 1}};
        else if (s == "Et" || s == "C2H5") { spheres[1] = {{6, 6}, {1, 1}, {1, 1}}; spheres[2] = {{1, 1}, {1, 1}, {1, 1}}; }
        else if (s == "iPr")           spheres[1] = {{6, 6}, {6, 6}, {1, 1}};
        else if (s == "tBu")           spheres[1] = {{6, 6}, {6, 6}, {6, 6}};
        else if (s == "CF3" || s == "F3C") spheres[1] = {{9, 9}, {9, 9}, {9, 9}};
        else if (s == "Ph" || s == "C6H5") { spheres[1] = {{6, 6}, {6, 6}, {6, 6}}; spheres[2] = {{6, 6}, {6, 6}, {6, 6}}; }
        else if (s == "CN" || s == "NC")   spheres[1] = {{7, 7}, {7, 7}, {7, 7}};
        else if (s == "CHO" || s == "OHC") spheres[1] = {{8, 8}, {8, 8}, {1, 1}};
        else if (s == "Ac")            spheres[1] = {{8, 8}, {8, 8}, {6, 6}};
        else if (s == "COOH" || s == "CO2H" || s == "HOOC" || s == "CO2Me" || s == "MeO2C" || s == "Boc") {
            spheres[1] = {{8, 8}, {8, 8}, {8, 8}};
            if (s == "Boc") spheres[2] = {{6, 6}, {6, 6}};
            else if (s == "CO2Me" || s == "MeO2C") spheres[2] = {{6, 6}};
        } else if (s == "OMe" || s == "MeO" || s == "OEt" || s == "EtO") {
            spheres[1] = {{6, 6}};
        } else if (s == "NO2" || s == "O2N") {
            spheres[1] = {{8, 8}, {8, 8}, {8, 8}};
        }
        return spheres;
    }

    struct WalkNode { uint32_t cur; uint32_t prev; int depth; };
    std::vector<WalkNode> frontier = {{rootId, centerId, 1}};
    while (!frontier.empty()) {
        std::vector<WalkNode> nextFrontier;
        for (const auto& wn : frontier) {
            if (wn.depth >= 7) continue;
            const Atom* ca = g.findAtom(wn.cur);
            if (!ca) continue;
            for (uint32_t bid : g.incidentBonds(wn.cur)) {
                const Bond* b = g.findBond(bid);
                if (!b || b->stereo == BondStereo::Dashed) continue;
                uint32_t nb = (b->atomA == wn.cur) ? b->atomB : b->atomA;
                const Atom* nba = g.findAtom(nb);
                if (!nba) continue;
                CipAtomKey nbKey = effectiveRootKey(*nba);
                int mult = (b->order == BondOrder::Triple) ? 3 : ((b->order == BondOrder::Double || b->order == BondOrder::Aromatic) ? 2 : 1);
                if (nb != wn.prev) {
                    spheres[size_t(wn.depth)].push_back(nbKey);
                    for (int m = 1; m < mult; ++m) spheres[size_t(wn.depth)].push_back(nbKey); // CIP duplicate atoms!
                    if (wn.depth + 1 < 7 && nb != centerId && nb != rootId) {
                        nextFrontier.push_back({nb, wn.cur, wn.depth + 1});
                    }
                } else if (mult > 1) {
                    for (int m = 1; m < mult; ++m) spheres[size_t(wn.depth)].push_back(nbKey);
                }
            }
            int nh = g.implicitHydrogens(wn.cur);
            for (int h = 0; h < nh; ++h) spheres[size_t(wn.depth)].push_back({1, 1});
        }
        frontier = std::move(nextFrontier);
    }
    for (auto& sp : spheres) {
        std::sort(sp.begin(), sp.end(), std::greater<CipAtomKey>());
    }
    return spheres;
}

// Returns >0 if branch A > branch B, <0 if A < B, 0 if constitutionally identical!
int compareCipBranches(const ChemGraph& g, uint32_t centerId, uint32_t rootA, uint32_t rootB) {
    auto sA = buildCipSpheres(g, centerId, rootA);
    auto sB = buildCipSpheres(g, centerId, rootB);
    for (size_t d = 0; d < sA.size(); ++d) {
        if (sA[d] != sB[d]) return (sA[d] > sB[d]) ? 1 : -1;
    }
    return 0;
}

} // namespace

std::string IoChemBridge::locateObabelExecutable() {
    const QString envBin = qEnvironmentVariable("JCHEMDRAFT_OBABEL_BIN").trimmed();
    if (!envBin.isEmpty() && QFileInfo::exists(envBin)) {
        return QFileInfo(envBin).absoluteFilePath().toUtf8().toStdString();
    }

#if defined(_WIN32)
    const QString binName = QStringLiteral("obabel.exe");
#else
    const QString binName = QStringLiteral("obabel");
#endif

    const QString appDir = QCoreApplication::instance() ? QCoreApplication::applicationDirPath() : QDir::currentPath();
    const QStringList bundledCandidates = {
        appDir + QStringLiteral("/tools/openbabel/") + binName,
        appDir + QStringLiteral("/tools/") + binName,
        appDir + QLatin1Char('/') + binName,
        appDir + QStringLiteral("/../Resources/tools/openbabel/") + binName,
        appDir + QStringLiteral("/../Resources/tools/") + binName,
        appDir + QStringLiteral("/../MacOS/") + binName,
    };
    for (const QString& c : bundledCandidates) {
        QFileInfo fi(c);
        if (fi.exists() && fi.isFile()) {
            return fi.absoluteFilePath().toUtf8().toStdString();
        }
    }

    const QString sysBin = QStandardPaths::findExecutable(QStringLiteral("obabel"));
    if (!sysBin.isEmpty()) {
        return sysBin.toUtf8().toStdString();
    }
    return {};
}

bool IoChemBridge::runObabelCli(const std::vector<std::string>& args,
                                const std::string& stdinData,
                                std::string& outStdout,
                                std::string* outError,
                                int timeoutMs) {
    outStdout.clear();
    const std::string binPath = locateObabelExecutable();
    if (binPath.empty()) {
        if (outError) *outError = "External Open Babel CLI (`obabel`) not found.";
        return false;
    }

    QProcess proc;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    const QString qBin = QString::fromUtf8(binPath.data(), static_cast<qsizetype>(binPath.size()));
    const QString binDir = QFileInfo(qBin).absolutePath();
    const QString appDir = QCoreApplication::instance() ? QCoreApplication::applicationDirPath() : binDir;

    auto firstExistingDir = [](const QStringList& list) -> QString {
        for (const QString& p : list) {
            if (QFileInfo(p).isDir()) return QDir::cleanPath(p);
        }
        return {};
    };
    auto firstPluginDir = [](const QStringList& roots) -> QString {
        auto hasPlugins = [](const QString& d) {
            return !QDir(d).entryList({QStringLiteral("*.so"), QStringLiteral("*.dylib"), QStringLiteral("*.obf")}, QDir::Files).isEmpty();
        };
        for (const QString& r : roots) {
            if (!QFileInfo(r).isDir()) continue;
            if (hasPlugins(r)) return QDir::cleanPath(r);
            for (const QString& sub : QDir(r).entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::Reversed)) {
                QString cand = r + QLatin1Char('/') + sub;
                if (hasPlugins(cand)) return QDir::cleanPath(cand);
            }
        }
        return {};
    };

    if (!env.contains(QStringLiteral("BABEL_LIBDIR")) || env.value(QStringLiteral("BABEL_LIBDIR")).isEmpty()) {
        QString plugDir = firstPluginDir({
            binDir + QStringLiteral("/plugins"),
            binDir + QStringLiteral("/openbabel"),
            appDir + QStringLiteral("/plugins/openbabel"),
            appDir + QStringLiteral("/../Frameworks/openbabel"),
            appDir + QStringLiteral("/../lib/openbabel")
        });
        if (!plugDir.isEmpty()) env.insert(QStringLiteral("BABEL_LIBDIR"), plugDir);
    }
    if (!env.contains(QStringLiteral("BABEL_DATADIR")) || env.value(QStringLiteral("BABEL_DATADIR")).isEmpty()) {
        QString dataDir = firstExistingDir({
            binDir + QStringLiteral("/data"),
            appDir + QStringLiteral("/data/openbabel"),
            appDir + QStringLiteral("/../Resources/openbabel"),
            appDir + QStringLiteral("/../share/openbabel")
        });
        if (!dataDir.isEmpty()) env.insert(QStringLiteral("BABEL_DATADIR"), dataDir);
    }
#if defined(__linux__)
    QStringList obLibDirs;
    for (const QString& cand : {binDir + QStringLiteral("/lib"), appDir + QStringLiteral("/lib")}) {
        if (QFileInfo(cand).isDir()) {
            const QString clean = QDir::cleanPath(cand);
            if (!obLibDirs.contains(clean)) obLibDirs.push_back(clean);
        }
    }
    if (!obLibDirs.isEmpty()) {
        QString cur = env.value(QStringLiteral("LD_LIBRARY_PATH"));
        QString joined = obLibDirs.join(QLatin1Char(':'));
        env.insert(QStringLiteral("LD_LIBRARY_PATH"), cur.isEmpty() ? joined : (joined + QLatin1Char(':') + cur));
    }
#endif
    proc.setProcessEnvironment(env);

    QStringList qArgs;
    qArgs.reserve(static_cast<qsizetype>(args.size()));
    for (const auto& a : args) {
        qArgs.push_back(QString::fromUtf8(a.data(), static_cast<qsizetype>(a.size())));
    }

    if (timeoutMs <= 0) {
        if (outError) *outError = "External Open Babel CLI (`obabel`) timed out.";
        return false;
    }
    const int clampedTimeoutMs = std::clamp(timeoutMs, 1, 60000);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(clampedTimeoutMs);
    auto remainingMs = [&]() -> int {
        auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now()).count();
        return static_cast<int>(rem);
    };

    proc.start(qBin, qArgs, QIODevice::ReadWrite);
    const int startWait = std::min(std::max(1, remainingMs()), 5000);
    if (!proc.waitForStarted(startWait)) {
        proc.kill();
        proc.waitForFinished(std::min(200, std::max(1, remainingMs())));
        if (outError) *outError = "Failed to start external Open Babel CLI (`obabel`).";
        return false;
    }
    if (!stdinData.empty()) {
        proc.write(stdinData.data(), static_cast<qint64>(stdinData.size()));
    }
    proc.closeWriteChannel();
    const int remWait = remainingMs();
    if (remWait <= 0 || !proc.waitForFinished(remWait)) {
        proc.kill();
        proc.waitForFinished(std::min(200, std::max(1, remainingMs())));
        if (outError) *outError = "External Open Babel CLI (`obabel`) timed out.";
        return false;
    }
    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        if (outError) {
            QByteArray errBytes = proc.readAllStandardError();
            *outError = errBytes.isEmpty() ? "External Open Babel CLI conversion failed." : std::string(errBytes.constData(), static_cast<size_t>(errBytes.size()));
        }
        return false;
    }
    QByteArray outBytes = proc.readAllStandardOutput();
    outStdout.assign(outBytes.constData(), static_cast<size_t>(outBytes.size()));
    return true;
}

bool IoChemBridge::importSmiles(ChemGraph& graph,
                                const std::string& smiles,
                                Vec2 targetCenterPt,
                                float targetBondLengthPt,
                                std::string* outError) {
    std::string molText;
    if (!runObabelCli({"-ismi", "-omol", "--gen2d"}, smiles + "\n", molText, outError)) {
        return false;
    }
    ParsedV2000Mol parsed;
    if (!parseV2000Mol(molText, parsed) || parsed.atoms.empty()) {
        if (outError) *outError = "Failed to parse SMILES string.";
        return false;
    }
    populateGraphFromV2000Mol(graph, parsed, targetCenterPt, targetBondLengthPt);
    return true;
}

std::string IoChemBridge::exportSmiles(const ChemGraph& graph) {
    return exportChemTextFormat(graph, "can", 14.4f);
}

std::string IoChemBridge::exportChemTextFormat(const ChemGraph& graph, const std::string& formatId, float bondLengthPt) {
    if (graph.atoms().empty()) return {};
    const std::string molStr = writeGraphToV2000Mol(graph, bondLengthPt, true);
    if (molStr.empty()) return {};
    if (formatId == "mol") return molStr;
    if (formatId == "sdf") {
        std::string sdf = molStr;
        if (!sdf.empty() && sdf.back() != '\n') sdf.push_back('\n');
        sdf += "$$$$\n";
        return sdf;
    }

    std::string outStr;
    if (!runObabelCli({"-imol", "-o" + formatId}, molStr, outStr)) {
        if (formatId == "can") {
            if (!runObabelCli({"-imol", "-osmi"}, molStr, outStr)) return {};
        } else {
            return {};
        }
    }
    if (formatId != "xyz") {
        // Strip trailing title / newline emitted by single-line formats (`can`, `smi`, `inchi`, `inchikey`)
        size_t cut = outStr.find_first_of("\t\r\n");
        if (cut != std::string::npos) outStr.resize(cut);
        while (!outStr.empty() && outStr.back() == ' ') outStr.pop_back();
    }
    return outStr;
}

std::string IoChemBridge::perceiveAtomCIP(const ChemGraph& rawGraph, uint32_t atomId) {
    const Atom* rawCenter = rawGraph.findAtom(atomId);
    if (!rawCenter || !rawCenter->customLabel.empty()) return {};

    bool anyNickname = false;
    for (const auto& a : rawGraph.atoms()) {
        if (!a.customLabel.empty()) { anyNickname = true; break; }
    }
    ChemGraph expandedGraph;
    const ChemGraph* gPtr = &rawGraph;
    if (anyNickname) {
        expandedGraph = rawGraph;
        expandedGraph.expandAllNicknames(14.4f);
        gPtr = &expandedGraph;
    }
    const ChemGraph& graph = *gPtr;
    const Atom* center = graph.findAtom(atomId);
    if (!center || !center->customLabel.empty()) return {};

    std::vector<const Bond*> validBonds;
    bool hasStereoOriginHere = false;
    for (uint32_t bid : graph.incidentBonds(atomId)) {
        const Bond* b = graph.findBond(bid);
        if (!b || b->stereo == BondStereo::Dashed) continue;
        if (b->order != BondOrder::Single) return {};
        if (b->stereo == BondStereo::Wavy) return {}; // Wavy = unspecified/racemic stereocenter!
        validBonds.push_back(b);
        // Use the narrow end of tapered solid and hashed wedges to assign absolute configuration.
        // Uniform strokes and hollow wedges do not supply a wedge direction for this assignment.
        bool narrowEndAtCenter =
            (b->atomA == atomId && (b->stereo == BondStereo::SolidWedge || b->stereo == BondStereo::HashedWedge)) ||
            (b->atomB == atomId && (b->stereo == BondStereo::SolidWedgeRev || b->stereo == BondStereo::HashedWedgeRev));
        if (narrowEndAtCenter) {
            hasStereoOriginHere = true;
        }
    }
    if (!hasStereoOriginHere || validBonds.size() < 3 || validBonds.size() > 4) return {};

    std::vector<uint32_t> ligands;
    for (const Bond* b : validBonds) {
        ligands.push_back((b->atomA == atomId) ? b->atomB : b->atomA);
    }
    if (ligands.size() == 3) {
        if (graph.implicitHydrogens(atomId) != 1) return {};
        ligands.push_back(0); // 0 = Implicit H!
    }
    if (ligands.size() != 4) return {};

    // Sort 4 ligands strictly from Highest CIP Priority [0] -> Lowest CIP Priority [3]
    std::sort(ligands.begin(), ligands.end(), [&](uint32_t a, uint32_t b) {
        return compareCipBranches(graph, atomId, a, b) > 0;
    });
    for (int i = 0; i < 3; ++i) {
        if (compareCipBranches(graph, atomId, ligands[size_t(i)], ligands[size_t(i + 1)]) == 0) {
            return {}; // Two constitutionally identical substituents -> Achiral!
        }
    }

    // Exact 3D Tetrahedral Signed-Determinant Solver:
    // Handles ALL organic drawing conventions:
    //  - 2 plain + 1 wedge (+ implicit H)
    //  - 2 plain + 1 hash (+ implicit H)
    //  - 1 plain + 1 wedge + 1 hash (+ implicit H, even at 120-deg!)
    //  - 4 explicit substituents!
    struct Vec3D { float x = 0.0f, y = 0.0f, z = 0.0f; };
    std::unordered_map<uint32_t, Vec3D> vecByLig;
    Vec3D sumExplicit{0.0f, 0.0f, 0.0f};

    for (const Bond* b : validBonds) {
        uint32_t nbId = (b->atomA == atomId) ? b->atomB : b->atomA;
        const Atom* nb = graph.findAtom(nbId);
        if (!nb) return {};

        float dx = nb->pos.x - center->pos.x;
        float dy = -(nb->pos.y - center->pos.y); // Right-handed Cartesian (+X Right, +Y Up, +Z Towards Viewer)
        float len = std::sqrt(dx * dx + dy * dy);
        if (len < 1e-4f) return {};
        float ex = dx / len;
        float ey = dy / len;

        int stereoSign = 0; // +1 = Towards Viewer (Wedge), -1 = Away from Viewer (Hash), 0 = In-plane
        bool outgoing = (b->atomA == atomId);
        if (b->stereo == BondStereo::SolidWedge) {
            stereoSign = outgoing ? +1 : -1;
        } else if (b->stereo == BondStereo::HashedWedge) {
            stereoSign = outgoing ? -1 : +1;
        } else if (b->stereo == BondStereo::SolidWedgeRev) {
            stereoSign = outgoing ? -1 : +1;
        } else if (b->stereo == BondStereo::HashedWedgeRev) {
            stereoSign = outgoing ? +1 : -1;
        }

        Vec3D u;
        if (stereoSign == 0) {
            u = {ex, ey, 0.0f};
        } else {
            // Exact tetrahedral out-of-plane foreshortening: cos(54.7356 deg) = 0.57735, sin(54.7356 deg) = 0.81650
            u = {0.5773503f * ex, 0.5773503f * ey, 0.8164966f * float(stereoSign)};
        }
        vecByLig[nbId] = u;
        sumExplicit.x += u.x;
        sumExplicit.y += u.y;
        sumExplicit.z += u.z;
    }

    if (validBonds.size() == 3) {
        vecByLig[0] = {-sumExplicit.x, -sumExplicit.y, -sumExplicit.z};
        // IUPAC ST-1.5: one plain bond, one wedge and one hashed wedge spaced 120 degrees apart.
        // Place omitted implicit H behind the stereocenter so the 3-bond depiction resolves cleanly & enantiomerically!
        if (std::abs(vecByLig[0].z) < 0.15f) {
            vecByLig[0].z = -0.65f;
        }
    }

    const Vec3D u1 = vecByLig[ligands[0]];
    const Vec3D u2 = vecByLig[ligands[1]];
    const Vec3D u3 = vecByLig[ligands[2]];
    const Vec3D u4 = vecByLig[ligands[3]];

    const Vec3D a{u1.x - u4.x, u1.y - u4.y, u1.z - u4.z};
    const Vec3D b{u2.x - u4.x, u2.y - u4.y, u2.z - u4.z};
    const Vec3D c{u3.x - u4.x, u3.y - u4.y, u3.z - u4.z};

    const float det = a.x * (b.y * c.z - b.z * c.y)
                    - a.y * (b.x * c.z - b.z * c.x)
                    + a.z * (b.x * c.y - b.y * c.x);
    if (std::abs(det) < 1e-3f) return {};
    return (det < 0.0f) ? "(R)" : "(S)";
}

std::string IoChemBridge::perceiveBondCIP(const ChemGraph& rawGraph, uint32_t bondId) {
    bool anyNickname = false;
    for (const auto& a : rawGraph.atoms()) {
        if (!a.customLabel.empty()) { anyNickname = true; break; }
    }
    ChemGraph expandedGraph;
    const ChemGraph* gPtr = &rawGraph;
    if (anyNickname) {
        expandedGraph = rawGraph;
        expandedGraph.expandAllNicknames(14.4f);
        gPtr = &expandedGraph;
    }
    const ChemGraph& graph = *gPtr;

    const Bond* b = graph.findBond(bondId);
    if (!b || b->order != BondOrder::Double ||
        b->stereo == BondStereo::Wavy || b->stereo == BondStereo::CrossedDouble) {
        return {};
    }
    // An unspecified wavy substituent bond incident to either alkene carbon leaves E/Z configuration unspecified.
    for (uint32_t endAid : {b->atomA, b->atomB}) {
        for (uint32_t incBid : graph.incidentBonds(endAid)) {
            if (incBid == bondId) continue;
            const Bond* ib = graph.findBond(incBid);
            if (ib && (ib->stereo == BondStereo::Wavy || ib->stereo == BondStereo::WavyWedge || ib->stereo == BondStereo::WavyWedgeRev)) {
                return {};
            }
        }
    }
    if (!graph.findSmallestRingForBond(bondId).empty() && graph.findSmallestRingForBond(bondId).size() <= 7) {
        return {}; // Endocyclic double bonds in 3..7 rings omit E/Z
    }
    const Atom* u = graph.findAtom(b->atomA);
    const Atom* v = graph.findAtom(b->atomB);
    if (!u || !v) return {};

    auto collectOtherLigands = [&](uint32_t endAtom, uint32_t partnerAtom) {
        std::vector<uint32_t> out;
        for (uint32_t nb : graph.neighborAtoms(endAtom)) {
            if (nb != partnerAtom) out.push_back(nb);
        }
        if (out.size() == 1) out.push_back(0); // Implicit H!
        return out;
    };

    auto ligU = collectOtherLigands(b->atomA, b->atomB);
    auto ligV = collectOtherLigands(b->atomB, b->atomA);
    if (ligU.size() != 2 || ligV.size() != 2) return {};

    int cmpU = compareCipBranches(graph, b->atomA, ligU[0], ligU[1]);
    int cmpV = compareCipBranches(graph, b->atomB, ligV[0], ligV[1]);
    if (cmpU == 0 || cmpV == 0) return {}; // Geminally identical -> not E/Z stereogenic!

    uint32_t highU = (cmpU > 0) ? ligU[0] : ligU[1];
    uint32_t lowU  = (cmpU > 0) ? ligU[1] : ligU[0];
    uint32_t highV = (cmpV > 0) ? ligV[0] : ligV[1];
    uint32_t lowV  = (cmpV > 0) ? ligV[1] : ligV[0];

    Vec2 bondPerp = (v->pos - u->pos).normalized().perp();
    auto sideScore = [&](const Atom* anchor, uint32_t highId, uint32_t lowId) -> float {
        if (highId != 0) {
            if (const Atom* ha = graph.findAtom(highId)) return (ha->pos - anchor->pos).dot(bondPerp);
        }
        if (lowId != 0) {
            if (const Atom* la = graph.findAtom(lowId)) return -(la->pos - anchor->pos).dot(bondPerp);
        }
        return 0.0f;
    };

    float sU = sideScore(u, highU, lowU);
    float sV = sideScore(v, highV, lowV);
    if (std::abs(sU) < 0.2f || std::abs(sV) < 0.2f) return {};
    return (sU * sV > 0.0f) ? "(Z)" : "(E)";
}

size_t IoChemBridge::annotateAllCIP(ChemGraph& graph, float defaultFontSizePt) {
    size_t count = 0;
    std::vector<uint32_t> atomIds;
    atomIds.reserve(graph.atoms().size());
    for (const auto& a : graph.atoms()) atomIds.push_back(a.id);

    for (uint32_t aid : atomIds) {
        std::string cip = perceiveAtomCIP(graph, aid);
        if (!cip.empty()) {
            graph.setAtomStereoCaption(aid, cip, defaultFontSizePt);
            ++count;
        } else if (const TextCaption* tc = graph.findStereoCaptionForAtom(aid); tc && tc->isAutoText) {
            graph.setAtomStereoCaption(aid, "", defaultFontSizePt);
        }
    }

    std::vector<uint32_t> bondIds;
    bondIds.reserve(graph.bonds().size());
    for (const auto& b : graph.bonds()) bondIds.push_back(b.id);

    for (uint32_t bid : bondIds) {
        std::string cip = perceiveBondCIP(graph, bid);
        if (!cip.empty()) {
            graph.setBondStereoCaption(bid, cip, defaultFontSizePt);
            ++count;
        } else if (const TextCaption* tc = graph.findStereoCaptionForBond(bid); tc && tc->isAutoText) {
            graph.setBondStereoCaption(bid, "", defaultFontSizePt);
        }
    }
    return count;
}

void IoChemBridge::refreshAutoCIP(ChemGraph& graph, float defaultFontSizePt) {
    // Re-perceive ONLY stereocenters/double-bonds that currently carry an automatic stereo caption!
    struct PendingUpdate {
        CaptionOwnerKind kind;
        uint32_t ownerId;
        std::string newCip;
    };
    std::vector<PendingUpdate> updates;
    for (const auto& tc : graph.captions()) {
        if (!tc.isAutoText) continue;
        if (tc.ownerKind == CaptionOwnerKind::StereoAtom && tc.ownerId != 0) {
            updates.push_back({CaptionOwnerKind::StereoAtom, tc.ownerId, perceiveAtomCIP(graph, tc.ownerId)});
        } else if (tc.ownerKind == CaptionOwnerKind::StereoBond && tc.ownerId != 0) {
            updates.push_back({CaptionOwnerKind::StereoBond, tc.ownerId, perceiveBondCIP(graph, tc.ownerId)});
        }
    }
    for (const auto& u : updates) {
        if (u.kind == CaptionOwnerKind::StereoAtom) {
            graph.setAtomStereoCaption(u.ownerId, u.newCip, defaultFontSizePt);
        } else if (u.kind == CaptionOwnerKind::StereoBond) {
            graph.setBondStereoCaption(u.ownerId, u.newCip, defaultFontSizePt);
        }
    }
}

bool IoChemBridge::saveMolfile(const ChemGraph& graph, const std::string& path, float bondLengthPt) {
    std::string content = writeGraphToV2000Mol(graph, bondLengthPt, true);
    if (content.empty()) return false;
    const QString qPath = QString::fromUtf8(path.data(), static_cast<qsizetype>(path.size()));
    if (qPath.endsWith(QStringLiteral(".sdf"), Qt::CaseInsensitive)) {
        if (!content.empty() && content.back() != '\n') content.push_back('\n');
        content += "$$$$\n";
    }
    QSaveFile file(qPath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    if (file.write(content.data(), static_cast<qint64>(content.size())) != static_cast<qint64>(content.size())) {
        return false;
    }
    return file.commit();
}

bool IoChemBridge::loadMolfile(ChemGraph& graph, const std::string& path, Vec2 targetCenterPt, float targetBondLengthPt) {
    QFile file(QString::fromUtf8(path.data(), static_cast<qsizetype>(path.size())));
    if (!file.open(QIODevice::ReadOnly)) return false;
    const QByteArray raw = file.readAll();
    if (raw.isEmpty()) return false;
    const std::string rawStr(raw.constData(), static_cast<size_t>(raw.size()));

    // Warn transparently if an SDF contains multiple records or SD property blocks (JChemDraft loads the first record).
    {
        std::istringstream scan(rawStr);
        std::string ln;
        bool sawDelim = false;
        bool hasExtraRecord = false;
        bool hasSdProps = false;
        while (std::getline(scan, ln)) {
            if (!ln.empty() && ln.back() == '\r') ln.pop_back();
            if (!sawDelim) {
                if (!ln.empty() && ln[0] == '>') {
                    size_t pos = 1;
                    while (pos < ln.size() && (ln[pos] == ' ' || ln[pos] == '\t')) ++pos;
                    if (pos > 1 && pos < ln.size() && ln[pos] == '<') hasSdProps = true;
                }
                if (ln == "$$$$") sawDelim = true;
            } else if (!trimMolField(ln).empty()) {
                hasExtraRecord = true;
                break;
            }
        }
        if (hasExtraRecord) {
            std::cerr << "[JChemDraft] Warning: multi-record SDF detected in '" << path
                      << "'; only the first molecular record is imported.\n";
        }
        if (hasSdProps) {
            std::cerr << "[JChemDraft] Warning: SDF data fields (> <...>) in '" << path
                      << "' are not preserved in the 2D drawing canvas.\n";
        }
    }

    ParsedV2000Mol parsed;
    if (!parseV2000Mol(rawStr, parsed)) {
        std::string converted;
        if (!runObabelCli({"-isdf", "-omol"}, rawStr, converted) || !parseV2000Mol(converted, parsed)) {
            return false;
        }
    }
    if (parsed.atoms.empty()) return false;
    populateGraphFromV2000Mol(graph, parsed, targetCenterPt, targetBondLengthPt);
    return true;
}

bool IoChemBridge::importMolString(ChemGraph& graph, const std::string& molText,
                                   Vec2 targetCenterPt, float targetBondLengthPt) {
    if (molText.empty()) return false;
    ParsedV2000Mol parsed;
    if (!parseV2000Mol(molText, parsed)) {
        std::string converted;
        if (!runObabelCli({"-isdf", "-omol"}, molText, converted) || !parseV2000Mol(converted, parsed)) {
            return false;
        }
    }
    if (parsed.atoms.empty()) return false;
    populateGraphFromV2000Mol(graph, parsed, targetCenterPt, targetBondLengthPt);
    return true;
}

bool IoChemBridge::importCdxBytes(const QByteArray& cdxBytes, ChemGraph& outGraph,
                                  StyleSheet* inoutStyle, PageGrid* inoutPages,
                                  std::string* outError, int timeoutMs) {
    constexpr qsizetype kMaxCdxBytes = 32 * 1024 * 1024;
    if (cdxBytes.size() < 8 || cdxBytes.size() > kMaxCdxBytes || !cdxBytes.startsWith("VjCD0100")) {
        if (outError) *outError = "Input is not a valid binary CDX stream.";
        return false;
    }
    if (timeoutMs <= 0) {
        if (outError) *outError = "CDX conversion timed out.";
        return false;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::clamp(timeoutMs, 1, 60000));
    auto remainingMs = [&]() -> int {
        auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now()).count();
        return static_cast<int>(rem);
    };

    QTemporaryDir tmpDir;
    if (!tmpDir.isValid()) {
        if (outError) *outError = "Failed to create temporary directory for CDX conversion.";
        return false;
    }
    const QString inPath = tmpDir.filePath(QStringLiteral("clipboard.cdx"));
    {
        QFile f(inPath);
        if (!f.open(QIODevice::WriteOnly)) {
            if (outError) *outError = "Failed to write temporary CDX input.";
            return false;
        }
        if (f.write(cdxBytes) != cdxBytes.size()) {
            if (outError) *outError = "Short write while staging temporary CDX input.";
            return false;
        }
    }
    const std::string inPathUtf8 = inPath.toUtf8().toStdString();
    std::string cdxmlOut;
    const int rem1 = remainingMs();
    if (rem1 > 0 && runObabelCli({"-icdx", inPathUtf8, "-ocdxml"}, "", cdxmlOut, outError, rem1) &&
        cdxmlOut.find("<CDXML") != std::string::npos) {
        ChemGraph parsed;
        if (readCdxmlString(cdxmlOut, parsed, inoutStyle, inoutPages) && parsed.hasAnyDrawableContent()) {
            outGraph = std::move(parsed);
            return true;
        }
    }
    // Fallback if cdxml writer plugin is unavailable: convert CDX -> V2000 Molfile within the same deadline.
    // Parse V2000 directly without calling importMolString() so we never spawn a third obabel process.
    const int rem2 = remainingMs();
    if (rem2 <= 0) {
        if (outError && outError->empty()) *outError = "CDX conversion timed out.";
        return false;
    }
    std::string molOut;
    if (runObabelCli({"-icdx", inPathUtf8, "-omol"}, "", molOut, outError, rem2)) {
        ParsedV2000Mol parsedMol;
        if (parseV2000Mol(molOut, parsedMol) && !parsedMol.atoms.empty()) {
            ChemGraph parsed;
            const float bondLen = inoutStyle ? inoutStyle->fixedBondLengthPt : 14.4f;
            if (populateGraphFromV2000Mol(parsed, parsedMol, {0.0f, 0.0f}, bondLen, deadline, /*failOnZeroDLayoutFailure=*/true) &&
                !parsed.atoms().empty()) {
                outGraph = std::move(parsed);
                return true;
            }
        }
    }
    return false;
}

namespace {

// Optimal 2D Kabsch SO(2) proper rotation aligning `srcPts` onto `dstPts` (det = +1, NEVER flips chiral centers!)
float solveKabschSO2Angle(const std::vector<Vec2>& srcPts,
                          const std::vector<Vec2>& dstPts,
                          const std::vector<float>& weights,
                          Vec2* outSrcCent = nullptr,
                          Vec2* outDstCent = nullptr) {
    const size_t n = std::min(srcPts.size(), dstPts.size());
    if (n == 0) return 0.0f;
    float wSum = 0.0f;
    Vec2 cS{0.0f, 0.0f}, cD{0.0f, 0.0f};
    for (size_t i = 0; i < n; ++i) {
        float w = (i < weights.size()) ? weights[i] : 1.0f;
        cS += srcPts[i] * w;
        cD += dstPts[i] * w;
        wSum += w;
    }
    if (wSum > 1e-6f) { cS = cS / wSum; cD = cD / wSum; }
    if (outSrcCent) *outSrcCent = cS;
    if (outDstCent) *outDstCent = cD;

    double dotAcc = 0.0, crossAcc = 0.0;
    for (size_t i = 0; i < n; ++i) {
        float w = (i < weights.size()) ? weights[i] : 1.0f;
        Vec2 qs = srcPts[i] - cS;
        Vec2 pd = dstPts[i] - cD;
        dotAcc   += double(w) * (double(qs.x) * double(pd.x) + double(qs.y) * double(pd.y));
        crossAcc += double(w) * (double(qs.x) * double(pd.y) - double(qs.y) * double(pd.x));
    }
    return float(std::atan2(crossAcc, dotAcc));
}

int64_t gcdInt64(int64_t a, int64_t b) {
    a = std::abs(a);
    b = std::abs(b);
    while (b != 0) {
        int64_t t = a % b;
        a = b;
        b = t;
    }
    return (a == 0) ? 1 : a;
}

struct FloatingSymbolOffsetSnap {
    uint32_t symId = 0;
    uint32_t hostId = 0;
    Vec2 offset{};
};

std::vector<FloatingSymbolOffsetSnap> snapshotResolvedFloatingSymbols(const ChemGraph& graph) {
    std::vector<FloatingSymbolOffsetSnap> snaps;
    for (const auto& s : graph.symbols()) {
        if (s.attachedAtomId != 0) continue;
        const uint32_t hid = graph.resolveSymbolHostAtomId(s);
        if (hid != 0) {
            if (const Atom* ha = graph.findAtom(hid)) {
                snaps.push_back({s.id, hid, s.pos - ha->pos});
            }
        }
    }
    return snaps;
}

void restoreResolvedFloatingSymbols(ChemGraph& graph,
                                    const std::vector<FloatingSymbolOffsetSnap>& snaps,
                                    float targetBondLengthPt) {
    const float maxKeep = std::max(10.0f, targetBondLengthPt * 0.80f);
    for (const auto& fs : snaps) {
        const Atom* ha = graph.findAtom(fs.hostId);
        ChemSymbolAnnotation* ms = graph.findSymbolMutable(fs.symId);
        if (ha && ms) {
            Vec2 adjOff = fs.offset;
            if (adjOff.length() > maxKeep) adjOff = adjOff.normalized() * maxKeep;
            ms->attachedAtomId = fs.hostId;
            ms->offsetFromAtom = adjOff;
            ms->pos = ha->pos + adjOff;
        }
    }
}

void copyAtomElectronicStateToCleanupSubgraph(const ChemGraph& srcGraph, const Atom& oa, ChemGraph& subG, uint32_t nid) {
    if (Atom* ma = subG.findAtomMutable(nid)) {
        ma->isotope = oa.isotope;
        ma->charge = static_cast<int8_t>(std::clamp(srcGraph.effectiveAtomCharge(oa.id), -8, 8));
        ma->radicalSpinCode = oa.radicalSpinCode;
        ma->explicitHydrogens = oa.explicitHydrogens;
        ma->customLabel = oa.customLabel;
    }
    const int radElec = srcGraph.effectiveAtomRadicalElectrons(oa.id);
    if (radElec > 0 && oa.radicalSpinCode == 0) {
        for (int r = 0; r < std::min(radElec, 2); ++r) {
            ChemSymbolAnnotation rs;
            rs.kind = ChemSymbolKind::RadicalDot;
            rs.attachedAtomId = nid;
            rs.pos = oa.pos;
            subG.addSymbol(rs);
        }
    }
}

} // namespace

bool IoChemBridge::cleanUpStructure2D(ChemGraph& graph, const std::unordered_set<uint32_t>& selectedAtoms, float targetBondLengthPt) {
    if (graph.atoms().empty()) return false;
    const float L = std::max(4.0f, targetBondLengthPt);
    const auto floatingSnaps = snapshotResolvedFloatingSymbols(graph);

    auto comps = graph.allConnectedComponents();
    bool cleanedAny = false;

    for (const auto& comp : comps) {
        std::vector<uint32_t> stdAtoms;
        std::unordered_set<uint32_t> selInComp;
        for (uint32_t aid : comp.atomIds) {
            const Atom* a = graph.findAtom(aid);
            if (!a || a->atomicNumber == 0 || a->nodeKind != SpecialNodeKind::StandardAtom) continue;
            stdAtoms.push_back(aid);
            if (selectedAtoms.count(aid)) selInComp.insert(aid);
        }
        if (!selectedAtoms.empty() && selInComp.empty()) continue;
        if (stdAtoms.size() < 2) continue;

        // ====================================================================
        // MODE A: LOCAL PARTIAL SELECTION CLEAN UP!
        // Unselected scaffold atoms (`stdAtoms \ selInComp`) move EXACTLY 0.000 pt!
        // ====================================================================
        if (!selectedAtoms.empty() && selInComp.size() < stdAtoms.size()) {
            struct BoundaryLink { uint32_t fixedId; uint32_t selId; };
            std::vector<BoundaryLink> bLinks;
            for (uint32_t sid : selInComp) {
                for (uint32_t nb : graph.neighborAtoms(sid)) {
                    const Atom* na = graph.findAtom(nb);
                    if (!na || na->atomicNumber == 0 || na->nodeKind != SpecialNodeKind::StandardAtom) continue;
                    if (!selInComp.count(nb)) bLinks.push_back({nb, sid});
                }
            }

            // Subcase A1: Single-attachment substituent (e.g. -CMe3, -CF3, -iPr, -Ph, -Boc, side-chain)
            if (bLinks.size() == 1) {
                uint32_t uFixed = bLinks[0].fixedId;
                uint32_t uRoot  = bLinks[0].selId;
                const Atom* aFixed = graph.findAtom(uFixed);
                const Atom* aRoot  = graph.findAtom(uRoot);
                if (!aFixed || !aRoot) continue;

                Vec2 uAxis = (aRoot->pos - aFixed->pos);
                uAxis = (uAxis.lengthSq() > 1e-4f) ? uAxis.normalized() : graph.computeSproutDirection(uFixed);
                Vec2 pRoot = aFixed->pos + uAxis * L;

                // Crisp 2D Tetrahedral Cross Regularizer for quaternary groups (`-CMe3` / `-CF3` / `-SiMe3` / `-CCl3`)!
                std::vector<uint32_t> selNeighborsOfRoot;
                bool allMonovalentLeaves = true;
                for (uint32_t nb : graph.neighborAtoms(uRoot)) {
                    if (nb == uFixed) continue;
                    if (!selInComp.count(nb) || graph.neighborAtoms(nb).size() != 1) {
                        allMonovalentLeaves = false;
                        break;
                    }
                    selNeighborsOfRoot.push_back(nb);
                }

                if (allMonovalentLeaves && selInComp.size() == 4 && selNeighborsOfRoot.size() == 3) {
                    std::string origRootCip = perceiveAtomCIP(graph, uRoot);
                    Vec2 nPerp = uAxis.perp();
                    const Vec2 targets[3] = {
                        pRoot + uAxis * L,
                        pRoot + nPerp * L,
                        pRoot - nPerp * L
                    };
                    // Pick permutation minimizing sum of squared displacements from current leaf positions!
                    int perm[3] = {0, 1, 2};
                    int bestPerm[3] = {0, 1, 2};
                    float bestCost = 1e30f;
                    do {
                        float cost = 0.0f;
                        for (int k = 0; k < 3; ++k) {
                            cost += distanceSq(graph.findAtom(selNeighborsOfRoot[size_t(k)])->pos, targets[perm[k]]);
                        }
                        if (cost < bestCost) {
                            bestCost = cost;
                            bestPerm[0] = perm[0]; bestPerm[1] = perm[1]; bestPerm[2] = perm[2];
                        }
                    } while (std::next_permutation(perm, perm + 3));

                    if (Atom* mutRoot = graph.findAtomMutable(uRoot)) {
                        mutRoot->pos = pRoot;
                        mutRoot->posZ = aFixed->posZ;
                    }
                    for (int k = 0; k < 3; ++k) {
                        if (Atom* mutLeaf = graph.findAtomMutable(selNeighborsOfRoot[size_t(k)])) {
                            mutLeaf->pos = targets[bestPerm[k]];
                            mutLeaf->posZ = aFixed->posZ;
                        }
                    }
                    if (!origRootCip.empty() && perceiveAtomCIP(graph, uRoot) != origRootCip) {
                        for (uint32_t incB : graph.incidentBonds(uRoot)) {
                            if (Bond* mb = graph.findBondMutable(incB)) {
                                if (mb->stereo == BondStereo::SolidWedge) mb->stereo = BondStereo::HashedWedge;
                                else if (mb->stereo == BondStereo::HashedWedge) mb->stereo = BondStereo::SolidWedge;
                            }
                        }
                    }
                    graph.syncMultiAttachmentNodes();
                    cleanedAny = true;
                    continue;
                }

                // General single-attachment substituent (`-iPr`, `-Et`, `-Ph`, ring/chain substituent):
                // Build temporary subgraph `{uFixed} ∪ selInComp`, run stereo-retaining `gen2d`, and rigidly SO(2)-anchor `uFixed -> uRoot`!
                GraphSelectionSet subSel;
                subSel.atoms = selInComp;
                subSel.atoms.insert(uFixed);
                ChemGraph subG;
                std::unordered_map<uint32_t, uint32_t> mainToSub, subToMain;
                for (uint32_t aid : subSel.atoms) {
                    if (const Atom* oa = graph.findAtom(aid)) {
                        uint32_t nid = subG.addAtom(oa->pos, oa->atomicNumber);
                        copyAtomElectronicStateToCleanupSubgraph(graph, *oa, subG, nid);
                        mainToSub[aid] = nid;
                        subToMain[nid] = aid;
                    }
                }
                for (uint32_t bid : comp.bondIds) {
                    const Bond* b = graph.findBond(bid);
                    if (b && mainToSub.count(b->atomA) && mainToSub.count(b->atomB)) {
                        subG.addBond(mainToSub[b->atomA], mainToSub[b->atomB], b->order, b->stereo);
                    }
                }
                std::unordered_map<uint32_t, int> subToMolIdx;
                const std::string subMolIn = writeGraphToV2000Mol(subG, L, false, &subToMolIdx);
                std::string subMolOut;
                ParsedV2000Mol laidOutSub;
                if (!subMolIn.empty() &&
                    runObabelCli({"-imol", "-omol", "--gen2d"}, subMolIn, subMolOut) &&
                    parseV2000Mol(subMolOut, laidOutSub) &&
                    laidOutSub.atoms.size() >= subToMolIdx.size()) {
                    std::vector<float> obLens;
                    for (const auto& obb : laidOutSub.bonds) {
                        float dx = laidOutSub.atoms[size_t(obb.a2)].x - laidOutSub.atoms[size_t(obb.a1)].x;
                        float dy = laidOutSub.atoms[size_t(obb.a2)].y - laidOutSub.atoms[size_t(obb.a1)].y;
                        float d = std::sqrt(dx * dx + dy * dy);
                        if (d > 1e-3f) obLens.push_back(d);
                    }
                    float med = 1.5f;
                    if (!obLens.empty()) { std::sort(obLens.begin(), obLens.end()); med = obLens[obLens.size() / 2]; }
                    float sc = L / std::max(0.1f, med);

                    auto obPt = [&](uint32_t mainAid) -> Vec2 {
                        auto it = subToMolIdx.find(mainToSub[mainAid]);
                        if (it == subToMolIdx.end() || size_t(it->second) >= laidOutSub.atoms.size()) return Vec2{};
                        const auto& oa = laidOutSub.atoms[size_t(it->second)];
                        return Vec2{oa.x, -oa.y} * sc;
                    };
                    Vec2 qFixed = obPt(uFixed);
                    Vec2 qRoot  = obPt(uRoot);
                    Vec2 qVec   = qRoot - qFixed;
                    if (qVec.lengthSq() > 1e-4f) {
                        float rot = std::atan2(uAxis.y, uAxis.x) - std::atan2(qVec.y, qVec.x);
                        for (uint32_t sid : selInComp) {
                            if (Atom* mutA = graph.findAtomMutable(sid)) {
                                mutA->pos  = aFixed->pos + (obPt(sid) - qFixed).rotated(rot);
                                mutA->posZ = aFixed->posZ;
                            }
                        }
                        graph.syncMultiAttachmentNodes();
                        cleanedAny = true;
                        continue;
                    }
                }
            }

            // Subcase A2: Multi-anchor internal linker / partial selection with unselected Dirichlet boundary frozen at 0.000 pt!
            // Relax angles and bond lengths at the selection boundary to preserve closure in partially selected rings.
            std::unordered_map<uint32_t, Vec2> curPos;
            for (uint32_t aid : stdAtoms) curPos[aid] = graph.findAtom(aid)->pos;

            for (int iter = 0; iter < 150; ++iter) {
                std::unordered_map<uint32_t, Vec2> grad;
                // 1. Bond-length springs (target = L)
                for (uint32_t bid : comp.bondIds) {
                    const Bond* b = graph.findBond(bid);
                    if (!b || !curPos.count(b->atomA) || !curPos.count(b->atomB)) continue;
                    bool movA = selInComp.count(b->atomA) > 0;
                    bool movB = selInComp.count(b->atomB) > 0;
                    if (!movA && !movB) continue;
                    Vec2 d = curPos[b->atomB] - curPos[b->atomA];
                    float len = d.length();
                    Vec2 u = (len > 1e-4f) ? (d / len) : Vec2{1.0f, 0.0f};
                    float err = len - L;
                    if (movA && movB) {
                        grad[b->atomA] += u * (0.38f * err);
                        grad[b->atomB] -= u * (0.38f * err);
                    } else if (movA) {
                        grad[b->atomA] += u * (0.55f * err);
                    } else {
                        grad[b->atomB] -= u * (0.55f * err);
                    }
                }
                // 2. Angular hybridization springs (180° for sp, 90° for 4-valent cross, 120° for sp2/sp3)
                for (uint32_t centerId : stdAtoms) {
                    auto nbs = graph.neighborAtoms(centerId);
                    if (nbs.size() < 2 || nbs.size() > 4) continue;
                    bool isSp = false;
                    for (uint32_t inc : graph.incidentBonds(centerId)) {
                        if (const Bond* ib = graph.findBond(inc); ib && ib->order == BondOrder::Triple) isSp = true;
                    }
                    if (nbs.size() == 2 && !isSp) {
                        const Bond* b0 = graph.findBondBetween(centerId, nbs[0]);
                        const Bond* b1 = graph.findBondBetween(centerId, nbs[1]);
                        if (b0 && b1 && b0->order == BondOrder::Double && b1->order == BondOrder::Double) isSp = true;
                    }
                    float idealCos = isSp ? -1.0f : ((nbs.size() == 4) ? 0.0f : -0.5f); // 180°, 90°, or 120°
                    float targetSpan = 2.0f * L * std::sqrt(std::max(0.05f, 0.5f * (1.0f - idealCos)));
                    for (size_t i = 0; i < nbs.size(); ++i) {
                        for (size_t j = i + 1; j < nbs.size(); ++j) {
                            uint32_t u = nbs[i], v = nbs[j];
                            if (!curPos.count(u) || !curPos.count(v)) continue;
                            bool movU = selInComp.count(u) > 0;
                            bool movV = selInComp.count(v) > 0;
                            if (!movU && !movV) continue;
                            Vec2 d = curPos[v] - curPos[u];
                            float dist = d.length();
                            if (dist < 1e-4f) continue;
                            float span = (nbs.size() == 4 && std::abs(dist - 2.0f * L) < std::abs(dist - 1.4142136f * L))
                                ? (2.0f * L) : targetSpan;
                            Vec2 dir = d / dist;
                            float err = dist - span;
                            if (movU && movV) {
                                grad[u] += dir * (0.14f * err);
                                grad[v] -= dir * (0.14f * err);
                            } else if (movU) {
                                grad[u] += dir * (0.22f * err);
                            } else {
                                grad[v] -= dir * (0.22f * err);
                            }
                        }
                    }
                }
                for (uint32_t sid : selInComp) {
                    Vec2 step = grad[sid];
                    float sl = step.length();
                    if (sl > L * 0.25f) step = step * ((L * 0.25f) / sl);
                    curPos[sid] += step;
                }
            }
            for (uint32_t sid : selInComp) {
                if (Atom* mutA = graph.findAtomMutable(sid)) mutA->pos = curPos[sid];
            }
            graph.syncMultiAttachmentNodes();
            cleanedAny = true;
            continue;
        }

        // ====================================================================
        // MODE B: WHOLE-COMPONENT 2D CLEAN UP (ZERO 180° FLIPS + FULL E/Z & R/S STEREO RETENTION!)
        // ====================================================================
        std::unordered_map<uint32_t, std::string> origAtomCip;
        std::unordered_map<uint32_t, std::string> origBondCip;
        for (uint32_t aid : stdAtoms) {
            std::string c = perceiveAtomCIP(graph, aid);
            if (!c.empty()) origAtomCip[aid] = c;
        }
        for (uint32_t bid : comp.bondIds) {
            std::string c = perceiveBondCIP(graph, bid);
            if (!c.empty()) origBondCip[bid] = c;
        }

        std::vector<Vec2> origPts;
        std::vector<float> weights;
        origPts.reserve(stdAtoms.size());
        weights.reserve(stdAtoms.size());
        std::unordered_map<uint32_t, int> idToLocal;
        for (size_t i = 0; i < stdAtoms.size(); ++i) {
            idToLocal[stdAtoms[i]] = int(i);
            origPts.push_back(graph.findAtom(stdAtoms[i])->pos);
            weights.push_back(1.0f + float(graph.neighborAtoms(stdAtoms[i]).size())); // Weight scaffold ring atoms higher!
        }

        // B2. Stereo-Retaining External `obabel --gen2d` + Weighted Kabsch SO(2) Orientation Lock!
        {
            ChemGraph subG;
            std::unordered_map<uint32_t, uint32_t> mainToSub;
            for (uint32_t aid : stdAtoms) {
                if (const Atom* oa = graph.findAtom(aid)) {
                    uint32_t nid = subG.addAtom(oa->pos, oa->atomicNumber);
                    copyAtomElectronicStateToCleanupSubgraph(graph, *oa, subG, nid);
                    mainToSub[aid] = nid;
                }
            }
            for (uint32_t bid : comp.bondIds) {
                const Bond* b = graph.findBond(bid);
                if (b && mainToSub.count(b->atomA) && mainToSub.count(b->atomB)) {
                    subG.addBond(mainToSub[b->atomA], mainToSub[b->atomB], b->order, b->stereo);
                }
            }

            std::unordered_map<uint32_t, int> subToMolIdx;
            const std::string molIn = writeGraphToV2000Mol(subG, L, false, &subToMolIdx);
            std::string molOut;
            ParsedV2000Mol laidOut;
            if (molIn.empty() || !runObabelCli({"-imol", "-omol", "--gen2d"}, molIn, molOut) ||
                !parseV2000Mol(molOut, laidOut) || laidOut.atoms.size() < stdAtoms.size()) {
                continue;
            }

            std::vector<float> obLens;
            for (const auto& obb : laidOut.bonds) {
                float dx = laidOut.atoms[size_t(obb.a2)].x - laidOut.atoms[size_t(obb.a1)].x;
                float dy = laidOut.atoms[size_t(obb.a2)].y - laidOut.atoms[size_t(obb.a1)].y;
                float l = std::sqrt(dx * dx + dy * dy);
                if (l > 1e-3f) obLens.push_back(l);
            }
            float med = 1.5f;
            if (!obLens.empty()) {
                std::sort(obLens.begin(), obLens.end());
                med = obLens[obLens.size() / 2];
            }
            float scale = L / std::max(0.1f, med);

            std::vector<Vec2> rawNewPts(stdAtoms.size());
            for (size_t i = 0; i < stdAtoms.size(); ++i) {
                auto it = subToMolIdx.find(mainToSub[stdAtoms[i]]);
                if (it != subToMolIdx.end() && size_t(it->second) < laidOut.atoms.size()) {
                    const auto& oa = laidOut.atoms[size_t(it->second)];
                    rawNewPts[i] = Vec2{oa.x, -oa.y} * scale;
                } else {
                    rawNewPts[i] = origPts[i];
                }
            }

            // Proper SO(2) Kabsch alignment (`det = +1` -> eliminates 180° global flips without inverting chiral centers!)
            Vec2 cS{}, cD{};
            float thetaSO2 = solveKabschSO2Angle(rawNewPts, origPts, weights, &cS, &cD);
            std::vector<Vec2> alignedPts(stdAtoms.size());
            float errSO2 = 0.0f;
            for (size_t i = 0; i < stdAtoms.size(); ++i) {
                alignedPts[i] = cD + (rawNewPts[i] - cS).rotated(thetaSO2);
                errSO2 += weights[i] * distanceSq(alignedPts[i], origPts[i]);
            }

            // For achiral planar molecules (`origAtomCip.empty()`), check if mirror + SO(2) avoids substituent side-flip
            if (origAtomCip.empty()) {
                std::vector<Vec2> mirRaw(stdAtoms.size());
                for (size_t i = 0; i < stdAtoms.size(); ++i) mirRaw[i] = {rawNewPts[i].x, -rawNewPts[i].y};
                Vec2 mcS{}, mcD{};
                float thetaMir = solveKabschSO2Angle(mirRaw, origPts, weights, &mcS, &mcD);
                float errMir = 0.0f;
                std::vector<Vec2> mirAligned(stdAtoms.size());
                for (size_t i = 0; i < stdAtoms.size(); ++i) {
                    mirAligned[i] = mcD + (mirRaw[i] - mcS).rotated(thetaMir);
                    errMir += weights[i] * distanceSq(mirAligned[i], origPts[i]);
                }
                if (errMir < errSO2 * 0.72f) {
                    alignedPts = std::move(mirAligned);
                }
            }

            for (size_t i = 0; i < stdAtoms.size(); ++i) {
                if (Atom* mutA = graph.findAtomMutable(stdAtoms[i])) {
                    mutA->pos  = alignedPts[i];
                    mutA->posZ = 0.0f;
                    mutA->depthShade3D = false;
                }
            }
        }

        // B3. Post-Clean Stereochemical Verification Guard:
        //  1) Verify every original `(E)` / `(Z)` alkene double bond matches `origBondCip`; if inverted on an acyclic alkene,
        //     reflect the smaller substituent side across the `C=C` bond axis so `F/C=C/F` and `F/C=C\F` NEVER collapse!
        for (const auto& [bid, expectedEz] : origBondCip) {
            std::string curEz = perceiveBondCIP(graph, bid);
            if (!curEz.empty() && curEz != expectedEz) {
                const Bond* db = graph.findBond(bid);
                if (!db) continue;
                const Atom* a0 = graph.findAtom(db->atomA);
                const Atom* a1 = graph.findAtom(db->atomB);
                if (!a0 || !a1) continue;
                std::unordered_set<uint32_t> sideB;
                std::queue<uint32_t> q;
                sideB.insert(db->atomB);
                q.push(db->atomB);
                bool inCycle = false;
                while (!q.empty()) {
                    uint32_t u = q.front(); q.pop();
                    for (uint32_t inc : graph.incidentBonds(u)) {
                        if (inc == bid) continue;
                        const Bond* eb = graph.findBond(inc);
                        if (!eb) continue;
                        uint32_t v = (eb->atomA == u) ? eb->atomB : eb->atomA;
                        if (v == db->atomA) { inCycle = true; break; }
                        if (sideB.insert(v).second) q.push(v);
                    }
                    if (inCycle) break;
                }
                if (!inCycle) {
                    Vec2 axis = (a1->pos - a0->pos).normalized();
                    for (uint32_t sid : sideB) {
                        if (sid == db->atomB) continue;
                        if (Atom* ma = graph.findAtomMutable(sid)) {
                            Vec2 rel = ma->pos - a1->pos;
                            Vec2 proj = axis * rel.dot(axis);
                            ma->pos = a1->pos + proj * 2.0f - rel;
                        }
                    }
                }
            }
        }

        //  2) Verify every original `(R)` / `(S)` tetrahedral stereocenter matches `origAtomCip`!
        for (const auto& [aid, expectedRs] : origAtomCip) {
            std::string curRs = perceiveAtomCIP(graph, aid);
            if (!curRs.empty() && curRs != expectedRs) {
                for (uint32_t inc : graph.incidentBonds(aid)) {
                    Bond* mb = graph.findBondMutable(inc);
                    if (!mb) continue;
                    bool originHere =
                        (mb->atomA == aid && (mb->stereo == BondStereo::SolidWedge || mb->stereo == BondStereo::HashedWedge)) ||
                        (mb->atomB == aid && (mb->stereo == BondStereo::SolidWedgeRev || mb->stereo == BondStereo::HashedWedgeRev));
                    if (originHere) {
                        if (mb->stereo == BondStereo::SolidWedge) mb->stereo = BondStereo::HashedWedge;
                        else if (mb->stereo == BondStereo::HashedWedge) mb->stereo = BondStereo::SolidWedge;
                        else if (mb->stereo == BondStereo::SolidWedgeRev) mb->stereo = BondStereo::HashedWedgeRev;
                        else if (mb->stereo == BondStereo::HashedWedgeRev) mb->stereo = BondStereo::SolidWedgeRev;
                    }
                }
            }
        }

        graph.syncMultiAttachmentNodes();
        cleanedAny = true;
    }

    if (cleanedAny) {
        restoreResolvedFloatingSymbols(graph, floatingSnaps, L);
        graph.syncAttachedSymbols();
        refreshAutoCIP(graph);
        graph.bumpRevision();
    }
    return cleanedAny;
}

bool IoChemBridge::cleanUpStructure3D(ChemGraph& graph,
                                      const std::unordered_set<uint32_t>& selectedAtoms,
                                      float targetBondLengthPt,
                                      bool enableDepthShading) {
    if (graph.atoms().empty()) return false;
    const float L = std::max(4.0f, targetBondLengthPt);
    const auto floatingSnaps = snapshotResolvedFloatingSymbols(graph);

    auto comps = graph.allConnectedComponents();
    bool cleanedAny = false;

    for (const auto& comp : comps) {
        std::vector<uint32_t> stdAtoms;
        bool hitSel = selectedAtoms.empty();
        for (uint32_t aid : comp.atomIds) {
            const Atom* a = graph.findAtom(aid);
            if (!a || a->atomicNumber == 0 || a->nodeKind != SpecialNodeKind::StandardAtom) continue;
            stdAtoms.push_back(aid);
            if (selectedAtoms.count(aid)) hitSel = true;
        }
        if (!hitSel || stdAtoms.size() < 2) continue;

        ChemGraph subG;
        std::unordered_map<uint32_t, uint32_t> mainToSub;
        std::vector<Vec2> origXY;
        std::vector<float> weights;
        for (uint32_t aid : stdAtoms) {
            const Atom* oa = graph.findAtom(aid);
            uint32_t nid = subG.addAtom(oa->pos, oa->atomicNumber);
            copyAtomElectronicStateToCleanupSubgraph(graph, *oa, subG, nid);
            mainToSub[aid] = nid;
            origXY.push_back(oa->pos);
            weights.push_back(1.0f + float(graph.neighborAtoms(aid).size()));
        }
        for (uint32_t bid : comp.bondIds) {
            const Bond* b = graph.findBond(bid);
            if (b && mainToSub.count(b->atomA) && mainToSub.count(b->atomB)) {
                subG.addBond(mainToSub[b->atomA], mainToSub[b->atomB], b->order, b->stereo);
            }
        }

        std::unordered_map<uint32_t, int> subToMolIdx;
        const std::string molIn = writeGraphToV2000Mol(subG, L, false, &subToMolIdx);
        std::string molOut;
        ParsedV2000Mol mol3d;
        if (molIn.empty() || !runObabelCli({"-imol", "-omol", "--gen3d"}, molIn, molOut) ||
            !parseV2000Mol(molOut, mol3d) || mol3d.atoms.size() < stdAtoms.size()) {
            continue;
        }

        std::vector<float> lens3d;
        for (uint32_t bid : comp.bondIds) {
            const Bond* b = graph.findBond(bid);
            if (!b || !mainToSub.count(b->atomA) || !mainToSub.count(b->atomB)) continue;
            auto it0 = subToMolIdx.find(mainToSub[b->atomA]);
            auto it1 = subToMolIdx.find(mainToSub[b->atomB]);
            if (it0 == subToMolIdx.end() || it1 == subToMolIdx.end()) continue;
            if (size_t(it0->second) >= mol3d.atoms.size() || size_t(it1->second) >= mol3d.atoms.size()) continue;
            const auto& a0 = mol3d.atoms[size_t(it0->second)];
            const auto& a1 = mol3d.atoms[size_t(it1->second)];
            float dx = a1.x - a0.x;
            float dy = a1.y - a0.y;
            float dz = a1.z - a0.z;
            float d3 = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (d3 > 1e-3f) lens3d.push_back(d3);
        }
        float med3d = 1.52f;
        if (!lens3d.empty()) {
            std::sort(lens3d.begin(), lens3d.end());
            med3d = lens3d[lens3d.size() / 2];
        }
        float scale = L / std::max(0.1f, med3d);

        // Right-handed paper-perspective coordinates: (+X right, +Y down on screen = -ObY, +Z towards viewer = +ObZ)
        std::vector<Vec3> pts3(stdAtoms.size());
        std::vector<Vec2> projXY(stdAtoms.size());
        float sumZ = 0.0f;
        for (size_t i = 0; i < stdAtoms.size(); ++i) {
            auto it = subToMolIdx.find(mainToSub[stdAtoms[i]]);
            if (it != subToMolIdx.end() && size_t(it->second) < mol3d.atoms.size()) {
                const auto& oa = mol3d.atoms[size_t(it->second)];
                pts3[i] = {oa.x * scale, -oa.y * scale, oa.z * scale};
            } else {
                pts3[i] = {origXY[i].x, origXY[i].y, 0.0f};
            }
            projXY[i] = {pts3[i].x, pts3[i].y};
            sumZ += pts3[i].z;
        }
        float meanZ = sumZ / float(stdAtoms.size());
        Vec2 cS{}, cD{};
        float thetaZ = solveKabschSO2Angle(projXY, origXY, weights, &cS, &cD);

        std::unordered_set<uint32_t> scopeSet(stdAtoms.begin(), stdAtoms.end());
        for (size_t i = 0; i < stdAtoms.size(); ++i) {
            Vec2 rotXY = cD + (projXY[i] - cS).rotated(thetaZ);
            if (Atom* mutA = graph.findAtomMutable(stdAtoms[i])) {
                mutA->pos = rotXY;
                mutA->posZ = pts3[i].z - meanZ;
                mutA->depthShade3D = enableDepthShading;
            }
        }
        graph.syncMultiAttachmentNodes();
        graph.syncBondZLayersFrom3D(scopeSet);
        cleanedAny = true;
    }

    if (cleanedAny) {
        restoreResolvedFloatingSymbols(graph, floatingSnaps, L);
        graph.syncAttachedSymbols();
        graph.bumpRevision();
    }
    return cleanedAny;
}

// ============================================================================
// Exact Rational Gaussian-Elimination Reaction Balancer (Elements + Net Charge!)
// ============================================================================
BalancedReactionResult IoChemBridge::balanceReactionEquation(const std::vector<std::string>& reactantFormulas,
                                                             const std::vector<int>& reactantCharges,
                                                             const std::vector<std::string>& productFormulas,
                                                             const std::vector<int>& productCharges) {
    BalancedReactionResult res;
    const size_t nR = reactantFormulas.size();
    const size_t nP = productFormulas.size();
    const size_t nCols = nR + nP;
    if (nR == 0 || nP == 0) {
        res.errorMessage = "配平需要至少 1 个反应物和 1 个产物。";
        return res;
    }

    // Recursive Hill/parenthesized formula parser: supports `Fe2(SO4)3`, `[Fe(CN)6]`, `H2O`, `CO2`, `e-`
    auto parseFormulaMap = [](const std::string& raw, int& ioCharge, std::map<std::string, int64_t>& outMap) -> bool {
        std::string s;
        for (char c : raw) if (c != ' ' && c != '\t') s.push_back(c);
        if (s.empty()) return false;
        if (s == "e-" || s == "e") { ioCharge -= 1; return true; }

        // Parse optional trailing charge (`Fe^2+`, `Fe2+`? Only explicit `^2+`, `^3-`, `+`, `-` at end)
        size_t caret = s.find('^');
        if (caret != std::string::npos) {
            std::string chStr = s.substr(caret + 1);
            s = s.substr(0, caret);
            int sgn = (chStr.find('-') != std::string::npos) ? -1 : 1;
            int mag = 0;
            for (char dc : chStr) if (dc >= '0' && dc <= '9') mag = mag * 10 + (dc - '0');
            if (mag == 0) mag = 1;
            ioCharge += sgn * mag;
        }

        std::vector<std::map<std::string, int64_t>> stack(1);
        size_t i = 0;
        while (i < s.size()) {
            char c = s[i];
            if (c == '(' || c == '[') {
                stack.emplace_back();
                ++i;
            } else if (c == ')' || c == ']') {
                if (stack.size() < 2) return false;
                ++i;
                int64_t mult = 0;
                while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
                    mult = mult * 10 + (s[i] - '0');
                    ++i;
                }
                if (mult == 0) mult = 1;
                auto top = std::move(stack.back());
                stack.pop_back();
                for (const auto& [el, cnt] : top) stack.back()[el] += cnt * mult;
            } else if (c >= 'A' && c <= 'Z') {
                std::string el(1, c);
                ++i;
                while (i < s.size() && s[i] >= 'a' && s[i] <= 'z') {
                    el.push_back(s[i]);
                    ++i;
                }
                int64_t cnt = 0;
                while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
                    cnt = cnt * 10 + (s[i] - '0');
                    ++i;
                }
                if (cnt == 0) cnt = 1;
                stack.back()[el] += cnt;
            } else if (c == '+' || c == '-') {
                ioCharge += (c == '+') ? 1 : -1;
                ++i;
            } else {
                ++i;
            }
        }
        if (stack.size() != 1) return false;
        outMap = std::move(stack.back());
        return !outMap.empty() || ioCharge != 0;
    };

    std::vector<std::map<std::string, int64_t>> speciesMaps(nCols);
    std::vector<int64_t> charges(nCols, 0);
    std::vector<std::string> rowNames;

    for (size_t j = 0; j < nCols; ++j) {
        const std::string& f = (j < nR) ? reactantFormulas[j] : productFormulas[j - nR];
        int ch = (j < nR)
            ? ((j < reactantCharges.size()) ? reactantCharges[j] : 0)
            : (((j - nR) < productCharges.size()) ? productCharges[j - nR] : 0);
        if (!parseFormulaMap(f, ch, speciesMaps[j])) {
            res.errorMessage = "无法解析化学式: " + f;
            return res;
        }
        charges[j] = ch;
        for (const auto& [el, _] : speciesMaps[j]) {
            if (std::find(rowNames.begin(), rowNames.end(), el) == rowNames.end()) {
                rowNames.push_back(el);
            }
        }
    }

    bool anyCharged = false;
    for (int64_t ch : charges) if (ch != 0) anyCharged = true;
    const size_t nRows = rowNames.size() + (anyCharged ? 1 : 0);

    // Build exact integer stoichiometric conservation matrix M (reactants +count, products -count)
    std::vector<std::vector<int64_t>> M(nRows, std::vector<int64_t>(nCols, 0));
    for (size_t r = 0; r < rowNames.size(); ++r) {
        const std::string& el = rowNames[r];
        for (size_t j = 0; j < nCols; ++j) {
            int64_t sgn = (j < nR) ? 1 : -1;
            auto it = speciesMaps[j].find(el);
            if (it != speciesMaps[j].end()) M[r][j] = sgn * it->second;
        }
    }
    if (anyCharged) {
        for (size_t j = 0; j < nCols; ++j) {
            M[nRows - 1][j] = ((j < nR) ? 1 : -1) * charges[j];
        }
    }

    // Exact GCD-normalized fraction-free Gauss-Jordan RREF over Z!
    std::vector<int> pivotColForRow;
    std::vector<uint8_t> isPivotCol(nCols, 0);
    size_t pivRow = 0;
    for (size_t col = 0; col < nCols && pivRow < nRows; ++col) {
        size_t sel = pivRow;
        while (sel < nRows && M[sel][col] == 0) ++sel;
        if (sel == nRows) continue;
        std::swap(M[pivRow], M[sel]);
        if (M[pivRow][col] < 0) {
            for (size_t c = 0; c < nCols; ++c) M[pivRow][c] = -M[pivRow][c];
        }
        for (size_t r = 0; r < nRows; ++r) {
            if (r == pivRow || M[r][col] == 0) continue;
            int64_t a = M[pivRow][col];
            int64_t b = M[r][col];
            int64_t g = gcdInt64(a, b);
            int64_t mulR = a / g;
            int64_t mulP = b / g;
            int64_t rowG = 0;
            for (size_t c = 0; c < nCols; ++c) {
                M[r][c] = M[r][c] * mulR - M[pivRow][c] * mulP;
                if (M[r][c] != 0) rowG = (rowG == 0) ? std::abs(M[r][c]) : gcdInt64(rowG, M[r][c]);
            }
            if (rowG > 1) {
                for (size_t c = 0; c < nCols; ++c) M[r][c] /= rowG;
            }
        }
        pivotColForRow.push_back(int(col));
        isPivotCol[col] = 1;
        ++pivRow;
    }

    const size_t rank = pivotColForRow.size();
    const size_t nullity = nCols - rank;
    if (nullity == 0) {
        res.errorMessage = "该反应无非零守恒解（请检查元素种类或离子净电荷是否守恒，例如 Fe²⁺ → Fe³⁺ 缺少电子守恒）。";
        return res;
    }
    if (nullity > 1) {
        res.errorMessage = "该反应存在多个独立化学计量自由度（欠定方程组，自由度 = " + std::to_string(nullity) + "），请补充副产物或半反应物质。";
        return res;
    }

    // Unique 1D nullspace! Find the single free column `freeCol`
    size_t freeCol = 0;
    for (size_t c = 0; c < nCols; ++c) {
        if (!isPivotCol[c]) { freeCol = c; break; }
    }

    // LCM of all pivot entries M[r][pivotCol]
    int64_t commonLcm = 1;
    for (size_t r = 0; r < rank; ++r) {
        int64_t pv = std::abs(M[r][size_t(pivotColForRow[r])]);
        commonLcm = (commonLcm / gcdInt64(commonLcm, pv)) * pv;
    }

    std::vector<int64_t> x(nCols, 0);
    x[freeCol] = commonLcm;
    for (size_t r = 0; r < rank; ++r) {
        int pc = pivotColForRow[r];
        int64_t pv = M[r][size_t(pc)]; // > 0
        // pv * x[pc] + M[r][freeCol] * x[freeCol] = 0
        x[size_t(pc)] = (-M[r][freeCol]) * (commonLcm / pv);
    }

    // Normalize sign if all negative
    bool allNeg = true;
    for (int64_t v : x) if (v >= 0) allNeg = false;
    if (allNeg) for (int64_t& v : x) v = -v;

    // Every stoichiometric coefficient MUST be strictly positive (`x_j > 0`)!
    int64_t allG = 0;
    for (int64_t v : x) {
        if (v <= 0) {
            res.errorMessage = "求得非正化学计量系数（反应物/产物方向与原子或电荷守恒冲突）。";
            return res;
        }
        allG = (allG == 0) ? v : gcdInt64(allG, v);
    }
    for (int64_t& v : x) v /= allG;

    res.reactantCoeffs.assign(x.begin(), x.begin() + static_cast<std::ptrdiff_t>(nR));
    res.productCoeffs.assign(x.begin() + static_cast<std::ptrdiff_t>(nR), x.end());
    res.success = true;

    std::ostringstream eq;
    for (size_t i = 0; i < nR; ++i) {
        if (i > 0) eq << " + ";
        if (res.reactantCoeffs[i] > 1) eq << res.reactantCoeffs[i] << " ";
        eq << reactantFormulas[i];
    }
    eq << " → ";
    for (size_t i = 0; i < nP; ++i) {
        if (i > 0) eq << " + ";
        if (res.productCoeffs[i] > 1) eq << res.productCoeffs[i] << " ";
        eq << productFormulas[i];
    }
    res.formattedEquation = eq.str();
    return res;
}

BalancedReactionResult IoChemBridge::balanceCanvasReaction(ChemGraph& graph, bool annotateCanvasCoefficients) {
    BalancedReactionResult res;
    auto comps = graph.allConnectedComponents();
    if (comps.size() < 2) {
        res.errorMessage = "画布上至少需要 2 个独立分子组分（反应物与产物）。";
        return res;
    }

    // Find reaction arrow X-midpoint (or median component X if no arrow yet)
    float splitX = 0.0f;
    bool foundArrow = false;
    for (const auto& ar : graph.arrows()) {
        splitX = (ar.p0.x + ar.p3.x) * 0.5f;
        foundArrow = true;
        break;
    }
    if (!foundArrow) {
        std::vector<float> xs;
        for (const auto& c : comps) xs.push_back(c.centroid.x);
        std::sort(xs.begin(), xs.end());
        splitX = 0.5f * (xs[xs.size() / 2 - 1] + xs[xs.size() / 2]);
    }

    std::vector<size_t> rCompIdx, pCompIdx;
    std::vector<std::string> rForms, pForms;
    std::vector<int> rCharges, pCharges;

    for (size_t i = 0; i < comps.size(); ++i) {
        std::unordered_set<uint32_t> aset(comps[i].atomIds.begin(), comps[i].atomIds.end());
        FormulaStats fs = graph.computeFormulaAndWeight(aset);
        if (fs.hillFormula.empty()) continue;
        int netCh = 0;
        for (uint32_t aid : comps[i].atomIds) {
            if (graph.findAtom(aid)) netCh += graph.effectiveAtomCharge(aid);
        }
        if (comps[i].centroid.x <= splitX) {
            rCompIdx.push_back(i);
            rForms.push_back(fs.hillFormula);
            rCharges.push_back(netCh);
        } else {
            pCompIdx.push_back(i);
            pForms.push_back(fs.hillFormula);
            pCharges.push_back(netCh);
        }
    }

    res = balanceReactionEquation(rForms, rCharges, pForms, pCharges);
    if (res.success && annotateCanvasCoefficients) {
        auto placeCoeff = [&](const MoleculeComponent& comp, int64_t coeff) {
            if (coeff <= 1) return;
            float minX = 1e9f, midY = comp.centroid.y;
            for (uint32_t aid : comp.atomIds) {
                if (const Atom* a = graph.findAtom(aid)) minX = std::min(minX, a->pos.x);
            }
            TextCaption tc;
            tc.pos = {minX - 15.0f, midY + 3.5f};
            tc.text = std::to_string(coeff);
            tc.fontSizePt = 11.0f;
            tc.bold = true;
            tc.autoFormulaSubscript = false;
            tc.color = ColorRGBA::fromHex(0x0369A1);
            graph.addCaption(tc);
        };
        for (size_t i = 0; i < rCompIdx.size(); ++i) placeCoeff(comps[rCompIdx[i]], res.reactantCoeffs[i]);
        for (size_t i = 0; i < pCompIdx.size(); ++i) placeCoeff(comps[pCompIdx[i]], res.productCoeffs[i]);
        graph.bumpRevision();
    }
    return res;
}

// ============================================================================
// First-Order 1H NMR Multiplet Splitting Simulator (Recursive Binomial J-Tree!)
// ============================================================================
std::vector<NmrMultipletGroup> IoChemBridge::simulateFirstOrderProtonNmr(const ChemGraph& rawGraph, double spectrometerMHz) {
    std::vector<NmrMultipletGroup> out;
    if (rawGraph.atoms().empty()) return out;
    const double mhz = std::clamp(spectrometerMHz, 60.0, 1200.0);

    ChemGraph graph = rawGraph;
    graph.expandAllNicknames(14.4f);

    // Count total attached hydrogens (implicit + explicit Z=1) per heavy atom
    std::unordered_map<uint32_t, int> totalHs;
    for (const auto& a : graph.atoms()) {
        if (a.atomicNumber <= 1 || a.nodeKind != SpecialNodeKind::StandardAtom) continue;
        int nh = graph.implicitHydrogens(a.id);
        for (uint32_t nb : graph.neighborAtoms(a.id)) {
            if (const Atom* na = graph.findAtom(nb); na && na->atomicNumber == 1) ++nh;
        }
        if (nh > 0) totalHs[a.id] = nh;
    }
    if (totalHs.empty()) return out;

    // Identify aromatic 6-rings
    std::unordered_set<uint32_t> aromAtoms;
    for (const auto& b : graph.bonds()) {
        auto cyc = graph.findSmallestRingForBond(b.id);
        if (cyc.size() == 6) {
            int unsat = 0;
            for (size_t k = 0; k < 6; ++k) {
                const Bond* rb = graph.findBondBetween(cyc[k], cyc[(k + 1) % 6]);
                if (rb && (rb->order == BondOrder::Double || rb->order == BondOrder::Aromatic)) ++unsat;
            }
            if (unsat >= 3) for (uint32_t aid : cyc) aromAtoms.insert(aid);
        }
    }

    auto estimateShiftAndEnv = [&](uint32_t aid, std::string& outEnvKey, std::string& outLabel) -> double {
        const Atom* a = graph.findAtom(aid);
        int nh = totalHs[aid];
        if (a->atomicNumber == 8) {
            bool carboxylic = false;
            for (uint32_t nb : graph.neighborAtoms(aid)) {
                for (uint32_t inc : graph.incidentBonds(nb)) {
                    const Bond* ib = graph.findBond(inc);
                    const Atom* oa = ib ? graph.findAtom(ib->atomA == nb ? ib->atomB : ib->atomA) : nullptr;
                    if (ib && ib->order == BondOrder::Double && oa && oa->atomicNumber == 8) carboxylic = true;
                }
            }
            outLabel = carboxylic ? "-COOH" : "-OH";
            outEnvKey = outLabel;
            return carboxylic ? 11.40 : 4.25;
        }
        if (a->atomicNumber == 7) {
            outLabel = (nh == 2) ? "-NH2" : "-NH-";
            outEnvKey = outLabel;
            return 5.85;
        }
        if (aromAtoms.count(aid)) {
            double shift = 7.26;
            std::vector<int> nbSig;
            for (uint32_t nb : graph.neighborAtoms(aid)) {
                const Atom* na = graph.findAtom(nb);
                if (!na) continue;
                nbSig.push_back(int(na->atomicNumber) * 10 + int(graph.neighborAtoms(nb).size()));
                if (na->atomicNumber == 7) shift += 0.35;
                else if (na->atomicNumber == 8) shift -= 0.32;
            }
            std::sort(nbSig.begin(), nbSig.end());
            std::ostringstream ks; ks << "Ar:" << std::fixed << std::setprecision(2) << shift;
            for (int v : nbSig) ks << ":" << v;
            outEnvKey = ks.str();
            outLabel = "Ar-H";
            return shift;
        }

        // Check sp2 alkene / aldehyde carbon
        bool hasCblO = false, hasCCDouble = false;
        for (uint32_t inc : graph.incidentBonds(aid)) {
            const Bond* ib = graph.findBond(inc);
            if (!ib || ib->order != BondOrder::Double) continue;
            uint32_t other = (ib->atomA == aid) ? ib->atomB : ib->atomA;
            if (const Atom* oa = graph.findAtom(other)) {
                if (oa->atomicNumber == 8) hasCblO = true;
                else if (oa->atomicNumber == 6) hasCCDouble = true;
            }
        }
        if (hasCblO) {
            outLabel = "-CHO";
            outEnvKey = "CHO";
            return 9.76;
        }
        if (hasCCDouble) {
            outLabel = (nh == 2) ? "=CH2" : "=CH-";
            outEnvKey = outLabel + ":" + std::to_string(graph.neighborAtoms(aid).size());
            return (nh == 2) ? 5.28 : 5.78;
        }

        // sp3 C-H / CH2 / CH3 Shoolery-style additive base + α/β substituent increments!
        double base = (nh == 3) ? 0.88 : ((nh == 2) ? 1.28 : 1.55);
        std::vector<std::string> alphaTags;
        for (uint32_t nb : graph.neighborAtoms(aid)) {
            const Atom* na = graph.findAtom(nb);
            if (!na || na->atomicNumber == 1) continue;
            if (na->atomicNumber == 8) { base += 2.45; alphaTags.push_back("O"); }
            else if (na->atomicNumber == 7) { base += 1.55; alphaTags.push_back("N"); }
            else if (na->atomicNumber == 9) { base += 3.10; alphaTags.push_back("F"); }
            else if (na->atomicNumber == 17) { base += 2.15; alphaTags.push_back("Cl"); }
            else if (na->atomicNumber == 35) { base += 1.95; alphaTags.push_back("Br"); }
            else if (na->atomicNumber == 16) { base += 1.35; alphaTags.push_back("S"); }
            else if (aromAtoms.count(nb)) { base += 1.42; alphaTags.push_back("Ar"); }
            else if (na->atomicNumber == 6) {
                bool isCarbonyl = false;
                bool betaHet = false;
                for (uint32_t bInc : graph.incidentBonds(nb)) {
                    const Bond* bb = graph.findBond(bInc);
                    if (!bb) continue;
                    uint32_t bOther = (bb->atomA == nb) ? bb->atomB : bb->atomA;
                    if (bOther == aid) continue;
                    if (const Atom* ba = graph.findAtom(bOther)) {
                        if (bb->order == BondOrder::Double && ba->atomicNumber == 8) isCarbonyl = true;
                        else if (ba->atomicNumber == 8 || ba->atomicNumber == 7 || ba->atomicNumber == 17 || ba->atomicNumber == 35) betaHet = true;
                    }
                }
                if (isCarbonyl) { base += 1.22; alphaTags.push_back("CO"); }
                else if (betaHet) { base += 0.34; alphaTags.push_back("C_betaHet"); }
                else { alphaTags.push_back("C"); }
            }
        }
        std::sort(alphaTags.begin(), alphaTags.end());
        std::ostringstream ks;
        ks << "sp3:H" << nh << ":" << std::fixed << std::setprecision(2) << base;
        for (const auto& t : alphaTags) ks << "_" << t;
        outEnvKey = ks.str();
        outLabel = (nh == 3) ? "-CH3" : ((nh == 2) ? "-CH2-" : "-CH<");
        return base;
    };

    struct AtomGroupMap {
        std::string key;
        std::string label;
        double shift = 0.0;
        std::vector<uint32_t> memberAtoms;
        int totalProtons = 0;
    };
    std::vector<AtomGroupMap> groups;
    std::unordered_map<uint32_t, size_t> atomToGroup;

    for (const auto& [aid, nh] : totalHs) {
        std::string key, lbl;
        double sh = estimateShiftAndEnv(aid, key, lbl);
        size_t foundIdx = ~size_t(0);
        for (size_t gi = 0; gi < groups.size(); ++gi) {
            if (groups[gi].key == key) { foundIdx = gi; break; }
        }
        if (foundIdx == ~size_t(0)) {
            foundIdx = groups.size();
            groups.push_back({key, lbl, sh, {aid}, nh});
        } else {
            groups[foundIdx].memberAtoms.push_back(aid);
            groups[foundIdx].totalProtons += nh;
        }
        atomToGroup[aid] = foundIdx;
    }

    // Build 1st-order vicinal 3J_HH splitting tree for each group!
    for (size_t gi = 0; gi < groups.size(); ++gi) {
        const auto& grp = groups[gi];
        uint32_t repAtom = grp.memberAtoms[0];
        const Atom* ra = graph.findAtom(repAtom);

        std::map<size_t, std::pair<int, double>> coupledGroupCountAndJ; // partnerGroup -> (nEquivalentVicinalH, J_Hz)
        if (ra && ra->atomicNumber == 6) {
            for (uint32_t nb : graph.neighborAtoms(repAtom)) {
                auto itG = atomToGroup.find(nb);
                if (itG == atomToGroup.end() || itG->second == gi) continue; // Homotopic/equivalent neighbors don't split!
                const Atom* na = graph.findAtom(nb);
                if (!na || na->atomicNumber != 6) continue; // Exchangeable OH/NH broadened singlets by default
                int nVicH = totalHs[nb];
                double jVal = 7.1; // Standard alkyl 3J_HH = 7.1 Hz
                if (aromAtoms.count(repAtom) && aromAtoms.count(nb)) {
                    jVal = 7.9; // Ortho aromatic 3J_HH
                } else if (const Bond* b = graph.findBondBetween(repAtom, nb); b && b->order == BondOrder::Double) {
                    std::string ez = perceiveBondCIP(graph, b->id);
                    jVal = (ez == "(Z)") ? 10.8 : 15.6; // Cis vs Trans vinylic 3J_HH!
                }
                coupledGroupCountAndJ[itG->second].first += nVicH;
                coupledGroupCountAndJ[itG->second].second = jVal;
            }
        }

        // Convolve binomial splitting Doublets recursively in Hz!
        std::map<int, double> hzBins; // key = round(offsetHz * 100), value = relative weight
        hzBins[0] = 1.0;
        std::vector<double> allJs;

        for (const auto& [partnerGi, cntAndJ] : coupledGroupCountAndJ) {
            int nSplits = cntAndJ.first;
            double jHz  = cntAndJ.second;
            for (int k = 0; k < nSplits; ++k) {
                allJs.push_back(jHz);
                std::map<int, double> nextBins;
                int halfShift = int(std::round(0.5 * jHz * 100.0));
                for (const auto& [hKey, w] : hzBins) {
                    nextBins[hKey - halfShift] += 0.5 * w;
                    nextBins[hKey + halfShift] += 0.5 * w;
                }
                hzBins = std::move(nextBins);
            }
        }

        NmrMultipletGroup mg;
        mg.label = grp.label;
        mg.centerPpm = grp.shift;
        mg.numProtons = grp.totalProtons;
        mg.jHz = allJs;

        if (allJs.empty()) {
            mg.patternCode = "s";
        } else if (coupledGroupCountAndJ.size() == 1) {
            int n = coupledGroupCountAndJ.begin()->second.first;
            static const char* const kCodes[] = {"s", "d", "t", "q", "quint", "sext", "sept"};
            mg.patternCode = (n >= 0 && n <= 6) ? kCodes[n] : "m";
        } else if (allJs.size() == 2 && std::abs(allJs[0] - allJs[1]) > 0.4) {
            mg.patternCode = "dd";
        } else if (allJs.size() == 3) {
            mg.patternCode = "dt";
        } else {
            mg.patternCode = "m";
        }

        for (const auto& [hKey, relW] : hzBins) {
            double offsetHz = double(hKey) / 100.0;
            mg.lines.push_back({grp.shift + offsetHz / mhz, relW * double(grp.totalProtons)});
        }
        out.push_back(std::move(mg));
    }

    std::sort(out.begin(), out.end(), [](const NmrMultipletGroup& a, const NmrMultipletGroup& b) {
        return a.centerPpm > b.centerPpm; // High-to-low δH textbook reporting order!
    });
    return out;
}

// ============================================================================
// CDXML serialization and parsing
// ============================================================================
std::string IoChemBridge::writeCdxmlString(const ChemGraph& graph, const StyleSheet& style, const PageGrid& pages,
                                           bool omitImages, bool* outOk) {
    return writeStrictCdxmlString(graph, style, pages, omitImages, outOk);
}


bool IoChemBridge::saveCdxml(const ChemGraph& graph, const StyleSheet& style, const PageGrid& pages, const std::string& filePath) {
    QSaveFile f(QString::fromStdString(filePath));
    if (!f.open(QIODevice::WriteOnly)) return false;
    bool writeOk = false;
    std::string s = writeCdxmlString(graph, style, pages, false, &writeOk);
    if (!writeOk || s.empty()) {
        f.cancelWriting();
        return false;
    }
    qint64 written = f.write(s.data(), static_cast<qint64>(s.size()));
    if (written != static_cast<qint64>(s.size())) {
        f.cancelWriting();
        return false;
    }
    return f.commit();
}

namespace {

// ---------------------------------------------------------------------------------------------
// CDXML helpers for rich text runs, nickname nodes, arc arrows and Bézier curves
// ---------------------------------------------------------------------------------------------
struct CdxRun {
    QString text;
    int face = 0;      // CDXML face bits: 1 bold, 2 italic, 4 underline, 32 subscript, 64 superscript, 96 formula.
    float size = 0.0f; // pt (0 = inherit)
    int font = -1;     // fonttable id
    int color = -1;    // colortable index
};

struct CdxText {
    uint32_t xmlId = 0;
    Vec2 p{};
    bool hasP = false;
    Rect2D bb{};
    bool hasBB = false;
    float rotationAngleRad = 0.0f;
    float wordWrapWidthPt = 0.0f;
    QString justification; // Left / Center / Right / Full (Justification | CaptionJustification | LabelJustification)
    QString lineStarts;
    std::vector<CdxRun> runs;
};

QStringList cdxSplitNums(const QXmlStreamAttributes& attrs, const char* key) {
    return attrs.value(QLatin1String(key)).toString().split(' ', Qt::SkipEmptyParts);
}

bool cdxPoint(const QXmlStreamAttributes& attrs, const char* key, Vec2& out) {
    QStringList v = cdxSplitNums(attrs, key);
    if (v.size() < 2) return false;
    out = {v[0].toFloat(), v[1].toFloat()};
    return true;
}

bool cdxRect(const QXmlStreamAttributes& attrs, const char* key, Rect2D& out, Vec2* firstPt = nullptr, Vec2* secondPt = nullptr) {
    QStringList v = cdxSplitNums(attrs, key);
    if (v.size() < 4) return false;
    float x1 = v[0].toFloat(), y1 = v[1].toFloat(), x2 = v[2].toFloat(), y2 = v[3].toFloat();
    if (firstPt) *firstPt = {x1, y1};
    if (secondPt) *secondPt = {x2, y2};
    out = {std::min(x1, x2), std::min(y1, y2), std::max(x1, x2), std::max(y1, y2)};
    return true;
}

// Reads a `<t>` element (reader positioned on its start tag) up to and including `</t>`.
CdxText cdxReadTextElement(QXmlStreamReader& xml) {
    CdxText t;
    const auto attrs = xml.attributes();
    t.xmlId = attrs.value("id").toUInt();
    t.hasP = cdxPoint(attrs, "p", t.p);
    t.hasBB = cdxRect(attrs, "BoundingBox", t.bb);
    if (attrs.hasAttribute("RotationAngle")) {
        double deg = attrs.value("RotationAngle").toDouble() / 65536.0;
        if (std::isfinite(deg)) t.rotationAngleRad = float(deg * double(kDegToRad));
    }
    if (attrs.hasAttribute("WordWrapWidth")) {
        float ww = attrs.value("WordWrapWidth").toFloat();
        if (std::isfinite(ww) && ww > 1.0f) t.wordWrapWidthPt = ww;
    }
    if (attrs.hasAttribute("Justification")) t.justification = attrs.value("Justification").toString();
    else if (attrs.hasAttribute("CaptionJustification")) t.justification = attrs.value("CaptionJustification").toString();
    else if (attrs.hasAttribute("LabelJustification")) t.justification = attrs.value("LabelJustification").toString();
    t.lineStarts = attrs.value("LineStarts").toString();
    int depth = 1;
    while (!xml.atEnd() && depth > 0) {
        xml.readNext();
        if (xml.isEndElement()) {
            --depth;
            continue;
        }
        if (!xml.isStartElement()) continue;
        if (xml.name() == QLatin1String("s")) {
            const auto sa = xml.attributes();
            CdxRun r;
            r.face = sa.hasAttribute("face") ? sa.value("face").toInt() : 0;
            r.size = sa.hasAttribute("size") ? sa.value("size").toFloat() : 0.0f;
            r.font = sa.hasAttribute("font") ? sa.value("font").toInt() : -1;
            r.color = sa.hasAttribute("color") ? sa.value("color").toInt() : -1;
            r.text = xml.readElementText(QXmlStreamReader::IncludeChildElements);
            r.text.replace(QChar('\r'), QChar('\n'));
            t.runs.push_back(std::move(r));
        } else {
            xml.skipCurrentElement();
        }
    }
    // LineStarts stores soft line-break offsets; when WordWrapWidth is present, preserve original soft-wrap
    // spacing so widening a reopened caption smoothly rejoins words without hard newlines.
    if (t.wordWrapWidthPt <= 1.0f && !t.lineStarts.isEmpty()) {
        QStringList ls = t.lineStarts.split(' ', Qt::SkipEmptyParts);
        std::vector<int> breaks;
        for (const QString& s : ls) breaks.push_back(s.toInt());
        int total = 0;
        for (const auto& r : t.runs) total += int(r.text.size());
        std::sort(breaks.begin(), breaks.end());
        int offset = 0;
        size_t bi = 0;
        for (auto& r : t.runs) {
            QString rebuilt;
            for (qsizetype ci = 0; ci < r.text.size(); ++ci) {
                int globalIdx = offset + int(ci);
                while (bi < breaks.size() && breaks[bi] <= 0) ++bi;
                if (bi < breaks.size() && globalIdx == breaks[bi] && globalIdx < total) {
                    if (!rebuilt.endsWith('\n') && !(ci == 0 && offset > 0 && t.runs.front().text.endsWith('\n'))) {
                        // Skip the wrapping space at the end of the preceding line.
                        while (rebuilt.endsWith(' ')) rebuilt.chop(1);
                        rebuilt += '\n';
                    }
                    ++bi;
                    if (r.text[ci] == ' ') continue;
                }
                rebuilt += r.text[ci];
            }
            offset += int(r.text.size());
            r.text = rebuilt;
        }
    }
    return t;
}

QString cdxPlainText(const std::vector<CdxRun>& runs) {
    QString s;
    for (const auto& r : runs) s += r.text;
    return s;
}

QString cdxNormalizeFontFamily(QString name, bool* impliesBold, bool* impliesItalic) {
    name = name.trimmed();
    bool b = false, it = false;
    const QStringList suffixes = {" Bold Italic", " BoldItalic", " Bold", " Italic", " Oblique", " Black", " Semibold"};
    for (const QString& sfx : suffixes) {
        if (name.endsWith(sfx, Qt::CaseInsensitive)) {
            if (sfx.contains("Bold", Qt::CaseInsensitive) || sfx.contains("Black", Qt::CaseInsensitive) ||
                sfx.contains("Semibold", Qt::CaseInsensitive)) b = true;
            if (sfx.contains("Italic", Qt::CaseInsensitive) || sfx.contains("Oblique", Qt::CaseInsensitive)) it = true;
            name.chop(sfx.size());
            break;
        }
    }
    if (impliesBold) *impliesBold = b;
    if (impliesItalic) *impliesItalic = it;
    return name;
}

// Convert CDXML <s> runs to internal label markup (<b>, <i>, <sub>, <sup>, <nosub>).
// Runs carrying the "formula" face (96) are left plain so the smart formula auto-subscript applies.
QString cdxRunsToMarkup(const std::vector<CdxRun>& runs,
                        const std::unordered_map<int, QString>& fontTable,
                        bool stripBold,
                        bool stripItalic,
                        bool wrapNoSubOnNonFormula) {
    QString out;
    for (const auto& r : runs) {
        int face = r.face;
        if (auto it = fontTable.find(r.font); it != fontTable.end()) {
            bool fb = false, fi = false;
            cdxNormalizeFontFamily(it->second, &fb, &fi);
            if (fb) face |= 1;
            if (fi) face |= 2;
        }
        const bool formula = (face & 96) == 96;
        const bool sub = !formula && (face & 32);
        const bool sup = !formula && (face & 64);
        const bool b = (face & 1) && !stripBold;
        const bool itl = (face & 2) && !stripItalic;
        const QStringList pieces = r.text.split('\n');
        for (qsizetype pi = 0; pi < pieces.size(); ++pi) {
            if (pi > 0) out += '\n';
            const QString& piece = pieces[pi];
            if (piece.isEmpty()) continue;
            bool hasDigit = false;
            for (QChar c : piece) {
                if (c.isDigit()) { hasDigit = true; break; }
            }
            const bool ns = wrapNoSubOnNonFormula && !formula && !sub && !sup && hasDigit;
            if (ns) out += "<nosub>";
            if (b) out += "<b>";
            if (itl) out += "<i>";
            if (sub) out += "<sub>";
            else if (sup) out += "<sup>";
            out += piece;
            if (sup) out += "</sup>";
            else if (sub) out += "</sub>";
            if (itl) out += "</i>";
            if (b) out += "</b>";
            if (ns) out += "</nosub>";
        }
    }
    return out;
}

float cdxMeasureLineWidthPt(const QString& plainLine, const QString& family, float sizePt, bool bold, bool italic) {
    static QImage measureDev = []() {
        QImage img(4, 4, QImage::Format_ARGB32_Premultiplied);
        img.setDotsPerMeterX(2835); // 72 dpi: 1 px == 1 pt
        img.setDotsPerMeterY(2835);
        return img;
    }();
    QFont f(family.isEmpty() ? QStringLiteral("Arial") : family);
    f.setPointSizeF(std::max(1.0f, sizePt));
    f.setBold(bold);
    f.setItalic(italic);
    QFontMetricsF fm(f, &measureDev);
    return float(fm.horizontalAdvance(plainLine));
}

bool cdxIsLabelOnlyNodeType(const QString& nt) {
    static const QStringList kTypes = {
        "Fragment", "Nickname", "Unspecified", "GenericNickname", "AnonymousAlternativeGroup",
        "NamedAlternativeGroup", "ElementList", "ElementListNickname", "Formula", "LinkNode"};
    return kTypes.contains(nt);
}

// "N", "NH", "NH2", "HN", "H2N", "OH", "HO", "S", "SH", "15NH", "H34S" ... : labels JChemDraft lays out
// automatically (left/right/above/below H + isotope placement), so they are NOT frozen as custom text on import.
bool cdxIsStandardHeteroLabel(const QString& plain, uint8_t z, uint8_t isotope = 0, bool allowCarbon = false) {
    if (z == 0 || (z == 6 && !allowCarbon)) return false;
    QStringList syms;
    const QString baseSym = QString::fromStdString(elementInfo(z).symbol);
    if (!baseSym.isEmpty()) syms.push_back(baseSym);
    if (z == 1 && isotope == 2) syms.push_back(QStringLiteral("D"));
    if (z == 1 && isotope == 3) syms.push_back(QStringLiteral("T"));
    if (syms.isEmpty()) return false;

    static const QRegularExpression kH(QStringLiteral("^H\\d*$"));
    QString s = plain.trimmed();
    // Normalize Unicode superscript/subscript digits so "¹⁵NH" and "OH₂" match cleanly.
    for (QChar& ch : s) {
        const char16_t u = ch.unicode();
        if (u == 0x2070) ch = QChar('0');
        else if (u == 0x00B9) ch = QChar('1');
        else if (u == 0x00B2) ch = QChar('2');
        else if (u == 0x00B3) ch = QChar('3');
        else if (u >= 0x2074 && u <= 0x2079) ch = QChar('0' + (u - 0x2070));
        else if (u >= 0x2080 && u <= 0x2089) ch = QChar('0' + (u - 0x2080));
        else if (u == 0x207A) ch = QChar('+');
        else if (u == 0x207B) ch = QChar('-');
    }
    // Handle a charge appended to the label text.
    while (!s.isEmpty() && (s.endsWith('+') || s.endsWith('-') || s.endsWith(QChar(0x2212)))) s.chop(1);

    const QString isoStr = (isotope > 0) ? QString::number(isotope) : QString();
    for (const QString& sym : syms) {
        const qsizetype at = s.indexOf(sym);
        if (at < 0) continue;
        // Make sure we matched the full element token (e.g. "N" must not match the "N" of "Na")
        const qsizetype after = at + sym.size();
        if (after < s.size() && s[after].isLower()) continue;
        QString pre = s.left(at);
        const QString post = s.mid(after);
        // Strip matching isotope prefix immediately before the element symbol (e.g. "15NH" or "H34S")
        if (!isoStr.isEmpty() && pre.endsWith(isoStr)) {
            pre.chop(isoStr.size());
        }
        if (!pre.isEmpty() && !kH.match(pre).hasMatch()) continue;
        if (!post.isEmpty() && !kH.match(post).hasMatch()) continue;
        if (!pre.isEmpty() && !post.isEmpty()) continue;
        return true;
    }
    return false;
}

// Cubic Bézier approximation of an elliptical arc c + u*cos(t) + v*sin(t), t in [t0, t0 + dt]
void cdxEllipticArcToCubic(Vec2 c, Vec2 u, Vec2 v, float t0, float dt, Vec2& p0, Vec2& p1, Vec2& p2, Vec2& p3) {
    auto pt = [&](float t) { return c + u * std::cos(t) + v * std::sin(t); };
    auto dpt = [&](float t) { return u * (-std::sin(t)) + v * std::cos(t); };
    const float t1 = t0 + dt;
    const float k = (4.0f / 3.0f) * std::tan(dt * 0.25f);
    p0 = pt(t0);
    p3 = pt(t1);
    p1 = p0 + dpt(t0) * k;
    p2 = p3 - dpt(t1) * k;
}

// Build an arc arrow from tail to head about the supplied center.
ReactionArrow cdxMakeArcArrow(Vec2 tail, Vec2 head, Vec2 center, Vec2 majorEnd, Vec2 minorEnd, float angularDeg,
                              bool haveAxes) {
    const float absSweep = std::abs(angularDeg) * kPi / 180.0f;
    Vec2 u = majorEnd - center;
    Vec2 v = minorEnd - center;
    float ru = u.length(), rv = v.length();
    const bool circular = !haveAxes || ru < 1e-3f || rv < 1e-3f || std::abs(ru - rv) <= 0.04f * std::max(ru, rv);
    if (circular && absSweep > 0.12f && absSweep < 2.0f * kPi - 0.12f && distance(tail, head) > 0.05f) {
        CircularArcGeom g0 = computeChordCircularArc(tail, head, absSweep, false);
        CircularArcGeom g1 = computeChordCircularArc(tail, head, absSweep, true);
        bool useFlip = false;
        if (g0.valid && g1.valid) {
            const float centerSep = distance(g0.center, g1.center);
            if (centerSep < 1e-2f * std::max(1.0f, distance(tail, head))) {
                // Near 180° semicircles have coincident candidate centers; disambiguate via signed AngularSize!
                useFlip = (angularDeg < 0.0f);
            } else if (distance(g1.center, center) < distance(g0.center, center)) {
                useFlip = true;
            }
        }
        return ReactionArrow::makeCircularArc(0, tail, head, absSweep, true, useFlip);
    }
    // Elliptical (or degenerate) arc: single cubic Bézier through the ellipse parameterisation.
    if (!haveAxes || ru < 1e-3f || rv < 1e-3f) {
        return ReactionArrow::makeStraight(0, tail, head, ArrowKind::BezierFull);
    }
    // Solve tail - c = a*u + b*v  (2x2) for the ellipse parameter angle.
    auto paramOf = [&](Vec2 p) {
        Vec2 d = p - center;
        float det = u.x * v.y - u.y * v.x;
        if (std::abs(det) < 1e-6f) return 0.0f;
        float a = (d.x * v.y - d.y * v.x) / det;
        float b = (u.x * d.y - u.y * d.x) / det;
        return std::atan2(b, a);
    };
    float t0 = paramOf(tail);
    float t1 = paramOf(head);
    float d = t1 - t0;
    // Choose the equivalent signed sweep (d or d ± 2π) closest in magnitude to AngularSize.
    float best = d;
    for (float cand : {d, d + 2.0f * kPi, d - 2.0f * kPi}) {
        if (std::abs(std::abs(cand) - absSweep) < std::abs(std::abs(best) - absSweep)) best = cand;
    }
    ReactionArrow a;
    a.kind = ArrowKind::BezierFull;
    cdxEllipticArcToCubic(center, u, v, t0, best, a.p0, a.p1, a.p2, a.p3);
    a.p0 = tail;
    a.p3 = head;
    ReactionArrow::syncTipsFromKind(a);
    return a;
}

ArrowTipStyle cdxTipFromHead(const QString& head, const QString& headType) {
    if (head.isEmpty() || head == QLatin1String("None")) return ArrowTipStyle::None;
    if (head == QLatin1String("HalfLeft")) return ArrowTipStyle::FishhookLeft;
    if (head == QLatin1String("HalfRight")) return ArrowTipStyle::FishhookRight;
    if (headType == QLatin1String("Hollow")) return ArrowTipStyle::HollowOpen;
    if (headType == QLatin1String("Angle")) return ArrowTipStyle::Chevron;
    return ArrowTipStyle::Full;
}

} // namespace

bool IoChemBridge::readCdxmlString(const std::string& xmlContent, ChemGraph& outGraph, StyleSheet* inoutStyle, PageGrid* inoutPages) {
    QXmlStreamReader xml(QByteArray::fromStdString(xmlContent));
    ChemGraph tmpGraph;
    StyleSheet tmpStyle = inoutStyle ? *inoutStyle : StyleSheet{};
    PageGrid tmpPages   = inoutPages ? *inoutPages : PageGrid{};
    bool sawCdxmlRoot = false;
    // Use native Xdc* attributes for files marked Creator="JChemDraft".
    // Read other documents using the standard CDXML elements and attributes.
    bool ownFile = false;
    bool createdByJChemDraft = false;

    std::vector<ColorRGBA> colorTable;
    std::unordered_map<int, QString> fontTable;
    int labelFontId = -1;
    int captionFontId = -1;
    std::unordered_map<uint32_t, uint32_t> cdxmlNodeToAtom;
    std::unordered_map<uint32_t, uint32_t> cdxmlBondToBond;
    std::unordered_map<uint32_t, uint32_t> cdxmlArrowToArrow;
    CdxmlReadIdMaps idMaps;
    std::vector<QString> extensionPayloadsV1;

    struct GroupFrame {
        bool hasStoichTable = false;
        bool hasGroupBox = false;
        Rect2D groupBox{};
        DecodedStoichTableEntry stoichEntry;
        std::vector<size_t> directCaptionIndices;
        std::vector<std::pair<uint32_t, uint32_t>> directCurves; // {xmlId, graphCurveId}
    };
    std::vector<GroupFrame> groupStack;
    std::vector<DecodedStoichTableEntry> decodedStoichTables;

    // External standard <stoichiometrygrid> import state
    bool inForeignStoichGrid = false;
    StoichiometryTableAnnotation foreignStoich;
    std::vector<bool> foreignReactHasEq;
    std::vector<bool> foreignProdHasEq;
    bool foreignStoichCompIsHeader = false;
    bool foreignStoichCompIsReactant = true;
    int foreignStoichCompIdx = -1;

    uint32_t activeNodeAtomId = 0;
    TlcPlateAnnotation* activeTlc = nullptr;
    TlcPlateAnnotation* activeForeignTlc = nullptr;
    int activeForeignTlcLane = -1;

    // Top-level <fragment> bookkeeping (nested nickname fragments are skipped entirely)
    std::vector<int> fragmentStack;
    std::unordered_map<int, int> fragNodeCount;
    std::unordered_map<int, int> fragBondCount;
    int nextFragSerial = 1;

    // Resolve atom tag visibility from the node, then its fragment, then the CDXML root (default visible).
    struct ShowFlags {
        std::optional<bool> number, stereo, enhanced;
    };
    auto readShowFlags = [](const QXmlStreamAttributes& a) {
        ShowFlags f;
        auto rd = [&](const char* key, std::optional<bool>& dst) {
            if (a.hasAttribute(QLatin1String(key))) dst = (a.value(QLatin1String(key)) == QLatin1String("yes"));
        };
        rd("ShowAtomNumber", f.number);
        rd("ShowAtomStereo", f.stereo);
        rd("ShowAtomEnhancedStereo", f.enhanced);
        return f;
    };
    auto mergeShow = [](const ShowFlags& inner, const ShowFlags& outer) {
        ShowFlags r = outer;
        if (inner.number) r.number = inner.number;
        if (inner.stereo) r.stereo = inner.stereo;
        if (inner.enhanced) r.enhanced = inner.enhanced;
        return r;
    };
    ShowFlags rootShow;
    std::unordered_map<int, ShowFlags> fragShow;

    struct NodeRecord {
        uint32_t atomId = 0;
        uint32_t xmlId = 0;
        QString nodeType;
        int fragSerial = 0;
        int charge = 0;
        bool hasLabel = false;
        bool hasChildFragment = false;
        std::optional<int8_t> explicitHydrogens;
        CdxText label;
        std::vector<CdxText> objectTags;
        ShowFlags show;
    };
    std::vector<NodeRecord> nodeRecords;
    int activeNodeRecord = -1;

    struct DeferredBond {
        uint32_t xmlId = 0;
        uint32_t bNode = 0;
        uint32_t eNode = 0;
        BondOrder ord = BondOrder::Single;
        BondStereo st = BondStereo::Plain;
        DoubleBondAlign align = DoubleBondAlign::Auto;
        std::optional<float> lw;
        std::optional<ColorRGBA> col;
        std::optional<ColorRGBA> hl;
        std::string legacyCip;
        bool hideStereo = false;
        int zLayer = 0;
    };
    std::vector<DeferredBond> deferredBonds;

    struct DeferredCaption {
        TextCaption cap;
        uint32_t xmlId = 0;
        uint32_t rawOwnerXmlId = 0;
        bool removed = false;
    };
    std::vector<DeferredCaption> deferredCaptions;

    struct DeferredNodeAttachments {
        uint32_t atomId = 0;
        std::vector<uint32_t> rawHostXmlIds;
    };
    std::vector<DeferredNodeAttachments> deferredAttachments;
    std::vector<std::pair<uint32_t, int>> deferredRepresentCharges;
    std::vector<std::pair<uint32_t, uint32_t>> deferredRepresentRadicals; // {symbolId, targetAtomXmlId}
    std::vector<uint32_t> uncircledPlusSymbolIds; // Unrepresented SymbolType="Plus" candidates (reaction '+' vs charge)

    // Collect one-sided <graphic GraphicType="Bracket"> elements for subsequent pairing.
    struct SingleBracket {
        Vec2 a{}, b{};
        QString type;
        float lipSize = 0.0f;
        std::optional<ColorRGBA> color;
        float lineWidth = 0.0f;
        bool used = false;
    };
    std::vector<SingleBracket> singleBrackets;

    // Resolve ColoredMolecularArea fills from their BasisObjects bond IDs once the bonds exist.
    struct DeferredColoredArea {
        std::vector<uint32_t> bondXmlIds;
        ColorRGBA color{};
    };
    std::vector<DeferredColoredArea> coloredAreas;
    // Legacy <graphic SupersededBy="arrowId" ArrowType="..."> twins of <arrow> elements: exact arrow kind hint
    std::unordered_map<uint32_t, QString> supersededArrowType;
    // Track <arrow> XML IDs that are curved arcs or legacy XdcBezier so SupersededBy never overrides them
    std::unordered_set<uint32_t> nonLinearArrowXmlIds;
    // Track whether each modern <arrow> has parallel shafts (ArrowShaftSpacing > 0) so stale legacy SupersededBy never reverts single-shaft edits!
    std::unordered_set<uint32_t> parallelShaftArrowXmlIds;

    auto lookupColor = [&](int idx) -> std::optional<ColorRGBA> {
        int tableIdx = idx - 2;
        if (tableIdx >= 0 && tableIdx < int(colorTable.size())) {
            return colorTable[size_t(tableIdx)];
        }
        return std::nullopt;
    };
    // Visible non-black ink color, or nullopt for default black text / strokes
    auto lookupInkColor = [&](int idx) -> std::optional<ColorRGBA> {
        auto c = lookupColor(idx);
        if (!c) return std::nullopt;
        if (c->r < 0.02f && c->g < 0.02f && c->b < 0.02f) return std::nullopt;
        return c;
    };

    // Create text captions from a CDXML <t> element (page text, reagent label or stereo tag).
    auto emitCaptionsFromText = [&](const CdxText& t, const QString& suffixMarkup, int defaultFontId, float defaultSize) {
        if (t.runs.empty()) return;
        QString plainAll = cdxPlainText(t.runs);
        if (plainAll.trimmed().isEmpty()) return;

        // Shared caption-level style: font family, size, color, uniform bold / italic
        const CdxRun* first = nullptr;
        for (const auto& r : t.runs) {
            if (!r.text.trimmed().isEmpty()) { first = &r; break; }
        }
        if (!first) first = &t.runs.front();
        int fontId = first->font >= 0 ? first->font : defaultFontId;
        QString family;
        bool famBold = false, famItalic = false;
        if (auto it = fontTable.find(fontId); it != fontTable.end()) {
            family = cdxNormalizeFontFamily(it->second, &famBold, &famItalic);
        }
        bool allBold = true, allItalic = true, anyFormula = false;
        for (const auto& r : t.runs) {
            if (r.text.trimmed().isEmpty()) continue;
            int face = r.face;
            if (auto it = fontTable.find(r.font); it != fontTable.end()) {
                bool fb = false, fi = false;
                cdxNormalizeFontFamily(it->second, &fb, &fi);
                if (fb) face |= 1;
                if (fi) face |= 2;
            }
            if (!(face & 1)) allBold = false;
            if (!(face & 2)) allItalic = false;
            if ((face & 96) == 96) anyFormula = true;
        }
        const float sizePt = first->size > 0.1f ? first->size : (defaultSize > 0.1f ? defaultSize : tmpStyle.fontSizePt);
        std::optional<ColorRGBA> ink = lookupInkColor(first->color);

        QString markup = cdxRunsToMarkup(t.runs, fontTable, allBold, allItalic, anyFormula);
        markup += suffixMarkup;
        // Trim leading / trailing whitespace lines while keeping inner layout
        while (markup.endsWith('\n') || markup.endsWith(' ')) markup.chop(1);
        while (markup.startsWith('\n') || markup.startsWith(' ')) markup.remove(0, 1);
        if (markup.isEmpty()) return;

        TextCaption base;
        base.fontSizePt = sizePt;
        base.angleRad = t.rotationAngleRad;
        if (t.wordWrapWidthPt > 1.0f) base.wrapWidthPt = t.wordWrapWidthPt;
        base.bold = allBold;
        base.italic = allItalic;
        base.autoFormulaSubscript = anyFormula;
        if (ink) base.color = *ink;
        const QString styleFam = QString::fromStdString(tmpStyle.fontFamily);
        if (!family.isEmpty() && family.compare(styleFam, Qt::CaseInsensitive) != 0) base.fontFamily = family.toStdString();

        Vec2 p = t.hasP ? t.p : (t.hasBB ? Vec2{t.bb.minX, t.bb.maxY} : Vec2{0.0f, 0.0f});
        const QString just = t.justification;
        const bool centered = (just == QLatin1String("Center"));
        const bool rightJ = (just == QLatin1String("Right"));
        const QString measureFam = family.isEmpty() ? styleFam : family;
        if ((!centered && !rightJ) || base.wrapWidthPt > 1.0f) {
            DeferredCaption dc;
            dc.cap = base;
            dc.xmlId = t.xmlId;
            dc.cap.pos = p;
            if (base.wrapWidthPt > 1.0f && (centered || rightJ)) {
                dc.cap.pos.x = t.hasBB
                    ? (t.bb.minX + 2.0f)
                    : (centered ? (p.x - base.wrapWidthPt * 0.5f) : (p.x - base.wrapWidthPt));
            }
            dc.cap.text = markup.toStdString();
            deferredCaptions.push_back(std::move(dc));
            if (!groupStack.empty()) groupStack.back().directCaptionIndices.push_back(deferredCaptions.size() - 1);
            return;
        }
        // Centered / right-justified text: JChemDraft lines are left-aligned, so emit one caption per line
        const QStringList lines = markup.split('\n');
        float y = p.y;
        bool assignedId = false;
        for (const QString& ln : lines) {
            QString plainLn = QString::fromStdString(stripChemMarkup(ln.toStdString()));
            if (!plainLn.trimmed().isEmpty()) {
                float w = cdxMeasureLineWidthPt(plainLn, measureFam, sizePt, allBold, allItalic);
                DeferredCaption dc;
                dc.cap = base;
                if (!assignedId) { dc.xmlId = t.xmlId; assignedId = true; }
                dc.cap.pos = {centered ? (p.x - w * 0.5f) : (p.x - w), y};
                dc.cap.text = ln.toStdString();
                deferredCaptions.push_back(std::move(dc));
                if (!groupStack.empty()) groupStack.back().directCaptionIndices.push_back(deferredCaptions.size() - 1);
            }
            y += sizePt * 1.32f;
        }
    };

    bool inEmbeddedObject = false;
    uint32_t activeEmbeddedXmlId = 0;
    CanvasImageAnnotation activeEmbeddedAnn{};
    std::shared_ptr<CanvasImageBlob> activeEmbeddedBlob;
    int embeddedChildTagDepth = 0;
    QByteArray embeddedTagBuf;
    std::unique_ptr<QXmlStreamWriter> embeddedTagWriter;

    auto decodeCdxmlHex = [](QStringView hex, QByteArray& out) -> bool {
        out.clear();
        constexpr size_t kMaxDecodedBytes = 32u * 1024u * 1024u;
        out.reserve(qsizetype(std::min<size_t>(size_t(hex.size() / 2), kMaxDecodedBytes)));
        int hi = -1;
        for (QChar ch : hex) {
            const ushort u = ch.unicode();
            if (u == ' ' || u == '\t' || u == '\r' || u == '\n') continue;
            int nib = -1;
            if (u >= '0' && u <= '9') nib = int(u - '0');
            else if (u >= 'a' && u <= 'f') nib = 10 + int(u - 'a');
            else if (u >= 'A' && u <= 'F') nib = 10 + int(u - 'A');
            else return false;
            if (hi < 0) {
                hi = nib;
            } else {
                if (size_t(out.size()) >= kMaxDecodedBytes) return false;
                out.append(char((hi << 4) | nib));
                hi = -1;
            }
        }
        return hi < 0 && !out.isEmpty();
    };

    std::vector<std::vector<std::pair<QString, QString>>> nsStack;

    while (!xml.atEnd()) {
        xml.readNext();
        if (xml.isStartElement()) {
            std::vector<std::pair<QString, QString>> frame;
            for (const auto& ns : xml.namespaceDeclarations()) {
                frame.emplace_back(ns.prefix().toString(), ns.namespaceUri().toString());
            }
            nsStack.push_back(std::move(frame));
        }
        struct NsPopGuard {
            QXmlStreamReader& reader;
            std::vector<std::vector<std::pair<QString, QString>>>& stack;
            ~NsPopGuard() {
                if (reader.isEndElement() && !stack.empty()) stack.pop_back();
            }
        } nsPopGuard{xml, nsStack};

        if (inEmbeddedObject) {
            if (embeddedChildTagDepth > 0) {
                if (xml.isStartElement()) {
                    embeddedTagWriter->writeStartElement(xml.qualifiedName().toString());
                    for (const auto& ns : xml.namespaceDeclarations()) {
                        if (ns.prefix().isEmpty()) {
                            embeddedTagWriter->writeDefaultNamespace(ns.namespaceUri().toString());
                        } else {
                            embeddedTagWriter->writeNamespace(ns.namespaceUri().toString(), ns.prefix().toString());
                        }
                    }
                    for (const QXmlStreamAttribute& a : xml.attributes()) {
                        embeddedTagWriter->writeAttribute(a.qualifiedName().toString(), a.value().toString());
                    }
                    ++embeddedChildTagDepth;
                } else if (xml.isCDATA()) {
                    embeddedTagWriter->writeCDATA(xml.text().toString());
                } else if (xml.isCharacters()) {
                    const QString txt = xml.text().toString();
                    if (!txt.isEmpty()) embeddedTagWriter->writeCharacters(txt);
                } else if (xml.isEndElement()) {
                    embeddedTagWriter->writeEndElement();
                    --embeddedChildTagDepth;
                    if (embeddedChildTagDepth == 0) {
                        embeddedTagWriter.reset();
                        if (activeEmbeddedBlob && !embeddedTagBuf.isEmpty()) {
                            activeEmbeddedBlob->preservedObjectTagsXml.push_back(embeddedTagBuf.toStdString());
                        }
                        embeddedTagBuf.clear();
                    }
                }
                continue;
            }
            if (xml.isStartElement() && xml.name() == QLatin1String("objecttag")) {
                embeddedTagBuf.clear();
                embeddedTagWriter = std::make_unique<QXmlStreamWriter>(&embeddedTagBuf);
                embeddedTagWriter->writeStartElement(xml.qualifiedName().toString());
                // Carry all in-scope inherited and local namespace bindings onto the standalone <objecttag> root.
                std::vector<std::pair<QString, QString>> effectiveNs;
                for (const auto& frame : nsStack) {
                    for (const auto& [pref, uri] : frame) {
                        bool updated = false;
                        for (auto& existing : effectiveNs) {
                            if (existing.first == pref) {
                                existing.second = uri;
                                updated = true;
                                break;
                            }
                        }
                        if (!updated) effectiveNs.emplace_back(pref, uri);
                    }
                }
                for (const auto& [pref, uri] : effectiveNs) {
                    if (uri.isEmpty()) continue;
                    if (pref.isEmpty()) {
                        embeddedTagWriter->writeDefaultNamespace(uri);
                    } else {
                        embeddedTagWriter->writeNamespace(uri, pref);
                    }
                }
                for (const QXmlStreamAttribute& a : xml.attributes()) {
                    embeddedTagWriter->writeAttribute(a.qualifiedName().toString(), a.value().toString());
                }
                embeddedChildTagDepth = 1;
                continue;
            }
            if (xml.isEndElement() && xml.name() == QLatin1String("embeddedobject")) {
                if (activeEmbeddedBlob &&
                    (!activeEmbeddedBlob->encodedBytes.empty() ||
                     !activeEmbeddedBlob->preservedCdxmlRawAttrs.empty() ||
                     !activeEmbeddedBlob->preservedObjectTagsXml.empty())) {
                    if (activeEmbeddedBlob->sha256Hex.empty()) {
                        QByteArray digestInput;
                        for (const auto& [k, v] : activeEmbeddedBlob->preservedCdxmlRawAttrs) {
                            digestInput.append(k.data(), qsizetype(k.size()));
                            digestInput.append('=');
                            digestInput.append(v.data(), qsizetype(v.size()));
                            digestInput.append('\n');
                        }
                        for (const auto& t : activeEmbeddedBlob->preservedObjectTagsXml) {
                            digestInput.append(t.data(), qsizetype(t.size()));
                            digestInput.append('\n');
                        }
                        activeEmbeddedBlob->contentHash = ClipboardCodec::fnv1a64(
                            reinterpret_cast<const uint8_t*>(digestInput.constData()), size_t(digestInput.size()));
                        activeEmbeddedBlob->sha256Hex = ClipboardCodec::sha256Hex(
                            reinterpret_cast<const uint8_t*>(digestInput.constData()), size_t(digestInput.size()));
                    }
                    activeEmbeddedBlob->metadataDigestHex = ClipboardCodec::computeBlobMetadataDigest(*activeEmbeddedBlob);
                    activeEmbeddedAnn.blob = activeEmbeddedBlob;
                    const uint32_t iid = tmpGraph.addImage(activeEmbeddedAnn);
                    if (activeEmbeddedXmlId != 0) idMaps.imageToImage[activeEmbeddedXmlId] = iid;
                }
                inEmbeddedObject = false;
                activeEmbeddedXmlId = 0;
                activeEmbeddedAnn = CanvasImageAnnotation{};
                activeEmbeddedBlob.reset();
                continue;
            }
            // Ignore any unknown nested elements inside <embeddedobject> without corrupting parent state
            continue;
        }
        if (xml.isEndElement()) {
            QString endTag = xml.name().toString();
            if (endTag == "n") {
                activeNodeAtomId = 0;
                activeNodeRecord = -1;
            } else if (endTag == "fragment") {
                if (!fragmentStack.empty()) fragmentStack.pop_back();
            } else if (endTag == "xdc_tlc") {
                activeTlc = nullptr;
            } else if (endTag == "tlcplate") {
                activeForeignTlc = nullptr;
                activeForeignTlcLane = -1;
            } else if (endTag == "group") {
                if (!groupStack.empty()) {
                    GroupFrame gf = std::move(groupStack.back());
                    groupStack.pop_back();
                    if (gf.hasStoichTable) {
                        // Respect external translation of the table <group> when its dimensions match the exported table group
                        if (gf.hasGroupBox && gf.stoichEntry.hasEncodedGroupBox &&
                            std::abs(gf.groupBox.width() - gf.stoichEntry.encodedGroupBox.width()) <= 4.0f &&
                            std::abs(gf.groupBox.height() - gf.stoichEntry.encodedGroupBox.height()) <= 4.0f) {
                            float dx = gf.groupBox.minX - gf.stoichEntry.encodedGroupBox.minX;
                            float dy = gf.groupBox.minY - gf.stoichEntry.encodedGroupBox.minY;
                            if (std::abs(dx) > 0.5f || std::abs(dy) > 0.5f) {
                                gf.stoichEntry.table.rect.minX += dx;
                                gf.stoichEntry.table.rect.maxX += dx;
                                gf.stoichEntry.table.rect.minY += dy;
                                gf.stoichEntry.table.rect.maxY += dy;
                            }
                        }
                        const bool hasExactFallbackIds =
                            !gf.stoichEntry.fallbackLineXmlIds.empty() || !gf.stoichEntry.fallbackTextXmlIds.empty();
                        if (hasExactFallbackIds) {
                            // Consume ONLY the exact fallback captions & lines generated by the exporter (immune to moves & preserves user artwork!)
                            for (size_t capIdx : gf.directCaptionIndices) {
                                if (capIdx < deferredCaptions.size() &&
                                    gf.stoichEntry.fallbackTextXmlIds.count(deferredCaptions[capIdx].xmlId)) {
                                    deferredCaptions[capIdx].removed = true;
                                }
                            }
                            for (const auto& [xmlCid, cid] : gf.directCurves) {
                                if (gf.stoichEntry.fallbackLineXmlIds.count(xmlCid)) {
                                    tmpGraph.removeCurve(cid);
                                }
                            }
                        } else {
                            const std::string tFam = gf.stoichEntry.table.fontFamily.empty()
                                ? tmpStyle.fontFamily : gf.stoichEntry.table.fontFamily;
                            StoichiometryTableLayout tLay = computeStoichiometryTableLayout(gf.stoichEntry.table, tFam);
                            Rect2D matchBox = tLay.totalBoundsWithHeaders;
                            matchBox.minX -= 10.0f;
                            matchBox.minY -= 14.0f;
                            matchBox.maxX += 10.0f;
                            matchBox.maxY += 10.0f;
                            for (size_t capIdx : gf.directCaptionIndices) {
                                if (capIdx < deferredCaptions.size() && matchBox.contains(deferredCaptions[capIdx].cap.pos)) {
                                    deferredCaptions[capIdx].removed = true;
                                }
                            }
                            for (const auto& [xmlCid, cid] : gf.directCurves) {
                                (void)xmlCid;
                                if (const PenCurve* cv = tmpGraph.findCurve(cid)) {
                                    if (cv->anchors.size() == 2) {
                                        const Vec2& p0 = cv->anchors[0];
                                        const Vec2& p1 = cv->anchors[1];
                                        const bool axisAligned = (std::abs(p0.x - p1.x) <= 1.0f || std::abs(p0.y - p1.y) <= 1.0f);
                                        if (axisAligned && matchBox.contains(p0) && matchBox.contains(p1)) {
                                            tmpGraph.removeCurve(cid);
                                        }
                                    }
                                }
                            }
                        }
                        decodedStoichTables.push_back(std::move(gf.stoichEntry));
                    }
                }
            } else if (endTag == "stoichiometrygrid") {
                if (inForeignStoichGrid) {
                    if (!foreignStoich.reactants.empty() || !foreignStoich.products.empty()) {
                        // Derive limitingBasisMoles from whichever anchor quantity the external grid supplied
                        // Prefer exact active reactantMoles first over gross sampleMassG!
                        int limIdx = -1;
                        for (size_t ri = 0; ri < foreignStoich.reactants.size(); ++ri) {
                            if (foreignStoich.reactants[ri].isLimiting) { limIdx = int(ri); break; }
                        }
                        if (limIdx < 0 && !foreignStoich.reactants.empty()) {
                            foreignStoich.reactants[0].isLimiting = true;
                            limIdx = 0;
                        }
                        // Snapshot imported non-limiting reactant moles and product theoretical quantities BEFORE recalculation!
                        std::vector<std::optional<double>> origReactMoles(foreignStoich.reactants.size());
                        for (size_t ri = 0; ri < foreignStoich.reactants.size(); ++ri) {
                            origReactMoles[ri] = foreignStoich.reactants[ri].reactantMoles;
                        }
                        std::vector<std::optional<double>> origProdExpMoles(foreignStoich.products.size());
                        std::vector<std::optional<double>> origProdExpMass(foreignStoich.products.size());
                        for (size_t pi = 0; pi < foreignStoich.products.size(); ++pi) {
                            origProdExpMoles[pi] = foreignStoich.products[pi].expectedMoles;
                            origProdExpMass[pi] = foreignStoich.products[pi].expectedMassG;
                        }
                        // Normalize imported product measurements before recalculation
                        for (auto& p : foreignStoich.products) {
                            if (p.measuredMassG && *p.measuredMassG >= 0.0) {
                                p.yieldSource = ProductYieldSource::MeasuredMass;
                            } else if (p.productMassG && *p.productMassG > 0.0) {
                                double purFrac = p.purityPercent.value_or(100.0) / 100.0;
                                if (purFrac > 1e-6) {
                                    p.measuredMassG = *p.productMassG / purFrac;
                                    p.yieldSource = ProductYieldSource::MeasuredMass;
                                }
                            } else if (p.productMoles && *p.productMoles > 0.0 && p.mw > 0.0) {
                                double purFrac = p.purityPercent.value_or(100.0) / 100.0;
                                if (purFrac > 1e-6) {
                                    p.measuredMassG = (*p.productMoles * p.mw) / purFrac;
                                    p.yieldSource = ProductYieldSource::MeasuredMass;
                                }
                            } else if (p.yieldPercent && *p.yieldPercent >= 0.0) {
                                p.yieldSource = ProductYieldSource::TargetYield;
                            }
                        }
                        if (limIdx >= 0) {
                            const auto limCopy = foreignStoich.reactants[size_t(limIdx)];
                            if (limCopy.reactantMoles && *limCopy.reactantMoles > 0.0) {
                                editReactantMoles(foreignStoich, size_t(limIdx), limCopy.reactantMoles);
                            } else if (limCopy.sampleMassG && *limCopy.sampleMassG > 0.0) {
                                editReactantSampleMass(foreignStoich, size_t(limIdx), limCopy.sampleMassG);
                            } else if (limCopy.reactantMassG && *limCopy.reactantMassG > 0.0) {
                                editReactantMass(foreignStoich, size_t(limIdx), limCopy.reactantMassG);
                            } else if (limCopy.volumeMl && *limCopy.volumeMl > 0.0) {
                                editReactantVolume(foreignStoich, size_t(limIdx), limCopy.volumeMl);
                            }
                            if (foreignStoich.limitingBasisMoles > 0.0) {
                                // Derive missing Equivalents for non-limiting reactants using explicit presence flags!
                                for (size_t ri = 0; ri < foreignStoich.reactants.size(); ++ri) {
                                    auto& rr = foreignStoich.reactants[ri];
                                    const bool hasEq = (ri < foreignReactHasEq.size()) && foreignReactHasEq[ri];
                                    if (!rr.isLimiting && !hasEq && origReactMoles[ri] && *origReactMoles[ri] > 0.0) {
                                        rr.equivalents = *origReactMoles[ri] / foreignStoich.limitingBasisMoles;
                                        rr.showEquivalents = true;
                                    }
                                }
                                // Derive missing Equivalents for products from explicit theoretical moles/mass!
                                for (size_t pi = 0; pi < foreignStoich.products.size(); ++pi) {
                                    auto& pp = foreignStoich.products[pi];
                                    const bool hasEq = (pi < foreignProdHasEq.size()) && foreignProdHasEq[pi];
                                    if (!hasEq) {
                                        double compFrac = pp.completionPercent.value_or(100.0) / 100.0;
                                        double denom = foreignStoich.limitingBasisMoles * std::max(1e-6, compFrac);
                                        if (origProdExpMoles[pi] && *origProdExpMoles[pi] > 0.0) {
                                            pp.equivalents = *origProdExpMoles[pi] / denom;
                                            pp.showEquivalents = (std::abs(pp.equivalents - 1.0) > 1e-4);
                                        } else if (origProdExpMass[pi] && *origProdExpMass[pi] > 0.0 && pp.mw > 0.0) {
                                            pp.equivalents = (*origProdExpMass[pi] / pp.mw) / denom;
                                            pp.showEquivalents = (std::abs(pp.equivalents - 1.0) > 1e-4);
                                        }
                                    }
                                }
                            }
                        }
                        recalculateStoichiometryTable(foreignStoich);
                        autoSizeStoichiometryTableRect(foreignStoich, {foreignStoich.rect.minX, foreignStoich.rect.minY}, "Arial");
                        tmpGraph.addStoichiometryTable(foreignStoich);
                    }
                    inForeignStoichGrid = false;
                    foreignStoich = StoichiometryTableAnnotation{};
                    foreignReactHasEq.clear();
                    foreignProdHasEq.clear();
                    foreignStoichCompIdx = -1;
                }
            } else if (endTag == "sgcomponent") {
                foreignStoichCompIdx = -1;
                foreignStoichCompIsHeader = false;
            }
            continue;
        }
        if (!xml.isStartElement()) continue;
        QString tag = xml.name().toString();
        auto attrs = xml.attributes();

        if (tag == "CDXML") {
            sawCdxmlRoot = true;
            // `ownFile` is true ONLY for legacy pre-0.9 files using Creator="JChemDraft" + <xdc_*>.
            // Strict DTD files (CreationProgram="JChemDraft") use the unified standard CDXML reader + per-ID <objecttag> reconciliation!
            ownFile = (attrs.value("Creator") == QLatin1String("JChemDraft"));
            createdByJChemDraft = ownFile ||
                attrs.value("CreationProgram").startsWith(QLatin1String("JChemDraft"), Qt::CaseInsensitive);
            rootShow = readShowFlags(attrs);
            if (attrs.hasAttribute("BondLength")) tmpStyle.fixedBondLengthPt = attrs.value("BondLength").toFloat();
            if (attrs.hasAttribute("LineWidth")) tmpStyle.lineWidthPt = attrs.value("LineWidth").toFloat();
            if (attrs.hasAttribute("BoldWidth")) tmpStyle.boldWidthPt = attrs.value("BoldWidth").toFloat();
            if (attrs.hasAttribute("BondSpacing")) tmpStyle.bondSpacingRatio = attrs.value("BondSpacing").toFloat() / 100.0f;
            if (attrs.hasAttribute("HashSpacing")) tmpStyle.hashSpacingPt = attrs.value("HashSpacing").toFloat();
            if (attrs.hasAttribute("MarginWidth")) tmpStyle.atomMarginPt = attrs.value("MarginWidth").toFloat();
            if (attrs.hasAttribute("LabelSize")) tmpStyle.fontSizePt = attrs.value("LabelSize").toFloat();
            if (attrs.hasAttribute("LabelFont")) labelFontId = attrs.value("LabelFont").toInt();
            if (attrs.hasAttribute("CaptionFont")) captionFontId = attrs.value("CaptionFont").toInt();
        } else if (tag == "font" && attrs.hasAttribute("id") && attrs.hasAttribute("name")) {
            int fid = attrs.value("id").toInt();
            fontTable[fid] = attrs.value("name").toString();
            if (fid == labelFontId || (labelFontId < 0 && fid == 3)) {
                tmpStyle.fontFamily = cdxNormalizeFontFamily(fontTable[fid], nullptr, nullptr).toStdString();
            }
        } else if (tag == "color") {
            colorTable.push_back({
                attrs.value("r").toFloat(),
                attrs.value("g").toFloat(),
                attrs.value("b").toFloat(),
                1.0f
            });
        } else if (tag == "page") {
            uint32_t hp = std::max(1u, attrs.value("HeightPages").toUInt());
            uint32_t wp = std::max(1u, attrs.value("WidthPages").toUInt());
            tmpPages.setGrid(hp, wp);
        } else if (tag == "fragment") {
            if (activeNodeAtomId != 0) {
                // A nickname node may carry an expanded fragment behind its label (Boc, OTs, CF3, etc.).
                // Mark that this node is chemically defined by a nested fragment so it stays an Atom!
                if (activeNodeRecord >= 0 && activeNodeRecord < int(nodeRecords.size())) {
                    nodeRecords[size_t(activeNodeRecord)].hasChildFragment = true;
                }
                xml.skipCurrentElement();
                continue;
            }
            {
                const int serial = nextFragSerial++;
                const ShowFlags outer = fragmentStack.empty() ? rootShow : fragShow[fragmentStack.back()];
                fragShow[serial] = mergeShow(readShowFlags(attrs), outer);
                fragmentStack.push_back(serial);
            }
        } else if (tag == "group") {
            GroupFrame gf;
            gf.hasGroupBox = cdxRect(attrs, "BoundingBox", gf.groupBox);
            groupStack.push_back(std::move(gf));
        } else if (tag == "stoichiometrygrid") {
            inForeignStoichGrid = true;
            foreignStoich = StoichiometryTableAnnotation{};
            foreignReactHasEq.clear();
            foreignProdHasEq.clear();
            foreignStoich.fontFamily = tmpStyle.fontFamily;
            foreignStoich.fontSizePt = std::clamp(tmpStyle.fontSizePt * 0.85f, 7.5f, 11.0f);
            Vec2 pt{40.0f, 180.0f};
            cdxPoint(attrs, "p", pt);
            foreignStoich.rect = {pt.x, pt.y, pt.x + 260.0f, pt.y + 150.0f};
            foreignStoichCompIdx = -1;
            foreignStoichCompIsHeader = false;
        } else if (tag == "sgcomponent" && inForeignStoichGrid) {
            foreignStoichCompIsHeader = (attrs.value("ComponentIsHeader") == QLatin1String("yes"));
            foreignStoichCompIsReactant = (attrs.value("ComponentIsReactant") != QLatin1String("no"));
            if (!foreignStoichCompIsHeader) {
                if (foreignStoichCompIsReactant) {
                    foreignStoich.reactants.emplace_back();
                    foreignReactHasEq.push_back(false);
                    foreignStoichCompIdx = int(foreignStoich.reactants.size()) - 1;
                } else {
                    foreignStoich.products.emplace_back();
                    foreignProdHasEq.push_back(false);
                    foreignStoichCompIdx = int(foreignStoich.products.size()) - 1;
                }
            } else {
                foreignStoichCompIdx = -1;
            }
        } else if (tag == "sgdatum" && inForeignStoichGrid) {
            const QString propType = attrs.value("SGPropertyType").toString();
            const QString dataValText = attrs.value("SGDataValue").toString().trimmed();
            QString textFallback;
            // Read inner <t> as display fallback only (preserve machine-precision SGDataValue first!)
            while (!xml.atEnd()) {
                xml.readNext();
                if (xml.isEndElement() && xml.name() == QLatin1String("sgdatum")) break;
                if (xml.isStartElement() && xml.name() == QLatin1String("t")) {
                    CdxText ct = cdxReadTextElement(xml);
                    QString pl = cdxPlainText(ct.runs).trimmed();
                    if (!pl.isEmpty()) textFallback = pl;
                } else if (xml.isStartElement()) {
                    xml.skipCurrentElement();
                }
            }
            const QString primaryText = !dataValText.isEmpty() ? dataValText : textFallback;
            auto parseWithFallback = [&](auto parserFn) -> std::optional<double> {
                if (!dataValText.isEmpty()) {
                    if (auto v = parserFn(dataValText.toStdString())) return v;
                }
                if (!textFallback.isEmpty()) {
                    if (auto v = parserFn(textFallback.toStdString())) return v;
                }
                return std::nullopt;
            };
            if (!foreignStoichCompIsHeader && foreignStoichCompIdx >= 0 && !primaryText.isEmpty()) {
                std::string sv = primaryText.toStdString();
                if (foreignStoichCompIsReactant && foreignStoichCompIdx < int(foreignStoich.reactants.size())) {
                    auto& r = foreignStoich.reactants[size_t(foreignStoichCompIdx)];
                    if (propType.compare("Formula", Qt::CaseInsensitive) == 0) {
                        // Prefer machine SGDataValue first; fall back to display <t> only when SGDataValue is absent!
                        std::string fsrc = !dataValText.isEmpty() ? dataValText.toStdString() : textFallback.toStdString();
                        auto fp = parseChemicalFormula(fsrc);
                        r.formula = fp.valid ? fp.hillFormula : fsrc;
                        if (fp.valid && r.mw <= 0.0) r.mw = fp.mw;
                    } else if (propType.compare("MolecularWeight", Qt::CaseInsensitive) == 0) {
                        if (auto v = parseWithFallback([](const std::string& s) { return parsePositiveDouble(s); })) r.mw = *v;
                    } else if (propType.compare("Limiting", Qt::CaseInsensitive) == 0) {
                        QString limStr = primaryText;
                        r.isLimiting = (limStr.compare("Yes", Qt::CaseInsensitive) == 0 || limStr == "1" || limStr.compare("true", Qt::CaseInsensitive) == 0);
                    } else if (propType.compare("Equivalents", Qt::CaseInsensitive) == 0) {
                        if (auto v = parseWithFallback([](const std::string& s) { return parsePositiveDouble(s); })) {
                            r.equivalents = *v;
                            r.showEquivalents = true;
                            if (size_t(foreignStoichCompIdx) < foreignReactHasEq.size()) foreignReactHasEq[size_t(foreignStoichCompIdx)] = true;
                        }
                    } else if (propType.compare("SampleMass", Qt::CaseInsensitive) == 0) {
                        if (auto v = parseWithFallback([](const std::string& s) { return parseMassToGrams(s); })) r.sampleMassG = *v;
                    } else if (propType.compare("PercentWeight", Qt::CaseInsensitive) == 0) {
                        if (auto v = parseWithFallback([](const std::string& s) { return parsePercentValue(s, false, false); })) r.weightPercent = *v;
                    } else if (propType.compare("Molarity", Qt::CaseInsensitive) == 0) {
                        if (auto v = parseWithFallback([](const std::string& s) { return parseMolarityToM(s); })) r.molarityM = *v;
                    } else if (propType.compare("Density", Qt::CaseInsensitive) == 0) {
                        if (auto v = parseWithFallback([](const std::string& s) { return parseDensityToGPerMl(s); })) r.densityGPerMl = *v;
                    } else if (propType.compare("Volume", Qt::CaseInsensitive) == 0) {
                        if (auto v = parseWithFallback([](const std::string& s) { return parseVolumeToMl(s); })) r.volumeMl = *v;
                    } else if (propType.compare("ReactantMoles", Qt::CaseInsensitive) == 0) {
                        if (auto v = parseWithFallback([](const std::string& s) { return parseMolesToMol(s); })) r.reactantMoles = *v;
                    } else if (propType.compare("ReactantMass", Qt::CaseInsensitive) == 0) {
                        if (auto v = parseWithFallback([](const std::string& s) { return parseMassToGrams(s); })) r.reactantMassG = *v;
                    }
                } else if (!foreignStoichCompIsReactant && foreignStoichCompIdx < int(foreignStoich.products.size())) {
                    auto& p = foreignStoich.products[size_t(foreignStoichCompIdx)];
                    if (propType.compare("Formula", Qt::CaseInsensitive) == 0) {
                        std::string fsrc = !dataValText.isEmpty() ? dataValText.toStdString() : textFallback.toStdString();
                        auto fp = parseChemicalFormula(fsrc);
                        p.formula = fp.valid ? fp.hillFormula : fsrc;
                        if (fp.valid && p.mw <= 0.0) p.mw = fp.mw;
                    } else if (propType.compare("MolecularWeight", Qt::CaseInsensitive) == 0) {
                        if (auto v = parseWithFallback([](const std::string& s) { return parsePositiveDouble(s); })) p.mw = *v;
                    } else if (propType.compare("Equivalents", Qt::CaseInsensitive) == 0) {
                        if (auto v = parseWithFallback([](const std::string& s) { return parsePositiveDouble(s); })) {
                            p.equivalents = *v;
                            p.showEquivalents = true;
                            if (size_t(foreignStoichCompIdx) < foreignProdHasEq.size()) foreignProdHasEq[size_t(foreignStoichCompIdx)] = true;
                        }
                    } else if (propType.compare("PercentCompletion", Qt::CaseInsensitive) == 0 ||
                               propType.compare("Completion", Qt::CaseInsensitive) == 0) {
                        if (auto v = parseWithFallback([](const std::string& s) { return parsePercentValue(s, false, false); })) p.completionPercent = *v;
                    } else if (propType.compare("ExpectedMass", Qt::CaseInsensitive) == 0 ||
                               propType.compare("TheoreticalMass", Qt::CaseInsensitive) == 0) {
                        if (auto v = parseWithFallback([](const std::string& s) { return parseMassToGrams(s); })) p.expectedMassG = *v;
                    } else if (propType.compare("ExpectedMoles", Qt::CaseInsensitive) == 0 ||
                               propType.compare("TheoreticalMoles", Qt::CaseInsensitive) == 0) {
                        if (auto v = parseWithFallback([](const std::string& s) { return parseMolesToMol(s); })) p.expectedMoles = *v;
                    } else if (propType.compare("MeasuredMass", Qt::CaseInsensitive) == 0 ||
                               propType.compare("ActualMass", Qt::CaseInsensitive) == 0) {
                        if (auto v = parseWithFallback([](const std::string& s) { return parseMassToGrams(s); })) p.measuredMassG = *v;
                    } else if (propType.compare("Purity", Qt::CaseInsensitive) == 0 ||
                               propType.compare("PercentPurity", Qt::CaseInsensitive) == 0) {
                        if (auto v = parseWithFallback([](const std::string& s) { return parsePercentValue(s, false, false); })) p.purityPercent = *v;
                    } else if (propType.compare("ProductMass", Qt::CaseInsensitive) == 0) {
                        if (auto v = parseWithFallback([](const std::string& s) { return parseMassToGrams(s); })) p.productMassG = *v;
                    } else if (propType.compare("ProductMoles", Qt::CaseInsensitive) == 0) {
                        if (auto v = parseWithFallback([](const std::string& s) { return parseMolesToMol(s); })) p.productMoles = *v;
                    } else if (propType.compare("Yield", Qt::CaseInsensitive) == 0 ||
                               propType.compare("PercentYield", Qt::CaseInsensitive) == 0) {
                        if (auto v = parseWithFallback([](const std::string& s) { return parsePercentValue(s, true, true); })) p.yieldPercent = *v;
                    }
                }
            }
            continue;
        } else if (tag == "objecttag") {
            const QString tagName = attrs.value("Name").toString();
            if (activeNodeRecord >= 0) {
                // Import visible per-atom descriptors such as (R), (S) and atom numbers.
                // Hidden object tags can still be present in the file. Apply the effective visibility flags
                // before generating a caption to avoid duplicating user-placed labels.
                const ShowFlags& sf = nodeRecords[size_t(activeNodeRecord)].show;
                bool tagVisible = (attrs.value("Visible") != QLatin1String("no"));
                if (tagName == QLatin1String("number")) tagVisible = tagVisible && sf.number.value_or(true);
                else if (tagName == QLatin1String("stereo")) tagVisible = tagVisible && sf.stereo.value_or(true);
                else if (tagName == QLatin1String("enhancedstereo")) tagVisible = tagVisible && sf.enhanced.value_or(true);
                if (!tagVisible) {
                    xml.skipCurrentElement();
                    continue;
                }
                while (!xml.atEnd()) {
                    xml.readNext();
                    if (xml.isEndElement() && xml.name() == QLatin1String("objecttag")) break;
                    if (xml.isStartElement()) {
                        if (xml.name() == QLatin1String("t")) {
                            nodeRecords[size_t(activeNodeRecord)].objectTags.push_back(cdxReadTextElement(xml));
                        } else {
                            xml.skipCurrentElement();
                        }
                    }
                }
            } else {
                if (!groupStack.empty() && tagName == QLatin1String("JChemDraftStoichiometryTableV1") && attrs.hasAttribute("Value")) {
                    DecodedStoichTableEntry entry;
                    if (decodeStoichiometryTablePayloadV1(attrs.value("Value").toString(), entry)) {
                        groupStack.back().hasStoichTable = true;
                        groupStack.back().stoichEntry = std::move(entry);
                    }
                } else if (tagName == QLatin1String("JChemDraftExtensionV1") && attrs.hasAttribute("Value")) {
                    extensionPayloadsV1.push_back(attrs.value("Value").toString());
                }
                xml.skipCurrentElement();
            }
            continue;
        } else if (tag == "n") {
            uint32_t cid = attrs.value("id").toUInt();
            QStringList xy = attrs.value("p").toString().split(' ', Qt::SkipEmptyParts);
            QStringList xyz = attrs.value("xyz").toString().split(' ', Qt::SkipEmptyParts);
            Vec2 pos{0.0f, 0.0f};
            float posZ = 0.0f;
            if (xy.size() >= 2) {
                pos.x = xy[0].toFloat();
                pos.y = xy[1].toFloat();
            } else if (xyz.size() >= 2) {
                pos.x = xyz[0].toFloat();
                pos.y = xyz[1].toFloat();
            }
            if (xyz.size() >= 3) {
                posZ = xyz[2].toFloat();
            }
            QString nodeType = attrs.value("NodeType").toString();
            SpecialNodeKind spKind = SpecialNodeKind::StandardAtom;
            if (nodeType == "MultiAttachment") spKind = SpecialNodeKind::MultiAttachment;
            else if (nodeType == "VariableAttachment" || nodeType == "ExternalConnectionPoint") spKind = SpecialNodeKind::VariableAttachment;

            uint8_t elem = (spKind != SpecialNodeKind::StandardAtom)
                ? uint8_t(0)
                : (attrs.hasAttribute("Element")
                    ? static_cast<uint8_t>(attrs.value("Element").toInt())
                    : uint8_t(6));
            uint8_t iso = attrs.hasAttribute("Isotope")
                ? static_cast<uint8_t>(attrs.value("Isotope").toInt())
                : uint8_t(0);
            uint32_t aid = tmpGraph.addAtom(pos, elem);
            activeNodeAtomId = aid;
            cdxmlNodeToAtom[cid] = aid;
            NodeRecord rec;
            rec.atomId = aid;
            rec.xmlId = cid;
            rec.nodeType = nodeType;
            rec.fragSerial = fragmentStack.empty() ? 0 : fragmentStack.back();
            rec.charge = attrs.value("Charge").toInt();
            if (attrs.hasAttribute("NumHydrogens")) {
                bool okNumH = false;
                const int nh = attrs.value("NumHydrogens").toInt(&okNumH);
                if (okNumH && nh >= 0 && nh <= 8) {
                    rec.explicitHydrogens = static_cast<int8_t>(nh);
                }
            }
            rec.show = mergeShow(readShowFlags(attrs), rec.fragSerial != 0 ? fragShow[rec.fragSerial] : rootShow);
            if (rec.fragSerial != 0) fragNodeCount[rec.fragSerial]++;
            nodeRecords.push_back(std::move(rec));
            activeNodeRecord = int(nodeRecords.size()) - 1;
            if (Atom* ma = tmpGraph.findAtomMutable(aid)) {
                ma->posZ = posZ;
                ma->nodeKind = spKind;
                ma->isotope = iso;
                if (spKind != SpecialNodeKind::StandardAtom) ma->ignoreValenceWarning = true;
                if (!ownFile && cdxIsLabelOnlyNodeType(nodeType)) ma->ignoreValenceWarning = true;
                if (attrs.hasAttribute("XdcDepthShade")) ma->depthShade3D = (attrs.value("XdcDepthShade").toInt() != 0);
                if (attrs.hasAttribute("Attachments")) {
                    QStringList attIds = attrs.value("Attachments").toString().split(' ', Qt::SkipEmptyParts);
                    DeferredNodeAttachments dna{aid, {}};
                    for (const QString& s : attIds) dna.rawHostXmlIds.push_back(s.toUInt());
                    if (!dna.rawHostXmlIds.empty()) deferredAttachments.push_back(std::move(dna));
                }
                if (attrs.hasAttribute("Charge")) ma->charge = static_cast<int8_t>(attrs.value("Charge").toInt());
                if (attrs.hasAttribute("Radical")) {
                    const auto radAttr = attrs.value("Radical");
                    if (radAttr == QLatin1String("Singlet") || radAttr == QLatin1String("1")) {
                        ma->radicalSpinCode = 1;
                    } else if (radAttr == QLatin1String("Triplet") || radAttr == QLatin1String("3")) {
                        ma->radicalSpinCode = 3;
                    }
                }
                if (attrs.hasAttribute("color")) {
                    if (auto col = lookupInkColor(attrs.value("color").toInt())) ma->customColor = *col;
                }
                if (attrs.hasAttribute("highlightColor")) {
                    // Read the highlight color drawn behind the atom.
                    if (auto hc = lookupColor(attrs.value("highlightColor").toInt())) ma->highlightColor = ColorRGBA{hc->r, hc->g, hc->b, 1.0f};
                }
                if (attrs.hasAttribute("XdcHighlight")) {
                    QStringList rgba = attrs.value("XdcHighlight").toString().split(' ', Qt::SkipEmptyParts);
                    if (rgba.size() >= 4) ma->highlightColor = ColorRGBA{rgba[0].toFloat(), rgba[1].toFloat(), rgba[2].toFloat(), rgba[3].toFloat()};
                }
                if (attrs.hasAttribute("XdcCIP")) ma->stereoLabel = attrs.value("XdcCIP").toString().toStdString();
                if (attrs.hasAttribute("XdcHideStereo")) ma->hideAutoStereo = (attrs.value("XdcHideStereo").toInt() != 0);
                if (attrs.hasAttribute("XdcNewmanR")) ma->newmanRingRadiusPt = attrs.value("XdcNewmanR").toFloat();
                if (attrs.hasAttribute("XdcAtomMap")) ma->atomMapNumber = static_cast<uint16_t>(attrs.value("XdcAtomMap").toUInt());
                if (attrs.hasAttribute("XdcFont")) ma->customFontFamily = attrs.value("XdcFont").toString().toStdString();
                if (attrs.hasAttribute("XdcFontSize")) ma->customFontSizePt = attrs.value("XdcFontSize").toFloat();
                if (attrs.hasAttribute("XdcBold")) ma->bold = (attrs.value("XdcBold").toInt() != 0);
                if (attrs.hasAttribute("XdcItalic")) ma->italic = (attrs.value("XdcItalic").toInt() != 0);
                if (attrs.hasAttribute("XdcScript")) ma->scriptMode = static_cast<TextScriptMode>(attrs.value("XdcScript").toInt());
                if (attrs.hasAttribute("XdcAutoSub")) ma->autoSubscriptOverride = (attrs.value("XdcAutoSub").toInt() != 0);
            }
        } else if (tag == "t") {
            CdxText txt = cdxReadTextElement(xml);
            if (activeNodeRecord >= 0) {
                NodeRecord& rec = nodeRecords[size_t(activeNodeRecord)];
                if (!rec.hasLabel) {
                    rec.hasLabel = true;
                    rec.label = std::move(txt);
                }
            } else if (!ownFile && activeForeignTlc == nullptr) {
                emitCaptionsFromText(txt, QString(), captionFontId, 0.0f);
            }
            continue;
        } else if (tag == "b") {
            DeferredBond db;
            db.xmlId = attrs.value("id").toUInt();
            db.bNode = attrs.value("B").toUInt();
            db.eNode = attrs.value("E").toUInt();
            if (!fragmentStack.empty()) fragBondCount[fragmentStack.back()]++;

            QString ordStr = attrs.value("Order").toString();
            int ordVal = attrs.hasAttribute("Order") ? ordStr.toInt() : 1;
            if (ordStr.compare("dative", Qt::CaseInsensitive) == 0) {
                db.ord = BondOrder::Single;
                db.st = BondStereo::Dative;
            } else if (ordVal == 2) db.ord = BondOrder::Double;
            else if (ordVal == 3) db.ord = BondOrder::Triple;
            else if (ordVal == 4) db.ord = BondOrder::Quadruple;
            else if (ordVal == 5) db.ord = BondOrder::Quintuple;
            else if (ordVal >= 6) db.ord = BondOrder::Sextuple;

            QString disp = attrs.value("Display").toString();
            if (ordStr == "1.5") {
                if (disp == "Dash") db.st = BondStereo::PartialDouble;
                else db.ord = BondOrder::Aromatic;
            }
            else if (disp == "WedgeBegin") db.st = BondStereo::SolidWedge;
            else if (disp == "HollowWedgeBegin") db.st = BondStereo::HollowWedge;
            else if (disp == "HollowWedgeEnd") db.st = BondStereo::HollowWedgeRev;
            else if (disp == "WedgeEnd") db.st = BondStereo::SolidWedgeRev;
            else if (disp == "WedgedHashBegin") db.st = BondStereo::HashedWedge;
            else if (disp == "WedgedHashEnd") db.st = BondStereo::HashedWedgeRev;
            else if (disp == "Hash") db.st = BondStereo::HashedParallel;
            else if (disp == "Wavy") db.st = (db.ord == BondOrder::Double) ? BondStereo::CrossedDouble : BondStereo::Wavy;
            else if (disp == "Dash") db.st = BondStereo::Dashed;
            else if (disp == "Bold") {
                // Order="2" and Display="Bold" denote a thick main line and a thin companion line,
                // as on the front edge of a ring drawn in perspective.
                db.st = (db.ord == BondOrder::Double) ? BondStereo::BoldAndThinDouble : BondStereo::Bold;
            }

            const QString dblPos = attrs.hasAttribute("DoublePosition")
                ? attrs.value("DoublePosition").toString()
                : attrs.value("DoubleBondPosition").toString();
            if (dblPos == QLatin1String("Center")) db.align = DoubleBondAlign::Centered;
            else if (dblPos == QLatin1String("Left")) db.align = DoubleBondAlign::Left;
            else if (dblPos == QLatin1String("Right")) db.align = DoubleBondAlign::Right;
            else if (dblPos == QLatin1String("Crossing") ||
                     attrs.value("BondPosition") == QLatin1String("Crossing")) {
                db.st = BondStereo::CrossedDouble;
            }
            if (attrs.hasAttribute("XdcOrder")) db.ord = static_cast<BondOrder>(attrs.value("XdcOrder").toInt());
            if (attrs.hasAttribute("XdcStereo")) db.st = static_cast<BondStereo>(attrs.value("XdcStereo").toInt());
            // Native files store the reversed wedge with exchanged CDXML endpoints and
            // retain its original direction in XdcStereo. Restore the original pairing.
            if ((db.st == BondStereo::SolidWedgeRev && disp == "WedgeBegin") ||
                (db.st == BondStereo::HollowWedgeRev && disp == "HollowWedgeBegin") ||
                (db.st == BondStereo::HashedWedgeRev && disp == "WedgedHashBegin"))
                std::swap(db.bNode, db.eNode);
            if (attrs.hasAttribute("XdcAlign")) db.align = static_cast<DoubleBondAlign>(attrs.value("XdcAlign").toInt());
            if (attrs.hasAttribute("LineWidth")) db.lw = attrs.value("LineWidth").toFloat();
            if (attrs.hasAttribute("color")) {
                db.col = lookupInkColor(attrs.value("color").toInt());
            }
            if (attrs.hasAttribute("highlightColor")) {
                if (auto hc = lookupColor(attrs.value("highlightColor").toInt())) db.hl = ColorRGBA{hc->r, hc->g, hc->b, 1.0f};
            }
            if (attrs.hasAttribute("XdcHighlight")) {
                QStringList rgba = attrs.value("XdcHighlight").toString().split(' ', Qt::SkipEmptyParts);
                if (rgba.size() >= 4) db.hl = ColorRGBA{rgba[0].toFloat(), rgba[1].toFloat(), rgba[2].toFloat(), rgba[3].toFloat()};
            }
            if (attrs.hasAttribute("XdcCIP")) db.legacyCip = attrs.value("XdcCIP").toString().toStdString();
            if (attrs.hasAttribute("XdcHideStereo")) db.hideStereo = (attrs.value("XdcHideStereo").toInt() != 0);
            if (attrs.hasAttribute("XdcZ")) db.zLayer = attrs.value("XdcZ").toInt();
            else if (attrs.hasAttribute("Z")) db.zLayer = attrs.value("Z").toInt();
            deferredBonds.push_back(std::move(db));
        } else if (tag == "arrow") {
            uint32_t xmlArId = attrs.value("id").toUInt();
            ReactionArrow ar;
            const QString headStr = attrs.value("ArrowheadHead").toString();
            const QString tailStr = attrs.value("ArrowheadTail").toString();
            const QString headType = attrs.value("ArrowheadType").toString();
            if (attrs.hasAttribute("XdcBezier")) {
                if (xmlArId != 0) nonLinearArrowXmlIds.insert(xmlArId);
                QStringList pts = attrs.value("XdcBezier").toString().split(' ', Qt::SkipEmptyParts);
                if (pts.size() >= 8) {
                    ar.p0 = {pts[0].toFloat(), pts[1].toFloat()};
                    ar.p1 = {pts[2].toFloat(), pts[3].toFloat()};
                    ar.p2 = {pts[4].toFloat(), pts[5].toFloat()};
                    ar.p3 = {pts[6].toFloat(), pts[7].toFloat()};
                }
                ar.kind = static_cast<ArrowKind>(attrs.value("XdcKind").toInt());
                ReactionArrow::syncTipsFromKind(ar);
            } else {
                Vec2 s{0, 0}, e{60, 0};
                if (!(cdxPoint(attrs, "Tail3D", s) && cdxPoint(attrs, "Head3D", e))) {
                    Rect2D bbr{};
                    Vec2 b1{}, b2{};
                    if (cdxRect(attrs, "BoundingBox", bbr, &b1, &b2)) { s = b1; e = b2; }
                }
                const float angDeg = attrs.value("AngularSize").toFloat();
                Vec2 c{}, maj{}, mnr{};
                const bool hasCenter = cdxPoint(attrs, "Center3D", c);
                const bool hasAxes = hasCenter && cdxPoint(attrs, "MajorAxisEnd3D", maj) && cdxPoint(attrs, "MinorAxisEnd3D", mnr);
                const float shaftSpacing = attrs.value("ArrowShaftSpacing").toFloat();
                if (shaftSpacing > 0.0f && xmlArId != 0) parallelShaftArrowXmlIds.insert(xmlArId);
                if (std::abs(angDeg) > 0.5f && hasCenter) {
                    // Use the arc geometry for curved reaction or electron-pushing arrows.
                    if (xmlArId != 0) nonLinearArrowXmlIds.insert(xmlArId);
                    ar = cdxMakeArcArrow(s, e, c, maj, mnr, angDeg, hasAxes);
                } else if (shaftSpacing > 0.0f && headType == QLatin1String("Angle") && tailStr.isEmpty()) {
                    ar = ReactionArrow::makeStraight(0, s, e, ArrowKind::Retrosynthetic);
                } else if (shaftSpacing > 0.0f && headType == QLatin1String("Hollow") && tailStr.isEmpty()) {
                    // A hollow head with shaft spacing and no tail head denotes a hollow block arrow.
                    // Handle this before testing for opposed equilibrium arrowheads.
                    ar = ReactionArrow::makeStraight(0, s, e, ArrowKind::HollowBlock);
                } else if (shaftSpacing > 0.0f && !headStr.isEmpty() && !tailStr.isEmpty()) {
                    ar = ReactionArrow::makeStraight(0, s, e, ArrowKind::Equilibrium);
                } else if (shaftSpacing > 0.0f) {
                    ar = ReactionArrow::makeStraight(0, s, e, headType == QLatin1String("Angle") ? ArrowKind::Retrosynthetic
                                                                                                 : ArrowKind::HollowBlock);
                } else if (headStr == QLatin1String("Full") && tailStr == QLatin1String("Full")) {
                    // Single-shaft arrow with Full arrowheads at BOTH ends is a resonance arrow ↔
                    ar = ReactionArrow::makeStraight(0, s, e, ArrowKind::Resonance);
                } else {
                    ar = ReactionArrow::makeStraight(0, s, e, ArrowKind::Straight);
                }
                if (ar.kind != ArrowKind::Equilibrium && ar.kind != ArrowKind::Retrosynthetic && ar.kind != ArrowKind::HollowBlock) {
                    ar.endTip = cdxTipFromHead(headStr, headType);
                    ar.startTip = cdxTipFromHead(tailStr, headType);
                }
                const QString noGo = attrs.value("NoGo").toString();
                if (noGo == QLatin1String("Cross")) ar.pattern = StrokePattern::NoGoCross;
                else if (noGo == QLatin1String("Hash")) ar.pattern = StrokePattern::NoGoSlash;
                const QString lineType = attrs.value("LineType").toString();
                if (lineType.contains(QLatin1String("Dashed"))) ar.pattern = StrokePattern::Dashed;
                else if (lineType.contains(QLatin1String("Wavy"))) ar.pattern = StrokePattern::Wavy;
                if (lineType.contains(QLatin1String("Bold"))) ar.customLineWidthPt = tmpStyle.boldWidthPt;
                if (attrs.hasAttribute("LineWidth")) ar.customLineWidthPt = attrs.value("LineWidth").toFloat();
            }
            if (attrs.hasAttribute("XdcPattern")) ar.pattern = static_cast<StrokePattern>(attrs.value("XdcPattern").toInt());
            if (attrs.hasAttribute("XdcStartTip")) ar.startTip = static_cast<ArrowTipStyle>(attrs.value("XdcStartTip").toInt());
            if (attrs.hasAttribute("XdcEndTip")) ar.endTip = static_cast<ArrowTipStyle>(attrs.value("XdcEndTip").toInt());
            if (attrs.hasAttribute("XdcArcAng")) ar.arcAngleRad = attrs.value("XdcArcAng").toFloat();
            if (attrs.hasAttribute("XdcArcFlip")) ar.arcFlip = (attrs.value("XdcArcFlip").toInt() != 0);
            if (attrs.hasAttribute("XdcPusherDots")) ar.pusherDots = static_cast<uint8_t>(attrs.value("XdcPusherDots").toUInt());
            if (attrs.hasAttribute("XdcHeadScale")) {
                ar.headScale = std::clamp(attrs.value("XdcHeadScale").toFloat(), 0.35f, 4.5f);
            } else if (attrs.hasAttribute("HeadSize")) {
                float hs = attrs.value("HeadSize").toFloat() / 1000.0f;
                if (hs > 0.1f) ar.headScale = std::clamp(hs, 0.35f, 4.5f);
            }
            if (attrs.hasAttribute("XdcLW")) ar.customLineWidthPt = attrs.value("XdcLW").toFloat();
            if (attrs.hasAttribute("color")) {
                ar.customColor = lookupInkColor(attrs.value("color").toInt());
            }
            uint32_t narid = tmpGraph.addArrow(ar);
            if (xmlArId != 0) cdxmlArrowToArrow[xmlArId] = narid;
        } else if (tag == "graphic" && attrs.hasAttribute("SupersededBy")) {
            // Import the superseding <arrow> instead of the duplicate graphic, but retain
            // the graphic's ArrowType to distinguish hollow, retrosynthetic and equilibrium arrows.
            if (attrs.hasAttribute("ArrowType")) supersededArrowType[attrs.value("SupersededBy").toUInt()] = attrs.value("ArrowType").toString();
            xml.skipCurrentElement();
            continue;
        } else if (tag == "graphic" && (attrs.value("GraphicType") == QLatin1String("Rectangle") || attrs.value("GraphicType") == QLatin1String("Oval"))) {
            Rect2D rr{};
            if (cdxRect(attrs, "BoundingBox", rr)) {
                FrameBox bx;
                bx.rect = rr;
                const bool isOval = (attrs.value("GraphicType") == QLatin1String("Oval"));
                if (isOval) {
                    bx.shapeKind = BoxShapeKind::Oval;
                    Vec2 c{}, maj{}, mnr{};
                    if (cdxPoint(attrs, "Center3D", c) && cdxPoint(attrs, "MajorAxisEnd3D", maj) && cdxPoint(attrs, "MinorAxisEnd3D", mnr)) {
                        float rx = std::max(std::abs(maj.x - c.x), std::abs(mnr.x - c.x));
                        float ry = std::max(std::abs(maj.y - c.y), std::abs(mnr.y - c.y));
                        if (rx > 0.1f && ry > 0.1f) bx.rect = {c.x - rx, c.y - ry, c.x + rx, c.y + ry};
                    }
                }
                if (ownFile) {
                    bx.dashed = (attrs.value("RectangleType") == QLatin1String("Dashed"));
                } else {
                    // CDXML RectangleType and OvalType style tokens include Plain, RoundEdge, Shadow, Shaded, Filled, Dashed and Bold.
                    const QString rt = attrs.value(isOval ? "OvalType" : "RectangleType").toString();
                    const bool dashed = rt.contains(QLatin1String("Dashed"));
                    bx.dashed = dashed;
                    bx.pattern = dashed ? StrokePattern::Dashed : StrokePattern::Solid;
                    bx.visualStyle = dashed ? BoxVisualStyle::Dashed
                                   : rt.contains(QLatin1String("Shadow")) ? BoxVisualStyle::Shadowed
                                   : rt.contains(QLatin1String("Shaded")) ? BoxVisualStyle::Shaded
                                   : BoxVisualStyle::Plain;
                    if (!isOval) {
                        const bool round = rt.contains(QLatin1String("RoundEdge"));
                        bx.shapeKind = round ? BoxShapeKind::RoundedRect : BoxShapeKind::Rectangle;
                        if (round) {
                            float cr = attrs.hasAttribute("CornerRadius") ? attrs.value("CornerRadius").toFloat() / 100.0f : 6.0f;
                            bx.cornerRadiusPt = std::clamp(cr, 1.0f, 0.5f * std::min(rr.width(), rr.height()));
                        }
                    }
                    bx.lineWidthPt = rt.contains(QLatin1String("Bold")) ? tmpStyle.boldWidthPt : tmpStyle.lineWidthPt;
                    if (attrs.hasAttribute("LineWidth")) bx.lineWidthPt = attrs.value("LineWidth").toFloat();
                    bx.borderColor = ColorRGBA::fromHex(0x111111, 1.0f);
                    if (rt.contains(QLatin1String("Filled"))) bx.fillColor = ColorRGBA::fromHex(0x111111, 1.0f);
                }
                if (attrs.hasAttribute("XdcBoxShape")) bx.shapeKind = static_cast<BoxShapeKind>(attrs.value("XdcBoxShape").toInt());
                if (attrs.hasAttribute("XdcBoxStyle")) bx.visualStyle = static_cast<BoxVisualStyle>(attrs.value("XdcBoxStyle").toInt());
                if (attrs.hasAttribute("XdcCornerR")) bx.cornerRadiusPt = attrs.value("XdcCornerR").toFloat();
                if (attrs.hasAttribute("XdcLW")) bx.lineWidthPt = attrs.value("XdcLW").toFloat();
                if (attrs.hasAttribute("XdcPattern")) bx.pattern = static_cast<StrokePattern>(attrs.value("XdcPattern").toInt());
                if (attrs.hasAttribute("XdcFill")) {
                    QStringList rgba = attrs.value("XdcFill").toString().split(' ', Qt::SkipEmptyParts);
                    if (rgba.size() >= 4) bx.fillColor = ColorRGBA{rgba[0].toFloat(), rgba[1].toFloat(), rgba[2].toFloat(), rgba[3].toFloat()};
                }
                if (attrs.hasAttribute("color")) {
                    if (auto col = lookupColor(attrs.value("color").toInt())) bx.borderColor = *col;
                }
                uint32_t xmlBxId = attrs.value("id").toUInt();
                uint32_t nbxid = tmpGraph.addBox(bx);
                if (xmlBxId != 0) idMaps.boxToBox[xmlBxId] = nbxid;
            }
        } else if (tag == "graphic" && attrs.value("GraphicType") == QLatin1String("Bracket")) {
            Rect2D rr{};
            Vec2 b1{}, b2{};
            if (cdxRect(attrs, "BoundingBox", rr, &b1, &b2)) {
                if (!ownFile && (rr.width() < 0.5f || rr.height() < 0.5f) && !attrs.hasAttribute("XdcStyle")) {
                    // Store this straight bracket side for pairing with its opposite side.
                    SingleBracket sb;
                    sb.a = b1;
                    sb.b = b2;
                    sb.type = attrs.value("BracketType").toString();
                    sb.lipSize = attrs.value("LipSize").toFloat();
                    if (attrs.hasAttribute("color")) sb.color = lookupInkColor(attrs.value("color").toInt());
                    if (attrs.hasAttribute("LineWidth")) sb.lineWidth = attrs.value("LineWidth").toFloat();
                    singleBrackets.push_back(sb);
                } else {
                    BracketAnnotation br;
                    br.rect = rr;
                    QString bType = attrs.value("BracketType").toString();
                    if (bType == "CurlyPair" || bType == "Curly" || bType == "Brace") {
                        br.style = BracketStyle::Curly;
                    } else if (bType == "RoundPair" || bType == "Round" || bType == "Parenthesis") {
                        br.style = BracketStyle::Round;
                    } else {
                        br.style = BracketStyle::Square;
                    }
                    if (attrs.hasAttribute("XdcStyle")) br.style = static_cast<BracketStyle>(attrs.value("XdcStyle").toInt());
                    if (attrs.hasAttribute("XdcSup")) br.topRightSuperscript = attrs.value("XdcSup").toString().toStdString();
                    if (attrs.hasAttribute("XdcSub")) br.bottomRightSubscript = attrs.value("XdcSub").toString().toStdString();
                    if (attrs.hasAttribute("Superscript")) br.topRightSuperscript = attrs.value("Superscript").toString().toStdString();
                    if (attrs.hasAttribute("Subscript")) br.bottomRightSubscript = attrs.value("Subscript").toString().toStdString();
                    if (attrs.hasAttribute("XdcLW")) br.lineWidthPt = attrs.value("XdcLW").toFloat();
                    else if (attrs.hasAttribute("LineWidth")) br.lineWidthPt = attrs.value("LineWidth").toFloat();
                    if (attrs.hasAttribute("color")) {
                        if (auto col = lookupColor(attrs.value("color").toInt())) br.color = *col;
                    }
                    if (attrs.hasAttribute("XdcRgba")) {
                        QStringList rgba = attrs.value("XdcRgba").toString().split(' ', Qt::SkipEmptyParts);
                        if (rgba.size() >= 4) br.color = {rgba[0].toFloat(), rgba[1].toFloat(), rgba[2].toFloat(), rgba[3].toFloat()};
                    }
                    uint32_t xmlBrId = attrs.value("id").toUInt();
                    uint32_t nbrid = tmpGraph.addBracket(br);
                    if (xmlBrId != 0) idMaps.bracketToBracket[xmlBrId] = nbrid;
                }
            }
        } else if (tag == "graphic" && attrs.value("GraphicType") == QLatin1String("Symbol")) {
            Rect2D rr{};
            Vec2 b1{}, b2{};
            const bool hasBb = cdxRect(attrs, "BoundingBox", rr, &b1, &b2);
            const QString st = attrs.value("SymbolType").toString();
            const bool hasLw = attrs.hasAttribute("LineWidth");
            const float lwVal = hasLw ? attrs.value("LineWidth").toFloat() : 0.0f;
            const bool hasCol = attrs.hasAttribute("color");
            const int colIdx = hasCol ? attrs.value("color").toInt() : 0;
            const uint32_t xmlSymId = attrs.value("id").toUInt();

            // Consume child tags of <graphic> so we detect <represent attribute="Charge|Radical"/>
            // independently for both charge and radical electronic state!
            uint32_t repChargeXmlId = 0;
            uint32_t repRadicalXmlId = 0;
            int gDepth = 1;
            while (!xml.atEnd() && gDepth > 0) {
                xml.readNext();
                if (xml.isStartElement()) {
                    if (gDepth == 1 && xml.name() == QLatin1String("represent")) {
                        const auto rattrs = xml.attributes();
                        const auto attrName = rattrs.value("attribute");
                        if (attrName == QLatin1String("Charge")) {
                            repChargeXmlId = rattrs.value("object").toUInt();
                        } else if (attrName == QLatin1String("Radical")) {
                            repRadicalXmlId = rattrs.value("object").toUInt();
                        }
                    }
                    ++gDepth;
                } else if (xml.isEndElement()) {
                    --gDepth;
                }
            }

            std::optional<ChemSymbolKind> symKind;
            if (st.isEmpty() || st == QLatin1String("LonePair")) symKind = ChemSymbolKind::LonePairDots;
            else if (st == QLatin1String("CirclePlus") || st == QLatin1String("Plus")) symKind = ChemSymbolKind::PlusCircle;
            else if (st == QLatin1String("CircleMinus") || st == QLatin1String("Minus")) symKind = ChemSymbolKind::MinusCircle;
            else if (st == QLatin1String("Electron") || st == QLatin1String("RadicalDot")) symKind = ChemSymbolKind::RadicalDot;
            else if (st == QLatin1String("DoubleDagger") || st == QLatin1String("Dagger")) symKind = ChemSymbolKind::DoubleDagger;
            else if (st == QLatin1String("RadicalCation")) symKind = ChemSymbolKind::RadicalCation;
            else if (st == QLatin1String("RadicalAnion")) symKind = ChemSymbolKind::RadicalAnion;

            const bool isChargeRep = (repChargeXmlId != 0);
            const bool isRadicalRep = (repRadicalXmlId != 0);
            if (isChargeRep && symKind) {
                const int qd = chemSymbolFormalChargeDelta(*symKind);
                if (qd != 0) deferredRepresentCharges.emplace_back(repChargeXmlId, qd);
            }

            // If charge is represented natively on the atom, suppress pure charge graphics to avoid visual duplication,
            // EXCEPT when the graphic ALSO carries an unpaired radical electron (e.g. RadicalCation / RadicalAnion -> emit RadicalDot)!
            std::optional<ChemSymbolKind> emitKind = symKind;
            if (isChargeRep && symKind) {
                if (chemSymbolRadicalElectrons(*symKind) > 0) {
                    emitKind = ChemSymbolKind::RadicalDot;
                } else {
                    emitKind = std::nullopt;
                }
            }

            if (hasBb && emitKind) {
                ChemSymbolAnnotation sym;
                sym.kind = *emitKind;
                // CDXML Symbol BoundingBox stores center in first point (b1) and radius/size reference in second point (b2)
                sym.pos = b1;
                const float refRad = distance(b1, b2);
                sym.sizePt = (refRad > 0.5f) ? std::clamp(refRad / 0.42f, 4.0f, 48.0f) : tmpStyle.fontSizePt;
                sym.lineWidthPt = tmpStyle.lineWidthPt;
                if (hasLw && std::isfinite(lwVal) && lwVal > 0.05f) {
                    sym.lineWidthPt = lwVal;
                }
                if (hasCol) {
                    if (auto col = lookupInkColor(colIdx)) sym.color = *col;
                }
                uint32_t nsid = tmpGraph.addSymbol(sym);
                if (xmlSymId != 0) idMaps.symbolToSymbol[xmlSymId] = nsid;
                const uint32_t radOwnerXml = isRadicalRep ? repRadicalXmlId : (isChargeRep ? repChargeXmlId : 0u);
                if (radOwnerXml != 0) {
                    deferredRepresentRadicals.emplace_back(nsid, radOwnerXml);
                } else if (!isChargeRep && !isRadicalRep && st == QLatin1String("Plus")) {
                    uncircledPlusSymbolIds.push_back(nsid);
                }
            }
        } else if (tag == "graphic" && !ownFile &&
                   (attrs.value("GraphicType") == QLatin1String("Line") || attrs.value("GraphicType") == QLatin1String("Arc"))) {
            // Legacy line and arc graphics encode their arrowhead position first in BoundingBox.
            // The second point is the tail for a line or the center for an arc.
            Rect2D rr{};
            Vec2 b1{}, b2{};
            if (cdxRect(attrs, "BoundingBox", rr, &b1, &b2)) {
                const QString at = attrs.value("ArrowType").toString();
                const QString lineType = attrs.value("LineType").toString();
                if (attrs.value("GraphicType") == QLatin1String("Line") &&
                    (at == QLatin1String("NoHead") || at.isEmpty())) {
                    // Plain headless line segment (e.g. table borders, dividers, graphic rules) -> straight PenCurve
                    PenCurve cv;
                    cv.smoothSpline = false;
                    cv.anchors = {b2, b1};
                    cv.startTip = ArrowTipStyle::None;
                    cv.endTip = ArrowTipStyle::None;
                    cv.lineWidthPt = attrs.hasAttribute("LineWidth") ? attrs.value("LineWidth").toFloat() : tmpStyle.lineWidthPt;
                    if (lineType.contains(QLatin1String("Dashed"))) cv.pattern = StrokePattern::Dashed;
                    if (attrs.hasAttribute("color")) {
                        if (auto col = lookupInkColor(attrs.value("color").toInt())) cv.color = *col;
                    }
                    uint32_t xmlLineId = attrs.value("id").toUInt();
                    uint32_t addedCv = tmpGraph.addCurve(cv);
                    if (!groupStack.empty()) groupStack.back().directCurves.emplace_back(xmlLineId, addedCv);
                } else {
                    ReactionArrow ar;
                    if (attrs.value("GraphicType") == QLatin1String("Arc")) {
                        const float angDeg = attrs.value("AngularSize").toFloat();
                        const float a = angDeg * kPi / 180.0f;
                        Vec2 d = b1 - b2;
                        Vec2 tailPt = b2 + Vec2{d.x * std::cos(a) - d.y * std::sin(a), d.x * std::sin(a) + d.y * std::cos(a)};
                        ar = cdxMakeArcArrow(tailPt, b1, b2, {}, {}, angDeg, false);
                    } else {
                        ArrowKind k = ArrowKind::Straight;
                        if (at == QLatin1String("Equilibrium")) k = ArrowKind::Equilibrium;
                        else if (at == QLatin1String("RetroSynthetic")) k = ArrowKind::Retrosynthetic;
                        else if (at == QLatin1String("Resonance")) k = ArrowKind::Resonance;
                        ar = ReactionArrow::makeStraight(0, b2, b1, k);
                    }
                    if (at == QLatin1String("NoHead") || at.isEmpty()) { ar.startTip = ArrowTipStyle::None; ar.endTip = ArrowTipStyle::None; }
                    else if (at == QLatin1String("HalfHead")) ar.endTip = ArrowTipStyle::FishhookLeft;
                    else if (at == QLatin1String("Hollow")) ar.endTip = ArrowTipStyle::HollowOpen;
                    if (attrs.hasAttribute("HeadSize")) {
                        float hs = attrs.value("HeadSize").toFloat() / 1000.0f;
                        if (hs > 0.1f) ar.headScale = std::clamp(hs, 0.35f, 4.5f);
                    }
                    if (attrs.hasAttribute("LineWidth")) ar.customLineWidthPt = attrs.value("LineWidth").toFloat();
                    if (lineType.contains(QLatin1String("Dashed"))) ar.pattern = StrokePattern::Dashed;
                    if (attrs.hasAttribute("color")) ar.customColor = lookupInkColor(attrs.value("color").toInt());
                    tmpGraph.addArrow(ar);
                }
            }
        } else if (tag == "curve" && !ownFile) {
            // CurvePoints may encode cubic Bézier segments as P0 C C P1 C C P2 ... (3n+1 points) or
            // per-anchor triplets (in-handle, anchor, out-handle).
            QStringList v = cdxSplitNums(attrs, "CurvePoints");
            std::vector<Vec2> pts;
            for (int i = 0; i + 1 < v.size(); i += 2) pts.push_back({v[i].toFloat(), v[i + 1].toFloat()});
            // An explicit FillType takes precedence over the legacy CurveType flags
            // (1 Closed, 2 Dashed, 4 Bold, 8 ArrowAtEnd, 16 ArrowAtStart, 128 Filled, 256 Shaded, 512 Doubled).
            const int curveType = attrs.value("CurveType").toInt();
            const QString fillType = attrs.value("FillType").toString();
            FillStyle fillStyle = FillStyle::None;
            if (fillType == QLatin1String("Shaded")) fillStyle = FillStyle::Shaded;
            else if (fillType == QLatin1String("Faded")) fillStyle = FillStyle::Faded;
            else if (fillType == QLatin1String("Solid") || fillType == QLatin1String("Filled")) fillStyle = FillStyle::Solid;
            else if (fillType.isEmpty() && (curveType & 256)) fillStyle = FillStyle::Shaded;
            else if (fillType.isEmpty() && (curveType & 128)) fillStyle = FillStyle::Solid;
            const bool closedCurve = (attrs.value("Closed") == QLatin1String("yes")) || (curveType & 1) || fillStyle != FillStyle::None;
            std::vector<std::array<Vec2, 4>> segs;
            if (pts.size() >= 4 && pts.size() % 3 == 1) {
                for (size_t i = 0; i + 3 < pts.size(); i += 3) segs.push_back({pts[i], pts[i + 1], pts[i + 2], pts[i + 3]});
            } else if (pts.size() >= 6 && pts.size() % 3 == 0) {
                for (size_t i = 0; i + 5 < pts.size(); i += 3) segs.push_back({pts[i + 1], pts[i + 2], pts[i + 3], pts[i + 4]});
                // Triplet form (in-handle, anchor, out-handle): a closed shape also joins the last anchor to the first
                const size_t n = pts.size();
                if (closedCurve && n >= 9) segs.push_back({pts[n - 2], pts[n - 1], pts[0], pts[1]});
            } else if (pts.size() >= 2) {
                for (size_t i = 0; i + 1 < pts.size(); ++i) {
                    segs.push_back({pts[i], pts[i] * (2.0f / 3.0f) + pts[i + 1] * (1.0f / 3.0f),
                                    pts[i] * (1.0f / 3.0f) + pts[i + 1] * (2.0f / 3.0f), pts[i + 1]});
                }
            }
            if (!segs.empty()) {
                PenCurve cv;
                cv.smoothSpline = false;
                cv.closed = closedCurve;
                cv.fill = fillStyle;
                cv.hideOutline = (fillStyle == FillStyle::Shaded || fillStyle == FillStyle::Faded);
                cv.anchors.push_back(segs.front()[0]);
                for (const auto& sg : segs) {
                    const int steps = 14;
                    for (int k = 1; k <= steps; ++k) {
                        float t = float(k) / float(steps);
                        float mt = 1.0f - t;
                        Vec2 p = sg[0] * (mt * mt * mt) + sg[1] * (3.0f * mt * mt * t) + sg[2] * (3.0f * mt * t * t) + sg[3] * (t * t * t);
                        cv.anchors.push_back(p);
                    }
                }
                const QString headType = attrs.value("ArrowheadType").toString();
                cv.endTip = cdxTipFromHead(attrs.value("ArrowheadHead").toString(), headType);
                cv.startTip = cdxTipFromHead(attrs.value("ArrowheadTail").toString(), headType);
                if (attrs.hasAttribute("HeadSize")) {
                    float hs = attrs.value("HeadSize").toFloat() / 1000.0f;
                    if (hs > 0.1f) cv.headScale = std::clamp(hs, 0.35f, 4.5f);
                }
                const QString lineType = attrs.value("LineType").toString();
                if (lineType.contains(QLatin1String("Dashed")) || (lineType.isEmpty() && (curveType & 2))) cv.pattern = StrokePattern::Dashed;
                const bool boldCurve = lineType.contains(QLatin1String("Bold")) || (lineType.isEmpty() && (curveType & 4));
                cv.lineWidthPt = attrs.hasAttribute("LineWidth") ? attrs.value("LineWidth").toFloat()
                               : (boldCurve ? tmpStyle.boldWidthPt : tmpStyle.lineWidthPt);
                if (attrs.hasAttribute("color")) {
                    if (auto col = lookupInkColor(attrs.value("color").toInt())) cv.color = *col;
                }
                if (attrs.hasAttribute("bgcolor")) {
                    if (auto bg = lookupColor(attrs.value("bgcolor").toInt())) cv.fillColor = *bg;
                }
                if (cv.closed) { cv.startTip = ArrowTipStyle::None; cv.endTip = ArrowTipStyle::None; }
                if (cv.anchors.size() >= 2) {
                    uint32_t xmlCvId = attrs.value("id").toUInt();
                    uint32_t ncvid = tmpGraph.addCurve(cv);
                    if (xmlCvId != 0) idMaps.curveToCurve[xmlCvId] = ncvid;
                }
            }
        } else if (tag == "ColoredMolecularArea" || tag == "coloredmoleculararea") {
            // Read the fill color and basis bonds for a CDXML molecular area.
            DeferredColoredArea ca;
            for (const QString& sId : attrs.value("BasisObjects").toString().split(' ', Qt::SkipEmptyParts)) ca.bondXmlIds.push_back(sId.toUInt());
            auto bg = lookupColor(attrs.value("bgcolor").toInt());
            if (bg && ca.bondXmlIds.size() >= 3) {
                ca.color = ColorRGBA{bg->r, bg->g, bg->b, 1.0f};
                coloredAreas.push_back(std::move(ca));
            }
        } else if (tag == "xdc_ringfill") {
            QStringList ids = attrs.value("atoms").toString().split(' ', Qt::SkipEmptyParts);
            QStringList rgba = attrs.value("rgba").toString().split(' ', Qt::SkipEmptyParts);
            std::vector<uint32_t> mapped;
            for (const QString& s : ids) {
                uint32_t oldId = s.toUInt();
                if (cdxmlNodeToAtom.count(oldId)) mapped.push_back(cdxmlNodeToAtom[oldId]);
            }
            if (mapped.size() >= 3 && rgba.size() >= 4) {
                std::optional<FillStyle> st;
                if (attrs.hasAttribute("style")) st = static_cast<FillStyle>(std::clamp(attrs.value("style").toInt(), 1, 3));
                tmpGraph.setOrUpdateRingFill(mapped, {
                    rgba[0].toFloat(), rgba[1].toFloat(), rgba[2].toFloat(), rgba[3].toFloat()
                }, st);
            }
        } else if (tag == "xdc_curve") {
            PenCurve cv;
            QStringList pts = attrs.value("anchors").toString().split(' ', Qt::SkipEmptyParts);
            for (int i = 0; i + 1 < pts.size(); i += 2) {
                cv.anchors.push_back({pts[i].toFloat(), pts[i + 1].toFloat()});
            }
            cv.smoothSpline = (attrs.value("smooth").toInt() != 0);
            cv.closed = (attrs.value("closed").toInt() != 0);
            cv.pattern = static_cast<StrokePattern>(attrs.value("pattern").toInt());
            cv.startTip = static_cast<ArrowTipStyle>(attrs.value("startTip").toInt());
            cv.endTip = static_cast<ArrowTipStyle>(attrs.value("endTip").toInt());
            if (attrs.hasAttribute("headScale")) cv.headScale = std::clamp(attrs.value("headScale").toFloat(), 0.35f, 4.5f);
            if (attrs.hasAttribute("lw")) cv.lineWidthPt = attrs.value("lw").toFloat();
            QStringList rgba = attrs.value("rgba").toString().split(' ', Qt::SkipEmptyParts);
            if (rgba.size() >= 4) {
                cv.color = {rgba[0].toFloat(), rgba[1].toFloat(), rgba[2].toFloat(), rgba[3].toFloat()};
            }
            if (attrs.hasAttribute("fill")) cv.fill = static_cast<FillStyle>(std::clamp(attrs.value("fill").toInt(), 0, 3));
            if (attrs.hasAttribute("fillRgba")) {
                QStringList fr = attrs.value("fillRgba").toString().split(' ', Qt::SkipEmptyParts);
                if (fr.size() >= 4) cv.fillColor = ColorRGBA{fr[0].toFloat(), fr[1].toFloat(), fr[2].toFloat(), fr[3].toFloat()};
            }
            if (attrs.hasAttribute("noOutline")) cv.hideOutline = (attrs.value("noOutline").toInt() != 0);
            if (cv.anchors.size() >= 2) tmpGraph.addCurve(cv);
        } else if (tag == "xdc_bracket") {
            QStringList bb = attrs.value("bb").toString().split(' ', Qt::SkipEmptyParts);
            if (bb.size() >= 4) {
                BracketAnnotation br;
                br.rect = {bb[0].toFloat(), bb[1].toFloat(), bb[2].toFloat(), bb[3].toFloat()};
                br.style = static_cast<BracketStyle>(attrs.value("style").toInt());
                br.topRightSuperscript = attrs.value("sup").toString().toStdString();
                br.bottomRightSubscript = attrs.value("sub").toString().toStdString();
                if (attrs.hasAttribute("lw")) br.lineWidthPt = attrs.value("lw").toFloat();
                QStringList rgba = attrs.value("rgba").toString().split(' ', Qt::SkipEmptyParts);
                if (rgba.size() >= 4) br.color = {rgba[0].toFloat(), rgba[1].toFloat(), rgba[2].toFloat(), rgba[3].toFloat()};
                tmpGraph.addBracket(br);
            }
        } else if (tag == "xdc_symbol") {
            QStringList xy = attrs.value("p").toString().split(' ', Qt::SkipEmptyParts);
            if (xy.size() >= 2) {
                ChemSymbolAnnotation sym;
                sym.kind = static_cast<ChemSymbolKind>(attrs.value("kind").toInt());
                sym.pos = {xy[0].toFloat(), xy[1].toFloat()};
                if (attrs.hasAttribute("atom")) {
                    uint32_t oldAt = attrs.value("atom").toUInt();
                    if (cdxmlNodeToAtom.count(oldAt)) sym.attachedAtomId = cdxmlNodeToAtom[oldAt];
                }
                if (attrs.hasAttribute("off")) {
                    QStringList off = attrs.value("off").toString().split(' ', Qt::SkipEmptyParts);
                    if (off.size() >= 2) sym.offsetFromAtom = {off[0].toFloat(), off[1].toFloat()};
                }
                sym.angleRad = attrs.value("ang").toFloat();
                if (attrs.hasAttribute("size")) sym.sizePt = attrs.value("size").toFloat();
                if (attrs.hasAttribute("lw")) sym.lineWidthPt = attrs.value("lw").toFloat();
                QStringList rgba = attrs.value("rgba").toString().split(' ', Qt::SkipEmptyParts);
                if (rgba.size() >= 4) sym.color = {rgba[0].toFloat(), rgba[1].toFloat(), rgba[2].toFloat(), rgba[3].toFloat()};
                tmpGraph.addSymbol(sym);
            }
        } else if (tag == "xdc_caption") {
            QStringList xy = attrs.value("p").toString().split(' ', Qt::SkipEmptyParts);
            if (xy.size() >= 2) {
                DeferredCaption dc;
                dc.cap.pos = {xy[0].toFloat(), xy[1].toFloat()};
                dc.cap.fontSizePt = attrs.value("size").toFloat();
                if (attrs.hasAttribute("ang")) dc.cap.angleRad = attrs.value("ang").toFloat();
                if (attrs.hasAttribute("font")) dc.cap.fontFamily = attrs.value("font").toString().toStdString();
                if (attrs.hasAttribute("bold")) dc.cap.bold = (attrs.value("bold").toInt() != 0);
                if (attrs.hasAttribute("italic")) dc.cap.italic = (attrs.value("italic").toInt() != 0);
                if (attrs.hasAttribute("script")) dc.cap.scriptMode = static_cast<TextScriptMode>(attrs.value("script").toInt());
                if (attrs.hasAttribute("autoSub")) dc.cap.autoFormulaSubscript = (attrs.value("autoSub").toInt() != 0);
                if (attrs.hasAttribute("ownerKind")) {
                    dc.cap.ownerKind = static_cast<CaptionOwnerKind>(attrs.value("ownerKind").toInt());
                    dc.rawOwnerXmlId = attrs.value("ownerId").toUInt();
                    QStringList off = attrs.value("off").toString().split(' ', Qt::SkipEmptyParts);
                    if (off.size() >= 2) dc.cap.localOffsetPt = {off[0].toFloat(), off[1].toFloat()};
                    dc.cap.isAutoText = (attrs.value("autoTxt").toInt() != 0);
                    dc.cap.hasCustomOffset = (attrs.value("custOff").toInt() != 0);
                }
                QStringList rgba = attrs.value("rgba").toString().split(' ', Qt::SkipEmptyParts);
                if (rgba.size() >= 4) dc.cap.color = {rgba[0].toFloat(), rgba[1].toFloat(), rgba[2].toFloat(), rgba[3].toFloat()};
                dc.cap.text = attrs.value("text").toString().toStdString();
                deferredCaptions.push_back(std::move(dc));
            }
        } else if (tag == "xdc_orbital") {
            QStringList xy = attrs.value("p").toString().split(' ', Qt::SkipEmptyParts);
            if (xy.size() >= 2) {
                OrbitalAnnotation ob;
                ob.kind = static_cast<OrbitalKind>(attrs.value("kind").toInt());
                ob.center = {xy[0].toFloat(), xy[1].toFloat()};
                ob.angleRad = attrs.value("ang").toFloat();
                ob.lengthPt = attrs.value("len").toFloat();
                if (attrs.hasAttribute("shaded")) ob.shaded = (attrs.value("shaded").toInt() != 0);
                if (attrs.hasAttribute("phaseMask")) ob.phaseMask = static_cast<uint8_t>(attrs.value("phaseMask").toUInt());
                QStringList rgba = attrs.value("posRgba").toString().split(' ', Qt::SkipEmptyParts);
                if (rgba.size() >= 4) ob.posColor = {rgba[0].toFloat(), rgba[1].toFloat(), rgba[2].toFloat(), rgba[3].toFloat()};
                QStringList nrgba = attrs.value("negRgba").toString().split(' ', Qt::SkipEmptyParts);
                if (nrgba.size() >= 4) ob.negColor = {nrgba[0].toFloat(), nrgba[1].toFloat(), nrgba[2].toFloat(), nrgba[3].toFloat()};
                tmpGraph.addOrbital(ob);
            }
        } else if (tag == "xdc_tlc") {
            QStringList bb = attrs.value("bb").toString().split(' ', Qt::SkipEmptyParts);
            if (bb.size() >= 4) {
                TlcPlateAnnotation tp;
                tp.rect = {bb[0].toFloat(), bb[1].toFloat(), bb[2].toFloat(), bb[3].toFloat()};
                tp.numLanes = std::max(1, attrs.value("lanes").toInt());
                tp.baselineRatio = attrs.value("base").toFloat();
                tp.solventFrontRatio = attrs.value("front").toFloat();
                tp.showRfLabels = (attrs.value("showRf").toInt() != 0);
                tp.eluentText = attrs.value("eluent").toString().toStdString();
                tp.laneCaptions.clear();
                tp.spots.clear();
                uint32_t tid = tmpGraph.addTlcPlate(tp);
                activeTlc = tmpGraph.findTlcPlateMutable(tid);
            }
        } else if (tag == "lane" && activeTlc != nullptr) {
            activeTlc->laneCaptions.push_back(attrs.value("text").toString().toStdString());
        } else if (tag == "spot" && activeTlc != nullptr) {
            TlcSpot sp;
            sp.laneIndex = std::clamp(attrs.value("lane").toInt(), 0, std::max(1, activeTlc->numLanes) - 1);
            sp.rf = std::clamp(attrs.value("rf").toFloat(), 0.0f, 1.0f);
            sp.rfDecimals = attrs.hasAttribute("rfDec") ? std::clamp(attrs.value("rfDec").toInt(), 2, 4) : 2;
            sp.radiusPt = std::clamp(attrs.value("r").toFloat(), 1.0f, 16.0f);
            sp.tailing = std::clamp(attrs.value("tail").toFloat(), 0.0f, 3.0f);
            sp.hollowUv = (attrs.value("uv").toInt() != 0);
            sp.showRf = (attrs.value("showRf").toInt() != 0);
            sp.id = tmpGraph.allocateTlcSpotId();
            QStringList rgba = attrs.value("rgba").toString().split(' ', Qt::SkipEmptyParts);
            if (rgba.size() >= 4) sp.color = {rgba[0].toFloat(), rgba[1].toFloat(), rgba[2].toFloat(), rgba[3].toFloat()};
            activeTlc->spots.push_back(sp);
        } else if (tag == "tlcplate" && !ownFile) {
            Rect2D rr{};
            if (cdxRect(attrs, "BoundingBox", rr)) {
                TlcPlateAnnotation tp;
                tp.rect = rr;
                tp.numLanes = 0;
                tp.baselineRatio = attrs.hasAttribute("OriginFraction")
                    ? std::clamp(1.0f - attrs.value("OriginFraction").toFloat(), 0.05f, 0.98f)
                    : 0.86f;
                tp.solventFrontRatio = attrs.hasAttribute("SolventFrontFraction")
                    ? std::clamp(attrs.value("SolventFrontFraction").toFloat(), 0.02f, 0.90f)
                    : 0.12f;
                tp.showRfLabels = true;
                tp.laneCaptions.clear();
                tp.spots.clear();
                uint32_t xmlTlcId = attrs.value("id").toUInt();
                uint32_t tid = tmpGraph.addTlcPlate(tp);
                if (xmlTlcId != 0) idMaps.tlcToTlc[xmlTlcId] = tid;
                activeForeignTlc = tmpGraph.findTlcPlateMutable(tid);
                activeForeignTlcLane = -1;
            }
        } else if (tag == "tlclane" && !ownFile && activeForeignTlc != nullptr) {
            ++activeForeignTlcLane;
            activeForeignTlc->numLanes = std::max(activeForeignTlc->numLanes, activeForeignTlcLane + 1);
            activeForeignTlc->laneCaptions.push_back({});
        } else if (tag == "tlcspot" && !ownFile && activeForeignTlc != nullptr) {
            TlcSpot sp;
            sp.laneIndex = std::max(0, activeForeignTlcLane);
            activeForeignTlc->numLanes = std::max(activeForeignTlc->numLanes, sp.laneIndex + 1);
            sp.rf = std::clamp(attrs.value("Rf").toFloat(), 0.0f, 1.0f);
            float w = attrs.hasAttribute("Width") ? attrs.value("Width").toFloat() : 6.4f;
            sp.radiusPt = std::clamp(w * 0.5f, 1.0f, 16.0f);
            sp.tailing = attrs.hasAttribute("Tail") ? std::clamp(attrs.value("Tail").toFloat(), 0.0f, 3.0f) : 0.0f;
            if (attrs.hasAttribute("CurveType")) {
                sp.hollowUv = (attrs.value("CurveType").toInt() == 0);
            }
            sp.showRf = (attrs.value("ShowRf") != QLatin1String("no"));
            sp.id = tmpGraph.allocateTlcSpotId();
            if (attrs.hasAttribute("color")) {
                if (auto col = lookupColor(attrs.value("color").toInt())) sp.color = *col;
            }
            activeForeignTlc->spots.push_back(sp);
        } else if (tag == "embeddedobject") {
            activeEmbeddedAnn = CanvasImageAnnotation{};
            activeEmbeddedAnn.zOrder = 0; // CDXML default Z when omitted
            activeEmbeddedXmlId = attrs.value("id").toUInt();
            Rect2D rr{};
            const bool hasBox = cdxRect(attrs, "BoundingBox", rr);
            if (hasBox) activeEmbeddedAnn.rect = rr;
            if (attrs.hasAttribute("Z")) {
                activeEmbeddedAnn.zOrder = static_cast<int16_t>(std::clamp(attrs.value("Z").toInt(), -32768, 32767));
            }
            if (attrs.hasAttribute("RotationAngle")) {
                activeEmbeddedAnn.rotationDeg = float(attrs.value("RotationAngle").toDouble() / 65536.0);
            }
            if (attrs.hasAttribute("color")) {
                if (auto col = lookupColor(attrs.value("color").toInt())) activeEmbeddedAnn.customColor = *col;
            }
            if (attrs.hasAttribute("bgcolor")) {
                if (auto col = lookupColor(attrs.value("bgcolor").toInt())) activeEmbeddedAnn.customBgColor = *col;
            }

            // Pick highest-priority decodable raster attribute (PNG > JPEG > GIF > BMP > TIFF)
            const char* kPriority[] = {"PNG", "JPEG", "GIF", "BMP", "TIFF"};
            QString chosenAttrLower;
            std::shared_ptr<const CanvasImageBlob> decodedConst;
            for (const char* cand : kPriority) {
                for (const QXmlStreamAttribute& a : attrs) {
                    if (a.namespaceUri().isEmpty() &&
                        a.name().compare(QLatin1String(cand), Qt::CaseInsensitive) == 0) {
                        QByteArray raw;
                        if (decodeCdxmlHex(a.value(), raw)) {
                            auto built = ClipboardCodec::createImageBlobFromBytes(raw);
                            if (built) {
                                decodedConst = std::move(built);
                                chosenAttrLower = a.name().toString().toLower();
                                break;
                            }
                        }
                    }
                }
                if (decodedConst) break;
            }

            activeEmbeddedBlob = std::make_shared<CanvasImageBlob>();
            if (decodedConst) {
                *activeEmbeddedBlob = *decodedConst;
            }
            const bool primaryNative = (chosenAttrLower == QLatin1String("png") || chosenAttrLower == QLatin1String("jpeg"));
            for (const QXmlStreamAttribute& a : attrs) {
                const bool noNs = a.namespaceUri().isEmpty();
                const QString qName = a.qualifiedName().toString();
                if (noNs) {
                    const QString lower = a.name().toString().toLower();
                    if (lower == QLatin1String("id") || lower == QLatin1String("boundingbox") ||
                        lower == QLatin1String("z") || lower == QLatin1String("rotationangle") ||
                        lower == QLatin1String("color") || lower == QLatin1String("bgcolor")) {
                        continue;
                    }
                    if (primaryNative && lower == chosenAttrLower) continue;
                } else {
                    const std::string pref = a.prefix().toString().toStdString();
                    const std::string uri = a.namespaceUri().toString().toStdString();
                    if (!pref.empty() && !uri.empty()) {
                        bool exists = false;
                        for (const auto& [ep, eu] : activeEmbeddedBlob->preservedCdxmlNamespaces) {
                            if (ep == pref) { exists = true; break; }
                        }
                        if (!exists) activeEmbeddedBlob->preservedCdxmlNamespaces.emplace_back(pref, uri);
                    }
                }
                activeEmbeddedBlob->preservedCdxmlRawAttrs.emplace_back(
                    qName.toStdString(), a.value().toString().toStdString());
            }
            // Carry ALL in-scope prefixed namespaces when preserved attributes exist so QName values
            // (e.g. xsi:type="v:Diagram") keep their prefix bindings across save/reopen.
            if (!activeEmbeddedBlob->preservedCdxmlRawAttrs.empty()) {
                std::vector<std::pair<std::string, std::string>> effectiveNs;
                for (const auto& frame : nsStack) {
                    for (const auto& [prefQ, uriQ] : frame) {
                        if (prefQ.isEmpty() || uriQ.isEmpty()) continue;
                        const std::string p = prefQ.toStdString();
                        const std::string u = uriQ.toStdString();
                        bool updated = false;
                        for (auto& existing : effectiveNs) {
                            if (existing.first == p) { existing.second = u; updated = true; break; }
                        }
                        if (!updated) effectiveNs.emplace_back(p, u);
                    }
                }
                for (const auto& [p, u] : effectiveNs) {
                    bool exists = false;
                    for (const auto& [ep, eu] : activeEmbeddedBlob->preservedCdxmlNamespaces) {
                        if (ep == p) { exists = true; break; }
                    }
                    if (!exists) activeEmbeddedBlob->preservedCdxmlNamespaces.emplace_back(p, u);
                }
            }

            if (!hasBox && activeEmbeddedBlob->pixelWidth > 0 && activeEmbeddedBlob->pixelHeight > 0) {
                const float wPt = std::clamp(float(activeEmbeddedBlob->pixelWidth) * 0.75f, 16.0f, 360.0f);
                const float aspect = float(activeEmbeddedBlob->pixelHeight) / float(std::max(1u, activeEmbeddedBlob->pixelWidth));
                activeEmbeddedAnn.rect = {72.0f, 72.0f, 72.0f + wPt, 72.0f + std::max(8.0f, wPt * aspect)};
            }
            inEmbeddedObject = true;
        }
    }

    if (!sawCdxmlRoot || xml.hasError()) {
        return false; // Leave existing document 100% untouched on invalid/corrupt input!
    }

    // Collect atom XML IDs with explicit custom labels from validated v==1 JChemDraftExtensionV1 payloads
    // so isolated custom-labeled atoms stay atoms on round-trip without bypassing highlight-only or invalid tags!
    std::unordered_set<uint32_t> extAtomXmlIds;
    for (const QString& payload : extensionPayloadsV1) {
        QJsonParseError perr;
        QJsonDocument extDoc = QJsonDocument::fromJson(payload.toUtf8(), &perr);
        if (perr.error != QJsonParseError::NoError || !extDoc.isObject()) continue;
        QJsonObject root = extDoc.object();
        if (root.value("v").toInt(0) != 1) continue;
        QJsonObject ao = root.value("atoms").toObject();
        for (auto it = ao.begin(); it != ao.end(); ++it) {
            if (it.value().isObject() && it.value().toObject().contains("lbl")) {
                extAtomXmlIds.insert(it.key().toUInt());
            }
        }
    }

    // Read native node labels verbatim and interpret rich text runs for external CDXML labels.
    for (NodeRecord& rec : nodeRecords) {
        Atom* ma = tmpGraph.findAtomMutable(rec.atomId);
        if (!ma) continue;
        if (rec.explicitHydrogens.has_value()) {
            ma->explicitHydrogens = rec.explicitHydrogens;
        }
        if (!rec.hasLabel) continue;
        const QString plain = cdxPlainText(rec.label.runs).trimmed();
        if (ownFile || extAtomXmlIds.count(rec.xmlId)) {
            if (!plain.isEmpty()) ma->customLabel = plain.toStdString();
            continue;
        }
        if (plain.isEmpty()) continue;
        const bool isolated = rec.fragSerial != 0 && fragNodeCount[rec.fragSerial] == 1 && fragBondCount[rec.fragSerial] == 0;
        const bool labelOnly = cdxIsLabelOnlyNodeType(rec.nodeType);
        QString chargeSuffix;
        if (rec.charge != 0 && !plain.endsWith('+') && !plain.endsWith('-') && !plain.endsWith(QChar(0x2212))) {
            const int mag = std::abs(rec.charge);
            chargeSuffix = QStringLiteral("<sup>") + (mag > 1 ? QString::number(mag) : QString()) +
                           (rec.charge > 0 ? QStringLiteral("+") : QString(QChar(0x2212))) + QStringLiteral("</sup>");
        }
        if (isolated && labelOnly && !(rec.hasChildFragment && rec.nodeType == QLatin1String("Nickname"))) {
            // An isolated label-only node (e.g. NodeType="Fragment" reagent text such as K2CO3 or BTI)
            // becomes a caption, whereas a fragment-backed Nickname preserves its chemical Atom identity!
            emitCaptionsFromText(rec.label, chargeSuffix, labelFontId, tmpStyle.fontSizePt);
            tmpGraph.removeAtom(rec.atomId);
            cdxmlNodeToAtom.erase(rec.xmlId);
            continue;
        }
        QString markup = cdxRunsToMarkup(rec.label.runs, fontTable, false, false, false).trimmed();
        const float runSize = rec.label.runs.empty() ? 0.0f : rec.label.runs.front().size;
        if (runSize > 0.1f && std::abs(runSize - tmpStyle.fontSizePt) > 0.05f) ma->customFontSizePt = runSize;
        if (!rec.label.runs.empty()) {
            if (auto ink = lookupInkColor(rec.label.runs.front().color)) ma->customColor = *ink;
        }
        const bool allowCarbonStandard = (ma->explicitHydrogens.has_value() || (isolated && ma->isotope > 0));
        if (cdxIsStandardHeteroLabel(plain, ma->atomicNumber, ma->isotope, allowCarbonStandard)) {
            continue; // Standard heteroatom/isotope/explicit-H carbon label (e.g. OH2/15NH/13CH4/BrH); NumHydrogens lives on ma->explicitHydrogens!
        }
        if (isolated) {
            // Keep an isolated non-standard chemical label as an atom and align it to the recorded text position.
            ma->customLabel = (markup + chargeSuffix).toStdString();
            const float fs = ma->customFontSizePt > 0.1f ? ma->customFontSizePt : tmpStyle.fontSizePt;
            if (rec.label.hasBB) ma->pos.x = rec.label.bb.center().x;
            if (rec.label.hasP) ma->pos.y = rec.label.p.y - fs * 0.35f;
            continue;
        }
        if (labelOnly) {
            ma->customLabel = markup.toStdString();
            ma->ignoreValenceWarning = true;
            continue;
        }
        ma->customLabel = markup.toStdString();
    }
    // Convert visible per-atom tags such as (R) and (S) to captions at their recorded positions.
    for (const NodeRecord& rec : nodeRecords) {
        for (const CdxText& tag : rec.objectTags) {
            emitCaptionsFromText(tag, QString(), captionFontId, 0.0f);
        }
    }

    // Pair separate, single-sided CDXML bracket graphics.
    for (size_t i = 0; i < singleBrackets.size(); ++i) {
        SingleBracket& L = singleBrackets[i];
        if (L.used) continue;
        auto lipDir = [](const SingleBracket& s) {
            Vec2 d = s.b - s.a;
            return Vec2{-d.y, d.x}; // lips point to this side of the bracket line
        };
        const bool vertical = std::abs(L.b.x - L.a.x) < std::abs(L.b.y - L.a.y);
        float lo1 = vertical ? std::min(L.a.y, L.b.y) : std::min(L.a.x, L.b.x);
        float hi1 = vertical ? std::max(L.a.y, L.b.y) : std::max(L.a.x, L.b.x);
        int bestJ = -1;
        float bestScore = 1e9f;
        for (size_t j = 0; j < singleBrackets.size(); ++j) {
            if (j == i || singleBrackets[j].used) continue;
            const SingleBracket& R = singleBrackets[j];
            const bool vR = std::abs(R.b.x - R.a.x) < std::abs(R.b.y - R.a.y);
            if (vR != vertical) continue;
            float lo2 = vertical ? std::min(R.a.y, R.b.y) : std::min(R.a.x, R.b.x);
            float hi2 = vertical ? std::max(R.a.y, R.b.y) : std::max(R.a.x, R.b.x);
            float overlap = std::min(hi1, hi2) - std::max(lo1, lo2);
            float span = std::max(hi1 - lo1, hi2 - lo2);
            if (span < 1.0f || overlap < 0.7f * span) continue;
            // The two sides must face each other
            Vec2 lipL = lipDir(L), lipR = lipDir(R);
            Vec2 lr = (R.a + R.b) * 0.5f - (L.a + L.b) * 0.5f;
            if (lipL.dot(lr) <= 0.0f || lipR.dot(lr) >= 0.0f) continue;
            float score = std::abs(lo1 - lo2) + std::abs(hi1 - hi2);
            if (score < bestScore) { bestScore = score; bestJ = int(j); }
        }
        if (bestJ < 0) continue;
        SingleBracket& R = singleBrackets[size_t(bestJ)];
        L.used = R.used = true;
        BracketAnnotation br;
        br.rect = {std::min({L.a.x, L.b.x, R.a.x, R.b.x}), std::min({L.a.y, L.b.y, R.a.y, R.b.y}),
                   std::max({L.a.x, L.b.x, R.a.x, R.b.x}), std::max({L.a.y, L.b.y, R.a.y, R.b.y})};
        if (L.type.contains(QLatin1String("Curly"))) br.style = BracketStyle::Curly;
        else if (L.type.contains(QLatin1String("Round"))) br.style = BracketStyle::Round;
        else br.style = BracketStyle::Square;
        br.lineWidthPt = L.lineWidth > 0.0f ? L.lineWidth : tmpStyle.lineWidthPt;
        if (L.color) br.color = *L.color;
        tmpGraph.addBracket(br);
    }
    for (const SingleBracket& s : singleBrackets) {
        if (s.used) continue;
        // Lone bracket side: draw it as an open polyline with lips
        Vec2 d = s.b - s.a;
        float len = d.length();
        if (len < 0.5f) continue;
        Vec2 lip = Vec2{-d.y, d.x} / len * std::clamp(len * 0.06f, 2.5f, 10.0f);
        PenCurve cv;
        cv.smoothSpline = false;
        cv.anchors = {s.a + lip, s.a, s.b, s.b + lip};
        cv.lineWidthPt = s.lineWidth > 0.0f ? s.lineWidth : tmpStyle.lineWidthPt;
        if (s.color) cv.color = *s.color;
        tmpGraph.addCurve(cv);
    }

    // Second pass: resolve MultiAttachment / VariableAttachment host IDs, deferred bonds & caption owners cleanly!
    for (const auto& dna : deferredAttachments) {
        if (Atom* ma = tmpGraph.findAtomMutable(dna.atomId)) {
            for (uint32_t rawHid : dna.rawHostXmlIds) {
                if (cdxmlNodeToAtom.count(rawHid)) ma->attachmentAtomIds.push_back(cdxmlNodeToAtom[rawHid]);
            }
        }
    }
    tmpGraph.syncMultiAttachmentNodes();

    if (!deferredRepresentCharges.empty()) {
        std::unordered_map<uint32_t, int> repChargeSum;
        for (const auto& [xmlId, qd] : deferredRepresentCharges) {
            repChargeSum[xmlId] += qd;
        }
        for (const auto& [xmlId, qSum] : repChargeSum) {
            auto it = cdxmlNodeToAtom.find(xmlId);
            if (it == cdxmlNodeToAtom.end()) continue;
            if (Atom* ma = tmpGraph.findAtomMutable(it->second); ma && ma->charge == 0) {
                ma->charge = static_cast<int8_t>(std::clamp(qSum, -4, 4));
            }
        }
    }
    for (const auto& [symId, targetXmlId] : deferredRepresentRadicals) {
        auto it = cdxmlNodeToAtom.find(targetXmlId);
        if (it == cdxmlNodeToAtom.end()) continue;
        const Atom* hostA = tmpGraph.findAtom(it->second);
        ChemSymbolAnnotation* ms = tmpGraph.findSymbolMutable(symId);
        if (hostA && ms) {
            ms->attachedAtomId = hostA->id;
            ms->offsetFromAtom = ms->pos - hostA->pos;
        }
    }

    for (const auto& db : deferredBonds) {
        if (!cdxmlNodeToAtom.count(db.bNode) || !cdxmlNodeToAtom.count(db.eNode)) continue;
        uint32_t nbid = tmpGraph.addBond(cdxmlNodeToAtom[db.bNode], cdxmlNodeToAtom[db.eNode], db.ord, db.st);
        if (Bond* mb = tmpGraph.findBondMutable(nbid)) {
            mb->doubleAlign = db.align;
            mb->customLineWidthPt = db.lw;
            mb->customColor = db.col;
            mb->highlightColor = db.hl;
            mb->stereoLabel = db.legacyCip;
            mb->hideAutoStereo = db.hideStereo;
            mb->zLayer = db.zLayer;
        }
        if (db.xmlId != 0) cdxmlBondToBond[db.xmlId] = nbid;
    }

    // Walk the basis bonds in a ColoredMolecularArea to obtain the ordered atom cycle for RingFill.
    if (!coloredAreas.empty() && !ownFile) {
        std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>> bondEnds; // bond xml id -> atom ids
        for (const auto& db : deferredBonds) {
            auto ib = cdxmlNodeToAtom.find(db.bNode);
            auto ie = cdxmlNodeToAtom.find(db.eNode);
            if (db.xmlId != 0 && ib != cdxmlNodeToAtom.end() && ie != cdxmlNodeToAtom.end()) bondEnds[db.xmlId] = {ib->second, ie->second};
        }
        for (const auto& ca : coloredAreas) {
            std::unordered_map<uint32_t, std::vector<uint32_t>> adj;
            for (uint32_t bx : ca.bondXmlIds) {
                auto it = bondEnds.find(bx);
                if (it == bondEnds.end()) continue;
                adj[it->second.first].push_back(it->second.second);
                adj[it->second.second].push_back(it->second.first);
            }
            if (adj.size() < 3) continue;
            std::vector<uint32_t> cycle;
            bool simpleCycle = true;
            for (const auto& [aid, nb] : adj) if (nb.size() != 2) { simpleCycle = false; break; }
            if (simpleCycle) {
                uint32_t start = adj.begin()->first, prev = 0, cur = start;
                do {
                    cycle.push_back(cur);
                    const auto& nb = adj[cur];
                    uint32_t next = (nb[0] != prev) ? nb[0] : nb[1];
                    prev = cur;
                    cur = next;
                } while (cur != start && cycle.size() <= adj.size());
                if (cycle.size() != adj.size()) simpleCycle = false;
            }
            if (!simpleCycle) {
                // Fused / open area: order the atoms by angle around their centroid
                cycle.clear();
                Vec2 c{0.0f, 0.0f};
                for (const auto& [aid, nb] : adj) {
                    (void)nb;
                    if (const Atom* a = tmpGraph.findAtom(aid)) { cycle.push_back(aid); c += a->pos; }
                }
                if (cycle.size() < 3) continue;
                c = c / float(cycle.size());
                std::sort(cycle.begin(), cycle.end(), [&](uint32_t x, uint32_t y) {
                    const Vec2 px = tmpGraph.findAtom(x)->pos - c, py = tmpGraph.findAtom(y)->pos - c;
                    return std::atan2(px.y, px.x) < std::atan2(py.y, py.x);
                });
            }
            tmpGraph.setOrUpdateRingFill(cycle, ca.color, FillStyle::Solid);
        }
    }

    for (auto& dc : deferredCaptions) {
        if (dc.removed) continue;
        if (dc.cap.ownerKind == CaptionOwnerKind::StereoAtom) {
            if (cdxmlNodeToAtom.count(dc.rawOwnerXmlId)) dc.cap.ownerId = cdxmlNodeToAtom[dc.rawOwnerXmlId];
            else { dc.cap.ownerKind = CaptionOwnerKind::None; dc.cap.ownerId = 0; }
        } else if (dc.cap.ownerKind == CaptionOwnerKind::StereoBond) {
            if (cdxmlBondToBond.count(dc.rawOwnerXmlId)) dc.cap.ownerId = cdxmlBondToBond[dc.rawOwnerXmlId];
            else { dc.cap.ownerKind = CaptionOwnerKind::None; dc.cap.ownerId = 0; }
        } else if (dc.cap.ownerKind == CaptionOwnerKind::ArrowAbove || dc.cap.ownerKind == CaptionOwnerKind::ArrowBelow) {
            if (cdxmlArrowToArrow.count(dc.rawOwnerXmlId)) dc.cap.ownerId = cdxmlArrowToArrow[dc.rawOwnerXmlId];
            else { dc.cap.ownerKind = CaptionOwnerKind::None; dc.cap.ownerId = 0; }
        }
        uint32_t ncid = tmpGraph.addCaption(dc.cap);
        if (dc.xmlId != 0) idMaps.captionToCaption[dc.xmlId] = ncid;
    }

    // Reconcile SupersededBy arrow hints in ONE unified post-parse pass (100% element-order independent!),
    // while NEVER letting a stale parallel-shaft legacy graphic revert an edited single-shaft modern <arrow>!
    for (const auto& [targetXmlId, legacyType] : supersededArrowType) {
        if (nonLinearArrowXmlIds.count(targetXmlId)) continue;
        auto it = cdxmlArrowToArrow.find(targetXmlId);
        if (it == cdxmlArrowToArrow.end()) continue;
        const bool modernHasParallelShafts = parallelShaftArrowXmlIds.count(targetXmlId) > 0;
        if (ReactionArrow* ar = tmpGraph.findArrowMutable(it->second)) {
            if (legacyType == QLatin1String("RetroSynthetic") && modernHasParallelShafts) {
                ar->kind = ArrowKind::Retrosynthetic;
                ReactionArrow::syncTipsFromKind(*ar);
            } else if (legacyType == QLatin1String("Hollow") && modernHasParallelShafts) {
                ar->kind = ArrowKind::HollowBlock;
                ReactionArrow::syncTipsFromKind(*ar);
            } else if (legacyType == QLatin1String("Equilibrium") && modernHasParallelShafts) {
                ar->kind = ArrowKind::Equilibrium;
                ReactionArrow::syncTipsFromKind(*ar);
            } else if (legacyType == QLatin1String("Resonance") && !modernHasParallelShafts &&
                       ar->startTip != ArrowTipStyle::None && ar->endTip != ArrowTipStyle::None) {
                ar->kind = ArrowKind::Resonance;
                ReactionArrow::syncTipsFromKind(*ar);
            }
        }
    }

    // Apply per-object lossless JChemDraftExtensionV1 metadata across all pages/root and decoded Stoichiometry Tables
    idMaps.nodeToAtom = cdxmlNodeToAtom;
    idMaps.bondToBond = cdxmlBondToBond;
    idMaps.arrowToArrow = cdxmlArrowToArrow;
    for (const QString& payload : extensionPayloadsV1) {
        applyCdxmlExtensionPayloadV1(payload, tmpGraph, idMaps);
    }
    for (auto& stoichEntry : decodedStoichTables) {
        resolveDecodedStoichiometryTableRefs(stoichEntry, idMaps);
        tmpGraph.addStoichiometryTable(stoichEntry.table);
    }

    // Upgrade any legacy `XdcCIP` attributes on atoms/bonds into first-class linked stereo captions!
    std::vector<std::pair<uint32_t, std::string>> legacyAtomCips;
    for (const auto& a : tmpGraph.atoms()) {
        if (!a.stereoLabel.empty() && !a.hideAutoStereo && !tmpGraph.findStereoCaptionForAtom(a.id)) {
            legacyAtomCips.emplace_back(a.id, a.stereoLabel);
        }
    }
    for (const auto& [aid, cip] : legacyAtomCips) {
        tmpGraph.setAtomStereoCaption(aid, cip, tmpStyle.fontSizePt);
        if (Atom* ma = tmpGraph.findAtomMutable(aid)) ma->stereoLabel.clear();
    }
    std::vector<std::pair<uint32_t, std::string>> legacyBondCips;
    for (const auto& b : tmpGraph.bonds()) {
        if (!b.stereoLabel.empty() && !b.hideAutoStereo && !tmpGraph.findStereoCaptionForBond(b.id)) {
            legacyBondCips.emplace_back(b.id, b.stereoLabel);
        }
    }
    for (const auto& [bid, cip] : legacyBondCips) {
        tmpGraph.setBondStereoCaption(bid, cip, tmpStyle.fontSizePt);
        if (Bond* mb = tmpGraph.findBondMutable(bid)) mb->stereoLabel.clear();
    }

    // Run external-CDXML normalization ONLY on genuine third-party documents (never on JChemDraft's own files!)
    const bool pureExternalCdxml = (!ownFile && !createdByJChemDraft && extensionPayloadsV1.empty());
    if (pureExternalCdxml) {
        // 0. Reconcile external nodes that store BOTH native <n Charge="q"> AND a nearby unrepresented
        //    <graphic SymbolType="CirclePlus|CircleMinus"> of matching charge `q` BEFORE resolver accumulation
        //    so the graphic binds cleanly to its host atom instead of bouncing onto a neighbor!
        if (!tmpGraph.symbols().empty()) {
            for (const auto& s : tmpGraph.symbols()) {
                if (s.attachedAtomId != 0) continue;
                const int qd = chemSymbolFormalChargeDelta(s.kind);
                if (qd == 0) continue;
                uint32_t matchAid = 0;
                float bestD = 18.0f;
                for (const auto& a : tmpGraph.atoms()) {
                    if (a.nodeKind != SpecialNodeKind::StandardAtom || a.atomicNumber == 0) continue;
                    if (int(a.charge) == qd && a.customLabel.empty()) {
                        const float d = distance(s.pos, a.pos);
                        if (d < bestD) { bestD = d; matchAid = a.id; }
                    }
                }
                if (matchAid != 0) {
                    if (Atom* ma = tmpGraph.findAtomMutable(matchAid)) ma->charge = 0;
                }
            }
        }

        // 1. Disambiguate unrepresented plain CDXML SymbolType="Plus" reaction separators (e.g. "A + B -> C")
        //    from genuine atom formal charges using scale-aware component bounds and opposite-side detection!
        if (!uncircledPlusSymbolIds.empty()) {
            const auto comps = tmpGraph.allConnectedComponents();
            std::vector<Rect2D> compBoxes(comps.size(), {1e9f, 1e9f, -1e9f, -1e9f});
            float medBond = 14.4f;
            {
                std::vector<float> bls;
                for (const auto& b : tmpGraph.bonds()) {
                    const Atom* a0 = tmpGraph.findAtom(b.atomA);
                    const Atom* a1 = tmpGraph.findAtom(b.atomB);
                    if (a0 && a1) {
                        const float d = distance(a0->pos, a1->pos);
                        if (d > 2.0f && d < 120.0f) bls.push_back(d);
                    }
                }
                if (!bls.empty()) { std::sort(bls.begin(), bls.end()); medBond = std::clamp(bls[bls.size() / 2], 8.0f, 48.0f); }
            }
            for (size_t ci = 0; ci < comps.size(); ++ci) {
                for (uint32_t aid : comps[ci].atomIds) {
                    if (const Atom* a = tmpGraph.findAtom(aid)) compBoxes[ci].include(a->pos);
                }
            }
            const float sepRadius = std::max(26.0f, medBond * 1.95f);
            for (uint32_t psid : uncircledPlusSymbolIds) {
                const ChemSymbolAnnotation* ps = tmpGraph.findSymbol(psid);
                if (!ps || ps->attachedAtomId != 0) continue;
                int nearbyCompCount = 0;
                for (size_t ci = 0; ci < compBoxes.size(); ++ci) {
                    if (compBoxes[ci].expanded(sepRadius).contains(ps->pos)) {
                        ++nearbyCompCount;
                    }
                }
                const uint32_t hostId = tmpGraph.resolveSymbolHostAtomId(*ps);
                if (hostId == 0 || nearbyCompCount >= 2) {
                    TextCaption plusCap;
                    plusCap.text = "+";
                    plusCap.fontSizePt = std::max(8.0f, ps->sizePt);
                    plusCap.pos = {ps->pos.x - plusCap.fontSizePt * 0.30f, ps->pos.y + plusCap.fontSizePt * 0.34f};
                    plusCap.color = ps->color;
                    tmpGraph.addCaption(plusCap);
                    tmpGraph.removeSymbol(psid);
                }
            }
        }

        // 2. Clear redundant neutral-valence NumHydrogens="0" cached by external CDXML on multiple-bonded
        //    heteroatoms (e.g. C=O with NumHydrogens="0" and no explicit H text) so floating/attached ⊕
        //    protonates C=O -> C=[OH+] cleanly instead of freezing 0 H!
        std::unordered_set<uint32_t> labelMentionedH;
        for (const auto& rec : nodeRecords) {
            if (rec.hasLabel && cdxPlainText(rec.label.runs).contains(QLatin1Char('H'), Qt::CaseInsensitive)) {
                labelMentionedH.insert(rec.atomId);
            }
        }
        for (const auto& a : tmpGraph.atoms()) {
            if (a.nodeKind != SpecialNodeKind::StandardAtom || a.atomicNumber == 6 || a.atomicNumber <= 1) continue;
            if (!a.customLabel.empty() || !a.explicitHydrogens.has_value() || *a.explicitHydrogens != 0) continue;
            if (a.charge != 0 || labelMentionedH.count(a.id)) continue;
            if (tmpGraph.bondOrderSum(a.id) >= int(elementInfo(a.atomicNumber).defaultValence)) {
                if (Atom* ma = tmpGraph.findAtomMutable(a.id)) {
                    ma->explicitHydrogens.reset();
                }
            }
        }
    }

    outGraph = std::move(tmpGraph);
    outGraph.bumpRevision();
    if (inoutStyle) *inoutStyle = tmpStyle;
    if (inoutPages) *inoutPages = tmpPages;
    return true;
}

bool IoChemBridge::loadCdxml(const std::string& filePath, ChemGraph& outGraph, StyleSheet* inoutStyle, PageGrid* inoutPages) {
    QFile f(QString::fromStdString(filePath));
    if (!f.open(QIODevice::ReadOnly)) return false;
    QByteArray data = f.readAll();
    return readCdxmlString(data.toStdString(), outGraph, inoutStyle, inoutPages);
}

// ============================================================================
// Pure W3C SVG 1.1 Vector Paint Engine (broad slide and vector editor compatibility)
// Eliminates Qt's deprecated SVG Tiny 1.2 (`baseProfile="tiny"`) and viewBox bugs!
// ============================================================================
namespace {

class Svg11PaintEngine final : public QPaintEngine {
public:
    explicit Svg11PaintEngine(QByteArray* outBuf, float viewW, float viewH, float physicalScale = 1.0f)
        : QPaintEngine(QPaintEngine::PainterPaths | QPaintEngine::Antialiasing |
                       QPaintEngine::PaintOutsidePaintEvent | QPaintEngine::PrimitiveTransform |
                       QPaintEngine::ConstantOpacity | QPaintEngine::RadialGradientFill |
                       QPaintEngine::LinearGradientFill),
          outBuf_(outBuf), viewW_(viewW), viewH_(viewH), physicalScale_(std::max(0.1f, physicalScale)) {}

    bool begin(QPaintDevice*) override {
        outBuf_->clear();
        xml_.setDevice(nullptr);
        bufDev_.setBuffer(outBuf_);
        bufDev_.open(QIODevice::WriteOnly);
        xml_.setDevice(&bufDev_);
        xml_.setAutoFormatting(true);
        xml_.writeStartDocument("1.0");
        xml_.writeStartElement("svg");
        xml_.writeDefaultNamespace("http://www.w3.org/2000/svg");
        xml_.writeNamespace("http://www.w3.org/1999/xlink", "xlink");
        xml_.writeAttribute("version", "1.1");
        // Publication SVG file export uses physicalScale_ = 1.0f (exact 1:1 physical pt matching journal presets);
        // clipboard slide copy passes physicalScale_ = 2.4f for generous presentation size.
        xml_.writeAttribute("width", QString::number(viewW_ * physicalScale_, 'f', 2) + "pt");
        xml_.writeAttribute("height", QString::number(viewH_ * physicalScale_, 'f', 2) + "pt");
        xml_.writeAttribute("viewBox", QString("0 0 %1 %2").arg(viewW_, 0, 'f', 2).arg(viewH_, 0, 'f', 2));
        return true;
    }

    bool end() override {
        xml_.writeEndElement(); // svg
        xml_.writeEndDocument();
        bufDev_.close();
        return true;
    }

    Type type() const override { return QPaintEngine::SVG; }

    void updateState(const QPaintEngineState& st) override {
        const auto flags = st.state();
        if (flags & DirtyPen) pen_ = st.pen();
        if (flags & DirtyBrush) brush_ = st.brush();
        if (flags & DirtyTransform) xf_ = st.transform();
        if (flags & DirtyOpacity) opacity_ = st.opacity();
        if (flags & (DirtyClipEnabled | DirtyClipPath | DirtyClipRegion)) {
            clipEnabled_ = st.isClipEnabled();
            clipRectWorld_ = QRectF();
            activeClipId_.clear();
            if (clipEnabled_ && st.clipOperation() != Qt::NoClip) {
                QPainterPath cp = st.clipPath();
                if (cp.isEmpty() && !st.clipRegion().isEmpty()) cp.addRegion(st.clipRegion());
                if (!cp.isEmpty()) {
                    // Clip rect in SVG viewBox coordinates
                    clipRectWorld_ = cp.boundingRect();
                }
            }
        }
    }

    void drawPixmap(const QRectF& dst, const QPixmap& pm, const QRectF& sr) override {
        if (pm.isNull()) return;
        emitImage(dst, pm.toImage(), sr);
    }

    void drawImage(const QRectF& dst, const QImage& img, const QRectF& sr,
                   Qt::ImageConversionFlags = Qt::AutoColor) override {
        if (img.isNull()) return;
        emitImage(dst, img, sr);
    }

    void drawLines(const QLineF* lines, int lineCount) override {
        if (pen_.style() == Qt::NoPen || lineCount <= 0) return;
        const QString clipId = ensureActiveClipDef();
        for (int i = 0; i < lineCount; ++i) {
            QPointF a = xf_.map(lines[i].p1());
            QPointF b = xf_.map(lines[i].p2());
            xml_.writeStartElement("line");
            xml_.writeAttribute("x1", QString::number(a.x(), 'f', 3));
            xml_.writeAttribute("y1", QString::number(a.y(), 'f', 3));
            xml_.writeAttribute("x2", QString::number(b.x(), 'f', 3));
            xml_.writeAttribute("y2", QString::number(b.y(), 'f', 3));
            xml_.writeAttribute("fill", "none");
            if (!clipId.isEmpty()) xml_.writeAttribute("clip-path", QString("url(#%1)").arg(clipId));
            writeStrokeAttrs();
            xml_.writeEndElement();
        }
    }

    void drawPolygon(const QPointF* points, int pointCount, PolygonDrawMode mode) override {
        if (pointCount < 2) return;
        QPainterPath p;
        p.moveTo(points[0]);
        for (int i = 1; i < pointCount; ++i) p.lineTo(points[i]);
        if (mode != PolylineMode) p.closeSubpath();
        if (mode == WindingMode) p.setFillRule(Qt::WindingFill);
        emitPath(p, mode != PolylineMode);
    }

    void drawPath(const QPainterPath& path) override {
        emitPath(path, true);
    }

private:
    static QString hexRgb(const QColor& c) {
        return QString("#%1%2%3")
            .arg(c.red(),   2, 16, QChar('0'))
            .arg(c.green(), 2, 16, QChar('0'))
            .arg(c.blue(),  2, 16, QChar('0'));
    }

    void writeStrokeAttrs() {
        if (pen_.style() == Qt::NoPen || pen_.color().alphaF() <= 0.002) {
            xml_.writeAttribute("stroke", "none");
            return;
        }
        QColor sc = pen_.color();
        double lw = std::max(0.15, pen_.widthF());
        xml_.writeAttribute("stroke", hexRgb(sc));
        double sa = sc.alphaF() * opacity_;
        if (sa < 0.995) xml_.writeAttribute("stroke-opacity", QString::number(sa, 'f', 3));
        xml_.writeAttribute("stroke-width", QString::number(lw, 'f', 3));
        xml_.writeAttribute("stroke-linecap",
            pen_.capStyle() == Qt::FlatCap ? "butt" : (pen_.capStyle() == Qt::SquareCap ? "square" : "round"));
        xml_.writeAttribute("stroke-linejoin",
            pen_.joinStyle() == Qt::MiterJoin ? "miter" : (pen_.joinStyle() == Qt::BevelJoin ? "bevel" : "round"));
        if (pen_.style() == Qt::DashLine) {
            xml_.writeAttribute("stroke-dasharray", QString("%1,%2").arg(lw * 4.2, 0, 'f', 2).arg(lw * 2.8, 0, 'f', 2));
        } else if (pen_.style() == Qt::DotLine) {
            xml_.writeAttribute("stroke-dasharray", QString("%1,%2").arg(lw * 1.1, 0, 'f', 2).arg(lw * 2.4, 0, 'f', 2));
        }
    }

    QString ensureActiveClipDef() {
        if (!clipEnabled_ || clipRectWorld_.isEmpty()) return {};
        if (!activeClipId_.isEmpty()) return activeClipId_;
        activeClipId_ = QString("cp%1").arg(++clipCounter_);
        xml_.writeStartElement("defs");
        xml_.writeStartElement("clipPath");
        xml_.writeAttribute("id", activeClipId_);
        xml_.writeStartElement("rect");
        xml_.writeAttribute("x", QString::number(clipRectWorld_.left(), 'f', 3));
        xml_.writeAttribute("y", QString::number(clipRectWorld_.top(), 'f', 3));
        xml_.writeAttribute("width", QString::number(clipRectWorld_.width(), 'f', 3));
        xml_.writeAttribute("height", QString::number(clipRectWorld_.height(), 'f', 3));
        xml_.writeEndElement(); // rect
        xml_.writeEndElement(); // clipPath
        xml_.writeEndElement(); // defs
        return activeClipId_;
    }

    void emitImage(const QRectF& dst, const QImage& img, const QRectF& sr) {
        if (img.isNull() || dst.width() <= 0.0 || dst.height() <= 0.0) return;
        QImage srcImg = img;
        if (sr.isValid() && !sr.isEmpty()) {
            const QRect crop = sr.toAlignedRect().intersected(img.rect());
            if (!crop.isEmpty() && crop != img.rect()) {
                srcImg = img.copy(crop);
            }
        }
        if (srcImg.isNull()) return;
        QByteArray pngBytes;
        QBuffer pbuf(&pngBytes);
        pbuf.open(QIODevice::WriteOnly);
        if (!srcImg.save(&pbuf, "PNG") || pngBytes.isEmpty()) return;

        const QString clipId = ensureActiveClipDef();
        xml_.writeStartElement("image");
        xml_.writeAttribute("x", QString::number(dst.left(), 'f', 3));
        xml_.writeAttribute("y", QString::number(dst.top(), 'f', 3));
        xml_.writeAttribute("width", QString::number(dst.width(), 'f', 3));
        xml_.writeAttribute("height", QString::number(dst.height(), 'f', 3));
        xml_.writeAttribute("preserveAspectRatio", "none");
        if (!xf_.isIdentity()) {
            xml_.writeAttribute("transform",
                QString("matrix(%1 %2 %3 %4 %5 %6)")
                    .arg(xf_.m11(), 0, 'f', 5).arg(xf_.m12(), 0, 'f', 5)
                    .arg(xf_.m21(), 0, 'f', 5).arg(xf_.m22(), 0, 'f', 5)
                    .arg(xf_.dx(),  0, 'f', 3).arg(xf_.dy(),  0, 'f', 3));
        }
        if (opacity_ < 0.9999) {
            xml_.writeAttribute("opacity", QString::number(std::clamp(opacity_, 0.0, 1.0), 'f', 4));
        }
        if (!clipId.isEmpty()) {
            xml_.writeAttribute("clip-path", QString("url(#%1)").arg(clipId));
        }
        xml_.writeAttribute(QStringLiteral("http://www.w3.org/1999/xlink"),
                            QStringLiteral("href"),
                            QStringLiteral("data:image/png;base64,") + QString::fromLatin1(pngBytes.toBase64()));
        xml_.writeEndElement(); // image
    }

    void emitPath(const QPainterPath& rawPath, bool allowFill) {
        if (rawPath.isEmpty()) return;
        QPainterPath p = xf_.map(rawPath);
        QString clipId;
        if (clipEnabled_ && !clipRectWorld_.isEmpty()) {
            const QRectF br = p.boundingRect();
            if (!br.intersects(clipRectWorld_)) return;
            clipId = ensureActiveClipDef();
            // Geometrically clip filled paths (e.g. outlined cell glyphs) so SVG path coordinates never overflow cell bounds!
            if (allowFill && pen_.style() == Qt::NoPen &&
                (br.left() < clipRectWorld_.left() || br.right() > clipRectWorld_.right() ||
                 br.top() < clipRectWorld_.top() || br.bottom() > clipRectWorld_.bottom())) {
                QPainterPath clipShape;
                clipShape.addRect(clipRectWorld_);
                p = p.intersected(clipShape);
                if (p.isEmpty()) return;
            }
        }
        QString d;
        d.reserve(p.elementCount() * 20);
        QPointF subStart{};
        bool hasSub = false;
        for (int i = 0; i < p.elementCount(); ++i) {
            QPainterPath::Element e = p.elementAt(i);
            if (e.isMoveTo()) {
                subStart = QPointF(e.x, e.y);
                hasSub = true;
                d += QString("M%1 %2 ").arg(e.x, 0, 'f', 3).arg(e.y, 0, 'f', 3);
            } else if (e.isLineTo()) {
                d += QString("L%1 %2 ").arg(e.x, 0, 'f', 3).arg(e.y, 0, 'f', 3);
                if (hasSub && std::hypot(e.x - subStart.x(), e.y - subStart.y()) < 1e-3) d += "Z ";
            } else if (e.isCurveTo() && i + 2 < p.elementCount()) {
                QPainterPath::Element c2 = p.elementAt(i + 1);
                QPainterPath::Element ep = p.elementAt(i + 2);
                d += QString("C%1 %2 %3 %4 %5 %6 ")
                    .arg(e.x, 0, 'f', 3).arg(e.y, 0, 'f', 3)
                    .arg(c2.x, 0, 'f', 3).arg(c2.y, 0, 'f', 3)
                    .arg(ep.x, 0, 'f', 3).arg(ep.y, 0, 'f', 3);
                if (hasSub && std::hypot(ep.x - subStart.x(), ep.y - subStart.y()) < 1e-3) d += "Z ";
                i += 2;
            }
        }
        d = d.trimmed();
        if (d.isEmpty()) return;

        QString gradId;
        if (allowFill && brush_.style() == Qt::RadialGradientPattern && brush_.gradient()) {
            const auto* rg = static_cast<const QRadialGradient*>(brush_.gradient());
            QPointF c = xf_.map(rg->center());
            QPointF f = xf_.map(rg->focalPoint());
            double rad = rg->radius() * std::hypot(xf_.m11(), xf_.m12());
            gradId = QString("rg%1").arg(++gradCounter_);
            xml_.writeStartElement("defs");
            xml_.writeStartElement("radialGradient");
            xml_.writeAttribute("id", gradId);
            xml_.writeAttribute("gradientUnits", "userSpaceOnUse");
            xml_.writeAttribute("cx", QString::number(c.x(), 'f', 3));
            xml_.writeAttribute("cy", QString::number(c.y(), 'f', 3));
            xml_.writeAttribute("r",  QString::number(rad, 'f', 3));
            xml_.writeAttribute("fx", QString::number(f.x(), 'f', 3));
            xml_.writeAttribute("fy", QString::number(f.y(), 'f', 3));
            for (const auto& stop : rg->stops()) {
                xml_.writeStartElement("stop");
                xml_.writeAttribute("offset", QString::number(stop.first * 100.0, 'f', 1) + "%");
                xml_.writeAttribute("stop-color", hexRgb(stop.second));
                if (stop.second.alphaF() < 0.995) {
                    xml_.writeAttribute("stop-opacity", QString::number(stop.second.alphaF(), 'f', 3));
                }
                xml_.writeEndElement();
            }
            xml_.writeEndElement(); // radialGradient
            xml_.writeEndElement(); // defs
        }

        xml_.writeStartElement("path");
        xml_.writeAttribute("d", d);
        if (!clipId.isEmpty()) xml_.writeAttribute("clip-path", QString("url(#%1)").arg(clipId));
        if (!gradId.isEmpty()) {
            xml_.writeAttribute("fill", QString("url(#%1)").arg(gradId));
            xml_.writeAttribute("fill-rule", p.fillRule() == Qt::OddEvenFill ? "evenodd" : "nonzero");
        } else if (allowFill && brush_.style() != Qt::NoBrush && brush_.color().alphaF() > 0.002) {
            QColor fc = brush_.color();
            xml_.writeAttribute("fill", hexRgb(fc));
            double fa = fc.alphaF() * opacity_;
            if (fa < 0.995) xml_.writeAttribute("fill-opacity", QString::number(fa, 'f', 3));
            xml_.writeAttribute("fill-rule", p.fillRule() == Qt::OddEvenFill ? "evenodd" : "nonzero");
        } else {
            xml_.writeAttribute("fill", "none");
        }
        writeStrokeAttrs();
        xml_.writeEndElement();
    }

    QByteArray* outBuf_ = nullptr;
    QBuffer bufDev_;
    QXmlStreamWriter xml_;
    float viewW_ = 100.0f;
    float viewH_ = 100.0f;
    float physicalScale_ = 1.0f;
    QPen pen_{Qt::NoPen};
    QBrush brush_{Qt::NoBrush};
    QTransform xf_;
    double opacity_ = 1.0;
    int gradCounter_ = 0;
    bool clipEnabled_ = false;
    QRectF clipRectWorld_{};
    QString activeClipId_;
    int clipCounter_ = 0;
};

class Svg11PaintDevice final : public QPaintDevice {
public:
    Svg11PaintDevice(QByteArray* outBuf, float w, float h, float physicalScale = 1.0f)
        : w_(std::max(1, int(std::ceil(w)))),
          h_(std::max(1, int(std::ceil(h)))),
          engine_(outBuf, w, h, physicalScale) {}

    QPaintEngine* paintEngine() const override { return &engine_; }

protected:
    int metric(PaintDeviceMetric m) const override {
        switch (m) {
            case PdmWidth: return w_;
            case PdmHeight: return h_;
            case PdmWidthMM: return std::max(1, int(std::round(w_ * 25.4 / 72.0)));
            case PdmHeightMM: return std::max(1, int(std::round(h_ * 25.4 / 72.0)));
            case PdmDpiX:
            case PdmDpiY:
            case PdmPhysicalDpiX:
            case PdmPhysicalDpiY: return 72;
            case PdmDevicePixelRatio: return 1;
            case PdmDevicePixelRatioScaled: return int(devicePixelRatioFScale());
            case PdmDepth: return 32;
            default: return QPaintDevice::metric(m);
        }
    }

private:
    int w_ = 100;
    int h_ = 100;
    mutable Svg11PaintEngine engine_;
};

} // namespace

void IoChemBridge::paintSceneToPainter(QPainter& painter,
                                       const ChemGraph& graph,
                                       const StyleSheet& style,
                                       Vec2 originOffsetPt,
                                       bool transparentBackground,
                                       bool outlineTextAsPaths,
                                       bool globalAutoSubscript,
                                       const VectorSceneSkipFilter& skip,
                                       int maxImageDecodeDimPx) {
    paintVectorScene(painter, graph, style, originOffsetPt, transparentBackground, outlineTextAsPaths,
                     globalAutoSubscript, skip, maxImageDecodeDimPx);
}

QByteArray IoChemBridge::renderToSvgBytes(const ChemGraph& graph, const StyleSheet& style, const Rect2D& boundsPt,
                                          bool autoFormulaSubscript, float physicalScale,
                                          const std::string& embeddedCdxml, int maxImageDecodeDimPx) {
    QByteArray svgBytes;
    float w = std::max(16.0f, boundsPt.width());
    float h = std::max(16.0f, boundsPt.height());

    Svg11PaintDevice svgDev(&svgBytes, w, h, physicalScale);
    QPainter painter;
    if (painter.begin(&svgDev)) {
        paintVectorScene(painter, graph, style, {boundsPt.minX, boundsPt.minY},
                         /*transparentBackground=*/true,
                         /*outlineTextAsPaths=*/true,
                         autoFormulaSubscript,
                         {},
                         maxImageDecodeDimPx);
        painter.end();
    }
    if (!embeddedCdxml.empty() && !svgBytes.isEmpty()) {
        svgBytes = ClipboardCodec::embedCdxmlInSvg(svgBytes, embeddedCdxml);
    }
    return svgBytes;
}

namespace {

struct HiDpiRenderPlan {
    int imgW = 64;
    int imgH = 64;
    float scale = 1.0f;
};

HiDpiRenderPlan planHiDpiRender(const Rect2D& boundsPt, int dpi, int minLongEdgePx, int maxLongEdgePx) {
    const int clampedDpi = std::clamp(dpi, 72, 2400);
    const int clampedMaxEdge = std::clamp(maxLongEdgePx, 64, 6000);
    const float bw = std::max(8.0f, boundsPt.width());
    const float bh = std::max(8.0f, boundsPt.height());
    const float maxSidePt = std::max(bw, bh);

    float scale = float(clampedDpi) / 72.0f;
    if (minLongEdgePx > 0) {
        const int effMinEdge = std::min(minLongEdgePx, clampedMaxEdge);
        const float minScale = float(effMinEdge) / maxSidePt;
        scale = std::max(scale, minScale);
    }
    const float maxAllowedScale = float(clampedMaxEdge) / maxSidePt;
    scale = std::min(scale, maxAllowedScale);

    constexpr int64_t kMaxPixelAreaInt = 16000000LL;
    const double areaAtScale = double(bw) * double(bh) * double(scale) * double(scale);
    if (areaAtScale > double(kMaxPixelAreaInt)) {
        scale = float(double(scale) * std::sqrt(double(kMaxPixelAreaInt) / areaAtScale));
    }

    int imgW = std::clamp(int(std::ceil(bw * scale)), 1, clampedMaxEdge);
    int imgH = std::clamp(int(std::ceil(bh * scale)), 1, clampedMaxEdge);
    // Guarantee minimum 64px on longest side only when it stays within clampedMaxEdge and 16 MP.
    if (std::max(imgW, imgH) < 64) {
        const double up = 64.0 / double(std::max(imgW, imgH));
        imgW = std::clamp(int(std::ceil(imgW * up)), 1, clampedMaxEdge);
        imgH = std::clamp(int(std::ceil(imgH * up)), 1, clampedMaxEdge);
        scale = float(std::min(double(imgW) / double(bw), double(imgH) / double(bh)));
    }

    // Enforce exact integer pixel-area cap (<= 16,000,000 pixels) after ceil rounding.
    if (int64_t(imgW) * int64_t(imgH) > kMaxPixelAreaInt) {
        const double shrink = std::sqrt(double(kMaxPixelAreaInt) / double(int64_t(imgW) * int64_t(imgH)));
        imgW = std::max(1, int(std::floor(double(imgW) * shrink)));
        imgH = std::max(1, int(std::floor(double(imgH) * shrink)));
        while (int64_t(imgW) * int64_t(imgH) > kMaxPixelAreaInt) {
            if (imgW >= imgH && imgW > 1) --imgW;
            else if (imgH > 1) --imgH;
            else break;
        }
        scale = float(std::min(double(imgW) / double(bw), double(imgH) / double(bh)));
    }
    return HiDpiRenderPlan{imgW, imgH, std::max(scale, 1e-4f)};
}

} // namespace

QSize IoChemBridge::computeHiDpiImageSize(const Rect2D& boundsPt, int dpi, int minLongEdgePx, int maxLongEdgePx) {
    const HiDpiRenderPlan p = planHiDpiRender(boundsPt, dpi, minLongEdgePx, maxLongEdgePx);
    return QSize(p.imgW, p.imgH);
}

QImage IoChemBridge::renderToHiDpiImage(const ChemGraph& graph, const StyleSheet& style, const Rect2D& boundsPt,
                                        int dpi, bool transparentBackground,
                                        bool autoFormulaSubscript, int minLongEdgePx,
                                        int maxLongEdgePx, Rect2D* outRenderBoundsPt,
                                        int maxImageDecodeDimPx) {
    const HiDpiRenderPlan plan = planHiDpiRender(boundsPt, dpi, minLongEdgePx, maxLongEdgePx);
    const int imgW = plan.imgW;
    const int imgH = plan.imgH;
    const float scale = plan.scale;

    if (outRenderBoundsPt) {
        outRenderBoundsPt->minX = boundsPt.minX;
        outRenderBoundsPt->minY = boundsPt.minY;
        outRenderBoundsPt->maxX = boundsPt.minX + float(double(imgW) / double(scale));
        outRenderBoundsPt->maxY = boundsPt.minY + float(double(imgH) / double(scale));
    }

    QImage img(imgW, imgH, QImage::Format_ARGB32_Premultiplied);
    // Set presentation physical DPI metadata so pasting into slides lands at a crisp, generous size
    // with high internal pixel density when enlarged.
    double effectiveDpi = double(scale) * 72.0 / 2.2;
    int presentationDpm = int(std::round(effectiveDpi * 39.3700787));
    img.setDotsPerMeterX(presentationDpm);
    img.setDotsPerMeterY(presentationDpm);
    img.fill(transparentBackground ? Qt::transparent : Qt::white);

    QPainter painter(&img);
    painter.scale(scale, scale);
    paintVectorScene(painter, graph, style, {boundsPt.minX, boundsPt.minY},
                     transparentBackground,
                     /*outlineTextAsPaths=*/true,
                     autoFormulaSubscript,
                     {},
                     maxImageDecodeDimPx);
    painter.end();
    return img;
}

bool IoChemBridge::exportSvg(const ChemGraph& graph, const StyleSheet& style, const PageGrid& pages,
                             const std::string& filePath, bool cropToContent, bool autoFormulaSubscript,
                             bool* outMetadataOmitted) {
    if (outMetadataOmitted) *outMetadataOmitted = false;
    const bool hasAnyContent = graph.hasAnyDrawableContent();
    Rect2D bounds = (cropToContent && hasAnyContent)
        ? graph.computeBounds(&style, autoFormulaSubscript)
        : pages.totalDocumentRect();
    std::string embeddedCdxml;
    if (hasAnyContent) {
        bool writeOk = false;
        std::string xml = writeCdxmlString(graph, style, pages, false, &writeOk);
        if (writeOk && !xml.empty() && xml.size() <= 8u * 1024u * 1024u) {
            embeddedCdxml = std::move(xml);
        } else if (outMetadataOmitted) {
            *outMetadataOmitted = true;
        }
    }
    QByteArray bytes = renderToSvgBytes(graph, style, bounds, autoFormulaSubscript, /*physicalScale=*/1.0f, embeddedCdxml);
    if (bytes.isEmpty()) return false;
    QSaveFile f(QString::fromStdString(filePath));
    if (!f.open(QIODevice::WriteOnly)) return false;
    if (f.write(bytes) != bytes.size()) return false;
    return f.commit();
}

bool IoChemBridge::exportRasterImage(const ChemGraph& graph, const StyleSheet& style, const std::string& filePath,
                                     const std::string& format, int dpi, bool transparentPng, bool autoFormulaSubscript,
                                     const PageGrid* pages) {
    Rect2D bounds = graph.computeBounds(&style, autoFormulaSubscript);
    bool isJpg = (format == "JPG" || format == "JPEG" || format == "jpg" || format == "jpeg");
    Rect2D renderedBounds = bounds;
    QImage img = renderToHiDpiImage(graph, style, bounds, dpi, isJpg ? false : transparentPng,
                                    autoFormulaSubscript, 3200, 6000, &renderedBounds);
    if (isJpg) {
        return img.save(QString::fromStdString(filePath), "JPG", 96);
    }
    QByteArray pngBytes;
    QBuffer buf(&pngBytes);
    if (!buf.open(QIODevice::WriteOnly) || !img.save(&buf, "PNG") || pngBytes.isEmpty()) {
        return false;
    }
    const bool hasChemContent = !graph.atoms().empty() || !graph.arrows().empty() || !graph.curves().empty() ||
                                !graph.boxes().empty() || !graph.brackets().empty() || !graph.captions().empty() ||
                                !graph.orbitals().empty() || !graph.tlcPlates().empty() ||
                                !graph.stoichiometryTables().empty() || !graph.symbols().empty();
    if (hasChemContent) {
        PageGrid defaultPages;
        const PageGrid& effPages = pages ? *pages : defaultPages;
        std::string xml = writeCdxmlString(graph, style, effPages);
        if (xml.size() <= 8u * 1024u * 1024u) {
            xml = ClipboardCodec::attachRenderRectHint(xml, renderedBounds);
            pngBytes = ClipboardCodec::embedCdxmlInPng(pngBytes, xml);
        }
    }
    QSaveFile f(QString::fromStdString(filePath));
    if (!f.open(QIODevice::WriteOnly)) return false;
    if (f.write(pngBytes) != pngBytes.size()) return false;
    return f.commit();
}

bool IoChemBridge::exportMultiPagePdf(const ChemGraph& graph,
                                      const StyleSheet& style,
                                      const PageGrid& pages,
                                      const std::string& filePath,
                                      bool autoFormulaSubscript) {
    const QString qPath = QString::fromStdString(filePath);
    const QFileInfo fi(qPath);
    const bool isSpecialDevice = fi.exists() && !fi.isFile();

    std::unique_ptr<QSaveFile> saveFile;
    std::unique_ptr<QFile> rawFile;
    QIODevice* outDev = nullptr;
    QFileDevice* fileDev = nullptr;
    if (isSpecialDevice) {
        rawFile = std::make_unique<QFile>(qPath);
        if (!rawFile->open(QIODevice::WriteOnly)) return false;
        outDev = rawFile.get();
        fileDev = rawFile.get();
    } else {
        saveFile = std::make_unique<QSaveFile>(qPath);
        if (!saveFile->open(QIODevice::WriteOnly)) return false;
        outDev = saveFile.get();
        fileDev = saveFile.get();
    }

    QPdfWriter pdf(outDev);
    pdf.setResolution(72);
    QPageSize ps = (pages.paperSize() == PaperSize::A4)
        ? QPageSize(QPageSize::A4)
        : QPageSize(QPageSize::Letter);
    QPageLayout::Orientation orient = (pages.orientation() == PageOrientation::Portrait)
        ? QPageLayout::Portrait
        : QPageLayout::Landscape;
    pdf.setPageLayout(QPageLayout(ps, orient, QMarginsF(0, 0, 0, 0), QPageLayout::Point));

    QPainter painter;
    if (!painter.begin(&pdf)) return false;

    bool firstPage = true;
    for (uint32_t r = 0; r < pages.rows(); ++r) {
        for (uint32_t c = 0; c < pages.cols(); ++c) {
            if (!firstPage && !pdf.newPage()) {
                painter.end();
                return false;
            }
            firstPage = false;
            Rect2D pr = pages.pageRect(r, c);
            painter.save();
            painter.setClipRect(QRectF(0.0, 0.0, pr.width(), pr.height()));
            paintVectorScene(painter, graph, style, {pr.minX, pr.minY}, false, false, autoFormulaSubscript);
            painter.restore();
            if (fileDev->error() != QFileDevice::NoError) {
                painter.end();
                return false;
            }
        }
    }
    if (!painter.end()) return false;
    if (!fileDev->flush() || fileDev->error() != QFileDevice::NoError) return false;
    if (saveFile) return saveFile->commit();
    rawFile->close();
    return rawFile->error() == QFileDevice::NoError;
}

namespace {

const QJsonObject& builtinTranscodedLibraryJson() {
    static const QJsonObject s_root = []() -> QJsonObject {
        SdfGlyphAtlas::ensureBundledFontsRegistered();
        QFile res(QStringLiteral(":/templates/builtin_templates_and_styles.jctz"));
        if (!res.open(QIODevice::ReadOnly)) return {};
        const QByteArray comp = res.readAll();
        if (comp.isEmpty()) return {};

        std::string raw(512 * 1024, '\0');
        z_stream zs{};
        zs.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(comp.constData()));
        zs.avail_in = static_cast<uInt>(comp.size());
        if (inflateInit(&zs) != Z_OK) return {};

        std::string out;
        int zrc = Z_OK;
        while (zrc == Z_OK) {
            zs.next_out = reinterpret_cast<Bytef*>(raw.data());
            zs.avail_out = static_cast<uInt>(raw.size());
            zrc = inflate(&zs, Z_NO_FLUSH);
            size_t have = raw.size() - zs.avail_out;
            if (have > 0) out.append(raw.data(), have);
            if (zrc == Z_STREAM_END) break;
            if (zrc != Z_OK) {
                inflateEnd(&zs);
                return {};
            }
        }
        inflateEnd(&zs);
        QJsonDocument doc = QJsonDocument::fromJson(QByteArray::fromRawData(out.data(), static_cast<qsizetype>(out.size())));
        return doc.isObject() ? doc.object() : QJsonObject{};
    }();
    return s_root;
}

std::string friendlyTemplateCategoryName(const std::string& id) {
    static const std::unordered_map<std::string, const char*> kMap = {
        {"AminoAcids", "Amino Acids (氨基酸)"},
        {"Sugars", "Sugars (单糖与吡喃/呋喃糖)"},
        {"SugarsBase", "Sugar Bases (糖苷骨架)"},
        {"Polyoses", "Polyoses (寡糖与多糖)"},
        {"Nucleotides", "Nucleotides (核苷酸与碱基)"},
        {"Vitamins", "Vitamins (维生素)"},
        {"FunctionalGroups", "Functional Groups (常见官能团)"},
        {"RingsBenzene", "Benzene Rings (苯环与苯稠环)"},
        {"RingsInd-", "Indole & Heterocycles (吲哚与杂稠环)"},
        {"RingsFlu-", "Fluorene & Tricycles (芴与三环骨架)"},
        {"RingsCp-", "Cyclopentadienyl (环戊二烯类)"},
        {"RingsTropylium", "Tropylium & 7-Rings (䓬与七元环)"},
        {"PAH", "PAH (多环芳烃)"},
        {"Cycloalkanes", "Cycloalkanes (环烷烃)"},
        {"RingConformers", "Ring Conformers (椅式/船式环构象)"},
        {"RotationalConformations", "Rotational Conformers (纽曼/锯架构象)"},
        {"StereochemicalConfigurations", "Stereochemistry (立体构型模板)"},
        {"CyclicTerpenes", "Cyclic Terpenes (环状萜类天然产物)"},
        {"Polycycles", "Polycycles (桥环与多环体系)"},
        {"MetallocenesCovalent", "Metallocenes Covalent (共价茂金属)"},
        {"MetallocenesIonic", "Metallocenes Ionic (离子茂金属)"},
        {"Fullerenes", "Fullerenes (富勒烯 C60/C70)"},
        {"Diamondoids", "Diamondoids (金刚烷类)"},
        {"PlatonicSolids", "Platonic Solids (立方烷/柏拉图笼烃)"},
        {"OtherCages", "Cage Molecules (笼状分子)"}
    };
    auto it = kMap.find(id);
    return (it != kMap.end()) ? std::string(it->second) : id;
}

} // namespace

std::vector<BuiltinStylePreset> IoChemBridge::loadBuiltinJournalStyles() {
    std::vector<BuiltinStylePreset> out;
    const QJsonArray arr = builtinTranscodedLibraryJson().value(QLatin1String("styles")).toArray();
    out.reserve(size_t(arr.size()));
    for (const QJsonValue& val : arr) {
        const QJsonObject o = val.toObject();
        BuiltinStylePreset sp;
        sp.id = o.value(QLatin1String("id")).toString().toStdString();
        sp.displayName = o.value(QLatin1String("name")).toString().toStdString();
        if (sp.displayName.empty()) sp.displayName = sp.id;
        StyleSheet st = StyleSheet::fromPreset(JournalPreset::ACS_1996);
        st.name = sp.displayName;
        if (o.contains(QLatin1String("bonds_length"))) st.fixedBondLengthPt = float(o.value(QLatin1String("bonds_length")).toDouble(14.4));
        if (o.contains(QLatin1String("bonds_line_thickness"))) st.lineWidthPt = float(o.value(QLatin1String("bonds_line_thickness")).toDouble(0.6));
        if (o.contains(QLatin1String("bonds_bold_thickness"))) st.boldWidthPt = float(o.value(QLatin1String("bonds_bold_thickness")).toDouble(2.0));
        if (o.contains(QLatin1String("bonds_hash_spacing"))) st.hashSpacingPt = float(o.value(QLatin1String("bonds_hash_spacing")).toDouble(2.5));
        if (o.contains(QLatin1String("bonds_unsaturated_spacing_relative"))) st.bondSpacingRatio = float(o.value(QLatin1String("bonds_unsaturated_spacing_relative")).toDouble(0.18));
        if (o.contains(QLatin1String("atoms_label_buffer"))) st.atomMarginPt = float(o.value(QLatin1String("atoms_label_buffer")).toDouble(1.6));
        if (o.contains(QLatin1String("font_family"))) st.fontFamily = o.value(QLatin1String("font_family")).toString().toStdString();
        if (o.contains(QLatin1String("font_size"))) st.fontSizePt = float(o.value(QLatin1String("font_size")).toDouble(10.0));
        sp.style = st;
        out.push_back(std::move(sp));
    }
    return out;
}

std::vector<BuiltinTemplateCategory> IoChemBridge::loadBuiltinTemplateCategories(float targetBondLengthPt) {
    std::vector<BuiltinTemplateCategory> out;
    const QJsonArray cats = builtinTranscodedLibraryJson().value(QLatin1String("categories")).toArray();
    out.reserve(size_t(cats.size()));

    for (const QJsonValue& cv : cats) {
        const QJsonObject co = cv.toObject();
        BuiltinTemplateCategory cat;
        cat.id = co.value(QLatin1String("cat")).toString().toStdString();
        cat.displayName = friendlyTemplateCategoryName(cat.id);

        const QJsonArray items = co.value(QLatin1String("items")).toArray();
        cat.templates.reserve(size_t(items.size()));
        for (const QJsonValue& iv : items) {
            const QJsonObject io = iv.toObject();
            const QJsonArray aArr = io.value(QLatin1String("a")).toArray();
            const QJsonArray bArr = io.value(QLatin1String("b")).toArray();
            if (aArr.isEmpty()) continue;

            struct TplAtom { Vec2 pos; std::string lbl; int chg = 0; int mass = 0; };
            std::vector<TplAtom> rawAtoms;
            rawAtoms.reserve(size_t(aArr.size()));
            for (const QJsonValue& av : aArr) {
                const QJsonArray aa = av.toArray();
                if (aa.size() < 3) continue;
                TplAtom ta;
                ta.pos = {float(aa[0].toDouble()), float(aa[1].toDouble())};
                ta.lbl = aa[2].toString(QStringLiteral("C")).toStdString();
                if (aa.size() >= 4) ta.chg = aa[3].toInt(0);
                if (aa.size() >= 5) ta.mass = aa[4].toInt(0);
                rawAtoms.push_back(std::move(ta));
            }
            if (rawAtoms.empty()) continue;

            std::vector<float> lens;
            for (const QJsonValue& bv : bArr) {
                const QJsonArray ba = bv.toArray();
                if (ba.size() < 3) continue;
                int i1 = ba[0].toInt(-1), i2 = ba[1].toInt(-1);
                if (i1 >= 0 && i1 < int(rawAtoms.size()) && i2 >= 0 && i2 < int(rawAtoms.size())) {
                    float d = distance(rawAtoms[size_t(i1)].pos, rawAtoms[size_t(i2)].pos);
                    if (d > 1e-3f) lens.push_back(d);
                }
            }
            float medLen = 1.0f;
            if (!lens.empty()) {
                std::sort(lens.begin(), lens.end());
                medLen = lens[lens.size() / 2];
            }
            float scale = targetBondLengthPt / std::max(0.05f, medLen);

            Vec2 cent{0.0f, 0.0f};
            for (const auto& ra : rawAtoms) cent += ra.pos;
            cent = cent / float(rawAtoms.size());

            ChemGraph g;
            std::vector<uint32_t> atomIds(rawAtoms.size(), 0);
            for (size_t i = 0; i < rawAtoms.size(); ++i) {
                const auto& ra = rawAtoms[i];
                Vec2 p = (ra.pos - cent) * scale;
                uint8_t z = 6, iso = 0;
                bool pureElem = parseIsotopicOrElementSymbol(ra.lbl, z, iso);
                uint32_t aid = g.addAtom(p, pureElem ? z : 6);
                if (Atom* ma = g.findAtomMutable(aid)) {
                    ma->charge = static_cast<int8_t>(std::clamp(ra.chg, -4, 4));
                    if (ra.mass > 0 && ra.mass <= 255) ma->isotope = static_cast<uint8_t>(ra.mass);
                    else if (pureElem && iso > 0) ma->isotope = iso;
                    if (!pureElem && ra.lbl != "C") ma->customLabel = ra.lbl;
                }
                atomIds[i] = aid;
            }
            for (const QJsonValue& bv : bArr) {
                const QJsonArray ba = bv.toArray();
                if (ba.size() < 3) continue;
                int i1 = ba[0].toInt(-1), i2 = ba[1].toInt(-1);
                if (i1 < 0 || i1 >= int(atomIds.size()) || i2 < 0 || i2 >= int(atomIds.size())) continue;
                const QString bt = ba[2].toString();
                BondOrder ord = BondOrder::Single;
                BondStereo st = BondStereo::Plain;
                if (bt == QLatin1String("Double")) ord = BondOrder::Double;
                else if (bt == QLatin1String("Triple")) ord = BondOrder::Triple;
                else if (bt == QLatin1String("Protruding")) st = BondStereo::SolidWedge;
                else if (bt == QLatin1String("Recessed")) st = BondStereo::HashedWedge;
                else if (bt == QLatin1String("Bold Single")) st = BondStereo::Bold;
                else if (bt == QLatin1String("Wavy Wedge")) st = BondStereo::Wavy;
                else if (bt == QLatin1String("Dative") || bt == QLatin1String("Zero")) st = BondStereo::Dashed;
                g.addBond(atomIds[size_t(i1)], atomIds[size_t(i2)], ord, st);
            }
            QString nm = io.value(QLatin1String("n")).toString().trimmed();
            if (nm.isEmpty()) nm = QString("Template %1").arg(cat.templates.size() + 1);
            cat.templates.push_back({cat.id, nm.toStdString(), std::move(g)});
        }
        if (!cat.templates.empty()) out.push_back(std::move(cat));
    }
    return out;
}

bool IoChemBridge::parseChemDoodleCds(const std::string& cdsContent, StyleSheet& outStyle) {
    if (cdsContent.empty()) return false;
    QString qcontent = QString::fromUtf8(cdsContent.data(), static_cast<qsizetype>(cdsContent.size()));
    int xmlStart = qcontent.indexOf("<?xml");
    if (xmlStart < 0) xmlStart = qcontent.indexOf("<preferences");
    if (xmlStart < 0) return false;

    QString headerTitle = qcontent.left(xmlStart).trimmed();
    StyleSheet tmp = outStyle;
    if (!headerTitle.isEmpty()) tmp.name = headerTitle.toStdString();

    QXmlStreamReader xml(qcontent.mid(xmlStart));
    bool inDisplayFont = false;
    bool gotFirstFont = false;
    bool sawPrefs = false;

    while (!xml.atEnd()) {
        xml.readNext();
        if (xml.isEndElement() && xml.name() == QLatin1String("fonts")) {
            inDisplayFont = false;
            continue;
        }
        if (!xml.isStartElement()) continue;
        QString tag = xml.name().toString();
        auto attrs = xml.attributes();

        if (tag == "preferences") {
            sawPrefs = true;
        } else if (tag == "float") {
            QString key = attrs.value("name").toString();
            float val = attrs.value("value").toFloat();
            if (key == "bonds_length" && val > 2.0f) tmp.fixedBondLengthPt = val;
            else if (key == "bonds_line_thickness" && val > 0.05f) tmp.lineWidthPt = val;
            else if (key == "bonds_bold_thickness" && val > 0.1f) tmp.boldWidthPt = val;
            else if (key == "bonds_hash_spacing" && val > 0.2f) tmp.hashSpacingPt = val;
            else if (key == "bonds_unsaturated_spacing_relative" && val > 0.02f) tmp.bondSpacingRatio = val;
            else if (key == "atoms_label_buffer" && val >= 0.0f) tmp.atomMarginPt = val;
        } else if (tag == "fonts" && attrs.value("name") == QLatin1String("display_font")) {
            inDisplayFont = true;
        } else if (tag == "font" && inDisplayFont && !gotFirstFont) {
            QString fam = attrs.value("family").toString();
            float fsz = attrs.value("size").toFloat();
            if (!fam.isEmpty()) tmp.fontFamily = fam.toStdString();
            if (fsz > 3.0f) tmp.fontSizePt = fsz;
            gotFirstFont = true;
        }
    }
    if (!sawPrefs || xml.hasError()) return false;
    outStyle = tmp;
    return true;
}

namespace {

ChemGraph parseSingleIcxmlFragment(const QString& icxmlText, float targetBondLengthPt) {
    ChemGraph g;
    QXmlStreamReader xml(icxmlText);
    struct RawAtom {
        int xmlId = 0;
        Vec2 pos{};
        std::string label = "C";
        int charge = 0;
        int mass = 0;
    };
    struct RawBond {
        int a1 = 0;
        int a2 = 0;
        QString type;
    };
    std::vector<RawAtom> rawAtoms;
    std::vector<RawBond> rawBonds;

    auto stripPrefix = [](QString v) -> QString {
        int colon = v.indexOf(':');
        return (colon >= 0 && colon <= 3) ? v.mid(colon + 1) : v;
    };

    int activeRawAtomIdx = -1;
    while (!xml.atEnd()) {
        xml.readNext();
        if (xml.isEndElement() && xml.name() == QLatin1String("a")) {
            activeRawAtomIdx = -1;
            continue;
        }
        if (!xml.isStartElement()) continue;
        QString tag = xml.name().toString();
        auto attrs = xml.attributes();
        if (tag == "a") {
            RawAtom ra;
            ra.xmlId = stripPrefix(attrs.value("id").toString()).toInt();
            ra.label = stripPrefix(attrs.value("l").toString()).toStdString();
            if (ra.label.empty()) ra.label = "C";
            if (attrs.hasAttribute("at4")) ra.charge = stripPrefix(attrs.value("at4").toString()).toInt();
            if (attrs.hasAttribute("i17")) ra.mass = stripPrefix(attrs.value("i17").toString()).toInt();
            QString pStr = stripPrefix(attrs.value("p").toString());
            QStringList xyz = pStr.split(',');
            if (xyz.size() >= 2) {
                ra.pos = {xyz[0].toFloat(), xyz[1].toFloat()};
            }
            activeRawAtomIdx = int(rawAtoms.size());
            rawAtoms.push_back(std::move(ra));
        } else if (tag == "c" && activeRawAtomIdx >= 0 && activeRawAtomIdx < int(rawAtoms.size())) {
            // Read formal charge from the ICXML <c> child of an atom, e.g. <c m="f:-1.0"/> for O⁻.
            if (attrs.hasAttribute("m")) {
                rawAtoms[size_t(activeRawAtomIdx)].charge +=
                    int(std::round(stripPrefix(attrs.value("m").toString()).toFloat()));
            }
        } else if (tag == "b") {
            RawBond rb;
            rb.a1 = stripPrefix(attrs.value("a1").toString()).toInt();
            rb.a2 = stripPrefix(attrs.value("a2").toString()).toInt();
            rb.type = stripPrefix(attrs.value("t").toString());
            rawBonds.push_back(std::move(rb));
        }
    }
    if (rawAtoms.empty()) return g;

    std::unordered_map<int, size_t> idxByXml;
    for (size_t i = 0; i < rawAtoms.size(); ++i) idxByXml[rawAtoms[i].xmlId] = i;

    std::vector<float> lens;
    for (const auto& rb : rawBonds) {
        auto it1 = idxByXml.find(rb.a1), it2 = idxByXml.find(rb.a2);
        if (it1 == idxByXml.end() || it2 == idxByXml.end()) continue;
        float d = distance(rawAtoms[it1->second].pos, rawAtoms[it2->second].pos);
        if (d > 1e-3f) lens.push_back(d);
    }
    float medLen = 1.0f;
    if (!lens.empty()) {
        std::sort(lens.begin(), lens.end());
        medLen = lens[lens.size() / 2];
    }
    float scale = targetBondLengthPt / std::max(0.05f, medLen);

    Vec2 cent{0.0f, 0.0f};
    for (const auto& ra : rawAtoms) cent += ra.pos;
    cent = cent / float(rawAtoms.size());

    std::unordered_map<int, uint32_t> xmlToAtomId;
    for (const auto& ra : rawAtoms) {
        Vec2 p = (ra.pos - cent) * scale;
        uint8_t z = 6, iso = 0;
        bool pureElem = parseIsotopicOrElementSymbol(ra.label, z, iso);
        uint32_t aid = g.addAtom(p, pureElem ? z : 6);
        if (Atom* ma = g.findAtomMutable(aid)) {
            ma->charge = static_cast<int8_t>(std::clamp(ra.charge, -4, 4));
            if (ra.mass > 0 && ra.mass <= 255) ma->isotope = static_cast<uint8_t>(ra.mass);
            else if (pureElem && iso > 0) ma->isotope = iso;
            if (!pureElem && ra.label != "C") {
                ma->customLabel = ra.label;
            }
        }
        xmlToAtomId[ra.xmlId] = aid;
    }

    for (const auto& rb : rawBonds) {
        auto it1 = xmlToAtomId.find(rb.a1), it2 = xmlToAtomId.find(rb.a2);
        if (it1 == xmlToAtomId.end() || it2 == xmlToAtomId.end()) continue;
        BondOrder ord = BondOrder::Single;
        BondStereo st = BondStereo::Plain;
        if (rb.type == "Double") ord = BondOrder::Double;
        else if (rb.type == "Triple") ord = BondOrder::Triple;
        else if (rb.type == "Protruding") st = BondStereo::SolidWedge;
        else if (rb.type == "Recessed") st = BondStereo::HashedWedge;
        else if (rb.type == "Bold Single") st = BondStereo::Bold;
        else if (rb.type == "Wavy Wedge") st = BondStereo::Wavy;
        else if (rb.type == "Dative" || rb.type == "Zero") st = BondStereo::Dashed;
        g.addBond(it1->second, it2->second, ord, st);
    }
    return g;
}

} // namespace

std::vector<ChemDoodleTemplateEntry> IoChemBridge::parseChemDoodleCdtXml(const std::string& cdtContent,
                                                                         const std::string& categoryName,
                                                                         float targetBondLengthPt) {
    std::vector<ChemDoodleTemplateEntry> out;
    if (cdtContent.empty()) return out;

    QXmlStreamReader xml(QByteArray::fromStdString(cdtContent));
    bool inTemplate = false;
    QString innerDoc;
    QString rawName;

    while (!xml.atEnd()) {
        xml.readNext();
        if (xml.isStartElement()) {
            if (xml.name() == QLatin1String("template")) {
                inTemplate = true;
                innerDoc.clear();
                rawName.clear();
            } else if (inTemplate && xml.name() == QLatin1String("name")) {
                rawName = xml.readElementText();
            }
        } else if (xml.isCharacters() && inTemplate) {
            QString ch = xml.text().toString();
            if (ch.contains("<d ")) innerDoc += ch;
        } else if (xml.isEndElement() && xml.name() == QLatin1String("template") && inTemplate) {
            inTemplate = false;
            ChemGraph g = parseSingleIcxmlFragment(innerDoc, targetBondLengthPt);
            if (!g.atoms().empty()) {
                QString cleanName = rawName;
                cleanName.remove(QRegularExpression("<[^>]*>"));
                cleanName = cleanName.simplified();
                if (cleanName.isEmpty()) cleanName = QString("Template %1").arg(out.size() + 1);
                out.push_back({categoryName, cleanName.toStdString(), std::move(g)});
            }
        }
    }
    return out;
}

bool IoChemBridge::resolveIupacNameViaOpsin(const std::string& iupacName,
                                            std::string& outIsomericSmiles,
                                            std::string* outError,
                                            const std::string& /*opsinJarPath*/) {
    return IupacNomenclature::resolveNameToSmiles(iupacName, outIsomericSmiles, outError);
}

bool IoChemBridge::importSmilesOrIupacName(ChemGraph& graph,
                                           const std::string& smilesOrName,
                                           Vec2 targetCenterPt,
                                           float targetBondLengthPt,
                                           std::string* outError) {
    QString qin = QString::fromStdString(smilesOrName).trimmed();
    if (qin.isEmpty()) return false;
    const std::string input = qin.toStdString();

    auto looksLikeIupacName = [](const QString& s) -> bool {
        if (s.contains(' ')) return true;
        QString low = s.toLower();
        static const char* const kWords[] = {
            "acid", "ane", "ene", "yne", "yl", "ol", "one", "al", "amine", "amide", "oate", "nitrile",
            "benzene", "phenol", "pyridine", "indole", "furan", "pyrrole", "thiophene", "imidazole",
            "biphenyl", "bicyclo", "spiro", "cyclo", "ester", "ether", "ketone", "toluene", "aniline"
        };
        for (const char* w : kWords) {
            if (low.contains(QLatin1String(w))) return true;
        }
        return false;
    };

    if (looksLikeIupacName(qin)) {
        std::string iupacErr;
        if (IupacNomenclature::parseNameToGraph(graph, input, targetCenterPt, targetBondLengthPt, &iupacErr)) {
            return true;
        }
        std::string smiErr;
        if (importSmiles(graph, input, targetCenterPt, targetBondLengthPt, &smiErr)) {
            return true;
        }
        if (outError) *outError = iupacErr.empty() ? smiErr : iupacErr;
        return false;
    }

    std::string smiErr;
    if (importSmiles(graph, input, targetCenterPt, targetBondLengthPt, &smiErr)) {
        return true;
    }
    std::string iupacErr;
    if (IupacNomenclature::parseNameToGraph(graph, input, targetCenterPt, targetBondLengthPt, &iupacErr)) {
        return true;
    }
    if (outError) *outError = iupacErr.empty() ? smiErr : iupacErr;
    return false;
}

std::string IoChemBridge::generateIupacName(const ChemGraph& graph,
                                            const std::unordered_set<uint32_t>& subset,
                                            bool richItalicMarkup) {
    return IupacNomenclature::generateNameFromGraph(graph, subset, richItalicMarkup);
}

} // namespace xdc
