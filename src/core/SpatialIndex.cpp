// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "SpatialIndex.hpp"
#include "Stoichiometry.hpp"
#include <QCoreApplication>
#include <QFont>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QString>
#include <QTextCharFormat>
#include <QTextLayout>
#include <QTextOption>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <unordered_map>

namespace xdc {

namespace {

constexpr double kTextLayoutScale = 8.0;

struct RichSpanAttr {
    bool bold = false;
    bool italic = false;
    TextScriptMode script = TextScriptMode::Normal;
    bool operator==(const RichSpanAttr& o) const {
        return bold == o.bold && italic == o.italic && script == o.script;
    }
};

float fallbackGlyphAdvancePt(char32_t cp, float scalePt) {
    if (cp == U' ' || cp == U'\t') return 0.30f * scalePt;
    if (cp < 0x80) {
        if (cp >= U'0' && cp <= U'9') return 0.54f * scalePt;
        if (cp == U'i' || cp == U'l' || cp == U'I' || cp == U'!' || cp == U'.' || cp == U',' || cp == U':' || cp == U';') {
            return 0.28f * scalePt;
        }
        if (cp == U'W' || cp == U'M' || cp == U'm' || cp == U'w') return 0.80f * scalePt;
        return 0.56f * scalePt;
    }
    return (cp >= 0x2E80u) ? (1.02f * scalePt) : (0.65f * scalePt);
}

QFont makeLayoutFont(const QString& family, float fontSizePt, bool bold, bool italic) {
    QFont f(family.isEmpty() ? QStringLiteral("Arial") : family);
    f.setPixelSize(std::max(12, int(std::round(double(fontSizePt) * kTextLayoutScale))));
    f.setBold(bold);
    f.setItalic(italic);
    return f;
}

void buildStyledParagraph(const std::string& paraMarkup,
                          bool baseBold,
                          bool baseItalic,
                          TextScriptMode baseScript,
                          bool autoSub,
                          bool isAtomLabelWithCharge,
                          QString& outPlain,
                          std::vector<RichSpanAttr>& outUtf16Attrs) {
    outPlain.clear();
    outUtf16Attrs.clear();
    auto runs = parseChemRichTextLine(paraMarkup, baseBold, baseItalic, baseScript, autoSub);
    for (size_t ri = 0; ri < runs.size(); ++ri) {
        const auto& r = runs[ri];
        QString qstr = QString::fromUtf8(r.utf8Text.data(), static_cast<qsizetype>(r.utf8Text.size()));
        if (qstr.isEmpty()) continue;
        const QList<uint> ucs4 = qstr.toUcs4();
        for (qsizetype ci = 0; ci < ucs4.size(); ++ci) {
            char32_t cp = static_cast<char32_t>(ucs4[ci]);
            bool forceItalic = r.italic;
            if (cp == U'm' && ci + 2 < ucs4.size() && ucs4[ci + 1] == U'/' && ucs4[ci + 2] == U'z') forceItalic = true;
            if (cp == U'z' && ci >= 2 && ucs4[ci - 1] == U'/' && ucs4[ci - 2] == U'm') forceItalic = true;
            TextScriptMode sc = r.script;
            if (isAtomLabelWithCharge && sc == TextScriptMode::Normal &&
                ri + 1 == runs.size() && ci + 1 == ucs4.size() && (cp == U'+' || cp == U'-')) {
                sc = TextScriptMode::Superscript;
            }
            QString piece = QString::fromUcs4(&cp, 1);
            RichSpanAttr attr{r.bold, forceItalic, sc};
            outPlain += piece;
            for (qsizetype k = 0; k < piece.size(); ++k) outUtf16Attrs.push_back(attr);
        }
    }
}

void appendFallbackWrappedLines(const QString& plainPara,
                                const std::vector<RichSpanAttr>& attrs,
                                float fs,
                                float innerWrapPt,
                                bool wrapActive,
                                float startBaselineY,
                                float lineStepPt,
                                std::vector<CaptionLayoutLine>& outLines) {
    if (plainPara.isEmpty()) {
        CaptionLayoutLine emptyLn;
        emptyLn.baselineY = startBaselineY + float(outLines.size()) * lineStepPt;
        outLines.push_back(std::move(emptyLn));
        return;
    }
    struct CpUnit {
        qsizetype utf16Start = 0;
        qsizetype utf16Len = 1;
        char32_t cp = 0;
        RichSpanAttr attr{};
        float advPt = 0.0f;
    };
    std::vector<CpUnit> units;
    units.reserve(size_t(plainPara.size()));
    for (qsizetype i = 0; i < plainPara.size();) {
        qsizetype len = 1;
        char32_t cp = plainPara[i].unicode();
        if (plainPara[i].isHighSurrogate() && i + 1 < plainPara.size() && plainPara[i + 1].isLowSurrogate()) {
            cp = QChar::surrogateToUcs4(plainPara[i], plainPara[i + 1]);
            len = 2;
        }
        RichSpanAttr a = (size_t(i) < attrs.size()) ? attrs[size_t(i)] : RichSpanAttr{};
        float scPt = (a.script == TextScriptMode::Normal) ? fs : (fs * 0.72f);
        units.push_back({i, len, cp, a, fallbackGlyphAdvancePt(cp, scPt)});
        i += len;
    }

    size_t idx = 0;
    while (idx < units.size()) {
        size_t lineStart = idx;
        size_t lineEnd = idx;
        float curW = 0.0f;
        size_t lastBreakOpportunity = std::string::npos;
        if (!wrapActive) {
            lineEnd = units.size();
            for (size_t k = lineStart; k < lineEnd; ++k) curW += units[k].advPt;
        } else {
            while (lineEnd < units.size()) {
                float nextW = curW + units[lineEnd].advPt;
                if (lineEnd > lineStart && nextW > innerWrapPt + 1e-3f) break;
                curW = nextW;
                char32_t cp = units[lineEnd].cp;
                if (cp == U' ' || cp == U'\t' || cp == U'-' || cp == U'/' || cp >= 0x2E80u) {
                    lastBreakOpportunity = lineEnd + 1;
                }
                ++lineEnd;
            }
            if (lineEnd < units.size() && lastBreakOpportunity != std::string::npos && lastBreakOpportunity > lineStart) {
                lineEnd = lastBreakOpportunity;
            }
            if (lineEnd == lineStart) lineEnd = lineStart + 1;
        }
        size_t visEnd = lineEnd;
        if (wrapActive && lineEnd < units.size()) {
            while (visEnd > lineStart && (units[visEnd - 1].cp == U' ' || units[visEnd - 1].cp == U'\t')) --visEnd;
        }
        CaptionLayoutLine ln;
        ln.baselineY = startBaselineY + float(outLines.size()) * lineStepPt;
        float penX = 0.0f;
        size_t k = lineStart;
        while (k < visEnd) {
            size_t runEnd = k + 1;
            float runW = units[k].advPt;
            while (runEnd < visEnd && units[runEnd].attr == units[k].attr) {
                runW += units[runEnd].advPt;
                ++runEnd;
            }
            qsizetype u0 = units[k].utf16Start;
            qsizetype u1 = units[runEnd - 1].utf16Start + units[runEnd - 1].utf16Len;
            QString seg = plainPara.mid(u0, u1 - u0);
            const RichSpanAttr& a = units[k].attr;
            float scPt = (a.script == TextScriptMode::Normal) ? fs : (fs * 0.72f);
            float yShift = (a.script == TextScriptMode::Subscript) ? (fs * 0.23f)
                         : ((a.script == TextScriptMode::Superscript) ? (-fs * 0.36f) : 0.0f);
            ln.runs.push_back({seg.toStdString(), penX, runW, yShift, scPt, a.bold, a.italic, a.script});
            penX += runW;
            k = runEnd;
        }
        ln.widthPt = penX;
        outLines.push_back(std::move(ln));
        idx = lineEnd;
        if (wrapActive && idx < units.size()) {
            while (idx < units.size() && (units[idx].cp == U' ' || units[idx].cp == U'\t')) ++idx;
        }
    }
}

bool isOrganicAbbreviationAt(const std::string& plain, size_t pos, bool allowElementPrecedence, size_t& outLen) {
    static const char* const kStrictAbbrs[] = {
        "TBDMS", "Fmoc", "TIPS", "MOM", "PMB", "TMS", "TBS", "Boc", "Cbz", "Piv",
        "tBu", "sBu", "iBu", "nBu", "iPr", "nPr", "pin",
        "Me", "Et", "Bu", "Ph", "Bn", "Bz", "Ts", "Ms", "Tf"
    };
    static const char* const kAmbiguousElementAbbrs[] = {
        "Pr", "Ac", "Ar"
    };
    auto tryList = [&](const char* const* list, size_t count) -> bool {
        for (size_t i = 0; i < count; ++i) {
            const char* w = list[i];
            size_t wl = std::char_traits<char>::length(w);
            if (pos + wl > plain.size()) continue;
            if (plain.compare(pos, wl, w) != 0) continue;
            // Must not cut into the middle of a lowercase tail (e.g. "Ar" must not match "Ars")
            if (pos + wl < plain.size() && std::islower(static_cast<unsigned char>(plain[pos + wl]))) continue;
            outLen = wl;
            return true;
        }
        return false;
    };
    if (tryList(kStrictAbbrs, sizeof(kStrictAbbrs) / sizeof(kStrictAbbrs[0]))) return true;
    if (!allowElementPrecedence) {
        if (tryList(kAmbiguousElementAbbrs, sizeof(kAmbiguousElementAbbrs) / sizeof(kAmbiguousElementAbbrs[0]))) return true;
    }
    return false;
}

float symbolFootprintRadiusPt(ChemSymbolKind kind, float sizePt) {
    float sc = std::clamp(sizePt / 9.5f, 0.35f, 5.5f);
    switch (kind) {
        case ChemSymbolKind::RadicalDot:    return 2.2f * sc;
        case ChemSymbolKind::LonePairDots:
        case ChemSymbolKind::LonePairBar:   return 3.4f * sc;
        case ChemSymbolKind::PlusCircle:
        case ChemSymbolKind::MinusCircle:   return 4.1f * sc;
        case ChemSymbolKind::PartialPlus:
        case ChemSymbolKind::PartialMinus:
        case ChemSymbolKind::RadicalCation:
        case ChemSymbolKind::RadicalAnion:  return 4.5f * sc;
        case ChemSymbolKind::DoubleDagger:
        case ChemSymbolKind::Asterisk:      return 3.8f * sc;
        case ChemSymbolKind::NewmanBackDisc:return 6.0f * sc;
    }
    return 4.0f * sc;
}

float rectOverlapArea(const Rect2D& a, const Rect2D& b) {
    float ox = std::min(a.maxX, b.maxX) - std::max(a.minX, b.minX);
    float oy = std::min(a.maxY, b.maxY) - std::max(a.minY, b.minY);
    return (ox > 0.0f && oy > 0.0f) ? (ox * oy) : 0.0f;
}

float distPointToRect(Vec2 p, const Rect2D& r) {
    float dx = 0.0f;
    if (p.x < r.minX) dx = r.minX - p.x;
    else if (p.x > r.maxX) dx = p.x - r.maxX;
    float dy = 0.0f;
    if (p.y < r.minY) dy = r.minY - p.y;
    else if (p.y > r.maxY) dy = p.y - r.maxY;
    return std::hypot(dx, dy);
}

} // namespace

CaptionLayout layoutTextCaption(const TextCaption& cap,
                                const std::string& defaultFontFamily,
                                bool globalAutoSubscript) {
    CaptionLayout out;
    const float fs = std::max(3.0f, cap.fontSizePt);
    out.lineStepPt = fs * 1.32f;
    const bool effAutoSub = cap.autoFormulaSubscript && globalAutoSubscript;
    const bool wrapActive = (cap.wrapWidthPt > 0.5f);
    const float minW = std::max(fs * 1.2f, 8.0f);
    const float boxW = wrapActive ? std::max(cap.wrapWidthPt, minW + 4.0f) : 0.0f;
    const float innerWrapPt = wrapActive ? std::max(fs * 0.85f, boxW - 4.0f) : 0.0f;

    const std::string& famStr = cap.fontFamily.empty() ? defaultFontFamily : cap.fontFamily;
    const QString qFam = QString::fromStdString(famStr.empty() ? "Arial" : famStr);
    const bool hasGui = (qobject_cast<QGuiApplication*>(QCoreApplication::instance()) != nullptr);

    // Split on explicit '\n' preserving blank paragraphs
    std::vector<std::string> paragraphs;
    {
        size_t pos = 0;
        while (true) {
            size_t nl = cap.text.find('\n', pos);
            if (nl == std::string::npos) {
                paragraphs.push_back(cap.text.substr(pos));
                break;
            }
            paragraphs.push_back(cap.text.substr(pos, nl - pos));
            pos = nl + 1;
        }
    }
    if (paragraphs.empty()) paragraphs.emplace_back();

    for (const std::string& para : paragraphs) {
        QString plainPara;
        std::vector<RichSpanAttr> attrs;
        buildStyledParagraph(para, cap.bold, cap.italic, cap.scriptMode, effAutoSub, false, plainPara, attrs);

        if (plainPara.isEmpty()) {
            CaptionLayoutLine emptyLn;
            emptyLn.baselineY = cap.pos.y + float(out.lines.size()) * out.lineStepPt;
            out.lines.push_back(std::move(emptyLn));
            continue;
        }

        if (!hasGui) {
            appendFallbackWrappedLines(plainPara, attrs, fs, innerWrapPt, wrapActive, cap.pos.y, out.lineStepPt, out.lines);
            continue;
        }

        QFont baseFont = makeLayoutFont(qFam, fs, cap.bold, cap.italic);
        QTextLayout tLayout(plainPara, baseFont);
        QTextOption opt;
        opt.setAlignment(Qt::AlignLeft);
        opt.setWrapMode(wrapActive ? QTextOption::WrapAtWordBoundaryOrAnywhere : QTextOption::NoWrap);
        tLayout.setTextOption(opt);

        QList<QTextLayout::FormatRange> ranges;
        qsizetype pIdx = 0;
        while (pIdx < plainPara.size()) {
            qsizetype pEnd = pIdx + 1;
            const RichSpanAttr& a = attrs[size_t(pIdx)];
            while (pEnd < plainPara.size() && attrs[size_t(pEnd)] == a) ++pEnd;
            QTextLayout::FormatRange fr;
            fr.start = int(pIdx);
            fr.length = int(pEnd - pIdx);
            float sc = (a.script == TextScriptMode::Normal) ? 1.0f : 0.72f;
            fr.format.setFont(makeLayoutFont(qFam, fs * sc, a.bold, a.italic));
            ranges.push_back(fr);
            pIdx = pEnd;
        }
        tLayout.setFormats(ranges);
        tLayout.beginLayout();
        while (true) {
            QTextLine line = tLayout.createLine();
            if (!line.isValid()) break;
            line.setLineWidth(wrapActive ? (double(innerWrapPt) * kTextLayoutScale) : 1e6);
            line.setPosition(QPointF(0.0, 0.0));
            const int start = line.textStart();
            const int len = line.textLength();
            if (len <= 0) break;
            int visEnd = start + len;
            const bool softWrapped = wrapActive && (visEnd < plainPara.size());
            if (softWrapped) {
                while (visEnd > start && (plainPara[visEnd - 1] == QChar(' ') || plainPara[visEnd - 1] == QChar('\t'))) {
                    --visEnd;
                }
            }

            CaptionLayoutLine ln;
            ln.baselineY = cap.pos.y + float(out.lines.size()) * out.lineStepPt;
            float maxRightPt = 0.0f;
            int segStart = start;
            while (segStart < visEnd) {
                int segEnd = segStart + 1;
                const RichSpanAttr& a = attrs[size_t(segStart)];
                while (segEnd < visEnd && attrs[size_t(segEnd)] == a) ++segEnd;
                const float c0Pt = float(line.cursorToX(segStart)) / float(kTextLayoutScale);
                const float c1Pt = float(line.cursorToX(segEnd)) / float(kTextLayoutScale);
                const float x0Pt = std::min(c0Pt, c1Pt);
                const float x1Pt = std::max(c0Pt, c1Pt);
                const float wPt = x1Pt - x0Pt;
                const float scPt = (a.script == TextScriptMode::Normal) ? fs : (fs * 0.72f);
                const float yShift = (a.script == TextScriptMode::Subscript) ? (fs * 0.23f)
                                   : ((a.script == TextScriptMode::Superscript) ? (-fs * 0.36f) : 0.0f);
                ln.runs.push_back({
                    plainPara.mid(segStart, segEnd - segStart).toStdString(),
                    x0Pt,
                    wPt,
                    yShift,
                    scPt,
                    a.bold,
                    a.italic,
                    a.script
                });
                maxRightPt = std::max(maxRightPt, x1Pt);
                segStart = segEnd;
            }
            ln.widthPt = std::max(maxRightPt, softWrapped ? 0.0f : float(line.naturalTextWidth() / kTextLayoutScale));
            out.lines.push_back(std::move(ln));
        }
        tLayout.endLayout();
    }

    if (out.lines.empty()) {
        CaptionLayoutLine emptyLn;
        emptyLn.baselineY = cap.pos.y;
        out.lines.push_back(std::move(emptyLn));
    }

    float maxLineW = 0.0f;
    for (const auto& ln : out.lines) maxLineW = std::max(maxLineW, ln.widthPt);
    const float topY = cap.pos.y - fs * 0.90f;
    const float inkW = std::max(maxLineW, minW);
    const float inkH = float(out.lines.size()) * out.lineStepPt;
    out.inkRect = {cap.pos.x - 2.0f, topY, cap.pos.x + inkW + 2.0f, topY + inkH};

    const float finalBoxW = wrapActive ? std::max(boxW, minW + 4.0f) : (inkW + 4.0f);
    const float finalBoxH = (cap.boxHeightPt > 0.5f) ? std::max(cap.boxHeightPt, inkH) : inkH;
    out.boxRect = {cap.pos.x - 2.0f, topY, (cap.pos.x - 2.0f) + finalBoxW, topY + finalBoxH};
    return out;
}

Rect2D estimateCaptionRect(const TextCaption& cap,
                           const std::string& defaultFontFamily,
                           bool globalAutoSubscript) {
    return layoutTextCaption(cap, defaultFontFamily, globalAutoSubscript).boxRect;
}

Rect2D estimateCaptionWorldBounds(const TextCaption& cap,
                                  const std::string& defaultFontFamily,
                                  bool globalAutoSubscript) {
    Rect2D local = estimateCaptionRect(cap, defaultFontFamily, globalAutoSubscript);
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

void computeCaptionHandlesWorld(const TextCaption& cap,
                                float rotHandleStemPt,
                                Vec2 outCorners[4],
                                Vec2 outEdges[4],
                                Vec2& outRotateHandle,
                                const std::string& defaultFontFamily,
                                bool globalAutoSubscript) {
    constexpr float kCaptionHandlePadPt = 3.0f;
    const Rect2D r = estimateCaptionRect(cap, defaultFontFamily, globalAutoSubscript).expanded(kCaptionHandlePadPt);
    const Vec2 ctr = r.center();
    const bool rotated = (std::abs(cap.angleRad) >= 1e-4f);
    const float cs = rotated ? std::cos(cap.angleRad) : 1.0f;
    const float sn = rotated ? std::sin(cap.angleRad) : 0.0f;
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

Rect2D estimateArrowBounds(const ReactionArrow& ar) {
    Rect2D box{ar.p0.x, ar.p0.y, ar.p0.x, ar.p0.y};
    box.include(ar.p3);
    if (ar.kind == ArrowKind::CircularArc && ar.arcAngleRad > 0.05f) {
        CircularArcGeom cg = computeChordCircularArc(ar.p0, ar.p3, ar.arcAngleRad, ar.arcFlip);
        if (cg.valid) {
            const float a0 = cg.startAngleRad;
            const float a1 = cg.startAngleRad + cg.signedSweepRad;
            const float aMin = std::min(a0, a1);
            const float aMax = std::max(a0, a1);
            const float halfPi = kPi * 0.5f;
            const int kStart = int(std::ceil(aMin / halfPi));
            const int kEnd = int(std::floor(aMax / halfPi));
            for (int k = kStart; k <= kEnd; ++k) {
                const float ang = float(k) * halfPi;
                box.include(cg.center + Vec2{std::cos(ang), std::sin(ang)} * cg.radius);
            }
            // Also include exact arc midpoint
            const float midAng = a0 + cg.signedSweepRad * 0.5f;
            box.include(cg.center + Vec2{std::cos(midAng), std::sin(midAng)} * cg.radius);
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

AtomLabelElementsLayout locateAtomLabelElements(const ChemGraph& graph,
                                                const Atom& atom,
                                                const std::string& defaultFontFamily,
                                                float defaultFontSizePt,
                                                bool globalAutoSubscript) {
    AtomLabelElementsLayout out;
    const float fs = (atom.customFontSizePt > 1.0f) ? atom.customFontSizePt : defaultFontSizePt;
    std::string lbl;
    ChemGraph::AtomAnchorLayout anchor;
    if (!graph.formatAtomLabel(atom.id, lbl, nullptr, &anchor) || lbl.empty()) {
        const float r = fs * 0.42f;
        out.totalLabelBoxPt = {atom.pos.x - r, atom.pos.y - r, atom.pos.x + r, atom.pos.y + r};
        return out;
    }
    out.reversedBidirectional = anchor.reversedBidirectional;

    const std::string& famStr = atom.customFontFamily.empty() ? defaultFontFamily : atom.customFontFamily;
    const QString qFam = QString::fromStdString(famStr.empty() ? "Arial" : famStr);
    const bool effAutoSub = atom.autoSubscriptOverride.value_or(globalAutoSubscript);
    const bool hasGui = (qobject_cast<QGuiApplication*>(QCoreApplication::instance()) != nullptr);

    struct MeasuredChar {
        char32_t cp = 0;
        float advPt = 0.0f;
        float yShiftPt = 0.0f;
        float capHPt = 0.0f;
        float descPt = 0.0f;
        float inkLeftOffPt = 0.0f;
        float inkRightOffPt = 0.0f;
        bool isSpace = false;
        Rect2D boxPt{};
    };

    auto measureLine = [&](const std::string& lineMarkup,
                           Vec2 centerPt,
                           const ChemGraph::AtomAnchorLayout& lineAnchor,
                           bool isMainAtomLine,
                           std::vector<MeasuredChar>& outChars,
                           std::string& outAsciiOrUtf8Plain,
                           std::vector<size_t>& outByteToCharIdx) -> Rect2D {
        outChars.clear();
        outAsciiOrUtf8Plain.clear();
        outByteToCharIdx.clear();
        QString plainQ;
        std::vector<RichSpanAttr> attrs;
        buildStyledParagraph(lineMarkup, atom.bold, atom.italic, atom.scriptMode, effAutoSub, isMainAtomLine, plainQ, attrs);
        if (plainQ.isEmpty()) return {centerPt.x, centerPt.y, centerPt.x, centerPt.y};

        float totalW = 0.0f;
        for (qsizetype i = 0; i < plainQ.size();) {
            qsizetype ulen = 1;
            char32_t cp = plainQ[i].unicode();
            if (plainQ[i].isHighSurrogate() && i + 1 < plainQ.size() && plainQ[i + 1].isLowSurrogate()) {
                cp = QChar::surrogateToUcs4(plainQ[i], plainQ[i + 1]);
                ulen = 2;
            }
            RichSpanAttr a = (size_t(i) < attrs.size()) ? attrs[size_t(i)] : RichSpanAttr{};
            float sc = (a.script == TextScriptMode::Normal) ? 1.0f : 0.72f;
            float scPt = fs * sc;
            float ySh = (a.script == TextScriptMode::Subscript) ? (fs * 0.23f)
                      : ((a.script == TextScriptMode::Superscript) ? (-fs * 0.36f) : 0.0f);
            MeasuredChar mc;
            mc.cp = cp;
            mc.yShiftPt = ySh;
            mc.isSpace = (cp == U' ' || cp == U'\t');
            QString gs = QString::fromUcs4(&cp, 1);
            if (hasGui) {
                QFont f = makeLayoutFont(qFam, scPt, a.bold, a.italic);
                QFontMetricsF fm(f);
                const float adv = float(fm.horizontalAdvance(gs) / kTextLayoutScale);
                mc.advPt = (adv > 0.05f * scPt) ? adv : fallbackGlyphAdvancePt(cp, scPt);
                mc.capHPt = std::max(scPt * 0.55f, float(fm.capHeight() / kTextLayoutScale));
                mc.descPt = std::max(scPt * 0.08f, float(fm.descent() / kTextLayoutScale) * 0.35f);
                QRectF tbr = fm.tightBoundingRect(gs);
                if (tbr.width() > 0.05 * kTextLayoutScale) {
                    mc.inkLeftOffPt = float(tbr.left() / kTextLayoutScale);
                    mc.inkRightOffPt = float(tbr.right() / kTextLayoutScale);
                } else {
                    mc.inkLeftOffPt = 0.0f;
                    mc.inkRightOffPt = mc.advPt;
                }
            } else {
                mc.advPt = fallbackGlyphAdvancePt(cp, scPt);
                mc.capHPt = scPt * 0.72f;
                mc.descPt = scPt * 0.12f;
                mc.inkLeftOffPt = 0.0f;
                mc.inkRightOffPt = mc.advPt;
            }
            size_t chIdx = outChars.size();
            outChars.push_back(mc);
            std::string utf8 = gs.toStdString();
            outAsciiOrUtf8Plain += utf8;
            for (size_t b = 0; b < utf8.size(); ++b) outByteToCharIdx.push_back(chIdx);
            totalW += mc.advPt;
            i += ulen;
        }

        float startX = centerPt.x - totalW * 0.5f;
        if (!outChars.empty()) {
            if (lineAnchor.anchorPlainStart >= 0 && lineAnchor.anchorPlainStart < int(outChars.size())) {
                size_t sIdx = size_t(lineAnchor.anchorPlainStart);
                size_t eIdx = std::min(outChars.size(), sIdx + size_t(std::max(1, lineAnchor.anchorPlainLen)));
                float xBefore = 0.0f;
                for (size_t k = 0; k < sIdx; ++k) xBefore += outChars[k].advPt;
                float spanAdv = 0.0f;
                for (size_t k = sIdx; k < eIdx; ++k) spanAdv += outChars[k].advPt;
                const auto& gFirst = outChars[sIdx];
                const auto& gLast = outChars[eIdx - 1];
                if (!gFirst.isSpace && !gLast.isSpace) {
                    float inkLeft = xBefore + gFirst.inkLeftOffPt;
                    float lastPen = xBefore + spanAdv - gLast.advPt;
                    float inkRight = lastPen + gLast.inkRightOffPt;
                    startX = centerPt.x - (inkLeft + inkRight) * 0.5f;
                } else {
                    startX = centerPt.x - (xBefore + spanAdv * 0.5f);
                }
            } else if (lineAnchor.align == AtomLabelAlign::FirstAtomAnchor) {
                startX = centerPt.x - outChars.front().advPt * 0.5f;
            } else if (lineAnchor.align == AtomLabelAlign::LastAtomAnchor) {
                float xBeforeLast = 0.0f;
                float lastAdv = outChars.back().advPt;
                float cur = 0.0f;
                for (const auto& mc : outChars) {
                    if (std::abs(mc.yShiftPt) < 0.02f && !mc.isSpace) {
                        xBeforeLast = cur;
                        lastAdv = mc.advPt;
                    }
                    cur += mc.advPt;
                }
                startX = centerPt.x - (xBeforeLast + lastAdv * 0.5f);
            }
        }

        const float baseY = centerPt.y + fs * 0.35f;
        float penX = startX;
        bool boxInit = false;
        Rect2D lineBox{};
        for (auto& mc : outChars) {
            float x0 = penX + std::min(0.0f, mc.inkLeftOffPt);
            float x1 = penX + std::max(mc.advPt, mc.inkRightOffPt);
            float y0 = baseY + mc.yShiftPt - mc.capHPt;
            float y1 = baseY + mc.yShiftPt + mc.descPt;
            mc.boxPt = {x0, y0, x1, y1};
            if (!mc.isSpace) {
                out.occupiedInkRectsPt.push_back(mc.boxPt);
                if (!boxInit) { lineBox = mc.boxPt; boxInit = true; }
                else { lineBox.include({x0, y0}); lineBox.include({x1, y1}); }
            }
            penX += mc.advPt;
        }
        if (!boxInit) lineBox = {centerPt.x - fs * 0.4f, centerPt.y - fs * 0.5f, centerPt.x + fs * 0.4f, centerPt.y + fs * 0.5f};
        return lineBox;
    };

    std::vector<MeasuredChar> mainChars;
    std::string mainPlain;
    std::vector<size_t> byteToChar;
    out.totalLabelBoxPt = measureLine(lbl, atom.pos, anchor, true, mainChars, mainPlain, byteToChar);

    std::unordered_map<std::string, int16_t> occCount;
    const bool allowElementPrecedence = atom.customLabel.empty();
    for (size_t pos = 0; pos < mainPlain.size();) {
        size_t abbrLen = 0;
        if (isOrganicAbbreviationAt(mainPlain, pos, allowElementPrecedence, abbrLen)) {
            pos += abbrLen;
            continue;
        }
        unsigned char c0 = static_cast<unsigned char>(mainPlain[pos]);
        if (std::isupper(c0)) {
            uint8_t z = 0, iso = 0;
            size_t matchLen = 0;
            if (pos + 2 <= mainPlain.size() &&
                std::islower(static_cast<unsigned char>(mainPlain[pos + 1])) &&
                parseElementOrHydrogenIsotope(std::string_view(mainPlain).substr(pos, 2), z, iso) && iso == 0) {
                matchLen = 2;
            } else if (parseElementOrHydrogenIsotope(std::string_view(mainPlain).substr(pos, 1), z, iso)) {
                // Only match 1-letter element if NOT immediately followed by a lowercase letter that belongs to an unknown word
                if (pos + 1 >= mainPlain.size() || !std::islower(static_cast<unsigned char>(mainPlain[pos + 1]))) {
                    matchLen = 1;
                }
            }
            if (matchLen > 0) {
                std::string sym = mainPlain.substr(pos, matchLen);
                size_t cStart = byteToChar[pos];
                size_t cEnd = byteToChar[pos + matchLen - 1] + 1;
                Rect2D gBox = mainChars[cStart].boxPt;
                for (size_t ci = cStart + 1; ci < cEnd; ++ci) {
                    gBox.include({mainChars[ci].boxPt.minX, mainChars[ci].boxPt.minY});
                    gBox.include({mainChars[ci].boxPt.maxX, mainChars[ci].boxPt.maxY});
                }
                Rect2D hBox = gBox;
                size_t after = pos + matchLen;
                while (after < mainPlain.size() && std::isdigit(static_cast<unsigned char>(mainPlain[after]))) {
                    size_t dci = byteToChar[after];
                    hBox.include({mainChars[dci].boxPt.minX, mainChars[dci].boxPt.minY});
                    hBox.include({mainChars[dci].boxPt.maxX, mainChars[dci].boxPt.maxY});
                    ++after;
                }
                AtomLabelElementSpan span;
                span.symbol = sym;
                span.atomicNumber = z;
                span.occurrenceIndex = occCount[sym]++;
                span.plainStartCp = int(cStart);
                span.plainLenCp = int(cEnd - cStart);
                span.isStackedHydrogen = false;
                span.glyphBoxPt = gBox;
                span.hitBoxPt = hBox;
                span.centerPt = gBox.center();
                out.elements.push_back(std::move(span));
                pos = after;
                continue;
            }
        }
        ++pos;
    }

    if (anchor.stackedHydrogenSide != 0 && !anchor.stackedHydrogenMarkup.empty()) {
        std::vector<MeasuredChar> hChars;
        std::string hPlain;
        std::vector<size_t> hByteToChar;
        Rect2D hLineBox = measureLine(anchor.stackedHydrogenMarkup,
                                      anchor.stackedHydrogenCenter(atom.pos, fs),
                                      {}, false, hChars, hPlain, hByteToChar);
        out.totalLabelBoxPt.include({hLineBox.minX, hLineBox.minY});
        out.totalLabelBoxPt.include({hLineBox.maxX, hLineBox.maxY});
        if (!hChars.empty()) {
            Rect2D gBox = hChars[0].boxPt;
            Rect2D hBox = hLineBox;
            AtomLabelElementSpan hSpan;
            hSpan.symbol = "H";
            hSpan.atomicNumber = 1;
            hSpan.occurrenceIndex = occCount["H"]++;
            hSpan.plainStartCp = -1;
            hSpan.plainLenCp = 1;
            hSpan.isStackedHydrogen = true;
            hSpan.glyphBoxPt = gBox;
            hSpan.hitBoxPt = hBox;
            hSpan.centerPt = gBox.center();
            out.elements.push_back(std::move(hSpan));
        }
    }

    return out;
}

int pickAtomLabelElement(const AtomLabelElementsLayout& layout, Vec2 docPt) {
    if (layout.elements.empty()) return -1;
    if (layout.elements.size() == 1) return 0;

    // 1. Exact hit inside a span's hitBoxPt (element glyph + its trailing count digits) wins immediately
    int bestExact = -1;
    float bestExactDist = 1e9f;
    for (int i = 0; i < int(layout.elements.size()); ++i) {
        const auto& sp = layout.elements[size_t(i)];
        if (sp.hitBoxPt.expanded(0.8f).contains(docPt)) {
            float d = distPointToRect(docPt, sp.glyphBoxPt) + distance(docPt, sp.centerPt) * 0.15f;
            if (d < bestExactDist) {
                bestExactDist = d;
                bestExact = i;
            }
        }
    }
    if (bestExact >= 0) return bestExact;

    // 2. Otherwise pick nearest span with a gentle heavy-atom tie-break only when nearly equidistant
    float minDist = 1e9f;
    for (const auto& sp : layout.elements) {
        minDist = std::min(minDist, distPointToRect(docPt, sp.hitBoxPt));
    }
    int bestIdx = 0;
    float bestScore = 1e9f;
    for (int i = 0; i < int(layout.elements.size()); ++i) {
        const auto& sp = layout.elements[size_t(i)];
        float d = distPointToRect(docPt, sp.hitBoxPt);
        float score = d;
        if (sp.atomicNumber != 1 && (d - minDist) <= 1.5f) {
            score -= 0.75f;
        }
        if (score < bestScore) {
            bestScore = score;
            bestIdx = i;
        }
    }
    return bestIdx;
}

Vec2 computeElementAnchoredSymbolPos(const ChemGraph& graph,
                                     const Atom& atom,
                                     const AtomLabelElementsLayout& layout,
                                     int elementIdx,
                                     ChemSymbolKind kind,
                                     float symbolSizePt,
                                     Vec2 clickDocPt) {
    if (elementIdx < 0 || elementIdx >= int(layout.elements.size())) {
        Vec2 outDir = graph.computeSproutDirection(atom.id, clickDocPt);
        return atom.pos + outDir * (symbolSizePt * 0.85f);
    }

    const AtomLabelElementSpan& sp = layout.elements[size_t(elementIdx)];
    const Rect2D& gb = sp.glyphBoxPt;
    const Vec2 ctr = sp.centerPt;
    const float symR = symbolFootprintRadiusPt(kind, symbolSizePt);
    const float pad = 1.2f;
    const float cornerX = symR * 0.72f + pad;
    const float cornerY = symR * 0.72f + pad;

    struct Cand {
        Vec2 pos;
        float priorBias;
    };
    const bool isCharge = (kind == ChemSymbolKind::PlusCircle || kind == ChemSymbolKind::MinusCircle ||
                           kind == ChemSymbolKind::PartialPlus || kind == ChemSymbolKind::PartialMinus ||
                           kind == ChemSymbolKind::RadicalCation || kind == ChemSymbolKind::RadicalAnion);
    const float trBias = isCharge ? -1.4f : -0.4f;
    const float tcBias = isCharge ? -0.9f : -0.8f;

    const Cand cands[8] = {
        {{gb.maxX + cornerX, gb.minY - cornerY}, trBias},         // 0: Top-Right (classic IUPAC charge corner)
        {{ctr.x,             gb.minY - symR - pad}, tcBias},      // 1: Top-Center
        {{gb.minX - cornerX, gb.minY - cornerY}, -0.3f},          // 2: Top-Left
        {{gb.maxX + symR + pad, ctr.y}, 0.1f},                    // 3: Right
        {{gb.minX - symR - pad, ctr.y}, 0.2f},                    // 4: Left
        {{ctr.x,             gb.maxY + symR + pad}, 0.4f},        // 5: Bottom-Center
        {{gb.maxX + cornerX, gb.maxY + cornerY}, 0.6f},           // 6: Bottom-Right
        {{gb.minX - cornerX, gb.maxY + cornerY}, 0.7f}            // 7: Bottom-Left
    };

    const auto incBonds = graph.incidentBonds(atom.id);
    std::vector<std::pair<Vec2, Vec2>> bondSegs;
    bondSegs.reserve(incBonds.size());
    for (uint32_t bid : incBonds) {
        if (const Bond* b = graph.findBond(bid)) {
            const Atom* a0 = graph.findAtom(b->atomA);
            const Atom* a1 = graph.findAtom(b->atomB);
            if (a0 && a1) bondSegs.emplace_back(a0->pos, a1->pos);
        }
    }

    const Vec2 clickVec = clickDocPt - ctr;
    const bool hasClickAim = (clickVec.length() > std::max(2.0f, gb.width() * 0.45f));
    const Vec2 clickDir = hasClickAim ? clickVec.normalized() : Vec2{0.0f, -1.0f};

    Vec2 bestPos = cands[0].pos;
    float bestScore = 1e30f;
    for (const Cand& c : cands) {
        float score = c.priorBias;
        Rect2D symBox{c.pos.x - symR, c.pos.y - symR, c.pos.x + symR, c.pos.y + symR};

        // 1. Strongly penalize overlapping ANY rendered glyph or subscript in the label (e.g., 'H' or '3' in 'HI3')
        for (const Rect2D& occ : layout.occupiedInkRectsPt) {
            float area = rectOverlapArea(symBox.expanded(0.6f), occ);
            if (area > 0.0f) {
                score += 18.0f + area * 3.5f;
            } else {
                float d = distPointToRect(c.pos, occ);
                if (d < symR + 0.8f) score += (symR + 0.8f - d) * 3.0f;
            }
        }

        // 2. Penalize colliding with incident covalent bonds
        for (const auto& [b0, b1] : bondSegs) {
            float d = distPointToSegment(c.pos, b0, b1);
            if (d < symR + 2.2f) {
                score += (symR + 2.2f - d) * 8.0f;
            }
        }

        // 3. Penalize colliding with existing symbols already attached to this atom
        for (const auto& existing : graph.symbols()) {
            if (existing.attachedAtomId != atom.id) continue;
            float existR = symbolFootprintRadiusPt(existing.kind, existing.sizePt);
            float minSep = symR + existR + 1.5f;
            float d = distance(c.pos, existing.pos);
            if (d < minSep) {
                score += 24.0f + (minSep - d) * 6.0f;
            }
        }

        // 4. Gentle preference for the side of the element where the user aimed
        if (hasClickAim) {
            Vec2 cDir = (c.pos - ctr).normalized();
            score -= cDir.dot(clickDir) * 1.8f;
        }

        if (score < bestScore) {
            bestScore = score;
            bestPos = c.pos;
        }
    }
    return bestPos;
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
        if (!a.customLabel.empty() || a.atomicNumber != 6 || a.isotope > 0 || a.charge != 0 || a.explicitHydrogens.has_value()) {
            insertRectList(estimateAtomLabelRect(graph, a).expanded(4.0f), a.id, 0);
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
                                float imageRotateStemPt,
                                uint32_t activeCaptionForHandles,
                                bool includeAtomLabelRects,
                                const std::string& defaultFontFamily,
                                float defaultFontSizePt,
                                bool globalAutoSubscript) const {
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
            // Compare distances across ALL arrow handles (barbs, endpoints/Bezier controls, circular-arc midpoint)
            // using a tight ~5.5 pt tolerance so short-arc midpoints never get shadowed by barbs and selection-frame
            // corners (7.8 pt away from endpoints) never get hijacked by arrow endpoints!
            const float arrowHandleTol = std::min(tolerancePt * 0.55f, 6.2f);
            HitResult bestArHandle{};

            Vec2 bPts[4], bV0[4], bTips[4]; bool bVal[4];
            computeArrowHeadBarbHandles(*ar, defaultLineWidthPt, bPts, bV0, bTips, bVal);
            for (int k = 0; k < 4; ++k) {
                if (!bVal[k]) continue;
                float d = distance(posPt, bPts[k]);
                if (d <= arrowHandleTol && d < bestArHandle.distancePt) {
                    bestArHandle = {HitKind::ArrowHeadSizeHandle, ar->id, k, d};
                }
            }

            const Vec2 pts[4] = {ar->p0, ar->p1, ar->p2, ar->p3};
            for (int i = 0; i < 4; ++i) {
                if (ar->kind == ArrowKind::CircularArc && (i == 1 || i == 2)) continue;
                float d = distance(posPt, pts[i]);
                if (d <= arrowHandleTol && d < bestArHandle.distancePt) {
                    bestArHandle = {HitKind::ArrowControlPoint, ar->id, i, d};
                }
            }
            if (ar->kind == ArrowKind::CircularArc && ar->arcAngleRad > 0.05f && distance(ar->p0, ar->p3) > 1e-2f) {
                Vec2 arcMid = ChemGraph::arrowAnchorMidpoint(*ar);
                float dMid = distance(posPt, arcMid);
                if (dMid <= arrowHandleTol * 1.15f && dMid < bestArHandle.distancePt) {
                    bestArHandle = {HitKind::ArrowControlPoint, ar->id, 4, dMid};
                }
            }
            if (bestArHandle.kind != HitKind::None) return bestArHandle;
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

    if (activeCaptionForHandles != 0) {
        if (const TextCaption* tc = graph.findCaption(activeCaptionForHandles)) {
            Vec2 corners[4], edges[4], rotHandle{};
            computeCaptionHandlesWorld(*tc, imageRotateStemPt, corners, edges, rotHandle,
                                       defaultFontFamily, globalAutoSubscript);
            // Tight handle tolerance (~4 pt at 100% zoom) so perimeter handles never swallow clicks inside short labels like "(R)"
            const float capHandleTol = std::clamp(tolerancePt * 0.42f, 2.2f, 4.5f);
            HitResult bestCapHandle{};
            const float dRot = distance(posPt, rotHandle);
            if (dRot <= capHandleTol * 1.25f) {
                bestCapHandle = {HitKind::CaptionRotateHandle, tc->id, 0, dRot};
            }
            for (int i = 0; i < 4; ++i) {
                const float d = distance(posPt, corners[i]);
                if (d <= capHandleTol * 1.05f && d + 0.05f < bestCapHandle.distancePt) {
                    bestCapHandle = {HitKind::CaptionCorner, tc->id, i, d};
                }
            }
            for (int i = 0; i < 4; ++i) {
                const float d = distance(posPt, edges[i]);
                if (d <= capHandleTol && d + 0.05f < bestCapHandle.distancePt) {
                    bestCapHandle = {HitKind::CaptionEdge, tc->id, i, d};
                }
            }
            if (bestCapHandle.kind != HitKind::None) return bestCapHandle;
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
                    if ((preferTextAndAnnotations || includeAtomLabelRects) &&
                        (!a->customLabel.empty() || a->atomicNumber != 6 || a->isotope > 0 || a->charge != 0 || a->explicitHydrogens.has_value())) {
                        Rect2D lbox = estimateAtomLabelRect(graph, *a, defaultFontSizePt);
                        if (lbox.expanded(1.5f).contains(posPt)) {
                            d = std::min(d, 2.2f);
                        } else if (includeAtomLabelRects) {
                            auto elLay = locateAtomLabelElements(graph, *a, defaultFontFamily, defaultFontSizePt, globalAutoSubscript);
                            float dBox = distPointToRect(posPt, elLay.totalLabelBoxPt);
                            if (dBox <= std::max(2.0f, tolerancePt * 0.45f)) {
                                d = std::min(d, std::max(1.0f, dBox));
                            }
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
                Rect2D localBox = estimateCaptionRect(*it, defaultFontFamily, globalAutoSubscript);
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
                bool testedArc = false;
                if (ar->kind == ArrowKind::CircularArc && ar->arcAngleRad > 0.05f) {
                    CircularArcGeom cg = computeChordCircularArc(ar->p0, ar->p3, ar->arcAngleRad, ar->arcFlip);
                    if (cg.valid) {
                        testedArc = true;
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
                    }
                }
                if (!testedArc) {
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
        Rect2D localBox = estimateCaptionRect(*it, defaultFontFamily, globalAutoSubscript);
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

ViewportQueryResult SpatialIndex::queryRect(const ChemGraph& graph,
                                            const Rect2D& rectPt,
                                            const std::string& defaultFontFamily,
                                            bool globalAutoSubscript) const {
    ViewportQueryResult out;

    for (const auto& br : graph.brackets()) {
        if (rectPt.intersects(br.rect)) out.bracketIds.push_back(br.id);
    }
    for (const auto& s : graph.symbols()) {
        if (rectPt.contains(s.pos)) out.symbolIds.push_back(s.id);
    }
    for (const auto& tc : graph.captions()) {
        if (rectPt.intersects(estimateCaptionWorldBounds(tc, defaultFontFamily, globalAutoSubscript))) out.captionIds.push_back(tc.id);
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
