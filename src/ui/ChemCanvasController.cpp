// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ChemCanvasController.hpp"
#include "../core/ClipboardCodec.hpp"
#include "../core/IoOpenBabel.hpp"
#include "../core/ParallelExecutor.hpp"
#include "../core/Stoichiometry.hpp"

#include <QApplication>
#include <QBuffer>
#include <QClipboard>
#include <QLineF>
#include <QMetaObject>
#include <QMimeData>
#include <QPointer>
#include <QTimer>
#include <algorithm>
#include <atomic>
#include <cmath>

namespace xdc {

namespace {

std::atomic<uint64_t> g_clipboardStageGen{0};
constexpr uint64_t kClipboardPngUpgradeSlot = 0x4A4344504E475550ULL;

void setClipboardPng(QMimeData* mime, const QByteArray& pngBytes, [[maybe_unused]] const QImage& image) {
    mime->setData(QStringLiteral("image/png"), pngBytes);
#ifdef Q_OS_WIN
    mime->setData(QStringLiteral("PNG"), pngBytes);
#elif defined(Q_OS_MACOS)
    // Cocoa can offer a native image alongside the original PNG with its editable metadata.
    mime->setImageData(image);
#endif
}

void populateCdxmlClipboardAliases(QMimeData* mime, const QByteArray& cdxmlBytes) {
    if (!mime || cdxmlBytes.isEmpty()) return;
    mime->setData(QStringLiteral("chemical/x-cdxml"), cdxmlBytes);
    mime->setData(QStringLiteral("application/vnd.chemdraw+xml"), cdxmlBytes);
#ifdef Q_OS_WIN
    mime->setData(QStringLiteral("CDXML"), cdxmlBytes);
    mime->setData(QStringLiteral("ChemDraw XML"), cdxmlBytes);
#endif
#ifdef Q_OS_MACOS
    // NativeChemUtiConverter maps these MIME types cleanly to com.cambridgesoft.cdxml /
    // com.perkinelmer.cdxml / com.revvity.cdxml on NSPasteboard.
    mime->setData(QStringLiteral("application/x-revvity-cdxml"), cdxmlBytes);
#endif
}

BondStereo stereoForOrderChange(const Bond& bond, BondOrder order, BondStereo requested) {
    if (requested == BondStereo::Plain) {
        if (order == BondOrder::Double &&
            (bond.stereo == BondStereo::Bold || bond.stereo == BondStereo::BoldAndThinDouble))
            return BondStereo::BoldAndThinDouble;
        if (order == BondOrder::Single && bond.stereo == BondStereo::BoldAndThinDouble)
            return BondStereo::Bold;
    }
    return requested;
}

bool segmentsIntersect(Vec2 a, Vec2 b, Vec2 c, Vec2 d) {
    auto ccw = [](Vec2 p1, Vec2 p2, Vec2 p3) {
        return (p3.y - p1.y) * (p2.x - p1.x) > (p2.y - p1.y) * (p3.x - p1.x);
    };
    return (ccw(a, c, d) != ccw(b, c, d)) && (ccw(a, b, c) != ccw(a, b, d));
}

bool segmentIntersectsRect(Vec2 a, Vec2 b, const Rect2D& r) {
    if (r.contains(a) || r.contains(b) || r.contains((a + b) * 0.5f)) return true;
    Vec2 c0{r.minX, r.minY}, c1{r.maxX, r.minY}, c2{r.maxX, r.maxY}, c3{r.minX, r.maxY};
    return segmentsIntersect(a, b, c0, c1) || segmentsIntersect(a, b, c1, c2) ||
           segmentsIntersect(a, b, c2, c3) || segmentsIntersect(a, b, c3, c0);
}


// Cursor-aimed bond sprouting: only treat the cursor as an "aim" once it is clearly off the atom in
// SCREEN pixels. A click on/near the atom (trackpad tap jitter, Retina sub-pixel positions, low zoom
// where a few pt are only 1-2 px) uses the default direction computed from neighboring bonds.
constexpr float kSproutAimMinScreenPx = 10.0f;

std::optional<Vec2> sproutAimHint(const ChemGraph& g, uint32_t atomId, Vec2 cursorDocPt, float pixelsPerPt) {
    const Atom* a = g.findAtom(atomId);
    if (!a) return std::nullopt;
    if (distance(a->pos, cursorDocPt) * std::max(0.05f, pixelsPerPt) < kSproutAimMinScreenPx) return std::nullopt;
    return cursorDocPt;
}

float imageRotateStemForZoom(float zoom) {
    return 14.0f / std::max(0.35f, zoom);
}

float normalizeAngleDeg(float deg) {
    float r = std::remainder(deg, 360.0f);
    if (std::abs(r) < 1e-4f) r = 0.0f;
    return r;
}

Qt::CursorShape rotatedResizeCursor(int baseDirIdx, float rotDeg) {
    // baseDirIdx in Y-down space: 0 = Horiz (E/W), 1 = FDiag (NW/SE), 2 = Vert (N/S), 3 = BDiag (NE/SW)
    const int step = int(std::llround(rotDeg / 45.0f));
    const int idx = ((baseDirIdx + step) % 4 + 4) % 4;
    switch (idx) {
        case 0: return Qt::SizeHorCursor;
        case 1: return Qt::SizeFDiagCursor;
        case 2: return Qt::SizeVerCursor;
        default: return Qt::SizeBDiagCursor;
    }
}

Vec2 worldToImageLocal(const CanvasImageAnnotation& im, Vec2 docPt) {
    if (std::abs(im.rotationDeg) < 1e-3f) return docPt;
    const Vec2 ctr = im.rect.center();
    const float rad = -im.rotationDeg * (kPi / 180.0f);
    const float cs = std::cos(rad);
    const float sn = std::sin(rad);
    const Vec2 d = docPt - ctr;
    return {ctr.x + d.x * cs - d.y * sn, ctr.y + d.x * sn + d.y * cs};
}

Vec2 worldToImageUv(const CanvasImageAnnotation& im, Vec2 docPt) {
    const Vec2 localP = worldToImageLocal(im, docPt);
    return {
        (localP.x - im.rect.minX) / std::max(1e-3f, im.rect.width()),
        (localP.y - im.rect.minY) / std::max(1e-3f, im.rect.height())
    };
}

bool isEmbeddedPayloadAttrKey(const std::string& rawKey) {
    std::string lo;
    lo.reserve(rawKey.size());
    for (unsigned char c : rawKey) lo.push_back(static_cast<char>(std::tolower(c)));
    if (const size_t colon = lo.rfind(':'); colon != std::string::npos) {
        lo = lo.substr(colon + 1);
    }
    return lo == "png" || lo == "jpeg" || lo == "jpg" || lo == "gif" ||
           lo == "bmp" || lo == "dib" || lo == "tiff" || lo == "tif" ||
           lo == "svg" || lo == "webp" || lo == "ico" || lo == "icns" ||
           lo == "pict" || lo == "macpict" || lo == "image" ||
           lo == "windowsmetafile" || lo == "wmf" ||
           lo == "enhancedmetafile" || lo == "emf" ||
           lo == "eps" || lo == "pdf" || lo == "oleobject" ||
           lo == "compressedmacpict" || lo == "compressedpict" ||
           lo == "compressedenhancedmetafile" ||
           lo == "compressedwindowsmetafile" ||
           lo == "compressedoleobject";
}

// Strips PNG text keys (including stale embedded JChemDraft-CDXML / JChemDraft-Rect chunks) from a pixel-modified
// QImage and copies ONLY non-payload vendor CDXML attributes/namespaces/object tags from the source blob.
std::shared_ptr<const CanvasImageBlob> encodeDerivedImageBlob(
    QImage modifiedImg,
    const std::shared_ptr<const CanvasImageBlob>& origBlob,
    QString* outError = nullptr) {
    for (const QString& key : modifiedImg.textKeys()) {
        modifiedImg.setText(key, QString());
    }
    auto base = ClipboardCodec::createImageBlobFromQImage(modifiedImg, outError);
    if (!base || base->encodedBytes.empty()) return nullptr;
    if (!origBlob) return base;
    std::vector<std::pair<std::string, std::string>> filteredAttrs;
    filteredAttrs.reserve(origBlob->preservedCdxmlRawAttrs.size());
    for (const auto& kv : origBlob->preservedCdxmlRawAttrs) {
        if (!isEmbeddedPayloadAttrKey(kv.first)) filteredAttrs.push_back(kv);
    }
    if (filteredAttrs.empty() &&
        origBlob->preservedCdxmlNamespaces.empty() &&
        origBlob->preservedObjectTagsXml.empty()) {
        return base;
    }
    auto merged = std::make_shared<CanvasImageBlob>(*base);
    merged->preservedCdxmlRawAttrs = std::move(filteredAttrs);
    merged->preservedCdxmlNamespaces = origBlob->preservedCdxmlNamespaces;
    merged->preservedObjectTagsXml = origBlob->preservedObjectTagsXml;
    merged->metadataDigestHex = ClipboardCodec::computeBlobMetadataDigest(*merged);
    return merged;
}

bool parseElementWithOptionalH(std::string_view rawMarkup,
                               uint8_t& outZ,
                               uint8_t& outIso,
                               bool& outHasH,
                               int& outHCount) {
    outZ = 6; outIso = 0; outHasH = false; outHCount = 0;
    if (rawMarkup.empty()) return false;

    // Strip pure formatting wrappers (<b>, <i>, <nosub>) while keeping <sup>/<sub> intact so
    // isotopic superscripts (e.g. "<b>H<sup>34</sup>S</b>") are NEVER confused with H-count digits!
    std::string cleaned;
    cleaned.reserve(rawMarkup.size());
    for (size_t i = 0; i < rawMarkup.size();) {
        if (rawMarkup[i] == '<') {
            const size_t close = rawMarkup.find('>', i);
            if (close != std::string_view::npos) {
                const std::string_view tag = rawMarkup.substr(i, close - i + 1);
                if (tag == "<b>" || tag == "</b>" || tag == "<i>" || tag == "</i>" ||
                    tag == "<nosub>" || tag == "</nosub>") {
                    i = close + 1;
                    continue;
                }
            }
        }
        cleaned.push_back(rawMarkup[i++]);
    }
    while (!cleaned.empty() && std::isspace(static_cast<unsigned char>(cleaned.front()))) cleaned.erase(cleaned.begin());
    while (!cleaned.empty() && std::isspace(static_cast<unsigned char>(cleaned.back()))) cleaned.pop_back();
    if (cleaned.empty()) return false;

    auto parseDigits = [](std::string_view s, int minV, int maxV, int& outVal) -> bool {
        if (s.empty() || s.size() > 3) return false;
        int v = 0;
        for (char ch : s) {
            if (ch < '0' || ch > '9') return false;
            v = v * 10 + (ch - '0');
        }
        if (v < minV || v > maxV) return false;
        outVal = v;
        return true;
    };

    // Structured markup path whenever <sup> or <sub> appears (e.g. "H<sup>34</sup>S", "<sup>15</sup>NH<sub>2</sub>")
    if (cleaned.find("<sup>") != std::string::npos || cleaned.find("<sub>") != std::string::npos) {
        std::string_view sv(cleaned);
        size_t pos = 0;
        auto consumeTagNum = [&](std::string_view openTag, std::string_view closeTag, int minV, int maxV, int& val) -> bool {
            if (sv.substr(pos).starts_with(openTag)) {
                const size_t bodyStart = pos + openTag.size();
                const size_t endIdx = sv.find(closeTag, bodyStart);
                if (endIdx != std::string_view::npos &&
                    parseDigits(sv.substr(bodyStart, endIdx - bodyStart), minV, maxV, val)) {
                    pos = endIdx + closeTag.size();
                    return true;
                }
            }
            return false;
        };

        bool leadH = false;
        int leadHCnt = 0;
        // Check optional leading H / Hn / H<sub>n</sub> BEFORE <sup>isotope</sup>Element
        if (pos < sv.size() && sv[pos] == 'H') {
            const size_t savePos = pos;
            ++pos;
            int cnt = 1;
            if (!consumeTagNum("<sub>", "</sub>", 1, 8, cnt)) {
                if (pos < sv.size() && sv[pos] >= '2' && sv[pos] <= '8') {
                    cnt = int(sv[pos] - '0');
                    ++pos;
                }
            }
            // Only treat leading H as hydrogen prefix if something (isotope or element) follows!
            if (pos < sv.size()) {
                leadH = true;
                leadHCnt = cnt;
            } else {
                pos = savePos;
            }
        }

        int isoNum = 0;
        const bool hasSupIso = consumeTagNum("<sup>", "</sup>", 1, 255, isoNum);

        // Read 1- or 2-character element symbol (preferring 2-char if valid and next char is lowercase)
        if (pos >= sv.size() || !std::isupper(static_cast<unsigned char>(sv[pos]))) return false;
        size_t elemLen = 1;
        if (pos + 1 < sv.size() && std::islower(static_cast<unsigned char>(sv[pos + 1]))) elemLen = 2;
        uint8_t ez = 6, eIso = 0;
        if (!parseElementOrHydrogenIsotope(sv.substr(pos, elemLen), ez, eIso)) return false;
        pos += elemLen;

        bool trailH = false;
        int trailHCnt = 0;
        if (!leadH && pos < sv.size() && sv[pos] == 'H') {
            ++pos;
            int cnt = 1;
            if (!consumeTagNum("<sub>", "</sub>", 1, 8, cnt)) {
                if (pos < sv.size() && sv[pos] >= '1' && sv[pos] <= '8') {
                    cnt = int(sv[pos] - '0');
                    ++pos;
                }
            }
            trailH = true;
            trailHCnt = cnt;
        }
        if (pos != sv.size()) return false; // Trailing tokens (e.g. "<sup>34</sup>SO4") belong to customLabel!
        outZ = ez;
        outIso = hasSupIso ? static_cast<uint8_t>(isoNum) : eIso;
        if (leadH) { outHasH = true; outHCount = leadHCnt; }
        else if (trailH) { outHasH = true; outHCount = trailHCnt; }
        return true;
    }

    const std::string_view plain(cleaned);
    // 1. Direct element or isotope symbol without explicit H (e.g. "Br", "O", "N", "C", "D", "T", "15N", "He")
    if (parseIsotopicOrElementSymbol(plain, outZ, outIso)) {
        return true;
    }
    // 2. Element-first with trailing H / Hn (e.g. "BrH", "NH", "NH2", "OH", "OH2", "CH4", "15NH2", "15NH", "DH", "TH")
    const size_t hPos = plain.rfind('H');
    if (hPos != std::string_view::npos && hPos > 0) {
        const std::string_view elemPart = plain.substr(0, hPos);
        const std::string_view countPart = plain.substr(hPos + 1);
        int hCnt = 1;
        const bool countOk = countPart.empty() || parseDigits(countPart, 1, 8, hCnt);
        if (countOk && parseIsotopicOrElementSymbol(elemPart, outZ, outIso)) {
            outHasH = true;
            outHCount = hCnt;
            return true;
        }
    }
    // 3. Hydrogen-first with leading H / Hn (e.g. "HO", "H2O", "HN", "H2N", "H3N", "HBr", "H15N", "H215N", "H3C", "HD", "HT")
    if (plain[0] == 'H' && plain.size() >= 2) {
        if (plain[1] >= '2' && plain[1] <= '8') {
            const std::string_view rest = plain.substr(2);
            if (!rest.empty() && parseIsotopicOrElementSymbol(rest, outZ, outIso)) {
                outHasH = true;
                outHCount = int(plain[1] - '0');
                return true;
            }
        }
        const std::string_view rest = plain.substr(1);
        if (parseIsotopicOrElementSymbol(rest, outZ, outIso)) {
            outHasH = true;
            outHCount = 1;
            return true;
        }
    }
    return false;
}

} // namespace

ChemCanvasController::ChemCanvasController(QObject* parent)
    : QObject(parent),
      style_(StyleSheet::fromPreset(JournalPreset::ACS_1996)) {
    activeStrokeWidthPt_ = style_.lineWidthPt;
}

void ChemCanvasController::commitPendingSplineCurve() {
    if (buildingMultiNodeSpline_ && overlay_.hasPreviewCurve) {
        // Remove the trailing live hover point so Save/Close/Right-click/Enter commit ONLY clicked anchors.
        if (!overlay_.previewCurve.anchors.empty()) {
            overlay_.previewCurve.anchors.pop_back();
        }
        const bool committed = overlay_.previewCurve.anchors.size() >= 2;
        if (committed) {
            undo_.pushState(graph_);
            uint32_t cid = graph_.addCurve(overlay_.previewCurve);
            overlay_.sel.clear();
            overlay_.sel.curves.insert(cid);
            spatial_.syncWithGraph(graph_);
            recomputeSelectionFrame();
        }
        overlay_.hasPreviewCurve = false;
        overlay_.previewCurve = {};
        buildingMultiNodeSpline_ = false;
        if (committed) emit sceneChanged();
    }
}

void ChemCanvasController::setActiveTool(ActiveTool t) {
    if (tool_ != t) {
        commitPendingSplineCurve();
        if (overlay_.imageCropActive) cancelImageCrop();
    }
    tool_ = t;
    if (t == ActiveTool::SelectLasso || t == ActiveTool::SelectMarquee || t == ActiveTool::PanCanvas) lastSelectionTool_ = t;
    prevClickValid_ = false;
    overlay_.hoverRingAtoms.clear();
    if (t != ActiveTool::StampCustomTemplate) overlay_.hasPreviewTemplate = false;
    updateHoverState(lastCursorDocPt_);
    emit toolStateChanged();
    emit sceneChanged();
}

void ChemCanvasController::setTemporarySpacePan(bool held) {
    if (spacePanHeld_ == held) return;
    spacePanHeld_ = held;
    if (held) {
        emit cursorShapeRequested(Qt::OpenHandCursor);
    } else {
        if (dragAction_ == DragAction::PanCanvas) dragAction_ = DragAction::None;
        updateHoverState(lastCursorDocPt_);
    }
}

void ChemCanvasController::setActiveStartArrowTip(ArrowTipStyle tip) {
    activeStartTip_ = tip;
    if (!overlay_.sel.curves.empty() || !overlay_.sel.arrows.empty()) {
        undo_.pushState(graph_);
        for (uint32_t cid : overlay_.sel.curves) {
            if (PenCurve* cv = graph_.findCurveMutable(cid)) cv->startTip = tip;
        }
        for (uint32_t aid : overlay_.sel.arrows) {
            if (ReactionArrow* ar = graph_.findArrowMutable(aid)) {
                if (ar->kind == ArrowKind::Retrosynthetic || ar->kind == ArrowKind::Equilibrium) ar->kind = ArrowKind::BezierFull;
                ar->startTip = tip;
            }
        }
    }
    emit strokeStateChanged();
    emit sceneChanged();
}

void ChemCanvasController::setActiveEndArrowTip(ArrowTipStyle tip) {
    activeEndTip_ = tip;
    if (!overlay_.sel.curves.empty() || !overlay_.sel.arrows.empty()) {
        undo_.pushState(graph_);
        for (uint32_t cid : overlay_.sel.curves) {
            if (PenCurve* cv = graph_.findCurveMutable(cid)) cv->endTip = tip;
        }
        for (uint32_t aid : overlay_.sel.arrows) {
            if (ReactionArrow* ar = graph_.findArrowMutable(aid)) {
                if (ar->kind == ArrowKind::Retrosynthetic || ar->kind == ArrowKind::Equilibrium) ar->kind = ArrowKind::BezierFull;
                ar->endTip = tip;
            }
        }
    }
    emit strokeStateChanged();
    emit sceneChanged();
}

void ChemCanvasController::setActiveStrokePattern(StrokePattern pat) {
    activeStrokePattern_ = pat;
    bool hasSel = !overlay_.sel.curves.empty() || !overlay_.sel.arrows.empty() ||
                  !overlay_.sel.boxes.empty() || !overlay_.sel.bonds.empty();
    if (hasSel) {
        undo_.pushState(graph_);
        for (uint32_t cid : overlay_.sel.curves) {
            if (PenCurve* cv = graph_.findCurveMutable(cid)) cv->pattern = pat;
        }
        for (uint32_t aid : overlay_.sel.arrows) {
            if (ReactionArrow* ar = graph_.findArrowMutable(aid)) ar->pattern = pat;
        }
        for (uint32_t bxid : overlay_.sel.boxes) {
            if (FrameBox* bx = graph_.findBoxMutable(bxid)) {
                bx->pattern = pat;
                bx->dashed = (pat == StrokePattern::Dashed || pat == StrokePattern::Dotted);
            }
        }
        for (uint32_t bid : overlay_.sel.bonds) {
            if (Bond* b = graph_.findBondMutable(bid)) {
                if (pat == StrokePattern::Dashed || pat == StrokePattern::Dotted) {
                    b->order = BondOrder::Single;
                    b->stereo = BondStereo::Dashed;
                } else if (pat == StrokePattern::Wavy) {
                    b->order = BondOrder::Single;
                    b->stereo = BondStereo::Wavy;
                } else if (b->stereo == BondStereo::Dashed || b->stereo == BondStereo::Wavy) {
                    b->stereo = BondStereo::Plain;
                }
            }
        }
    }
    emit strokeStateChanged();
    emit sceneChanged();
}

void ChemCanvasController::setSelectionOrGlobalLineWidth(float widthPt) {
    widthPt = std::clamp(widthPt, 0.15f, 6.0f);
    activeStrokeWidthPt_ = widthPt;
    bool hasTarget = !overlay_.sel.bonds.empty() || !overlay_.sel.arrows.empty() ||
                     !overlay_.sel.curves.empty() || !overlay_.sel.boxes.empty() ||
                     !overlay_.sel.brackets.empty() || !overlay_.sel.symbols.empty();
    undo_.pushState(graph_);
    if (hasTarget) {
        for (uint32_t bid : overlay_.sel.bonds)     if (Bond* b = graph_.findBondMutable(bid)) b->customLineWidthPt = widthPt;
        for (uint32_t aid : overlay_.sel.arrows)    if (ReactionArrow* ar = graph_.findArrowMutable(aid)) ar->customLineWidthPt = widthPt;
        for (uint32_t cid : overlay_.sel.curves)    if (PenCurve* cv = graph_.findCurveMutable(cid)) cv->lineWidthPt = widthPt;
        for (uint32_t bxid : overlay_.sel.boxes)    if (FrameBox* bx = graph_.findBoxMutable(bxid)) bx->lineWidthPt = widthPt;
        for (uint32_t brid : overlay_.sel.brackets) if (BracketAnnotation* br = graph_.findBracketMutable(brid)) br->lineWidthPt = widthPt;
        for (uint32_t sid : overlay_.sel.symbols)   if (ChemSymbolAnnotation* s = graph_.findSymbolMutable(sid)) s->lineWidthPt = widthPt;
    } else {
        style_.lineWidthPt = widthPt;
    }
    emit strokeStateChanged();
    emit sceneChanged();
}

void ChemCanvasController::setActiveInkColor(ColorRGBA c) {
    activeInkColor_ = c;
    if (!overlay_.sel.empty()) {
        undo_.pushState(graph_);
        for (uint32_t aid : overlay_.sel.atoms)     if (Atom* a = graph_.findAtomMutable(aid)) a->customColor = c;
        for (uint32_t bid : overlay_.sel.bonds)     if (Bond* b = graph_.findBondMutable(bid)) b->customColor = c;
        for (uint32_t arid : overlay_.sel.arrows)   if (ReactionArrow* ar = graph_.findArrowMutable(arid)) ar->customColor = c;
        for (uint32_t cvid : overlay_.sel.curves)   if (PenCurve* cv = graph_.findCurveMutable(cvid)) cv->color = c;
        for (uint32_t bxid : overlay_.sel.boxes)    if (FrameBox* bx = graph_.findBoxMutable(bxid)) bx->borderColor = c;
        for (uint32_t brid : overlay_.sel.brackets) if (BracketAnnotation* br = graph_.findBracketMutable(brid)) br->color = c;
        for (uint32_t tcid : overlay_.sel.captions) if (TextCaption* tc = graph_.findCaptionMutable(tcid)) tc->color = c;
        for (uint32_t sid : overlay_.sel.symbols)   if (ChemSymbolAnnotation* s = graph_.findSymbolMutable(sid)) s->color = c;
        for (uint32_t obid : overlay_.sel.orbitals) if (OrbitalAnnotation* ob = graph_.findOrbitalMutable(obid)) ob->posColor = {c.r, c.g, c.b, 0.78f};
        for (uint32_t tlcid : overlay_.sel.tlcPlates) {
            if (TlcPlateAnnotation* tp = graph_.findTlcPlateMutable(tlcid)) {
                for (auto& sp : tp->spots) sp.color = c;
            }
        }
    } else if (overlay_.hoverHit.kind == HitKind::Bond) {
        undo_.pushState(graph_);
        if (Bond* b = graph_.findBondMutable(overlay_.hoverHit.id)) b->customColor = c;
    } else if (overlay_.hoverHit.kind == HitKind::Curve) {
        undo_.pushState(graph_);
        if (PenCurve* cv = graph_.findCurveMutable(overlay_.hoverHit.id)) cv->color = c;
    } else if (overlay_.hoverHit.kind == HitKind::Atom) {
        undo_.pushState(graph_);
        if (Atom* a = graph_.findAtomMutable(overlay_.hoverHit.id)) a->customColor = c;
    } else if (overlay_.hoverHit.kind == HitKind::Symbol) {
        undo_.pushState(graph_);
        if (ChemSymbolAnnotation* s = graph_.findSymbolMutable(overlay_.hoverHit.id)) s->color = c;
    } else if (overlay_.hoverHit.kind == HitKind::Caption) {
        undo_.pushState(graph_);
        if (TextCaption* tc = graph_.findCaptionMutable(overlay_.hoverHit.id)) tc->color = c;
    } else if (overlay_.hoverHit.kind == HitKind::Orbital) {
        undo_.pushState(graph_);
        if (OrbitalAnnotation* ob = graph_.findOrbitalMutable(overlay_.hoverHit.id)) ob->posColor = {c.r, c.g, c.b, 0.78f};
    } else if (overlay_.hoverHit.kind == HitKind::TlcPlate && overlay_.hoverHit.subIndex >= 0 && overlay_.hoverHit.subIndex < TlcHitSub::LaneBase) {
        if (TlcPlateAnnotation* tp = graph_.findTlcPlateMutable(overlay_.hoverHit.id)) {
            if (overlay_.hoverHit.subIndex < int(tp->spots.size())) {
                undo_.pushState(graph_);
                tp->spots[size_t(overlay_.hoverHit.subIndex)].color = {c.r, c.g, c.b, 0.90f};
            }
        }
    }
    emit strokeStateChanged();
    emit sceneChanged();
}

void ChemCanvasController::setActiveRingFillColor(ColorRGBA c) {
    activeRingColor_ = c;
    overlay_.hoverRingPreviewColor = c;
    if (overlay_.sel.atoms.size() >= 3) {
        bool colored = false;
        std::unordered_set<uint32_t> processedBonds;
        for (uint32_t bid : overlay_.sel.bonds) {
            if (!processedBonds.insert(bid).second) continue;
            auto cyc = graph_.findSmallestRingForBond(bid);
            if (cyc.size() >= 3) {
                bool allIn = true;
                for (uint32_t aid : cyc) if (!overlay_.sel.atoms.count(aid)) { allIn = false; break; }
                if (allIn) {
                    if (!colored) { undo_.pushState(graph_); colored = true; }
                    graph_.setOrUpdateRingFill(cyc, c, activeRingStyle_);
                }
            }
        }
    }
    emit sceneChanged();
}

void ChemCanvasController::setActiveRingFillStyle(FillStyle st) {
    if (st == FillStyle::None) st = FillStyle::Solid;
    activeRingStyle_ = st;
    // Restyle the filled rings fully inside the current selection
    if (overlay_.sel.atoms.size() >= 3) {
        bool changed = false;
        for (const auto& rf : graph_.ringFills()) {
            bool allIn = !rf.atomIds.empty();
            for (uint32_t aid : rf.atomIds) if (!overlay_.sel.atoms.count(aid)) { allIn = false; break; }
            if (!allIn || rf.style == st) continue;
            if (!changed) { undo_.pushState(graph_); changed = true; }
            if (RingFill* mrf = graph_.findRingFillMutable(rf.id)) mrf->style = st;
        }
        if (changed) graph_.bumpRevision();
    }
    emit sceneChanged();
}

void ChemCanvasController::setActiveHighlightColor(ColorRGBA c, bool applyToSelection) {
    activeHighlightColor_ = c;
    if (applyToSelection && (!overlay_.sel.atoms.empty() || !overlay_.sel.bonds.empty())) {
        undo_.pushState(graph_);
        for (uint32_t aid : overlay_.sel.atoms) {
            if (Atom* a = graph_.findAtomMutable(aid)) a->highlightColor = c;
        }
        for (uint32_t bid : overlay_.sel.bonds) {
            if (Bond* b = graph_.findBondMutable(bid)) b->highlightColor = c;
        }
        emit statusMessageRequested(i18n::tr(language_, "已为选中的分子骨架与原子名添加荧光高亮（导出/复制 PPT 透明底亦无拼接黑斑）"));
        emit sceneChanged();
    }
}

void ChemCanvasController::clearHighlightOnSelection() {
    undo_.pushState(graph_);
    bool targetSel = !overlay_.sel.atoms.empty() || !overlay_.sel.bonds.empty();
    for (const auto& a : graph_.atoms()) {
        if (!targetSel || overlay_.sel.atoms.count(a.id)) {
            if (Atom* ma = graph_.findAtomMutable(a.id)) ma->highlightColor.reset();
        }
    }
    for (const auto& b : graph_.bonds()) {
        if (!targetSel || overlay_.sel.bonds.count(b.id)) {
            if (Bond* mb = graph_.findBondMutable(b.id)) mb->highlightColor.reset();
        }
    }
    emit statusMessageRequested(i18n::tr(language_, "已清除荧光高亮标记"));
    emit sceneChanged();
}

void ChemCanvasController::setSelectionFontFamily(const std::string& family) {
    if (family.empty()) return;
    bool hasSel = !overlay_.sel.atoms.empty() || !overlay_.sel.captions.empty() || !overlay_.sel.stoichiometryTables.empty();
    if (hasSel) {
        undo_.pushState(graph_);
        for (uint32_t aid : overlay_.sel.atoms) {
            if (Atom* a = graph_.findAtomMutable(aid)) a->customFontFamily = family;
        }
        for (uint32_t cid : overlay_.sel.captions) {
            if (TextCaption* tc = graph_.findCaptionMutable(cid)) tc->fontFamily = family;
        }
        for (uint32_t stid : overlay_.sel.stoichiometryTables) {
            if (StoichiometryTableAnnotation* st = graph_.findStoichiometryTableMutable(stid)) {
                st->fontFamily = family;
                autoSizeStoichiometryTableRect(*st, {st->rect.minX, st->rect.minY}, family);
            }
        }
        graph_.syncAttachedSymbols(style_.fontFamily, style_.fontSizePt, overlay_.autoFormulaSubscript);
        spatial_.syncWithGraph(graph_);
        recomputeSelectionFrame(true);
    } else if (overlay_.hoverHit.kind == HitKind::Atom) {
        undo_.pushState(graph_);
        if (Atom* a = graph_.findAtomMutable(overlay_.hoverHit.id)) a->customFontFamily = family;
        graph_.syncAttachedSymbols(style_.fontFamily, style_.fontSizePt, overlay_.autoFormulaSubscript);
        spatial_.syncWithGraph(graph_);
    } else if (overlay_.hoverHit.kind == HitKind::Caption) {
        undo_.pushState(graph_);
        if (TextCaption* tc = graph_.findCaptionMutable(overlay_.hoverHit.id)) tc->fontFamily = family;
    } else if (overlay_.hoverHit.kind == HitKind::StoichiometryTable) {
        undo_.pushState(graph_);
        if (StoichiometryTableAnnotation* st = graph_.findStoichiometryTableMutable(overlay_.hoverHit.id)) {
            st->fontFamily = family;
            autoSizeStoichiometryTableRect(*st, {st->rect.minX, st->rect.minY}, family);
            spatial_.syncWithGraph(graph_);
        }
    } else {
        activeTextFontFamily_ = family;
    }
    emit selectionTypographyChanged();
    emit sceneChanged();
}

std::string ChemCanvasController::activeOrSelectedFontFamily() const {
    for (uint32_t stid : overlay_.sel.stoichiometryTables) {
        if (const StoichiometryTableAnnotation* st = graph_.findStoichiometryTable(stid)) {
            return st->fontFamily.empty() ? std::string("Arial") : st->fontFamily;
        }
    }
    for (uint32_t cid : overlay_.sel.captions) {
        if (const TextCaption* tc = graph_.findCaption(cid)) {
            return tc->fontFamily.empty() ? style_.fontFamily : tc->fontFamily;
        }
    }
    for (uint32_t aid : overlay_.sel.atoms) {
        if (const Atom* a = graph_.findAtom(aid)) {
            return a->customFontFamily.empty() ? style_.fontFamily : a->customFontFamily;
        }
    }
    return activeTextFontFamily_.empty() ? style_.fontFamily : activeTextFontFamily_;
}

void ChemCanvasController::setSelectionFontSizeOrScale(float sizePt) {
    sizePt = std::clamp(sizePt, 4.0f, 48.0f);
    bool hasSel = !overlay_.sel.atoms.empty() || !overlay_.sel.captions.empty() ||
                  !overlay_.sel.symbols.empty() || !overlay_.sel.orbitals.empty() ||
                  !overlay_.sel.stoichiometryTables.empty();
    if (hasSel) {
        undo_.pushState(graph_);
        for (uint32_t aid : overlay_.sel.atoms) {
            if (Atom* a = graph_.findAtomMutable(aid)) a->customFontSizePt = sizePt;
        }
        for (uint32_t cid : overlay_.sel.captions) {
            if (TextCaption* tc = graph_.findCaptionMutable(cid)) tc->fontSizePt = sizePt;
        }
        for (uint32_t sid : overlay_.sel.symbols) {
            if (ChemSymbolAnnotation* s = graph_.findSymbolMutable(sid)) s->sizePt = sizePt;
        }
        for (uint32_t obid : overlay_.sel.orbitals) {
            if (OrbitalAnnotation* ob = graph_.findOrbitalMutable(obid)) ob->lengthPt = sizePt * 2.2f;
        }
        for (uint32_t stid : overlay_.sel.stoichiometryTables) {
            if (StoichiometryTableAnnotation* st = graph_.findStoichiometryTableMutable(stid)) {
                st->fontSizePt = std::clamp(sizePt, 6.0f, 18.0f);
                autoSizeStoichiometryTableRect(*st, {st->rect.minX, st->rect.minY}, style_.fontFamily);
            }
        }
        graph_.syncAttachedSymbols(style_.fontFamily, style_.fontSizePt, overlay_.autoFormulaSubscript);
        spatial_.syncWithGraph(graph_);
        recomputeSelectionFrame(true);
    } else if (overlay_.hoverHit.kind == HitKind::Atom) {
        undo_.pushState(graph_);
        if (Atom* a = graph_.findAtomMutable(overlay_.hoverHit.id)) a->customFontSizePt = sizePt;
        graph_.syncAttachedSymbols(style_.fontFamily, style_.fontSizePt, overlay_.autoFormulaSubscript);
        spatial_.syncWithGraph(graph_);
    } else if (overlay_.hoverHit.kind == HitKind::Caption) {
        undo_.pushState(graph_);
        if (TextCaption* tc = graph_.findCaptionMutable(overlay_.hoverHit.id)) tc->fontSizePt = sizePt;
    } else if (overlay_.hoverHit.kind == HitKind::Symbol) {
        undo_.pushState(graph_);
        if (ChemSymbolAnnotation* s = graph_.findSymbolMutable(overlay_.hoverHit.id)) s->sizePt = sizePt;
    } else if (overlay_.hoverHit.kind == HitKind::StoichiometryTable) {
        undo_.pushState(graph_);
        if (StoichiometryTableAnnotation* st = graph_.findStoichiometryTableMutable(overlay_.hoverHit.id)) {
            st->fontSizePt = std::clamp(sizePt, 6.0f, 18.0f);
            autoSizeStoichiometryTableRect(*st, {st->rect.minX, st->rect.minY}, style_.fontFamily);
            spatial_.syncWithGraph(graph_);
        }
    } else {
        activeTextFontSizePt_ = sizePt;
    }
    emit selectionTypographyChanged();
    emit sceneChanged();
}

float ChemCanvasController::activeOrSelectedFontSizePt() const {
    for (uint32_t stid : overlay_.sel.stoichiometryTables) {
        if (const StoichiometryTableAnnotation* st = graph_.findStoichiometryTable(stid)) return st->fontSizePt;
    }
    for (uint32_t sid : overlay_.sel.symbols) {
        if (const ChemSymbolAnnotation* s = graph_.findSymbol(sid)) return s->sizePt;
    }
    for (uint32_t cid : overlay_.sel.captions) {
        if (const TextCaption* tc = graph_.findCaption(cid)) return tc->fontSizePt;
    }
    for (uint32_t aid : overlay_.sel.atoms) {
        if (const Atom* a = graph_.findAtom(aid)) {
            return (a->customFontSizePt > 1.0f) ? a->customFontSizePt : style_.fontSizePt;
        }
    }
    for (uint32_t obid : overlay_.sel.orbitals) {
        if (const OrbitalAnnotation* ob = graph_.findOrbital(obid)) return ob->lengthPt / 2.2f;
    }
    return (activeTextFontSizePt_ > 1.0f) ? activeTextFontSizePt_ : style_.fontSizePt;
}

void ChemCanvasController::toggleSelectionBold() {
    bool newBold = !isSelectionBold();
    bool hasSel = !overlay_.sel.atoms.empty() || !overlay_.sel.captions.empty();
    if (!hasSel && overlay_.hoverHit.kind != HitKind::Atom && overlay_.hoverHit.kind != HitKind::Caption) return;
    undo_.pushState(graph_);
    if (hasSel) {
        for (uint32_t aid : overlay_.sel.atoms)     if (Atom* a = graph_.findAtomMutable(aid)) a->bold = newBold;
        for (uint32_t cid : overlay_.sel.captions)  if (TextCaption* tc = graph_.findCaptionMutable(cid)) tc->bold = newBold;
    } else if (overlay_.hoverHit.kind == HitKind::Atom) {
        if (Atom* a = graph_.findAtomMutable(overlay_.hoverHit.id)) a->bold = !a->bold;
    } else if (overlay_.hoverHit.kind == HitKind::Caption) {
        if (TextCaption* tc = graph_.findCaptionMutable(overlay_.hoverHit.id)) tc->bold = !tc->bold;
    }
    graph_.syncAttachedSymbols(style_.fontFamily, style_.fontSizePt, overlay_.autoFormulaSubscript);
    emit selectionTypographyChanged();
    emit sceneChanged();
}

bool ChemCanvasController::isSelectionBold() const {
    for (uint32_t cid : overlay_.sel.captions) if (const auto* tc = graph_.findCaption(cid)) return tc->bold;
    for (uint32_t aid : overlay_.sel.atoms)    if (const auto* a = graph_.findAtom(aid)) return a->bold;
    return false;
}

void ChemCanvasController::toggleSelectionItalic() {
    bool newIt = !isSelectionItalic();
    bool hasSel = !overlay_.sel.atoms.empty() || !overlay_.sel.captions.empty();
    if (!hasSel && overlay_.hoverHit.kind != HitKind::Atom && overlay_.hoverHit.kind != HitKind::Caption) return;
    undo_.pushState(graph_);
    if (hasSel) {
        for (uint32_t aid : overlay_.sel.atoms)     if (Atom* a = graph_.findAtomMutable(aid)) a->italic = newIt;
        for (uint32_t cid : overlay_.sel.captions)  if (TextCaption* tc = graph_.findCaptionMutable(cid)) tc->italic = newIt;
    } else if (overlay_.hoverHit.kind == HitKind::Atom) {
        if (Atom* a = graph_.findAtomMutable(overlay_.hoverHit.id)) a->italic = !a->italic;
    } else if (overlay_.hoverHit.kind == HitKind::Caption) {
        if (TextCaption* tc = graph_.findCaptionMutable(overlay_.hoverHit.id)) tc->italic = !tc->italic;
    }
    graph_.syncAttachedSymbols(style_.fontFamily, style_.fontSizePt, overlay_.autoFormulaSubscript);
    emit selectionTypographyChanged();
    emit sceneChanged();
}

bool ChemCanvasController::isSelectionItalic() const {
    for (uint32_t cid : overlay_.sel.captions) if (const auto* tc = graph_.findCaption(cid)) return tc->italic;
    for (uint32_t aid : overlay_.sel.atoms)    if (const auto* a = graph_.findAtom(aid)) return a->italic;
    return false;
}

void ChemCanvasController::setSelectionScriptMode(TextScriptMode mode) {
    TextScriptMode target = (selectionScriptMode() == mode) ? TextScriptMode::Normal : mode;
    bool hasSel = !overlay_.sel.atoms.empty() || !overlay_.sel.captions.empty();
    if (!hasSel && overlay_.hoverHit.kind != HitKind::Atom && overlay_.hoverHit.kind != HitKind::Caption) return;
    undo_.pushState(graph_);
    if (hasSel) {
        for (uint32_t aid : overlay_.sel.atoms)     if (Atom* a = graph_.findAtomMutable(aid)) a->scriptMode = target;
        for (uint32_t cid : overlay_.sel.captions)  if (TextCaption* tc = graph_.findCaptionMutable(cid)) tc->scriptMode = target;
    } else if (overlay_.hoverHit.kind == HitKind::Atom) {
        if (Atom* a = graph_.findAtomMutable(overlay_.hoverHit.id)) a->scriptMode = target;
    } else if (overlay_.hoverHit.kind == HitKind::Caption) {
        if (TextCaption* tc = graph_.findCaptionMutable(overlay_.hoverHit.id)) tc->scriptMode = target;
    }
    graph_.syncAttachedSymbols(style_.fontFamily, style_.fontSizePt, overlay_.autoFormulaSubscript);
    emit selectionTypographyChanged();
    emit sceneChanged();
}

TextScriptMode ChemCanvasController::selectionScriptMode() const {
    for (uint32_t cid : overlay_.sel.captions) if (const auto* tc = graph_.findCaption(cid)) return tc->scriptMode;
    for (uint32_t aid : overlay_.sel.atoms)    if (const auto* a = graph_.findAtom(aid)) return a->scriptMode;
    return TextScriptMode::Normal;
}

void ChemCanvasController::setAutoFormulaSubscript(bool enabled) {
    overlay_.autoFormulaSubscript = enabled;
    if (!overlay_.sel.atoms.empty() || !overlay_.sel.captions.empty()) {
        undo_.pushState(graph_);
        for (uint32_t aid : overlay_.sel.atoms) {
            if (Atom* a = graph_.findAtomMutable(aid)) a->autoSubscriptOverride = enabled;
        }
        for (uint32_t cid : overlay_.sel.captions) {
            if (TextCaption* tc = graph_.findCaptionMutable(cid)) tc->autoFormulaSubscript = enabled;
        }
    }
    graph_.syncAttachedSymbols(style_.fontFamily, style_.fontSizePt, overlay_.autoFormulaSubscript);
    emit selectionTypographyChanged();
    emit sceneChanged();
}

void ChemCanvasController::setBondSubMode(BondOrder order, BondStereo stereo) {
    commitPendingSplineCurve();
    bondSubOrder_ = order;
    bondSubStereo_ = stereo;
    overlay_.rubberBondOrder = order;
    overlay_.rubberBondStereo = stereo;
    tool_ = ActiveTool::DrawBond;
    updateHoverState(lastCursorDocPt_);
    emit toolStateChanged();
    emit sceneChanged();
}

void ChemCanvasController::setRingSubMode(int ringSize, bool aromatic, RingTemplateKind tpl) {
    commitPendingSplineCurve();
    ringSubSize_ = std::clamp(ringSize, 3, 10);
    ringSubAromatic_ = aromatic;
    ringTplKind_ = tpl;
    tool_ = ActiveTool::DrawRing;
    updateHoverState(lastCursorDocPt_);
    emit toolStateChanged();
    emit sceneChanged();
}

void ChemCanvasController::setArrowSubKind(ArrowKind k) {
    commitPendingSplineCurve();
    arrowSubKind_ = k;
    arrowArcSweepRad_ = 0.0f;
    arrowArcHasHead_ = (k != ArrowKind::SmoothCurve);
    arrowArcFlipDefault_ = false;
    arrowCurveCounterClockwise_ = false;
    arrowPusherDots_ = 0;
    if (k == ArrowKind::Straight && activeEndTip_ == ArrowTipStyle::None && activeStartTip_ == ArrowTipStyle::None) {
        activeEndTip_ = ArrowTipStyle::Full;
    }
    tool_ = ActiveTool::DrawArrow;
    emit toolStateChanged();
    emit strokeStateChanged();
    emit sceneChanged();
}

void ChemCanvasController::setArrowArcSubMode(float sweepRad, bool withArrowHead, StrokePattern linePat, bool defaultFlip) {
    commitPendingSplineCurve();
    arrowArcSweepRad_ = std::max(0.0f, sweepRad);
    arrowArcHasHead_ = withArrowHead;
    arrowArcFlipDefault_ = defaultFlip;
    arrowCurveCounterClockwise_ = false;
    arrowPusherDots_ = 0;
    arrowSubKind_ = (arrowArcSweepRad_ > 0.05f) ? ArrowKind::CircularArc : ArrowKind::Straight;
    activeStrokePattern_ = linePat;
    if (!withArrowHead) {
        activeStartTip_ = ArrowTipStyle::None;
        activeEndTip_ = ArrowTipStyle::None;
    } else if (activeEndTip_ == ArrowTipStyle::None) {
        activeEndTip_ = ArrowTipStyle::Full;
    }
    tool_ = ActiveTool::DrawArrow;
    emit toolStateChanged();
    emit strokeStateChanged();
    emit sceneChanged();
}

void ChemCanvasController::setArrowPusherSubMode(ArrowKind k, uint8_t pusherDots, bool counterClockwise) {
    commitPendingSplineCurve();
    arrowSubKind_ = k;
    arrowArcSweepRad_ = 0.0f;
    arrowArcHasHead_ = true;
    arrowArcFlipDefault_ = false;
    arrowCurveCounterClockwise_ = counterClockwise;
    arrowPusherDots_ = pusherDots;
    activeStartTip_ = ArrowTipStyle::None;
    if (k == ArrowKind::BezierFishhookLeft) activeEndTip_ = ArrowTipStyle::FishhookLeft;
    else if (k == ArrowKind::BezierFishhookRight) activeEndTip_ = ArrowTipStyle::FishhookRight;
    else activeEndTip_ = ArrowTipStyle::Full;
    tool_ = ActiveTool::DrawArrow;
    emit toolStateChanged();
    emit strokeStateChanged();
    emit sceneChanged();
}

void ChemCanvasController::setSelectionOrGlobalArrowHeadScale(float scale) {
    scale = std::clamp(scale, 0.35f, 4.50f);
    activeArrowHeadScale_ = scale;
    if (!overlay_.sel.arrows.empty() || !overlay_.sel.curves.empty()) {
        undo_.pushState(graph_);
        for (uint32_t arid : overlay_.sel.arrows) {
            if (ReactionArrow* ar = graph_.findArrowMutable(arid)) ar->headScale = scale;
        }
        for (uint32_t cvid : overlay_.sel.curves) {
            if (PenCurve* cv = graph_.findCurveMutable(cvid)) cv->headScale = scale;
        }
        spatial_.syncWithGraph(graph_);
    }
    emit strokeStateChanged();
    emit sceneChanged();
}

float ChemCanvasController::activeOrSelectedArrowHeadScale() const {
    for (uint32_t arid : overlay_.sel.arrows) {
        if (const ReactionArrow* ar = graph_.findArrow(arid)) return ar->headScale;
    }
    for (uint32_t cvid : overlay_.sel.curves) {
        if (const PenCurve* cv = graph_.findCurve(cvid)) return cv->headScale;
    }
    return activeArrowHeadScale_;
}

void ChemCanvasController::setBoxDashedMode(bool dashed) {
    setBoxVariant(BoxShapeKind::RoundedRect, dashed ? BoxVisualStyle::Dashed : BoxVisualStyle::Plain);
}

void ChemCanvasController::setBoxVariant(BoxShapeKind shape, BoxVisualStyle visStyle) {
    commitPendingSplineCurve();
    boxSubShape_ = shape;
    boxSubVisStyle_ = visStyle;
    boxSubDashed_ = (visStyle == BoxVisualStyle::Dashed);
    activeStrokePattern_ = boxSubDashed_ ? StrokePattern::Dashed : StrokePattern::Solid;
    tool_ = ActiveTool::DrawFrameBox;
    emit toolStateChanged();
    emit strokeStateChanged();
    emit sceneChanged();
}

void ChemCanvasController::setBracketSuperscriptMode(const std::string& sup, const std::string& sub, BracketStyle style) {
    commitPendingSplineCurve();
    bracketStyle_ = style;
    bracketSup_ = sup;
    bracketSub_ = sub;
    tool_ = ActiveTool::DrawBracket;
    emit toolStateChanged();
    emit sceneChanged();
}

void ChemCanvasController::setSymbolSubKind(ChemSymbolKind k) {
    commitPendingSplineCurve();
    symbolSubKind_ = k;
    counterStyle_ = CounterStyle::None;
    tool_ = ActiveTool::PlaceSymbol;
    emit toolStateChanged();
    emit sceneChanged();
}

void ChemCanvasController::setCounterSubMode(CounterStyle cs, bool resetCounter) {
    commitPendingSplineCurve();
    if (resetCounter || counterStyle_ != cs) nextCounterIndex_ = 1;
    counterStyle_ = cs;
    tool_ = ActiveTool::PlaceSymbol;
    emit toolStateChanged();
    emit sceneChanged();
}

void ChemCanvasController::setOrbitalSubKind(OrbitalKind k) {
    uint8_t defaultMask = 0x01;
    if (k == OrbitalKind::DOrbitalClover || k == OrbitalKind::DZ2Collar) defaultMask = 0x05;
    else if (k == OrbitalKind::FRosette6) defaultMask = 0x15;
    else if (k == OrbitalKind::FZ3DoubleCollar) defaultMask = 0x06;
    setOrbitalVariant(k, true, defaultMask);
}

void ChemCanvasController::setOrbitalVariant(OrbitalKind k, bool shaded, uint8_t phaseMask) {
    commitPendingSplineCurve();
    orbitalSubKind_ = k;
    orbitalSubShaded_ = shaded;
    orbitalSubPhaseMask_ = phaseMask;
    tool_ = ActiveTool::DrawOrbital;
    emit toolStateChanged();
    emit sceneChanged();
}

void ChemCanvasController::activateCustomTemplateTool(const ChemGraph& tplGraph, uint32_t attachAtomId, uint32_t attachBondId, const QString& displayName) {
    commitPendingSplineCurve();
    activeCustomTemplate_ = tplGraph;
    customTplAttachAtomId_ = attachAtomId;
    customTplAttachBondId_ = attachBondId;
    customTplName_ = displayName;
    tool_ = ActiveTool::StampCustomTemplate;
    updateHoverState(lastCursorDocPt_);
    emit toolStateChanged();
    emit statusMessageRequested(i18n::tr(language_, "模板接点工具 [%1]：悬停画布原子接枝生长，悬停化学键外法向并环融合，点击空白处直接盖章").arg(displayName));
    emit sceneChanged();
}

void ChemCanvasController::applyBondStyleToSelection(BondOrder order, BondStereo stereo) {
    if (overlay_.sel.bonds.empty()) return;
    undo_.pushState(graph_);
    for (uint32_t bid : overlay_.sel.bonds) {
        if (Bond* b = graph_.findBondMutable(bid)) {
            b->stereo = stereoForOrderChange(*b, order, stereo);
            b->order = order;
        }
    }
    IoChemBridge::refreshAutoCIP(graph_, style_.fontSizePt);
    spatial_.syncWithGraph(graph_);
    emit sceneChanged();
}

void ChemCanvasController::applyJournalPreset(JournalPreset preset, bool rescaleExistingMolecules) {
    undo_.pushState(graph_);
    ColorRGBA prevDefault = style_.defaultInkColor;
    style_ = StyleSheet::fromPreset(preset);
    style_.defaultInkColor = prevDefault;
    activeStrokeWidthPt_ = style_.lineWidthPt;
    if (rescaleExistingMolecules) {
        graph_.rescaleBondLengths({}, style_.fixedBondLengthPt);
    }
    spatial_.syncWithGraph(graph_);
    recomputeSelectionFrame();
    emit strokeStateChanged();
    emit statusMessageRequested(i18n::tr(language_, "已切换绘图规范: %1").arg(QString::fromStdString(style_.name)));
    emit sceneChanged();
}

void ChemCanvasController::setSelectionOrGlobalBondLength(float lengthPt) {
    lengthPt = std::clamp(lengthPt, 5.0f, 60.0f);
    // Resolve BOTH 1 selected bond AND 2 selected bonded atoms to scaffold-preserving single-bond adjustment!
    uint32_t singleBondTarget = 0;
    if (overlay_.sel.bonds.size() == 1 && overlay_.sel.atoms.size() <= 2) {
        singleBondTarget = *overlay_.sel.bonds.begin();
    } else if (overlay_.sel.atoms.size() == 2 && overlay_.sel.bonds.empty()) {
        auto it = overlay_.sel.atoms.begin();
        uint32_t u = *it++;
        uint32_t v = *it;
        if (const Bond* b = graph_.findBondBetween(u, v)) singleBondTarget = b->id;
    }

    undo_.pushState(graph_);
    if (singleBondTarget != 0) {
        graph_.setSingleBondLength(singleBondTarget, lengthPt);
    } else if (!overlay_.sel.atoms.empty()) {
        std::vector<uint32_t> sel(overlay_.sel.atoms.begin(), overlay_.sel.atoms.end());
        graph_.rescaleBondLengths(sel, lengthPt);
    } else {
        style_.fixedBondLengthPt = lengthPt;
        graph_.rescaleBondLengths({}, lengthPt);
    }
    spatial_.syncWithGraph(graph_);
    recomputeSelectionFrame();
    emit sceneChanged();
}

bool ChemCanvasController::selectedBondAngleDeg(float& outDeg) const {
    uint32_t a = 0, b = 0, c = 0;
    return graph_.findSelectedBondAngleTriplet(overlay_.sel.atoms, a, b, c, &outDeg);
}

bool ChemCanvasController::setSelectedBondAngleDeg(float targetDeg) {
    uint32_t a = 0, b = 0, c = 0;
    float cur = 0.0f;
    if (!graph_.findSelectedBondAngleTriplet(overlay_.sel.atoms, a, b, c, &cur)) return false;
    targetDeg = std::clamp(targetDeg, 5.0f, 179.5f);
    if (std::abs(targetDeg - cur) < 0.02f) return false;
    undo_.pushState(graph_);
    if (!graph_.setBondAngleDeg(a, b, c, targetDeg)) return false;
    IoChemBridge::refreshAutoCIP(graph_, style_.fontSizePt);
    spatial_.syncWithGraph(graph_);
    recomputeSelectionFrame(true);
    emit sceneChanged();
    return true;
}

static ArrowTipStyle swapFishhookTipStyle(ArrowTipStyle ts) {
    if (ts == ArrowTipStyle::FishhookLeft) return ArrowTipStyle::FishhookRight;
    if (ts == ArrowTipStyle::FishhookRight) return ArrowTipStyle::FishhookLeft;
    return ts;
}

static bool flipSelectionAlongAxis(ChemGraph& graph,
                                   UndoStack& undo,
                                   const GraphSelectionSet& sel,
                                   const StyleSheet& style,
                                   bool horizontal,
                                   i18n::Language language,
                                   QString* outError = nullptr) {
    std::unordered_set<uint32_t> effAtomSet = sel.atoms;
    for (uint32_t bid : sel.bonds) {
        if (const Bond* b = graph.findBond(bid)) {
            effAtomSet.insert(b->atomA);
            effAtomSet.insert(b->atomB);
        }
    }

    bool init = false;
    Rect2D bounds{};
    auto includePt = [&](Vec2 p) {
        if (!std::isfinite(p.x) || !std::isfinite(p.y)) return;
        if (!init) { bounds = {p.x, p.y, p.x, p.y}; init = true; }
        else bounds.include(p);
    };
    auto includeRect = [&](const Rect2D& r) {
        // Accept finite degenerate line/point bounds (e.g. a single horizontal or vertical straight arrow).
        if (!std::isfinite(r.minX) || !std::isfinite(r.minY) ||
            !std::isfinite(r.maxX) || !std::isfinite(r.maxY) ||
            r.minX > r.maxX || r.minY > r.maxY) {
            return;
        }
        includePt({r.minX, r.minY});
        includePt({r.maxX, r.maxY});
    };

    for (uint32_t aid : effAtomSet) {
        if (const Atom* a = graph.findAtom(aid)) includePt(a->pos);
    }
    for (uint32_t arid : sel.arrows) {
        if (const ReactionArrow* ar = graph.findArrow(arid)) includeRect(estimateArrowBounds(*ar));
    }
    for (uint32_t cvid : sel.curves) {
        if (const PenCurve* cv = graph.findCurve(cvid)) {
            for (const Vec2& p : cv->anchors) includePt(p);
        }
    }
    for (uint32_t bxid : sel.boxes) {
        if (const FrameBox* bx = graph.findBox(bxid)) includeRect(bx->rect);
    }
    for (uint32_t brid : sel.brackets) {
        if (const BracketAnnotation* br = graph.findBracket(brid)) includeRect(br->rect);
    }
    for (uint32_t tcid : sel.captions) {
        if (const TextCaption* tc = graph.findCaption(tcid)) includeRect(estimateCaptionWorldBounds(*tc));
    }
    for (uint32_t sid : sel.symbols) {
        if (const ChemSymbolAnnotation* s = graph.findSymbol(sid)) {
            const float rad = std::max(4.5f, s->sizePt * 0.55f);
            includeRect({s->pos.x - rad, s->pos.y - rad, s->pos.x + rad, s->pos.y + rad});
        }
    }
    for (uint32_t obid : sel.orbitals) {
        if (const OrbitalAnnotation* ob = graph.findOrbital(obid)) {
            includeRect({ob->center.x - ob->lengthPt, ob->center.y - ob->lengthPt,
                         ob->center.x + ob->lengthPt, ob->center.y + ob->lengthPt});
        }
    }
    for (uint32_t tlcid : sel.tlcPlates) {
        if (const TlcPlateAnnotation* tp = graph.findTlcPlate(tlcid)) includeRect(tp->rect);
    }
    for (uint32_t stid : sel.stoichiometryTables) {
        if (const StoichiometryTableAnnotation* st = graph.findStoichiometryTable(stid)) {
            includeRect(computeStoichiometryTableLayout(*st, style.fontFamily).totalBoundsWithHeaders);
        }
    }
    for (uint32_t imid : sel.images) {
        if (const CanvasImageAnnotation* im = graph.findImage(imid)) {
            includeRect(im->rotatedWorldBounds());
        }
    }
    if (!init) return false;

    // Prepare and validate every mirrored image blob BEFORE pushing Undo or mutating any graph state!
    std::unordered_map<uint32_t, std::shared_ptr<const CanvasImageBlob>> preparedImages;
    for (uint32_t imid : sel.images) {
        const CanvasImageAnnotation* im = graph.findImage(imid);
        if (!im) continue;
        if (!im->blob || im->blob->encodedBytes.empty()) {
            // Opaque non-raster embedded object (e.g. WindowsMetafile/OLE) cannot be pixel-mirrored; abort cleanly!
            if (outError) *outError = i18n::tr(language, "选区包含无法镜像翻转的嵌入对象，操作已取消");
            return false;
        }
        QImage decoded = ClipboardCodec::decodeImageBlobForPainter(im->blob, /*maxDimensionPx=*/0);
        if (decoded.isNull()) {
            if (outError) *outError = i18n::tr(language, "图片解码失败，无法执行镜像翻转");
            return false;
        }
#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
        QImage flipped = decoded.flipped(horizontal ? Qt::Horizontal : Qt::Vertical);
#else
        QImage flipped = decoded.mirrored(horizontal, !horizontal);
#endif
        auto newBlob = encodeDerivedImageBlob(std::move(flipped), im->blob, outError);
        if (!newBlob || newBlob->encodedBytes.empty()) {
            return false;
        }
        preparedImages[imid] = std::move(newBlob);
    }

    undo.pushState(graph);

    const float mirrorX = (bounds.minX + bounds.maxX) * 0.5f;
    const float mirrorY = (bounds.minY + bounds.maxY) * 0.5f;
    auto mirrorPt = [&](Vec2 p) -> Vec2 {
        return horizontal ? Vec2{2.0f * mirrorX - p.x, p.y} : Vec2{p.x, 2.0f * mirrorY - p.y};
    };
    auto mirrorRect = [&](Rect2D r) -> Rect2D {
        if (horizontal) {
            return {2.0f * mirrorX - r.maxX, r.minY, 2.0f * mirrorX - r.minX, r.maxY};
        }
        return {r.minX, 2.0f * mirrorY - r.maxY, r.maxX, 2.0f * mirrorY - r.minY};
    };

    if (!effAtomSet.empty()) {
        std::vector<uint32_t> atomVec(effAtomSet.begin(), effAtomSet.end());
        if (horizontal) graph.flipAtomsHorizontal(atomVec, mirrorX, &sel.symbols);
        else graph.flipAtomsVertical(atomVec, mirrorY, &sel.symbols);
        graph.syncAttachedSymbols(style.fontFamily, style.fontSizePt, true, true);
    }

    for (uint32_t arid : sel.arrows) {
        if (ReactionArrow* ar = graph.findArrowMutable(arid)) {
            ar->p0 = mirrorPt(ar->p0);
            ar->p1 = mirrorPt(ar->p1);
            ar->p2 = mirrorPt(ar->p2);
            ar->p3 = mirrorPt(ar->p3);
            if (ar->kind == ArrowKind::CircularArc) {
                ar->arcFlip = !ar->arcFlip;
            } else if (ar->kind == ArrowKind::BezierFishhookLeft) {
                ar->kind = ArrowKind::BezierFishhookRight;
            } else if (ar->kind == ArrowKind::BezierFishhookRight) {
                ar->kind = ArrowKind::BezierFishhookLeft;
            }
            ar->startTip = swapFishhookTipStyle(ar->startTip);
            ar->endTip = swapFishhookTipStyle(ar->endTip);
        }
    }

    for (uint32_t cvid : sel.curves) {
        if (PenCurve* cv = graph.findCurveMutable(cvid)) {
            for (Vec2& pt : cv->anchors) pt = mirrorPt(pt);
            cv->startTip = swapFishhookTipStyle(cv->startTip);
            cv->endTip = swapFishhookTipStyle(cv->endTip);
        }
    }

    for (uint32_t bxid : sel.boxes) {
        if (FrameBox* bx = graph.findBoxMutable(bxid)) {
            bx->rect = mirrorRect(bx->rect);
        }
    }

    for (uint32_t brid : sel.brackets) {
        if (BracketAnnotation* br = graph.findBracketMutable(brid)) {
            br->rect = mirrorRect(br->rect);
        }
    }

    for (uint32_t obid : sel.orbitals) {
        if (OrbitalAnnotation* ob = graph.findOrbitalMutable(obid)) {
            ob->center = mirrorPt(ob->center);
            ob->angleRad = std::remainder(horizontal ? (kPi - ob->angleRad) : (-ob->angleRad), 2.0f * kPi);
            if (ob->kind == OrbitalKind::DOrbitalClover) {
                uint8_t m = ob->phaseMask;
                const uint8_t b1 = (m >> 1) & 1u;
                const uint8_t b3 = (m >> 3) & 1u;
                m = uint8_t((m & ~uint8_t((1u << 1) | (1u << 3))) | (b3 << 1) | (b1 << 3));
                ob->phaseMask = m;
            } else if (ob->kind == OrbitalKind::FRosette6) {
                uint8_t m = ob->phaseMask;
                const uint8_t b1 = (m >> 1) & 1u, b5 = (m >> 5) & 1u;
                const uint8_t b2 = (m >> 2) & 1u, b4 = (m >> 4) & 1u;
                m = uint8_t((m & ~uint8_t((1u << 1) | (1u << 2) | (1u << 4) | (1u << 5))) |
                            (b5 << 1) | (b4 << 2) | (b2 << 4) | (b1 << 5));
                ob->phaseMask = m;
            }
        }
    }

    for (uint32_t sid : sel.symbols) {
        if (ChemSymbolAnnotation* s = graph.findSymbolMutable(sid)) {
            if (s->attachedAtomId != 0 && effAtomSet.count(s->attachedAtomId) > 0) continue;
            s->pos = mirrorPt(s->pos);
            s->angleRad = std::remainder(horizontal ? (kPi - s->angleRad) : (-s->angleRad), 2.0f * kPi);
            if (s->attachedAtomId != 0) {
                if (const Atom* att = graph.findAtom(s->attachedAtomId)) {
                    s->offsetFromAtom = s->pos - att->pos;
                }
            }
        }
    }

    // Use ChemGraph::arrowAnchorMidpoint so mirrored offsets match syncOwnedCaptions 100%!
    auto arrowMidAnchor = [&](uint32_t arId) -> std::optional<Vec2> {
        const ReactionArrow* ar = graph.findArrow(arId);
        if (!ar) return std::nullopt;
        return ChemGraph::arrowAnchorMidpoint(*ar);
    };

    // Reflect arrow-owned captions that were NOT explicitly selected (reflecting visual center, angle, and localOffsetPt)
    if (!sel.arrows.empty()) {
        for (const auto& c : graph.captions()) {
            if (sel.captions.count(c.id) > 0) continue;
            if ((c.ownerKind == CaptionOwnerKind::ArrowAbove || c.ownerKind == CaptionOwnerKind::ArrowBelow) &&
                sel.arrows.count(c.ownerId) > 0) {
                if (TextCaption* tc = graph.findCaptionMutable(c.id)) {
                    if (!horizontal) {
                        tc->ownerKind = (tc->ownerKind == CaptionOwnerKind::ArrowAbove)
                            ? CaptionOwnerKind::ArrowBelow : CaptionOwnerKind::ArrowAbove;
                    }
                    tc->angleRad = std::remainder(-tc->angleRad, 2.0f * kPi);
                    if (tc->hasCustomOffset) {
                        const Vec2 oldC = estimateCaptionRect(*tc).center();
                        const Vec2 newC = mirrorPt(oldC);
                        tc->pos += (newC - oldC);
                        if (auto mid = arrowMidAnchor(tc->ownerId)) {
                            tc->localOffsetPt = tc->pos - *mid;
                        }
                    }
                }
            }
        }
    }

    std::unordered_set<uint32_t> explicitlyFlippedCaptions;
    for (uint32_t tcid : sel.captions) {
        if (TextCaption* tc = graph.findCaptionMutable(tcid)) {
            if (tc->ownerKind == CaptionOwnerKind::StereoAtom && effAtomSet.count(tc->ownerId) > 0) {
                tc->angleRad = std::remainder(-tc->angleRad, 2.0f * kPi);
                continue;
            }
            if (tc->ownerKind == CaptionOwnerKind::StereoBond) {
                if (const Bond* b = graph.findBond(tc->ownerId);
                    b && effAtomSet.count(b->atomA) > 0 && effAtomSet.count(b->atomB) > 0) {
                    tc->angleRad = std::remainder(-tc->angleRad, 2.0f * kPi);
                    continue;
                }
            }
            const Vec2 oldC = estimateCaptionRect(*tc).center();
            const Vec2 newC = mirrorPt(oldC);
            tc->pos += (newC - oldC);
            tc->angleRad = std::remainder(-tc->angleRad, 2.0f * kPi);
            if ((tc->ownerKind == CaptionOwnerKind::ArrowAbove || tc->ownerKind == CaptionOwnerKind::ArrowBelow) &&
                sel.arrows.count(tc->ownerId) > 0) {
                if (!horizontal) {
                    tc->ownerKind = (tc->ownerKind == CaptionOwnerKind::ArrowAbove)
                        ? CaptionOwnerKind::ArrowBelow : CaptionOwnerKind::ArrowAbove;
                }
                if (auto mid = arrowMidAnchor(tc->ownerId)) {
                    tc->localOffsetPt = tc->pos - *mid;
                    tc->hasCustomOffset = true;
                }
            }
            explicitlyFlippedCaptions.insert(tcid);
        }
    }

    for (uint32_t tlcid : sel.tlcPlates) {
        if (TlcPlateAnnotation* tp = graph.findTlcPlateMutable(tlcid)) {
            tp->rect = mirrorRect(tp->rect);
            if (horizontal && tp->numLanes > 1) {
                if (!tp->laneCaptions.empty()) {
                    if (int(tp->laneCaptions.size()) < tp->numLanes) {
                        tp->laneCaptions.resize(size_t(tp->numLanes));
                    }
                    std::reverse(tp->laneCaptions.begin(), tp->laneCaptions.begin() + tp->numLanes);
                }
                for (auto& sp : tp->spots) {
                    const int li = std::clamp(sp.laneIndex, 0, tp->numLanes - 1);
                    sp.laneIndex = (tp->numLanes - 1) - li;
                }
            }
        }
    }

    for (uint32_t stid : sel.stoichiometryTables) {
        if (StoichiometryTableAnnotation* st = graph.findStoichiometryTableMutable(stid)) {
            const Rect2D tb = computeStoichiometryTableLayout(*st, style.fontFamily).totalBoundsWithHeaders;
            const Vec2 delta = mirrorPt(tb.center()) - tb.center();
            st->rect.minX += delta.x; st->rect.maxX += delta.x;
            st->rect.minY += delta.y; st->rect.maxY += delta.y;
        }
    }

    for (uint32_t imid : sel.images) {
        if (CanvasImageAnnotation* im = graph.findImageMutable(imid)) {
            const Vec2 oldC = im->rect.center();
            const Vec2 newC = mirrorPt(oldC);
            const Vec2 delta = newC - oldC;
            im->rect.minX += delta.x; im->rect.maxX += delta.x;
            im->rect.minY += delta.y; im->rect.maxY += delta.y;
            im->rotationDeg = normalizeAngleDeg(-im->rotationDeg);
            auto pit = preparedImages.find(imid);
            if (pit != preparedImages.end()) {
                im->blob = std::move(pit->second);
            }
        }
    }

    if (!sel.arrows.empty() || !explicitlyFlippedCaptions.empty()) {
        graph.syncOwnedCaptions(effAtomSet, sel.arrows, explicitlyFlippedCaptions);
    }
    graph.bumpRevision();
    return true;
}

void ChemCanvasController::flipSelectionHorizontal() {
    if (overlay_.sel.empty()) return;
    if (overlay_.imageCropActive) cancelImageCrop();
    QString err;
    if (!flipSelectionAlongAxis(graph_, undo_, overlay_.sel, style_, /*horizontal=*/true, language_, &err)) {
        if (!err.isEmpty()) emit statusMessageRequested(err);
        return;
    }
    IoChemBridge::refreshAutoCIP(graph_, style_.fontSizePt);
    spatial_.syncWithGraph(graph_);
    recomputeSelectionFrame();
    emit statusMessageRequested(i18n::tr(language_, "已执行水平镜像翻转 (Ctrl+Shift+H)"));
    emit sceneChanged();
}

void ChemCanvasController::flipSelectionVertical() {
    if (overlay_.sel.empty()) return;
    if (overlay_.imageCropActive) cancelImageCrop();
    QString err;
    if (!flipSelectionAlongAxis(graph_, undo_, overlay_.sel, style_, /*horizontal=*/false, language_, &err)) {
        if (!err.isEmpty()) emit statusMessageRequested(err);
        return;
    }
    IoChemBridge::refreshAutoCIP(graph_, style_.fontSizePt);
    spatial_.syncWithGraph(graph_);
    recomputeSelectionFrame();
    emit statusMessageRequested(i18n::tr(language_, "已执行垂直镜像翻转 (Ctrl+Shift+V)"));
    emit sceneChanged();
}

void ChemCanvasController::tiltSelectionPerspective() {
    std::vector<uint32_t> atoms(overlay_.sel.atoms.begin(), overlay_.sel.atoms.end());
    if (atoms.empty()) {
        for (const auto& a : graph_.atoms()) atoms.push_back(a.id);
    }
    if (atoms.empty()) return;
    undo_.pushState(graph_);
    graph_.tiltPerspectiveY(atoms, 0.62f);
    spatial_.syncWithGraph(graph_);
    recomputeSelectionFrame();
    emit statusMessageRequested(i18n::tr(language_, "已应用三维透视俯仰压扁变换（适合霍沃斯糖环、金属夹心茂环与卟啉配合物）"));
    emit sceneChanged();
}

void ChemCanvasController::cleanUpStructure3D() {
    if (graph_.atoms().empty()) return;
    undo_.pushState(graph_);
    if (IoChemBridge::cleanUpStructure3D(graph_, overlay_.sel.atoms, style_.fixedBondLengthPt, true)) {
        spatial_.syncWithGraph(graph_);
        recomputeSelectionFrame();
        setActiveTool(ActiveTool::Perspective3D);
        emit statusMessageRequested(i18n::tr(language_, "已生成三维纸面透视构型并进入 3D 旋转模式（左键自由旋转，按住 Shift 锁定单轴旋转，交叉键自动前后留白）"));
        emit sceneChanged();
    }
}

void ChemCanvasController::togglePerspectiveDepthShading() {
    std::vector<uint32_t> targets(overlay_.sel.atoms.begin(), overlay_.sel.atoms.end());
    if (targets.empty()) {
        for (const auto& a : graph_.atoms()) targets.push_back(a.id);
    }
    if (targets.empty()) return;
    bool anyOff = false;
    for (uint32_t id : targets) {
        if (const Atom* a = graph_.findAtom(id); a && !a->depthShade3D) { anyOff = true; break; }
    }
    undo_.pushState(graph_);
    for (uint32_t id : targets) {
        if (Atom* a = graph_.findAtomMutable(id)) a->depthShade3D = anyOff;
    }
    emit statusMessageRequested(anyOff ? i18n::tr(language_, "已开启三维景深前浓后淡渲染 (Alt+D)") : i18n::tr(language_, "已关闭三维景深渲染"));
    emit sceneChanged();
}

void ChemCanvasController::flattenSelection3D() {
    undo_.pushState(graph_);
    graph_.flatten3DPerspective(overlay_.sel.atoms);
    spatial_.syncWithGraph(graph_);
    recomputeSelectionFrame();
    emit statusMessageRequested(i18n::tr(language_, "已将三维纸面透视坐标压平归零至二维平面"));
    emit sceneChanged();
}

namespace {
struct MovableAlignUnit {
    Rect2D box{};
    GraphSelectionSet sel;
};

std::vector<MovableAlignUnit> collectExplicitSelectedUnits(const ChemGraph& graph,
                                                           const GraphSelectionSet& sel,
                                                           float defaultFontSizePt) {
    std::vector<MovableAlignUnit> units;
    if (sel.empty()) return units;

    // Connected atom subsets within selection become independent movable molecular units!
    std::unordered_set<uint32_t> remAtoms = sel.atoms;
    for (uint32_t bid : sel.bonds) {
        if (const Bond* b = graph.findBond(bid)) {
            remAtoms.insert(b->atomA);
            remAtoms.insert(b->atomB);
        }
    }
    for (const auto& comp : graph.allConnectedComponents()) {
        std::vector<uint32_t> hitAtoms;
        for (uint32_t aid : comp.atomIds) {
            if (remAtoms.count(aid)) hitAtoms.push_back(aid);
        }
        if (hitAtoms.empty()) continue;
        // Move the whole selected component cleanly (or only selected atoms if user explicitly selected a disconnected subset)
        const std::vector<uint32_t>& unitAtoms = comp.atomIds;
        MovableAlignUnit u;
        bool init = false;
        for (uint32_t aid : unitAtoms) {
            u.sel.atoms.insert(aid);
            if (const Atom* a = graph.findAtom(aid)) {
                Rect2D ab = estimateAtomLabelRect(graph, *a, defaultFontSizePt);
                if (!init) { u.box = ab; init = true; }
                else { u.box.include({ab.minX, ab.minY}); u.box.include({ab.maxX, ab.maxY}); }
            }
        }
        if (init) units.push_back(std::move(u));
    }

    for (uint32_t arid : sel.arrows) {
        if (const ReactionArrow* ar = graph.findArrow(arid)) {
            MovableAlignUnit u;
            u.sel.arrows.insert(arid);
            u.box = estimateArrowBounds(*ar);
            units.push_back(std::move(u));
        }
    }
    for (uint32_t cvid : sel.curves) {
        if (const PenCurve* cv = graph.findCurve(cvid); cv && !cv->anchors.empty()) {
            MovableAlignUnit u;
            u.sel.curves.insert(cvid);
            u.box = {cv->anchors[0].x, cv->anchors[0].y, cv->anchors[0].x, cv->anchors[0].y};
            for (const Vec2& p : cv->anchors) u.box.include(p);
            units.push_back(std::move(u));
        }
    }
    for (uint32_t bxid : sel.boxes) {
        if (const FrameBox* bx = graph.findBox(bxid)) {
            MovableAlignUnit u; u.sel.boxes.insert(bxid); u.box = bx->rect; units.push_back(std::move(u));
        }
    }
    for (uint32_t brid : sel.brackets) {
        if (const BracketAnnotation* br = graph.findBracket(brid)) {
            MovableAlignUnit u; u.sel.brackets.insert(brid); u.box = br->rect; units.push_back(std::move(u));
        }
    }
    for (uint32_t tcid : sel.captions) {
        if (const TextCaption* tc = graph.findCaption(tcid); tc && tc->ownerKind == CaptionOwnerKind::None) {
            MovableAlignUnit u; u.sel.captions.insert(tcid); u.box = estimateCaptionWorldBounds(*tc); units.push_back(std::move(u));
        }
    }
    for (uint32_t sid : sel.symbols) {
        if (const ChemSymbolAnnotation* s = graph.findSymbol(sid); s && s->attachedAtomId == 0) {
            float r = std::max(4.0f, s->sizePt * 0.5f);
            MovableAlignUnit u; u.sel.symbols.insert(sid); u.box = {s->pos.x - r, s->pos.y - r, s->pos.x + r, s->pos.y + r}; units.push_back(std::move(u));
        }
    }
    for (uint32_t obid : sel.orbitals) {
        if (const OrbitalAnnotation* ob = graph.findOrbital(obid)) {
            MovableAlignUnit u; u.sel.orbitals.insert(obid);
            u.box = {ob->center.x - ob->lengthPt, ob->center.y - ob->lengthPt, ob->center.x + ob->lengthPt, ob->center.y + ob->lengthPt};
            units.push_back(std::move(u));
        }
    }
    for (uint32_t tlcid : sel.tlcPlates) {
        if (const TlcPlateAnnotation* tp = graph.findTlcPlate(tlcid)) {
            MovableAlignUnit u; u.sel.tlcPlates.insert(tlcid); u.box = tp->rect; units.push_back(std::move(u));
        }
    }
    for (uint32_t stid : sel.stoichiometryTables) {
        if (const StoichiometryTableAnnotation* st = graph.findStoichiometryTable(stid)) {
            MovableAlignUnit u; u.sel.stoichiometryTables.insert(stid); u.box = st->rect; units.push_back(std::move(u));
        }
    }
    return units;
}
} // namespace

void ChemCanvasController::alignSelectionLeft() {
    auto units = collectExplicitSelectedUnits(graph_, overlay_.sel, style_.fontSizePt);
    if (units.size() < 2) { emit statusMessageRequested(i18n::tr(language_, "请先框选至少 2 个独立分子或图元再执行左边缘对齐")); return; }
    float targetMinX = 1e30f;
    for (const auto& u : units) targetMinX = std::min(targetMinX, u.box.minX);
    undo_.pushState(graph_);
    for (const auto& u : units) graph_.translateSelection(u.sel, {targetMinX - u.box.minX, 0.0f});
    spatial_.syncWithGraph(graph_);
    recomputeSelectionFrame();
    emit statusMessageRequested(i18n::tr(language_, "已将选中对象按左边缘对齐"));
    emit sceneChanged();
}

void ChemCanvasController::alignSelectionRight() {
    auto units = collectExplicitSelectedUnits(graph_, overlay_.sel, style_.fontSizePt);
    if (units.size() < 2) { emit statusMessageRequested(i18n::tr(language_, "请先框选至少 2 个独立分子或图元再执行右边缘对齐")); return; }
    float targetMaxX = -1e30f;
    for (const auto& u : units) targetMaxX = std::max(targetMaxX, u.box.maxX);
    undo_.pushState(graph_);
    for (const auto& u : units) graph_.translateSelection(u.sel, {targetMaxX - u.box.maxX, 0.0f});
    spatial_.syncWithGraph(graph_);
    recomputeSelectionFrame();
    emit statusMessageRequested(i18n::tr(language_, "已将选中对象按右边缘对齐"));
    emit sceneChanged();
}

void ChemCanvasController::alignSelectionTop() {
    auto units = collectExplicitSelectedUnits(graph_, overlay_.sel, style_.fontSizePt);
    if (units.size() < 2) { emit statusMessageRequested(i18n::tr(language_, "请先框选至少 2 个独立分子或图元再执行顶边缘对齐")); return; }
    float targetMinY = 1e30f;
    for (const auto& u : units) targetMinY = std::min(targetMinY, u.box.minY);
    undo_.pushState(graph_);
    for (const auto& u : units) graph_.translateSelection(u.sel, {0.0f, targetMinY - u.box.minY});
    spatial_.syncWithGraph(graph_);
    recomputeSelectionFrame();
    emit statusMessageRequested(i18n::tr(language_, "已将选中对象按顶边缘对齐"));
    emit sceneChanged();
}

void ChemCanvasController::alignSelectionBottom() {
    auto units = collectExplicitSelectedUnits(graph_, overlay_.sel, style_.fontSizePt);
    if (units.size() < 2) { emit statusMessageRequested(i18n::tr(language_, "请先框选至少 2 个独立分子或图元再执行底边缘对齐")); return; }
    float targetMaxY = -1e30f;
    for (const auto& u : units) targetMaxY = std::max(targetMaxY, u.box.maxY);
    undo_.pushState(graph_);
    for (const auto& u : units) graph_.translateSelection(u.sel, {0.0f, targetMaxY - u.box.maxY});
    spatial_.syncWithGraph(graph_);
    recomputeSelectionFrame();
    emit statusMessageRequested(i18n::tr(language_, "已将选中对象按底边缘对齐"));
    emit sceneChanged();
}

void ChemCanvasController::alignSelectionVerticalMiddle() {
    auto units = collectExplicitSelectedUnits(graph_, overlay_.sel, style_.fontSizePt);
    if (units.size() < 2) { emit statusMessageRequested(i18n::tr(language_, "请先框选至少 2 个独立分子或箭头再执行垂直居中对齐")); return; }
    float sumY = 0.0f;
    for (const auto& u : units) sumY += u.box.center().y;
    float meanY = sumY / float(units.size());
    undo_.pushState(graph_);
    for (const auto& u : units) graph_.translateSelection(u.sel, {0.0f, meanY - u.box.center().y});
    spatial_.syncWithGraph(graph_);
    recomputeSelectionFrame();
    emit statusMessageRequested(i18n::tr(language_, "已将选中对象按垂直中心线对齐 (Ctrl+Shift+M)"));
    emit sceneChanged();
}

void ChemCanvasController::alignSelectionHorizontalCenter() {
    auto units = collectExplicitSelectedUnits(graph_, overlay_.sel, style_.fontSizePt);
    if (units.size() < 2) { emit statusMessageRequested(i18n::tr(language_, "请先框选至少 2 个独立分子或图元再执行水平居中对齐")); return; }
    float sumX = 0.0f;
    for (const auto& u : units) sumX += u.box.center().x;
    float meanX = sumX / float(units.size());
    undo_.pushState(graph_);
    for (const auto& u : units) graph_.translateSelection(u.sel, {meanX - u.box.center().x, 0.0f});
    spatial_.syncWithGraph(graph_);
    recomputeSelectionFrame();
    emit statusMessageRequested(i18n::tr(language_, "已将选中对象按水平中心列对齐"));
    emit sceneChanged();
}

void ChemCanvasController::distributeSelectionHorizontally() {
    auto units = collectExplicitSelectedUnits(graph_, overlay_.sel, style_.fontSizePt);
    if (units.size() < 3) {
        emit statusMessageRequested(i18n::tr(language_, "水平等距分布请先选中至少 3 个独立对象或分子"));
        return;
    }
    std::sort(units.begin(), units.end(), [](const MovableAlignUnit& a, const MovableAlignUnit& b) {
        return a.box.center().x < b.box.center().x;
    });
    float minLeft = units.front().box.minX;
    float maxRight = units.back().box.maxX;
    float sumW = 0.0f;
    for (const auto& u : units) sumW += u.box.width();
    float gap = (maxRight - minLeft - sumW) / float(units.size() - 1);
    undo_.pushState(graph_);
    float curX = units.front().box.maxX + gap;
    for (size_t i = 1; i + 1 < units.size(); ++i) {
        float dx = curX - units[i].box.minX;
        graph_.translateSelection(units[i].sel, {dx, 0.0f});
        curX += units[i].box.width() + gap;
    }
    spatial_.syncWithGraph(graph_);
    recomputeSelectionFrame();
    emit statusMessageRequested(i18n::tr(language_, "已完成选中对象水平等间隙分布"));
    emit sceneChanged();
}

void ChemCanvasController::distributeSelectionVertically() {
    auto units = collectExplicitSelectedUnits(graph_, overlay_.sel, style_.fontSizePt);
    if (units.size() < 3) {
        emit statusMessageRequested(i18n::tr(language_, "垂直等距分布请先选中至少 3 个独立对象或分子"));
        return;
    }
    std::sort(units.begin(), units.end(), [](const MovableAlignUnit& a, const MovableAlignUnit& b) {
        return a.box.center().y < b.box.center().y;
    });
    float minTop = units.front().box.minY;
    float maxBottom = units.back().box.maxY;
    float sumH = 0.0f;
    for (const auto& u : units) sumH += u.box.height();
    float gap = (maxBottom - minTop - sumH) / float(units.size() - 1);
    undo_.pushState(graph_);
    float curY = units.front().box.maxY + gap;
    for (size_t i = 1; i + 1 < units.size(); ++i) {
        float dy = curY - units[i].box.minY;
        graph_.translateSelection(units[i].sel, {0.0f, dy});
        curY += units[i].box.height() + gap;
    }
    spatial_.syncWithGraph(graph_);
    recomputeSelectionFrame();
    emit statusMessageRequested(i18n::tr(language_, "已完成选中对象垂直等间隙分布"));
    emit sceneChanged();
}

void ChemCanvasController::toggleAromaticDisplay() {
    std::vector<uint32_t> ring = graph_.findSmallestRingContainingPoint(lastCursorDocPt_);
    if (ring.size() != 6 && overlay_.hoverHit.kind == HitKind::Bond) {
        ring = graph_.findSmallestRingForBond(overlay_.hoverHit.id);
    }
    if (ring.size() != 6 && !overlay_.sel.bonds.empty()) {
        ring = graph_.findSmallestRingForBond(*overlay_.sel.bonds.begin());
    }
    if (ring.size() == 6) {
        undo_.pushState(graph_);
        graph_.toggleAromaticCircleForRing(ring);
        emit statusMessageRequested(i18n::tr(language_, "已切换六元芳环 凯库勒双键 / 离域内圆表示法 (Alt+K)"));
        emit sceneChanged();
    }
}

void ChemCanvasController::cleanUpStructure2D() {
    undo_.pushState(graph_);
    if (IoChemBridge::cleanUpStructure2D(graph_, overlay_.sel.atoms, style_.fixedBondLengthPt)) {
        IoChemBridge::refreshAutoCIP(graph_, style_.fontSizePt);
        spatial_.syncWithGraph(graph_);
        recomputeSelectionFrame();
        emit statusMessageRequested(i18n::tr(language_, "已完成 2D 化学结构规整美化 (Ctrl+Shift+K)"));
        emit sceneChanged();
    }
}

std::string ChemCanvasController::perceiveHitCIP(const HitResult& hit, bool* outCurrentlyShown) const {
    if (outCurrentlyShown) *outCurrentlyShown = false;
    if (hit.kind == HitKind::Caption) {
        if (const TextCaption* tc = graph_.findCaption(hit.id)) {
            if (tc->ownerKind == CaptionOwnerKind::StereoAtom) {
                if (outCurrentlyShown) *outCurrentlyShown = true;
                std::string c = IoChemBridge::perceiveAtomCIP(graph_, tc->ownerId);
                return c.empty() ? stripChemMarkup(tc->text) : c;
            }
            if (tc->ownerKind == CaptionOwnerKind::StereoBond) {
                if (outCurrentlyShown) *outCurrentlyShown = true;
                std::string c = IoChemBridge::perceiveBondCIP(graph_, tc->ownerId);
                return c.empty() ? stripChemMarkup(tc->text) : c;
            }
        }
        return {};
    }
    if (hit.kind == HitKind::Atom) {
        std::string c = IoChemBridge::perceiveAtomCIP(graph_, hit.id);
        if (!c.empty() && outCurrentlyShown) {
            const Atom* a = graph_.findAtom(hit.id);
            *outCurrentlyShown = (graph_.findStereoCaptionForAtom(hit.id) != nullptr) || (a && !a->stereoLabel.empty());
        }
        return c;
    }
    if (hit.kind == HitKind::Bond) {
        std::string bCip = IoChemBridge::perceiveBondCIP(graph_, hit.id);
        if (!bCip.empty()) {
            if (outCurrentlyShown) {
                const Bond* b = graph_.findBond(hit.id);
                *outCurrentlyShown = (graph_.findStereoCaptionForBond(hit.id) != nullptr) || (b && !b->stereoLabel.empty());
            }
            return bCip;
        }
        // If right-clicking near one end of a wedge/hash bond, resolve ONLY the closer chiral endpoint!
        if (const Bond* b = graph_.findBond(hit.id)) {
            const Atom* aA = graph_.findAtom(b->atomA);
            const Atom* aB = graph_.findAtom(b->atomB);
            uint32_t firstId = b->atomA, secondId = b->atomB;
            if (aA && aB && distance(lastCursorDocPt_, aB->pos) < distance(lastCursorDocPt_, aA->pos)) {
                std::swap(firstId, secondId);
            }
            for (uint32_t candId : {firstId, secondId}) {
                std::string c = IoChemBridge::perceiveAtomCIP(graph_, candId);
                if (!c.empty()) {
                    if (outCurrentlyShown) {
                        const Atom* ca = graph_.findAtom(candId);
                        *outCurrentlyShown = (graph_.findStereoCaptionForAtom(candId) != nullptr) || (ca && !ca->stereoLabel.empty());
                    }
                    return c;
                }
            }
        }
    }
    return {};
}

void ChemCanvasController::toggleOrApplyHitCIP(const HitResult& hit) {
    auto toggleAtomStereo = [&](uint32_t aid, const std::string& cip) {
        bool shown = (graph_.findStereoCaptionForAtom(aid) != nullptr);
        if (const Atom* ca = graph_.findAtom(aid); ca && !ca->stereoLabel.empty()) shown = true;
        undo_.pushState(graph_);
        if (shown) {
            if (const TextCaption* tc = graph_.findStereoCaptionForAtom(aid)) overlay_.sel.captions.erase(tc->id);
            graph_.setAtomStereoCaption(aid, "", style_.fontSizePt);
            if (Atom* a = graph_.findAtomMutable(aid)) {
                a->stereoLabel.clear();
                a->hideAutoStereo = true;
            }
        } else {
            graph_.setAtomStereoCaption(aid, cip, style_.fontSizePt);
        }
        spatial_.syncWithGraph(graph_);
        recomputeSelectionFrame();
        emit sceneChanged();
    };

    auto toggleBondStereo = [&](uint32_t bid, const std::string& bCip) {
        bool shown = (graph_.findStereoCaptionForBond(bid) != nullptr);
        if (const Bond* cb = graph_.findBond(bid); cb && !cb->stereoLabel.empty()) shown = true;
        undo_.pushState(graph_);
        if (shown) {
            if (const TextCaption* tc = graph_.findStereoCaptionForBond(bid)) overlay_.sel.captions.erase(tc->id);
            graph_.setBondStereoCaption(bid, "", style_.fontSizePt);
            if (Bond* b = graph_.findBondMutable(bid)) {
                b->stereoLabel.clear();
                b->hideAutoStereo = true;
            }
        } else {
            graph_.setBondStereoCaption(bid, bCip, style_.fontSizePt);
        }
        spatial_.syncWithGraph(graph_);
        recomputeSelectionFrame();
        emit sceneChanged();
    };

    if (hit.kind == HitKind::Caption) {
        if (const TextCaption* tc = graph_.findCaption(hit.id)) {
            if (tc->ownerKind == CaptionOwnerKind::StereoAtom) {
                toggleAtomStereo(tc->ownerId, IoChemBridge::perceiveAtomCIP(graph_, tc->ownerId));
            } else if (tc->ownerKind == CaptionOwnerKind::StereoBond) {
                toggleBondStereo(tc->ownerId, IoChemBridge::perceiveBondCIP(graph_, tc->ownerId));
            }
        }
        return;
    }
    if (hit.kind == HitKind::Atom) {
        std::string cip = IoChemBridge::perceiveAtomCIP(graph_, hit.id);
        if (!cip.empty()) toggleAtomStereo(hit.id, cip);
    } else if (hit.kind == HitKind::Bond) {
        std::string bCip = IoChemBridge::perceiveBondCIP(graph_, hit.id);
        if (!bCip.empty()) {
            toggleBondStereo(hit.id, bCip);
            return;
        }
        if (const Bond* cb = graph_.findBond(hit.id)) {
            const Atom* aA = graph_.findAtom(cb->atomA);
            const Atom* aB = graph_.findAtom(cb->atomB);
            uint32_t firstId = cb->atomA, secondId = cb->atomB;
            if (aA && aB && distance(lastCursorDocPt_, aB->pos) < distance(lastCursorDocPt_, aA->pos)) {
                std::swap(firstId, secondId);
            }
            for (uint32_t aid : {firstId, secondId}) {
                std::string c = IoChemBridge::perceiveAtomCIP(graph_, aid);
                if (!c.empty()) {
                    toggleAtomStereo(aid, c);
                    return; // Toggle ONLY this single stereocenter!
                }
            }
        }
    }
}

void ChemCanvasController::annotateAllStereocenters() {
    undo_.pushState(graph_);
    for (const auto& a : graph_.atoms()) {
        if (Atom* ma = graph_.findAtomMutable(a.id)) ma->hideAutoStereo = false;
    }
    for (const auto& b : graph_.bonds()) {
        if (Bond* mb = graph_.findBondMutable(b.id)) mb->hideAutoStereo = false;
    }
    size_t n = IoChemBridge::annotateAllCIP(graph_, style_.fontSizePt);
    spatial_.syncWithGraph(graph_);
    emit statusMessageRequested(n > 0
        ? i18n::tr(language_, "已自动感知并标注 %1 处可点选/变色/改字体的立体构型标识 (R)/(S)/(E)/(Z)").arg(n)
        : i18n::tr(language_, "当前结构未检测到明确的楔形手性中心或异构双键"));
    emit sceneChanged();
}

void ChemCanvasController::clearAllStereoLabels() {
    undo_.pushState(graph_);
    std::vector<uint32_t> stereoCaps;
    for (const auto& tc : graph_.captions()) {
        if (tc.ownerKind == CaptionOwnerKind::StereoAtom || tc.ownerKind == CaptionOwnerKind::StereoBond) {
            stereoCaps.push_back(tc.id);
        }
    }
    for (uint32_t cid : stereoCaps) {
        overlay_.sel.captions.erase(cid);
        graph_.removeCaption(cid);
    }
    for (const auto& a : graph_.atoms()) {
        if (!a.stereoLabel.empty() || a.hideAutoStereo) {
            if (Atom* ma = graph_.findAtomMutable(a.id)) {
                ma->stereoLabel.clear();
                ma->hideAutoStereo = false;
            }
        }
    }
    for (const auto& b : graph_.bonds()) {
        if (!b.stereoLabel.empty() || b.hideAutoStereo) {
            if (Bond* mb = graph_.findBondMutable(b.id)) {
                mb->stereoLabel.clear();
                mb->hideAutoStereo = false;
            }
        }
    }
    spatial_.syncWithGraph(graph_);
    recomputeSelectionFrame();
    emit sceneChanged();
}

void ChemCanvasController::expandSelectedOrHoveredNicknames() {
    std::vector<uint32_t> targets;
    if (overlay_.hoverHit.kind == HitKind::Atom) {
        targets.push_back(overlay_.hoverHit.id);
    } else {
        targets.assign(overlay_.sel.atoms.begin(), overlay_.sel.atoms.end());
    }
    if (targets.empty()) return;
    undo_.pushState(graph_);
    bool any = false;
    for (uint32_t aid : targets) {
        if (graph_.expandNicknameAtom(aid, style_.fixedBondLengthPt)) any = true;
    }
    if (any) {
        spatial_.syncWithGraph(graph_);
        recomputeSelectionFrame();
        emit statusMessageRequested(i18n::tr(language_, "已将官能团缩写自动展开为显式 IUPAC 2D 原子连接结构 (Ctrl+Shift+E)"));
        emit sceneChanged();
    }
}

bool ChemCanvasController::contractSelectionToNickname(const std::string& nickname) {
    if (overlay_.sel.atoms.size() < 2 || nickname.empty()) return false;
    undo_.pushState(graph_);
    if (graph_.contractSelectionToNickname(overlay_.sel.atoms, nickname)) {
        clearSelection();
        spatial_.syncWithGraph(graph_);
        emit statusMessageRequested(i18n::tr(language_, "已将选中取代基折叠为缩写基团: %1").arg(QString::fromStdString(nickname)));
        emit sceneChanged();
        return true;
    }
    return false;
}

void ChemCanvasController::bringBondToFront(uint32_t bondId) {
    if (graph_.findBond(bondId)) {
        undo_.pushState(graph_);
        graph_.bringBondsToFront({bondId});
        emit statusMessageRequested(i18n::tr(language_, "已将该键置于前层"));
        emit sceneChanged();
    }
}

void ChemCanvasController::bringHoveredOrSelectedBondsToFront() {
    std::vector<uint32_t> targetBonds(overlay_.sel.bonds.begin(), overlay_.sel.bonds.end());
    if (targetBonds.empty() && overlay_.hoverHit.kind == HitKind::Bond) {
        targetBonds.push_back(overlay_.hoverHit.id);
    }
    if (targetBonds.empty() && overlay_.sel.atoms.size() >= 2) {
        for (const auto& b : graph_.bonds()) {
            if (overlay_.sel.atoms.count(b.atomA) && overlay_.sel.atoms.count(b.atomB)) {
                targetBonds.push_back(b.id);
            }
        }
    }
    if (targetBonds.empty()) return;
    undo_.pushState(graph_);
    graph_.bringBondsToFront(targetBonds);
    emit statusMessageRequested(i18n::tr(language_, "已将 %1 根化学键置于前层 (Front, F2) — 后层交叉键自动留出立体断口").arg(targetBonds.size()));
    emit sceneChanged();
}

void ChemCanvasController::sendHoveredOrSelectedBondsToBack() {
    std::vector<uint32_t> targetBonds(overlay_.sel.bonds.begin(), overlay_.sel.bonds.end());
    if (targetBonds.empty() && overlay_.hoverHit.kind == HitKind::Bond) {
        targetBonds.push_back(overlay_.hoverHit.id);
    }
    if (targetBonds.empty() && overlay_.sel.atoms.size() >= 2) {
        for (const auto& b : graph_.bonds()) {
            if (overlay_.sel.atoms.count(b.atomA) && overlay_.sel.atoms.count(b.atomB)) {
                targetBonds.push_back(b.id);
            }
        }
    }
    if (targetBonds.empty()) return;
    undo_.pushState(graph_);
    graph_.sendBondsToBack(targetBonds);
    emit statusMessageRequested(i18n::tr(language_, "已将 %1 根化学键置于后层 (Back, F3) — 与前层键交叉处自动留出断口").arg(targetBonds.size()));
    emit sceneChanged();
}

bool ChemCanvasController::addMultiCenterOrVariableAttachmentOnSelection(bool variableMode) {
    std::vector<uint32_t> basisAtoms(overlay_.sel.atoms.begin(), overlay_.sel.atoms.end());
    if (basisAtoms.size() < 2 && overlay_.hoverHit.kind != HitKind::None) {
        auto ring = graph_.findSmallestRingContainingPoint(lastCursorDocPt_);
        if (ring.size() >= 3) basisAtoms = ring;
    }
    if (basisAtoms.size() < 2) {
        emit statusMessageRequested(i18n::tr(language_, "请先框选至少 2 个原子（或悬停于芳环内部），再创建多中心配位点 ηⁿ / 可变取代连接点"));
        return false;
    }
    undo_.pushState(graph_);
    uint32_t nodeId = graph_.addMultiCenterAttachment(basisAtoms, variableMode);
    if (nodeId != 0) {
        uint32_t subAtom = graph_.sproutBond(nodeId, BondOrder::Single, style_.fixedBondLengthPt * 1.25f);
        if (variableMode && subAtom != 0) {
            if (Atom* sa = graph_.findAtomMutable(subAtom)) sa->customLabel = "R";
        }
        spatial_.syncWithGraph(graph_);
        recomputeSelectionFrame();
        emit statusMessageRequested(variableMode
            ? i18n::tr(language_, "已添加可变位置取代基连接点（邻/间/对可变马库什连接）")
            : i18n::tr(language_, "已添加 η%1 多中心金属配位连接中心 (*) — 可直接连向 Fe/Pd/Ru 等金属中心").arg(basisAtoms.size()));
        emit sceneChanged();
        return true;
    }
    return false;
}

void ChemCanvasController::commitInlineAtomLabel(uint32_t atomId,
                                                  const QString& rawLabel,
                                                  const std::string& fontFamily,
                                                  float fontSizePt,
                                                  std::optional<ColorRGBA> customColor) {
    const Atom* ca = graph_.findAtom(atomId);
    if (!ca) return;

    QString trimmed = rawLabel.trimmed();
    std::string raw = trimmed.toStdString();
    std::string curMarkup = graph_.editableAtomInitialMarkup(atomId);
    float curEffectivePt = (ca->customFontSizePt > 1.0f) ? ca->customFontSizePt : style_.fontSizePt;

    bool textChanged = (raw != curMarkup);
    bool fontChanged = !fontFamily.empty() && (fontFamily != ca->customFontFamily);
    bool sizeChanged = (fontSizePt > 1.0f) && (std::abs(fontSizePt - curEffectivePt) > 0.05f);
    bool colorChanged = customColor.has_value() &&
        (!ca->customColor.has_value() || ca->customColor->toHexRGB() != customColor->toHexRGB());

    if (!textChanged && !fontChanged && !sizeChanged && !colorChanged) {
        return; // Unmodified! Do NOT push Undo and NEVER clobber heteroatom Z!
    }

    undo_.pushState(graph_);
    if (Atom* a = graph_.findAtomMutable(atomId)) {
        if (textChanged) {
            const std::string plain = QString::fromStdString(stripChemMarkup(raw)).trimmed().toStdString();
            const std::string curPlain = QString::fromStdString(stripChemMarkup(curMarkup)).trimmed().toStdString();
            const int prevImplicitH = graph_.implicitHydrogens(atomId);
            const std::optional<int8_t> prevExplicitH = a->explicitHydrogens;
            const bool prevDisplayedHadH = (!curMarkup.empty() && prevImplicitH > 0);
            uint8_t parsedZ = 6;
            uint8_t parsedIso = 0;
            bool parsedHasH = false;
            int parsedHCount = 0;
            if (plain.empty()) {
                a->atomicNumber = 6;
                a->isotope = 0;
                a->explicitHydrogens.reset();
                a->customLabel.clear();
                a->bold = false;
                a->italic = false;
            } else if (parseElementWithOptionalH(raw, parsedZ, parsedIso, parsedHasH, parsedHCount)) {
                const uint8_t keepIso = (parsedIso > 0)
                    ? parsedIso
                    : ((parsedZ == a->atomicNumber && !parsedHasH && plain == elementInfo(a->atomicNumber).symbol)
                           ? a->isotope : uint8_t(0));
                const bool sameElement = (parsedZ == a->atomicNumber);
                const bool styleOnlySameText = (sameElement && plain == curPlain && keepIso == a->isotope);

                a->atomicNumber = parsedZ;
                a->isotope = keepIso;
                a->customLabel.clear();
                a->bold = (raw.find("<b>") != std::string::npos);
                a->italic = (raw.find("<i>") != std::string::npos);

                if (styleOnlySameText) {
                    // Style-only edit (e.g. "<b>NH2</b>", "<b>H2N</b>", "<b>DH</b>", "<b>Br</b>"): never alter H count!
                    a->explicitHydrogens = prevExplicitH;
                } else if (parsedHasH) {
                    // User explicitly wrote an element with H count in either orientation (e.g. "NH", "HN", "15NH", "CH3").
                    a->explicitHydrogens.reset();
                    graph_.bumpRevision();
                    const int autoH = graph_.implicitHydrogens(atomId);
                    const bool isBondedNeutralCarbon =
                        (parsedZ == 6 && keepIso == 0 && a->charge == 0 && !graph_.incidentBonds(atomId).empty());
                    if (isBondedNeutralCarbon || parsedHCount != autoH) {
                        a->explicitHydrogens = static_cast<int8_t>(std::clamp(parsedHCount, 0, 8));
                    }
                } else {
                    // Bare element/isotope symbol (e.g. "Br", "O", "N", "15N", "C").
                    // Infer explicit 0-H ONLY when deleting hydrogens that were actually shown in the editor,
                    // or when preserving an existing explicit 0-H override on the same element!
                    const bool prevHadExplicitZero = (prevExplicitH.has_value() && *prevExplicitH == 0);
                    a->explicitHydrogens.reset();
                    graph_.bumpRevision();
                    if (sameElement && (prevDisplayedHadH || prevHadExplicitZero)) {
                        const int autoH = graph_.implicitHydrogens(atomId);
                        if (autoH > 0) {
                            a->explicitHydrogens = int8_t(0);
                        }
                    }
                }
            } else {
                uint8_t leadZ = 6;
                size_t pIdx = 0;
                while (pIdx < plain.size() && pIdx < 3 && plain[pIdx] >= '0' && plain[pIdx] <= '9') ++pIdx;
                if (plain.compare(pIdx, 4, "Bpin") == 0) {
                    leadZ = 5;
                } else if (plain != "PMB" && plain != "Piv") {
                    uint8_t z2 = 6, iso2 = 0;
                    if (pIdx + 2 <= plain.size() && std::isupper(static_cast<unsigned char>(plain[pIdx])) &&
                        std::islower(static_cast<unsigned char>(plain[pIdx + 1]))) {
                        if (parseElementOrHydrogenIsotope(std::string_view(plain).substr(pIdx, 2), z2, iso2) && iso2 == 0) leadZ = z2;
                    } else if (pIdx < plain.size() && std::isupper(static_cast<unsigned char>(plain[pIdx]))) {
                        if (parseElementOrHydrogenIsotope(std::string_view(plain).substr(pIdx, 1), z2, iso2) && iso2 == 0) leadZ = z2;
                    }
                }
                a->atomicNumber = leadZ;
                if (pIdx > 0 && pIdx <= 3) {
                    int isoNum = std::stoi(plain.substr(0, pIdx));
                    a->isotope = (isoNum > 0 && isoNum <= 255) ? static_cast<uint8_t>(isoNum) : uint8_t(0);
                } else {
                    a->isotope = 0;
                }
                a->explicitHydrogens.reset();
                a->customLabel = raw;
            }
        }
        if (!fontFamily.empty()) a->customFontFamily = fontFamily;
        if (fontSizePt > 1.0f) a->customFontSizePt = fontSizePt;
        if (customColor.has_value()) a->customColor = *customColor;
    }
    graph_.bumpRevision();
    graph_.syncAttachedSymbols(style_.fontFamily, style_.fontSizePt, overlay_.autoFormulaSubscript);
    IoChemBridge::refreshAutoCIP(graph_, style_.fontSizePt);
    spatial_.syncWithGraph(graph_);
    recomputeSelectionFrame();
    emit selectionTypographyChanged();
    emit sceneChanged();
}

void ChemCanvasController::commitInlineCaption(Vec2 posPt,
                                               uint32_t existingId,
                                               const QString& rawText,
                                               const std::string& fontFamily,
                                               float fontSizePt,
                                               std::optional<ColorRGBA> customColor,
                                               CaptionOwnerKind newOwnerKind,
                                               uint32_t newOwnerId,
                                               std::optional<float> wrapWidthPt,
                                               std::optional<float> boxHeightPt) {
    QString trimmed = rawText.trimmed();
    std::string raw = trimmed.toStdString();
    bool plainEmpty = QString::fromStdString(stripChemMarkup(raw)).trimmed().isEmpty();
    if (existingId != 0) {
        const TextCaption* ctc = graph_.findCaption(existingId);
        if (!ctc) return;
        bool textChanged = (raw != ctc->text);
        bool fontChanged = !fontFamily.empty() && (fontFamily != ctc->fontFamily);
        bool sizeChanged = (fontSizePt > 1.0f) && (std::abs(fontSizePt - ctc->fontSizePt) > 0.05f);
        bool colorChanged = customColor.has_value() && (customColor->toHexRGB() != ctc->color.toHexRGB());
        bool wrapChanged = wrapWidthPt.has_value() && (std::abs(std::max(0.0f, *wrapWidthPt) - ctc->wrapWidthPt) > 0.1f);
        bool heightChanged = boxHeightPt.has_value() && (std::abs(std::max(0.0f, *boxHeightPt) - ctc->boxHeightPt) > 0.1f);
        if (!textChanged && !fontChanged && !sizeChanged && !colorChanged && !wrapChanged && !heightChanged) return;

        std::string oldPlain = stripChemMarkup(ctc->text);
        undo_.pushState(graph_);
        if (plainEmpty) {
            if (ctc->ownerKind == CaptionOwnerKind::StereoAtom) {
                if (Atom* a = graph_.findAtomMutable(ctc->ownerId)) a->hideAutoStereo = true;
            } else if (ctc->ownerKind == CaptionOwnerKind::StereoBond) {
                if (Bond* b = graph_.findBondMutable(ctc->ownerId)) b->hideAutoStereo = true;
            }
            graph_.removeCaption(existingId);
            overlay_.sel.captions.erase(existingId);
        } else if (TextCaption* tc = graph_.findCaptionMutable(existingId)) {
            if (textChanged) {
                tc->text = raw;
                if ((tc->ownerKind == CaptionOwnerKind::StereoAtom || tc->ownerKind == CaptionOwnerKind::StereoBond) &&
                    stripChemMarkup(raw) != oldPlain) {
                    tc->isAutoText = false; // Preserve manual user text edit across future stereo flips!
                }
            }
            if (!fontFamily.empty()) tc->fontFamily = fontFamily;
            if (fontSizePt > 1.0f) tc->fontSizePt = fontSizePt;
            if (customColor.has_value()) tc->color = *customColor;
            if (wrapWidthPt.has_value()) tc->wrapWidthPt = (*wrapWidthPt > 0.5f) ? *wrapWidthPt : 0.0f;
            if (boxHeightPt.has_value()) tc->boxHeightPt = (*boxHeightPt > 0.5f) ? *boxHeightPt : 0.0f;
            graph_.syncOwnedCaptions();
            graph_.bumpRevision();
        }
    } else if (!plainEmpty) {
        undo_.pushState(graph_);
        TextCaption tc;
        tc.pos = posPt;
        tc.text = raw;
        tc.fontFamily = !fontFamily.empty() ? fontFamily : activeTextFontFamily_;
        tc.fontSizePt = (fontSizePt > 1.0f)
            ? fontSizePt
            : ((activeTextFontSizePt_ > 1.0f) ? activeTextFontSizePt_ : (style_.fontSizePt * 0.95f));
        if (wrapWidthPt.has_value() && *wrapWidthPt > 0.5f) tc.wrapWidthPt = *wrapWidthPt;
        if (boxHeightPt.has_value() && *boxHeightPt > 0.5f) tc.boxHeightPt = *boxHeightPt;
        tc.autoFormulaSubscript = overlay_.autoFormulaSubscript;
        tc.color = customColor.value_or(activeInkColor_);
        tc.ownerKind = newOwnerKind;
        tc.ownerId = newOwnerId;
        if ((newOwnerKind == CaptionOwnerKind::ArrowAbove || newOwnerKind == CaptionOwnerKind::ArrowBelow) && newOwnerId != 0) {
            if (const ReactionArrow* ar = graph_.findArrow(newOwnerId)) {
                Vec2 mid = ChemGraph::arrowAnchorMidpoint(*ar);
                Rect2D est = estimateCaptionRect(tc, style_.fontFamily, overlay_.autoFormulaSubscript);
                tc.pos.x = mid.x - est.width() * 0.5f;
                tc.pos.y = (newOwnerKind == CaptionOwnerKind::ArrowAbove)
                    ? (mid.y - est.height() + tc.fontSizePt * 0.78f - 4.5f)
                    : (mid.y + tc.fontSizePt * 0.88f + 4.0f);
                tc.localOffsetPt = tc.pos - mid;
                tc.hasCustomOffset = false;
            } else {
                tc.ownerKind = CaptionOwnerKind::None;
                tc.ownerId = 0;
            }
        }
        uint32_t newId = graph_.addCaption(tc);
        graph_.syncOwnedCaptions();
        overlay_.sel.clear();
        overlay_.sel.captions.insert(newId);
    }
    spatial_.syncWithGraph(graph_);
    recomputeSelectionFrame();
    emit selectionTypographyChanged();
    emit sceneChanged();
}

void ChemCanvasController::commitInlineTlcLaneCaption(uint32_t tlcId, int fieldCode, const QString& text) {
    TlcPlateAnnotation* tp = graph_.findTlcPlateMutable(tlcId);
    if (!tp) return;
    QString trimmed = text.trimmed();
    std::string plain = QString::fromStdString(stripChemMarkup(trimmed.toStdString())).trimmed().toStdString();

    if (fieldCode == TlcHitSub::EluentHeader) {
        if (plain == tp->eluentText) return;
        undo_.pushState(graph_);
        tp->eluentText = plain;
        spatial_.syncWithGraph(graph_);
        emit sceneChanged();
        return;
    }
    if (fieldCode >= TlcHitSub::RfLabelBase) {
        int si = fieldCode - TlcHitSub::RfLabelBase;
        if (si >= 0 && si < int(tp->spots.size())) {
            QString cleanNum = QString::fromStdString(plain).trimmed();
            if (cleanNum.startsWith("Rf", Qt::CaseInsensitive)) {
                cleanNum = cleanNum.mid(2).trimmed();
                if (cleanNum.startsWith('=')) cleanNum = cleanNum.mid(1).trimmed();
            }
            const auto& curSp = tp->spots[size_t(si)];
            int curDec = std::clamp(curSp.rfDecimals, 2, 4);
            if (cleanNum == QString::number(curSp.rf, 'f', curDec)) {
                return; // Unedited formatted display -> preserve exact underlying float Rf & skip Undo!
            }
            bool ok = false;
            float newRf = cleanNum.toFloat(&ok);
            if (ok && std::isfinite(newRf)) {
                newRf = std::clamp(newRf, 0.0f, 1.0f);
                int dotPos = cleanNum.indexOf('.');
                int decs = 2;
                if (dotPos >= 0) {
                    int fracLen = int(cleanNum.size()) - dotPos - 1;
                    decs = std::clamp(fracLen, 2, 4);
                }
                undo_.pushState(graph_);
                tp->spots[size_t(si)].rf = newRf;
                tp->spots[size_t(si)].rfDecimals = decs;
                tp->spots[size_t(si)].showRf = true;
                spatial_.syncWithGraph(graph_);
                emit statusMessageRequested(i18n::tr(language_, "已更新斑点 Rf = %1").arg(newRf, 0, 'f', decs));
                emit sceneChanged();
            }
        }
        return;
    }
    if (fieldCode >= 0 && fieldCode < std::max(1, tp->numLanes)) {
        if (int(tp->laneCaptions.size()) < tp->numLanes) {
            tp->laneCaptions.resize(size_t(tp->numLanes));
        }
        if (tp->laneCaptions[size_t(fieldCode)] == plain) return;
        undo_.pushState(graph_);
        tp->laneCaptions[size_t(fieldCode)] = plain;
        spatial_.syncWithGraph(graph_);
        emit sceneChanged();
    }
}

bool ChemCanvasController::triggerInlineEditAtScreenPos(QPointF localPx) {
    Vec2 docPt = screenToDocPt(localPx);
    spatial_.syncWithGraph(graph_);
    HitResult hit = spatial_.hitTest(
        graph_, docPt, std::clamp(10.5f / std::max(0.28f, zoom_), 4.8f, 15.5f),
        0, 0, 0, /*preferTextAndAnnotations=*/true, style_.lineWidthPt, 0, 14.0f, 0, false,
        style_.fontFamily, style_.fontSizePt, overlay_.autoFormulaSubscript);

    if (hit.kind == HitKind::Caption) {
        if (const TextCaption* tc = graph_.findCaption(hit.id)) {
            emit requestInlineCaptionEditor(
                tc->pos, docToScreenPx(tc->pos), tc->id,
                QString::fromStdString(tc->text), CaptionOwnerKind::None, 0);
            return true;
        }
    }
    if (hit.kind == HitKind::Atom) {
        if (const Atom* a = graph_.findAtom(hit.id)) {
            emit requestInlineAtomEditor(
                a->id, docToScreenPx(a->pos),
                QString::fromStdString(graph_.editableAtomInitialMarkup(a->id)));
            return true;
        }
    }
    if (hit.kind == HitKind::TlcPlate) {
        if (const TlcPlateAnnotation* tp = graph_.findTlcPlate(hit.id)) {
            int lanes = std::max(1, tp->numLanes);
            if (hit.subIndex == TlcHitSub::EluentHeader) {
                Vec2 anchor{tp->rect.center().x - 24.0f, tp->rect.minY - 10.0f};
                emit requestInlineTlcLaneEditor(tp->id, TlcHitSub::EluentHeader, docToScreenPx(anchor), QString::fromStdString(tp->eluentText));
                return true;
            }
            if (hit.subIndex >= TlcHitSub::LaneBase && hit.subIndex < TlcHitSub::RfLabelBase) {
                int li = hit.subIndex - TlcHitSub::LaneBase;
                float xLane = tp->rect.minX + tp->rect.width() * (float(li) + 0.5f) / float(lanes);
                QString cur = (li >= 0 && li < int(tp->laneCaptions.size())) ? QString::fromStdString(tp->laneCaptions[size_t(li)]) : QString();
                emit requestInlineTlcLaneEditor(tp->id, li, docToScreenPx({xLane - 14.0f, tp->rect.maxY + 2.0f}), cur);
                return true;
            }
            if (hit.subIndex >= TlcHitSub::RfLabelBase) {
                int si = hit.subIndex - TlcHitSub::RfLabelBase;
                if (si >= 0 && si < int(tp->spots.size())) {
                    const auto& sp = tp->spots[size_t(si)];
                    float yBase = tp->rect.minY + tp->rect.height() * tp->baselineRatio;
                    float yFront = tp->rect.minY + tp->rect.height() * tp->solventFrontRatio;
                    float xSpot = tp->rect.minX + tp->rect.width() * (float(std::clamp(sp.laneIndex, 0, lanes - 1)) + 0.5f) / float(lanes);
                    float ySpot = yBase - sp.rf * (yBase - yFront);
                    int dec = std::clamp(sp.rfDecimals, 2, 4);
                    emit requestInlineTlcLaneEditor(tp->id, hit.subIndex, docToScreenPx({xSpot + sp.radiusPt + 2.0f, ySpot - 4.0f}), QString::number(sp.rf, 'f', dec));
                    return true;
                }
            }
            emit requestEditTlcPlateDialog(tp->id);
            return true;
        }
    }
    if (hit.kind == HitKind::StoichiometryTable) {
        emit requestEditStoichiometryTableDialog(hit.id);
        return true;
    }

    // Unified linear & curved Bezier reaction arrow condition lookup (direct click OR within 20 pt above/below arrow)!
    uint32_t matchedArrowId = (hit.kind == HitKind::Arrow) ? hit.id : 0;
    if (matchedArrowId == 0) {
        float bestDistY = 20.5f;
        for (const auto& ar : graph_.arrows()) {
            float minX = std::min({ar.p0.x, ar.p1.x, ar.p2.x, ar.p3.x}) - 6.0f;
            float maxX = std::max({ar.p0.x, ar.p1.x, ar.p2.x, ar.p3.x}) + 6.0f;
            if (docPt.x < minX || docPt.x > maxX) continue;
            Vec2 mid = ChemGraph::arrowAnchorMidpoint(ar);
            float dy = std::abs(docPt.y - mid.y);
            if (dy <= bestDistY) {
                bestDistY = dy;
                matchedArrowId = ar.id;
            }
        }
    }
    if (matchedArrowId != 0) {
        if (const ReactionArrow* ar = graph_.findArrow(matchedArrowId)) {
            Vec2 mid = ChemGraph::arrowAnchorMidpoint(*ar);
            bool below = (docPt.y > mid.y + 1.0f);
            CaptionOwnerKind okind = below ? CaptionOwnerKind::ArrowBelow : CaptionOwnerKind::ArrowAbove;
            for (const auto& tc : graph_.captions()) {
                if (tc.ownerKind == okind && tc.ownerId == ar->id) {
                    emit requestInlineCaptionEditor(tc.pos, docToScreenPx(tc.pos), tc.id, QString::fromStdString(tc.text), okind, ar->id);
                    return true;
                }
            }
            Vec2 condPos{mid.x - 24.0f, below ? (mid.y + 6.0f) : (mid.y - 14.0f)};
            emit requestInlineCaptionEditor(condPos, docToScreenPx(condPos), 0, QString(), okind, ar->id);
            return true;
        }
    }

    emit requestInlineCaptionEditor(docPt, localPx, 0, QString(), CaptionOwnerKind::None, 0);
    return true;
}

// ============================================================================
// Unified Multi-Object Selection Frame + Chemical Hinge-Pivot Solver!
// ============================================================================
void ChemCanvasController::recomputeSelectionFrame(bool preserveCustomPivot) {
    overlay_.hasSelectionFrame = false;
    overlay_.hasAngleOverlay = false;
    overlay_.imageRotateHandleStemPt = imageRotateStemForZoom(zoom_);

    uint32_t angA = 0, angB = 0, angC = 0;
    float angDeg = 0.0f;
    if (overlay_.sel.atoms.size() == 3 &&
        graph_.findSelectedBondAngleTriplet(overlay_.sel.atoms, angA, angB, angC, &angDeg)) {
        const Atom* pA = graph_.findAtom(angA);
        const Atom* pB = graph_.findAtom(angB);
        const Atom* pC = graph_.findAtom(angC);
        if (pA && pB && pC) {
            overlay_.hasAngleOverlay = true;
            overlay_.angleArmAPt = pA->pos;
            overlay_.angleVertexPt = pB->pos;
            overlay_.angleArmCPt = pC->pos;
            overlay_.angleDeg = angDeg;
        }
    }

    const size_t otherSelCount = overlay_.sel.arrows.size() + overlay_.sel.curves.size() +
                                 overlay_.sel.boxes.size() + overlay_.sel.brackets.size() +
                                 overlay_.sel.captions.size() + overlay_.sel.symbols.size() +
                                 overlay_.sel.orbitals.size() + overlay_.sel.tlcPlates.size() +
                                 overlay_.sel.stoichiometryTables.size() + overlay_.sel.images.size();
    const bool singleBondOnly = (overlay_.sel.atoms.empty() && overlay_.sel.bonds.size() == 1 && otherSelCount == 0);
    std::unordered_set<uint32_t> frameAtoms = overlay_.sel.atoms;
    if (!singleBondOnly) {
        for (uint32_t bid : overlay_.sel.bonds) {
            if (const Bond* b = graph_.findBond(bid)) {
                frameAtoms.insert(b->atomA);
                frameAtoms.insert(b->atomB);
            }
        }
    }

    bool init = false;
    Rect2D r{};
    auto includePt = [&](Vec2 p) {
        if (!init) { r = {p.x, p.y, p.x, p.y}; init = true; }
        else r.include(p);
    };
    auto includeRect = [&](const Rect2D& b) {
        includePt({b.minX, b.minY});
        includePt({b.maxX, b.maxY});
    };

    for (uint32_t aid : frameAtoms) {
        if (const Atom* a = graph_.findAtom(aid)) includePt(a->pos);
    }
    for (uint32_t arid : overlay_.sel.arrows) {
        if (const ReactionArrow* ar = graph_.findArrow(arid)) {
            includeRect(estimateArrowBounds(*ar));
        }
    }
    for (uint32_t cvid : overlay_.sel.curves) {
        if (const PenCurve* cv = graph_.findCurve(cvid)) {
            for (const auto& pt : cv->anchors) includePt(pt);
        }
    }
    for (uint32_t bxid : overlay_.sel.boxes) {
        if (const FrameBox* bx = graph_.findBox(bxid)) includeRect(bx->rect);
    }
    for (uint32_t brid : overlay_.sel.brackets) {
        if (const BracketAnnotation* br = graph_.findBracket(brid)) includeRect(br->rect);
    }
    for (uint32_t tcid : overlay_.sel.captions) {
        if (const TextCaption* tc = graph_.findCaption(tcid)) {
            includeRect(estimateCaptionWorldBounds(*tc, style_.fontFamily, overlay_.autoFormulaSubscript));
        }
    }
    for (uint32_t sid : overlay_.sel.symbols) {
        if (const ChemSymbolAnnotation* s = graph_.findSymbol(sid)) {
            float rad = std::max(4.5f, s->sizePt * 0.55f);
            includeRect({s->pos.x - rad, s->pos.y - rad, s->pos.x + rad, s->pos.y + rad});
        }
    }
    for (uint32_t obid : overlay_.sel.orbitals) {
        if (const OrbitalAnnotation* ob = graph_.findOrbital(obid)) {
            includeRect({ob->center.x - ob->lengthPt, ob->center.y - ob->lengthPt,
                         ob->center.x + ob->lengthPt, ob->center.y + ob->lengthPt});
        }
    }
    for (uint32_t tlcid : overlay_.sel.tlcPlates) {
        if (const TlcPlateAnnotation* tp = graph_.findTlcPlate(tlcid)) includeRect(tp->rect);
    }
    for (uint32_t stid : overlay_.sel.stoichiometryTables) {
        if (const StoichiometryTableAnnotation* st = graph_.findStoichiometryTable(stid)) {
            includeRect(computeStoichiometryTableLayout(*st, style_.fontFamily).totalBoundsWithHeaders);
        }
    }
    for (uint32_t imid : overlay_.sel.images) {
        if (const CanvasImageAnnotation* im = graph_.findImage(imid)) {
            includeRect(im->rotatedWorldBounds());
        }
    }

    size_t totalSelCount = frameAtoms.size() + overlay_.sel.arrows.size() + overlay_.sel.curves.size() +
                           overlay_.sel.boxes.size() + overlay_.sel.brackets.size() + overlay_.sel.captions.size() +
                           overlay_.sel.symbols.size() + overlay_.sel.orbitals.size() + overlay_.sel.tlcPlates.size() +
                           overlay_.sel.stoichiometryTables.size() + overlay_.sel.images.size();
    bool onlySingleAtomOrBond = (totalSelCount <= 1 && frameAtoms.size() <= 1 &&
                                 overlay_.sel.symbols.empty() && overlay_.sel.captions.empty() &&
                                 overlay_.sel.brackets.empty() && overlay_.sel.arrows.empty() &&
                                 overlay_.sel.curves.empty() && overlay_.sel.orbitals.empty() &&
                                 overlay_.sel.tlcPlates.empty() && overlay_.sel.stoichiometryTables.empty() &&
                                 overlay_.sel.boxes.empty() && overlay_.sel.images.empty());
    bool onlySingleImage = (totalSelCount == 1 && overlay_.sel.images.size() == 1);
    bool onlySingleCaption = (totalSelCount == 1 && overlay_.sel.captions.size() == 1);
    if (!init || onlySingleAtomOrBond || onlySingleImage || onlySingleCaption) {
        overlay_.customRotationPivotSet = false;
        emit selectionTypographyChanged();
        return;
    }

    overlay_.hasSelectionFrame = true;
    overlay_.selectionFrameRectPt = r.expanded(5.5f);
    overlay_.rotationHandlePt = {
        (overlay_.selectionFrameRectPt.minX + overlay_.selectionFrameRectPt.maxX) * 0.5f,
        overlay_.selectionFrameRectPt.minY - 12.5f / std::max(0.35f, zoom_)
    };

    if (!preserveCustomPivot || !overlay_.customRotationPivotSet) {
        if (frameAtoms.size() >= 2) {
            ChemicalRotationPlan plan = graph_.computeChemicalRotationPlan(frameAtoms);
            overlay_.rotationPivotPt = (plan.hingeAtomId != 0 || otherSelCount == 0) ? plan.pivotPt : r.center();
            overlay_.customRotationPivotSet = (plan.hingeAtomId != 0);
        } else {
            overlay_.rotationPivotPt = r.center();
            overlay_.customRotationPivotSet = false;
        }
    }
    emit selectionTypographyChanged();
}

void ChemCanvasController::sproutReactionInDirection(Vec2 dirUnit) {
    if (overlay_.sel.atoms.empty()) return;
    undo_.pushState(graph_);

    ChemGraph sub = graph_.extractSubgraph(overlay_.sel);
    Rect2D b = sub.computeBounds();
    float span = (std::abs(dirUnit.x) > 0.5f) ? b.width() : b.height();
    float arrowLen = std::max(54.0f, style_.fixedBondLengthPt * 4.2f);
    float gap = 18.0f;

    Vec2 arrowStart = b.center() + dirUnit * (span * 0.5f + gap);
    Vec2 arrowEnd = arrowStart + dirUnit * arrowLen;
    graph_.addArrow(ReactionArrow::makeStraight(0, arrowStart, arrowEnd, ArrowKind::Straight));

    Vec2 prodOffset = dirUnit * (span + arrowLen + gap * 2.0f);
    auto prodAtoms = graph_.mergeSubgraph(sub, prodOffset);

    clearSelection();
    for (uint32_t aid : prodAtoms) {
        overlay_.sel.atoms.insert(aid);
        for (uint32_t bid : graph_.incidentBonds(aid)) overlay_.sel.bonds.insert(bid);
    }
    spatial_.syncWithGraph(graph_);
    recomputeSelectionFrame();
    emit statusMessageRequested(i18n::tr(language_, "已快速生成反应式与产物副本 (Ctrl+方向键)"));
    emit sceneChanged();
}

bool ChemCanvasController::performUndo() {
    if (overlay_.imageCropActive) {
        cancelImageCrop();
        emit statusMessageRequested(i18n::tr(language_, "已取消图片裁剪"));
        return true;
    }
    const uint32_t prevRows = pages_.rows();
    const uint32_t prevCols = pages_.cols();
    const PaperSize prevPaper = pages_.paperSize();
    const PageOrientation prevOrient = pages_.orientation();
    if (!undo_.undo(graph_, &pages_)) return false;
    clearSelection();
    spatial_.invalidate();
    spatial_.syncWithGraph(graph_);
    updateHoverState(lastCursorDocPt_);
    if (pages_.rows() != prevRows || pages_.cols() != prevCols ||
        pages_.paperSize() != prevPaper || pages_.orientation() != prevOrient) {
        emit pageGridChanged();
    }
    emit sceneChanged();
    return true;
}

bool ChemCanvasController::performRedo() {
    const uint32_t prevRows = pages_.rows();
    const uint32_t prevCols = pages_.cols();
    const PaperSize prevPaper = pages_.paperSize();
    const PageOrientation prevOrient = pages_.orientation();
    if (!undo_.redo(graph_, &pages_)) return false;
    clearSelection();
    spatial_.invalidate();
    spatial_.syncWithGraph(graph_);
    updateHoverState(lastCursorDocPt_);
    if (pages_.rows() != prevRows || pages_.cols() != prevCols ||
        pages_.paperSize() != prevPaper || pages_.orientation() != prevOrient) {
        emit pageGridChanged();
    }
    emit sceneChanged();
    return true;
}

void ChemCanvasController::pushPageGridUndoState() {
    undo_.pushPageGridState(pages_);
}

bool ChemCanvasController::addPageColumnRight() {
    if (!pages_.canAddColumnRight()) return false;
    undo_.pushPageGridState(pages_);
    if (!pages_.addColumnRight()) return false;
    emit pageGridChanged();
    emit sceneChanged();
    return true;
}

bool ChemCanvasController::removePageColumnRight() {
    if (!pages_.canRemoveColumnRight()) return false;
    undo_.pushPageGridState(pages_);
    if (!pages_.removeColumnRight()) return false;
    emit pageGridChanged();
    emit sceneChanged();
    return true;
}

bool ChemCanvasController::addPageRowBottom() {
    if (!pages_.canAddRowBottom()) return false;
    undo_.pushPageGridState(pages_);
    if (!pages_.addRowBottom()) return false;
    emit pageGridChanged();
    emit sceneChanged();
    return true;
}

bool ChemCanvasController::removePageRowBottom() {
    if (!pages_.canRemoveRowBottom()) return false;
    undo_.pushPageGridState(pages_);
    if (!pages_.removeRowBottom()) return false;
    emit pageGridChanged();
    emit sceneChanged();
    return true;
}

uint32_t ChemCanvasController::insertImageFromBlob(std::shared_ptr<const CanvasImageBlob> blob,
                                                   std::optional<Vec2> docCenterPt) {
    if (!blob || blob->encodedBytes.empty()) return 0;

    Rect2D pageInner = pages_.pageInnerMarginRect(0, 0);
    const float maxW = std::max(64.0f, std::min(320.0f, pageInner.width() * 0.72f));
    const float maxH = std::max(64.0f, std::min(320.0f, pageInner.height() * 0.72f));
    // Apply one single uniform scale factor so even extreme aspect ratios (e.g., 4000x100 or 4000x1) stay undistorted.
    const float rawW = float(std::max<uint32_t>(1u, blob->pixelWidth)) * 0.75f;
    const float rawH = float(std::max<uint32_t>(1u, blob->pixelHeight)) * 0.75f;
    float scale = std::min({1.0f, maxW / rawW, maxH / rawH});
    const float scaledMaxSide = std::max(rawW * scale, rawH * scale);
    if (scaledMaxSide < 24.0f) {
        scale = std::min({maxW / rawW, maxH / rawH, 24.0f / std::max(rawW, rawH)});
    }
    const float wPt = rawW * scale;
    const float hPt = rawH * scale;

    Vec2 center = docCenterPt.value_or(lastCursorDocPt_);
    Rect2D docBounds = pages_.totalDocumentRect();
    if (!docCenterPt.has_value() && !docBounds.contains(center)) {
        center = pages_.pageRect(0, 0).center();
    }

    CanvasImageAnnotation ann;
    ann.rect = {center.x - wPt * 0.5f, center.y - hPt * 0.5f,
                center.x + wPt * 0.5f, center.y + hPt * 0.5f};
    ann.rotationDeg = 0.0f;
    ann.opacity = 1.0f;
    ann.zOrder = -1;
    ann.lockAspectRatio = true;
    ann.blob = std::move(blob);

    undo_.pushState(graph_);
    const uint32_t iid = graph_.addImage(ann);
    clearSelection();
    overlay_.sel.images.insert(iid);
    spatial_.syncWithGraph(graph_);
    recomputeSelectionFrame();
    emit sceneChanged();
    return iid;
}

uint32_t ChemCanvasController::insertImageFromBytes(const QByteArray& rawBytes,
                                                    std::optional<Vec2> docCenterPt,
                                                    QString* outError) {
    auto blob = ClipboardCodec::createImageBlobFromBytes(rawBytes, outError);
    if (!blob || blob->encodedBytes.empty()) return 0;
    return insertImageFromBlob(std::move(blob), docCenterPt);
}

uint32_t ChemCanvasController::insertImageFromQImage(const QImage& image,
                                                     std::optional<Vec2> docCenterPt,
                                                     QString* outError) {
    auto blob = ClipboardCodec::createImageBlobFromQImage(image, outError);
    if (!blob || blob->encodedBytes.empty()) return 0;
    return insertImageFromBlob(std::move(blob), docCenterPt);
}

bool ChemCanvasController::unpackEmbeddedCdxmlFromImage(uint32_t imageId) {
    const CanvasImageAnnotation* im = graph_.findImage(imageId);
    if (!im || !im->blob || im->blob->encodedBytes.empty()) return false;
    QByteArray raw(reinterpret_cast<const char*>(im->blob->encodedBytes.data()),
                   qsizetype(im->blob->encodedBytes.size()));
    auto cdxmlOpt = ClipboardCodec::extractCdxmlFromPng(raw);
    if (!cdxmlOpt || cdxmlOpt->empty()) return false;

    ChemGraph unpacked;
    if (!IoChemBridge::readCdxmlString(*cdxmlOpt, unpacked) || !unpacked.hasAnyDrawableContent()) {
        return false;
    }

    const Rect2D targetRect = im->rect;
    const float targetRotDeg = im->rotationDeg;
    const float normRotDeg = std::remainder(targetRotDeg, 360.0f);
    const bool hasAxisAlignedOnlyObjects =
        !unpacked.boxes().empty() || !unpacked.brackets().empty() ||
        !unpacked.tlcPlates().empty() || !unpacked.stoichiometryTables().empty();
    if (std::abs(normRotDeg) >= 1e-3f && hasAxisAlignedOnlyObjects) {
        emit statusMessageRequested(i18n::tr(language_, "该旋转图片包含不支持旋转编辑的对象，已保留原图片"));
        return false;
    }
    const Rect2D srcRect = ClipboardCodec::extractRenderRectHint(*cdxmlOpt).value_or(unpacked.computeBounds());
    Vec2 mergeOffset{0.0f, 0.0f};
    if (srcRect.isValid() && targetRect.isValid()) {
        const float sx = targetRect.width() / std::max(1e-3f, srcRect.width());
        const float sy = targetRect.height() / std::max(1e-3f, srcRect.height());
        const float rotRad = targetRotDeg * (kPi / 180.0f);
        unpacked.transformAllObjects(srcRect.center(), sx, sy, rotRad, targetRect.center());
    } else {
        mergeOffset = targetRect.center() - unpacked.computeBounds().center();
    }

    undo_.pushState(graph_);
    graph_.removeImage(imageId);
    clearSelection();
    overlay_.sel = graph_.mergeSubgraphWithSelection(unpacked, mergeOffset);
    IoChemBridge::refreshAutoCIP(graph_, style_.fontSizePt);
    spatial_.syncWithGraph(graph_);
    recomputeSelectionFrame();
    emit statusMessageRequested(i18n::tr(language_, "已从图片内嵌数据还原为可编辑化学结构"));
    emit sceneChanged();
    return true;
}

bool ChemCanvasController::beginImageCrop(uint32_t imageId) {
    const CanvasImageAnnotation* im = graph_.findImage(imageId);
    if (!im || !im->isVisuallyDrawable() || !im->blob || im->blob->encodedBytes.empty()) return false;
    clearSelection();
    overlay_.sel.images.insert(imageId);
    overlay_.imageCropActive = true;
    overlay_.cropImageId = imageId;
    overlay_.cropUvRect = {0.0f, 0.0f, 1.0f, 1.0f};
    overlay_.hoverCropHandle = -1;
    recomputeSelectionFrame();
    updateHoverState(lastCursorDocPt_);
    emit statusMessageRequested(i18n::tr(language_, "图片裁剪模式：拖动边框调整范围，按 Enter 确认裁剪，按 Esc 取消"));
    emit sceneChanged();
    return true;
}

bool ChemCanvasController::commitImageCrop() {
    if (!overlay_.imageCropActive) return false;
    const uint32_t imgId = overlay_.cropImageId;
    const Rect2D uv = overlay_.cropUvRect;
    const bool isUnchangedFull =
        std::abs(uv.minX) < 1e-4f && std::abs(uv.minY) < 1e-4f &&
        std::abs(uv.maxX - 1.0f) < 1e-4f && std::abs(uv.maxY - 1.0f) < 1e-4f;
    if (isUnchangedFull) {
        cancelImageCrop();
        emit statusMessageRequested(QString());
        return false;
    }
    const bool applied = cropImageNormalized(imgId, uv);
    if (!applied) {
        // Keep crop overlay intact if decode/encode failed so user never loses their crop box!
        emit sceneChanged();
    }
    return applied;
}

void ChemCanvasController::cancelImageCrop() {
    if (!overlay_.imageCropActive) return;
    overlay_.imageCropActive = false;
    overlay_.cropImageId = 0;
    overlay_.cropUvRect = {0.0f, 0.0f, 1.0f, 1.0f};
    overlay_.hoverCropHandle = -1;
    if (dragAction_ == DragAction::CropImageHandle || dragAction_ == DragAction::MoveImageCropRect) {
        dragAction_ = DragAction::None;
    }
    updateHoverState(lastCursorDocPt_);
    emit statusMessageRequested(QString());
    emit sceneChanged();
}

bool ChemCanvasController::cropImageNormalized(uint32_t imageId, Rect2D uvRect) {
    if (!std::isfinite(uvRect.minX) || !std::isfinite(uvRect.minY) ||
        !std::isfinite(uvRect.maxX) || !std::isfinite(uvRect.maxY)) {
        return false;
    }
    CanvasImageAnnotation* im = graph_.findImageMutable(imageId);
    if (!im || !im->isVisuallyDrawable() || !im->blob || im->blob->encodedBytes.empty()) return false;

    const float u0 = std::clamp(std::min(uvRect.minX, uvRect.maxX), 0.0f, 1.0f);
    const float u1 = std::clamp(std::max(uvRect.minX, uvRect.maxX), 0.0f, 1.0f);
    const float v0 = std::clamp(std::min(uvRect.minY, uvRect.maxY), 0.0f, 1.0f);
    const float v1 = std::clamp(std::max(uvRect.minY, uvRect.maxY), 0.0f, 1.0f);
    if ((u1 - u0) < 1e-6f || (v1 - v0) < 1e-6f) return false;

    QImage fullImg = ClipboardCodec::decodeImageBlobForPainter(im->blob, /*maxDimensionPx=*/0);
    if (fullImg.isNull() || fullImg.width() <= 0 || fullImg.height() <= 0) return false;

    const int W = fullImg.width();
    const int H = fullImg.height();
    const int px0 = std::clamp(int(std::floor(u0 * float(W) + 1e-4f)), 0, std::max(0, W - 1));
    const int py0 = std::clamp(int(std::floor(v0 * float(H) + 1e-4f)), 0, std::max(0, H - 1));
    const int px1 = std::clamp(int(std::ceil(u1 * float(W) - 1e-4f)), px0 + 1, W);
    const int py1 = std::clamp(int(std::ceil(v1 * float(H) - 1e-4f)), py0 + 1, H);
    if (px0 == 0 && py0 == 0 && px1 == W && py1 == H) {
        if (overlay_.imageCropActive && overlay_.cropImageId == imageId) {
            cancelImageCrop();
        }
        return false;
    }

    QImage cropped = fullImg.copy(px0, py0, px1 - px0, py1 - py0);
    QString encodeErr;
    auto newBlob = encodeDerivedImageBlob(std::move(cropped), im->blob, &encodeErr);
    if (!newBlob || newBlob->encodedBytes.empty()) {
        if (!encodeErr.isEmpty()) emit statusMessageRequested(encodeErr);
        return false;
    }

    const float effU0 = float(px0) / float(W);
    const float effU1 = float(px1) / float(W);
    const float effV0 = float(py0) / float(H);
    const float effV1 = float(py1) / float(H);

    const Rect2D origRect = im->rect;
    const Vec2 origCtr = origRect.center();
    const float lx0 = origRect.minX + origRect.width() * effU0;
    const float lx1 = origRect.minX + origRect.width() * effU1;
    const float ly0 = origRect.minY + origRect.height() * effV0;
    const float ly1 = origRect.minY + origRect.height() * effV1;
    // Preserve exact pixel-to-pt scale without distorting extreme aspect ratio thin images!
    const float newW = std::max(1e-3f, lx1 - lx0);
    const float newH = std::max(1e-3f, ly1 - ly0);
    const Vec2 localSubCenter{(lx0 + lx1) * 0.5f, (ly0 + ly1) * 0.5f};

    Vec2 worldNewCenter = localSubCenter;
    if (std::abs(im->rotationDeg) >= 1e-3f) {
        const float rad = im->rotationDeg * (kPi / 180.0f);
        const float cs = std::cos(rad);
        const float sn = std::sin(rad);
        const Vec2 d = localSubCenter - origCtr;
        worldNewCenter = {origCtr.x + d.x * cs - d.y * sn, origCtr.y + d.x * sn + d.y * cs};
    }
    const Rect2D newRect{
        worldNewCenter.x - newW * 0.5f, worldNewCenter.y - newH * 0.5f,
        worldNewCenter.x + newW * 0.5f, worldNewCenter.y + newH * 0.5f
    };

    const uint32_t storedW = newBlob->pixelWidth;
    const uint32_t storedH = newBlob->pixelHeight;
    undo_.pushState(graph_);
    if (CanvasImageAnnotation* dst = graph_.findImageMutable(imageId)) {
        dst->blob = std::move(newBlob);
        dst->rect = newRect;
    }
    graph_.bumpRevision();
    overlay_.imageCropActive = false;
    overlay_.cropImageId = 0;
    overlay_.hoverCropHandle = -1;
    overlay_.sel.clear();
    overlay_.sel.images.insert(imageId);
    spatial_.syncWithGraph(graph_);
    recomputeSelectionFrame();
    updateHoverState(lastCursorDocPt_);
    emit statusMessageRequested(i18n::tr(language_, "已裁剪图片 (%1×%2 px)").arg(storedW).arg(storedH));
    emit sceneChanged();
    return true;
}

bool ChemCanvasController::rotateImageByDeg(uint32_t imageId, float deltaDeg) {
    if (!std::isfinite(deltaDeg)) return false;
    const CanvasImageAnnotation* im = graph_.findImage(imageId);
    if (!im) return false;
    return setImageRotationDeg(imageId, im->rotationDeg + deltaDeg);
}

bool ChemCanvasController::setImageRotationDeg(uint32_t imageId, float deg) {
    if (!std::isfinite(deg)) return false;
    CanvasImageAnnotation* im = graph_.findImageMutable(imageId);
    if (!im) return false;
    const float nextDeg = normalizeAngleDeg(deg);
    if (std::abs(nextDeg - im->rotationDeg) < 1e-4f) return false;
    undo_.pushState(graph_);
    if (CanvasImageAnnotation* dst = graph_.findImageMutable(imageId)) {
        dst->rotationDeg = nextDeg;
    }
    graph_.bumpRevision();
    spatial_.syncWithGraph(graph_);
    recomputeSelectionFrame();
    updateHoverState(lastCursorDocPt_);
    emit statusMessageRequested(i18n::tr(language_, "已设置图片旋转角度: %1°").arg(nextDeg, 0, 'f', 1));
    emit sceneChanged();
    return true;
}

bool ChemCanvasController::resetImageAspectRatio(uint32_t imageId) {
    CanvasImageAnnotation* im = graph_.findImageMutable(imageId);
    if (!im || !im->blob || im->blob->pixelWidth == 0 || im->blob->pixelHeight == 0) return false;
    const float pw = float(im->blob->pixelWidth);
    const float ph = float(im->blob->pixelHeight);
    const float curW = std::max(1e-3f, im->rect.width());
    const float curH = std::max(1e-3f, im->rect.height());
    // Compute one single uniform pt-per-pixel factor preserving visual area while guaranteeing exact native aspect!
    const float area = curW * curH;
    float ptPerPx = std::sqrt(area / std::max(1.0f, pw * ph));
    const float minLongSide = 12.0f;
    if (std::max(pw, ph) * ptPerPx < minLongSide) {
        ptPerPx = minLongSide / std::max(pw, ph);
    }
    const float newW = pw * ptPerPx;
    const float newH = ph * ptPerPx;
    if (std::abs(newW - curW) < 1e-3f && std::abs(newH - curH) < 1e-3f) return false;
    const Vec2 c = im->rect.center();
    undo_.pushState(graph_);
    if (CanvasImageAnnotation* dst = graph_.findImageMutable(imageId)) {
        dst->rect = {c.x - newW * 0.5f, c.y - newH * 0.5f, c.x + newW * 0.5f, c.y + newH * 0.5f};
    }
    graph_.bumpRevision();
    spatial_.syncWithGraph(graph_);
    recomputeSelectionFrame();
    updateHoverState(lastCursorDocPt_);
    emit statusMessageRequested(i18n::tr(language_, "已恢复图片原始宽高比"));
    emit sceneChanged();
    return true;
}

bool ChemCanvasController::setImageLockAspectRatio(uint32_t imageId, bool locked) {
    CanvasImageAnnotation* im = graph_.findImageMutable(imageId);
    if (!im || im->lockAspectRatio == locked) return false;
    undo_.pushState(graph_);
    if (CanvasImageAnnotation* dst = graph_.findImageMutable(imageId)) {
        dst->lockAspectRatio = locked;
    }
    graph_.bumpRevision();
    emit statusMessageRequested(locked
        ? i18n::tr(language_, "已锁定图片纵横比（拖动边角等比缩放，拖动四边自由拉伸）")
        : i18n::tr(language_, "已取消锁定图片纵横比（拖动边角或四边均可自由拉伸）"));
    emit sceneChanged();
    return true;
}

bool ChemCanvasController::setImageZOrder(uint32_t imageId, int16_t zOrder) {
    CanvasImageAnnotation* im = graph_.findImageMutable(imageId);
    if (!im || im->zOrder == zOrder) return false;
    undo_.pushState(graph_);
    if (CanvasImageAnnotation* dst = graph_.findImageMutable(imageId)) {
        dst->zOrder = zOrder;
    }
    graph_.bumpRevision();
    spatial_.syncWithGraph(graph_);
    emit sceneChanged();
    return true;
}

void ChemCanvasController::selectAll() {
    overlay_.sel.clear();
    for (const auto& a : graph_.atoms())     overlay_.sel.atoms.insert(a.id);
    for (const auto& b : graph_.bonds())     overlay_.sel.bonds.insert(b.id);
    for (const auto& ar : graph_.arrows())   overlay_.sel.arrows.insert(ar.id);
    for (const auto& cv : graph_.curves())   overlay_.sel.curves.insert(cv.id);
    for (const auto& bx : graph_.boxes())    overlay_.sel.boxes.insert(bx.id);
    for (const auto& br : graph_.brackets()) overlay_.sel.brackets.insert(br.id);
    for (const auto& tc : graph_.captions()) overlay_.sel.captions.insert(tc.id);
    for (const auto& s : graph_.symbols())   overlay_.sel.symbols.insert(s.id);
    for (const auto& ob : graph_.orbitals()) overlay_.sel.orbitals.insert(ob.id);
    for (const auto& tp : graph_.tlcPlates())overlay_.sel.tlcPlates.insert(tp.id);
    for (const auto& st : graph_.stoichiometryTables()) overlay_.sel.stoichiometryTables.insert(st.id);
    for (const auto& im : graph_.images())   overlay_.sel.images.insert(im.id);
    recomputeSelectionFrame();
    emit sceneChanged();
}

void ChemCanvasController::clearSelection() {
    overlay_.sel.clear();
    overlay_.hasSelectionFrame = false;
    overlay_.hasAngleOverlay = false;
    overlay_.customRotationPivotSet = false;
    overlay_.imageCropActive = false;
    overlay_.cropImageId = 0;
    overlay_.hoverCropHandle = -1;
    emit selectionTypographyChanged();
    emit sceneChanged();
}

void ChemCanvasController::selectSingleImage(uint32_t imageId) {
    if (!graph_.findImage(imageId)) return;
    clearSelection();
    overlay_.sel.images.insert(imageId);
    recomputeSelectionFrame();
    updateHoverState(lastCursorDocPt_);
    emit sceneChanged();
}

void ChemCanvasController::selectStoichiometryTable(uint32_t tableId) {
    spatial_.syncWithGraph(graph_);
    overlay_.sel.clear();
    if (graph_.findStoichiometryTable(tableId)) {
        overlay_.sel.stoichiometryTables.insert(tableId);
    }
    if (tool_ == ActiveTool::ReactionStoichiometry) {
        tool_ = lastSelectionTool_;
        emit toolStateChanged();
    }
    recomputeSelectionFrame();
    updateHoverState(lastCursorDocPt_);
    emit sceneChanged();
}

void ChemCanvasController::deleteSelectionOrHovered() {
    bool hasSel = !overlay_.sel.empty();
    if (!hasSel && overlay_.hoverHit.kind == HitKind::None) return;

    undo_.pushState(graph_);
    if (hasSel) {
        std::vector<uint32_t> bondsToDel(overlay_.sel.bonds.begin(), overlay_.sel.bonds.end());
        std::vector<uint32_t> atomsToDel(overlay_.sel.atoms.begin(), overlay_.sel.atoms.end());
        std::vector<uint32_t> arrowsToDel(overlay_.sel.arrows.begin(), overlay_.sel.arrows.end());
        std::vector<uint32_t> curvesToDel(overlay_.sel.curves.begin(), overlay_.sel.curves.end());
        std::vector<uint32_t> boxesToDel(overlay_.sel.boxes.begin(), overlay_.sel.boxes.end());
        std::vector<uint32_t> bracketsToDel(overlay_.sel.brackets.begin(), overlay_.sel.brackets.end());
        std::vector<uint32_t> captionsToDel(overlay_.sel.captions.begin(), overlay_.sel.captions.end());
        std::vector<uint32_t> symbolsToDel(overlay_.sel.symbols.begin(), overlay_.sel.symbols.end());
        if (!atomsToDel.empty() && !graph_.symbols().empty()) {
            const std::unordered_set<uint32_t> delAtomSet(atomsToDel.begin(), atomsToDel.end());
            for (const auto& s : graph_.symbols()) {
                if (s.attachedAtomId == 0 && !overlay_.sel.symbols.count(s.id)) {
                    const uint32_t hid = graph_.resolveSymbolHostAtomId(s);
                    if (hid != 0 && delAtomSet.count(hid)) {
                        symbolsToDel.push_back(s.id);
                    }
                }
            }
        }
        std::vector<uint32_t> orbsToDel(overlay_.sel.orbitals.begin(), overlay_.sel.orbitals.end());
        std::vector<uint32_t> tlcsToDel(overlay_.sel.tlcPlates.begin(), overlay_.sel.tlcPlates.end());
        std::vector<uint32_t> stoichToDel(overlay_.sel.stoichiometryTables.begin(), overlay_.sel.stoichiometryTables.end());
        std::vector<uint32_t> imagesToDel(overlay_.sel.images.begin(), overlay_.sel.images.end());

        for (uint32_t id : bondsToDel)    graph_.removeBond(id);
        for (uint32_t id : atomsToDel)    graph_.removeAtom(id);
        for (uint32_t id : arrowsToDel)   graph_.removeArrow(id);
        for (uint32_t id : curvesToDel)   graph_.removeCurve(id);
        for (uint32_t id : boxesToDel)    graph_.removeBox(id);
        for (uint32_t id : bracketsToDel) graph_.removeBracket(id);
        for (uint32_t id : captionsToDel) {
            if (const TextCaption* tc = graph_.findCaption(id)) {
                if (tc->ownerKind == CaptionOwnerKind::StereoAtom) {
                    if (Atom* a = graph_.findAtomMutable(tc->ownerId)) a->hideAutoStereo = true;
                } else if (tc->ownerKind == CaptionOwnerKind::StereoBond) {
                    if (Bond* b = graph_.findBondMutable(tc->ownerId)) b->hideAutoStereo = true;
                }
            }
            graph_.removeCaption(id);
        }
        for (uint32_t id : symbolsToDel)  graph_.removeSymbol(id);
        for (uint32_t id : orbsToDel)     graph_.removeOrbital(id);
        for (uint32_t id : tlcsToDel)     graph_.removeTlcPlate(id);
        for (uint32_t id : stoichToDel)   graph_.removeStoichiometryTable(id);
        for (uint32_t id : imagesToDel)   graph_.removeImage(id);
        clearSelection();
    } else {
        switch (overlay_.hoverHit.kind) {
            case HitKind::Atom: {
                const uint32_t delAid = overlay_.hoverHit.id;
                std::vector<uint32_t> orphanSyms;
                for (const auto& s : graph_.symbols()) {
                    if (s.attachedAtomId == 0 && graph_.resolveSymbolHostAtomId(s) == delAid) {
                        orphanSyms.push_back(s.id);
                    }
                }
                graph_.removeAtom(delAid);
                for (uint32_t sid : orphanSyms) graph_.removeSymbol(sid);
                break;
            }
            case HitKind::Bond:      graph_.removeBond(overlay_.hoverHit.id); break;
            case HitKind::Arrow:     graph_.removeArrow(overlay_.hoverHit.id); break;
            case HitKind::Curve:     graph_.removeCurve(overlay_.hoverHit.id); break;
            case HitKind::BoxBorder: graph_.removeBox(overlay_.hoverHit.id); break;
            case HitKind::Bracket:   graph_.removeBracket(overlay_.hoverHit.id); break;
            case HitKind::Symbol:    graph_.removeSymbol(overlay_.hoverHit.id); break;
            case HitKind::Caption:
                if (const TextCaption* tc = graph_.findCaption(overlay_.hoverHit.id)) {
                    if (tc->ownerKind == CaptionOwnerKind::StereoAtom) {
                        if (Atom* a = graph_.findAtomMutable(tc->ownerId)) a->hideAutoStereo = true;
                    } else if (tc->ownerKind == CaptionOwnerKind::StereoBond) {
                        if (Bond* b = graph_.findBondMutable(tc->ownerId)) b->hideAutoStereo = true;
                    }
                }
                graph_.removeCaption(overlay_.hoverHit.id);
                break;
            case HitKind::Orbital:   graph_.removeOrbital(overlay_.hoverHit.id); break;
            case HitKind::TlcPlate:
                if (overlay_.hoverHit.subIndex >= 0 && overlay_.hoverHit.subIndex < TlcHitSub::LaneBase) {
                    if (TlcPlateAnnotation* tp = graph_.findTlcPlateMutable(overlay_.hoverHit.id)) {
                        if (overlay_.hoverHit.subIndex < int(tp->spots.size())) {
                            tp->spots.erase(tp->spots.begin() + overlay_.hoverHit.subIndex);
                        }
                    }
                } else {
                    graph_.removeTlcPlate(overlay_.hoverHit.id);
                }
                break;
            case HitKind::StoichiometryTable:
                graph_.removeStoichiometryTable(overlay_.hoverHit.id);
                break;
            case HitKind::ImageBody:
            case HitKind::ImageCorner:
            case HitKind::ImageEdge:
            case HitKind::ImageRotateHandle:
                graph_.removeImage(overlay_.hoverHit.id);
                break;
            default: break;
        }
        overlay_.hoverHit = {};
    }
    graph_.syncAttachedSymbols(style_.fontFamily, style_.fontSizePt, overlay_.autoFormulaSubscript, true);
    IoChemBridge::refreshAutoCIP(graph_, style_.fontSizePt);
    spatial_.syncWithGraph(graph_);
    recomputeSelectionFrame();
    emit sceneChanged();
}

bool ChemCanvasController::cutSelectionToClipboard() {
    if (overlay_.sel.empty()) return false;
    if (overlay_.imageCropActive) cancelImageCrop();
    if (!copySelectionToClipboard()) return false;
    deleteSelectionOrHovered();
    emit statusMessageRequested(i18n::tr(language_, "已剪切选中内容到剪贴板 (Ctrl+X)"));
    return true;
}

bool ChemCanvasController::copySelectionToClipboard() {
    return copySelectionAs(ClipboardCopyFormat::SmartTransparentHdAndVector);
}

bool ChemCanvasController::copySelectionAs(ClipboardCopyFormat fmt) {
    ChemGraph sub = graph_.extractSubgraph(overlay_.sel);
    IoChemBridge::refreshAutoCIP(sub, style_.fontSizePt);
    if (!sub.hasAnyDrawableContent()) return false;

    const bool hasChemContent = !sub.atoms().empty() || !sub.arrows().empty() || !sub.boxes().empty() ||
                                !sub.curves().empty() || !sub.brackets().empty() || !sub.captions().empty() ||
                                !sub.orbitals().empty() || !sub.tlcPlates().empty() ||
                                !sub.stoichiometryTables().empty() || !sub.symbols().empty();

    Rect2D bounds = sub.computeBounds(&style_);
    auto* mime = new QMimeData();
    const bool autoSub = overlay_.autoFormulaSubscript;

    auto writePngBytes = [](const QImage& img, const char* fmtStr = "PNG", int qual = -1) {
        QByteArray ba;
        QBuffer buf(&ba);
        buf.open(QIODevice::WriteOnly);
        img.save(&buf, fmtStr, qual);
        return ba;
    };

    const uint64_t stageGen = ++g_clipboardStageGen;

    switch (fmt) {
        case ClipboardCopyFormat::SmartTransparentHdAndVector: {
            std::string cdxmlStr = IoChemBridge::writeCdxmlString(sub, style_, pages_);
            const std::string embedCdxmlBase = (cdxmlStr.size() <= 8u * 1024u * 1024u)
                ? cdxmlStr : std::string{};
            const QString token = ClipboardCodec::storeAppClipboardSnapshot(sub, style_, pages_, cdxmlStr);
            const QByteArray tokenBytes = token.toUtf8();
            const QByteArray cdxmlBytes = QByteArray::fromStdString(cdxmlStr);
            const bool hasEmbeddedImages = !sub.images().empty();
            // Stage 1 caps embedded image decode for SVG so copying scenes with large photos publishes instantly;
            // Stage 2 upgrades to full-resolution SVG + 4K PNG on the next tick.
            const QByteArray stage1SvgBytes = IoChemBridge::renderToSvgBytes(
                sub, style_, bounds, autoSub, /*physicalScale=*/2.4f, embedCdxmlBase,
                /*maxImageDecodeDimPx=*/hasEmbeddedImages ? 512 : 0);

            QByteArray molBytes;
            if (!sub.atoms().empty()) {
                std::string molStr = IoChemBridge::exportChemTextFormat(sub, "mol", style_.fixedBondLengthPt);
                if (!molStr.empty()) molBytes = QByteArray::fromStdString(molStr);
            }

            // Stage 1 (immediate, bounded to <= 1200 px max edge): fast HD PNG + embedded CDXML iTXt + SVG + CDXML + UUID token.
            Rect2D quickRenderRect = bounds;
            QImage quickPng = IoChemBridge::renderToHiDpiImage(
                sub, style_, bounds, 300, /*transparentBackground=*/true, autoSub,
                /*minLongEdgePx=*/1200, /*maxLongEdgePx=*/1200, &quickRenderRect,
                /*maxImageDecodeDimPx=*/hasEmbeddedImages ? 1200 : 0);
            QByteArray quickPngBytes = writePngBytes(quickPng, "PNG");
            if (hasChemContent && !embedCdxmlBase.empty() && !quickPngBytes.isEmpty()) {
                const std::string hinted = ClipboardCodec::attachRenderRectHint(embedCdxmlBase, quickRenderRect);
                quickPngBytes = ClipboardCodec::embedCdxmlInPng(quickPngBytes, hinted);
            }

            auto populateSmartBundle = [&](QMimeData* dst, const QByteArray& pngPayload, const QByteArray& svgPayload) {
                dst->setData(QStringLiteral("application/x-jchemdraft-token"), tokenBytes);
                dst->setData(QStringLiteral("image/svg+xml"), svgPayload);
                dst->setData(QStringLiteral("image/x-inkscape-svg"), svgPayload);
                if (!pngPayload.isEmpty()) {
                    setClipboardPng(dst, pngPayload, quickPng);
                }
                populateCdxmlClipboardAliases(dst, cdxmlBytes);
                if (!molBytes.isEmpty()) {
                    dst->setData(QStringLiteral("chemical/x-mdl-molfile"), molBytes);
                }
            };

            populateSmartBundle(mime, quickPngBytes, stage1SvgBytes);
            if (!ClipboardCodec::publishClipboardMimeData(mime, tokenBytes)) return false;
            emit statusMessageRequested(i18n::tr(language_, "已复制：超清透明底图形 + 纯矢量 SVG 1.1 + 可编辑结构"));

            // Stage 2: compare target 4K dimensions BEFORE rendering; defer 4K rasterization and full-res
            // embedded-image SVG encoding to the next GUI tick (coalescing rapid Ctrl+C bursts) and offload
            // PNG DEFLATE + iTXt to the background lane.
            const QSize target4kSize = IoChemBridge::computeHiDpiImageSize(
                bounds, 1600, /*minLongEdgePx=*/4200, /*maxLongEdgePx=*/6000);
            const bool needs4kPng = (target4kSize.width() > quickPng.width() || target4kSize.height() > quickPng.height());
            if (needs4kPng || hasEmbeddedImages) {
                QPointer<ChemCanvasController> selfPtr(this);
                const StyleSheet styleSnap = style_;
                const std::string pngEmbedBase = hasChemContent ? embedCdxmlBase : std::string{};
                QTimer::singleShot(0, this, [stageGen, tokenBytes, stage1SvgBytes, embedCdxmlBase, cdxmlBytes, molBytes,
                                             pngEmbedBase, quickPngBytes, quickPng, needs4kPng, hasEmbeddedImages,
                                             sub = std::move(sub), styleSnap, bounds, autoSub, selfPtr]() mutable {
                    if (g_clipboardStageGen.load(std::memory_order_acquire) != stageGen) return;
                    QClipboard* cbNow = QApplication::clipboard();
                    if (!cbNow) return;
                    const QMimeData* curNow = cbNow->mimeData();
                    if (!curNow || curNow->data(QStringLiteral("application/x-jchemdraft-token")) != tokenBytes) {
                        return;
                    }
                    const QByteArray finalSvgBytes = hasEmbeddedImages
                        ? IoChemBridge::renderToSvgBytes(sub, styleSnap, bounds, autoSub, /*physicalScale=*/2.4f, embedCdxmlBase, 0)
                        : stage1SvgBytes;
                    if (!needs4kPng) {
                        auto* upgraded = new QMimeData();
                        upgraded->setData(QStringLiteral("application/x-jchemdraft-token"), tokenBytes);
                        upgraded->setData(QStringLiteral("image/svg+xml"), finalSvgBytes);
                        upgraded->setData(QStringLiteral("image/x-inkscape-svg"), finalSvgBytes);
                        if (!quickPngBytes.isEmpty()) {
                            setClipboardPng(upgraded, quickPngBytes, quickPng);
                        }
                        populateCdxmlClipboardAliases(upgraded, cdxmlBytes);
                        if (!molBytes.isEmpty()) upgraded->setData(QStringLiteral("chemical/x-mdl-molfile"), molBytes);
                        ClipboardCodec::publishClipboardMimeData(upgraded);
                        return;
                    }
                    Rect2D ultraRenderRect = bounds;
                    QImage ultraPng = IoChemBridge::renderToHiDpiImage(
                        sub, styleSnap, bounds, 1600, /*transparentBackground=*/true, autoSub,
                        /*minLongEdgePx=*/4200, /*maxLongEdgePx=*/6000, &ultraRenderRect);
                    if (ultraPng.isNull()) return;
                    const std::string hintedCdxml = !pngEmbedBase.empty()
                        ? ClipboardCodec::attachRenderRectHint(pngEmbedBase, ultraRenderRect)
                        : std::string{};
                    ParallelExecutor::instance().enqueueBackgroundCoalesced(
                        kClipboardPngUpgradeSlot,
                        [stageGen, tokenBytes, finalSvgBytes, cdxmlBytes, molBytes, hintedCdxml, ultraPng, selfPtr]() {
                            if (g_clipboardStageGen.load(std::memory_order_acquire) != stageGen) return;
                            QByteArray ba;
                            QBuffer buf(&ba);
                            buf.open(QIODevice::WriteOnly);
                            if (!ultraPng.save(&buf, "PNG") || ba.isEmpty()) return;
                            if (!hintedCdxml.empty()) {
                                ba = ClipboardCodec::embedCdxmlInPng(ba, hintedCdxml);
                            }
                            if (g_clipboardStageGen.load(std::memory_order_acquire) != stageGen) return;
                            QCoreApplication* app = QCoreApplication::instance();
                            if (!app || QCoreApplication::closingDown()) return;
                            QMetaObject::invokeMethod(
                                app,
                                [stageGen, tokenBytes, finalSvgBytes, cdxmlBytes, molBytes, ba, ultraPng, selfPtr]() {
                                    if (g_clipboardStageGen.load(std::memory_order_acquire) != stageGen) return;
                                    QClipboard* cb = QApplication::clipboard();
                                    if (!cb) return;
                                    const QMimeData* cur = cb->mimeData();
                                    if (!cur || cur->data(QStringLiteral("application/x-jchemdraft-token")) != tokenBytes) {
                                        return; // User or another instance already updated the clipboard; never clobber!
                                    }
                                    auto* upgraded = new QMimeData();
                                    upgraded->setData(QStringLiteral("application/x-jchemdraft-token"), tokenBytes);
                                    upgraded->setData(QStringLiteral("image/svg+xml"), finalSvgBytes);
                                    upgraded->setData(QStringLiteral("image/x-inkscape-svg"), finalSvgBytes);
                                    setClipboardPng(upgraded, ba, ultraPng);
                                    populateCdxmlClipboardAliases(upgraded, cdxmlBytes);
                                    if (!molBytes.isEmpty()) {
                                        upgraded->setData(QStringLiteral("chemical/x-mdl-molfile"), molBytes);
                                    }
                                    ClipboardCodec::publishClipboardMimeData(upgraded);
                                    if (selfPtr) {
                                        emit selfPtr->statusMessageRequested(
                                            i18n::tr(selfPtr->language_, "已复制：4K 超清透明底图形 + 纯矢量 SVG 1.1 + 可编辑结构"));
                                    }
                                },
                                Qt::QueuedConnection);
                        });
                });
            }
            return true;
        }
        case ClipboardCopyFormat::SvgVectorOnly: {
            std::string cdxmlStr;
            std::string embedCdxml;
            bool metadataOmitted = false;
            if (sub.hasAnyDrawableContent()) {
                bool writeOk = false;
                cdxmlStr = IoChemBridge::writeCdxmlString(sub, style_, pages_, false, &writeOk);
                if (writeOk && !cdxmlStr.empty() && cdxmlStr.size() <= 8u * 1024u * 1024u) {
                    embedCdxml = cdxmlStr;
                } else if (!cdxmlStr.empty()) {
                    metadataOmitted = true;
                }
            }
            QByteArray svgBytes = IoChemBridge::renderToSvgBytes(sub, style_, bounds, autoSub, /*physicalScale=*/2.4f, embedCdxml);
            mime->setData(QStringLiteral("image/svg+xml"), svgBytes);
            mime->setData(QStringLiteral("image/x-inkscape-svg"), svgBytes);
            if (metadataOmitted && !cdxmlStr.empty()) {
                const QString token = ClipboardCodec::storeAppClipboardSnapshot(sub, style_, pages_, cdxmlStr);
                mime->setData(QStringLiteral("application/x-jchemdraft-token"), token.toUtf8());
                populateCdxmlClipboardAliases(mime, QByteArray::fromStdString(cdxmlStr));
            }
            if (!ClipboardCodec::publishClipboardMimeData(mime)) return false;
            emit statusMessageRequested(metadataOmitted
                ? i18n::tr(language_, "已复制为标准 W3C SVG 1.1 矢量图（内嵌可编辑数据超过 8 MiB 上限，已保留剪贴板可编辑副本）")
                : i18n::tr(language_, "已复制为标准 W3C SVG 1.1 纯矢量图"));
            return true;
        }
        case ClipboardCopyFormat::PngTransparent1200Dpi: {
            Rect2D renderedRect = bounds;
            QImage img = IoChemBridge::renderToHiDpiImage(sub, style_, bounds, 1600, true, autoSub,
                                                          /*minLongEdgePx=*/4200, /*maxLongEdgePx=*/6000, &renderedRect);
            QByteArray pngBytes = writePngBytes(img, "PNG");
            if (hasChemContent && !pngBytes.isEmpty()) {
                std::string xml = IoChemBridge::writeCdxmlString(sub, style_, pages_);
                if (xml.size() <= 8u * 1024u * 1024u) {
                    xml = ClipboardCodec::attachRenderRectHint(xml, renderedRect);
                    pngBytes = ClipboardCodec::embedCdxmlInPng(pngBytes, xml);
                }
            }
            setClipboardPng(mime, pngBytes, img);
            if (!ClipboardCodec::publishClipboardMimeData(mime)) return false;
            emit statusMessageRequested(i18n::tr(language_, "已复制为 4K 超清全透明底 PNG"));
            return true;
        }
        case ClipboardCopyFormat::PngWhite600Dpi: {
            Rect2D renderedRect = bounds;
            QImage img = IoChemBridge::renderToHiDpiImage(sub, style_, bounds, 600, false, autoSub,
                                                          2800, 6000, &renderedRect);
            QByteArray pngBytes = writePngBytes(img, "PNG");
            if (hasChemContent && !pngBytes.isEmpty()) {
                std::string xml = IoChemBridge::writeCdxmlString(sub, style_, pages_);
                if (xml.size() <= 8u * 1024u * 1024u) {
                    xml = ClipboardCodec::attachRenderRectHint(xml, renderedRect);
                    pngBytes = ClipboardCodec::embedCdxmlInPng(pngBytes, xml);
                }
            }
            setClipboardPng(mime, pngBytes, img);
#ifndef Q_OS_MACOS
            mime->setImageData(img);
#endif
            if (!ClipboardCodec::publishClipboardMimeData(mime)) return false;
            emit statusMessageRequested(i18n::tr(language_, "已复制为高清白底 PNG"));
            return true;
        }
        case ClipboardCopyFormat::JpgWhite600Dpi: {
            QImage img = IoChemBridge::renderToHiDpiImage(sub, style_, bounds, 600, false, autoSub, 2800);
            mime->setData(QStringLiteral("image/jpeg"), writePngBytes(img, "JPG", 96));
            mime->setImageData(img);
            if (!ClipboardCodec::publishClipboardMimeData(mime)) return false;
            emit statusMessageRequested(i18n::tr(language_, "已复制为高清白底 JPG"));
            return true;
        }
        case ClipboardCopyFormat::SvgSourceText: {
            std::string embedCdxml;
            if (sub.hasAnyDrawableContent()) {
                std::string xml = IoChemBridge::writeCdxmlString(sub, style_, pages_);
                if (xml.size() <= 8u * 1024u * 1024u) embedCdxml = std::move(xml);
            }
            QByteArray svgBytes = IoChemBridge::renderToSvgBytes(sub, style_, bounds, autoSub, 1.0f, embedCdxml);
            mime->setText(QString::fromUtf8(svgBytes));
            if (!ClipboardCodec::publishClipboardMimeData(mime)) return false;
            emit statusMessageRequested(i18n::tr(language_, "已复制 <svg> 源码文本"));
            return true;
        }
        case ClipboardCopyFormat::Smiles: {
            std::string s = IoChemBridge::exportChemTextFormat(sub, "can", style_.fixedBondLengthPt);
            mime->setText(QString::fromStdString(s));
            if (!ClipboardCodec::publishClipboardMimeData(mime)) return false;
            emit statusMessageRequested(i18n::tr(language_, "已复制 SMILES: %1").arg(QString::fromStdString(s)));
            return true;
        }
        case ClipboardCopyFormat::InChI: {
            std::string s = IoChemBridge::exportChemTextFormat(sub, "inchi", style_.fixedBondLengthPt);
            mime->setText(QString::fromStdString(s));
            if (!ClipboardCodec::publishClipboardMimeData(mime)) return false;
            emit statusMessageRequested(i18n::tr(language_, "已复制 InChI: %1").arg(QString::fromStdString(s)));
            return true;
        }
        case ClipboardCopyFormat::InChIKey: {
            std::string s = IoChemBridge::exportChemTextFormat(sub, "inchikey", style_.fixedBondLengthPt);
            mime->setText(QString::fromStdString(s));
            if (!ClipboardCodec::publishClipboardMimeData(mime)) return false;
            emit statusMessageRequested(i18n::tr(language_, "已复制 InChIKey: %1").arg(QString::fromStdString(s)));
            return true;
        }
        case ClipboardCopyFormat::MolfileV2000: {
            std::string s = IoChemBridge::exportChemTextFormat(sub, "mol", style_.fixedBondLengthPt);
            mime->setText(QString::fromStdString(s));
            if (!s.empty()) {
                mime->setData(QStringLiteral("chemical/x-mdl-molfile"), QByteArray::fromStdString(s));
            }
            if (!ClipboardCodec::publishClipboardMimeData(mime)) return false;
            emit statusMessageRequested(i18n::tr(language_, "已复制 MDL Molfile (V2000 .mol) 连接表文本"));
            return true;
        }
        case ClipboardCopyFormat::XyzCoords: {
            std::string s = IoChemBridge::exportChemTextFormat(sub, "xyz", style_.fixedBondLengthPt);
            mime->setText(QString::fromStdString(s));
            if (!ClipboardCodec::publishClipboardMimeData(mime)) return false;
            emit statusMessageRequested(i18n::tr(language_, "已复制 XYZ 笛卡尔原子坐标文本"));
            return true;
        }
        case ClipboardCopyFormat::CdxmlSource: {
            std::string s = IoChemBridge::writeCdxmlString(sub, style_, pages_);
            const QString token = ClipboardCodec::storeAppClipboardSnapshot(sub, style_, pages_, s);
            const QByteArray cdxmlBytes = QByteArray::fromStdString(s);
            mime->setData(QStringLiteral("application/x-jchemdraft-token"), token.toUtf8());
            mime->setText(QString::fromStdString(s));
            populateCdxmlClipboardAliases(mime, cdxmlBytes);
            if (!ClipboardCodec::publishClipboardMimeData(mime)) return false;
            emit statusMessageRequested(i18n::tr(language_, "已复制 CDXML 完整结构文档源码"));
            return true;
        }
        case ClipboardCopyFormat::FormulaExactMassEA: {
            FormulaStats fs = sub.computeFormulaAndWeight();
            mime->setText(i18n::tr(language_, "分子式: %1\n精确质量: %2 ([M+H]+ = %3, [M+Na]+ = %4)"
                                            "\n分子量: %5\n元素分析: %6")
                .arg(QString::fromStdString(fs.hillFormula))
                .arg(fs.exactMass, 0, 'f', 4)
                .arg(fs.exactMass + 1.007276, 0, 'f', 4)
                .arg(fs.exactMass + 22.989218, 0, 'f', 4)
                .arg(fs.molecularWeight, 0, 'f', 2)
                .arg(QString::fromStdString(fs.elementalAnalysis)));
            if (!ClipboardCodec::publishClipboardMimeData(mime)) return false;
            emit statusMessageRequested(i18n::tr(language_, "已复制分子式、HRMS 精确质量 ([M+H]+/[M+Na]+) 与元素分析报告！"));
            return true;
        }
        case ClipboardCopyFormat::IupacName: {
            std::string iupacPlain = IoChemBridge::generateIupacName(sub, {}, /*richItalicMarkup=*/false);
            if (iupacPlain.empty()) {
                delete mime;
                emit statusMessageRequested(i18n::tr(language_, "未能对当前选区生成 IUPAC 系统命名（请确保选中了有效分子结构）"));
                return false;
            }
            mime->setText(QString::fromStdString(iupacPlain));
            if (!ClipboardCodec::publishClipboardMimeData(mime)) return false;
            emit statusMessageRequested(i18n::tr(language_, "已复制 IUPAC 系统命名: %1").arg(QString::fromStdString(iupacPlain)));
            return true;
        }
    }
    delete mime;
    return false;
}

std::vector<uint32_t> ChemCanvasController::generateIupacCaptionsBelowSelection(std::string* outPlainSummary,
                                                                                bool allowFallbackAllMolecules) {
    if (outPlainSummary) outPlainSummary->clear();
    if (graph_.atoms().empty()) {
        emit statusMessageRequested(i18n::tr(language_, "当前画布没有分子结构，无法生成 IUPAC 系统命名"));
        return {};
    }

    // Collect target connected components from selection (or hovered atom/bond, or whole canvas fallback)
    std::unordered_set<uint32_t> seedAtoms = overlay_.sel.atoms;
    for (uint32_t bid : overlay_.sel.bonds) {
        if (const Bond* b = graph_.findBond(bid)) {
            seedAtoms.insert(b->atomA);
            seedAtoms.insert(b->atomB);
        }
    }
    if (seedAtoms.empty()) {
        if (overlay_.hoverHit.kind == HitKind::Atom) {
            seedAtoms.insert(overlay_.hoverHit.id);
        } else if (overlay_.hoverHit.kind == HitKind::Bond) {
            if (const Bond* b = graph_.findBond(overlay_.hoverHit.id)) {
                seedAtoms.insert(b->atomA);
                seedAtoms.insert(b->atomB);
            }
        }
    }

    std::vector<MoleculeComponent> targetComps;
    auto allComps = graph_.allConnectedComponents();
    if (!seedAtoms.empty()) {
        for (const auto& comp : allComps) {
            bool hit = false;
            for (uint32_t aid : comp.atomIds) {
                if (seedAtoms.count(aid)) { hit = true; break; }
            }
            if (hit) targetComps.push_back(comp);
        }
    } else if (allowFallbackAllMolecules || allComps.size() == 1) {
        targetComps = allComps;
    }

    if (targetComps.empty()) {
        emit statusMessageRequested(i18n::tr(language_, "请先框选或双击目标化合物，再按 Ctrl+N 在结构下方生成 IUPAC 系统命名"));
        return {};
    }

    struct PendingCaption {
        TextCaption tc;
        std::string plain;
    };
    std::vector<PendingCaption> toInsert;

    for (const auto& comp : targetComps) {
        std::unordered_set<uint32_t> aset(comp.atomIds.begin(), comp.atomIds.end());
        std::string richName = IoChemBridge::generateIupacName(graph_, aset, /*richItalicMarkup=*/true);
        if (richName.empty()) continue;

        // Compute visual bounding box of this compound (including heteroatom labels & owned stereo labels!)
        Rect2D molBounds{1e9f, 1e9f, -1e9f, -1e9f};
        for (uint32_t aid : comp.atomIds) {
            const Atom* a = graph_.findAtom(aid);
            if (!a) continue;
            molBounds.include(a->pos);
            Rect2D ar = estimateAtomLabelRect(graph_, *a, style_.fontSizePt);
            if (ar.maxX > ar.minX && ar.maxY > ar.minY) {
                molBounds.include({ar.minX, ar.minY});
                molBounds.include({ar.maxX, ar.maxY});
            }
            if (const TextCaption* sc = graph_.findStereoCaptionForAtom(aid)) {
                Rect2D sr = estimateCaptionWorldBounds(*sc);
                if (sr.maxX > sr.minX && sr.maxY > sr.minY) {
                    molBounds.include({sr.minX, sr.minY});
                    molBounds.include({sr.maxX, sr.maxY});
                }
            }
        }
        if (molBounds.minX > molBounds.maxX) continue;

        TextCaption tc;
        tc.text = richName;
        tc.fontFamily = style_.fontFamily;
        tc.fontSizePt = style_.fontSizePt;
        tc.autoFormulaSubscript = false; // Never auto-subscript digits in IUPAC locants / stems!
        tc.color = ColorRGBA::fromHex(0x0F172A);
        tc.pos = {molBounds.center().x, molBounds.maxY + style_.fontSizePt * 1.45f};

        Rect2D capBox = estimateCaptionWorldBounds(tc);
        if (capBox.maxX > capBox.minX && capBox.maxY > capBox.minY) {
            tc.pos.x += (molBounds.center().x - capBox.center().x);
            tc.pos.y += ((molBounds.maxY + 8.5f) - capBox.minY);
        }

        toInsert.push_back({std::move(tc), stripChemMarkup(richName)});
    }

    if (toInsert.empty()) {
        emit statusMessageRequested(i18n::tr(language_, "无法识别所选片段的有机 IUPAC 系统命名"));
        return {};
    }

    undo_.pushState(graph_);
    overlay_.sel.clear();
    std::vector<uint32_t> createdIds;
    std::string summary;
    for (size_t i = 0; i < toInsert.size(); ++i) {
        uint32_t cid = graph_.addCaption(toInsert[i].tc);
        createdIds.push_back(cid);
        overlay_.sel.captions.insert(cid);
        if (i > 0) summary += "; ";
        summary += toInsert[i].plain;
    }

    spatial_.syncWithGraph(graph_);
    recomputeSelectionFrame();
    if (outPlainSummary) *outPlainSummary = summary;
    emit statusMessageRequested(i18n::tr(language_, "已在结构下方生成 IUPAC 命名: %1").arg(QString::fromStdString(summary)));
    emit selectionTypographyChanged();
    emit sceneChanged();
    return createdIds;
}

bool ChemCanvasController::pasteFromClipboard() {
    const QMimeData* mime = QApplication::clipboard()->mimeData();
    if (!mime) return false;

    auto commitPastedGraph = [&](ChemGraph& pasted, const QString& toastMsg = {}) -> bool {
        if (!pasted.hasAnyDrawableContent()) return false;
        undo_.pushState(graph_);
        Rect2D b = pasted.computeBounds();
        Vec2 offset = lastCursorDocPt_ - b.center() + Vec2{12.0f, 12.0f};
        clearSelection();
        overlay_.sel = graph_.mergeSubgraphWithSelection(pasted, offset);
        IoChemBridge::refreshAutoCIP(graph_, style_.fontSizePt);
        spatial_.syncWithGraph(graph_);
        recomputeSelectionFrame();
        if (!toastMsg.isEmpty()) emit statusMessageRequested(toastMsg);
        emit sceneChanged();
        return true;
    };

    const QStringList offeredFormats = mime->formats();

    // Priority 1: Application-owned lossless snapshot UUID token (instant cross-window paste even after source window closes)
    if (mime->hasFormat(QStringLiteral("application/x-jchemdraft-token"))) {
        const QString tok = QString::fromUtf8(mime->data(QStringLiteral("application/x-jchemdraft-token"))).trimmed();
        if (!tok.isEmpty()) {
            if (auto snap = ClipboardCodec::loadAppClipboardSnapshot(tok)) {
                if (commitPastedGraph(snap->graph)) return true;
            }
        }
    }

    // Priority 2: Direct CDXML MIME / native OS clipboard aliases (fall through on any invalid candidate)
    {
        QStringList cdxmlCandidates = {
            QStringLiteral("chemical/x-cdxml"),
            QStringLiteral("application/vnd.chemdraw+xml"),
            QStringLiteral("CDXML"),
            QStringLiteral("ChemDraw XML"),
            QStringLiteral("com.cambridgesoft.cdxml"),
            QStringLiteral("com.perkinelmer.cdxml"),
            QStringLiteral("com.revvity.cdxml")
        };
        for (const QString& f : offeredFormats) {
            const QString fl = f.toLower();
            if ((fl.contains(QLatin1String("cdxml")) || fl.contains(QLatin1String("chemdraw xml"))) &&
                !cdxmlCandidates.contains(f)) {
                cdxmlCandidates.push_back(f);
            }
        }
        for (const QString& fmt : cdxmlCandidates) {
            if (!mime->hasFormat(fmt)) continue;
            QByteArray raw = mime->data(fmt);
            // Strip any trailing NUL bytes emitted by Win32 clipboard text formats
            while (!raw.isEmpty() && raw.back() == '\0') raw.chop(1);
            if (raw.indexOf("<CDXML") < 0) continue;
            ChemGraph parsed;
            if (IoChemBridge::readCdxmlString(raw.toStdString(), parsed) && commitPastedGraph(parsed)) {
                return true;
            }
        }
    }

    // Priority 3: Embedded JChemDraft-CDXML inside SVG <metadata>
    {
        QStringList svgCandidates = {
            QStringLiteral("image/svg+xml"),
            QStringLiteral("image/x-inkscape-svg"),
            QStringLiteral("public.svg-image")
        };
        for (const QString& f : offeredFormats) {
            if (f.toLower().contains(QLatin1String("svg")) && !svgCandidates.contains(f)) {
                svgCandidates.push_back(f);
            }
        }
        for (const QString& fmt : svgCandidates) {
            if (!mime->hasFormat(fmt)) continue;
            QByteArray raw = mime->data(fmt);
            if (auto xmlOpt = ClipboardCodec::extractCdxmlFromSvg(raw)) {
                ChemGraph parsed;
                if (IoChemBridge::readCdxmlString(*xmlOpt, parsed) &&
                    commitPastedGraph(parsed, i18n::tr(language_, "已从 SVG 内嵌数据恢复可编辑化学结构"))) {
                    return true;
                }
            }
        }
    }

    // Priority 4: Embedded JChemDraft-CDXML inside PNG iTXt chunk
    {
        QStringList pngCandidates = {
            QStringLiteral("image/png"),
            QStringLiteral("PNG"),
            QStringLiteral("public.png")
        };
        for (const QString& f : offeredFormats) {
            const QString fl = f.toLower();
            if ((fl == QLatin1String("png") || fl.contains(QLatin1String("value=\"png\"")) ||
                 fl.contains(QLatin1String("image/png"))) && !pngCandidates.contains(f)) {
                pngCandidates.push_back(f);
            }
        }
        for (const QString& fmt : pngCandidates) {
            if (!mime->hasFormat(fmt)) continue;
            QByteArray raw = mime->data(fmt);
            if (auto xmlOpt = ClipboardCodec::extractCdxmlFromPng(raw)) {
                ChemGraph parsed;
                if (IoChemBridge::readCdxmlString(*xmlOpt, parsed) &&
                    commitPastedGraph(parsed, i18n::tr(language_, "已从 PNG 内嵌数据恢复可编辑化学结构"))) {
                    return true;
                }
            }
        }
    }

    // Priority 5: Binary CDX (VjCD0100) from external chemical editors / Office Native objects
    //             via asynchronous background conversion under a single bounded deadline.
    {
        QStringList cdxCandidates = {
            QStringLiteral("chemical/x-cdx"),
            QStringLiteral("application/x-chemdraw"),
            QStringLiteral("application/x-revvity-cdx"),
            QStringLiteral("ChemDraw Interchange Format"),
            QStringLiteral("com.cambridgesoft.cdx"),
            QStringLiteral("com.perkinelmer.chemdraw.cdx-clipboard"),
            QStringLiteral("com.revvity.chemdraw.cdx-clipboard"),
            QStringLiteral("Native"),
            QStringLiteral("application/x-qt-windows-mime;value=\"Native\"")
        };
        for (const QString& f : offeredFormats) {
            const QString fl = f.toLower();
            const bool isCdxLike = (fl.contains(QLatin1String("cdx")) ||
                                    fl.contains(QLatin1String("interchange format")) ||
                                    fl.contains(QLatin1String("x-chemdraw")) ||
                                    fl == QLatin1String("native") ||
                                    fl.contains(QLatin1String("value=\"native\""))) &&
                                   !fl.contains(QLatin1String("cdxml"));
            if (isCdxLike && !cdxCandidates.contains(f)) {
                cdxCandidates.push_back(f);
            }
        }
        constexpr qsizetype kMaxCdxClipBytes = 32 * 1024 * 1024;
        QByteArray cdxPayload;
        for (const QString& fmt : cdxCandidates) {
            if (!mime->hasFormat(fmt)) continue;
            const QByteArray raw = mime->data(fmt);
            if (raw.size() < 8 || raw.size() > kMaxCdxClipBytes) continue;
            if (raw.startsWith("VjCD0100")) {
                cdxPayload = raw;
                break;
            }
            const QString fl = fmt.toLower();
            if (fl == QLatin1String("native") || fl.contains(QLatin1String("value=\"native\""))) {
                const qsizetype scanLimit = std::min<qsizetype>(raw.size(), 4096);
                const qsizetype hdrPos = raw.left(scanLimit).indexOf("VjCD0100");
                if (hdrPos >= 0) {
                    cdxPayload = raw.mid(hdrPos);
                    break;
                }
            }
        }
        auto captureFallbackPayloads = [&]() -> ClipboardFallbackPayloads {
            ClipboardFallbackPayloads fb;
            for (const QString& f : offeredFormats) {
                const QString fl = f.toLower();
                if (fl == QLatin1String("mdlct") || fl.contains(QLatin1String("value=\"mdlct\""))) {
                    QByteArray raw = mime->data(f);
                    if (!raw.isEmpty()) fb.mdlctPayloads.push_back(std::move(raw));
                }
            }
            for (const QString& fmt : {QStringLiteral("chemical/x-mdl-molfile"), QStringLiteral("com.mdli.molfile")}) {
                if (!mime->hasFormat(fmt)) continue;
                QByteArray raw = mime->data(fmt);
                if (!raw.isEmpty()) fb.molPayloads.push_back(std::move(raw));
            }
            if (mime->hasText()) {
                fb.hasPlainText = true;
                fb.plainText = mime->text();
            }
            const QStringList rawImgMimes = {
                QStringLiteral("image/png"), QStringLiteral("PNG"), QStringLiteral("public.png"),
                QStringLiteral("image/jpeg"), QStringLiteral("image/webp"),
                QStringLiteral("image/bmp"), QStringLiteral("image/gif")
            };
            for (const QString& fmt : rawImgMimes) {
                if (!mime->hasFormat(fmt)) continue;
                QByteArray raw = mime->data(fmt);
                if (!raw.isEmpty()) fb.rawImages.push_back(std::move(raw));
            }
            if (mime->hasImage()) {
                fb.qtImage = qvariant_cast<QImage>(mime->imageData());
            }
            return fb;
        };

        if (!cdxPayload.isEmpty()) {
            QPointer<ChemCanvasController> selfPtr(this);
            const uint64_t expectedGen = docGeneration_;
            const StyleSheet styleCopy = style_;
            const Vec2 pasteCenterPt = lastCursorDocPt_;
            auto fallback = std::make_shared<ClipboardFallbackPayloads>(captureFallbackPayloads());
            const bool queued = ParallelExecutor::instance().enqueueBackground(
                [selfPtr, expectedGen, styleCopy, pasteCenterPt, fallback, cdxPayload = std::move(cdxPayload)]() {
                    auto parsed = std::make_shared<ChemGraph>();
                    StyleSheet tmpStyle = styleCopy;
                    const bool ok = IoChemBridge::importCdxBytes(
                        cdxPayload, *parsed, &tmpStyle, nullptr, nullptr, /*timeoutMs=*/6000);
                    QCoreApplication* app = QCoreApplication::instance();
                    if (!app || QCoreApplication::closingDown()) return;
                    QMetaObject::invokeMethod(
                        app,
                        [selfPtr, expectedGen, pasteCenterPt, fallback, parsed, ok]() {
                            if (!selfPtr || selfPtr->docGeneration_ != expectedGen) return;
                            if (!ok || !parsed || !parsed->hasAnyDrawableContent()) {
                                if (fallback && selfPtr->pasteFromFallbackPayloads(*fallback, pasteCenterPt)) {
                                    return;
                                }
                                emit selfPtr->statusMessageRequested(
                                    i18n::tr(selfPtr->language_, "未能从剪贴板解析 CDX 化学结构"));
                                return;
                            }
                            selfPtr->undo_.pushState(selfPtr->graph_);
                            const Rect2D b = parsed->computeBounds();
                            const Vec2 offset = pasteCenterPt - b.center() + Vec2{12.0f, 12.0f};
                            selfPtr->clearSelection();
                            selfPtr->overlay_.sel = selfPtr->graph_.mergeSubgraphWithSelection(*parsed, offset);
                            IoChemBridge::refreshAutoCIP(selfPtr->graph_, selfPtr->style_.fontSizePt);
                            selfPtr->spatial_.syncWithGraph(selfPtr->graph_);
                            selfPtr->recomputeSelectionFrame();
                            emit selfPtr->statusMessageRequested(
                                i18n::tr(selfPtr->language_, "已从剪贴板导入可编辑 CDX 结构"));
                            emit selfPtr->sceneChanged();
                        },
                        Qt::QueuedConnection);
                });
            if (queued) {
                emit statusMessageRequested(i18n::tr(language_, "正在后台导入剪贴板 CDX 结构…"));
                return true;
            }
            return pasteFromFallbackPayloads(*fallback, pasteCenterPt);
        }
        return pasteFromFallbackPayloads(captureFallbackPayloads(), lastCursorDocPt_);
    }
}

bool ChemCanvasController::pasteFromFallbackPayloads(const ClipboardFallbackPayloads& fb, Vec2 pasteCenterPt) {
    auto commitPastedGraph = [&](const ChemGraph& parsed) -> bool {
        if (!parsed.hasAnyDrawableContent()) return false;
        undo_.pushState(graph_);
        const Rect2D b = parsed.computeBounds();
        const Vec2 offset = pasteCenterPt - b.center() + Vec2{12.0f, 12.0f};
        clearSelection();
        overlay_.sel = graph_.mergeSubgraphWithSelection(parsed, offset);
        IoChemBridge::refreshAutoCIP(graph_, style_.fontSizePt);
        spatial_.syncWithGraph(graph_);
        recomputeSelectionFrame();
        emit sceneChanged();
        return true;
    };

    // Priority 6: MDLCT length-prefixed records and standard Molfile MIME formats
    for (const QByteArray& raw : fb.mdlctPayloads) {
        if (auto molOpt = ClipboardCodec::decodeMdlctBytes(raw)) {
            ChemGraph parsed;
            if (IoChemBridge::importMolString(parsed, *molOpt, {0.0f, 0.0f}, style_.fixedBondLengthPt) &&
                commitPastedGraph(parsed)) {
                return true;
            }
        }
    }
    for (QByteArray raw : fb.molPayloads) {
        while (!raw.isEmpty() && raw.back() == '\0') raw.chop(1);
        ChemGraph parsed;
        if (IoChemBridge::importMolString(parsed, raw.toStdString(), {0.0f, 0.0f}, style_.fixedBondLengthPt) &&
            commitPastedGraph(parsed)) {
            return true;
        }
    }

    // Priority 7: Plain text (<CDXML>, embedded <svg>, V2000/V3000 Molfile, or SMILES)
    if (fb.hasPlainText) {
        const std::string rawTxt = fb.plainText.toStdString();
        const std::string trimmed = fb.plainText.trimmed().toStdString();
        if (rawTxt.find("<CDXML") != std::string::npos) {
            ChemGraph parsed;
            if (IoChemBridge::readCdxmlString(rawTxt, parsed) && commitPastedGraph(parsed)) {
                return true;
            }
        }
        if (rawTxt.find("<svg") != std::string::npos) {
            if (auto xmlOpt = ClipboardCodec::extractCdxmlFromSvg(fb.plainText.toUtf8())) {
                ChemGraph parsed;
                if (IoChemBridge::readCdxmlString(*xmlOpt, parsed) && commitPastedGraph(parsed)) {
                    return true;
                }
            }
        }
        if (rawTxt.find("M  END") != std::string::npos || rawTxt.find("V2000") != std::string::npos ||
            rawTxt.find("V3000") != std::string::npos) {
            ChemGraph parsed;
            if (IoChemBridge::importMolString(parsed, rawTxt, {0.0f, 0.0f}, style_.fixedBondLengthPt) &&
                commitPastedGraph(parsed)) {
                return true;
            }
        }
        if (!trimmed.empty() && trimmed.size() < 2048 && trimmed.find('\n') == std::string::npos) {
            ChemGraph parsed;
            if (IoChemBridge::importSmiles(parsed, trimmed, {0.0f, 0.0f}, style_.fixedBondLengthPt) &&
                commitPastedGraph(parsed)) {
                return true;
            }
        }
    }

    // Priority 8: Raster image fallback (insert as GPU-accelerated canvas image)
    for (const QByteArray& raw : fb.rawImages) {
        if (!raw.isEmpty() && insertImageFromBytes(raw, pasteCenterPt) != 0) {
            emit statusMessageRequested(i18n::tr(language_, "已粘贴图片到画布"));
            return true;
        }
    }
    if (!fb.qtImage.isNull() && insertImageFromQImage(fb.qtImage, pasteCenterPt) != 0) {
        emit statusMessageRequested(i18n::tr(language_, "已粘贴图片到画布"));
        return true;
    }
    return false;
}

Vec2 ChemCanvasController::screenToDocPt(QPointF localPx) const {
    float ppp = std::max(0.05f, pixelsPerPt());
    return {
        camTopLeftPt_.x + float(localPx.x()) / ppp,
        camTopLeftPt_.y + float(localPx.y()) / ppp
    };
}

QPointF ChemCanvasController::docToScreenPx(Vec2 docPt) const {
    float ppp = pixelsPerPt();
    return QPointF(
        double((docPt.x - camTopLeftPt_.x) * ppp),
        double((docPt.y - camTopLeftPt_.y) * ppp));
}

void ChemCanvasController::setCameraTopLeftPt(Vec2 topLeftPt) {
    if (!std::isfinite(topLeftPt.x) || !std::isfinite(topLeftPt.y)) return;
    if (std::abs(topLeftPt.x - camTopLeftPt_.x) < 1e-4f &&
        std::abs(topLeftPt.y - camTopLeftPt_.y) < 1e-4f) {
        return;
    }
    fitToPage_ = false;
    camTopLeftPt_ = topLeftPt;
    emit viewTransformChanged();
}

Rect2D ChemCanvasController::scrollableBoundsPt() const {
    Rect2D bounds = pages_.totalDocumentRect();
    const uint64_t rev = graph_.revision();
    if (rev != cachedBoundsRev_) {
        cachedBoundsRev_ = rev;
        cachedHasContentBounds_ = graph_.hasAnyDrawableContent();
        if (cachedHasContentBounds_) {
            cachedContentBounds_ = graph_.computeBounds(&style_);
        }
    }
    if (cachedHasContentBounds_ && cachedContentBounds_.isValid()) {
        bounds.include({cachedContentBounds_.minX, cachedContentBounds_.minY});
        bounds.include({cachedContentBounds_.maxX, cachedContentBounds_.maxY});
    }
    return bounds.expanded(72.0f);
}

void ChemCanvasController::setZoom(float z, QPointF anchorPx) {
    fitToPage_ = false;
    Vec2 beforeDoc = screenToDocPt(anchorPx);
    zoom_ = std::clamp(z, 0.12f, 16.0f);
    float ppp = pixelsPerPt();
    camTopLeftPt_ = {
        beforeDoc.x - float(anchorPx.x()) / ppp,
        beforeDoc.y - float(anchorPx.y()) / ppp
    };
    recomputeSelectionFrame(true);
    emit viewTransformChanged();
    emit sceneChanged();
}

void ChemCanvasController::fitPageInView(QSize viewportLogicalPx) {
    fitToPage_ = true;
    Rect2D doc = pages_.totalDocumentRect().expanded(28.0f);
    float zx = float(std::max(100, viewportLogicalPx.width())) / (doc.width() * 1.65f);
    float zy = float(std::max(100, viewportLogicalPx.height())) / (doc.height() * 1.65f);
    zoom_ = std::clamp(std::min(zx, zy), 0.12f, 4.0f);
    float ppp = pixelsPerPt();
    Vec2 viewSpanPt{float(viewportLogicalPx.width()) / ppp, float(viewportLogicalPx.height()) / ppp};
    camTopLeftPt_ = doc.center() - viewSpanPt * 0.5f;
    recomputeSelectionFrame(true);
    emit viewTransformChanged();
    emit sceneChanged();
}

void ChemCanvasController::newEmptyDocument() {
    ++docGeneration_;
    commitPendingSplineCurve();
    const uint32_t prevRows = pages_.rows();
    const uint32_t prevCols = pages_.cols();
    undo_.pushState(graph_, pages_);
    graph_.clear();
    pages_.setGrid(1, 1);
    clearSelection();
    spatial_.syncWithGraph(graph_);
    if (pages_.rows() != prevRows || pages_.cols() != prevCols) {
        emit pageGridChanged();
    }
    emit sceneChanged();
}

void ChemCanvasController::generateMultiPageStressBenchmark(uint32_t pageRows, uint32_t pageCols) {
    ++docGeneration_;
    undo_.clear();
    graph_.clear();
    pages_.setGrid(pageRows, pageCols);
    const uint32_t effRows = pages_.rows();
    const uint32_t effCols = pages_.cols();

    const float L = style_.fixedBondLengthPt;
    const uint32_t molsPerCol = 10;
    const uint32_t molsPerRow = 8;
    const size_t totalMols = size_t(effRows * effCols * molsPerCol * molsPerRow);
    graph_.reserve(totalMols * 18, totalMols * 20);

    const ColorRGBA pastelPalette[4] = {
        ColorRGBA::fromHex(0x38BDF8, 0.28f),
        ColorRGBA::fromHex(0x34D399, 0.28f),
        ColorRGBA::fromHex(0xFBBF24, 0.28f),
        ColorRGBA::fromHex(0xF472B6, 0.26f)
    };

    size_t idx = 0;
    for (uint32_t pr = 0; pr < effRows; ++pr) {
        for (uint32_t pc = 0; pc < effCols; ++pc) {
            Rect2D inner = pages_.pageInnerMarginRect(pr, pc);
            float stepX = inner.width() / float(molsPerCol);
            float stepY = inner.height() / float(molsPerRow);

            for (uint32_t mr = 0; mr < molsPerRow; ++mr) {
                for (uint32_t mc = 0; mc < molsPerCol; ++mc, ++idx) {
                    Vec2 center{
                        inner.minX + (float(mc) + 0.45f) * stepX,
                        inner.minY + (float(mr) + 0.50f) * stepY
                    };
                    auto rA = graph_.addStandaloneRing(center, 6, true, L * 0.82f);
                    if (rA.size() >= 3) {
                        if (const Bond* sharedB = graph_.findBondBetween(rA[1], rA[2])) {
                            auto rB = graph_.fuseRingOnBond(sharedB->id, 6, true);
                            if ((idx % 5) == 0) graph_.setOrUpdateRingFill(rA, pastelPalette[idx % 4]);
                            if (rB.size() >= 4) {
                                uint32_t c1 = graph_.sproutBond(rB[3], BondOrder::Single, L * 0.82f);
                                uint32_t o1 = graph_.sproutBond(c1, BondOrder::Double, L * 0.82f);
                                if (Atom* oa = graph_.findAtomMutable(o1)) oa->atomicNumber = 8;
                                uint32_t n1 = graph_.sproutBond(c1, BondOrder::Single, L * 0.82f);
                                if (Atom* na = graph_.findAtomMutable(n1)) na->atomicNumber = 7;
                            }
                        }
                        graph_.sproutBond(rA[4], BondOrder::Single, L * 0.82f,
                                          ((idx & 1) == 0) ? BondStereo::SolidWedge : BondStereo::HashedWedge);
                    }
                }
            }
        }
    }

    spatial_.syncWithGraph(graph_);
    clearSelection();
    emit sceneChanged();
}

void ChemCanvasController::buildGpuFrame(QSize logicalViewportPx,
                                         float /*dpr*/,
                                         uint64_t vramCapBytes,
                                         const SdfGlyphAtlas& atlas,
                                         CameraUBO& outUbo,
                                         std::vector<SdfInstance>& outInstances,
                                         size_t& outBgCount,
                                         size_t& outOverlayStart,
                                         std::vector<GpuImageDrawItem>& outImages,
                                         uint32_t& outCulledCount,
                                         uint32_t& outCpuThreads) {
    spatial_.syncWithGraph(graph_);
    overlay_.imageRotateHandleStemPt = imageRotateStemForZoom(zoom_);
    float ppp = pixelsPerPt();
    outUbo.camTopLeftX = camTopLeftPt_.x;
    outUbo.camTopLeftY = camTopLeftPt_.y;
    outUbo.viewportW = float(logicalViewportPx.width());
    outUbo.viewportH = float(logicalViewportPx.height());
    outUbo.pixelsPerPt = ppp;
    outUbo.ptPerPixel = 1.0f / std::max(0.01f, ppp);
    outUbo.yFlip = 1.0f;

    Rect2D visibleDocRect{
        camTopLeftPt_.x,
        camTopLeftPt_.y,
        camTopLeftPt_.x + float(logicalViewportPx.width()) / ppp,
        camTopLeftPt_.y + float(logicalViewportPx.height()) / ppp
    };

    BatchBuildStats st = SceneBatchBuilder::buildInstances(
        graph_, spatial_, style_, pages_, atlas, visibleDocRect, overlay_, vramCapBytes, outInstances, &outImages);
    outBgCount = st.bgInstanceCount;
    outOverlayStart = st.overlayStartInstance;
    outCulledCount = st.culledPrimitives;
    outCpuThreads = st.cpuThreadsUsed;
}

void ChemCanvasController::clearSnapGuides() {
    overlay_.snapGuideXActive = false;
    overlay_.snapGuideYActive = false;
}

void ChemCanvasController::applyHighlighterAtPoint(Vec2 docPt, bool eraseMode) {
    HitResult h = spatial_.hitTest(graph_, docPt, std::clamp(9.5f / std::max(0.3f, zoom_), 4.5f, 15.0f));
    if (h.kind == HitKind::Atom) {
        if (!undoPushedForDrag_) { undo_.pushState(graph_); undoPushedForDrag_ = true; }
        if (Atom* a = graph_.findAtomMutable(h.id)) {
            if (eraseMode) {
                a->highlightColor.reset();
            } else {
                a->highlightColor = activeHighlightColor_;
            }
            emit sceneChanged();
        }
    } else if (h.kind == HitKind::Bond) {
        if (!undoPushedForDrag_) { undo_.pushState(graph_); undoPushedForDrag_ = true; }
        if (Bond* b = graph_.findBondMutable(h.id)) {
            if (eraseMode) b->highlightColor.reset();
            else {
                b->highlightColor = activeHighlightColor_;
                if (Atom* a0 = graph_.findAtomMutable(b->atomA)) a0->highlightColor = activeHighlightColor_;
                if (Atom* a1 = graph_.findAtomMutable(b->atomB)) a1->highlightColor = activeHighlightColor_;
            }
            emit sceneChanged();
        }
    }
}

void ChemCanvasController::applyEraserAtPoint(Vec2 docPt) {
    spatial_.syncWithGraph(graph_);
    HitResult h = spatial_.hitTest(
        graph_, docPt, std::clamp(9.5f / std::max(0.3f, zoom_), 4.5f, 14.0f),
        0, 0, 0, /*preferTextAndAnnotations=*/true, style_.lineWidthPt, 0, 14.0f, 0, false,
        style_.fontFamily, style_.fontSizePt, overlay_.autoFormulaSubscript);
    if (h.kind == HitKind::None) return;

    if (!undoPushedForDrag_) {
        undo_.pushState(graph_);
        undoPushedForDrag_ = true;
    }
    switch (h.kind) {
        case HitKind::Atom: {
            std::vector<uint32_t> orphanSyms;
            for (const auto& s : graph_.symbols()) {
                if (s.attachedAtomId == 0 && graph_.resolveSymbolHostAtomId(s) == h.id) {
                    orphanSyms.push_back(s.id);
                }
            }
            graph_.removeAtom(h.id);
            for (uint32_t sid : orphanSyms) graph_.removeSymbol(sid);
            break;
        }
        case HitKind::Bond:      graph_.removeBond(h.id); break;
        case HitKind::Arrow:     graph_.removeArrow(h.id); break;
        case HitKind::Curve:     graph_.removeCurve(h.id); break;
        case HitKind::BoxBorder: graph_.removeBox(h.id); break;
        case HitKind::Bracket:   graph_.removeBracket(h.id); break;
        case HitKind::Symbol:    graph_.removeSymbol(h.id); break;
        case HitKind::Caption:
            if (const TextCaption* tc = graph_.findCaption(h.id)) {
                if (tc->ownerKind == CaptionOwnerKind::StereoAtom) {
                    if (Atom* a = graph_.findAtomMutable(tc->ownerId)) a->hideAutoStereo = true;
                } else if (tc->ownerKind == CaptionOwnerKind::StereoBond) {
                    if (Bond* b = graph_.findBondMutable(tc->ownerId)) b->hideAutoStereo = true;
                }
            }
            graph_.removeCaption(h.id);
            break;
        case HitKind::Orbital:   graph_.removeOrbital(h.id); break;
        case HitKind::TlcPlate:
            if (h.subIndex >= 0 && h.subIndex < TlcHitSub::LaneBase) {
                if (TlcPlateAnnotation* tp = graph_.findTlcPlateMutable(h.id)) {
                    if (h.subIndex < int(tp->spots.size())) {
                        tp->spots.erase(tp->spots.begin() + h.subIndex);
                    }
                }
            } else {
                graph_.removeTlcPlate(h.id);
            }
            break;
        case HitKind::StoichiometryTable:
            graph_.removeStoichiometryTable(h.id);
            break;
        case HitKind::ImageBody:
        case HitKind::ImageCorner:
        case HitKind::ImageEdge:
        case HitKind::ImageRotateHandle:
            graph_.removeImage(h.id);
            break;
        default: break;
    }
    graph_.syncAttachedSymbols(style_.fontFamily, style_.fontSizePt, overlay_.autoFormulaSubscript, true);
    IoChemBridge::refreshAutoCIP(graph_, style_.fontSizePt);
    spatial_.syncWithGraph(graph_);
    clearSelection();
    updateHoverState(docPt);
    emit sceneChanged();
}

void ChemCanvasController::updateHoverState(Vec2 docPt) {
    spatial_.syncWithGraph(graph_);
    overlay_.imageRotateHandleStemPt = imageRotateStemForZoom(zoom_);

    if (overlay_.imageCropActive) {
        const CanvasImageAnnotation* cim = graph_.findImage(overlay_.cropImageId);
        if (!cim || !cim->isVisuallyDrawable()) {
            overlay_.imageCropActive = false;
            overlay_.cropImageId = 0;
            overlay_.hoverCropHandle = -1;
        } else {
            overlay_.hoverHit = {};
            overlay_.eraserHoverActive = false;
            overlay_.showHoverSproutDot = false;
            overlay_.hoverCandidateDotsPt.clear();
            overlay_.hasPreviewTemplate = false;
            overlay_.hoverRingAtoms.clear();

            Vec2 cc[4]{}, ce[4]{};
            computeImageCropHandlesWorld(*cim, overlay_.cropUvRect, cc, ce);
            // Screen-pixel picking tolerance so high zoom (e.g. 1600%) resolves closely spaced handles cleanly!
            const float cropTol = 9.0f / std::max(0.15f, pixelsPerPt());
            int found = -1;
            float bestD = cropTol;
            for (int i = 0; i < 4; ++i) {
                const float d = distance(docPt, cc[i]);
                if (d <= cropTol && d + 1e-4f < bestD) { bestD = d; found = i; }
            }
            for (int i = 0; i < 4; ++i) {
                const float d = distance(docPt, ce[i]);
                if (d <= cropTol && d + 0.05f / std::max(0.15f, pixelsPerPt()) < bestD) {
                    bestD = d;
                    found = 4 + i;
                }
            }
            if (found < 0) {
                const Vec2 uv = worldToImageUv(*cim, docPt);
                if (uv.x >= overlay_.cropUvRect.minX && uv.x <= overlay_.cropUvRect.maxX &&
                    uv.y >= overlay_.cropUvRect.minY && uv.y <= overlay_.cropUvRect.maxY) {
                    found = 8;
                }
            }
            overlay_.hoverCropHandle = found;
            if (spacePanHeld_) {
                emit cursorShapeRequested(Qt::OpenHandCursor);
            } else if (found >= 0 && found < 4) {
                emit cursorShapeRequested(rotatedResizeCursor((found == 1 || found == 3) ? 3 : 1, cim->rotationDeg));
            } else if (found >= 4 && found < 8) {
                const int ei = found - 4;
                emit cursorShapeRequested(rotatedResizeCursor((ei == 0 || ei == 2) ? 2 : 0, cim->rotationDeg));
            } else if (found == 8) {
                emit cursorShapeRequested(Qt::SizeAllCursor);
            } else {
                emit cursorShapeRequested(Qt::ArrowCursor);
            }
            return;
        }
    }

    float baseTolPt = (tool_ == ActiveTool::DrawBond)
        ? std::clamp(style_.fixedBondLengthPt * 0.95f, 9.0f, 18.0f)
        : std::clamp(10.0f / std::max(0.28f, zoom_), 4.5f, 15.0f);

    bool preferTextAndAnnotations = (tool_ == ActiveTool::AtomOrCaptionText ||
                                     tool_ == ActiveTool::Eraser ||
                                     isSelectionOrPanTool());
    bool includeAtomLabelRects = (tool_ == ActiveTool::PlaceSymbol && counterStyle_ == CounterStyle::None);
    overlay_.hoverHit = spatial_.hitTest(
        graph_, docPt, baseTolPt,
        overlay_.soleSelectedArrowId(),
        overlay_.soleSelectedBoxId(),
        overlay_.soleSelectedCurveId(),
        preferTextAndAnnotations,
        style_.lineWidthPt,
        overlay_.hasSelectionFrame ? 0u : overlay_.soleSelectedImageId(),
        overlay_.imageRotateHandleStemPt,
        overlay_.hasSelectionFrame ? 0u : overlay_.soleSelectedCaptionId(),
        includeAtomLabelRects,
        style_.fontFamily,
        style_.fontSizePt,
        overlay_.autoFormulaSubscript);
    overlay_.eraserHoverActive = (tool_ == ActiveTool::Eraser && overlay_.hoverHit.kind != HitKind::None);
    overlay_.hoverElementTargetActive = false;
    overlay_.hoverElementTargetRectPt = {};
    if (includeAtomLabelRects && overlay_.hoverHit.kind == HitKind::Atom) {
        if (const Atom* a = graph_.findAtom(overlay_.hoverHit.id)) {
            AtomLabelElementsLayout elLay = locateAtomLabelElements(
                graph_, *a, style_.fontFamily, style_.fontSizePt, overlay_.autoFormulaSubscript);
            if (elLay.elements.size() >= 2) {
                int elIdx = pickAtomLabelElement(elLay, docPt);
                if (elIdx >= 0 && elIdx < int(elLay.elements.size())) {
                    overlay_.hoverElementTargetActive = true;
                    overlay_.hoverElementTargetRectPt = elLay.elements[size_t(elIdx)].glyphBoxPt;
                }
            }
        }
    }
    overlay_.showHoverSproutDot = false;
    overlay_.hoverCandidateDotsPt.clear();
    overlay_.hasPreviewTemplate = false;

    if (tool_ == ActiveTool::StampCustomTemplate && !activeCustomTemplate_.atoms().empty()) {
        uint32_t hAtom = (overlay_.hoverHit.kind == HitKind::Atom) ? overlay_.hoverHit.id : 0;
        uint32_t hBond = (overlay_.hoverHit.kind == HitKind::Bond) ? overlay_.hoverHit.id : 0;
        overlay_.previewTemplateGraph = ChemGraph::previewStampedTemplate(
            graph_, activeCustomTemplate_, customTplAttachAtomId_, customTplAttachBondId_,
            docPt, hAtom, hBond, style_.fixedBondLengthPt);
        overlay_.hasPreviewTemplate = !overlay_.previewTemplateGraph.atoms().empty();
    }

    if (overlay_.hoverHit.kind == HitKind::Atom &&
        (tool_ == ActiveTool::DrawBond || isSelectionOrPanTool())) {
        if (const Atom* a = graph_.findAtom(overlay_.hoverHit.id)) {
            auto cands = graph_.preferredSproutDirections(a->id, bondSubOrder_);
            for (size_t i = 0; i < std::min<size_t>(cands.size(), 6); ++i) {
                overlay_.hoverCandidateDotsPt.push_back(a->pos + cands[i] * style_.fixedBondLengthPt);
            }
            if (tool_ == ActiveTool::DrawBond) {
                Vec2 dir = graph_.computeSproutDirection(a->id, sproutAimHint(graph_, a->id, docPt, pixelsPerPt()), bondSubOrder_);
                overlay_.showHoverSproutDot = true;
                overlay_.hoverSproutPosPt = a->pos + dir * style_.fixedBondLengthPt;
                overlay_.rubberBondOrder = bondSubOrder_;
                overlay_.rubberBondStereo = bondSubStereo_;
            }
        }
    }

    overlay_.hoverRingAtoms.clear();
    if (tool_ == ActiveTool::ColorRing) {
        overlay_.hoverRingAtoms = graph_.findSmallestRingContainingPoint(docPt);
        overlay_.hoverRingPreviewColor = activeRingColor_;
    }

    const bool hasRotatableSel = overlay_.selectionIsRotatable();

    if (spacePanHeld_) {
        emit cursorShapeRequested(Qt::OpenHandCursor);
    } else if (overlay_.hoverHit.kind == HitKind::ImageRotateHandle) {
        emit cursorShapeRequested(Qt::PointingHandCursor);
    } else if (overlay_.hoverHit.kind == HitKind::ImageCorner) {
        const CanvasImageAnnotation* im = graph_.findImage(overlay_.hoverHit.id);
        const float rotDeg = im ? im->rotationDeg : 0.0f;
        emit cursorShapeRequested(rotatedResizeCursor(
            (overlay_.hoverHit.subIndex == 1 || overlay_.hoverHit.subIndex == 3) ? 3 : 1, rotDeg));
    } else if (overlay_.hoverHit.kind == HitKind::ImageEdge) {
        const CanvasImageAnnotation* im = graph_.findImage(overlay_.hoverHit.id);
        const float rotDeg = im ? im->rotationDeg : 0.0f;
        emit cursorShapeRequested(rotatedResizeCursor(
            (overlay_.hoverHit.subIndex == 0 || overlay_.hoverHit.subIndex == 2) ? 2 : 0, rotDeg));
    } else if (overlay_.hoverHit.kind == HitKind::CaptionRotateHandle) {
        emit cursorShapeRequested(Qt::PointingHandCursor);
    } else if (overlay_.hoverHit.kind == HitKind::CaptionCorner) {
        const TextCaption* tc = graph_.findCaption(overlay_.hoverHit.id);
        const float rotDeg = tc ? (tc->angleRad * kRadToDeg) : 0.0f;
        emit cursorShapeRequested(rotatedResizeCursor(
            (overlay_.hoverHit.subIndex == 1 || overlay_.hoverHit.subIndex == 3) ? 3 : 1, rotDeg));
    } else if (overlay_.hoverHit.kind == HitKind::CaptionEdge) {
        const TextCaption* tc = graph_.findCaption(overlay_.hoverHit.id);
        const float rotDeg = tc ? (tc->angleRad * kRadToDeg) : 0.0f;
        emit cursorShapeRequested(rotatedResizeCursor(
            (overlay_.hoverHit.subIndex == 0 || overlay_.hoverHit.subIndex == 2) ? 2 : 0, rotDeg));
    } else if (overlay_.hoverHit.kind == HitKind::ArrowHeadSizeHandle ||
               overlay_.hoverHit.kind == HitKind::ArrowControlPoint ||
               overlay_.hoverHit.kind == HitKind::CurveAnchorPoint) {
        emit cursorShapeRequested(Qt::PointingHandCursor);
    } else if (tool_ == ActiveTool::Perspective3D) {
        emit cursorShapeRequested(Qt::OpenHandCursor);
    } else if (tool_ == ActiveTool::AtomOrCaptionText) {
        emit cursorShapeRequested(Qt::IBeamCursor);
    } else if (tool_ == ActiveTool::Eraser) {
        emit cursorShapeRequested(overlay_.eraserHoverActive ? Qt::PointingHandCursor : Qt::CrossCursor);
    } else if (isSelectionOrPanTool() || tool_ == ActiveTool::DrawTlcPlate) {
        float handleTol = 5.5f / std::max(0.3f, zoom_);
        bool onCorner = false;
        if (isSelectionOrPanTool() && overlay_.hasSelectionFrame) {
            const Rect2D& sf = overlay_.selectionFrameRectPt;
            const Vec2 corners[4] = {{sf.minX, sf.minY}, {sf.maxX, sf.minY}, {sf.maxX, sf.maxY}, {sf.minX, sf.maxY}};
            for (Vec2 cp : corners) if (distance(docPt, cp) <= handleTol) { onCorner = true; break; }
        }
        if (onCorner) {
            emit cursorShapeRequested(Qt::SizeFDiagCursor);
        } else if (isSelectionOrPanTool() && overlay_.hasSelectionFrame && hasRotatableSel &&
                   (distance(docPt, overlay_.rotationHandlePt) <= handleTol ||
                    (!overlay_.sel.atoms.empty() && distance(docPt, overlay_.rotationPivotPt) <= handleTol))) {
            emit cursorShapeRequested(Qt::PointingHandCursor);
        } else if (overlay_.hoverHit.kind == HitKind::TlcPlate && overlay_.hoverHit.subIndex >= 0 && overlay_.hoverHit.subIndex < TlcHitSub::LaneBase) {
            emit cursorShapeRequested(Qt::PointingHandCursor);
        } else if (overlay_.hoverHit.kind == HitKind::TlcPlate &&
                   (overlay_.hoverHit.subIndex == TlcHitSub::Baseline || overlay_.hoverHit.subIndex == TlcHitSub::SolventFront)) {
            emit cursorShapeRequested(Qt::SplitVCursor);
        } else if (overlay_.hoverHit.kind == HitKind::TlcPlate &&
                   (overlay_.hoverHit.subIndex == TlcHitSub::EluentHeader || overlay_.hoverHit.subIndex >= TlcHitSub::LaneBase)) {
            emit cursorShapeRequested(Qt::IBeamCursor);
        } else if (isSelectionOrPanTool() && !overlay_.sel.empty() && overlay_.hasSelectionFrame && overlay_.selectionFrameRectPt.contains(docPt)) {
            emit cursorShapeRequested(Qt::SizeAllCursor);
        } else if (tool_ == ActiveTool::PanCanvas) {
            const bool movableHit = (overlay_.hoverHit.kind == HitKind::Atom || overlay_.hoverHit.kind == HitKind::Bond);
            emit cursorShapeRequested(movableHit ? Qt::SizeAllCursor : Qt::OpenHandCursor);
        } else if (isSelectionOrPanTool() && overlay_.hoverHit.kind != HitKind::None) {
            emit cursorShapeRequested(Qt::OpenHandCursor);
        } else {
            emit cursorShapeRequested(Qt::CrossCursor);
        }
    } else {
        emit cursorShapeRequested(Qt::CrossCursor);
    }
}

void ChemCanvasController::onMousePressed(QPointF localPx, Qt::MouseButton button, Qt::KeyboardModifiers mods) {
    suppressUntilMouseRelease_ = false;
    cropExitedOnCurrentPress_ = false;
    mutatedOnCurrentPress_ = false;
    doubleClickHoldActive_ = false;
    pressMousePx_ = localPx;
    lastMousePx_ = localPx;
    maxDragDistPx_ = 0.0f;
    pressMods_ = mods;
    Vec2 docPt = screenToDocPt(localPx);
    lastCursorDocPt_ = docPt;
    undoPushedForDrag_ = false;
    clearSnapGuides();

    if (button == Qt::MiddleButton || spacePanHeld_) {
        dragAction_ = DragAction::PanCanvas;
        emit cursorShapeRequested(Qt::ClosedHandCursor);
        return;
    }

    if (button == Qt::RightButton) {
        if (overlay_.imageCropActive) {
            return;
        }
        if (buildingMultiNodeSpline_) {
            commitPendingSplineCurve();
            emit sceneChanged();
            return;
        }
        if (tool_ == ActiveTool::ColorRing) {
            auto ring = graph_.findSmallestRingContainingPoint(docPt);
            if (!ring.empty()) {
                undo_.pushState(graph_);
                for (const auto& rf : graph_.ringFills()) {
                    if (rf.atomIds.size() == ring.size()) {
                        std::vector<uint32_t> s1 = rf.atomIds, s2 = ring;
                        std::sort(s1.begin(), s1.end()); std::sort(s2.begin(), s2.end());
                        if (s1 == s2) { graph_.removeRingFill(rf.id); break; }
                    }
                }
                emit sceneChanged();
                return;
            }
        }
        // Right-button drag pans canvas; quick right-click without drag opens context menu via VulkanChemWindow!
        dragAction_ = DragAction::PanCanvas;
        return;
    }

    if (button != Qt::LeftButton) return;
    updateHoverState(docPt);
    if (overlay_.imageCropActive) {
        if (const CanvasImageAnnotation* cim = graph_.findImage(overlay_.cropImageId)) {
            dragStartDocPt_ = docPt;
            dragPrevDocPt_ = docPt;
            if (overlay_.hoverCropHandle >= 0 && overlay_.hoverCropHandle < 8) {
                dragAction_ = DragAction::CropImageHandle;
                dragTargetId_ = cim->id;
                dragSubIndex_ = overlay_.hoverCropHandle;
                dragCropOrigUv_ = overlay_.cropUvRect;
                return;
            }
            if (overlay_.hoverCropHandle == 8) {
                dragAction_ = DragAction::MoveImageCropRect;
                dragTargetId_ = cim->id;
                dragCropOrigUv_ = overlay_.cropUvRect;
                emit cursorShapeRequested(Qt::ClosedHandCursor);
                return;
            }
        }
        cropExitedOnCurrentPress_ = true;
        commitImageCrop();
        suppressUntilMouseRelease_ = true;
        return;
    }
    curPressPreMutHit_ = overlay_.hoverHit;
    if (curPressPreMutHit_.kind == HitKind::None) {
        curPressPreMutHit_ = spatial_.hitTestContainerInterior(graph_, docPt);
    }
    curPressPreMutUndoDepth_ = undo_.undoDepth();
    curPressDocPt_ = docPt;
    dragStartDocPt_ = docPt;
    dragPrevDocPt_ = docPt;
    hadSelectionOnPress_ = !overlay_.sel.empty();
    pendingFrameCtrlClone_ = false;

    // Interactive Arrowhead Barb-Wing Size Handle (`HitKind::ArrowHeadSizeHandle`) — keeps tip 100% stationary!
    if (overlay_.hoverHit.kind == HitKind::ArrowHeadSizeHandle) {
        int sub = overlay_.hoverHit.subIndex;
        Vec2 bPts[4]{}, bV0[4]{}, bTips[4]{};
        bool bVal[4] = {false, false, false, false};
        if (sub >= 0 && sub < 4) {
            if (const ReactionArrow* ar = graph_.findArrow(overlay_.hoverHit.id)) {
                computeArrowHeadBarbHandles(*ar, style_.lineWidthPt, bPts, bV0, bTips, bVal);
                if (bVal[sub]) {
                    dragTargetId_ = ar->id;
                    dragSubIndex_ = sub;
                    dragBarbBaseV0_ = bV0[sub];
                    dragBarbTipPt_ = bTips[sub];
                    dragBarbClickOffset_ = docPt - bPts[sub];
                    dragAction_ = DragAction::ResizeArrowHead;
                    emit cursorShapeRequested(Qt::ClosedHandCursor);
                    return;
                }
            }
        } else if (sub >= 4 && sub < 8) {
            int slot = sub - 4;
            if (const PenCurve* cv = graph_.findCurve(overlay_.hoverHit.id)) {
                computeCurveHeadBarbHandles(*cv, bPts, bV0, bTips, bVal);
                if (bVal[slot]) {
                    dragTargetId_ = cv->id;
                    dragSubIndex_ = sub;
                    dragBarbBaseV0_ = bV0[slot];
                    dragBarbTipPt_ = bTips[slot];
                    dragBarbClickOffset_ = docPt - bPts[slot];
                    dragAction_ = DragAction::ResizeArrowHead;
                    emit cursorShapeRequested(Qt::ClosedHandCursor);
                    return;
                }
            }
        }
    }

    // Drag to rotate the structure in 3D or rotate a substituent about a single bond.
    if (tool_ == ActiveTool::Perspective3D) {
        if (overlay_.sel.atoms.empty()) {
            if (overlay_.hoverHit.kind == HitKind::Atom || overlay_.hoverHit.kind == HitKind::Bond) {
                uint32_t seed = overlay_.hoverHit.id;
                if (overlay_.hoverHit.kind == HitKind::Bond) {
                    if (const Bond* b = graph_.findBond(overlay_.hoverHit.id)) seed = b->atomA;
                }
                MoleculeComponent comp = graph_.connectedComponent(seed);
                for (uint32_t aid : comp.atomIds) overlay_.sel.atoms.insert(aid);
                for (uint32_t bid : comp.bondIds) overlay_.sel.bonds.insert(bid);
            } else {
                for (const auto& a : graph_.atoms()) overlay_.sel.atoms.insert(a.id);
                for (const auto& b : graph_.bonds()) overlay_.sel.bonds.insert(b.id);
            }
            recomputeSelectionFrame();
        }
        if (!overlay_.sel.atoms.empty()) {
            uint32_t extFixed = 0, extIn = 0;
            int extCount = 0;
            for (const auto& b : graph_.bonds()) {
                bool inA = overlay_.sel.atoms.count(b.atomA) > 0;
                bool inB = overlay_.sel.atoms.count(b.atomB) > 0;
                if (inA != inB) {
                    ++extCount;
                    extFixed = inA ? b.atomB : b.atomA;
                    extIn = inA ? b.atomA : b.atomB;
                }
            }
            if (extCount == 1 && extFixed != 0 && extIn != 0) {
                const Atom* aF = graph_.findAtom(extFixed);
                const Atom* aI = graph_.findAtom(extIn);
                if (aF && aI) {
                    drag3DHasHingeAxis_ = true;
                    Vec3 pF{aF->pos.x, aF->pos.y, aF->posZ};
                    Vec3 pI{aI->pos.x, aI->pos.y, aI->posZ};
                    drag3DPivot_ = pF;
                    drag3DHingeAxis_ = (pI - pF).normalized();
                } else {
                    drag3DHasHingeAxis_ = false;
                }
            } else {
                drag3DHasHingeAxis_ = false;
            }
            if (!drag3DHasHingeAxis_) {
                Vec3 sum{0.0f, 0.0f, 0.0f};
                size_t cnt = 0;
                for (uint32_t aid : overlay_.sel.atoms) {
                    if (const Atom* a = graph_.findAtom(aid)) {
                        sum += Vec3{a->pos.x, a->pos.y, a->posZ};
                        ++cnt;
                    }
                }
                drag3DPivot_ = (cnt > 0) ? (sum / float(cnt)) : Vec3{docPt.x, docPt.y, 0.0f};
            }
            dragAtomList_.assign(overlay_.sel.atoms.begin(), overlay_.sel.atoms.end());
            dragAction_ = DragAction::Rotate3DPerspective;
            emit cursorShapeRequested(Qt::ClosedHandCursor);
        }
        return;
    }

    // Interactive `.cdt` Template Attachment-Atom & Bond-Fusion Tool!
    if (tool_ == ActiveTool::StampCustomTemplate) {
        if (!activeCustomTemplate_.atoms().empty()) {
            undo_.pushState(graph_);
            mutatedOnCurrentPress_ = true;
            uint32_t hAtom = (overlay_.hoverHit.kind == HitKind::Atom) ? overlay_.hoverHit.id : 0;
            uint32_t hBond = (overlay_.hoverHit.kind == HitKind::Bond) ? overlay_.hoverHit.id : 0;
            GraphSelectionSet added = graph_.stampOrFuseTemplate(
                activeCustomTemplate_, customTplAttachAtomId_, customTplAttachBondId_,
                docPt, hAtom, hBond, style_.fixedBondLengthPt);
            IoChemBridge::refreshAutoCIP(graph_, style_.fontSizePt);
            spatial_.syncWithGraph(graph_);
            updateHoverState(docPt);
            emit statusMessageRequested(i18n::tr(language_, "已接枝模板：%1（新增/融合 %2 个节点）")
                .arg(customTplName_.isEmpty() ? i18n::tr(language_, "结构模板") : customTplName_)
                .arg(added.atoms.size()));
            emit sceneChanged();
        }
        return;
    }

    // Corey Retrosynthetic Disconnection Slash Tool (`✂⇒`)
    if (tool_ == ActiveTool::RetrosynDisconnect) {
        dragAction_ = DragAction::DrawRetrosynSlash;
        overlay_.hasPreviewSlash = true;
        overlay_.slashStartPt = docPt;
        overlay_.slashEndPt = docPt;
        emit sceneChanged();
        return;
    }

    // Atom-to-Atom Reaction Mapping Tool (`[1] -> [1]`)
    if (tool_ == ActiveTool::AtomMapping) {
        dragSourceAtomId_ = (overlay_.hoverHit.kind == HitKind::Atom) ? overlay_.hoverHit.id : 0;
        if (dragSourceAtomId_ != 0) {
            if (const Atom* sa = graph_.findAtom(dragSourceAtomId_)) dragStartDocPt_ = sa->pos;
        }
        dragAction_ = DragAction::DrawAtomMapDrag;
        overlay_.hasPreviewSlash = true;
        overlay_.slashStartPt = dragStartDocPt_;
        overlay_.slashEndPt = docPt;
        emit sceneChanged();
        return;
    }

    // Concerted Bond-Forming Radical Pusher Tool (two meeting fishhooks!)
    if (tool_ == ActiveTool::BondFormingPusher) {
        dragStartDocPt_ = docPt;
        dragAction_ = DragAction::DrawBondFormingPusher;
        overlay_.hasPreviewSlash = true;
        overlay_.slashStartPt = docPt;
        overlay_.slashEndPt = docPt;
        emit sceneChanged();
        return;
    }

    // Precision Eraser Tool (click or sweep-drag)
    if (tool_ == ActiveTool::Eraser) {
        dragAction_ = DragAction::BrushEraser;
        if (overlay_.hoverHit.kind != HitKind::None) mutatedOnCurrentPress_ = true;
        applyEraserAtPoint(docPt);
        return;
    }

    // Direct Interactive TLC Spot / Baseline / Solvent-Front / Text Editing (works in Pan, Selection, AND TLC tool!)
    if ((isSelectionOrPanTool() || tool_ == ActiveTool::DrawTlcPlate) &&
        overlay_.hoverHit.kind == HitKind::TlcPlate) {
        if (overlay_.hoverHit.subIndex >= 0 && overlay_.hoverHit.subIndex < TlcHitSub::LaneBase) {
            dragTargetId_ = overlay_.hoverHit.id;
            dragSubIndex_ = overlay_.hoverHit.subIndex;
            if (mods & Qt::AltModifier) {
                if (TlcPlateAnnotation* tp = graph_.findTlcPlateMutable(dragTargetId_)) {
                    if (dragSubIndex_ < int(tp->spots.size())) {
                        undo_.pushState(graph_);
                        tp->spots[size_t(dragSubIndex_)].hollowUv = !tp->spots[size_t(dragSubIndex_)].hollowUv;
                        emit sceneChanged();
                    }
                }
                return;
            }
            if (mods & Qt::ShiftModifier) {
                if (const TlcPlateAnnotation* tp = graph_.findTlcPlate(dragTargetId_)) {
                    if (dragSubIndex_ < int(tp->spots.size())) {
                        dragInitialSpotTailing_ = tp->spots[size_t(dragSubIndex_)].tailing;
                        dragInitialSpotRadius_ = tp->spots[size_t(dragSubIndex_)].radiusPt;
                        dragAction_ = DragAction::ShapeTlcSpot;
                        emit cursorShapeRequested(Qt::SizeVerCursor);
                        return;
                    }
                }
            }
            dragAction_ = DragAction::MoveTlcSpot;
            emit cursorShapeRequested(Qt::ClosedHandCursor);
            return;
        }
        if (overlay_.hoverHit.subIndex == TlcHitSub::Baseline) {
            dragTargetId_ = overlay_.hoverHit.id;
            dragAction_ = DragAction::MoveTlcBaseline;
            emit cursorShapeRequested(Qt::SplitVCursor);
            return;
        }
        if (overlay_.hoverHit.subIndex == TlcHitSub::SolventFront) {
            dragTargetId_ = overlay_.hoverHit.id;
            dragAction_ = DragAction::MoveTlcSolventFront;
            emit cursorShapeRequested(Qt::SplitVCursor);
            return;
        }
        if (tool_ == ActiveTool::DrawTlcPlate) {
            // Inside an existing TLC plate while DrawTlcPlate is active: NEVER spawn a 2nd stacked plate!
            pressHit_ = overlay_.hoverHit;
            dragTargetId_ = overlay_.hoverHit.id;
            dragAction_ = DragAction::PendingTlcClick;
            return;
        }
    }

    // Single-Object Control Handles (Arrow Control/Arc Midpoint, Curve Anchor, Box Corner, Image & Caption Box Handles)
    // Dispatched BEFORE generic selection-frame corners and BEFORE PanCanvas so handles stay responsive in every mode!
    if (tool_ != ActiveTool::Eraser) {
        if (overlay_.hoverHit.kind == HitKind::CurveAnchorPoint) {
            dragAction_ = DragAction::MoveCurveAnchorPoint;
            dragTargetId_ = overlay_.hoverHit.id;
            dragSubIndex_ = overlay_.hoverHit.subIndex;
            return;
        }
        if (overlay_.hoverHit.kind == HitKind::ArrowControlPoint) {
            dragAction_ = DragAction::MoveArrowControlPoint;
            dragTargetId_ = overlay_.hoverHit.id;
            dragSubIndex_ = overlay_.hoverHit.subIndex;
            dragArrowMidGrabOffset_ = {0.0f, 0.0f};
            if (dragSubIndex_ == 4) {
                if (const ReactionArrow* ar = graph_.findArrow(dragTargetId_)) {
                    dragArrowMidGrabOffset_ = ChemGraph::arrowAnchorMidpoint(*ar) - docPt;
                }
            }
            return;
        }
        if (overlay_.hoverHit.kind == HitKind::ImageRotateHandle) {
            if (const CanvasImageAnnotation* im = graph_.findImage(overlay_.hoverHit.id)) {
                dragAction_ = DragAction::RotateImage;
                dragTargetId_ = im->id;
                dragRotationPivot_ = im->rect.center();
                dragImageOrigRotDeg_ = im->rotationDeg;
                dragImageStartAngleRad_ = std::atan2(docPt.y - dragRotationPivot_.y, docPt.x - dragRotationPivot_.x);
                emit cursorShapeRequested(Qt::ClosedHandCursor);
                return;
            }
        }
        if (overlay_.hoverHit.kind == HitKind::ImageCorner) {
            if (const CanvasImageAnnotation* im = graph_.findImage(overlay_.hoverHit.id)) {
                dragAction_ = DragAction::ResizeImageCorner;
                dragTargetId_ = im->id;
                dragSubIndex_ = overlay_.hoverHit.subIndex;
                dragImageOrigRect_ = im->rect;
                return;
            }
        }
        if (overlay_.hoverHit.kind == HitKind::ImageEdge) {
            if (const CanvasImageAnnotation* im = graph_.findImage(overlay_.hoverHit.id)) {
                dragAction_ = DragAction::StretchImageEdge;
                dragTargetId_ = im->id;
                dragSubIndex_ = overlay_.hoverHit.subIndex;
                dragImageOrigRect_ = im->rect;
                return;
            }
        }
        if (overlay_.hoverHit.kind == HitKind::CaptionRotateHandle) {
            if (const TextCaption* tc = graph_.findCaption(overlay_.hoverHit.id)) {
                dragAction_ = DragAction::RotateCaption;
                dragTargetId_ = tc->id;
                dragCaptionOrigBox_ = estimateCaptionRect(*tc, style_.fontFamily, overlay_.autoFormulaSubscript);
                dragRotationPivot_ = dragCaptionOrigBox_.center();
                dragCaptionOrigAngleRad_ = tc->angleRad;
                dragCaptionStartAngleRad_ = std::atan2(docPt.y - dragRotationPivot_.y, docPt.x - dragRotationPivot_.x);
                emit cursorShapeRequested(Qt::ClosedHandCursor);
                return;
            }
        }
        if (overlay_.hoverHit.kind == HitKind::CaptionCorner) {
            if (const TextCaption* tc = graph_.findCaption(overlay_.hoverHit.id)) {
                dragAction_ = DragAction::ResizeCaptionCorner;
                dragTargetId_ = tc->id;
                dragSubIndex_ = overlay_.hoverHit.subIndex;
                dragCaptionOrigBox_ = estimateCaptionRect(*tc, style_.fontFamily, overlay_.autoFormulaSubscript);
                dragCaptionOrigAngleRad_ = tc->angleRad;
                dragCaptionOrigWrapW_ = tc->wrapWidthPt;
                dragCaptionOrigBoxH_ = tc->boxHeightPt;
                dragCaptionOrigPos_ = tc->pos;
                return;
            }
        }
        if (overlay_.hoverHit.kind == HitKind::CaptionEdge) {
            if (const TextCaption* tc = graph_.findCaption(overlay_.hoverHit.id)) {
                dragAction_ = DragAction::StretchCaptionEdge;
                dragTargetId_ = tc->id;
                dragSubIndex_ = overlay_.hoverHit.subIndex;
                dragCaptionOrigBox_ = estimateCaptionRect(*tc, style_.fontFamily, overlay_.autoFormulaSubscript);
                dragCaptionOrigAngleRad_ = tc->angleRad;
                dragCaptionOrigWrapW_ = tc->wrapWidthPt;
                dragCaptionOrigBoxH_ = tc->boxHeightPt;
                dragCaptionOrigPos_ = tc->pos;
                return;
            }
        }
    }

    // Universal Selection Handles: 4 Corner Resize Handles + Top Rotation Handle + Pivot (works in BOTH Selection & Pan modes!)
    if (isSelectionOrPanTool() && overlay_.hasSelectionFrame) {
        float handleTol = 5.5f / std::max(0.3f, zoom_);
        const Rect2D& sf = overlay_.selectionFrameRectPt;
        const Vec2 corners[4] = {{sf.minX, sf.minY}, {sf.maxX, sf.minY}, {sf.maxX, sf.maxY}, {sf.minX, sf.maxY}};
        for (int ci = 0; ci < 4; ++ci) {
            if (distance(docPt, corners[ci]) <= handleTol) {
                dragRotationPivot_ = sf.center();
                dragScaleStartDist_ = std::max(4.0f, distance(docPt, dragRotationPivot_));
                dragAction_ = DragAction::ScaleSelectionCorner;
                emit cursorShapeRequested(Qt::SizeFDiagCursor);
                return;
            }
        }
        if ((mods & Qt::AltModifier) && !overlay_.sel.atoms.empty() && distance(docPt, overlay_.rotationPivotPt) <= handleTol) {
            dragAction_ = DragAction::MoveRotationPivotAnchor;
            emit cursorShapeRequested(Qt::SizeAllCursor);
            return;
        }
        if (overlay_.selectionIsRotatable() && distance(docPt, overlay_.rotationHandlePt) <= handleTol) {
            std::unordered_set<uint32_t> rotAtoms = overlay_.sel.atoms;
            for (uint32_t bid : overlay_.sel.bonds) {
                if (const Bond* b = graph_.findBond(bid)) {
                    rotAtoms.insert(b->atomA);
                    rotAtoms.insert(b->atomB);
                }
            }
            if (!rotAtoms.empty()) {
                if (!overlay_.customRotationPivotSet) {
                    ChemicalRotationPlan plan = graph_.computeChemicalRotationPlan(rotAtoms);
                    dragAtomList_ = plan.movingAtoms;
                    const bool hasOtherObjects = !overlay_.sel.arrows.empty() || !overlay_.sel.curves.empty() ||
                                                 !overlay_.sel.captions.empty() || !overlay_.sel.symbols.empty() ||
                                                 !overlay_.sel.orbitals.empty() || !overlay_.sel.images.empty();
                    dragRotationPivot_ = (plan.hingeAtomId != 0 || !hasOtherObjects) ? plan.pivotPt : sf.center();
                } else {
                    dragAtomList_.clear();
                    for (uint32_t aid : rotAtoms) {
                        if (const Atom* a = graph_.findAtom(aid); a && distance(a->pos, overlay_.rotationPivotPt) > 0.5f) {
                            dragAtomList_.push_back(aid);
                        }
                    }
                    dragRotationPivot_ = overlay_.rotationPivotPt;
                }
            } else {
                dragAtomList_.clear();
                dragRotationPivot_ = sf.center();
            }
            cumulativeRotRad_ = 0.0f;
            dragAction_ = DragAction::RotateSelection;
            emit cursorShapeRequested(Qt::ClosedHandCursor);
            return;
        }
    }

    // BoxCorner runs after generic selection-frame handles so clicking a visible selection-frame corner
    // on a selected box scales proportionally rather than being intercepted by the inner box corner.
    if (tool_ != ActiveTool::Eraser && overlay_.hoverHit.kind == HitKind::BoxCorner) {
        dragAction_ = DragAction::ResizeBoxCorner;
        dragTargetId_ = overlay_.hoverHit.id;
        dragSubIndex_ = overlay_.hoverHit.subIndex;
        return;
    }

    // Atom and bond presses share the selection tools' click/drag threshold. Blank canvas pans the page.
    if (tool_ == ActiveTool::PanCanvas) {
        pressHit_ = overlay_.hoverHit;
        if (pressHit_.kind == HitKind::Atom || pressHit_.kind == HitKind::Bond) {
            dragAction_ = DragAction::PendingClickOrMoveHit;
            emit cursorShapeRequested(Qt::SizeAllCursor);
            return;
        }
        auto hitInCurrentSelection = [&]() -> bool {
            if (overlay_.sel.empty()) return false;
            switch (overlay_.hoverHit.kind) {
                case HitKind::Arrow:     return overlay_.sel.arrows.count(overlay_.hoverHit.id) > 0;
                case HitKind::Curve:     return overlay_.sel.curves.count(overlay_.hoverHit.id) > 0;
                case HitKind::BoxBorder: return overlay_.sel.boxes.count(overlay_.hoverHit.id) > 0;
                case HitKind::Bracket:   return overlay_.sel.brackets.count(overlay_.hoverHit.id) > 0;
                case HitKind::Caption:   return overlay_.sel.captions.count(overlay_.hoverHit.id) > 0;
                case HitKind::Symbol:    return overlay_.sel.symbols.count(overlay_.hoverHit.id) > 0;
                case HitKind::Orbital:   return overlay_.sel.orbitals.count(overlay_.hoverHit.id) > 0;
                case HitKind::TlcPlate:  return overlay_.sel.tlcPlates.count(overlay_.hoverHit.id) > 0;
                case HitKind::StoichiometryTable: return overlay_.sel.stoichiometryTables.count(overlay_.hoverHit.id) > 0;
                case HitKind::ImageBody: return overlay_.sel.images.count(overlay_.hoverHit.id) > 0;
                default: return false;
            }
        };
        if (hitInCurrentSelection()) {
            dragAction_ = DragAction::MoveSelection;
            emit cursorShapeRequested(Qt::SizeAllCursor);
            return;
        }
        if (!overlay_.sel.empty() && overlay_.hoverHit.kind == HitKind::None &&
            overlay_.hasSelectionFrame && overlay_.selectionFrameRectPt.contains(docPt)) {
            dragAction_ = DragAction::PendingBlankInsideFrame;
            emit cursorShapeRequested(Qt::SizeAllCursor);
            return;
        }
        dragAction_ = DragAction::PanCanvas;
        emit cursorShapeRequested(Qt::ClosedHandCursor);
        return;
    }

    // Fluorescent Marker Highlighter Tool (`荧光高亮笔`)
    if (tool_ == ActiveTool::HighlightMarker) {
        dragAction_ = DragAction::BrushHighlighter;
        applyHighlighterAtPoint(docPt, (mods & Qt::AltModifier) != 0);
        return;
    }

    if (tool_ == ActiveTool::ColorRing) {
        auto ring = graph_.findSmallestRingContainingPoint(docPt);
        if (!ring.empty()) {
            undo_.pushState(graph_);
            if (mods & Qt::AltModifier) {
                for (const auto& rf : graph_.ringFills()) {
                    if (rf.atomIds.size() == ring.size()) {
                        std::vector<uint32_t> s1 = rf.atomIds, s2 = ring;
                        std::sort(s1.begin(), s1.end()); std::sort(s2.begin(), s2.end());
                        if (s1 == s2) { graph_.removeRingFill(rf.id); break; }
                    }
                }
            } else {
                graph_.setOrUpdateRingFill(ring, activeRingColor_, activeRingStyle_);
            }
            emit sceneChanged();
        }
        return;
    }

    // Curve Pen Tools
    if (tool_ == ActiveTool::PenFreehand) {
        clearSelection();
        dragAction_ = DragAction::DrawFreehandPen;
        rawFreehandPts_.clear();
        rawFreehandPts_.push_back(docPt);
        overlay_.hasPreviewCurve = true;
        overlay_.previewCurve = PenCurve{};
        overlay_.previewCurve.anchors = rawFreehandPts_;
        overlay_.previewCurve.smoothSpline = true;
        overlay_.previewCurve.pattern = activeStrokePattern_;
        overlay_.previewCurve.startTip = activeStartTip_;
        overlay_.previewCurve.endTip = activeEndTip_;
        overlay_.previewCurve.lineWidthPt = activeStrokeWidthPt_;
        overlay_.previewCurve.color = activeInkColor_;
        emit sceneChanged();
        return;
    }

    if (tool_ == ActiveTool::PenControlSpline) {
        if (!buildingMultiNodeSpline_) {
            clearSelection();
            buildingMultiNodeSpline_ = true;
            overlay_.hasPreviewCurve = true;
            overlay_.previewCurve = PenCurve{};
            overlay_.previewCurve.anchors = {docPt, docPt};
            overlay_.previewCurve.smoothSpline = true;
            overlay_.previewCurve.pattern = activeStrokePattern_;
            overlay_.previewCurve.startTip = activeStartTip_;
            overlay_.previewCurve.endTip = activeEndTip_;
            overlay_.previewCurve.lineWidthPt = activeStrokeWidthPt_;
            overlay_.previewCurve.color = activeInkColor_;
        } else {
            if (overlay_.previewCurve.anchors.size() >= 4 &&
                distance(docPt, overlay_.previewCurve.anchors.front()) <= 6.0f / std::max(0.3f, zoom_)) {
                overlay_.previewCurve.closed = true;
                commitPendingSplineCurve();
            } else {
                overlay_.previewCurve.anchors.back() = docPt;
                overlay_.previewCurve.anchors.push_back(docPt);
            }
        }
        emit sceneChanged();
        return;
    }

    // #33 Acyclic Chain Dragging Tool
    if (tool_ == ActiveTool::DrawAcyclicChain) {
        dragSourceAtomId_ = (overlay_.hoverHit.kind == HitKind::Atom) ? overlay_.hoverHit.id : 0;
        if (dragSourceAtomId_ != 0) {
            if (const Atom* sa = graph_.findAtom(dragSourceAtomId_)) dragStartDocPt_ = sa->pos;
        }
        dragAction_ = DragAction::DrawAcyclicChainDrag;
        overlay_.hasPreviewChain = true;
        overlay_.previewChainPts = {dragStartDocPt_, dragStartDocPt_ + Vec2{style_.fixedBondLengthPt, 0.0f}};
        emit sceneChanged();
        return;
    }

    // #34 Atomic / Hybrid Orbital Tool (34 Open / Shaded / Filled variants!)
    if (tool_ == ActiveTool::DrawOrbital) {
        Vec2 center = docPt;
        if (overlay_.hoverHit.kind == HitKind::Atom) {
            if (const Atom* a = graph_.findAtom(overlay_.hoverHit.id)) center = a->pos;
        }
        dragStartDocPt_ = center;
        dragAction_ = DragAction::DrawOrbitalDrag;
        overlay_.hasPreviewOrbital = true;
        overlay_.previewOrbital = OrbitalAnnotation{};
        overlay_.previewOrbital.center = center;
        overlay_.previewOrbital.kind = orbitalSubKind_;
        overlay_.previewOrbital.shaded = orbitalSubShaded_;
        overlay_.previewOrbital.phaseMask = orbitalSubPhaseMask_;
        overlay_.previewOrbital.angleRad = -kPi * 0.5f;
        overlay_.previewOrbital.lengthPt = style_.fixedBondLengthPt * 1.45f;
        overlay_.previewOrbital.posColor = (activeInkColor_.toHexRGB() == 0x111111)
            ? (orbitalSubShaded_ ? ColorRGBA::fromHex(0x1E293B, 0.92f) : ColorRGBA::fromHex(0x111111, 0.92f))
            : ColorRGBA{activeInkColor_.r, activeInkColor_.g, activeInkColor_.b, 0.88f};
        emit sceneChanged();
        return;
    }

    // #37 TLC Silica Plate Tool
    if (tool_ == ActiveTool::DrawTlcPlate) {
        if (hadSelectionOnPress_ && !overlay_.sel.tlcPlates.empty() && overlay_.hoverHit.kind == HitKind::None) {
            // A blank click right after placing a plate (plate still selected) cancels: deselect and hand back
            // the previous selection tool, so a stray click / double-click never stacks another TLC plate.
            clearSelection();
            dragAction_ = DragAction::None;
            suppressUntilMouseRelease_ = true;
            setActiveTool(lastSelectionTool_);
            emit statusMessageRequested(i18n::tr(language_, "已取消选中 TLC 板并切回选择工具（如需再放置一块，请重新选择 TLC 工具）"));
            emit sceneChanged();
            return;
        }
        dragAction_ = DragAction::DrawTlcDrag;
        overlay_.hasPreviewTlc = true;
        overlay_.previewTlc = TlcPlateAnnotation{};
        overlay_.previewTlc.rect = {docPt.x, docPt.y, docPt.x + 68.0f, docPt.y + 96.0f};
        overlay_.previewTlc.laneCaptions = {i18n::tr(language_, "原料").toStdString(),
                                            i18n::tr(language_, "共点").toStdString(),
                                            i18n::tr(language_, "反应").toStdString()};
        overlay_.previewTlc.spots = {
            {0, 0.25f, 3.0f, 0.0f, false, true, ColorRGBA::fromHex(0x1D4ED8, 0.90f)},
            {1, 0.25f, 2.8f, 0.0f, true,  false, ColorRGBA::fromHex(0x1D4ED8, 0.85f)},
            {1, 0.64f, 2.8f, 0.0f, false, false, ColorRGBA::fromHex(0x059669, 0.90f)},
            {2, 0.64f, 3.2f, 0.0f, false, true, ColorRGBA::fromHex(0x059669, 0.92f)}
        };
        emit sceneChanged();
        return;
    }

    // Reaction Stoichiometry Table Marquee Tool
    if (tool_ == ActiveTool::ReactionStoichiometry) {
        dragStartDocPt_ = docPt;
        pressHit_ = overlay_.hoverHit;
        dragAction_ = DragAction::MarqueeStoichiometry;
        overlay_.hasMarqueeBox = true;
        overlay_.marqueeRectPt = {docPt.x, docPt.y, docPt.x, docPt.y};
        emit sceneChanged();
        return;
    }

    // #41 Mass Spec Fragmentation Slash Tool
    if (tool_ == ActiveTool::MassFragmentation) {
        dragAction_ = DragAction::DrawMassSlash;
        overlay_.hasPreviewSlash = true;
        overlay_.slashStartPt = docPt;
        overlay_.slashEndPt = docPt;
        emit sceneChanged();
        return;
    }

    // PPT-Style Direct In-Place Canvas Text Box / Atom / Stereo / TLC / Arrow Condition Insertion!
    // Deferred to mouse release (`PendingTextClick`) so Wayland / X11 mouse release never races with inline editor focus!
    if (tool_ == ActiveTool::AtomOrCaptionText) {
        pressHit_ = overlay_.hoverHit;
        dragAction_ = DragAction::PendingTextClick;
        return;
    }

    if (tool_ == ActiveTool::PlaceSymbol) {
        undo_.pushState(graph_);
        mutatedOnCurrentPress_ = true;
        if (counterStyle_ != CounterStyle::None) {
            uint32_t idx = uint32_t(std::max(1, int(nextCounterIndex_++)));
            std::string tok;
            if (counterStyle_ == CounterStyle::Arabic123) {
                tok = std::to_string(idx);
            } else if (counterStyle_ == CounterStyle::RomanIII) {
                static const std::pair<int, const char*> kRoman[] = {
                    {100, "C"}, {90, "XC"}, {50, "L"}, {40, "XL"},
                    {10, "X"}, {9, "IX"}, {5, "V"}, {4, "IV"}, {1, "I"}
                };
                int rem = int(idx);
                for (const auto& [val, sym] : kRoman) {
                    while (rem >= val) { tok += sym; rem -= val; }
                }
            } else if (counterStyle_ == CounterStyle::AlphaAbc) {
                uint32_t n = idx;
                while (n > 0) {
                    --n;
                    tok.insert(tok.begin(), static_cast<char>('a' + (n % 26)));
                    n /= 26;
                }
            } else if (counterStyle_ == CounterStyle::GreekAlphaBeta) {
                static const char* const kGreek[24] = {
                    "α", "β", "γ", "δ", "ε", "ζ", "η", "θ", "ι", "κ", "λ", "μ",
                    "ν", "ξ", "ο", "π", "ρ", "σ", "τ", "υ", "φ", "χ", "ψ", "ω"
                };
                tok = kGreek[(idx - 1) % 24];
                if (idx > 24) tok += std::to_string((idx - 1) / 24 + 1);
            }
            TextCaption tc;
            tc.text = tok;
            tc.fontFamily = activeTextFontFamily_;
            tc.fontSizePt = (activeTextFontSizePt_ > 1.0f) ? activeTextFontSizePt_ : (style_.fontSizePt * 0.92f);
            tc.autoFormulaSubscript = false;
            tc.color = activeInkColor_;
            if (overlay_.hoverHit.kind == HitKind::Atom) {
                if (const Atom* a = graph_.findAtom(overlay_.hoverHit.id)) {
                    Vec2 outDir = graph_.computeSproutDirection(a->id, docPt);
                    tc.pos = a->pos + outDir * (style_.fontSizePt * 0.95f) + Vec2{-tc.fontSizePt * 0.25f, tc.fontSizePt * 0.32f};
                } else {
                    tc.pos = docPt;
                }
            } else {
                tc.pos = docPt;
            }
            graph_.addCaption(tc);
        } else {
            ChemSymbolAnnotation sym;
            sym.kind = symbolSubKind_;
            sym.sizePt = (activeTextFontSizePt_ > 1.0f) ? activeTextFontSizePt_ : style_.fontSizePt;
            sym.lineWidthPt = activeStrokeWidthPt_;
            sym.color = activeInkColor_;
            if (overlay_.hoverHit.kind == HitKind::Atom) {
                const uint32_t hitAtomId = overlay_.hoverHit.id;
                const Atom* aPre = graph_.findAtom(hitAtomId);
                const bool standardAutoHLabel = (aPre && aPre->customLabel.empty() &&
                    (chemSymbolFormalChargeDelta(sym.kind) != 0 || chemSymbolRadicalElectrons(sym.kind) != 0));
                if (aPre && !standardAutoHLabel) {
                    sym.attachedAtomId = aPre->id;
                    AtomLabelElementsLayout elLay = locateAtomLabelElements(
                        graph_, *aPre, style_.fontFamily, style_.fontSizePt, overlay_.autoFormulaSubscript);
                    int elIdx = pickAtomLabelElement(elLay, docPt);
                    if (elIdx >= 0 && elIdx < int(elLay.elements.size())) {
                        const auto& sp = elLay.elements[size_t(elIdx)];
                        sym.pos = computeElementAnchoredSymbolPos(
                            graph_, *aPre, elLay, elIdx, sym.kind, sym.sizePt, docPt);
                        sym.offsetFromAtom = sym.pos - aPre->pos;
                        if (elLay.elements.size() >= 2) {
                            // Multi-element label (e.g. HI3, COOH, NH2): anchor to the specific element so rotation/flip tracks it!
                            sym.attachedElementOccurrence = sp.occurrenceIndex;
                            sym.attachedElementSymbol = sp.symbol;
                            sym.attachedElementRelOffsetPt = sym.pos - sp.centerPt;
                            sym.attachedLabelWasReversed = elLay.reversedBidirectional;
                        }
                        Vec2 aim = sym.pos - sp.centerPt;
                        sym.angleRad = (aim.lengthSq() > 1e-4f) ? std::atan2(aim.y, aim.x) : 0.0f;
                    } else {
                        Vec2 outDir = graph_.computeSproutDirection(aPre->id, docPt);
                        sym.pos = aPre->pos + outDir * (style_.fontSizePt * 0.85f);
                        sym.offsetFromAtom = sym.pos - aPre->pos;
                        sym.angleRad = std::atan2(outDir.y, outDir.x);
                    }
                    graph_.addSymbol(sym);
                } else if (aPre) {
                    // Clear redundant explicitHydrogens cached by external CDXML on non-carbon heteroatoms
                    // (e.g. NumHydrogens="1" on neutral R-OH or NumHydrogens="0" on neutral C=O) while
                    // preserving deliberate inline carbon labels like terminal "CH3" (atomicNumber == 6)!
                    if (aPre->atomicNumber != 6 && aPre->explicitHydrogens.has_value()) {
                        const int savedExp = int(*aPre->explicitHydrogens);
                        if (Atom* mutA = graph_.findAtomMutable(hitAtomId)) {
                            mutA->explicitHydrogens.reset();
                            if (graph_.implicitHydrogens(hitAtomId) != savedExp) {
                                mutA->explicitHydrogens = static_cast<int8_t>(savedExp);
                            }
                            graph_.bumpRevision();
                        }
                    }
                    // Add charge/radical symbol first so auto-hydrogen reflow (e.g. R-OH -> R-O-, C=O -> C=OH+)
                    // updates the rendered label BEFORE collision-free symbol placement is computed!
                    sym.attachedAtomId = hitAtomId;
                    sym.pos = docPt;
                    const uint32_t newSid = graph_.addSymbol(sym);
                    if (const Atom* aPost = graph_.findAtom(hitAtomId)) {
                        AtomLabelElementsLayout elLay = locateAtomLabelElements(
                            graph_, *aPost, style_.fontFamily, style_.fontSizePt, overlay_.autoFormulaSubscript);
                        int elIdx = -1;
                        const std::string heavySym = elementInfo(aPost->atomicNumber).symbol;
                        for (int k = 0; k < int(elLay.elements.size()); ++k) {
                            if (elLay.elements[size_t(k)].symbol == heavySym) { elIdx = k; break; }
                        }
                        if (elIdx < 0) elIdx = pickAtomLabelElement(elLay, docPt);
                        // Temporarily move newSid far away during collision scoring so it doesn't penalize itself
                        if (ChemSymbolAnnotation* ms = graph_.findSymbolMutable(newSid)) {
                            ms->pos = {1e6f, 1e6f};
                        }
                        Vec2 bestPos = docPt;
                        float bestAng = 0.0f;
                        if (elIdx >= 0 && elIdx < int(elLay.elements.size())) {
                            bestPos = computeElementAnchoredSymbolPos(
                                graph_, *aPost, elLay, elIdx, sym.kind, sym.sizePt, docPt);
                            Vec2 aim = bestPos - elLay.elements[size_t(elIdx)].centerPt;
                            bestAng = (aim.lengthSq() > 1e-4f) ? std::atan2(aim.y, aim.x) : 0.0f;
                        } else {
                            Vec2 outDir = graph_.computeSproutDirection(aPost->id, docPt);
                            bestPos = aPost->pos + outDir * (style_.fontSizePt * 0.85f);
                            bestAng = std::atan2(outDir.y, outDir.x);
                        }
                        if (ChemSymbolAnnotation* ms = graph_.findSymbolMutable(newSid)) {
                            ms->pos = bestPos;
                            ms->offsetFromAtom = bestPos - aPost->pos;
                            ms->angleRad = bestAng;
                        }
                    }
                }
            } else {
                sym.pos = docPt;
                graph_.addSymbol(sym);
            }
            if (chemSymbolFormalChargeDelta(sym.kind) != 0 || chemSymbolRadicalElectrons(sym.kind) != 0) {
                IoChemBridge::refreshAutoCIP(graph_, style_.fontSizePt);
            }
        }
        spatial_.syncWithGraph(graph_);
        emit sceneChanged();
        return;
    }

    if (tool_ == ActiveTool::DrawBracket) {
        dragStartDocPt_ = docPt;
        dragAction_ = DragAction::CreateBracket;
        overlay_.hasPreviewBracket = true;
        overlay_.previewBracket = BracketAnnotation{};
        overlay_.previewBracket.rect = {docPt.x, docPt.y, docPt.x, docPt.y};
        overlay_.previewBracket.style = bracketStyle_;
        overlay_.previewBracket.topRightSuperscript = bracketSup_;
        overlay_.previewBracket.bottomRightSubscript = bracketSub_;
        overlay_.previewBracket.lineWidthPt = activeStrokeWidthPt_;
        overlay_.previewBracket.color = activeInkColor_;
        return;
    }

    if (tool_ == ActiveTool::DrawRing) {
        undo_.pushState(graph_);
        mutatedOnCurrentPress_ = true;
        switch (ringTplKind_) {
            case RingTemplateKind::Chair1:
                graph_.addChairCyclohexane(docPt, false, style_.fixedBondLengthPt);
                break;
            case RingTemplateKind::Chair2:
                graph_.addChairCyclohexane(docPt, true, style_.fixedBondLengthPt);
                break;
            case RingTemplateKind::NewmanStaggered:
                graph_.addNewmanProjection(docPt, false, style_.fixedBondLengthPt);
                break;
            case RingTemplateKind::NewmanEclipsed:
                graph_.addNewmanProjection(docPt, true, style_.fixedBondLengthPt);
                break;
            case RingTemplateKind::Sawhorse:
                graph_.addSawhorseProjection(docPt, style_.fixedBondLengthPt);
                break;
            case RingTemplateKind::Norbornane3D:
                graph_.addNorbornaneTemplate(docPt, style_.fixedBondLengthPt);
                break;
            case RingTemplateKind::Indole:
                graph_.addIndoleTemplate(docPt, style_.fixedBondLengthPt);
                break;
            case RingTemplateKind::RegularPolygon:
                if (overlay_.hoverHit.kind == HitKind::Bond) {
                    graph_.fuseRingOnBond(overlay_.hoverHit.id, ringSubSize_, ringSubAromatic_);
                } else if (overlay_.hoverHit.kind == HitKind::Atom) {
                    graph_.sproutRingFromAtom(overlay_.hoverHit.id, ringSubSize_, ringSubAromatic_, style_.fixedBondLengthPt);
                } else {
                    Vec2 placePt = magneticSnapEnabled_ ? spatial_.computeMagneticSnap(graph_, docPt, 4.0f).snappedPos : docPt;
                    graph_.addStandaloneRing(placePt, ringSubSize_, ringSubAromatic_, style_.fixedBondLengthPt);
                }
                break;
        }
        spatial_.syncWithGraph(graph_);
        emit sceneChanged();
        return;
    }

    if (tool_ == ActiveTool::DrawArrow) {
        if (!overlay_.sel.empty()) {
            clearSelection();
        }
        Vec2 startPt = magneticSnapEnabled_ ? spatial_.computeMagneticSnap(graph_, docPt, 4.0f).snappedPos : docPt;
        dragStartDocPt_ = startPt;
        dragAction_ = DragAction::CreateArrow;
        overlay_.hasPreviewArrow = true;
        if (arrowSubKind_ == ArrowKind::CircularArc) {
            const bool effFlip = arrowArcFlipDefault_ != ((mods & Qt::ShiftModifier) != 0);
            overlay_.previewArrow = ReactionArrow::makeCircularArc(
                0, startPt, startPt, arrowArcSweepRad_, arrowArcHasHead_, effFlip);
        } else {
            overlay_.previewArrow = ReactionArrow::makeStraight(0, startPt, startPt, arrowSubKind_);
        }
        if (arrowSubKind_ == ArrowKind::Straight || arrowSubKind_ == ArrowKind::CircularArc ||
            arrowSubKind_ == ArrowKind::BezierFull || arrowSubKind_ == ArrowKind::SmoothCurve) {
            if (!arrowArcHasHead_ && (arrowSubKind_ == ArrowKind::Straight || arrowSubKind_ == ArrowKind::CircularArc)) {
                overlay_.previewArrow.startTip = ArrowTipStyle::None;
                overlay_.previewArrow.endTip = ArrowTipStyle::None;
            } else {
                overlay_.previewArrow.startTip = activeStartTip_;
                if (arrowSubKind_ != ArrowKind::SmoothCurve || activeEndTip_ != ArrowTipStyle::None) {
                    overlay_.previewArrow.endTip = activeEndTip_;
                }
            }
        }
        overlay_.previewArrow.pusherDots = arrowPusherDots_;
        overlay_.previewArrow.headScale = activeArrowHeadScale_;
        overlay_.previewArrow.pattern = activeStrokePattern_;
        overlay_.previewArrow.customLineWidthPt = activeStrokeWidthPt_;
        emit sceneChanged();
        return;
    }

    if (tool_ == ActiveTool::DrawFrameBox) {
        Vec2 startPt = magneticSnapEnabled_ ? spatial_.computeMagneticSnap(graph_, docPt, 4.0f).snappedPos : docPt;
        dragStartDocPt_ = startPt;
        dragAction_ = DragAction::CreateFrameBox;
        overlay_.hasPreviewBox = true;
        overlay_.previewBox = FrameBox{};
        overlay_.previewBox.rect = {startPt.x, startPt.y, startPt.x, startPt.y};
        overlay_.previewBox.shapeKind = boxSubShape_;
        overlay_.previewBox.visualStyle = boxSubVisStyle_;
        overlay_.previewBox.cornerRadiusPt = (boxSubShape_ == BoxShapeKind::Rectangle) ? 0.0f : 5.0f;
        overlay_.previewBox.pattern = activeStrokePattern_;
        overlay_.previewBox.dashed = (boxSubVisStyle_ == BoxVisualStyle::Dashed || activeStrokePattern_ == StrokePattern::Dashed);
        overlay_.previewBox.lineWidthPt = activeStrokeWidthPt_;
        overlay_.previewBox.borderColor = activeInkColor_;
        return;
    }

    if (tool_ == ActiveTool::DrawBond) {
        if (overlay_.hoverHit.kind == HitKind::Bond) {
            undo_.pushState(graph_);
            mutatedOnCurrentPress_ = true;
            if (Bond* b = graph_.findBondMutable(overlay_.hoverHit.id)) {
                if (bondSubStereo_ != BondStereo::Plain) {
                    if (bondSubStereo_ == BondStereo::PartialDouble || bondSubStereo_ == BondStereo::DoubleResonance ||
                        bondSubStereo_ == BondStereo::BoldAndThinDouble || bondSubStereo_ == BondStereo::CrossedDouble) {
                        b->order = (bondSubOrder_ == BondOrder::Double) ? BondOrder::Double : BondOrder::Single;
                        b->stereo = (b->stereo == bondSubStereo_) ? BondStereo::Plain : bondSubStereo_;
                    } else if (b->stereo == bondSubStereo_) {
                        if (bondSubStereo_ == BondStereo::SolidWedge) b->stereo = BondStereo::SolidWedgeRev;
                        else if (bondSubStereo_ == BondStereo::HashedWedge) b->stereo = BondStereo::HashedWedgeRev;
                        else if (bondSubStereo_ == BondStereo::HollowWedge) b->stereo = BondStereo::HollowWedgeRev;
                        else if (bondSubStereo_ == BondStereo::Dative) b->stereo = BondStereo::DativeRev;
                        else if (bondSubStereo_ == BondStereo::ZigZagWedge) b->stereo = BondStereo::ZigZagWedgeRev;
                        else if (bondSubStereo_ == BondStereo::WavyWedge) b->stereo = BondStereo::WavyWedgeRev;
                        else b->stereo = BondStereo::Plain;
                    } else {
                        b->order = bondSubOrder_;
                        b->stereo = bondSubStereo_;
                    }
                } else if (bondSubOrder_ == BondOrder::Single && b->stereo == BondStereo::Plain) {
                    // The Single Bond tool cycles a plain bond through single, double, and triple orders.
                    if (b->order == BondOrder::Single) b->order = BondOrder::Double;
                    else if (b->order == BondOrder::Double) b->order = BondOrder::Triple;
                    else b->order = BondOrder::Single;
                } else if (bondSubOrder_ == BondOrder::Double && b->order == BondOrder::Double && b->stereo == BondStereo::Plain) {
                    if (b->doubleAlign == DoubleBondAlign::Auto) b->doubleAlign = DoubleBondAlign::Left;
                    else if (b->doubleAlign == DoubleBondAlign::Left) b->doubleAlign = DoubleBondAlign::Right;
                    else if (b->doubleAlign == DoubleBondAlign::Right) b->doubleAlign = DoubleBondAlign::Centered;
                    else b->doubleAlign = DoubleBondAlign::Auto;
                } else {
                    b->stereo = stereoForOrderChange(*b, bondSubOrder_, BondStereo::Plain);
                    b->order = bondSubOrder_;
                }
            }
            IoChemBridge::refreshAutoCIP(graph_, style_.fontSizePt);
            spatial_.syncWithGraph(graph_);
            emit sceneChanged();
            return;
        }

        undo_.pushState(graph_);
        undoPushedForDrag_ = true;
        mutatedOnCurrentPress_ = true;
        dragSourceAtomId_ = (overlay_.hoverHit.kind == HitKind::Atom) ? overlay_.hoverHit.id : graph_.addAtom(docPt, 6);
        const Atom* src = graph_.findAtom(dragSourceAtomId_);
        dragStartDocPt_ = src ? src->pos : docPt;
        dragAction_ = DragAction::SproutOrDrawBond;
        overlay_.hasRubberBandLine = true;
        overlay_.rubberBondOrder = bondSubOrder_;
        overlay_.rubberBondStereo = bondSubStereo_;
        overlay_.rubberStartPt = dragStartDocPt_;
        overlay_.rubberEndPt = dragStartDocPt_ +
            graph_.computeSproutDirection(dragSourceAtomId_, sproutAimHint(graph_, dragSourceAtomId_, docPt, pixelsPerPt()), bondSubOrder_) * style_.fixedBondLengthPt;
        emit sceneChanged();
        return;
    }

    // ========================================================================
    // Unified Selection Tools (SelectLasso & SelectMarquee) across ALL objects!
    // ========================================================================
    if (overlay_.hoverHit.kind != HitKind::None) {
        pressHit_ = overlay_.hoverHit;
        dragAction_ = DragAction::PendingClickOrMoveHit;
        emit cursorShapeRequested(Qt::ClosedHandCursor);
        return;
    }

    if (overlay_.hasSelectionFrame && overlay_.selectionFrameRectPt.contains(docPt) && !(mods & Qt::ShiftModifier)) {
        pendingFrameCtrlClone_ = ((mods & Qt::ControlModifier) != 0);
        dragAction_ = DragAction::PendingBlankInsideFrame;
        emit cursorShapeRequested(Qt::ClosedHandCursor);
        return;
    }

    if (!(mods & Qt::ShiftModifier)) clearSelection();
    dragInitialSel_ = overlay_.sel;
    if (tool_ == ActiveTool::SelectLasso) {
        dragAction_ = DragAction::LassoSelect;
        overlay_.hasLassoCurve = true;
        overlay_.lassoPointsPt.clear();
        overlay_.lassoPointsPt.push_back(docPt);
    } else {
        dragAction_ = DragAction::MarqueeSelect;
        overlay_.hasMarqueeBox = true;
        overlay_.marqueeRectPt = {docPt.x, docPt.y, docPt.x, docPt.y};
    }
    emit sceneChanged();
}

void ChemCanvasController::onMouseMoved(QPointF localPx, Qt::MouseButtons /*buttons*/, Qt::KeyboardModifiers mods) {
    Vec2 docPt = screenToDocPt(localPx);
    lastCursorDocPt_ = docPt;
    if (dragAction_ != DragAction::None) {
        maxDragDistPx_ = std::max(maxDragDistPx_, float(QLineF(pressMousePx_, localPx).length()));
    }

    if (suppressUntilMouseRelease_) {
        lastMousePx_ = localPx;
        return;
    }

    QPointF frameDeltaPx = localPx - lastMousePx_;

    if (dragAction_ == DragAction::PanCanvas) {
        lastMousePx_ = localPx;
        float ppp = pixelsPerPt();
        fitToPage_ = false;
        camTopLeftPt_.x -= float(frameDeltaPx.x()) / ppp;
        camTopLeftPt_.y -= float(frameDeltaPx.y()) / ppp;
        emit viewTransformChanged();
        emit sceneChanged();
        return;
    }
    lastMousePx_ = localPx;

    if (dragAction_ == DragAction::Rotate3DPerspective) {
        if (maxDragDistPx_ >= 1.5f && !dragAtomList_.empty()) {
            if (!undoPushedForDrag_) { undo_.pushState(graph_); undoPushedForDrag_ = true; }
            float dRx = -float(frameDeltaPx.y()) * 0.012f;
            float dRy = float(frameDeltaPx.x()) * 0.012f;
            if (mods & Qt::ShiftModifier) {
                if (std::abs(dRx) >= std::abs(dRy)) dRy = 0.0f;
                else dRx = 0.0f;
            }
            if (drag3DHasHingeAxis_) {
                graph_.rotate3DAroundAxis(dragAtomList_, drag3DPivot_, drag3DHingeAxis_, dRy + dRx);
            } else {
                graph_.rotate3DPerspective(dragAtomList_, drag3DPivot_, dRx, dRy, 0.0f);
            }
            spatial_.syncWithGraph(graph_);
            recomputeSelectionFrame(true);
            emit sceneChanged();
        }
        return;
    }

    if (dragAction_ == DragAction::ResizeArrowHead) {
        if (!undoPushedForDrag_ && maxDragDistPx_ < 1.5f) return;
        if (!undoPushedForDrag_) { undo_.pushState(graph_); undoPushedForDrag_ = true; }
        Vec2 desiredBarb = docPt - dragBarbClickOffset_;
        float denom = std::max(1e-4f, dragBarbBaseV0_.lengthSq());
        float newScale = std::clamp((desiredBarb - dragBarbTipPt_).dot(dragBarbBaseV0_) / denom, 0.35f, 4.50f);
        if (dragSubIndex_ >= 0 && dragSubIndex_ < 4) {
            if (ReactionArrow* ar = graph_.findArrowMutable(dragTargetId_)) ar->headScale = newScale;
        } else if (dragSubIndex_ >= 4 && dragSubIndex_ < 8) {
            if (PenCurve* cv = graph_.findCurveMutable(dragTargetId_)) cv->headScale = newScale;
        }
        activeArrowHeadScale_ = newScale;
        spatial_.syncWithGraph(graph_);
        emit strokeStateChanged();
        emit statusMessageRequested(i18n::tr(language_, "箭头大小: %1×（顶点位置保持固定）").arg(newScale, 0, 'f', 2));
        emit sceneChanged();
        return;
    }

    if (dragAction_ == DragAction::DrawRetrosynSlash ||
        dragAction_ == DragAction::DrawAtomMapDrag ||
        dragAction_ == DragAction::DrawBondFormingPusher) {
        overlay_.slashEndPt = docPt;
        emit sceneChanged();
        return;
    }

    if (buildingMultiNodeSpline_ && overlay_.hasPreviewCurve && !overlay_.previewCurve.anchors.empty()) {
        overlay_.previewCurve.anchors.back() = docPt;
        emit sceneChanged();
        return;
    }

    if (dragAction_ == DragAction::None) {
        updateHoverState(docPt);
        emit sceneChanged();
        return;
    }

    if (dragAction_ == DragAction::BrushHighlighter) {
        applyHighlighterAtPoint(docPt, (mods & Qt::AltModifier) != 0);
        return;
    }

    if (dragAction_ == DragAction::BrushEraser) {
        applyEraserAtPoint(docPt);
        return;
    }

    if (dragAction_ == DragAction::PendingTextClick) {
        return;
    }

    if (dragAction_ == DragAction::PendingTlcClick) {
        if (QLineF(pressMousePx_, localPx).length() >= 5.0) {
            overlay_.sel.clear();
            overlay_.sel.tlcPlates.insert(dragTargetId_);
            recomputeSelectionFrame();
            dragAction_ = DragAction::MoveSelection;
        } else {
            return;
        }
    }

    if (dragAction_ == DragAction::DrawFreehandPen) {
        if (rawFreehandPts_.empty() || distance(rawFreehandPts_.back(), docPt) > 1.8f / std::max(0.3f, zoom_)) {
            rawFreehandPts_.push_back(docPt);
            overlay_.previewCurve.anchors = simplifyPolylineRDP(rawFreehandPts_, 2.0f / std::max(0.4f, zoom_));
            emit sceneChanged();
        }
        return;
    }

    if (dragAction_ == DragAction::DrawAcyclicChainDrag) {
        overlay_.previewChainPts = ChemGraph::previewAcyclicChainPoints(dragStartDocPt_, docPt, style_.fixedBondLengthPt);
        emit sceneChanged();
        return;
    }

    if (dragAction_ == DragAction::DrawOrbitalDrag) {
        Vec2 d = docPt - dragStartDocPt_;
        if (d.length() > 3.0f) {
            overlay_.previewOrbital.angleRad = std::atan2(d.y, d.x);
            overlay_.previewOrbital.lengthPt = std::clamp(d.length(), 10.0f, 64.0f);
        }
        emit sceneChanged();
        return;
    }

    if (dragAction_ == DragAction::DrawTlcDrag) {
        overlay_.previewTlc.rect = {
            std::min(dragStartDocPt_.x, docPt.x), std::min(dragStartDocPt_.y, docPt.y),
            std::max(dragStartDocPt_.x + 28.0f, docPt.x), std::max(dragStartDocPt_.y + 42.0f, docPt.y)
        };
        emit sceneChanged();
        return;
    }

    if (dragAction_ == DragAction::DrawMassSlash) {
        overlay_.slashEndPt = docPt;
        emit sceneChanged();
        return;
    }

    if (dragAction_ == DragAction::MoveRotationPivotAnchor) {
        auto snap = spatial_.computeMagneticSnap(graph_, docPt, 6.0f);
        overlay_.rotationPivotPt = (snap.snappedAtomId != 0) ? snap.snappedPos : docPt;
        overlay_.customRotationPivotSet = true;
        emit sceneChanged();
        return;
    }

    if (dragAction_ == DragAction::PendingClickOrMoveHit) {
        if (QLineF(pressMousePx_, localPx).length() < 4.5) return;

        auto isHitSelected = [&]() -> bool {
            switch (pressHit_.kind) {
                case HitKind::Atom:      return overlay_.sel.atoms.count(pressHit_.id) > 0;
                case HitKind::Bond:      return overlay_.sel.bonds.count(pressHit_.id) > 0;
                case HitKind::Arrow:     return overlay_.sel.arrows.count(pressHit_.id) > 0;
                case HitKind::Curve:     return overlay_.sel.curves.count(pressHit_.id) > 0;
                case HitKind::BoxBorder: return overlay_.sel.boxes.count(pressHit_.id) > 0;
                case HitKind::Bracket:   return overlay_.sel.brackets.count(pressHit_.id) > 0;
                case HitKind::Caption:   return overlay_.sel.captions.count(pressHit_.id) > 0;
                case HitKind::Symbol:    return overlay_.sel.symbols.count(pressHit_.id) > 0;
                case HitKind::Orbital:   return overlay_.sel.orbitals.count(pressHit_.id) > 0;
                case HitKind::TlcPlate:  return overlay_.sel.tlcPlates.count(pressHit_.id) > 0;
                case HitKind::StoichiometryTable: return overlay_.sel.stoichiometryTables.count(pressHit_.id) > 0;
                case HitKind::ImageBody: return overlay_.sel.images.count(pressHit_.id) > 0;
                default: return false;
            }
        };

        if (!isHitSelected()) {
            if (!(pressMods_ & Qt::ShiftModifier)) clearSelection();
            if (pressHit_.kind == HitKind::Atom || pressHit_.kind == HitKind::Bond) {
                if (tool_ == ActiveTool::PanCanvas || (pressMods_ & Qt::AltModifier)) {
                    if (pressHit_.kind == HitKind::Atom) overlay_.sel.atoms.insert(pressHit_.id);
                    else overlay_.sel.bonds.insert(pressHit_.id);
                } else {
                    uint32_t seed = pressHit_.id;
                    if (pressHit_.kind == HitKind::Bond) {
                        if (const Bond* b = graph_.findBond(pressHit_.id)) seed = b->atomA;
                    }
                    MoleculeComponent comp = graph_.connectedComponent(seed);
                    for (uint32_t aid : comp.atomIds) overlay_.sel.atoms.insert(aid);
                    for (uint32_t bid : comp.bondIds) overlay_.sel.bonds.insert(bid);
                }
            } else if (pressHit_.kind == HitKind::Arrow)     overlay_.sel.arrows.insert(pressHit_.id);
            else if (pressHit_.kind == HitKind::Curve)       overlay_.sel.curves.insert(pressHit_.id);
            else if (pressHit_.kind == HitKind::BoxBorder)   overlay_.sel.boxes.insert(pressHit_.id);
            else if (pressHit_.kind == HitKind::Bracket)     overlay_.sel.brackets.insert(pressHit_.id);
            else if (pressHit_.kind == HitKind::Caption)     overlay_.sel.captions.insert(pressHit_.id);
            else if (pressHit_.kind == HitKind::Symbol)      overlay_.sel.symbols.insert(pressHit_.id);
            else if (pressHit_.kind == HitKind::Orbital)     overlay_.sel.orbitals.insert(pressHit_.id);
            else if (pressHit_.kind == HitKind::TlcPlate)    overlay_.sel.tlcPlates.insert(pressHit_.id);
            else if (pressHit_.kind == HitKind::StoichiometryTable) overlay_.sel.stoichiometryTables.insert(pressHit_.id);
            else if (pressHit_.kind == HitKind::ImageBody)   overlay_.sel.images.insert(pressHit_.id);
            recomputeSelectionFrame();
        }

        if (pressMods_ & Qt::ControlModifier) {
            undo_.pushState(graph_);
            undoPushedForDrag_ = true;
            ChemGraph cloneSub = graph_.extractSubgraph(overlay_.sel);
            clearSelection();
            overlay_.sel = graph_.mergeSubgraphWithSelection(cloneSub, {0.0f, 0.0f});
            recomputeSelectionFrame();
        }
        dragAction_ = DragAction::MoveSelection;
    }

    if (dragAction_ == DragAction::PendingBlankInsideFrame) {
        if (QLineF(pressMousePx_, localPx).length() < 4.5) return;
        dragAction_ = DragAction::MoveSelection;
    }

    const float snapThresh = (magneticSnapEnabled_ && !(mods & Qt::ShiftModifier)) ? 3.8f : 0.0f;
    clearSnapGuides();

    if (dragAction_ == DragAction::MoveSelection && !overlay_.sel.empty()) {
        if (doubleClickHoldActive_ && maxDragDistPx_ < 4.5f) return;
        if (pendingFrameCtrlClone_) {
            if (QLineF(pressMousePx_, localPx).length() < 4.5) return;
            pendingFrameCtrlClone_ = false;
            undo_.pushState(graph_);
            undoPushedForDrag_ = true;
            ChemGraph cloneSub = graph_.extractSubgraph(overlay_.sel);
            clearSelection();
            overlay_.sel = graph_.mergeSubgraphWithSelection(cloneSub, {0.0f, 0.0f});
            recomputeSelectionFrame();
        }
        if (!undoPushedForDrag_) { undo_.pushState(graph_); undoPushedForDrag_ = true; }
        Vec2 rawDelta = docPt - dragPrevDocPt_;

        GraphSelectionSet moveSet = overlay_.sel;
        for (uint32_t bid : moveSet.bonds) {
            if (const Bond* b = graph_.findBond(bid)) {
                moveSet.atoms.insert(b->atomA);
                moveSet.atoms.insert(b->atomB);
            }
        }

        if (snapThresh > 0.0f && !moveSet.atoms.empty()) {
            uint32_t leadId = *moveSet.atoms.begin();
            if (const Atom* lead = graph_.findAtom(leadId)) {
                Vec2 proposed = lead->pos + rawDelta;
                MagneticSnapResult snap = spatial_.computeMagneticSnap(graph_, proposed, snapThresh, moveSet.atoms);
                rawDelta = snap.snappedPos - lead->pos;
                overlay_.snapGuideXActive = snap.snappedX; overlay_.snapGuideX = snap.guideX;
                overlay_.snapGuideYActive = snap.snappedY; overlay_.snapGuideY = snap.guideY;
            }
        }
        graph_.translateSelection(moveSet, rawDelta);
        overlay_.rotationPivotPt += rawDelta;
        dragPrevDocPt_ += rawDelta;
        recomputeSelectionFrame(true);
        emit sceneChanged();
        return;
    }

    if (dragAction_ == DragAction::MoveTlcSpot) {
        if (TlcPlateAnnotation* tp = graph_.findTlcPlateMutable(dragTargetId_)) {
            if (dragSubIndex_ >= 0 && dragSubIndex_ < int(tp->spots.size())) {
                if (!undoPushedForDrag_) {
                    undo_.pushState(graph_);
                    undoPushedForDrag_ = true;
                    if (pressMods_ & Qt::ControlModifier) {
                        TlcSpot dup = tp->spots[size_t(dragSubIndex_)];
                        dup.id = graph_.allocateTlcSpotId();
                        tp->spots.push_back(dup);
                        dragSubIndex_ = int(tp->spots.size()) - 1;
                    }
                }
                int lanes = std::max(1, tp->numLanes);
                float yBase = tp->rect.minY + tp->rect.height() * tp->baselineRatio;
                float yFront = tp->rect.minY + tp->rect.height() * tp->solventFrontRatio;
                float rf = std::clamp((yBase - docPt.y) / std::max(6.0f, yBase - yFront), 0.0f, 1.0f);
                int li = std::clamp(int(((docPt.x - tp->rect.minX) / std::max(6.0f, tp->rect.width())) * float(lanes)), 0, lanes - 1);
                tp->spots[size_t(dragSubIndex_)].rf = rf;
                tp->spots[size_t(dragSubIndex_)].laneIndex = li;
                int dec = std::clamp(int(tp->spots[size_t(dragSubIndex_)].rfDecimals), 2, 4);
                emit statusMessageRequested(i18n::tr(language_, "TLC 斑点: 泳道 %1, Rf = %2").arg(li + 1).arg(rf, 0, 'f', dec));
                emit sceneChanged();
            }
        }
        return;
    }

    if (dragAction_ == DragAction::ShapeTlcSpot) {
        if (!undoPushedForDrag_) { undo_.pushState(graph_); undoPushedForDrag_ = true; }
        if (TlcPlateAnnotation* tp = graph_.findTlcPlateMutable(dragTargetId_)) {
            if (dragSubIndex_ >= 0 && dragSubIndex_ < int(tp->spots.size())) {
                Vec2 d = docPt - dragStartDocPt_;
                float newTail = std::clamp(dragInitialSpotTailing_ + d.y * 0.06f, 0.0f, 2.5f);
                float newRad = std::clamp(dragInitialSpotRadius_ + d.x * 0.08f, 1.4f, 8.0f);
                tp->spots[size_t(dragSubIndex_)].tailing = newTail;
                tp->spots[size_t(dragSubIndex_)].radiusPt = newRad;
                emit statusMessageRequested(i18n::tr(language_, "TLC 斑点形状: 半径 = %1 pt, 拖尾 = %2")
                    .arg(newRad, 0, 'f', 1).arg(newTail, 0, 'f', 2));
                emit sceneChanged();
            }
        }
        return;
    }

    if (dragAction_ == DragAction::MoveTlcBaseline) {
        if (!undoPushedForDrag_) { undo_.pushState(graph_); undoPushedForDrag_ = true; }
        if (TlcPlateAnnotation* tp = graph_.findTlcPlateMutable(dragTargetId_)) {
            float r = (docPt.y - tp->rect.minY) / std::max(10.0f, tp->rect.height());
            tp->baselineRatio = std::clamp(r, tp->solventFrontRatio + 0.15f, 0.94f);
            emit sceneChanged();
        }
        return;
    }

    if (dragAction_ == DragAction::MoveTlcSolventFront) {
        if (!undoPushedForDrag_) { undo_.pushState(graph_); undoPushedForDrag_ = true; }
        if (TlcPlateAnnotation* tp = graph_.findTlcPlateMutable(dragTargetId_)) {
            float r = (docPt.y - tp->rect.minY) / std::max(10.0f, tp->rect.height());
            tp->solventFrontRatio = std::clamp(r, 0.05f, tp->baselineRatio - 0.15f);
            emit sceneChanged();
        }
        return;
    }

    if (dragAction_ == DragAction::ScaleSelectionCorner && !overlay_.sel.empty()) {
        if (!undoPushedForDrag_) { undo_.pushState(graph_); undoPushedForDrag_ = true; }
        float curDist = std::max(2.0f, distance(docPt, dragRotationPivot_));
        float stepScale = std::clamp(curDist / std::max(2.0f, dragScaleStartDist_), 0.75f, 1.35f);
        if (std::abs(stepScale - 1.0f) > 0.004f) {
            graph_.scaleSelection(overlay_.sel, dragRotationPivot_, stepScale);
            dragScaleStartDist_ = curDist;
            recomputeSelectionFrame(true);
            emit selectionTypographyChanged();
            emit sceneChanged();
        }
        return;
    }

    if (dragAction_ == DragAction::RotateSelection &&
        (!dragAtomList_.empty() || !overlay_.sel.orbitals.empty() || !overlay_.sel.captions.empty() ||
         !overlay_.sel.symbols.empty() || !overlay_.sel.curves.empty() || !overlay_.sel.arrows.empty() ||
         !overlay_.sel.images.empty())) {
        if (!undoPushedForDrag_) { undo_.pushState(graph_); undoPushedForDrag_ = true; }
        float a0 = std::atan2(dragPrevDocPt_.y - dragRotationPivot_.y, dragPrevDocPt_.x - dragRotationPivot_.x);
        float a1 = std::atan2(docPt.y - dragRotationPivot_.y, docPt.x - dragRotationPivot_.x);
        float dAng = a1 - a0;
        while (dAng > kPi) dAng -= 2.0f * kPi;
        while (dAng < -kPi) dAng += 2.0f * kPi;

        float applyAng = dAng;
        if (mods & Qt::ShiftModifier) {
            cumulativeRotRad_ += dAng;
            float step = 15.0f * kDegToRad;
            if (std::abs(cumulativeRotRad_) >= step) {
                applyAng = std::round(cumulativeRotRad_ / step) * step;
                cumulativeRotRad_ -= applyAng;
            } else {
                applyAng = 0.0f;
            }
        }
        if (std::abs(applyAng) > 1e-5f) {
            float cA = std::cos(applyAng);
            float sA = std::sin(applyAng);
            auto rotAroundPivot = [&](Vec2 p) -> Vec2 {
                Vec2 rel = p - dragRotationPivot_;
                return {dragRotationPivot_.x + rel.x * cA - rel.y * sA,
                        dragRotationPivot_.y + rel.x * sA + rel.y * cA};
            };
            if (!dragAtomList_.empty()) {
                graph_.rotateAtoms(dragAtomList_, dragRotationPivot_, applyAng, &overlay_.sel.symbols);
                graph_.syncAttachedSymbols(style_.fontFamily, style_.fontSizePt, overlay_.autoFormulaSubscript, true);
            }
            std::unordered_set<uint32_t> rotatedAtomSet(dragAtomList_.begin(), dragAtomList_.end());
            for (uint32_t obid : overlay_.sel.orbitals) {
                if (OrbitalAnnotation* ob = graph_.findOrbitalMutable(obid)) {
                    ob->center = rotAroundPivot(ob->center);
                    ob->angleRad += applyAng;
                }
            }
            // Reaction arrows: rotate first so arrow-owned captions recompute localOffsetPt against the rotated midpoint!
            std::unordered_set<uint32_t> rotatedArrows;
            for (uint32_t arid : overlay_.sel.arrows) {
                if (ReactionArrow* ar = graph_.findArrowMutable(arid)) {
                    ar->p0 = rotAroundPivot(ar->p0);
                    ar->p1 = rotAroundPivot(ar->p1);
                    ar->p2 = rotAroundPivot(ar->p2);
                    ar->p3 = rotAroundPivot(ar->p3);
                    rotatedArrows.insert(arid);
                }
            }
            std::unordered_set<uint32_t> explicitlyRotatedCaptions;
            for (uint32_t tcid : overlay_.sel.captions) {
                if (TextCaption* tc = graph_.findCaptionMutable(tcid)) {
                    if (tc->ownerKind == CaptionOwnerKind::StereoAtom && rotatedAtomSet.count(tc->ownerId) > 0) continue;
                    if (tc->ownerKind == CaptionOwnerKind::StereoBond) {
                        if (const Bond* b = graph_.findBond(tc->ownerId);
                            b && rotatedAtomSet.count(b->atomA) > 0 && rotatedAtomSet.count(b->atomB) > 0) {
                            continue;
                        }
                    }
                    Vec2 oldCenter = estimateCaptionRect(*tc).center();
                    Vec2 newCenter = rotAroundPivot(oldCenter);
                    tc->pos += (newCenter - oldCenter);
                    tc->angleRad += applyAng;
                    if ((tc->ownerKind == CaptionOwnerKind::ArrowAbove || tc->ownerKind == CaptionOwnerKind::ArrowBelow) &&
                        rotatedArrows.count(tc->ownerId) > 0) {
                        if (const ReactionArrow* ar = graph_.findArrow(tc->ownerId)) {
                            tc->hasCustomOffset = true;
                            tc->localOffsetPt = tc->pos - ChemGraph::arrowAnchorMidpoint(*ar);
                            explicitlyRotatedCaptions.insert(tcid);
                        }
                    }
                }
            }
            for (uint32_t sid : overlay_.sel.symbols) {
                if (ChemSymbolAnnotation* sym = graph_.findSymbolMutable(sid)) {
                    if (sym->attachedAtomId != 0 && rotatedAtomSet.count(sym->attachedAtomId) > 0) continue;
                    sym->pos = rotAroundPivot(sym->pos);
                    sym->angleRad += applyAng;
                }
            }
            // Pen curves (incl. pen-drawn arrows): every anchor turns, arrowheads follow the end tangents
            for (uint32_t cvid : overlay_.sel.curves) {
                if (PenCurve* cv = graph_.findCurveMutable(cvid)) {
                    for (Vec2& p : cv->anchors) p = rotAroundPivot(p);
                }
            }
            for (uint32_t imid : overlay_.sel.images) {
                if (CanvasImageAnnotation* im = graph_.findImageMutable(imid)) {
                    const Vec2 oldCenter = im->rect.center();
                    const Vec2 newCenter = rotAroundPivot(oldCenter);
                    const Vec2 d = newCenter - oldCenter;
                    im->rect.minX += d.x; im->rect.maxX += d.x;
                    im->rect.minY += d.y; im->rect.maxY += d.y;
                    im->rotationDeg = normalizeAngleDeg(im->rotationDeg + applyAng * (180.0f / kPi));
                }
            }
            if (!overlay_.sel.curves.empty() || !rotatedArrows.empty() || !overlay_.sel.images.empty()) {
                graph_.bumpRevision();
                if (!rotatedArrows.empty()) graph_.syncOwnedCaptions({}, rotatedArrows, explicitlyRotatedCaptions);
            }
        }
        dragPrevDocPt_ = docPt;
        recomputeSelectionFrame(true);
        emit sceneChanged();
        return;
    }

    if (dragAction_ == DragAction::MoveCurveAnchorPoint) {
        if (!undoPushedForDrag_) { undo_.pushState(graph_); undoPushedForDrag_ = true; }
        if (PenCurve* cv = graph_.findCurveMutable(dragTargetId_)) {
            if (dragSubIndex_ >= 0 && dragSubIndex_ < int(cv->anchors.size())) {
                cv->anchors[size_t(dragSubIndex_)] = docPt;
                emit sceneChanged();
            }
        }
        return;
    }

    if (dragAction_ == DragAction::MoveArrowControlPoint) {
        if (!undoPushedForDrag_ && maxDragDistPx_ < 1.5f) return;
        if (!undoPushedForDrag_) { undo_.pushState(graph_); undoPushedForDrag_ = true; }
        if (ReactionArrow* ar = graph_.findArrowMutable(dragTargetId_)) {
            if (ar->kind == ArrowKind::CircularArc && dragSubIndex_ == 4) {
                const Vec2 chord = ar->p3 - ar->p0;
                const float L = chord.length();
                if (L > 1e-2f) {
                    const float c = L * 0.5f;
                    const Vec2 midChord = (ar->p0 + ar->p3) * 0.5f;
                    const Vec2 dir = chord / L;
                    const Vec2 nUp{dir.y, -dir.x};
                    const Vec2 targetMid = docPt + dragArrowMidGrabOffset_;
                    const float s = (targetMid - midChord).dot(nUp);
                    float absSweep = std::clamp(4.0f * std::atan2(std::abs(s), c), 0.15f, 2.0f * kPi - 0.18f);
                    const bool flip = (s < 0.0f);
                    if (mods & Qt::ShiftModifier) {
                        static constexpr float kSnapDegs[] = {45.0f, 60.0f, 90.0f, 120.0f, 150.0f, 180.0f, 210.0f, 240.0f, 270.0f};
                        float curDeg = absSweep * kRadToDeg;
                        float bestDeg = kSnapDegs[0];
                        float bestDiff = 1e9f;
                        for (float sd : kSnapDegs) {
                            float diff = std::abs(curDeg - sd);
                            if (diff < bestDiff) { bestDiff = diff; bestDeg = sd; }
                        }
                        absSweep = bestDeg * kDegToRad;
                    }
                    ar->arcAngleRad = absSweep;
                    ar->arcFlip = flip;
                    ReactionArrow::syncCircularArcControls(*ar);
                    emit statusMessageRequested(
                        i18n::tr(language_, "弯曲箭头弧度: %1°（按住 Shift 吸附常用角度）")
                            .arg(double(absSweep * kRadToDeg), 0, 'f', 1));
                }
            } else {
                Vec2 target = docPt;
                if (snapThresh > 0.0f && (dragSubIndex_ == 0 || dragSubIndex_ == 3)) {
                    auto snap = spatial_.computeMagneticSnap(graph_, docPt, snapThresh);
                    target = snap.snappedPos;
                    overlay_.snapGuideXActive = snap.snappedX; overlay_.snapGuideX = snap.guideX;
                    overlay_.snapGuideYActive = snap.snappedY; overlay_.snapGuideY = snap.guideY;
                }
                if (dragSubIndex_ == 0) ar->p0 = target;
                else if (dragSubIndex_ == 1) ar->p1 = target;
                else if (dragSubIndex_ == 2) ar->p2 = target;
                else if (dragSubIndex_ == 3) ar->p3 = target;
                if (ar->kind == ArrowKind::CircularArc) {
                    ReactionArrow::syncCircularArcControls(*ar);
                }
            }
            graph_.bumpRevision();
            graph_.syncOwnedCaptions({}, {ar->id});
            recomputeSelectionFrame(true);
            emit sceneChanged();
        }
        return;
    }

    if (dragAction_ == DragAction::ResizeBoxCorner) {
        if (!undoPushedForDrag_) { undo_.pushState(graph_); undoPushedForDrag_ = true; }
        if (FrameBox* bx = graph_.findBoxMutable(dragTargetId_)) {
            Vec2 p = (snapThresh > 0.0f) ? spatial_.computeMagneticSnap(graph_, docPt, snapThresh).snappedPos : docPt;
            if (dragSubIndex_ == 0) { bx->rect.minX = p.x; bx->rect.minY = p.y; }
            else if (dragSubIndex_ == 1) { bx->rect.maxX = p.x; bx->rect.minY = p.y; }
            else if (dragSubIndex_ == 2) { bx->rect.maxX = p.x; bx->rect.maxY = p.y; }
            else if (dragSubIndex_ == 3) { bx->rect.minX = p.x; bx->rect.maxY = p.y; }
            emit sceneChanged();
        }
        return;
    }

    if (dragAction_ == DragAction::ResizeImageCorner) {
        if (!undoPushedForDrag_) { undo_.pushState(graph_); undoPushedForDrag_ = true; }
        if (CanvasImageAnnotation* im = graph_.findImageMutable(dragTargetId_)) {
            const Rect2D& orig = dragImageOrigRect_;
            const float origW = std::max(1e-3f, orig.width());
            const float origH = std::max(1e-3f, orig.height());
            Vec2 localP = docPt;
            if (std::abs(im->rotationDeg) >= 1e-3f) {
                const Vec2 ctr = orig.center();
                const float rad = -im->rotationDeg * (kPi / 180.0f);
                const float cs = std::cos(rad);
                const float sn = std::sin(rad);
                Vec2 d = docPt - ctr;
                localP = {ctr.x + d.x * cs - d.y * sn, ctr.y + d.x * sn + d.y * cs};
            }
            const Vec2 origCorners[4] = {
                {orig.minX, orig.minY}, {orig.maxX, orig.minY},
                {orig.maxX, orig.maxY}, {orig.minX, orig.maxY}
            };
            const int oppIdx = (dragSubIndex_ + 2) & 3;
            const Vec2 anchor = origCorners[oppIdx];
            const float sxSign = (dragSubIndex_ == 0 || dragSubIndex_ == 3) ? -1.0f : 1.0f;
            const float sySign = (dragSubIndex_ == 0 || dragSubIndex_ == 1) ? -1.0f : 1.0f;
            const float rawW = (localP.x - anchor.x) * sxSign;
            const float rawH = (localP.y - anchor.y) * sySign;
            float newW = std::max(1.0f, rawW);
            float newH = std::max(1.0f, rawH);

            const bool lockAspect = im->lockAspectRatio != ((mods & Qt::ShiftModifier) != 0);
            if (lockAspect) {
                // Keep ONE uniform scale factor so extreme aspect ratios (e.g. 4000:1) never distort on resize.
                const float minUniformScale = 12.0f / std::max(origW, origH);
                const float s = std::max({minUniformScale, rawW / origW, rawH / origH});
                newW = origW * s;
                newH = origH * s;
            } else {
                newW = std::max(4.0f, rawW);
                newH = std::max(4.0f, rawH);
            }

            Vec2 moved = {anchor.x + sxSign * newW, anchor.y + sySign * newH};
            Rect2D nextRect{
                std::min(anchor.x, moved.x), std::min(anchor.y, moved.y),
                std::max(anchor.x, moved.x), std::max(anchor.y, moved.y)
            };
            if (std::abs(im->rotationDeg) >= 1e-3f) {
                // Keep world position of the fixed opposite corner pinned while resizing a rotated image
                const float rad = im->rotationDeg * (kPi / 180.0f);
                const float cs = std::cos(rad);
                const float sn = std::sin(rad);
                auto rotAround = [&](Vec2 pt, Vec2 c) -> Vec2 {
                    Vec2 d = pt - c;
                    return {c.x + d.x * cs - d.y * sn, c.y + d.x * sn + d.y * cs};
                };
                const Vec2 worldAnchorOld = rotAround(anchor, orig.center());
                const Vec2 nextCorners[4] = {
                    {nextRect.minX, nextRect.minY}, {nextRect.maxX, nextRect.minY},
                    {nextRect.maxX, nextRect.maxY}, {nextRect.minX, nextRect.maxY}
                };
                const Vec2 worldAnchorNew = rotAround(nextCorners[oppIdx], nextRect.center());
                const Vec2 shift = worldAnchorOld - worldAnchorNew;
                nextRect.minX += shift.x; nextRect.maxX += shift.x;
                nextRect.minY += shift.y; nextRect.maxY += shift.y;
            }
            im->rect = nextRect;
            graph_.bumpRevision();
            emit sceneChanged();
        }
        return;
    }

    if (dragAction_ == DragAction::StretchImageEdge) {
        if (!undoPushedForDrag_) { undo_.pushState(graph_); undoPushedForDrag_ = true; }
        if (CanvasImageAnnotation* im = graph_.findImageMutable(dragTargetId_)) {
            const Rect2D& orig = dragImageOrigRect_;
            Vec2 localP = docPt;
            if (std::abs(im->rotationDeg) >= 1e-3f) {
                const Vec2 ctr = orig.center();
                const float rad = -im->rotationDeg * (kPi / 180.0f);
                const float cs = std::cos(rad);
                const float sn = std::sin(rad);
                const Vec2 d = docPt - ctr;
                localP = {ctr.x + d.x * cs - d.y * sn, ctr.y + d.x * sn + d.y * cs};
            }
            constexpr float kMinSpanPt = 2.0f;
            Rect2D nextRect = orig;
            if (dragSubIndex_ == 0) nextRect.minY = std::min(orig.maxY - kMinSpanPt, localP.y);
            else if (dragSubIndex_ == 1) nextRect.maxX = std::max(orig.minX + kMinSpanPt, localP.x);
            else if (dragSubIndex_ == 2) nextRect.maxY = std::max(orig.minY + kMinSpanPt, localP.y);
            else if (dragSubIndex_ == 3) nextRect.minX = std::min(orig.maxX - kMinSpanPt, localP.x);

            if (std::abs(im->rotationDeg) >= 1e-3f) {
                // Keep the opposite edge midpoint pinned in world space while stretching a rotated image
                const float rad = im->rotationDeg * (kPi / 180.0f);
                const float cs = std::cos(rad);
                const float sn = std::sin(rad);
                auto rotAround = [&](Vec2 pt, Vec2 c) -> Vec2 {
                    const Vec2 d = pt - c;
                    return {c.x + d.x * cs - d.y * sn, c.y + d.x * sn + d.y * cs};
                };
                auto oppEdgeMid = [&](const Rect2D& r) -> Vec2 {
                    const Vec2 c = r.center();
                    if (dragSubIndex_ == 0) return {c.x, r.maxY};
                    if (dragSubIndex_ == 1) return {r.minX, c.y};
                    if (dragSubIndex_ == 2) return {c.x, r.minY};
                    return {r.maxX, c.y};
                };
                const Vec2 worldAnchorOld = rotAround(oppEdgeMid(orig), orig.center());
                const Vec2 worldAnchorNew = rotAround(oppEdgeMid(nextRect), nextRect.center());
                const Vec2 shift = worldAnchorOld - worldAnchorNew;
                nextRect.minX += shift.x; nextRect.maxX += shift.x;
                nextRect.minY += shift.y; nextRect.maxY += shift.y;
            }
            im->rect = nextRect;
            graph_.bumpRevision();
            emit sceneChanged();
        }
        return;
    }

    if (dragAction_ == DragAction::RotateImage) {
        if (CanvasImageAnnotation* im = graph_.findImageMutable(dragTargetId_)) {
            const float curAngle = std::atan2(docPt.y - dragRotationPivot_.y, docPt.x - dragRotationPivot_.x);
            const float dDeg = (curAngle - dragImageStartAngleRad_) * (180.0f / kPi);
            float nextDeg = dragImageOrigRotDeg_ + dDeg;
            if (mods & Qt::ShiftModifier) {
                nextDeg = std::round(nextDeg / 15.0f) * 15.0f;
            }
            nextDeg = normalizeAngleDeg(nextDeg);
            if (std::abs(nextDeg - im->rotationDeg) > 1e-4f) {
                if (!undoPushedForDrag_) { undo_.pushState(graph_); undoPushedForDrag_ = true; }
                im->rotationDeg = nextDeg;
                graph_.bumpRevision();
                emit statusMessageRequested(i18n::tr(language_, "图片旋转角度: %1°（按住 Shift 吸附 15°）").arg(nextDeg, 0, 'f', 1));
                emit sceneChanged();
            }
        }
        return;
    }

    auto syncMovedCaptionOwnerOffset = [&](TextCaption& tc) {
        if (tc.ownerKind == CaptionOwnerKind::StereoAtom && tc.ownerId != 0) {
            if (const Atom* a = graph_.findAtom(tc.ownerId)) {
                tc.localOffsetPt = tc.pos - a->pos;
                tc.hasCustomOffset = true;
            }
        } else if (tc.ownerKind == CaptionOwnerKind::StereoBond && tc.ownerId != 0) {
            if (const Bond* b = graph_.findBond(tc.ownerId)) {
                const Atom* a0 = graph_.findAtom(b->atomA);
                const Atom* a1 = graph_.findAtom(b->atomB);
                if (a0 && a1) {
                    tc.localOffsetPt = tc.pos - ((a0->pos + a1->pos) * 0.5f);
                    tc.hasCustomOffset = true;
                }
            }
        } else if ((tc.ownerKind == CaptionOwnerKind::ArrowAbove || tc.ownerKind == CaptionOwnerKind::ArrowBelow) &&
                   tc.ownerId != 0) {
            if (const ReactionArrow* ar = graph_.findArrow(tc.ownerId)) {
                tc.localOffsetPt = tc.pos - ChemGraph::arrowAnchorMidpoint(*ar);
                tc.hasCustomOffset = true;
            }
        }
    };

    if (dragAction_ == DragAction::ResizeCaptionCorner) {
        if (!undoPushedForDrag_ && maxDragDistPx_ < 1.5f) return;
        if (!undoPushedForDrag_) { undo_.pushState(graph_); undoPushedForDrag_ = true; }
        if (TextCaption* tc = graph_.findCaptionMutable(dragTargetId_)) {
            const Rect2D& orig = dragCaptionOrigBox_;
            const float rad = dragCaptionOrigAngleRad_;
            const bool rotated = (std::abs(rad) >= 1e-4f);
            const float cs = rotated ? std::cos(rad) : 1.0f;
            const float sn = rotated ? std::sin(rad) : 0.0f;
            auto rotAround = [&](Vec2 pt, Vec2 c, float sgn) -> Vec2 {
                if (!rotated) return pt;
                Vec2 d = pt - c;
                float s = sn * sgn;
                return {c.x + d.x * cs - d.y * s, c.y + d.x * s + d.y * cs};
            };
            const Vec2 localP = rotAround(docPt, orig.center(), -1.0f);
            const Vec2 origCorners[4] = {
                {orig.minX, orig.minY}, {orig.maxX, orig.minY},
                {orig.maxX, orig.maxY}, {orig.minX, orig.maxY}
            };
            const int oppIdx = (dragSubIndex_ + 2) & 3;
            const Vec2 anchor = origCorners[oppIdx];
            const float sxSign = (dragSubIndex_ == 0 || dragSubIndex_ == 3) ? -1.0f : 1.0f;
            const float sySign = (dragSubIndex_ == 0 || dragSubIndex_ == 1) ? -1.0f : 1.0f;
            const float minW = std::max(tc->fontSizePt * 1.2f + 4.0f, 18.0f);
            const float minH = std::max(tc->fontSizePt * 1.32f, 10.0f);
            constexpr float kCapHandlePad = 3.0f;
            tc->wrapWidthPt = std::max(minW, (localP.x - sxSign * kCapHandlePad - anchor.x) * sxSign);
            tc->boxHeightPt = std::max(minH, (localP.y - sySign * kCapHandlePad - anchor.y) * sySign);

            const CaptionLayout lay = layoutTextCaption(*tc, style_.fontFamily, overlay_.autoFormulaSubscript);
            const float actualW = lay.boxRect.width();
            const float actualH = lay.boxRect.height();
            const Vec2 moved{anchor.x + sxSign * actualW, anchor.y + sySign * actualH};
            Rect2D nextRect{
                std::min(anchor.x, moved.x), std::min(anchor.y, moved.y),
                std::max(anchor.x, moved.x), std::max(anchor.y, moved.y)
            };
            if (rotated) {
                const Vec2 worldAnchorOld = rotAround(anchor, orig.center(), 1.0f);
                const Vec2 nextCorners[4] = {
                    {nextRect.minX, nextRect.minY}, {nextRect.maxX, nextRect.minY},
                    {nextRect.maxX, nextRect.maxY}, {nextRect.minX, nextRect.maxY}
                };
                const Vec2 worldAnchorNew = rotAround(nextCorners[oppIdx], nextRect.center(), 1.0f);
                const Vec2 shift = worldAnchorOld - worldAnchorNew;
                nextRect.minX += shift.x; nextRect.maxX += shift.x;
                nextRect.minY += shift.y; nextRect.maxY += shift.y;
            }
            tc->pos = {nextRect.minX + 2.0f, nextRect.minY + tc->fontSizePt * 0.90f};
            syncMovedCaptionOwnerOffset(*tc);
            graph_.bumpRevision();
            emit sceneChanged();
        }
        return;
    }

    if (dragAction_ == DragAction::StretchCaptionEdge) {
        if (!undoPushedForDrag_ && maxDragDistPx_ < 1.5f) return;
        if (!undoPushedForDrag_) { undo_.pushState(graph_); undoPushedForDrag_ = true; }
        if (TextCaption* tc = graph_.findCaptionMutable(dragTargetId_)) {
            const Rect2D& orig = dragCaptionOrigBox_;
            const float rad = dragCaptionOrigAngleRad_;
            const bool rotated = (std::abs(rad) >= 1e-4f);
            const float cs = rotated ? std::cos(rad) : 1.0f;
            const float sn = rotated ? std::sin(rad) : 0.0f;
            auto rotAround = [&](Vec2 pt, Vec2 c, float sgn) -> Vec2 {
                if (!rotated) return pt;
                Vec2 d = pt - c;
                float s = sn * sgn;
                return {c.x + d.x * cs - d.y * s, c.y + d.x * s + d.y * cs};
            };
            const Vec2 localP = rotAround(docPt, orig.center(), -1.0f);
            const float minW = std::max(tc->fontSizePt * 1.2f + 4.0f, 18.0f);
            const float minH = std::max(tc->fontSizePt * 1.32f, 10.0f);

            constexpr float kCapHandlePad = 3.0f;
            int pinCornerIdx = 0;
            if (dragSubIndex_ == 1) { // Right edge -> update wrap width, keep top-left pinned
                tc->wrapWidthPt = std::max(minW, (localP.x - kCapHandlePad) - orig.minX);
                tc->boxHeightPt = dragCaptionOrigBoxH_;
                pinCornerIdx = 0; // TL
            } else if (dragSubIndex_ == 3) { // Left edge -> update wrap width, keep top-right pinned
                tc->wrapWidthPt = std::max(minW, orig.maxX - (localP.x + kCapHandlePad));
                tc->boxHeightPt = dragCaptionOrigBoxH_;
                pinCornerIdx = 1; // TR
            } else if (dragSubIndex_ == 2) { // Bottom edge -> update min box height ONLY (never lock auto-width!)
                tc->wrapWidthPt = dragCaptionOrigWrapW_;
                tc->boxHeightPt = std::max(minH, (localP.y - kCapHandlePad) - orig.minY);
                pinCornerIdx = 0; // TL
            } else { // Top edge (0) -> update min box height ONLY, keep bottom-left pinned
                tc->wrapWidthPt = dragCaptionOrigWrapW_;
                tc->boxHeightPt = std::max(minH, orig.maxY - (localP.y + kCapHandlePad));
                pinCornerIdx = 3; // BL
            }

            const CaptionLayout lay = layoutTextCaption(*tc, style_.fontFamily, overlay_.autoFormulaSubscript);
            const float actualW = lay.boxRect.width();
            const float actualH = lay.boxRect.height();
            Rect2D nextRect{};
            if (pinCornerIdx == 0) {
                nextRect = {orig.minX, orig.minY, orig.minX + actualW, orig.minY + actualH};
            } else if (pinCornerIdx == 1) {
                nextRect = {orig.maxX - actualW, orig.minY, orig.maxX, orig.minY + actualH};
            } else {
                nextRect = {orig.minX, orig.maxY - actualH, orig.minX + actualW, orig.maxY};
            }
            if (rotated) {
                const Vec2 origCorners[4] = {
                    {orig.minX, orig.minY}, {orig.maxX, orig.minY},
                    {orig.maxX, orig.maxY}, {orig.minX, orig.maxY}
                };
                const Vec2 nextCorners[4] = {
                    {nextRect.minX, nextRect.minY}, {nextRect.maxX, nextRect.minY},
                    {nextRect.maxX, nextRect.maxY}, {nextRect.minX, nextRect.maxY}
                };
                const Vec2 worldAnchorOld = rotAround(origCorners[pinCornerIdx], orig.center(), 1.0f);
                const Vec2 worldAnchorNew = rotAround(nextCorners[pinCornerIdx], nextRect.center(), 1.0f);
                const Vec2 shift = worldAnchorOld - worldAnchorNew;
                nextRect.minX += shift.x; nextRect.maxX += shift.x;
                nextRect.minY += shift.y; nextRect.maxY += shift.y;
            }
            tc->pos = {nextRect.minX + 2.0f, nextRect.minY + tc->fontSizePt * 0.90f};
            syncMovedCaptionOwnerOffset(*tc);
            graph_.bumpRevision();
            emit sceneChanged();
        }
        return;
    }

    if (dragAction_ == DragAction::RotateCaption) {
        if (TextCaption* tc = graph_.findCaptionMutable(dragTargetId_)) {
            const float curAngle = std::atan2(docPt.y - dragRotationPivot_.y, docPt.x - dragRotationPivot_.x);
            float nextRad = dragCaptionOrigAngleRad_ + (curAngle - dragCaptionStartAngleRad_);
            if (mods & Qt::ShiftModifier) {
                const float step = 15.0f * kDegToRad;
                nextRad = std::round(nextRad / step) * step;
            }
            if (std::abs(nextRad - tc->angleRad) > 1e-4f) {
                if (!undoPushedForDrag_) { undo_.pushState(graph_); undoPushedForDrag_ = true; }
                tc->angleRad = nextRad;
                graph_.bumpRevision();
                emit statusMessageRequested(
                    i18n::tr(language_, "文本框旋转角度: %1°（按住 Shift 吸附 15°）")
                        .arg(double(normalizeAngleDeg(nextRad * kRadToDeg)), 0, 'f', 1));
                emit sceneChanged();
            }
        }
        return;
    }

    if (dragAction_ == DragAction::CropImageHandle) {
        if (const CanvasImageAnnotation* im = graph_.findImage(dragTargetId_)) {
            const Vec2 uv = worldToImageUv(*im, docPt);
            const float pxW = float(std::max<uint32_t>(1u, im->blob ? im->blob->pixelWidth : 100u));
            const float pxH = float(std::max<uint32_t>(1u, im->blob ? im->blob->pixelHeight : 100u));
            const float minSpanU = std::min(1.0f, 1.0f / pxW);
            const float minSpanV = std::min(1.0f, 1.0f / pxH);
            Rect2D r = dragCropOrigUv_;
            const float cu = std::clamp(uv.x, 0.0f, 1.0f);
            const float cv = std::clamp(uv.y, 0.0f, 1.0f);
            switch (dragSubIndex_) {
                case 0: r.minX = std::min(r.maxX - minSpanU, cu); r.minY = std::min(r.maxY - minSpanV, cv); break;
                case 1: r.maxX = std::max(r.minX + minSpanU, cu); r.minY = std::min(r.maxY - minSpanV, cv); break;
                case 2: r.maxX = std::max(r.minX + minSpanU, cu); r.maxY = std::max(r.minY + minSpanV, cv); break;
                case 3: r.minX = std::min(r.maxX - minSpanU, cu); r.maxY = std::max(r.minY + minSpanV, cv); break;
                case 4: r.minY = std::min(r.maxY - minSpanV, cv); break;
                case 5: r.maxX = std::max(r.minX + minSpanU, cu); break;
                case 6: r.maxY = std::max(r.minY + minSpanV, cv); break;
                case 7: r.minX = std::min(r.maxX - minSpanU, cu); break;
                default: break;
            }
            overlay_.cropUvRect = r;
            emit sceneChanged();
        }
        return;
    }

    if (dragAction_ == DragAction::MoveImageCropRect) {
        if (const CanvasImageAnnotation* im = graph_.findImage(dragTargetId_)) {
            const Vec2 uvStart = worldToImageUv(*im, dragStartDocPt_);
            const Vec2 uvCur = worldToImageUv(*im, docPt);
            const float w = dragCropOrigUv_.width();
            const float h = dragCropOrigUv_.height();
            float nMinX = std::clamp(dragCropOrigUv_.minX + (uvCur.x - uvStart.x), 0.0f, std::max(0.0f, 1.0f - w));
            float nMinY = std::clamp(dragCropOrigUv_.minY + (uvCur.y - uvStart.y), 0.0f, std::max(0.0f, 1.0f - h));
            overlay_.cropUvRect = {nMinX, nMinY, nMinX + w, nMinY + h};
            emit sceneChanged();
        }
        return;
    }

    if (dragAction_ == DragAction::SproutOrDrawBond) {
        bool fixedLen = !(mods & Qt::ShiftModifier);
        bool fixedAngle = !(mods & Qt::AltModifier);
        float rawDist = distance(docPt, dragStartDocPt_);

        // Still a "click" until the pointer has really moved on SCREEN (low zoom: 4.5 pt can be < 4 px).
        if (rawDist < 4.5f || rawDist * pixelsPerPt() < kSproutAimMinScreenPx) {
            overlay_.rubberEndPt = dragStartDocPt_ +
                graph_.computeSproutDirection(dragSourceAtomId_, sproutAimHint(graph_, dragSourceAtomId_, docPt, pixelsPerPt()), bondSubOrder_) * style_.fixedBondLengthPt;
        } else {
            std::unordered_set<uint32_t> ignore{dragSourceAtomId_};
            auto snap = spatial_.computeMagneticSnap(graph_, docPt, 5.2f, ignore);
            if (snap.snappedAtomId != 0) {
                overlay_.rubberEndPt = snap.snappedPos;
            } else {
                Vec2 rawDir = (docPt - dragStartDocPt_) / rawDist;
                Vec2 chosenDir = rawDir;
                if (fixedAngle) {
                    auto prefDirs = graph_.preferredSproutDirections(dragSourceAtomId_, bondSubOrder_);
                    bool snappedToChemAngle = false;
                    for (const Vec2& pd : prefDirs) {
                        if (pd.dot(rawDir) > 0.968f) {
                            chosenDir = pd;
                            snappedToChemAngle = true;
                            break;
                        }
                    }
                    if (!snappedToChemAngle) {
                        float refBase = 0.0f;
                        auto nbs = graph_.neighborAtoms(dragSourceAtomId_);
                        if (nbs.size() == 1) {
                            if (const Atom* nb = graph_.findAtom(nbs[0])) {
                                Vec2 inc = dragStartDocPt_ - nb->pos;
                                refBase = std::atan2(inc.y, inc.x);
                            }
                        }
                        float relAng = std::atan2(rawDir.y, rawDir.x) - refBase;
                        float step = 15.0f * kDegToRad;
                        float snappedAng = refBase + std::round(relAng / step) * step;
                        chosenDir = {std::cos(snappedAng), std::sin(snappedAng)};
                    }
                }
                float len = fixedLen ? style_.fixedBondLengthPt : rawDist;
                overlay_.rubberEndPt = dragStartDocPt_ + chosenDir * len;
            }
        }
        emit sceneChanged();
        return;
    }

    if (dragAction_ == DragAction::CreateArrow) {
        Vec2 endPt = (snapThresh > 0.0f) ? spatial_.computeMagneticSnap(graph_, docPt, snapThresh).snappedPos : docPt;
        if (arrowSubKind_ == ArrowKind::CircularArc) {
            const bool effFlip = arrowArcFlipDefault_ != ((mods & Qt::ShiftModifier) != 0);
            overlay_.previewArrow = ReactionArrow::makeCircularArc(
                0, dragStartDocPt_, endPt, arrowArcSweepRad_, arrowArcHasHead_, effFlip);
        } else if (arrowSubKind_ == ArrowKind::BezierFull ||
                   arrowSubKind_ == ArrowKind::BezierFishhookLeft ||
                   arrowSubKind_ == ArrowKind::BezierFishhookRight ||
                   arrowSubKind_ == ArrowKind::SmoothCurve) {
            const float span = distance(dragStartDocPt_, endPt);
            const bool shiftHeld = (mods & Qt::ShiftModifier) != 0;
            const bool useCcw = arrowCurveCounterClockwise_ != shiftHeld;
            const float archH = useCcw ? (span * 0.28f) : (-span * 0.28f);
            ArrowKind effKind = arrowSubKind_;
            if (shiftHeld) {
                if (effKind == ArrowKind::BezierFishhookLeft) effKind = ArrowKind::BezierFishhookRight;
                else if (effKind == ArrowKind::BezierFishhookRight) effKind = ArrowKind::BezierFishhookLeft;
            }
            overlay_.previewArrow = ReactionArrow::makeCurved(0, dragStartDocPt_, endPt, archH, effKind);
        } else {
            if (!(mods & Qt::AltModifier)) {
                float len = distance(dragStartDocPt_, endPt);
                float ang = std::atan2(endPt.y - dragStartDocPt_.y, endPt.x - dragStartDocPt_.x);
                float step = 15.0f * kDegToRad;
                ang = std::round(ang / step) * step;
                endPt = dragStartDocPt_ + Vec2{std::cos(ang), std::sin(ang)} * len;
            }
            overlay_.previewArrow = ReactionArrow::makeStraight(0, dragStartDocPt_, endPt, arrowSubKind_);
        }
        if (arrowSubKind_ == ArrowKind::Straight || arrowSubKind_ == ArrowKind::CircularArc ||
            arrowSubKind_ == ArrowKind::BezierFull || arrowSubKind_ == ArrowKind::SmoothCurve) {
            if (!arrowArcHasHead_ && (arrowSubKind_ == ArrowKind::Straight || arrowSubKind_ == ArrowKind::CircularArc)) {
                overlay_.previewArrow.startTip = ArrowTipStyle::None;
                overlay_.previewArrow.endTip = ArrowTipStyle::None;
            } else {
                overlay_.previewArrow.startTip = activeStartTip_;
                if (arrowSubKind_ != ArrowKind::SmoothCurve || activeEndTip_ != ArrowTipStyle::None) {
                    overlay_.previewArrow.endTip = activeEndTip_;
                }
            }
        }
        overlay_.previewArrow.pusherDots = arrowPusherDots_;
        overlay_.previewArrow.headScale = activeArrowHeadScale_;
        overlay_.previewArrow.pattern = activeStrokePattern_;
        overlay_.previewArrow.customLineWidthPt = activeStrokeWidthPt_;
        emit sceneChanged();
        return;
    }

    if (dragAction_ == DragAction::CreateFrameBox) {
        Vec2 endPt = (snapThresh > 0.0f) ? spatial_.computeMagneticSnap(graph_, docPt, snapThresh).snappedPos : docPt;
        overlay_.previewBox.rect = {
            std::min(dragStartDocPt_.x, endPt.x), std::min(dragStartDocPt_.y, endPt.y),
            std::max(dragStartDocPt_.x, endPt.x), std::max(dragStartDocPt_.y, endPt.y)
        };
        emit sceneChanged();
        return;
    }

    if (dragAction_ == DragAction::CreateBracket) {
        overlay_.previewBracket.rect = {
            std::min(dragStartDocPt_.x, docPt.x), std::min(dragStartDocPt_.y, docPt.y),
            std::max(dragStartDocPt_.x, docPt.x), std::max(dragStartDocPt_.y, docPt.y)
        };
        emit sceneChanged();
        return;
    }

    // Marquee Selection for Reaction Stoichiometry Table generation
    if (dragAction_ == DragAction::MarqueeStoichiometry) {
        overlay_.marqueeRectPt = {
            std::min(dragStartDocPt_.x, docPt.x), std::min(dragStartDocPt_.y, docPt.y),
            std::max(dragStartDocPt_.x, docPt.x), std::max(dragStartDocPt_.y, docPt.y)
        };
        emit sceneChanged();
        return;
    }

    // Marquee Selection: selects Atoms, Bonds, TextCaptions, Arrows, [ ]‡ Brackets, Curves, Boxes, Orbitals, TLC!
    if (dragAction_ == DragAction::MarqueeSelect) {
        overlay_.marqueeRectPt = {
            std::min(dragStartDocPt_.x, docPt.x), std::min(dragStartDocPt_.y, docPt.y),
            std::max(dragStartDocPt_.x, docPt.x), std::max(dragStartDocPt_.y, docPt.y)
        };
        ViewportQueryResult q = spatial_.queryRect(graph_, overlay_.marqueeRectPt, style_.fontFamily, overlay_.autoFormulaSubscript);
        overlay_.sel = dragInitialSel_;
        for (uint32_t aid : q.atomIds) overlay_.sel.atoms.insert(aid);
        for (uint32_t bid : q.bondIds) {
            if (const Bond* b = graph_.findBond(bid)) {
                const Atom* a0 = graph_.findAtom(b->atomA);
                const Atom* a1 = graph_.findAtom(b->atomB);
                if (!a0 || !a1) continue;
                if ((overlay_.sel.atoms.count(b->atomA) && overlay_.sel.atoms.count(b->atomB)) ||
                    (overlay_.sel.atoms.empty() && segmentIntersectsRect(a0->pos, a1->pos, overlay_.marqueeRectPt))) {
                    overlay_.sel.bonds.insert(bid);
                }
            }
        }
        for (uint32_t id : q.arrowIds) {
            if (const ReactionArrow* ar = graph_.findArrow(id)) {
                bool hitSeg = false;
                if (ar->kind == ArrowKind::CircularArc) {
                    CircularArcGeom cg = computeChordCircularArc(ar->p0, ar->p3, ar->arcAngleRad, ar->arcFlip);
                    if (cg.valid) {
                        Vec2 prev = ar->p0;
                        for (int s = 1; s <= 12; ++s) {
                            float ang = cg.startAngleRad + cg.signedSweepRad * (float(s) / 12.0f);
                            Vec2 cur{cg.center.x + cg.radius * std::cos(ang), cg.center.y + cg.radius * std::sin(ang)};
                            if (segmentIntersectsRect(prev, cur, overlay_.marqueeRectPt)) { hitSeg = true; break; }
                            prev = cur;
                        }
                    }
                } else {
                    Vec2 prev = ar->p0;
                    for (int s = 1; s <= 8; ++s) {
                        Vec2 cur = evalCubicBezier(ar->p0, ar->p1, ar->p2, ar->p3, float(s) / 8.0f);
                        if (segmentIntersectsRect(prev, cur, overlay_.marqueeRectPt)) { hitSeg = true; break; }
                        prev = cur;
                    }
                }
                if (hitSeg) overlay_.sel.arrows.insert(id);
            }
        }
        for (uint32_t id : q.curveIds) {
            if (const PenCurve* cv = graph_.findCurve(id)) {
                auto pts = samplePenCurvePolyline(*cv, 6);
                for (size_t i = 0; i < pts.size(); ++i) {
                    if (overlay_.marqueeRectPt.contains(pts[i]) ||
                        (i + 1 < pts.size() && segmentIntersectsRect(pts[i], pts[i + 1], overlay_.marqueeRectPt))) {
                        overlay_.sel.curves.insert(id);
                        break;
                    }
                }
            }
        }
        for (uint32_t id : q.bracketIds)  overlay_.sel.brackets.insert(id);
        for (uint32_t id : q.captionIds)  overlay_.sel.captions.insert(id);
        for (uint32_t id : q.symbolIds)   overlay_.sel.symbols.insert(id);
        for (uint32_t id : q.orbitalIds)  overlay_.sel.orbitals.insert(id);
        for (uint32_t id : q.tlcPlateIds) overlay_.sel.tlcPlates.insert(id);
        for (uint32_t id : q.stoichiometryTableIds) overlay_.sel.stoichiometryTables.insert(id);
        for (uint32_t id : q.boxIds) {
            if (const FrameBox* bx = graph_.findBox(id)) {
                if (overlay_.marqueeRectPt.contains(bx->rect.center())) overlay_.sel.boxes.insert(id);
            }
        }
        for (uint32_t id : q.imageIds) {
            if (const CanvasImageAnnotation* im = graph_.findImage(id)) {
                if (overlay_.marqueeRectPt.contains(im->rect.center())) overlay_.sel.images.insert(id);
            }
        }
        recomputeSelectionFrame();
        emit sceneChanged();
        return;
    }

    // Freehand Lasso Selection: selects Atoms, Bonds, TextCaptions, Arrows, [ ]‡ Brackets, Curves, Boxes, Orbitals, TLC!
    if (dragAction_ == DragAction::LassoSelect) {
        if (overlay_.lassoPointsPt.empty() || distance(overlay_.lassoPointsPt.back(), docPt) > 2.2f / std::max(0.3f, zoom_)) {
            overlay_.lassoPointsPt.push_back(docPt);
        }
        if (overlay_.lassoPointsPt.size() >= 3) {
            Rect2D lbox{overlay_.lassoPointsPt[0].x, overlay_.lassoPointsPt[0].y,
                        overlay_.lassoPointsPt[0].x, overlay_.lassoPointsPt[0].y};
            for (const Vec2& lp : overlay_.lassoPointsPt) lbox.include(lp);

            ViewportQueryResult q = spatial_.queryRect(graph_, lbox, style_.fontFamily, overlay_.autoFormulaSubscript);
            overlay_.sel = dragInitialSel_;
            for (uint32_t aid : q.atomIds) {
                if (const Atom* a = graph_.findAtom(aid); a && isPointInsidePolygon(a->pos, overlay_.lassoPointsPt)) {
                    overlay_.sel.atoms.insert(aid);
                }
            }
            for (uint32_t bid : q.bondIds) {
                if (const Bond* b = graph_.findBond(bid)) {
                    const Atom* a0 = graph_.findAtom(b->atomA);
                    const Atom* a1 = graph_.findAtom(b->atomB);
                    if (!a0 || !a1) continue;
                    Vec2 mid = (a0->pos + a1->pos) * 0.5f;
                    if ((overlay_.sel.atoms.count(b->atomA) && overlay_.sel.atoms.count(b->atomB)) ||
                        (overlay_.sel.atoms.empty() && isPointInsidePolygon(mid, overlay_.lassoPointsPt))) {
                        overlay_.sel.bonds.insert(bid);
                    }
                }
            }
            for (uint32_t arid : q.arrowIds) {
                if (const ReactionArrow* ar = graph_.findArrow(arid)) {
                    Vec2 mid = ChemGraph::arrowAnchorMidpoint(*ar);
                    if (isPointInsidePolygon(ar->p0, overlay_.lassoPointsPt) ||
                        isPointInsidePolygon(ar->p3, overlay_.lassoPointsPt) ||
                        isPointInsidePolygon(mid, overlay_.lassoPointsPt)) {
                        overlay_.sel.arrows.insert(arid);
                    }
                }
            }
            for (uint32_t cvid : q.curveIds) {
                if (const PenCurve* cv = graph_.findCurve(cvid)) {
                    for (const auto& pt : cv->anchors) {
                        if (isPointInsidePolygon(pt, overlay_.lassoPointsPt)) {
                            overlay_.sel.curves.insert(cvid);
                            break;
                        }
                    }
                }
            }
            for (uint32_t brid : q.bracketIds) {
                if (const BracketAnnotation* br = graph_.findBracket(brid)) {
                    if (isPointInsidePolygon(br->rect.center(), overlay_.lassoPointsPt) ||
                        isPointInsidePolygon({br->rect.minX, (br->rect.minY + br->rect.maxY) * 0.5f}, overlay_.lassoPointsPt) ||
                        isPointInsidePolygon({br->rect.maxX, (br->rect.minY + br->rect.maxY) * 0.5f}, overlay_.lassoPointsPt)) {
                        overlay_.sel.brackets.insert(brid);
                    }
                }
            }
            for (uint32_t tcid : q.captionIds) {
                if (const TextCaption* tc = graph_.findCaption(tcid)) {
                    Rect2D cb = estimateCaptionRect(*tc);
                    if (isPointInsidePolygon(tc->pos, overlay_.lassoPointsPt) ||
                        isPointInsidePolygon(cb.center(), overlay_.lassoPointsPt)) {
                        overlay_.sel.captions.insert(tcid);
                    }
                }
            }
            for (uint32_t sid : q.symbolIds) {
                if (const ChemSymbolAnnotation* s = graph_.findSymbol(sid); s && isPointInsidePolygon(s->pos, overlay_.lassoPointsPt)) {
                    overlay_.sel.symbols.insert(sid);
                }
            }
            for (uint32_t obid : q.orbitalIds) {
                if (const OrbitalAnnotation* ob = graph_.findOrbital(obid); ob && isPointInsidePolygon(ob->center, overlay_.lassoPointsPt)) {
                    overlay_.sel.orbitals.insert(obid);
                }
            }
            for (uint32_t tlcid : q.tlcPlateIds) {
                if (const TlcPlateAnnotation* tp = graph_.findTlcPlate(tlcid); tp && isPointInsidePolygon(tp->rect.center(), overlay_.lassoPointsPt)) {
                    overlay_.sel.tlcPlates.insert(tlcid);
                }
            }
            for (uint32_t stid : q.stoichiometryTableIds) {
                if (const StoichiometryTableAnnotation* st = graph_.findStoichiometryTable(stid); st && isPointInsidePolygon(st->rect.center(), overlay_.lassoPointsPt)) {
                    overlay_.sel.stoichiometryTables.insert(stid);
                }
            }
            for (uint32_t bxid : q.boxIds) {
                if (const FrameBox* bx = graph_.findBox(bxid); bx && isPointInsidePolygon(bx->rect.center(), overlay_.lassoPointsPt)) {
                    overlay_.sel.boxes.insert(bxid);
                }
            }
            for (uint32_t imid : q.imageIds) {
                if (const CanvasImageAnnotation* im = graph_.findImage(imid); im && isPointInsidePolygon(im->rect.center(), overlay_.lassoPointsPt)) {
                    overlay_.sel.images.insert(imid);
                }
            }
            recomputeSelectionFrame();
        }
        emit sceneChanged();
    }
}

void ChemCanvasController::onMouseReleased(QPointF localPx, Qt::MouseButton button, Qt::KeyboardModifiers mods) {
    doubleClickHoldActive_ = false;
    // CRITICAL FIX: Swallow the trailing release of a double-click (even delayed by libinput touchpad tap-drag!)
    if (suppressUntilMouseRelease_) {
        suppressUntilMouseRelease_ = false;
        dragAction_ = DragAction::None;
        pendingFrameCtrlClone_ = false;
        emit sceneChanged();
        return;
    }

    if (dragAction_ != DragAction::None) {
        maxDragDistPx_ = std::max(maxDragDistPx_, float(QLineF(pressMousePx_, localPx).length()));
    }

    if (button == Qt::LeftButton &&
        (dragAction_ == DragAction::CreateArrow ||
         ((undoPushedForDrag_ || maxDragDistPx_ >= 1.5f) &&
          (dragAction_ == DragAction::MoveArrowControlPoint ||
           dragAction_ == DragAction::ResizeArrowHead ||
           dragAction_ == DragAction::RotateImage ||
           dragAction_ == DragAction::StretchImageEdge ||
           dragAction_ == DragAction::ResizeCaptionCorner ||
           dragAction_ == DragAction::StretchCaptionEdge ||
           dragAction_ == DragAction::RotateCaption ||
           dragAction_ == DragAction::CropImageHandle ||
           dragAction_ == DragAction::MoveImageCropRect)))) {
        // Apply exact final release pointer position and Shift modifier state only when the pointer actually dragged!
        onMouseMoved(localPx, Qt::LeftButton, mods);
    }

    Vec2 docPt = screenToDocPt(localPx);
    clearSnapGuides();
    pendingFrameCtrlClone_ = false;

    if (dragAction_ == DragAction::PendingBlankInsideFrame) {
        dragAction_ = DragAction::None;
        if (maxDragDistPx_ < 4.5f && !(pressMods_ & Qt::ShiftModifier)) {
            clearSelection();
            if (hadSelectionOnPress_ && tool_ != ActiveTool::PanCanvas) {
                setActiveTool(ActiveTool::PanCanvas);
            }
        }
        updateHoverState(docPt);
        emit sceneChanged();
        return;
    }

    if (dragAction_ == DragAction::DrawRetrosynSlash) {
        overlay_.hasPreviewSlash = false;
        dragAction_ = DragAction::None;
        if (distance(overlay_.slashStartPt, docPt) > 4.0f) {
            undo_.pushState(graph_);
            std::string summary;
            if (graph_.applyRetrosyntheticDisconnection(overlay_.slashStartPt, docPt, &summary)) {
                IoChemBridge::refreshAutoCIP(graph_, style_.fontSizePt);
                spatial_.syncWithGraph(graph_);
                emit statusMessageRequested(i18n::coreMessage(language_, summary));
            }
        }
        updateHoverState(docPt);
        emit sceneChanged();
        return;
    }

    if (dragAction_ == DragAction::DrawAtomMapDrag) {
        overlay_.hasPreviewSlash = false;
        dragAction_ = DragAction::None;
        spatial_.syncWithGraph(graph_);
        HitResult dstHit = spatial_.hitTest(graph_, docPt, std::clamp(12.0f / std::max(0.3f, zoom_), 6.0f, 18.0f), 0, 0, 0, false, style_.lineWidthPt);
        if (dragSourceAtomId_ != 0 && dstHit.kind == HitKind::Atom && dstHit.id != dragSourceAtomId_) {
            undo_.pushState(graph_);
            uint16_t mapNo = nextAtomMapNumber_++;
            if (Atom* a0 = graph_.findAtomMutable(dragSourceAtomId_)) a0->atomMapNumber = mapNo;
            if (Atom* a1 = graph_.findAtomMutable(dstHit.id)) a1->atomMapNumber = mapNo;
            spatial_.syncWithGraph(graph_);
            emit statusMessageRequested(i18n::tr(language_, "已完成反应原子映射标注: [%1] -> [%1]").arg(mapNo));
        } else if (dragSourceAtomId_ != 0 && maxDragDistPx_ < 5.0f) {
            undo_.pushState(graph_);
            if (Atom* a0 = graph_.findAtomMutable(dragSourceAtomId_)) {
                a0->atomMapNumber = (a0->atomMapNumber == 0) ? (nextAtomMapNumber_++) : 0;
            }
            spatial_.syncWithGraph(graph_);
        }
        updateHoverState(docPt);
        emit sceneChanged();
        return;
    }

    if (dragAction_ == DragAction::DrawBondFormingPusher) {
        overlay_.hasPreviewSlash = false;
        dragAction_ = DragAction::None;
        float span = distance(dragStartDocPt_, docPt);
        if (span > 8.0f) {
            undo_.pushState(graph_);
            const bool flipSide = (mods & Qt::ShiftModifier) != 0;
            const float sign = flipSide ? 1.0f : -1.0f;
            Vec2 dir = (docPt - dragStartDocPt_) / span;
            Vec2 nPerp{-dir.y, dir.x};
            Vec2 meetMid = (dragStartDocPt_ + docPt) * 0.5f;
            Vec2 meetA = meetMid - dir * 1.4f + nPerp * (sign * span * 0.06f);
            Vec2 meetB = meetMid + dir * 1.4f + nPerp * (sign * span * 0.06f);
            const ArrowKind k1 = flipSide ? ArrowKind::BezierFishhookRight : ArrowKind::BezierFishhookLeft;
            const ArrowKind k2 = flipSide ? ArrowKind::BezierFishhookLeft : ArrowKind::BezierFishhookRight;
            ReactionArrow ar1 = ReactionArrow::makeCurved(0, dragStartDocPt_, meetA, sign * span * 0.24f, k1);
            ReactionArrow ar2 = ReactionArrow::makeCurved(0, docPt, meetB, -sign * span * 0.24f, k2);
            ar1.pusherDots = 1;
            ar2.pusherDots = 1;
            ar1.headScale = activeArrowHeadScale_;
            ar2.headScale = activeArrowHeadScale_;
            ar1.customLineWidthPt = activeStrokeWidthPt_;
            ar2.customLineWidthPt = activeStrokeWidthPt_;
            if (activeInkColor_.toHexRGB() != style_.defaultInkColor.toHexRGB()) {
                ar1.customColor = activeInkColor_;
                ar2.customColor = activeInkColor_;
            }
            graph_.addArrow(ar1);
            graph_.addArrow(ar2);
            spatial_.syncWithGraph(graph_);
            emit statusMessageRequested(i18n::tr(language_, "已绘制协同自由基成键双单钩推电子箭头"));
        }
        updateHoverState(docPt);
        emit sceneChanged();
        return;
    }

    if (dragAction_ == DragAction::PendingTextClick) {
        dragAction_ = DragAction::None;
        if (maxDragDistPx_ < 8.0f) {
            triggerInlineEditAtScreenPos(localPx);
        }
        updateHoverState(docPt);
        emit sceneChanged();
        return;
    }

    if (dragAction_ == DragAction::PendingTlcClick) {
        dragAction_ = DragAction::None;
        if (maxDragDistPx_ < 8.0f) {
            if (TlcPlateAnnotation* tp = graph_.findTlcPlateMutable(dragTargetId_)) {
                int lanes = std::max(1, tp->numLanes);
                if (pressHit_.subIndex == TlcHitSub::EluentHeader) {
                    Vec2 anchor{tp->rect.center().x - 24.0f, tp->rect.minY - 10.0f};
                    emit requestInlineTlcLaneEditor(tp->id, TlcHitSub::EluentHeader, docToScreenPx(anchor), QString::fromStdString(tp->eluentText));
                } else if (pressHit_.subIndex >= TlcHitSub::LaneBase && pressHit_.subIndex < TlcHitSub::RfLabelBase) {
                    int li = pressHit_.subIndex - TlcHitSub::LaneBase;
                    float xLane = tp->rect.minX + tp->rect.width() * (float(li) + 0.5f) / float(lanes);
                    QString cur = (li >= 0 && li < int(tp->laneCaptions.size())) ? QString::fromStdString(tp->laneCaptions[size_t(li)]) : QString();
                    emit requestInlineTlcLaneEditor(tp->id, li, docToScreenPx({xLane - 14.0f, tp->rect.maxY + 2.0f}), cur);
                } else if (pressHit_.subIndex >= TlcHitSub::RfLabelBase) {
                    int si = pressHit_.subIndex - TlcHitSub::RfLabelBase;
                    if (si >= 0 && si < int(tp->spots.size())) {
                        const auto& sp = tp->spots[size_t(si)];
                        float yBase = tp->rect.minY + tp->rect.height() * tp->baselineRatio;
                        float yFront = tp->rect.minY + tp->rect.height() * tp->solventFrontRatio;
                        float xSpot = tp->rect.minX + tp->rect.width() * (float(std::clamp(sp.laneIndex, 0, lanes - 1)) + 0.5f) / float(lanes);
                        float ySpot = yBase - sp.rf * (yBase - yFront);
                        int dec = std::clamp(int(sp.rfDecimals), 2, 4);
                        emit requestInlineTlcLaneEditor(tp->id, pressHit_.subIndex, docToScreenPx({xSpot + sp.radiusPt + 2.0f, ySpot - 4.0f}), QString::number(sp.rf, 'f', dec));
                    }
                } else {
                    float yBase = tp->rect.minY + tp->rect.height() * tp->baselineRatio;
                    float yFront = tp->rect.minY + tp->rect.height() * tp->solventFrontRatio;
                    if (docPt.y >= yFront - 4.0f && docPt.y <= yBase + 4.0f) {
                        float rf = std::clamp((yBase - docPt.y) / std::max(6.0f, yBase - yFront), 0.0f, 1.0f);
                        int li = std::clamp(int(((docPt.x - tp->rect.minX) / std::max(6.0f, tp->rect.width())) * float(lanes)), 0, lanes - 1);
                        undo_.pushState(graph_);
                        ColorRGBA col = (activeInkColor_.toHexRGB() == 0x111111) ? ColorRGBA::fromHex(0x1D4ED8, 0.90f) : activeInkColor_;
                        TlcSpot newSp{li, rf, 3.0f, 0.0f, false, true, col};
                        newSp.id = graph_.allocateTlcSpotId();
                        tp->spots.push_back(newSp);
                        spatial_.syncWithGraph(graph_);
                        emit statusMessageRequested(i18n::tr(language_, "已在泳道 %1 添加斑点 (Rf = %2)").arg(li + 1).arg(rf, 0, 'f', 2));
                    } else {
                        overlay_.sel.clear();
                        overlay_.sel.tlcPlates.insert(tp->id);
                        recomputeSelectionFrame();
                    }
                }
            }
        }
        updateHoverState(docPt);
        emit sceneChanged();
        return;
    }

    if (dragAction_ == DragAction::PendingClickOrMoveHit) {
        if (!(pressMods_ & Qt::ShiftModifier)) clearSelection();
        auto toggleInSet = [&](std::unordered_set<uint32_t>& st, uint32_t id) {
            if (st.count(id) && (pressMods_ & Qt::ShiftModifier)) st.erase(id);
            else st.insert(id);
        };
        switch (pressHit_.kind) {
            case HitKind::Bond:
                toggleInSet(overlay_.sel.bonds, pressHit_.id);
                if (const Bond* b = graph_.findBond(pressHit_.id)) {
                    activeStrokeWidthPt_ = b->customLineWidthPt.value_or(style_.lineWidthPt);
                    activeStrokePattern_ = (b->stereo == BondStereo::Dashed) ? StrokePattern::Dashed
                        : ((b->stereo == BondStereo::Wavy) ? StrokePattern::Wavy : StrokePattern::Solid);
                    emit strokeStateChanged();
                }
                break;
            case HitKind::Atom:      toggleInSet(overlay_.sel.atoms, pressHit_.id); break;
            case HitKind::Arrow:
                toggleInSet(overlay_.sel.arrows, pressHit_.id);
                if (const ReactionArrow* ar = graph_.findArrow(pressHit_.id)) {
                    activeStartTip_ = ar->startTip;
                    activeEndTip_ = ar->endTip;
                    activeStrokePattern_ = ar->pattern;
                    activeStrokeWidthPt_ = ar->customLineWidthPt.value_or(style_.lineWidthPt);
                    emit strokeStateChanged();
                }
                break;
            case HitKind::Curve:
                toggleInSet(overlay_.sel.curves, pressHit_.id);
                if (const PenCurve* cv = graph_.findCurve(pressHit_.id)) {
                    activeStartTip_ = cv->startTip;
                    activeEndTip_ = cv->endTip;
                    activeStrokePattern_ = cv->pattern;
                    activeStrokeWidthPt_ = cv->lineWidthPt;
                    emit strokeStateChanged();
                }
                break;
            case HitKind::BoxBorder: toggleInSet(overlay_.sel.boxes, pressHit_.id); break;
            case HitKind::Bracket:   toggleInSet(overlay_.sel.brackets, pressHit_.id); break;
            case HitKind::Caption:   toggleInSet(overlay_.sel.captions, pressHit_.id); break;
            case HitKind::Symbol:    toggleInSet(overlay_.sel.symbols, pressHit_.id); break;
            case HitKind::Orbital:   toggleInSet(overlay_.sel.orbitals, pressHit_.id); break;
            case HitKind::TlcPlate:
                if (pressHit_.subIndex == TlcHitSub::EluentHeader) {
                    if (const TlcPlateAnnotation* tp = graph_.findTlcPlate(pressHit_.id)) {
                        Vec2 anchor{tp->rect.center().x - 24.0f, tp->rect.minY - 10.0f};
                        emit requestInlineTlcLaneEditor(tp->id, TlcHitSub::EluentHeader, docToScreenPx(anchor), QString::fromStdString(tp->eluentText));
                    }
                } else if (pressHit_.subIndex >= TlcHitSub::LaneBase && pressHit_.subIndex < TlcHitSub::RfLabelBase) {
                    if (const TlcPlateAnnotation* tp = graph_.findTlcPlate(pressHit_.id)) {
                        int lanes = std::max(1, tp->numLanes);
                        int li = pressHit_.subIndex - TlcHitSub::LaneBase;
                        float xLane = tp->rect.minX + tp->rect.width() * (float(li) + 0.5f) / float(lanes);
                        QString cur = (li >= 0 && li < int(tp->laneCaptions.size())) ? QString::fromStdString(tp->laneCaptions[size_t(li)]) : QString();
                        emit requestInlineTlcLaneEditor(tp->id, li, docToScreenPx({xLane - 14.0f, tp->rect.maxY + 2.0f}), cur);
                    }
                } else if (pressHit_.subIndex >= TlcHitSub::RfLabelBase) {
                    if (const TlcPlateAnnotation* tp = graph_.findTlcPlate(pressHit_.id)) {
                        int lanes = std::max(1, tp->numLanes);
                        int si = pressHit_.subIndex - TlcHitSub::RfLabelBase;
                        if (si >= 0 && si < int(tp->spots.size())) {
                            const auto& sp = tp->spots[size_t(si)];
                            float yBase = tp->rect.minY + tp->rect.height() * tp->baselineRatio;
                            float yFront = tp->rect.minY + tp->rect.height() * tp->solventFrontRatio;
                            float xSpot = tp->rect.minX + tp->rect.width() * (float(std::clamp(sp.laneIndex, 0, lanes - 1)) + 0.5f) / float(lanes);
                            float ySpot = yBase - sp.rf * (yBase - yFront);
                            int dec = std::clamp(int(sp.rfDecimals), 2, 4);
                            emit requestInlineTlcLaneEditor(tp->id, pressHit_.subIndex, docToScreenPx({xSpot + sp.radiusPt + 2.0f, ySpot - 4.0f}), QString::number(sp.rf, 'f', dec));
                        }
                    }
                } else {
                    toggleInSet(overlay_.sel.tlcPlates, pressHit_.id);
                }
                break;
            case HitKind::StoichiometryTable:
                toggleInSet(overlay_.sel.stoichiometryTables, pressHit_.id);
                break;
            case HitKind::ImageBody:
                toggleInSet(overlay_.sel.images, pressHit_.id);
                break;
            default: break;
        }
        recomputeSelectionFrame();
        dragAction_ = DragAction::None;
        updateHoverState(docPt);
        emit sceneChanged();
        return;
    }

    if (dragAction_ == DragAction::DrawFreehandPen) {
        overlay_.hasPreviewCurve = false;
        auto simplified = simplifyPolylineRDP(rawFreehandPts_, 2.2f / std::max(0.4f, zoom_));
        if (simplified.size() >= 2 && distance(simplified.front(), simplified.back()) > 3.0f) {
            undo_.pushState(graph_);
            PenCurve cv = overlay_.previewCurve;
            cv.anchors = std::move(simplified);
            uint32_t cid = graph_.addCurve(cv);
            overlay_.sel.curves.insert(cid);
            spatial_.syncWithGraph(graph_);
            recomputeSelectionFrame();
        }
        rawFreehandPts_.clear();
    } else if (dragAction_ == DragAction::DrawAcyclicChainDrag) {
        overlay_.hasPreviewChain = false;
        if (overlay_.previewChainPts.size() >= 2) {
            undo_.pushState(graph_);
            auto ids = graph_.addAcyclicChain(dragSourceAtomId_, dragStartDocPt_, docPt, style_.fixedBondLengthPt);
            spatial_.syncWithGraph(graph_);
            emit statusMessageRequested(i18n::tr(language_, "已生成 C%1 正构烷烃碳链").arg(ids.size()));
        }
        overlay_.previewChainPts.clear();
    } else if (dragAction_ == DragAction::DrawOrbitalDrag) {
        overlay_.hasPreviewOrbital = false;
        undo_.pushState(graph_);
        graph_.addOrbital(overlay_.previewOrbital);
        spatial_.syncWithGraph(graph_);
    } else if (dragAction_ == DragAction::DrawTlcDrag) {
        overlay_.hasPreviewTlc = false;
        undo_.pushState(graph_);
        uint32_t newTlcId = graph_.addTlcPlate(overlay_.previewTlc);
        clearSelection();
        overlay_.sel.tlcPlates.insert(newTlcId);
        spatial_.syncWithGraph(graph_);
        recomputeSelectionFrame();
        emit statusMessageRequested(i18n::tr(language_, "已放置 TLC 薄层色谱板（板内单击添加斑点；点击空白处取消选中并退出 TLC 工具；双击硅胶板打开完整面板）"));
    } else if (dragAction_ == DragAction::DrawMassSlash) {
        overlay_.hasPreviewSlash = false;
        if (distance(overlay_.slashStartPt, docPt) > 4.0f) {
            undo_.pushState(graph_);
            std::string summary;
            if (graph_.applyMassFragmentationSlash(overlay_.slashStartPt, docPt, &summary)) {
                spatial_.syncWithGraph(graph_);
                emit statusMessageRequested(i18n::coreMessage(language_, summary));
            }
        }
    } else if (dragAction_ == DragAction::SproutOrDrawBond) {
        overlay_.hasRubberBandLine = false;
        if (QLineF(pressMousePx_, localPx).length() < kSproutAimMinScreenPx && graph_.neighborAtoms(dragSourceAtomId_).size() == 3) {
            graph_.sproutBond(dragSourceAtomId_, bondSubOrder_, style_.fixedBondLengthPt, bondSubStereo_,
                              sproutAimHint(graph_, dragSourceAtomId_, docPt, pixelsPerPt()));
        } else {
            uint32_t dstAtom = graph_.addOrMergeAtom(overlay_.rubberEndPt, style_.fixedBondLengthPt * 0.28f, 6);
            if (dstAtom != 0 && dstAtom != dragSourceAtomId_) {
                uint32_t bid = graph_.addBond(dragSourceAtomId_, dstAtom, bondSubOrder_, bondSubStereo_);
                if (Bond* b = graph_.findBondMutable(bid)) {
                    if (activeInkColor_.toHexRGB() != style_.defaultInkColor.toHexRGB()) b->customColor = activeInkColor_;
                    if (std::abs(activeStrokeWidthPt_ - style_.lineWidthPt) > 0.03f) b->customLineWidthPt = activeStrokeWidthPt_;
                }
            }
        }
        graph_.syncAttachedSymbols(style_.fontFamily, style_.fontSizePt, overlay_.autoFormulaSubscript, true);
        IoChemBridge::refreshAutoCIP(graph_, style_.fontSizePt);
        spatial_.syncWithGraph(graph_);
    } else if (dragAction_ == DragAction::CreateArrow) {
        overlay_.hasPreviewArrow = false;
        if (maxDragDistPx_ >= 4.0f && distance(overlay_.previewArrow.p0, overlay_.previewArrow.p3) > 4.0f) {
            undo_.pushState(graph_);
            ReactionArrow ar = overlay_.previewArrow;
            if (activeInkColor_.toHexRGB() != style_.defaultInkColor.toHexRGB()) ar.customColor = activeInkColor_;
            graph_.addArrow(ar);
            clearSelection();
            spatial_.syncWithGraph(graph_);
        }
    } else if (dragAction_ == DragAction::MoveArrowControlPoint ||
               dragAction_ == DragAction::ResizeCaptionCorner ||
               dragAction_ == DragAction::StretchCaptionEdge ||
               dragAction_ == DragAction::RotateCaption) {
        spatial_.syncWithGraph(graph_);
        recomputeSelectionFrame(true);
    } else if (dragAction_ == DragAction::CreateFrameBox) {
        overlay_.hasPreviewBox = false;
        if (overlay_.previewBox.rect.width() > 6.0f && overlay_.previewBox.rect.height() > 6.0f) {
            undo_.pushState(graph_);
            overlay_.sel.boxes.insert(graph_.addBox(overlay_.previewBox));
            spatial_.syncWithGraph(graph_);
            recomputeSelectionFrame();
        }
    } else if (dragAction_ == DragAction::CreateBracket) {
        overlay_.hasPreviewBracket = false;
        if (overlay_.previewBracket.rect.width() > 6.0f && overlay_.previewBracket.rect.height() > 6.0f) {
            undo_.pushState(graph_);
            overlay_.sel.brackets.insert(graph_.addBracket(overlay_.previewBracket));
            spatial_.syncWithGraph(graph_);
            recomputeSelectionFrame();
        }
    } else if (dragAction_ == DragAction::MoveSelection) {
        if (undoPushedForDrag_ && magneticSnapEnabled_ && !(mods & Qt::ShiftModifier) && overlay_.sel.atoms.size() == 1) {
            uint32_t movedId = *overlay_.sel.atoms.begin();
            if (const Atom* ma = graph_.findAtom(movedId)) {
                Atom movedCopy = *ma;
                std::unordered_set<uint32_t> ignore{movedId};
                auto snap = spatial_.computeMagneticSnap(graph_, movedCopy.pos, style_.fixedBondLengthPt * 0.22f, ignore);
                if (snap.snappedAtomId != 0 && snap.snappedAtomId != movedId) {
                    for (uint32_t bid : graph_.incidentBonds(movedId)) {
                        if (const Bond* b = graph_.findBond(bid)) {
                            Bond bc = *b;
                            uint32_t other = (bc.atomA == movedId) ? bc.atomB : bc.atomA;
                            if (other != snap.snappedAtomId) {
                                uint32_t newA = (bc.atomA == movedId) ? snap.snappedAtomId : other;
                                uint32_t newB = (bc.atomA == movedId) ? other : snap.snappedAtomId;
                                uint32_t nbid = graph_.addBond(newA, newB, bc.order, bc.stereo);
                                if (Bond* nb = graph_.findBondMutable(nbid)) {
                                    nb->doubleAlign = bc.doubleAlign;
                                    nb->customColor = bc.customColor;
                                    nb->customLineWidthPt = bc.customLineWidthPt;
                                    nb->highlightColor = bc.highlightColor;
                                }
                            }
                        }
                    }
                    if (Atom* dst = graph_.findAtomMutable(snap.snappedAtomId)) {
                        if (dst->atomicNumber == 6 && dst->customLabel.empty() &&
                            (movedCopy.atomicNumber != 6 || !movedCopy.customLabel.empty() ||
                             movedCopy.explicitHydrogens.has_value() || movedCopy.charge != 0 ||
                             movedCopy.radicalSpinCode != 0)) {
                            dst->atomicNumber = movedCopy.atomicNumber;
                            dst->isotope = movedCopy.isotope;
                            dst->customLabel = movedCopy.customLabel;
                            dst->charge = movedCopy.charge;
                            dst->radicalSpinCode = movedCopy.radicalSpinCode;
                            dst->customColor = movedCopy.customColor;
                            dst->explicitHydrogens = movedCopy.explicitHydrogens;
                        }
                    }
                    // Transfer any symbols attached or spatially bound to `movedId` onto `snap.snappedAtomId` before deletion
                    if (const Atom* dstConst = graph_.findAtom(snap.snappedAtomId)) {
                        const Vec2 dstPos = dstConst->pos;
                        std::vector<uint32_t> xferSyms;
                        for (const auto& s : graph_.symbols()) {
                            if (s.attachedAtomId == movedId ||
                                (s.attachedAtomId == 0 && graph_.resolveSymbolHostAtomId(s) == movedId)) {
                                xferSyms.push_back(s.id);
                            }
                        }
                        for (uint32_t sid : xferSyms) {
                            if (ChemSymbolAnnotation* ms = graph_.findSymbolMutable(sid)) {
                                ms->attachedAtomId = snap.snappedAtomId;
                                ms->pos = dstPos + ms->offsetFromAtom;
                            }
                        }
                    }
                    graph_.removeAtom(movedId);
                    overlay_.sel.atoms.clear();
                }
            }
        }
        IoChemBridge::refreshAutoCIP(graph_, style_.fontSizePt);
        spatial_.syncWithGraph(graph_);
        recomputeSelectionFrame(true);
    } else if (dragAction_ == DragAction::ResizeBoxCorner) {
        if (FrameBox* bx = graph_.findBoxMutable(dragTargetId_)) {
            if (bx->rect.minX > bx->rect.maxX) std::swap(bx->rect.minX, bx->rect.maxX);
            if (bx->rect.minY > bx->rect.maxY) std::swap(bx->rect.minY, bx->rect.maxY);
        }
        spatial_.syncWithGraph(graph_);
    } else if (dragAction_ == DragAction::ResizeImageCorner ||
               dragAction_ == DragAction::StretchImageEdge ||
               dragAction_ == DragAction::RotateImage) {
        if (CanvasImageAnnotation* im = graph_.findImageMutable(dragTargetId_)) {
            if (im->rect.minX > im->rect.maxX) std::swap(im->rect.minX, im->rect.maxX);
            if (im->rect.minY > im->rect.maxY) std::swap(im->rect.minY, im->rect.maxY);
        }
        spatial_.syncWithGraph(graph_);
        recomputeSelectionFrame();
    } else if (dragAction_ == DragAction::CropImageHandle ||
               dragAction_ == DragAction::MoveImageCropRect) {
        // Keep interactive crop overlay active until Enter / outside click / Esc!
    } else if (dragAction_ == DragAction::PanCanvas) {
        // Plain click on blank area while in Pan mode clears any active selection!
        if (button == Qt::LeftButton && hadSelectionOnPress_ && maxDragDistPx_ < 4.5f &&
            pressHit_.kind == HitKind::None && !(pressMods_ & Qt::ShiftModifier)) {
            clearSelection();
        }
    } else if (dragAction_ == DragAction::MarqueeStoichiometry) {
        overlay_.hasMarqueeBox = false;
        Rect2D box = overlay_.marqueeRectPt;
        bool validDrag = (box.width() >= 8.0f || box.height() >= 8.0f);
        dragAction_ = DragAction::None;
        updateHoverState(docPt);
        emit sceneChanged();
        if (validDrag) {
            emit requestGenerateStoichiometryFromRect(box);
        } else if (pressHit_.kind == HitKind::StoichiometryTable) {
            emit requestEditStoichiometryTableDialog(pressHit_.id);
        } else {
            emit statusMessageRequested(i18n::tr(language_, "请拖拽框选一个完整反应区域（包含箭头、反应物与产物）以自动生成投料表"));
        }
        return;
    } else if (dragAction_ == DragAction::MarqueeSelect) {
        overlay_.hasMarqueeBox = false;
        if (maxDragDistPx_ < 4.5f && !(pressMods_ & Qt::ShiftModifier)) {
            clearSelection();
            if (hadSelectionOnPress_) {
                setActiveTool(ActiveTool::PanCanvas);
            }
        }
    } else if (dragAction_ == DragAction::LassoSelect) {
        overlay_.hasLassoCurve = false;
        overlay_.lassoPointsPt.clear();
        if (maxDragDistPx_ < 4.5f && !(pressMods_ & Qt::ShiftModifier)) {
            clearSelection();
            if (hadSelectionOnPress_) {
                setActiveTool(ActiveTool::PanCanvas);
            }
        }
    } else {
        spatial_.syncWithGraph(graph_);
    }

    prevClickValid_ = (maxDragDistPx_ < 4.5f);
    prevClickPreMutHit_ = curPressPreMutHit_;
    prevClickUndoDepth_ = curPressPreMutUndoDepth_;
    prevClickDocPt_ = curPressDocPt_;
    dragAction_ = DragAction::None;
    updateHoverState(docPt);
    emit sceneChanged();
}

void ChemCanvasController::onMouseDoubleClicked(QPointF localPx, Qt::MouseButton button, Qt::KeyboardModifiers mods) {
    if (button != Qt::LeftButton) return;

    if (buildingMultiNodeSpline_) {
        commitPendingSplineCurve();
        suppressUntilMouseRelease_ = true;
        emit sceneChanged();
        return;
    }

    if (cropExitedOnCurrentPress_) {
        cropExitedOnCurrentPress_ = false;
        suppressUntilMouseRelease_ = true;
        return;
    }

    if (overlay_.imageCropActive) {
        dragAction_ = DragAction::None;
        suppressUntilMouseRelease_ = true;
        commitImageCrop();
        return;
    }

    // Cancel any transient press/lasso/marquee/preview state initiated by the 2nd press of the double-click!
    dragAction_ = DragAction::None;
    overlay_.hasMarqueeBox = false;
    overlay_.hasLassoCurve = false;
    overlay_.lassoPointsPt.clear();
    overlay_.hasRubberBandLine = false;
    overlay_.hasPreviewArrow = false;
    overlay_.hasPreviewBox = false;
    overlay_.hasPreviewBracket = false;
    overlay_.hasPreviewOrbital = false;
    overlay_.hasPreviewSlash = false;
    overlay_.hasPreviewChain = false;
    overlay_.hasPreviewTlc = false;
    suppressUntilMouseRelease_ = true;

    Vec2 docPt = screenToDocPt(localPx);
    float dblTolPt = std::clamp(12.5f / std::max(0.30f, zoom_), 6.0f, 18.0f);

    // If Click #1 of this double-click landed on/inside an existing graphic element (`BoxBorder`, `Bracket`,
    // `Arrow`, `Curve`, `Orbital`, `Symbol`) while a single-click creation tool (`DrawBond`, `PlaceSymbol`, `Eraser`, `DrawRing`)
    // was active, roll back BOTH Click #1 and Press #2 mutations so the graphic element is cleanly selected with 0 stray artifacts!
    auto isGraphicTarget = [](HitKind k) {
        return k == HitKind::BoxBorder || k == HitKind::Bracket || k == HitKind::Arrow ||
               k == HitKind::Curve || k == HitKind::Orbital || k == HitKind::Symbol;
    };
    if (prevClickValid_ && distance(docPt, prevClickDocPt_) < 8.0f && isGraphicTarget(prevClickPreMutHit_.kind)) {
        while (undo_.undoDepth() > prevClickUndoDepth_ && undo_.undo(graph_)) {}
        mutatedOnCurrentPress_ = false;
        undoPushedForDrag_ = false;
        prevClickValid_ = false;
        spatial_.invalidate();
        spatial_.syncWithGraph(graph_);
    } else {
        prevClickValid_ = false;
    }

    spatial_.syncWithGraph(graph_);
    HitResult hit = spatial_.hitTest(
        graph_, docPt, dblTolPt, 0, 0, 0, /*preferTextAndAnnotations=*/true, style_.lineWidthPt, 0, 14.0f, 0, false,
        style_.fontFamily, style_.fontSizePt, overlay_.autoFormulaSubscript);
    if (hit.kind == HitKind::None && pressHit_.kind != HitKind::None) {
        hit = pressHit_; // Tolerate slight touchpad 2nd-tap drift!
    }
    if (hit.kind == HitKind::None) {
        hit = spatial_.hitTestContainerInterior(graph_, docPt);
    }

    // If the 2nd press of a double-click mutated the scene (e.g. PlaceSymbol, Eraser, DrawRing, DrawBond),
    // cleanly roll back that 2nd-press mutation when selecting an existing element!
    if (mutatedOnCurrentPress_ && hit.kind != HitKind::None) {
        if (undo_.undo(graph_)) {
            mutatedOnCurrentPress_ = false;
            undoPushedForDrag_ = false;
            spatial_.invalidate();
            spatial_.syncWithGraph(graph_);
            HitResult reHit = spatial_.hitTest(
                graph_, docPt, dblTolPt, 0, 0, 0, /*preferTextAndAnnotations=*/true, style_.lineWidthPt, 0, 14.0f, 0, false,
                style_.fontFamily, style_.fontSizePt, overlay_.autoFormulaSubscript);
            if (reHit.kind == HitKind::None) reHit = spatial_.hitTestContainerInterior(graph_, docPt);
            if (reHit.kind != HitKind::None) hit = reHit;
        }
    }

    auto armDoubleClickHoldDrag = [&]() {
        if (!isSelectionOrPanTool()) {
            tool_ = ActiveTool::PanCanvas;
            emit toolStateChanged();
        }
        recomputeSelectionFrame();
        suppressUntilMouseRelease_ = false;
        doubleClickHoldActive_ = true;
        undoPushedForDrag_ = false;
        dragStartDocPt_ = docPt;
        dragPrevDocPt_ = docPt;
        dragAction_ = DragAction::MoveSelection;
        emit sceneChanged();
    };

    if (hit.kind == HitKind::TlcPlate) {
        if (TlcPlateAnnotation* tp = graph_.findTlcPlateMutable(hit.id)) {
            int lanes = std::max(1, tp->numLanes);
            if (hit.subIndex == TlcHitSub::EluentHeader) {
                Vec2 anchor{tp->rect.center().x - 24.0f, tp->rect.minY - 10.0f};
                emit requestInlineTlcLaneEditor(tp->id, TlcHitSub::EluentHeader, docToScreenPx(anchor), QString::fromStdString(tp->eluentText));
                return;
            }
            if (hit.subIndex >= TlcHitSub::LaneBase && hit.subIndex < TlcHitSub::RfLabelBase) {
                int li = hit.subIndex - TlcHitSub::LaneBase;
                float xLane = tp->rect.minX + tp->rect.width() * (float(li) + 0.5f) / float(lanes);
                QString cur = (li < int(tp->laneCaptions.size())) ? QString::fromStdString(tp->laneCaptions[size_t(li)]) : QString();
                emit requestInlineTlcLaneEditor(tp->id, li, docToScreenPx({xLane - 14.0f, tp->rect.maxY + 2.0f}), cur);
                return;
            }
            if (hit.subIndex >= TlcHitSub::RfLabelBase) {
                int si = hit.subIndex - TlcHitSub::RfLabelBase;
                if (si >= 0 && si < int(tp->spots.size())) {
                    const auto& sp = tp->spots[size_t(si)];
                    float yBase = tp->rect.minY + tp->rect.height() * tp->baselineRatio;
                    float yFront = tp->rect.minY + tp->rect.height() * tp->solventFrontRatio;
                    float xSpot = tp->rect.minX + tp->rect.width() * (float(std::clamp(sp.laneIndex, 0, lanes - 1)) + 0.5f) / float(lanes);
                    float ySpot = yBase - sp.rf * (yBase - yFront);
                    int dec = std::clamp(int(sp.rfDecimals), 2, 4);
                    emit requestInlineTlcLaneEditor(tp->id, hit.subIndex, docToScreenPx({xSpot + sp.radiusPt + 2.0f, ySpot - 4.0f}), QString::number(sp.rf, 'f', dec));
                    return;
                }
            }
            emit requestEditTlcPlateDialog(tp->id);
            return;
        }
    }

    if (hit.kind == HitKind::StoichiometryTable) {
        emit requestEditStoichiometryTableDialog(hit.id);
        return;
    }

    if (hit.kind == HitKind::ImageBody || hit.kind == HitKind::ImageCorner ||
        hit.kind == HitKind::ImageEdge || hit.kind == HitKind::ImageRotateHandle) {
        if (unpackEmbeddedCdxmlFromImage(hit.id)) {
            return;
        }
        if (!(mods & Qt::ShiftModifier)) clearSelection();
        overlay_.sel.images.insert(hit.id);
        emit statusMessageRequested(i18n::tr(language_, "已选中图片（拖动边角缩放，四边拉伸，顶部圆点旋转，右键裁剪或翻转）"));
        armDoubleClickHoldDrag();
        return;
    }

    // Universal Double-Click Selection on Graphic Borders/Boxes, Brackets, Arrows/Arcs, Curves, Orbitals & Symbols!
    if (hit.kind == HitKind::BoxBorder || hit.kind == HitKind::Bracket ||
        hit.kind == HitKind::Arrow || hit.kind == HitKind::Curve ||
        hit.kind == HitKind::Orbital || hit.kind == HitKind::Symbol ||
        hit.kind == HitKind::ArrowControlPoint || hit.kind == HitKind::BoxCorner ||
        hit.kind == HitKind::CurveAnchorPoint || hit.kind == HitKind::ArrowHeadSizeHandle) {
        if (!(mods & Qt::ShiftModifier)) clearSelection();
        if (hit.kind == HitKind::BoxBorder || hit.kind == HitKind::BoxCorner) overlay_.sel.boxes.insert(hit.id);
        else if (hit.kind == HitKind::Bracket) overlay_.sel.brackets.insert(hit.id);
        else if (hit.kind == HitKind::Arrow || hit.kind == HitKind::ArrowControlPoint ||
                 (hit.kind == HitKind::ArrowHeadSizeHandle && hit.subIndex < 4)) overlay_.sel.arrows.insert(hit.id);
        else if (hit.kind == HitKind::Curve || hit.kind == HitKind::CurveAnchorPoint ||
                 (hit.kind == HitKind::ArrowHeadSizeHandle && hit.subIndex >= 4)) overlay_.sel.curves.insert(hit.id);
        else if (hit.kind == HitKind::Orbital) overlay_.sel.orbitals.insert(hit.id);
        else if (hit.kind == HitKind::Symbol) overlay_.sel.symbols.insert(hit.id);
        emit statusMessageRequested(i18n::tr(language_, "已选中图形元素（按住直接拖动平移、拖拉控制柄缩放/旋转，点击空白区域取消选中）"));
        armDoubleClickHoldDrag();
        return;
    }

    if (hit.kind == HitKind::Caption) {
        if (tool_ == ActiveTool::AtomOrCaptionText || overlay_.sel.captions.count(hit.id) > 0) {
            if (const TextCaption* tc = graph_.findCaption(hit.id)) {
                emit requestInlineCaptionEditor(
                    tc->pos, docToScreenPx(tc->pos), tc->id,
                    QString::fromStdString(tc->text), CaptionOwnerKind::None, 0);
            }
        } else {
            if (!(mods & Qt::ShiftModifier)) clearSelection();
            overlay_.sel.captions.insert(hit.id);
            emit statusMessageRequested(i18n::tr(language_, "已选中文本框（顶部旋转柄可任意旋转文字框，再次双击或按 Enter 直接编辑内容）"));
            armDoubleClickHoldDrag();
        }
        return;
    }

    if (isSelectionOrPanTool() && (hit.kind == HitKind::Atom || hit.kind == HitKind::Bond)) {
        uint32_t seedAtom = hit.id;
        if (hit.kind == HitKind::Bond) {
            if (const Bond* b = graph_.findBond(hit.id)) seedAtom = b->atomA;
        }
        if (!(mods & Qt::ShiftModifier)) clearSelection();
        MoleculeComponent comp = graph_.connectedComponent(seedAtom);
        for (uint32_t aid : comp.atomIds) overlay_.sel.atoms.insert(aid);
        for (uint32_t bid : comp.bondIds) overlay_.sel.bonds.insert(bid);
        emit statusMessageRequested(i18n::tr(language_, "已选中完整分子片段（共 %1 个原子，可按住直接拖动，点击空白区域取消选中）").arg(comp.atomIds.size()));
        armDoubleClickHoldDrag();
        return;
    }

    if (hit.kind == HitKind::Atom) {
        if (const Atom* a = graph_.findAtom(hit.id)) {
            emit requestInlineAtomEditor(
                a->id, docToScreenPx(a->pos),
                QString::fromStdString(graph_.editableAtomInitialMarkup(a->id)));
        }
    }
}

// ============================================================================
// Touchpad 2-Finger Slide = Smooth 2D Page Panning!
// Touchpad 2-Finger Pinch (`onPinchZoomed`) or `Ctrl + Scroll` = Zoom at Cursor!
// ============================================================================
void ChemCanvasController::onWheelScrolled(QPointF localPx, QPoint pixelDelta, QPoint angleDelta, Qt::KeyboardModifiers mods) {
    if (pixelDelta.isNull() && angleDelta.isNull()) return;

    if (mods & Qt::ControlModifier) {
        float steps = (angleDelta.y() != 0) ? float(angleDelta.y()) : float(-pixelDelta.y() * 2.5f);
        if (std::abs(steps) > 0.01f) {
            setZoom(zoom_ * std::pow(1.0015f, steps), localPx);
        }
        return;
    }

    // Two-finger slide on touchpad OR unmodified wheel -> 100% smooth 2D Page Panning!
    float dxPx = 0.0f;
    float dyPx = 0.0f;
    if (!pixelDelta.isNull()) {
        dxPx = float(pixelDelta.x());
        dyPx = float(pixelDelta.y());
    } else {
        dxPx = float(angleDelta.x()) * 0.42f;
        dyPx = float(angleDelta.y()) * 0.42f;
    }

    if ((mods & Qt::ShiftModifier) && std::abs(dxPx) < 0.01f) {
        dxPx = dyPx;
        dyPx = 0.0f;
    }

    float ppp = std::max(0.05f, pixelsPerPt());
    fitToPage_ = false;
    camTopLeftPt_.x -= dxPx / ppp;
    camTopLeftPt_.y -= dyPx / ppp;
    emit viewTransformChanged();
    emit sceneChanged();
}

void ChemCanvasController::onPinchZoomed(QPointF localPx, float scaleDelta) {
    float factor = std::clamp(1.0f + scaleDelta, 0.5f, 2.0f);
    setZoom(zoom_ * factor, localPx);
}

// ============================================================================
// Keyboard shortcuts for the canvas
// KEY RULE: Hovering an atom/bond and pressing `1`/`2`/`3`/`w`/`h`/`d`/`a`...
// IMMEDIATELY inserts/mutates at that atom/bond WITHOUT switching `tool_`!
// ============================================================================
void ChemCanvasController::onKeyPressed(int key, QString text, Qt::KeyboardModifiers mods) {
    if (overlay_.imageCropActive && (key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_Escape)) {
        if (key == Qt::Key_Escape) {
            cancelImageCrop();
            emit statusMessageRequested(i18n::tr(language_, "已取消图片裁剪"));
        } else {
            commitImageCrop();
        }
        return;
    }
    if (buildingMultiNodeSpline_ && (key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_Escape)) {
        if (key == Qt::Key_Escape) {
            overlay_.hasPreviewCurve = false;
            overlay_.previewCurve = {};
            buildingMultiNodeSpline_ = false;
        } else {
            commitPendingSplineCurve();
        }
        emit sceneChanged();
        return;
    }

    // 1. Ctrl + Shift Shortcuts
    if ((mods & Qt::ControlModifier) && (mods & Qt::ShiftModifier)) {
        if (key == Qt::Key_C) { copySelectionAs(ClipboardCopyFormat::SvgVectorOnly); return; }
        if (key == Qt::Key_H) { flipSelectionHorizontal(); return; }
        if (key == Qt::Key_V) { flipSelectionVertical(); return; }
        if (key == Qt::Key_M) { alignSelectionVerticalMiddle(); return; }
        if (key == Qt::Key_K) { cleanUpStructure2D(); return; }
        if (key == Qt::Key_D) { cleanUpStructure3D(); return; }
        if (key == Qt::Key_E) { expandSelectedOrHoveredNicknames(); return; }
        if (key == Qt::Key_P) { tiltSelectionPerspective(); return; }
        if (key == Qt::Key_N) { newEmptyDocument(); return; }
        if (key == Qt::Key_Z) { performRedo(); return; }
    }

    // 1b. Ctrl + Alt + C -> Copy as SMILES!
    if ((mods & Qt::ControlModifier) && (mods & Qt::AltModifier) && key == Qt::Key_C) {
        copySelectionAs(ClipboardCopyFormat::Smiles);
        return;
    }

    // Re-probe fresh hover hit right at `lastCursorDocPt_` with generous hotkey snap radius so hotkeys ALWAYS catch nearby atoms/bonds!
    spatial_.syncWithGraph(graph_);
    HitResult hkHit = overlay_.hoverHit;
    if (hkHit.kind == HitKind::None) {
        hkHit = spatial_.hitTest(
            graph_, lastCursorDocPt_, std::clamp(13.5f / std::max(0.30f, zoom_), 6.0f, 18.0f),
            0, 0, 0, /*preferTextAndAnnotations=*/true);
    }

    // 2. Control-key shortcuts, including Ctrl+B and Ctrl+H to cycle solid and hashed bond styles.
    if (mods & Qt::ControlModifier) {
        if (key == Qt::Key_Z) { performUndo(); return; }
        if (key == Qt::Key_Y) { performRedo(); return; }
        if (key == Qt::Key_X) { cutSelectionToClipboard(); return; }
        if (key == Qt::Key_C) { copySelectionToClipboard(); return; }
        if (key == Qt::Key_D) { copySelectionAs(ClipboardCopyFormat::CdxmlSource); return; }
        if (key == Qt::Key_V) { pasteFromClipboard(); return; }
        if (key == Qt::Key_A) { selectAll(); return; }
        if (key == Qt::Key_N) {
            if (graph_.atoms().empty()) newEmptyDocument();
            else generateIupacCaptionsBelowSelection(nullptr, /*allowFallbackAllMolecules=*/false);
            return;
        }
        if (key == Qt::Key_1) { setBondSubMode(BondOrder::Single, BondStereo::Plain); return; }
        if (key == Qt::Key_B) {
            if (hkHit.kind == HitKind::Bond) {
                undo_.pushState(graph_);
                if (Bond* b = graph_.findBondMutable(hkHit.id)) {
                    b->order = BondOrder::Single;
                    if (b->stereo == BondStereo::SolidWedge) {
                        b->stereo = BondStereo::SolidWedgeRev;
                        emit statusMessageRequested(i18n::tr(language_, "楔形键已调转方向：实心锥形楔键（绝对构型朝前）"));
                    } else if (b->stereo == BondStereo::SolidWedgeRev) {
                        b->stereo = BondStereo::Bold;
                        emit statusMessageRequested(i18n::tr(language_, "已切换为：等宽粗直键（相对构型朝前）"));
                    } else if (b->stereo == BondStereo::Bold) {
                        b->stereo = BondStereo::Plain;
                        emit statusMessageRequested(i18n::tr(language_, "已恢复为普通单键"));
                    } else {
                        b->stereo = BondStereo::SolidWedge;
                        emit statusMessageRequested(i18n::tr(language_, "已设为：实心锥形楔键（绝对构型朝前，再按翻转/切换相对构型粗直键）"));
                    }
                }
                IoChemBridge::refreshAutoCIP(graph_, style_.fontSizePt);
                spatial_.syncWithGraph(graph_);
                emit sceneChanged();
                return;
            }
            if (!overlay_.sel.bonds.empty()) {
                bool allWedge = true, allWedgeRev = true, allBold = true;
                for (uint32_t bid : overlay_.sel.bonds) {
                    const Bond* b = graph_.findBond(bid);
                    if (!b || b->stereo != BondStereo::SolidWedge) allWedge = false;
                    if (!b || b->stereo != BondStereo::SolidWedgeRev) allWedgeRev = false;
                    if (!b || b->stereo != BondStereo::Bold) allBold = false;
                }
                BondStereo nextSt = allWedge ? BondStereo::SolidWedgeRev
                                  : (allWedgeRev ? BondStereo::Bold
                                  : (allBold ? BondStereo::Plain : BondStereo::SolidWedge));
                applyBondStyleToSelection(BondOrder::Single, nextSt);
                emit statusMessageRequested(nextSt == BondStereo::Bold
                    ? i18n::tr(language_, "已将选中键设为：等宽粗直键（相对构型朝前）")
                    : (nextSt == BondStereo::Plain ? i18n::tr(language_, "已恢复为普通单键") : i18n::tr(language_, "已将选中键设为：实心锥形楔键（绝对构型朝前）")));
                return;
            }
            if (hkHit.kind == HitKind::Atom) {
                undo_.pushState(graph_);
                graph_.sproutBond(hkHit.id, BondOrder::Single, style_.fixedBondLengthPt, BondStereo::SolidWedge, lastCursorDocPt_);
                IoChemBridge::refreshAutoCIP(graph_, style_.fontSizePt);
                spatial_.syncWithGraph(graph_);
                updateHoverState(lastCursorDocPt_);
                emit sceneChanged();
                return;
            }
            if (!overlay_.sel.atoms.empty() || !overlay_.sel.captions.empty()) {
                toggleSelectionBold();
                return;
            }
            BondStereo target = (tool_ == ActiveTool::DrawBond && bondSubStereo_ == BondStereo::SolidWedge)
                ? BondStereo::Bold
                : BondStereo::SolidWedge;
            setBondSubMode(BondOrder::Single, target);
            emit statusMessageRequested(target == BondStereo::SolidWedge
                ? i18n::tr(language_, "已切换至：实心锥形楔键工具（绝对构型朝前；再按 Ctrl+B 切换相对构型等宽粗直键）")
                : i18n::tr(language_, "已切换至：等宽粗直键工具（相对构型朝前；再按 Ctrl+B 切回绝对构型锥形楔键）"));
            return;
        }
        if (key == Qt::Key_H) {
            if (hkHit.kind == HitKind::Bond) {
                undo_.pushState(graph_);
                if (Bond* b = graph_.findBondMutable(hkHit.id)) {
                    b->order = BondOrder::Single;
                    if (b->stereo == BondStereo::HashedWedge) {
                        b->stereo = BondStereo::HashedWedgeRev;
                        emit statusMessageRequested(i18n::tr(language_, "虚楔键已调转方向：虚线锥形楔键（绝对构型朝后）"));
                    } else if (b->stereo == BondStereo::HashedWedgeRev) {
                        b->stereo = BondStereo::HashedParallel;
                        emit statusMessageRequested(i18n::tr(language_, "已切换为：等宽平行排线直键（相对构型朝后）"));
                    } else if (b->stereo == BondStereo::HashedParallel) {
                        b->stereo = BondStereo::Plain;
                        emit statusMessageRequested(i18n::tr(language_, "已恢复为普通单键"));
                    } else {
                        b->stereo = BondStereo::HashedWedge;
                        emit statusMessageRequested(i18n::tr(language_, "已设为：虚线锥形楔键（绝对构型朝后，再按翻转/切换相对构型平行排线直键）"));
                    }
                }
                IoChemBridge::refreshAutoCIP(graph_, style_.fontSizePt);
                spatial_.syncWithGraph(graph_);
                emit sceneChanged();
                return;
            }
            if (!overlay_.sel.bonds.empty()) {
                bool allHash = true, allHashRev = true, allPar = true;
                for (uint32_t bid : overlay_.sel.bonds) {
                    const Bond* b = graph_.findBond(bid);
                    if (!b || b->stereo != BondStereo::HashedWedge) allHash = false;
                    if (!b || b->stereo != BondStereo::HashedWedgeRev) allHashRev = false;
                    if (!b || b->stereo != BondStereo::HashedParallel) allPar = false;
                }
                BondStereo nextSt = allHash ? BondStereo::HashedWedgeRev
                                  : (allHashRev ? BondStereo::HashedParallel
                                  : (allPar ? BondStereo::Plain : BondStereo::HashedWedge));
                applyBondStyleToSelection(BondOrder::Single, nextSt);
                emit statusMessageRequested(nextSt == BondStereo::HashedParallel
                    ? i18n::tr(language_, "已将选中键设为：等宽平行排线直键（相对构型朝后）")
                    : (nextSt == BondStereo::Plain ? i18n::tr(language_, "已恢复为普通单键") : i18n::tr(language_, "已将选中键设为：虚线锥形楔键（绝对构型朝后）")));
                return;
            }
            if (hkHit.kind == HitKind::Atom) {
                undo_.pushState(graph_);
                graph_.sproutBond(hkHit.id, BondOrder::Single, style_.fixedBondLengthPt, BondStereo::HashedWedge, lastCursorDocPt_);
                IoChemBridge::refreshAutoCIP(graph_, style_.fontSizePt);
                spatial_.syncWithGraph(graph_);
                updateHoverState(lastCursorDocPt_);
                emit sceneChanged();
                return;
            }
            BondStereo target = (tool_ == ActiveTool::DrawBond && bondSubStereo_ == BondStereo::HashedWedge)
                ? BondStereo::HashedParallel
                : BondStereo::HashedWedge;
            setBondSubMode(BondOrder::Single, target);
            emit statusMessageRequested(target == BondStereo::HashedWedge
                ? i18n::tr(language_, "已切换至：虚线锥形楔键工具（绝对构型朝后；再按 Ctrl+H 切换相对构型等宽平行排线直键）")
                : i18n::tr(language_, "已切换至：等宽平行排线直键工具（相对构型朝后；再按 Ctrl+H 切回绝对构型虚线锥形楔键）"));
            return;
        }
        if (key == Qt::Key_I) { toggleSelectionItalic(); return; }
        if (key == Qt::Key_Right) { sproutReactionInDirection({1.0f, 0.0f}); return; }
        if (key == Qt::Key_Left)  { sproutReactionInDirection({-1.0f, 0.0f}); return; }
        if (key == Qt::Key_Down)  { sproutReactionInDirection({0.0f, 1.0f}); return; }
        if (key == Qt::Key_Up)    { sproutReactionInDirection({0.0f, -1.0f}); return; }
        if (key == Qt::Key_Equal || key == Qt::Key_Plus) { setZoom(zoom_ * 1.2f); return; }
        if (key == Qt::Key_Minus) { setZoom(zoom_ / 1.2f); return; }
    }

    // 3. Alt Shortcuts (Alt+K Aromatic Circle, Alt+D 3D Depth Shading, Alt+Arrows Chemical Hinge Rotation)
    if (mods & Qt::AltModifier) {
        if (key == Qt::Key_K) { toggleAromaticDisplay(); return; }
        if (key == Qt::Key_D) { togglePerspectiveDepthShading(); return; }
        if (!overlay_.sel.atoms.empty() &&
            (key == Qt::Key_Up || key == Qt::Key_Down || key == Qt::Key_Left || key == Qt::Key_Right)) {
            undo_.pushState(graph_);
            float deg = (key == Qt::Key_Up) ? -15.0f : ((key == Qt::Key_Down) ? 15.0f : ((key == Qt::Key_Left) ? -1.0f : 1.0f));
            ChemicalRotationPlan plan = graph_.computeChemicalRotationPlan(overlay_.sel.atoms);
            Vec2 piv = overlay_.customRotationPivotSet ? overlay_.rotationPivotPt : plan.pivotPt;
            std::vector<uint32_t> moving;
            if (overlay_.customRotationPivotSet) {
                for (uint32_t aid : overlay_.sel.atoms) {
                    if (const Atom* a = graph_.findAtom(aid); a && distance(a->pos, piv) > 0.5f) {
                        moving.push_back(aid);
                    }
                }
            } else {
                moving = plan.movingAtoms;
            }
            graph_.rotateAtoms(moving, piv, deg * kDegToRad);
            spatial_.syncWithGraph(graph_);
            recomputeSelectionFrame(true);
            emit sceneChanged();
            return;
        }
    }

    // 4. Arrow Keys Nudge ALL Selected Objects (1 pt normal, 10 pt with Shift)
    if (!overlay_.sel.empty() &&
        (key == Qt::Key_Up || key == Qt::Key_Down || key == Qt::Key_Left || key == Qt::Key_Right)) {
        undo_.pushState(graph_);
        float step = (mods & Qt::ShiftModifier) ? 10.0f : 1.0f;
        Vec2 d{0.0f, 0.0f};
        if (key == Qt::Key_Up) d.y = -step;
        else if (key == Qt::Key_Down) d.y = step;
        else if (key == Qt::Key_Left) d.x = -step;
        else if (key == Qt::Key_Right) d.x = step;
        graph_.translateSelection(overlay_.sel, d);
        overlay_.rotationPivotPt += d;
        spatial_.syncWithGraph(graph_);
        recomputeSelectionFrame(true);
        emit sceneChanged();
        return;
    }

    // 5. Tab / Shift+Tab Cycles Through Molecules
    if (key == Qt::Key_Tab || key == Qt::Key_Backtab) {
        auto comps = graph_.allConnectedComponents();
        if (!comps.empty()) {
            if (key == Qt::Key_Backtab || (mods & Qt::ShiftModifier)) {
                tabCycleIndex_ = (tabCycleIndex_ <= 0) ? int(comps.size() - 1) : (tabCycleIndex_ - 1);
            } else {
                tabCycleIndex_ = (tabCycleIndex_ + 1) % int(comps.size());
            }
            clearSelection();
            const auto& c = comps[size_t(tabCycleIndex_)];
            for (uint32_t aid : c.atomIds) overlay_.sel.atoms.insert(aid);
            for (uint32_t bid : c.bondIds) overlay_.sel.bonds.insert(bid);
            recomputeSelectionFrame();
            emit sceneChanged();
        }
        return;
    }

    if (key == Qt::Key_Delete || key == Qt::Key_Backspace) {
        deleteSelectionOrHovered();
        return;
    }
    if (key == Qt::Key_F2) {
        bringHoveredOrSelectedBondsToFront();
        return;
    }
    if (key == Qt::Key_F3) {
        sendHoveredOrSelectedBondsToBack();
        return;
    }
    if (key == Qt::Key_F5) {
        setZoom(1.0f);
        emit statusMessageRequested(i18n::tr(language_, "已恢复 100% 实际比例视图 (F5)"));
        return;
    }
    if (key == Qt::Key_F6) {
        emit requestFitPageInView();
        return;
    }
    if (key == Qt::Key_F7) {
        setShowValenceWarnings(!overlay_.showValenceWarnings);
        return;
    }
    if (key == Qt::Key_F9) {
        setSelectionScriptMode(TextScriptMode::Subscript);
        return;
    }
    if (key == Qt::Key_F10) {
        setSelectionScriptMode(TextScriptMode::Superscript);
        return;
    }
    if (key == Qt::Key_Escape) {
        if (dragAction_ == DragAction::MarqueeStoichiometry ||
            dragAction_ == DragAction::MarqueeSelect ||
            dragAction_ == DragAction::LassoSelect) {
            const bool restoreSelection = (dragAction_ == DragAction::MarqueeSelect ||
                                           dragAction_ == DragAction::LassoSelect);
            dragAction_ = DragAction::None;
            overlay_.hasMarqueeBox = false;
            overlay_.hasLassoCurve = false;
            overlay_.lassoPointsPt.clear();
            if (restoreSelection) {
                overlay_.sel = dragInitialSel_;
                recomputeSelectionFrame();
            }
            emit sceneChanged();
            return;
        }
        if (!overlay_.sel.empty()) clearSelection();
        else setActiveTool(ActiveTool::PanCanvas); // Esc on empty selection returns cleanly to Hand Pan!
        return;
    }

    // [Enter] opens selected stoichiometry table editor or hovered atom/caption inline editor!
    if (key == Qt::Key_Return || key == Qt::Key_Enter) {
        const bool singleTableSelected =
            overlay_.sel.stoichiometryTables.size() == 1 &&
            overlay_.sel.atoms.empty() && overlay_.sel.bonds.empty() &&
            overlay_.sel.arrows.empty() && overlay_.sel.curves.empty() &&
            overlay_.sel.boxes.empty() && overlay_.sel.brackets.empty() &&
            overlay_.sel.captions.empty() && overlay_.sel.symbols.empty() &&
            overlay_.sel.orbitals.empty() && overlay_.sel.tlcPlates.empty();
        if (singleTableSelected) {
            emit requestEditStoichiometryTableDialog(*overlay_.sel.stoichiometryTables.begin());
            return;
        }
        if (hkHit.kind == HitKind::Caption) {
            if (const TextCaption* tc = graph_.findCaption(hkHit.id)) {
                emit requestInlineCaptionEditor(
                    tc->pos, docToScreenPx(tc->pos), tc->id,
                    QString::fromStdString(tc->text), CaptionOwnerKind::None, 0);
            }
        } else if (hkHit.kind == HitKind::Atom) {
            if (const Atom* a = graph_.findAtom(hkHit.id)) {
                emit requestInlineAtomEditor(
                    a->id, docToScreenPx(a->pos),
                    QString::fromStdString(graph_.editableAtomInitialMarkup(a->id)));
            }
        } else if (hkHit.kind == HitKind::TlcPlate) {
            emit requestEditTlcPlateDialog(hkHit.id);
        } else if (hkHit.kind == HitKind::StoichiometryTable) {
            emit requestEditStoichiometryTableDialog(hkHit.id);
        }
        return;
    }

    // Formal Charge '+' / '-' on hovered or selected Atom(s)
    if (text == "+" || text == "-") {
        if (hkHit.kind == HitKind::Atom || !overlay_.sel.atoms.empty()) {
            undo_.pushState(graph_);
            const int delta = (text == "+") ? 1 : -1;
            auto adjustAtomChargeCleanly = [&](uint32_t aid) {
                const Atom* aPre = graph_.findAtom(aid);
                if (!aPre) return;
                if (aPre->atomicNumber != 6 && aPre->explicitHydrogens.has_value()) {
                    const int savedExp = int(*aPre->explicitHydrogens);
                    if (Atom* mutA = graph_.findAtomMutable(aid)) {
                        mutA->explicitHydrogens.reset();
                        graph_.bumpRevision();
                        if (graph_.implicitHydrogens(aid) != savedExp) {
                            mutA->explicitHydrogens = static_cast<int8_t>(savedExp);
                            graph_.bumpRevision();
                        }
                    }
                }
                const int targetQ = std::clamp(graph_.effectiveAtomCharge(aid) + delta, -4, 4);
                // Snapshot pre-removal hosts & non-pure-charge symbol contribution (e.g. RadicalCation) BEFORE deleting
                // pure charge symbols so neighboring floating symbols never jump onto `aid` mid-adjustment!
                std::vector<uint32_t> pureChargeSyms;
                std::vector<std::pair<uint32_t, uint32_t>> neighborFloatingLocks;
                int remSymQ = 0;
                for (const auto& s : graph_.symbols()) {
                    const uint32_t hid = (s.attachedAtomId != 0) ? s.attachedAtomId : graph_.resolveSymbolHostAtomId(s);
                    if (hid == aid) {
                        if (s.kind == ChemSymbolKind::PlusCircle || s.kind == ChemSymbolKind::MinusCircle) {
                            pureChargeSyms.push_back(s.id);
                        } else {
                            remSymQ += chemSymbolFormalChargeDelta(s.kind);
                        }
                    } else if (hid != 0 && s.attachedAtomId == 0) {
                        neighborFloatingLocks.emplace_back(s.id, hid);
                    }
                }
                for (const auto& [nsid, nhid] : neighborFloatingLocks) {
                    const Atom* nha = graph_.findAtom(nhid);
                    ChemSymbolAnnotation* nms = graph_.findSymbolMutable(nsid);
                    if (nha && nms) {
                        nms->attachedAtomId = nhid;
                        nms->offsetFromAtom = nms->pos - nha->pos;
                    }
                }
                for (uint32_t sid : pureChargeSyms) {
                    graph_.removeSymbol(sid);
                }
                if (Atom* a = graph_.findAtomMutable(aid)) {
                    a->charge = static_cast<int8_t>(std::clamp(targetQ - remSymQ, -4, 4));
                }
            };
            if (hkHit.kind == HitKind::Atom) {
                adjustAtomChargeCleanly(hkHit.id);
            } else {
                for (uint32_t aid : overlay_.sel.atoms) {
                    adjustAtomChargeCleanly(aid);
                }
            }
            IoChemBridge::refreshAutoCIP(graph_, style_.fontSizePt);
            spatial_.syncWithGraph(graph_);
            emit sceneChanged();
            return;
        }
        setZoom((text == "+") ? zoom_ * 1.15f : zoom_ / 1.15f);
        return;
    }
    if (text == "=") { setZoom(zoom_ * 1.15f); return; }

    const bool shiftHeld = (mods & Qt::ShiftModifier);
    const QString lower = text.toLower();

    // ========================================================================
    // Atom shortcuts change the element or group label without switching tools.
    // ========================================================================
    if (hkHit.kind == HitKind::Atom || (!overlay_.sel.atoms.empty() && hkHit.kind == HitKind::None)) {
        auto applyLabelOrElem = [&](uint8_t elemZ, const std::string& customNickname, uint8_t iso = 0) {
            undo_.pushState(graph_);
            auto mutateOne = [&](uint32_t aid) {
                if (Atom* a = graph_.findAtomMutable(aid)) {
                    a->atomicNumber = elemZ;
                    a->isotope = iso;
                    a->explicitHydrogens.reset();
                    a->customLabel = customNickname;
                }
            };
            if (hkHit.kind == HitKind::Atom) mutateOne(hkHit.id);
            else for (uint32_t aid : overlay_.sel.atoms) mutateOne(aid);
            IoChemBridge::refreshAutoCIP(graph_, style_.fontSizePt);
            spatial_.syncWithGraph(graph_);
            emit sceneChanged();
        };

        if (text == "@") { applyLabelOrElem(1, "", 2); return; } // Deuterium (D)!
        if (shiftHeld) {
            if (lower == "k" && hkHit.kind == HitKind::Atom) {
                // Shift+K attaches a tert-butyl group to the hovered atom.
                undo_.pushState(graph_);
                uint32_t quatC = graph_.sproutBond(hkHit.id, BondOrder::Single, style_.fixedBondLengthPt, BondStereo::Plain, lastCursorDocPt_);
                if (quatC != 0) {
                    const Atom* a0 = graph_.findAtom(hkHit.id);
                    const Atom* a1 = graph_.findAtom(quatC);
                    if (a0 && a1) {
                        Vec2 axis = (a1->pos - a0->pos).normalized();
                        float baseAng = std::atan2(axis.y, axis.x);
                        for (float deg : {-60.0f, 0.0f, 60.0f}) {
                            float ang = baseAng + deg * kDegToRad;
                            uint32_t me = graph_.addAtom(a1->pos + Vec2{std::cos(ang), std::sin(ang)} * style_.fixedBondLengthPt, 6);
                            graph_.addBond(quatC, me, BondOrder::Single);
                        }
                    }
                }
                IoChemBridge::refreshAutoCIP(graph_, style_.fontSizePt);
                spatial_.syncWithGraph(graph_);
                updateHoverState(lastCursorDocPt_);
                emit sceneChanged();
                return;
            }
            if (lower == "f") { applyLabelOrElem(6, "CF3"); return; }
            if (lower == "p") { applyLabelOrElem(6, "Ph"); return; }
            if (lower == "a") { applyLabelOrElem(6, "Ac"); return; }
            if (lower == "b") { applyLabelOrElem(5, ""); return; }
            if (lower == "s") { applyLabelOrElem(14, ""); return; }
            if (lower == "n") { applyLabelOrElem(7, "NO2"); return; }
            if (lower == "c") { applyLabelOrElem(17, ""); return; }
            if (lower == "e") { applyLabelOrElem(6, "CO2Me"); return; }
            if (lower == "z") { applyLabelOrElem(7, "N3"); return; }
            if (lower == "m") { applyLabelOrElem(12, "MgBr"); return; }
            if (lower == "l") { applyLabelOrElem(3, ""); return; }
            if (lower == "o") { applyLabelOrElem(8, "OMe"); return; }
            if (lower == "q") { applyLabelOrElem(6, "Fmoc"); return; }
            if (lower == "h") { applyLabelOrElem(6, "Cbz"); return; }
            if (lower == "y") { applyLabelOrElem(6, "Boc"); return; }
        } else {
            if (lower == "h" || lower == "u") { applyLabelOrElem(1, ""); return; } // Explicit hydrogen.
            if (lower == "d") { applyLabelOrElem(1, "", 2); return; }              // Deuterium (hydrogen-2).
            if (lower == "m") { applyLabelOrElem(6, "Me"); return; }
            if (lower == "e") { applyLabelOrElem(6, "Et"); return; }
            if (lower == "c") { applyLabelOrElem(6, ""); return; }
            if (lower == "n" || lower == "w") { applyLabelOrElem(7, ""); return; } // Nitrogen.
            if (lower == "o" || lower == "q") { applyLabelOrElem(8, ""); return; } // Oxygen.
            if (lower == "s") { applyLabelOrElem(16, ""); return; }
            if (lower == "p") { applyLabelOrElem(15, ""); return; }
            if (lower == "f") { applyLabelOrElem(9, ""); return; }
            if (lower == "l") { applyLabelOrElem(17, ""); return; }
            if (lower == "b") { applyLabelOrElem(35, ""); return; }
            if (lower == "i") { applyLabelOrElem(53, ""); return; }
            if (lower == "k") { applyLabelOrElem(19, ""); return; }
            if (lower == "r") { applyLabelOrElem(6, "R"); return; }
            if (lower == "x") { applyLabelOrElem(6, "X"); return; }
        }

        // At an atom, 4 adds a solid wedge and 5 adds a hashed wedge.
        if (!shiftHeld && (lower == "4" || lower == "5") && hkHit.kind == HitKind::Atom) {
            undo_.pushState(graph_);
            graph_.sproutBond(hkHit.id, BondOrder::Single, style_.fixedBondLengthPt,
                              (lower == "4") ? BondStereo::SolidWedge : BondStereo::HashedWedge,
                              lastCursorDocPt_);
            IoChemBridge::refreshAutoCIP(graph_, style_.fontSizePt);
            spatial_.syncWithGraph(graph_);
            updateHoverState(lastCursorDocPt_);
            emit sceneChanged();
            return;
        }

        if (!shiftHeld && lower == "9" && hkHit.kind == HitKind::Atom) {
            undo_.pushState(graph_);
            graph_.sproutBond(hkHit.id, BondOrder::Single, style_.fixedBondLengthPt);
            graph_.sproutBond(hkHit.id, BondOrder::Single, style_.fixedBondLengthPt);
            spatial_.syncWithGraph(graph_);
            updateHoverState(lastCursorDocPt_);
            emit sceneChanged();
            return;
        }
    }

    // 'g' shades any ring under cursor without changing active tool!
    if (!shiftHeld && lower == "g") {
        auto ring = graph_.findSmallestRingContainingPoint(lastCursorDocPt_);
        if (!ring.empty()) {
            undo_.pushState(graph_);
            graph_.setOrUpdateRingFill(ring, activeRingColor_, activeRingStyle_);
            emit sceneChanged();
            return;
        }
    }

    // Bond-specific modifiers when hovering a Bond (c/l/r alignment, b bold, Shift+H hashed parallel, Shift+W hollow wedge, f bring to front, 9/0 chair)
    if (hkHit.kind == HitKind::Bond) {
        uint32_t bid = hkHit.id;
        if (!shiftHeld && lower == "f") {
            bringBondToFront(bid);
            return;
        }
        if (shiftHeld && lower == "f") {
            sendHoveredOrSelectedBondsToBack();
            return;
        }
        if (!shiftHeld && (lower == "c" || lower == "l" || lower == "r")) {
            if (const Bond* cb = graph_.findBond(bid); cb && cb->order == BondOrder::Double) {
                undo_.pushState(graph_);
                if (Bond* b = graph_.findBondMutable(bid)) {
                    b->doubleAlign = (lower == "c") ? DoubleBondAlign::Centered
                        : ((lower == "l") ? DoubleBondAlign::Left : DoubleBondAlign::Right);
                }
                emit sceneChanged();
                return;
            }
        }
        if (!shiftHeld && lower == "b") {
            undo_.pushState(graph_);
            if (Bond* b = graph_.findBondMutable(bid)) {
                b->order = BondOrder::Single;
                b->stereo = (b->stereo == BondStereo::Bold) ? BondStereo::Plain : BondStereo::Bold;
            }
            IoChemBridge::refreshAutoCIP(graph_, style_.fontSizePt);
            spatial_.syncWithGraph(graph_);
            emit sceneChanged();
            return;
        }
        if (shiftHeld && lower == "h") {
            undo_.pushState(graph_);
            if (Bond* b = graph_.findBondMutable(bid)) {
                b->order = BondOrder::Single;
                b->stereo = (b->stereo == BondStereo::HashedParallel) ? BondStereo::Plain : BondStereo::HashedParallel;
            }
            IoChemBridge::refreshAutoCIP(graph_, style_.fontSizePt);
            spatial_.syncWithGraph(graph_);
            emit sceneChanged();
            return;
        }
        if (shiftHeld && lower == "w") {
            undo_.pushState(graph_);
            if (Bond* b = graph_.findBondMutable(bid)) {
                b->order = BondOrder::Single;
                b->stereo = (b->stereo == BondStereo::HollowWedge) ? BondStereo::HollowWedgeRev
                          : ((b->stereo == BondStereo::HollowWedgeRev) ? BondStereo::Plain : BondStereo::HollowWedge);
            }
            IoChemBridge::refreshAutoCIP(graph_, style_.fontSizePt);
            spatial_.syncWithGraph(graph_);
            emit sceneChanged();
            return;
        }
        if (!shiftHeld && (lower == "9" || lower == "0")) {
            undo_.pushState(graph_);
            if (const Bond* b = graph_.findBond(bid)) {
                const Atom* a0 = graph_.findAtom(b->atomA);
                const Atom* a1 = graph_.findAtom(b->atomB);
                if (a0 && a1) {
                    graph_.addChairCyclohexane((a0->pos + a1->pos) * 0.5f + Vec2{0.0f, -18.0f}, lower == "0", style_.fixedBondLengthPt);
                }
            }
            spatial_.syncWithGraph(graph_);
            emit sceneChanged();
            return;
        }
    }

    // ========================================================================
    // Bond Insertion & Mutation Hotkeys: 1, 2, 3, d, Shift+D, w, h, y/~
    // STRICTLY PRESERVES `tool_` when hovering an atom, hovering a bond, or on selected atom/bonds!
    // ========================================================================
    auto handleBondHotkey = [&](BondOrder ord, BondStereo st) {
        if (hkHit.kind == HitKind::Atom) {
            undo_.pushState(graph_);
            graph_.sproutBond(hkHit.id, ord, style_.fixedBondLengthPt, st, lastCursorDocPt_);
            IoChemBridge::refreshAutoCIP(graph_, style_.fontSizePt);
            spatial_.syncWithGraph(graph_);
            updateHoverState(lastCursorDocPt_); // Keep active tool 100% unchanged!
            emit sceneChanged();
            return;
        }
        if (hkHit.kind == HitKind::Bond) {
            const Bond* curB = graph_.findBond(hkHit.id);
            if (!curB) return;
            // Idempotent Single / Triple bond hotkey check: skip pushing spurious Undo if already in target state!
            if (st == BondStereo::Plain && ord != BondOrder::Double &&
                curB->order == ord && curB->stereo == BondStereo::Plain) {
                return;
            }
            undo_.pushState(graph_);
            if (Bond* b = graph_.findBondMutable(hkHit.id)) {
                if (st == BondStereo::Dashed) {
                    if (b->stereo == BondStereo::Dashed) b->stereo = BondStereo::PartialDouble;
                    else if (b->stereo == BondStereo::PartialDouble) b->stereo = BondStereo::Plain;
                    else { b->order = BondOrder::Single; b->stereo = BondStereo::Dashed; }
                } else if (st == BondStereo::PartialDouble) {
                    b->order = BondOrder::Single;
                    b->stereo = (b->stereo == BondStereo::PartialDouble) ? BondStereo::Plain : BondStereo::PartialDouble;
                } else if (st == BondStereo::SolidWedge) {
                    b->order = BondOrder::Single;
                    b->stereo = (b->stereo == BondStereo::SolidWedge) ? BondStereo::SolidWedgeRev : BondStereo::SolidWedge;
                } else if (st == BondStereo::HashedWedge) {
                    b->order = BondOrder::Single;
                    b->stereo = (b->stereo == BondStereo::HashedWedge) ? BondStereo::HashedWedgeRev : BondStereo::HashedWedge;
                } else if (ord == BondOrder::Double && b->order == BondOrder::Double && b->stereo == BondStereo::Plain) {
                    if (b->doubleAlign == DoubleBondAlign::Auto) b->doubleAlign = DoubleBondAlign::Left;
                    else if (b->doubleAlign == DoubleBondAlign::Left) b->doubleAlign = DoubleBondAlign::Right;
                    else if (b->doubleAlign == DoubleBondAlign::Right) b->doubleAlign = DoubleBondAlign::Centered;
                    else b->doubleAlign = DoubleBondAlign::Auto;
                } else {
                    b->stereo = stereoForOrderChange(*b, ord, st);
                    b->order = ord;
                }
            }
            IoChemBridge::refreshAutoCIP(graph_, style_.fontSizePt);
            spatial_.syncWithGraph(graph_);
            emit sceneChanged();
            return;
        }
        if (overlay_.sel.atoms.size() == 1 && overlay_.sel.bonds.empty()) {
            uint32_t curAtom = *overlay_.sel.atoms.begin();
            undo_.pushState(graph_);
            uint32_t nextAtom = graph_.sproutBond(curAtom, ord, style_.fixedBondLengthPt, st);
            overlay_.sel.atoms.clear();
            if (nextAtom != 0) overlay_.sel.atoms.insert(nextAtom);
            IoChemBridge::refreshAutoCIP(graph_, style_.fontSizePt);
            spatial_.syncWithGraph(graph_);
            emit sceneChanged();
            return;
        }
        if (!overlay_.sel.bonds.empty()) {
            applyBondStyleToSelection(ord, st);
            return;
        }
        // Even on empty canvas, plant a new bond at cursor WITHOUT changing active tool!
        undo_.pushState(graph_);
        uint32_t a0 = graph_.addAtom(lastCursorDocPt_, 6);
        graph_.sproutBond(a0, ord, style_.fixedBondLengthPt, st);
        spatial_.syncWithGraph(graph_);
        updateHoverState(lastCursorDocPt_);
        emit sceneChanged();
    };

    if (!shiftHeld && lower == "1") { handleBondHotkey(BondOrder::Single, BondStereo::Plain); return; }
    if (!shiftHeld && lower == "2") { handleBondHotkey(BondOrder::Double, BondStereo::Plain); return; }
    if (!shiftHeld && lower == "3") { handleBondHotkey(BondOrder::Triple, BondStereo::Plain); return; }
    if (shiftHeld && lower == "d")  { handleBondHotkey(BondOrder::Single, BondStereo::PartialDouble); return; }
    if (!shiftHeld && lower == "d") { handleBondHotkey(BondOrder::Single, BondStereo::Dashed); return; }
    if (!shiftHeld && lower == "w") { handleBondHotkey(BondOrder::Single, BondStereo::SolidWedge); return; }
    if (!shiftHeld && lower == "h") { handleBondHotkey(BondOrder::Single, BondStereo::HashedWedge); return; }
    if (text == "~" || text == "`" || (!shiftHeld && lower == "y")) {
        handleBondHotkey(BondOrder::Single, BondStereo::Wavy);
        return;
    }

    // Ring Hotkeys: a (Benzene), z (Cyclopentadiene), 4, 5, 6, 7, 8 — also preserve active tool!
    if (!shiftHeld && (lower == "a" || lower == "z" || lower == "4" || lower == "5" || lower == "6" || lower == "7" || lower == "8")) {
        bool arom = (lower == "a" || lower == "z");
        int rSize = (lower == "a") ? 6 : ((lower == "z") ? 5 : lower.toInt());
        undo_.pushState(graph_);
        if (hkHit.kind == HitKind::Bond) {
            graph_.fuseRingOnBond(hkHit.id, rSize, arom);
        } else if (hkHit.kind == HitKind::Atom) {
            graph_.sproutRingFromAtom(hkHit.id, rSize, arom, style_.fixedBondLengthPt);
        } else {
            graph_.addStandaloneRing(lastCursorDocPt_, rSize, arom, style_.fixedBondLengthPt);
        }
        spatial_.syncWithGraph(graph_);
        updateHoverState(lastCursorDocPt_);
        emit sceneChanged();
        return;
    }

    // Explicit Tool-Switching Hotkeys on Empty Space
    if (!shiftHeld && lower == "v") setActiveTool(ActiveTool::SelectLasso);
    else if (!shiftHeld && lower == "m") setActiveTool(ActiveTool::SelectMarquee);
    else if (!shiftHeld && lower == "x") setBondSubMode(BondOrder::Single, BondStereo::Plain);
    else if (shiftHeld && lower == "x") setActiveTool(ActiveTool::DrawAcyclicChain);
    else if (!shiftHeld && lower == "e") setActiveTool(ActiveTool::DrawArrow);
    else if (!shiftHeld && lower == "p") setActiveTool(ActiveTool::PenFreehand);
    else if (!shiftHeld && lower == "t") setActiveTool(ActiveTool::AtomOrCaptionText);
    else if (shiftHeld && lower == "t") setBracketSuperscriptMode("‡", "");
}

} // namespace xdc
