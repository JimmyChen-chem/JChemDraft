// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "CdxmlCompat.hpp"
#include "SpatialIndex.hpp"

#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>

#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace xdc {
namespace {

ColorRGBA blendOverWhiteCdxml(ColorRGBA c) {
    const float a = std::clamp(c.a, 0.0f, 1.0f);
    return {1.0f - a + c.r * a, 1.0f - a + c.g * a, 1.0f - a + c.b * a, 1.0f};
}

QJsonArray rgbaToJson(ColorRGBA c) {
    return QJsonArray{double(c.r), double(c.g), double(c.b), double(c.a)};
}

bool jsonToRgba(const QJsonValue& v, ColorRGBA& out) {
    if (!v.isArray()) return false;
    QJsonArray a = v.toArray();
    if (a.size() < 4) return false;
    out = {float(a[0].toDouble()), float(a[1].toDouble()), float(a[2].toDouble()), float(a[3].toDouble())};
    return true;
}

QJsonArray rectToJson(const Rect2D& r) {
    return QJsonArray{double(r.minX), double(r.minY), double(r.maxX), double(r.maxY)};
}

bool jsonToRect(const QJsonValue& v, Rect2D& out) {
    if (!v.isArray()) return false;
    QJsonArray a = v.toArray();
    if (a.size() < 4) return false;
    for (int i = 0; i < 4; ++i) {
        if (!a[i].isDouble()) return false;
        if (!std::isfinite(a[i].toDouble())) return false;
    }
    out = {float(a[0].toDouble()), float(a[1].toDouble()), float(a[2].toDouble()), float(a[3].toDouble())};
    return true;
}

void writeOptDouble(QJsonObject& obj, const char* key, const std::optional<double>& val) {
    if (val && std::isfinite(*val)) obj.insert(QLatin1String(key), *val);
}

std::optional<double> readOptDouble(const QJsonObject& obj, const char* key) {
    auto it = obj.constFind(QLatin1String(key));
    if (it == obj.constEnd() || !it->isDouble()) return std::nullopt;
    double d = it->toDouble(std::numeric_limits<double>::quiet_NaN());
    if (!std::isfinite(d)) return std::nullopt;
    return d;
}

QString encodeStoichTableJson(const StoichiometryTableAnnotation& st,
                              const Rect2D& groupBox,
                              const std::unordered_map<uint32_t, uint32_t>& atomToXmlId,
                              const std::unordered_map<uint32_t, uint32_t>& arrowToXmlId,
                              const std::unordered_map<uint32_t, uint32_t>& curveToXmlId,
                              const std::unordered_map<uint32_t, uint32_t>& captionToXmlId,
                              const std::vector<uint32_t>& fallbackLineXmlIds,
                              const std::vector<uint32_t>& fallbackTextXmlIds) {
    QJsonObject root;
    root.insert("v", 1);
    root.insert("rect", rectToJson(st.rect));
    root.insert("groupBox", rectToJson(groupBox));
    if (!fallbackLineXmlIds.empty()) {
        QJsonArray fl;
        for (uint32_t id : fallbackLineXmlIds) fl.append(qint64(id));
        root.insert("fbLines", fl);
    }
    if (!fallbackTextXmlIds.empty()) {
        QJsonArray ft;
        for (uint32_t id : fallbackTextXmlIds) ft.append(qint64(id));
        root.insert("fbTexts", ft);
    }
    root.insert("fontFamily", QString::fromStdString(st.fontFamily));
    root.insert("fontSizePt", double(st.fontSizePt));
    root.insert("borderWidthPt", double(st.borderWidthPt));
    root.insert("borderRgba", rgbaToJson(st.borderColor));
    root.insert("textRgba", rgbaToJson(st.textColor));
    root.insert("showAbbrevTags", st.showAbbrevTags);
    if (!st.experimentNumber.empty()) root.insert("expNo", QString::fromStdString(st.experimentNumber));
    if (!st.dateText.empty()) root.insert("date", QString::fromStdString(st.dateText));
    if (st.sourceArrowId != 0) {
        uint32_t mappedSrc = 0;
        if (st.sourceArrowKind == ReactionArrowSourceKind::PenCurve) {
            auto it = curveToXmlId.find(st.sourceArrowId);
            if (it != curveToXmlId.end()) mappedSrc = it->second;
        } else if (st.sourceArrowKind == ReactionArrowSourceKind::TextCaption) {
            auto it = captionToXmlId.find(st.sourceArrowId);
            if (it != captionToXmlId.end()) mappedSrc = it->second;
        } else {
            auto it = arrowToXmlId.find(st.sourceArrowId);
            if (it != arrowToXmlId.end()) mappedSrc = it->second;
        }
        if (mappedSrc != 0) {
            root.insert("srcArrow", qint64(mappedSrc));
            root.insert("srcArrowKind", int(st.sourceArrowKind));
        }
    }
    root.insert("basisAnchor", int(st.basisAnchor));
    writeOptDouble(root, "anchorVal", st.anchorQuantityValue);
    root.insert("basisMoles", st.limitingBasisMoles);

    QJsonArray rArr;
    for (const auto& r : st.reactants) {
        QJsonObject ro;
        ro.insert("lbl", QString::fromStdString(r.label));
        ro.insert("fm", QString::fromStdString(r.formula));
        if (!r.resolvedFullName.empty()) ro.insert("fn", QString::fromStdString(r.resolvedFullName));
        if (!r.sourceAbbrev.empty()) ro.insert("ab", QString::fromStdString(r.sourceAbbrev));
        if (r.fromCondition) ro.insert("cond", true);
        if (r.fromAbbreviation) ro.insert("fromAb", true);
        if (r.wasAmbiguous) ro.insert("ambig", true);
        if (r.unresolved) ro.insert("unres", true);
        if (!r.sourceAtomIds.empty()) {
            QJsonArray aids;
            for (uint32_t aid : r.sourceAtomIds) {
                auto it = atomToXmlId.find(aid);
                if (it != atomToXmlId.end()) aids.append(qint64(it->second));
            }
            if (!aids.isEmpty()) ro.insert("atoms", aids);
        }
        ro.insert("mw", r.mw);
        ro.insert("lim", r.isLimiting);
        ro.insert("eq", r.equivalents);
        ro.insert("showEq", r.showEquivalents);
        writeOptDouble(ro, "wt", r.weightPercent);
        writeOptDouble(ro, "M", r.molarityM);
        writeOptDouble(ro, "d", r.densityGPerMl);
        writeOptDouble(ro, "rd", r.acceptedReferenceDensityGPerMl);
        writeOptDouble(ro, "sm", r.sampleMassG);
        writeOptDouble(ro, "rm", r.reactantMassG);
        writeOptDouble(ro, "rn", r.reactantMoles);
        writeOptDouble(ro, "vol", r.volumeMl);
        if (r.unscaledEntryValue) {
            ro.insert("uek", int(r.unscaledEntryKind));
            writeOptDouble(ro, "uev", r.unscaledEntryValue);
        }
        rArr.append(ro);
    }
    root.insert("reactants", rArr);

    QJsonArray pArr;
    for (const auto& p : st.products) {
        QJsonObject po;
        po.insert("lbl", QString::fromStdString(p.label));
        po.insert("fm", QString::fromStdString(p.formula));
        if (!p.resolvedFullName.empty()) po.insert("fn", QString::fromStdString(p.resolvedFullName));
        if (!p.sourceAbbrev.empty()) po.insert("ab", QString::fromStdString(p.sourceAbbrev));
        if (p.fromAbbreviation) po.insert("fromAb", true);
        if (p.wasAmbiguous) po.insert("ambig", true);
        if (p.unresolved) po.insert("unres", true);
        if (!p.sourceAtomIds.empty()) {
            QJsonArray aids;
            for (uint32_t aid : p.sourceAtomIds) {
                auto it = atomToXmlId.find(aid);
                if (it != atomToXmlId.end()) aids.append(qint64(it->second));
            }
            if (!aids.isEmpty()) po.insert("atoms", aids);
        }
        po.insert("mw", p.mw);
        po.insert("eq", p.equivalents);
        po.insert("showEq", p.showEquivalents);
        writeOptDouble(po, "comp", p.completionPercent);
        writeOptDouble(po, "em", p.expectedMassG);
        writeOptDouble(po, "en", p.expectedMoles);
        writeOptDouble(po, "mm", p.measuredMassG);
        writeOptDouble(po, "pur", p.purityPercent);
        writeOptDouble(po, "pm", p.productMassG);
        writeOptDouble(po, "pn", p.productMoles);
        writeOptDouble(po, "yld", p.yieldPercent);
        if (p.yieldSource != ProductYieldSource::None) po.insert("ys", int(p.yieldSource));
        pArr.append(po);
    }
    root.insert("products", pArr);

    return QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact));
}

void writeStyledTextElement(QXmlStreamWriter& xml,
                            uint32_t xmlId,
                            Vec2 posPt,
                            const Rect2D& bbox,
                            const std::string& markupText,
                            int fontId,
                            float fontSizePt,
                            int colorIdx,
                            bool baseBold,
                            bool baseItalic,
                            TextScriptMode baseScript,
                            bool autoSubscript,
                            float angleRad = 0.0f,
                            float wrapWidthPt = 0.0f,
                            const QString& lineStarts = QString()) {
    if (stripChemMarkup(markupText).empty()) return;
    xml.writeStartElement("t");
    if (xmlId != 0) xml.writeAttribute("id", QString::number(xmlId));
    xml.writeAttribute("p", QString("%1 %2").arg(posPt.x, 0, 'f', 2).arg(posPt.y, 0, 'f', 2));
    if (bbox.width() > 0.1f && bbox.height() > 0.1f) {
        xml.writeAttribute("BoundingBox", QString("%1 %2 %3 %4")
            .arg(bbox.minX, 0, 'f', 2).arg(bbox.minY, 0, 'f', 2)
            .arg(bbox.maxX, 0, 'f', 2).arg(bbox.maxY, 0, 'f', 2));
    }
    if (std::abs(angleRad) > 1e-4f) {
        // CDXML RotationAngle is integer degrees * 65536 (clockwise positive in Y-down paper coordinates)
        long rotFixed = std::lround(double(angleRad) * (180.0 / double(kPi)) * 65536.0);
        xml.writeAttribute("RotationAngle", QString::number(rotFixed));
    }
    if (wrapWidthPt > 0.5f) {
        long wwInt = std::max<long>(12L, std::lround(double(wrapWidthPt)));
        xml.writeAttribute("WordWrapWidth", QString::number(wwInt));
        if (!lineStarts.isEmpty()) {
            xml.writeAttribute("LineStarts", lineStarts);
        }
    }

    const QStringList lines = QString::fromStdString(markupText).split('\n');
    bool wroteAnyRun = false;
    for (int li = 0; li < lines.size(); ++li) {
        auto runs = parseChemRichTextLine(lines[li].toStdString(), baseBold, baseItalic, baseScript, autoSubscript);
        if (runs.empty() && li + 1 < lines.size()) {
            xml.writeStartElement("s");
            xml.writeAttribute("font", QString::number(fontId));
            xml.writeAttribute("size", QString::number(fontSizePt, 'f', 1));
            if (colorIdx != 3) xml.writeAttribute("color", QString::number(colorIdx));
            xml.writeCharacters("\n");
            xml.writeEndElement();
            wroteAnyRun = true;
            continue;
        }
        for (size_t ri = 0; ri < runs.size(); ++ri) {
            const auto& r = runs[ri];
            int face = 0;
            if (r.bold) face |= 1;
            if (r.italic) face |= 2;
            if (r.script == TextScriptMode::Subscript) face |= 32;
            else if (r.script == TextScriptMode::Superscript) face |= 64;
            xml.writeStartElement("s");
            xml.writeAttribute("font", QString::number(fontId));
            xml.writeAttribute("size", QString::number(fontSizePt, 'f', 1));
            if (face != 0) xml.writeAttribute("face", QString::number(face));
            if (colorIdx != 3) xml.writeAttribute("color", QString::number(colorIdx));
            QString txt = QString::fromStdString(r.utf8Text);
            if (ri + 1 == runs.size() && li + 1 < lines.size()) txt += QLatin1Char('\n');
            xml.writeCharacters(txt);
            xml.writeEndElement(); // s
            wroteAnyRun = true;
        }
    }
    if (!wroteAnyRun) {
        xml.writeStartElement("s");
        xml.writeAttribute("font", QString::number(fontId));
        xml.writeAttribute("size", QString::number(fontSizePt, 'f', 1));
        if (colorIdx != 3) xml.writeAttribute("color", QString::number(colorIdx));
        xml.writeCharacters(QString::fromStdString(stripChemMarkup(markupText)));
        xml.writeEndElement();
    }
    xml.writeEndElement(); // t
}

} // namespace

std::string writeStrictCdxmlString(const ChemGraph& graph, const StyleSheet& style, const PageGrid& pages,
                                   bool omitImages, bool* outOk) {
    if (outOk) *outOk = true;
    QByteArray buf;
    QXmlStreamWriter xml(&buf);
    xml.setAutoFormatting(true);
    xml.writeStartDocument("1.0");

    // 1. Collect & Freeze Color Table BEFORE emission (CDXML indices: 2 = white bg, 3 = default ink fg, 4+ = custom colors)
    std::vector<ColorRGBA> palette;
    palette.push_back({1.0f, 1.0f, 1.0f, 1.0f}); // idx 2
    palette.push_back(style.defaultInkColor);     // idx 3
    bool paletteFrozen = false;

    auto registerColor = [&](const ColorRGBA& c) -> int {
        const uint32_t hex = c.toHexRGB();
        for (size_t i = 0; i < palette.size(); ++i) {
            if (palette[i].toHexRGB() == hex) return int(i + 2);
        }
        if (paletteFrozen) return 3; // Never emit an out-of-range palette index after </colortable>!
        palette.push_back(c);
        return int(palette.size() + 1);
    };

    for (const auto& a : graph.atoms()) {
        if (a.customColor) registerColor(*a.customColor);
        if (a.highlightColor) registerColor(blendOverWhiteCdxml(*a.highlightColor));
    }
    for (const auto& b : graph.bonds()) {
        if (b.customColor) registerColor(*b.customColor);
        if (b.highlightColor) registerColor(blendOverWhiteCdxml(*b.highlightColor));
    }
    for (const auto& ar : graph.arrows()) if (ar.customColor) registerColor(*ar.customColor);
    for (const auto& bx : graph.boxes()) {
        registerColor(bx.borderColor);
        if (bx.fillColor) registerColor(blendOverWhiteCdxml(*bx.fillColor));
    }
    for (const auto& br : graph.brackets()) registerColor(br.color);
    for (const auto& rf : graph.ringFills()) registerColor(blendOverWhiteCdxml(rf.color));
    for (const auto& cv : graph.curves()) {
        registerColor(cv.color);
        if (cv.fill != FillStyle::None && cv.fillColor) {
            registerColor(blendOverWhiteCdxml(*cv.fillColor));
        } else if (cv.fillColor) {
            registerColor(blendOverWhiteCdxml(*cv.fillColor));
        }
    }
    for (const auto& cap : graph.captions()) registerColor(cap.color);
    for (const auto& sym : graph.symbols()) registerColor(sym.color);
    for (const auto& tp : graph.tlcPlates()) {
        for (const auto& sp : tp.spots) registerColor(sp.color);
    }
    for (const auto& st : graph.stoichiometryTables()) {
        registerColor(st.borderColor);
        registerColor(st.textColor);
    }
    if (!omitImages) {
        for (const auto& im : graph.images()) {
            if (im.customColor) registerColor(*im.customColor);
            if (im.customBgColor) registerColor(*im.customBgColor);
        }
    }
    paletteFrozen = true;

    // 2. Collect & Freeze Multi-Font Table (id 3 = StyleSheet default font, id 4+ = custom families)
    std::vector<std::string> fontFamilies;
    const std::string defFam = style.fontFamily.empty() ? "Arial" : style.fontFamily;
    fontFamilies.push_back(defFam);
    bool fontTableFrozen = false;
    auto registerFont = [&](const std::string& fam) -> int {
        const std::string f = fam.empty() ? defFam : fam;
        for (size_t i = 0; i < fontFamilies.size(); ++i) {
            if (fontFamilies[i] == f) return int(i + 3);
        }
        if (fontTableFrozen) return 3;
        fontFamilies.push_back(f);
        return int(fontFamilies.size() + 2);
    };
    for (const auto& a : graph.atoms()) if (!a.customFontFamily.empty()) registerFont(a.customFontFamily);
    for (const auto& cap : graph.captions()) if (!cap.fontFamily.empty()) registerFont(cap.fontFamily);
    for (const auto& st : graph.stoichiometryTables()) if (!st.fontFamily.empty()) registerFont(st.fontFamily);
    fontTableFrozen = true;

    // 3. Partition atoms into export fragments using Union-Find over BOTH bonds AND attachmentAtomIds
    //    so multicenter/variable attachment centers ALWAYS remain in the same <fragment> as their host atoms!
    struct ExportFragment {
        uint32_t fragXmlId = 0;
        std::vector<uint32_t> atomIds;
        std::vector<uint32_t> bondIds;
        std::vector<const RingFill*> ringFills;
    };
    std::vector<ExportFragment> exportFrags;
    {
        std::unordered_map<uint32_t, size_t> atomIdxMap;
        const auto& allAtoms = graph.atoms();
        atomIdxMap.reserve(allAtoms.size());
        for (size_t i = 0; i < allAtoms.size(); ++i) atomIdxMap[allAtoms[i].id] = i;

        std::vector<size_t> uf(allAtoms.size());
        for (size_t i = 0; i < uf.size(); ++i) uf[i] = i;
        auto ufFind = [&](size_t x) {
            while (uf[x] != x) { uf[x] = uf[uf[x]]; x = uf[x]; }
            return x;
        };
        auto ufUnion = [&](size_t a, size_t b) {
            size_t ra = ufFind(a), rb = ufFind(b);
            if (ra != rb) {
                if (ra < rb) uf[rb] = ra;
                else uf[ra] = rb;
            }
        };

        for (const auto& b : graph.bonds()) {
            auto ia = atomIdxMap.find(b.atomA);
            auto ib = atomIdxMap.find(b.atomB);
            if (ia != atomIdxMap.end() && ib != atomIdxMap.end()) ufUnion(ia->second, ib->second);
        }
        for (size_t i = 0; i < allAtoms.size(); ++i) {
            for (uint32_t hid : allAtoms[i].attachmentAtomIds) {
                auto ih = atomIdxMap.find(hid);
                if (ih != atomIdxMap.end()) ufUnion(i, ih->second);
            }
        }

        std::unordered_map<size_t, size_t> rootToFrag;
        for (size_t i = 0; i < allAtoms.size(); ++i) {
            size_t r = ufFind(i);
            auto it = rootToFrag.find(r);
            if (it == rootToFrag.end()) {
                size_t fi = exportFrags.size();
                rootToFrag[r] = fi;
                exportFrags.emplace_back();
                exportFrags[fi].atomIds.push_back(allAtoms[i].id);
            } else {
                exportFrags[it->second].atomIds.push_back(allAtoms[i].id);
            }
        }
        // Attach bonds to their fragment
        for (const auto& b : graph.bonds()) {
            auto ia = atomIdxMap.find(b.atomA);
            if (ia == atomIdxMap.end()) continue;
            size_t fi = rootToFrag[ufFind(ia->second)];
            exportFrags[fi].bondIds.push_back(b.id);
        }
        // Attach ring fills whose atoms all belong to a fragment
        for (const auto& rf : graph.ringFills()) {
            if (rf.atomIds.size() < 3) continue;
            auto ia = atomIdxMap.find(rf.atomIds[0]);
            if (ia == atomIdxMap.end()) continue;
            size_t root0 = ufFind(ia->second);
            bool allSame = true;
            for (uint32_t aid : rf.atomIds) {
                auto it = atomIdxMap.find(aid);
                if (it == atomIdxMap.end() || ufFind(it->second) != root0) { allSame = false; break; }
            }
            if (allSame) exportFrags[rootToFrag[root0]].ringFills.push_back(&rf);
        }
    }

    // Precompute nickname expansions once so strictly monotonic IDs are planned in EXACT XML emission order!
    struct NicknameExpansionPlan {
        bool expanded = false;
        ChemGraph probe;
        uint32_t extAid = 0;
        uint32_t childFragXmlId = 0;
        std::unordered_map<uint32_t, uint32_t> subAtomXmlIds;
        std::vector<uint32_t> subBondXmlIds;
        uint32_t labelTextXmlId = 0;
    };
    std::unordered_map<uint32_t, NicknameExpansionPlan> nicknamePlans;

    // 4. Strictly Monotonic Document-Order XML ID Planner (id_1 < id_2 < ... in XML stream!)
    uint32_t nextXmlId = 1;
    auto allocId = [&]() -> uint32_t { return nextXmlId++; };

    const uint32_t pageXmlId = allocId();
    std::unordered_map<uint32_t, uint32_t> atomToXmlId;
    std::unordered_map<uint32_t, uint32_t> bondToXmlId;
    std::unordered_map<uint32_t, uint32_t> cmaToXmlId;
    std::unordered_map<uint32_t, uint32_t> arrowLegacyToXmlId;
    std::unordered_map<uint32_t, uint32_t> arrowToXmlId;
    std::unordered_map<uint32_t, uint32_t> boxToXmlId;
    std::unordered_map<uint32_t, uint32_t> curveToXmlId;
    std::unordered_map<uint32_t, uint32_t> bracketToXmlId;
    std::unordered_map<uint32_t, uint32_t> captionToXmlId;
    std::unordered_map<uint32_t, uint32_t> tlcToXmlId;

    // Plan IDs in exact emission order:
    // (a) Fragments -> Nodes (with inline child fragment + label <t>) -> Bonds -> CMAs
    for (auto& ef : exportFrags) {
        ef.fragXmlId = allocId();
        for (uint32_t aid : ef.atomIds) {
            atomToXmlId[aid] = allocId();
            const Atom* aPtr = graph.findAtom(aid);
            if (!aPtr) continue;
            const Atom& a = *aPtr;
            const bool isSpecialAttach = (a.nodeKind == SpecialNodeKind::MultiAttachment ||
                                          a.nodeKind == SpecialNodeKind::VariableAttachment);
            if (!isSpecialAttach && !a.customLabel.empty()) {
                NicknameExpansionPlan plan;
                const auto nbs = graph.neighborAtoms(a.id);
                if (nbs.size() == 1) {
                    const Atom* nbAtom = graph.findAtom(nbs[0]);
                    const Bond* extBond = graph.findBondBetween(a.id, nbs[0]);
                    const Vec2 anchorPos = nbAtom ? nbAtom->pos : (a.pos + Vec2{-style.fixedBondLengthPt, 0.0f});
                    plan.extAid = plan.probe.addAtom(anchorPos, 6);
                    const uint32_t rootAid = plan.probe.addAtom(a.pos, a.atomicNumber);
                    if (Atom* mutRoot = plan.probe.findAtomMutable(rootAid)) mutRoot->customLabel = a.customLabel;
                    plan.probe.addBond(plan.extAid, rootAid, extBond ? extBond->order : BondOrder::Single);
                    if (plan.probe.expandNicknameAtom(rootAid, style.fixedBondLengthPt)) {
                        plan.expanded = true;
                        plan.childFragXmlId = allocId();
                        for (const auto& sa : plan.probe.atoms()) plan.subAtomXmlIds[sa.id] = allocId();
                        plan.subBondXmlIds.reserve(plan.probe.bonds().size());
                        for (size_t bi = 0; bi < plan.probe.bonds().size(); ++bi) plan.subBondXmlIds.push_back(allocId());
                    }
                }
                if (!stripChemMarkup(a.customLabel).empty()) {
                    plan.labelTextXmlId = allocId();
                }
                nicknamePlans[aid] = std::move(plan);
            }
        }
        for (uint32_t bid : ef.bondIds) bondToXmlId[bid] = allocId();
        for (const RingFill* rf : ef.ringFills) cmaToXmlId[rf->id] = allocId();
    }
    // (b) Arrows (legacy graphic immediately precedes arrow), Boxes, Curves, Brackets, Captions
    for (const auto& ar : graph.arrows()) {
        if (ar.kind == ArrowKind::Straight || ar.kind == ArrowKind::Equilibrium ||
            ar.kind == ArrowKind::Retrosynthetic || ar.kind == ArrowKind::HollowBlock ||
            ar.kind == ArrowKind::Resonance) {
            arrowLegacyToXmlId[ar.id] = allocId();
        }
        arrowToXmlId[ar.id] = allocId();
    }
    for (const auto& bx : graph.boxes()) boxToXmlId[bx.id] = allocId();
    for (const auto& cv : graph.curves()) {
        if (cv.anchors.size() >= 2) curveToXmlId[cv.id] = allocId();
    }
    for (const auto& br : graph.brackets()) bracketToXmlId[br.id] = allocId();
    for (const auto& cap : graph.captions()) {
        if (!stripChemMarkup(cap.text).empty()) captionToXmlId[cap.id] = allocId();
    }
    // TLC plates, stoichiometry table groups, and root <objecttag> allocate live in exact emission order right after Captions!

    // 5. Root <CDXML> element (strict DTD attributes: CreationProgram, NOT Creator)
    Rect2D docBounds = pages.totalDocumentRect();
    xml.writeStartElement("CDXML");
    xml.writeAttribute("CreationProgram", "JChemDraft");
    xml.writeAttribute("BoundingBox", QString("%1 %2 %3 %4")
        .arg(docBounds.minX, 0, 'f', 2).arg(docBounds.minY, 0, 'f', 2)
        .arg(docBounds.maxX, 0, 'f', 2).arg(docBounds.maxY, 0, 'f', 2));
    xml.writeAttribute("BondLength", QString::number(style.fixedBondLengthPt, 'f', 2));
    xml.writeAttribute("LineWidth", QString::number(style.lineWidthPt, 'f', 2));
    xml.writeAttribute("BoldWidth", QString::number(style.boldWidthPt, 'f', 2));
    xml.writeAttribute("BondSpacing", QString::number(style.bondSpacingRatio * 100.0f, 'f', 1));
    xml.writeAttribute("HashSpacing", QString::number(style.hashSpacingPt, 'f', 2));
    xml.writeAttribute("MarginWidth", QString::number(style.atomMarginPt, 'f', 2));
    xml.writeAttribute("LabelFont", "3");
    xml.writeAttribute("LabelSize", QString::number(style.fontSizePt, 'f', 1));
    xml.writeAttribute("CaptionFont", "3");
    xml.writeAttribute("CaptionSize", QString::number(style.fontSizePt, 'f', 1));

    // <colortable>
    xml.writeStartElement("colortable");
    for (const auto& c : palette) {
        xml.writeStartElement("color");
        xml.writeAttribute("r", QString::number(c.r, 'f', 4));
        xml.writeAttribute("g", QString::number(c.g, 'f', 4));
        xml.writeAttribute("b", QString::number(c.b, 'f', 4));
        xml.writeEndElement();
    }
    xml.writeEndElement(); // colortable

    // <fonttable>
    xml.writeStartElement("fonttable");
    for (size_t fi = 0; fi < fontFamilies.size(); ++fi) {
        xml.writeStartElement("font");
        xml.writeAttribute("id", QString::number(int(fi + 3)));
        xml.writeAttribute("charset", "iso-8859-1");
        xml.writeAttribute("name", QString::fromStdString(fontFamilies[fi]));
        xml.writeEndElement();
    }
    xml.writeEndElement(); // fonttable

    // <page>
    xml.writeStartElement("page");
    xml.writeAttribute("id", QString::number(pageXmlId));
    xml.writeAttribute("HeightPages", QString::number(pages.rows()));
    xml.writeAttribute("WidthPages", QString::number(pages.cols()));
    xml.writeAttribute("BoundingBox", QString("0 0 %1 %2")
        .arg(docBounds.width(), 0, 'f', 2).arg(docBounds.height(), 0, 'f', 2));

    // Lossless extension JSON containers (keyed by XML ID, stored in ONE hidden persistent <objecttag> on <CDXML>)
    QJsonObject extAtoms, extBonds, extArrows, extCurves, extBoxes, extBrackets, extCaptions, extTlcs, extRingFills, extImages;
    QJsonArray extSymbols, extOrbitals;

    // 6. Emit ONE <fragment> per chemical molecule (including attachment centers with host atoms!)
    for (const auto& comp : exportFrags) {
        if (comp.atomIds.empty()) continue;
        Rect2D fragBox{1e9f, 1e9f, -1e9f, -1e9f};
        for (uint32_t aid : comp.atomIds) {
            if (const Atom* a = graph.findAtom(aid)) fragBox.include(a->pos);
        }
        xml.writeStartElement("fragment");
        xml.writeAttribute("id", QString::number(comp.fragXmlId));
        if (fragBox.minX <= fragBox.maxX) {
            xml.writeAttribute("BoundingBox", QString("%1 %2 %3 %4")
                .arg(fragBox.minX, 0, 'f', 2).arg(fragBox.minY, 0, 'f', 2)
                .arg(fragBox.maxX, 0, 'f', 2).arg(fragBox.maxY, 0, 'f', 2));
        }

        for (uint32_t aid : comp.atomIds) {
            const Atom* aPtr = graph.findAtom(aid);
            if (!aPtr) continue;
            const Atom& a = *aPtr;
            const uint32_t aXmlId = atomToXmlId[a.id];

            xml.writeStartElement("n");
            xml.writeAttribute("id", QString::number(aXmlId));
            xml.writeAttribute("p", QString("%1 %2").arg(a.pos.x, 0, 'f', 2).arg(a.pos.y, 0, 'f', 2));
            if (std::abs(a.posZ) > 1e-3f) {
                xml.writeAttribute("xyz", QString("%1 %2 %3")
                    .arg(a.pos.x, 0, 'f', 2).arg(a.pos.y, 0, 'f', 2).arg(a.posZ, 0, 'f', 2));
            }

            // Write common node properties INDEPENDENT of NodeType (preserves Charge/Isotope/color on multicenter nodes!)
            if (a.isotope > 0) xml.writeAttribute("Isotope", QString::number(a.isotope));
            if (a.charge != 0) xml.writeAttribute("Charge", QString::number(a.charge));
            if (a.customColor) xml.writeAttribute("color", QString::number(registerColor(*a.customColor)));

            const bool isSpecialAttach = (a.nodeKind == SpecialNodeKind::MultiAttachment ||
                                          a.nodeKind == SpecialNodeKind::VariableAttachment);
            if (isSpecialAttach) {
                xml.writeAttribute("Element", "0");
                xml.writeAttribute("NodeType",
                    (a.nodeKind == SpecialNodeKind::VariableAttachment) ? "VariableAttachment" : "MultiAttachment");
                if (!a.attachmentAtomIds.empty()) {
                    QStringList attList;
                    for (uint32_t hid : a.attachmentAtomIds) {
                        auto hit = atomToXmlId.find(hid);
                        if (hit != atomToXmlId.end()) attList << QString::number(hit->second);
                    }
                    if (!attList.isEmpty()) xml.writeAttribute("Attachments", attList.join(' '));
                }
            } else {
                if (a.atomicNumber != 6) xml.writeAttribute("Element", QString::number(a.atomicNumber));
                if (a.customLabel.empty() && a.explicitHydrogens.has_value()) {
                    xml.writeAttribute("NumHydrogens", QString::number(std::clamp(int(*a.explicitHydrogens), 0, 8)));
                }
                if (!a.customLabel.empty()) {
                    const auto npIt = nicknamePlans.find(a.id);
                    const bool hasExpandedFrag = (npIt != nicknamePlans.end() && npIt->second.expanded);
                    // Detect explicit bare element label used to suppress auto-added hydrogens (e.g. "Br" on a dashed bond).
                    const std::string plainLbl = stripChemMarkup(a.customLabel);
                    const bool isBareSelfElement = (a.atomicNumber > 0 && plainLbl == elementInfo(a.atomicNumber).symbol);
                    // Only emit NodeType="Nickname" when backed by an actual expanded fragment (or bonded non-element nickname);
                    // explicit bare elements emit NumHydrogens="0" so external CDXML editors also suppress auto-H!
                    const bool hasNeighbors = !graph.neighborAtoms(a.id).empty();
                    if (isBareSelfElement && !hasExpandedFrag) {
                        xml.writeAttribute("NumHydrogens", "0");
                    } else if (hasExpandedFrag || hasNeighbors) {
                        xml.writeAttribute("NodeType", "Nickname");
                    }
                    if (hasExpandedFrag) {
                        const auto& plan = npIt->second;
                        const auto nbs = graph.neighborAtoms(a.id);
                        const Bond* extBond = !nbs.empty() ? graph.findBondBetween(a.id, nbs[0]) : nullptr;
                        if (extBond && bondToXmlId.count(extBond->id)) {
                            xml.writeAttribute("BondOrdering", QString::number(bondToXmlId[extBond->id]));
                        }
                        xml.writeStartElement("fragment");
                        xml.writeAttribute("id", QString::number(plan.childFragXmlId));
                        xml.writeAttribute("ConnectionOrder", QString::number(plan.subAtomXmlIds.at(plan.extAid)));
                        for (const auto& sa : plan.probe.atoms()) {
                            xml.writeStartElement("n");
                            xml.writeAttribute("id", QString::number(plan.subAtomXmlIds.at(sa.id)));
                            xml.writeAttribute("p", QString("%1 %2").arg(sa.pos.x, 0, 'f', 2).arg(sa.pos.y, 0, 'f', 2));
                            if (sa.id == plan.extAid) {
                                xml.writeAttribute("NodeType", "ExternalConnectionPoint");
                            } else {
                                if (sa.atomicNumber != 6) xml.writeAttribute("Element", QString::number(sa.atomicNumber));
                                if (sa.charge != 0) xml.writeAttribute("Charge", QString::number(sa.charge));
                                if (sa.isotope > 0) xml.writeAttribute("Isotope", QString::number(sa.isotope));
                            }
                            xml.writeEndElement(); // child n
                        }
                        for (size_t bi = 0; bi < plan.probe.bonds().size(); ++bi) {
                            const auto& sb = plan.probe.bonds()[bi];
                            xml.writeStartElement("b");
                            xml.writeAttribute("id", QString::number(plan.subBondXmlIds[bi]));
                            xml.writeAttribute("B", QString::number(plan.subAtomXmlIds.at(sb.atomA)));
                            xml.writeAttribute("E", QString::number(plan.subAtomXmlIds.at(sb.atomB)));
                            int sbOrd = (sb.order == BondOrder::Double) ? 2 : ((sb.order == BondOrder::Triple) ? 3 : 1);
                            xml.writeAttribute("Order", (sb.order == BondOrder::Aromatic) ? QStringLiteral("1.5") : QString::number(sbOrd));
                            xml.writeEndElement(); // child b
                        }
                        xml.writeEndElement(); // child fragment
                    }
                    // Emit cleanly parsed <s> runs
                    const int fId = registerFont(a.customFontFamily);
                    const float fSz = (a.customFontSizePt > 1.0f) ? a.customFontSizePt : style.fontSizePt;
                    const int cIdx = a.customColor ? registerColor(*a.customColor) : 3;
                    Rect2D lblBox = estimateAtomLabelRect(graph, a, style.fontSizePt);
                    uint32_t lblXmlId = (npIt != nicknamePlans.end()) ? npIt->second.labelTextXmlId : 0;
                    writeStyledTextElement(xml, lblXmlId, a.pos, lblBox, a.customLabel, fId, fSz, cIdx,
                                           a.bold, a.italic, a.scriptMode, a.autoSubscriptOverride.value_or(true));
                }
            }
            xml.writeEndElement(); // n

            // Record extended JChemDraft atom metadata if any non-standard properties are set
            QJsonObject ao;
            if (a.depthShade3D) ao.insert("ds", true);
            if (a.highlightColor) ao.insert("hl", rgbaToJson(*a.highlightColor));
            if (a.hideAutoStereo) ao.insert("hs", true);
            if (a.newmanRingRadiusPt > 0.1f) ao.insert("nr", double(a.newmanRingRadiusPt));
            if (a.atomMapNumber > 0) ao.insert("am", int(a.atomMapNumber));
            if (!a.customFontFamily.empty()) ao.insert("fn", QString::fromStdString(a.customFontFamily));
            if (a.customFontSizePt > 1.0f) ao.insert("fs", double(a.customFontSizePt));
            if (a.bold) ao.insert("b", true);
            if (a.italic) ao.insert("i", true);
            if (a.scriptMode != TextScriptMode::Normal) ao.insert("sc", int(a.scriptMode));
            if (a.autoSubscriptOverride.has_value()) ao.insert("as", *a.autoSubscriptOverride);
            if (a.customLabel.empty() && a.explicitHydrogens.has_value()) {
                ao.insert("eh", int(*a.explicitHydrogens));
                ao.insert("ez", int(a.atomicNumber));
            }
            if (a.radicalSpinCode != 0) {
                ao.insert("rsc", int(a.radicalSpinCode));
                ao.insert("ez", int(a.atomicNumber));
            }
            if (!a.customLabel.empty()) {
                ao.insert("lbl", QString::fromStdString(a.customLabel));
                ao.insert("slbl", QString::fromStdString(stripChemMarkup(a.customLabel)));
            }
            if (!ao.isEmpty()) extAtoms.insert(QString::number(aXmlId), ao);
        }

        for (uint32_t bid : comp.bondIds) {
            const Bond* bPtr = graph.findBond(bid);
            if (!bPtr) continue;
            const Bond& b = *bPtr;
            const uint32_t bXmlId = bondToXmlId[b.id];

            uint32_t beginXml = atomToXmlId[b.atomA];
            uint32_t endXml = atomToXmlId[b.atomB];
            bool swapped = (b.stereo == BondStereo::SolidWedgeRev ||
                            b.stereo == BondStereo::HashedWedgeRev ||
                            b.stereo == BondStereo::HollowWedgeRev ||
                            b.stereo == BondStereo::DativeRev);
            if (swapped) std::swap(beginXml, endXml);

            xml.writeStartElement("b");
            xml.writeAttribute("id", QString::number(bXmlId));
            xml.writeAttribute("B", QString::number(beginXml));
            xml.writeAttribute("E", QString::number(endXml));

            QString orderStr = "1";
            QString dispStr;
            // Record the exact standard-decoded (Order, Stereo) signature so external edits ALWAYS win on reload!
            BondOrder stdDecodedOrder = b.order;
            BondStereo stdDecodedStereo = BondStereo::Plain;
            if (b.stereo == BondStereo::Dative || b.stereo == BondStereo::DativeRev) {
                orderStr = "dative";
                stdDecodedOrder = BondOrder::Single;
                stdDecodedStereo = BondStereo::Dative;
            } else if (b.stereo == BondStereo::PartialDouble) {
                orderStr = "1.5";
                dispStr = "Dash";
                stdDecodedOrder = BondOrder::Aromatic;
                stdDecodedStereo = BondStereo::PartialDouble;
            } else if (b.order == BondOrder::Aromatic) {
                orderStr = "1.5";
                stdDecodedOrder = BondOrder::Aromatic;
            } else {
                if (b.order == BondOrder::Double) orderStr = "2";
                else if (b.order == BondOrder::Triple) orderStr = "3";
                else if (b.order == BondOrder::Quadruple) orderStr = "4";
                else if (b.order == BondOrder::Quintuple) orderStr = "5";
                else if (b.order == BondOrder::Sextuple) orderStr = "6";
                else { orderStr = "1"; stdDecodedOrder = BondOrder::Single; }

                if (b.stereo == BondStereo::SolidWedge || b.stereo == BondStereo::SolidWedgeRev) {
                    dispStr = "WedgeBegin"; stdDecodedStereo = BondStereo::SolidWedge;
                } else if (b.stereo == BondStereo::HollowWedge || b.stereo == BondStereo::HollowWedgeRev) {
                    dispStr = "HollowWedgeBegin"; stdDecodedStereo = BondStereo::HollowWedge;
                } else if (b.stereo == BondStereo::HashedWedge || b.stereo == BondStereo::HashedWedgeRev) {
                    dispStr = "WedgedHashBegin"; stdDecodedStereo = BondStereo::HashedWedge;
                } else if (b.stereo == BondStereo::HashedParallel) {
                    dispStr = "Hash"; stdDecodedStereo = BondStereo::HashedParallel;
                } else if (b.order == BondOrder::Double && b.stereo == BondStereo::CrossedDouble) {
                    dispStr = "Wavy"; stdDecodedStereo = BondStereo::CrossedDouble;
                } else if (b.stereo == BondStereo::Wavy) {
                    dispStr = "Wavy"; stdDecodedStereo = BondStereo::Wavy;
                } else if (b.stereo == BondStereo::Dashed) {
                    dispStr = "Dash"; stdDecodedStereo = BondStereo::Dashed;
                } else if (b.stereo == BondStereo::Bold || b.stereo == BondStereo::BoldAndThinDouble) {
                    dispStr = "Bold";
                    stdDecodedStereo = (b.order == BondOrder::Double) ? BondStereo::BoldAndThinDouble : BondStereo::Bold;
                }
            }
            xml.writeAttribute("Order", orderStr);
            if (!dispStr.isEmpty()) xml.writeAttribute("Display", dispStr);
            if (b.order == BondOrder::Double && b.stereo != BondStereo::CrossedDouble) {
                if (b.doubleAlign == DoubleBondAlign::Centered) xml.writeAttribute("DoublePosition", "Center");
                else if (b.doubleAlign == DoubleBondAlign::Left) xml.writeAttribute("DoublePosition", "Left");
                else if (b.doubleAlign == DoubleBondAlign::Right) xml.writeAttribute("DoublePosition", "Right");
            }
            if (b.customLineWidthPt) xml.writeAttribute("LineWidth", QString::number(*b.customLineWidthPt, 'f', 2));
            if (b.customColor) xml.writeAttribute("color", QString::number(registerColor(*b.customColor)));
            xml.writeEndElement(); // b

            // Save ONLY extension-specific bond metadata + exported standard fingerprint (so external chemical edits are NEVER undone!)
            const bool needsExtOrderOrStereo = (b.order != stdDecodedOrder || b.stereo != stdDecodedStereo || swapped);
            QJsonObject bo;
            if (needsExtOrderOrStereo) {
                bo.insert("so", int(stdDecodedOrder));
                bo.insert("sd", int(stdDecodedStereo));
                bo.insert("ord", int(b.order));
                bo.insert("st", int(b.stereo));
                if (swapped) bo.insert("sw", true);
            }
            if (b.doubleAlign != DoubleBondAlign::Auto) {
                const DoubleBondAlign stdAlign = (b.order == BondOrder::Double && b.stereo != BondStereo::CrossedDouble)
                    ? b.doubleAlign : DoubleBondAlign::Auto;
                bo.insert("sal", int(stdAlign));
                bo.insert("al", int(b.doubleAlign));
            }
            if (b.highlightColor) bo.insert("hl", rgbaToJson(*b.highlightColor));
            if (b.hideAutoStereo) bo.insert("hs", true);
            if (b.zLayer != 0) bo.insert("z", b.zLayer);
            if (!bo.isEmpty()) extBonds.insert(QString::number(bXmlId), bo);
        }

        // Standard lowercase <coloredmoleculararea> for rings belonging to this fragment
        for (const RingFill* rfPtr : comp.ringFills) {
            const RingFill& rf = *rfPtr;
            QStringList bondXmlList;
            const size_t n = rf.atomIds.size();
            for (size_t i = 0; i < n; ++i) {
                if (const Bond* rb = graph.findBondBetween(rf.atomIds[i], rf.atomIds[(i + 1) % n])) {
                    bondXmlList << QString::number(bondToXmlId[rb->id]);
                }
            }
            if (bondXmlList.size() < 3) continue;
            const uint32_t cmaId = cmaToXmlId[rf.id];
            xml.writeStartElement("coloredmoleculararea");
            xml.writeAttribute("id", QString::number(cmaId));
            xml.writeAttribute("bgcolor", QString::number(registerColor(blendOverWhiteCdxml(rf.color))));
            xml.writeAttribute("BasisObjects", bondXmlList.join(' '));
            xml.writeEndElement();

            QJsonObject rfo;
            QJsonArray rfa;
            for (uint32_t aid : rf.atomIds) rfa.append(qint64(atomToXmlId[aid]));
            rfo.insert("atoms", rfa);
            rfo.insert("rgba", rgbaToJson(rf.color));
            rfo.insert("style", int(rf.style));
            extRingFills.insert(QString::number(cmaId), rfo);
        }

        xml.writeEndElement(); // fragment
    }

    // 6. Standard <arrow> elements + legacy SupersededBy <graphic> twin for strict CDXML interop!
    auto cdHead = [](ArrowTipStyle t) -> QString {
        switch (t) {
            case ArrowTipStyle::None: return QString();
            case ArrowTipStyle::FishhookLeft: return QStringLiteral("HalfLeft");
            case ArrowTipStyle::FishhookRight: return QStringLiteral("HalfRight");
            default: return QStringLiteral("Full");
        }
    };
    for (const auto& ar : graph.arrows()) {
        const uint32_t arXmlId = arrowToXmlId[ar.id];
        Rect2D arBox = estimateArrowBounds(ar);
        if (arBox.width() < 0.5f) { arBox.minX -= 0.5f; arBox.maxX += 0.5f; }
        if (arBox.height() < 0.5f) { arBox.minY -= 0.5f; arBox.maxY += 0.5f; }

        // Emit legacy <graphic GraphicType="Line" SupersededBy="arXmlId"> first for older CDXML parsers
        if (ar.kind == ArrowKind::Straight || ar.kind == ArrowKind::Equilibrium ||
            ar.kind == ArrowKind::Retrosynthetic || ar.kind == ArrowKind::HollowBlock ||
            ar.kind == ArrowKind::Resonance) {
            const bool startOnly = (ar.kind == ArrowKind::Straight &&
                                    ar.startTip != ArrowTipStyle::None &&
                                    ar.endTip == ArrowTipStyle::None);
            const Vec2 legacyHead = startOnly ? ar.p0 : ar.p3;
            const Vec2 legacyTail = startOnly ? ar.p3 : ar.p0;
            const ArrowTipStyle effTip = startOnly ? ar.startTip : ar.endTip;

            QString legacyAt = "FullHead";
            if (ar.kind == ArrowKind::Equilibrium) legacyAt = "Equilibrium";
            else if (ar.kind == ArrowKind::Retrosynthetic) legacyAt = "RetroSynthetic";
            else if (ar.kind == ArrowKind::HollowBlock) legacyAt = "Hollow";
            else if (ar.kind == ArrowKind::Resonance) legacyAt = "Resonance";
            else if (ar.endTip == ArrowTipStyle::None && ar.startTip == ArrowTipStyle::None) legacyAt = "NoHead";
            else if (effTip == ArrowTipStyle::FishhookLeft || effTip == ArrowTipStyle::FishhookRight) legacyAt = "HalfHead";

            xml.writeStartElement("graphic");
            xml.writeAttribute("id", QString::number(arrowLegacyToXmlId[ar.id]));
            // Legacy CDXML Line graphic encodes Head first, Tail second in BoundingBox!
            xml.writeAttribute("BoundingBox", QString("%1 %2 %3 %4")
                .arg(legacyHead.x, 0, 'f', 2).arg(legacyHead.y, 0, 'f', 2)
                .arg(legacyTail.x, 0, 'f', 2).arg(legacyTail.y, 0, 'f', 2));
            xml.writeAttribute("GraphicType", "Line");
            xml.writeAttribute("ArrowType", legacyAt);
            xml.writeAttribute("SupersededBy", QString::number(arXmlId));
            if (ar.customColor) xml.writeAttribute("color", QString::number(registerColor(*ar.customColor)));
            xml.writeEndElement(); // graphic
        }

        xml.writeStartElement("arrow");
        xml.writeAttribute("id", QString::number(arXmlId));
        xml.writeAttribute("BoundingBox", QString("%1 %2 %3 %4")
            .arg(arBox.minX, 0, 'f', 2).arg(arBox.minY, 0, 'f', 2)
            .arg(arBox.maxX, 0, 'f', 2).arg(arBox.maxY, 0, 'f', 2));
        xml.writeAttribute("Tail3D", QString("%1 %2 0").arg(ar.p0.x, 0, 'f', 2).arg(ar.p0.y, 0, 'f', 2));
        xml.writeAttribute("Head3D", QString("%1 %2 0").arg(ar.p3.x, 0, 'f', 2).arg(ar.p3.y, 0, 'f', 2));

        if (ar.kind == ArrowKind::CircularArc && ar.arcAngleRad > 0.05f) {
            CircularArcGeom cg = computeChordCircularArc(ar.p0, ar.p3, ar.arcAngleRad, ar.arcFlip);
            if (cg.valid) {
                xml.writeAttribute("Center3D", QString("%1 %2 0").arg(cg.center.x, 0, 'f', 2).arg(cg.center.y, 0, 'f', 2));
                xml.writeAttribute("MajorAxisEnd3D", QString("%1 %2 0").arg(cg.center.x + cg.radius, 0, 'f', 2).arg(cg.center.y, 0, 'f', 2));
                xml.writeAttribute("MinorAxisEnd3D", QString("%1 %2 0").arg(cg.center.x, 0, 'f', 2).arg(cg.center.y + cg.radius, 0, 'f', 2));
                xml.writeAttribute("AngularSize", QString::number(cg.signedSweepRad * kRadToDeg, 'f', 2));
            }
        }

        xml.writeAttribute("HeadSize", QString::number(int(std::round(std::clamp(ar.headScale, 0.35f, 4.5f) * 1000.0f))));
        xml.writeAttribute("ArrowheadCenterSize", QString::number(int(std::round(std::clamp(ar.headScale, 0.35f, 4.5f) * 875.0f))));
        xml.writeAttribute("ArrowheadWidth", QString::number(int(std::round(std::clamp(ar.headScale, 0.35f, 4.5f) * 250.0f))));

        if (ar.kind == ArrowKind::Retrosynthetic) {
            xml.writeAttribute("ArrowheadHead", "Full");
            xml.writeAttribute("ArrowheadType", "Angle");
            xml.writeAttribute("ArrowShaftSpacing", "300");
        } else if (ar.kind == ArrowKind::HollowBlock) {
            xml.writeAttribute("ArrowheadHead", "Full");
            xml.writeAttribute("ArrowheadType", "Hollow");
            xml.writeAttribute("ArrowShaftSpacing", "600");
        } else if (ar.kind == ArrowKind::Equilibrium) {
            xml.writeAttribute("ArrowheadHead", "HalfLeft");
            xml.writeAttribute("ArrowheadTail", "HalfLeft");
            xml.writeAttribute("ArrowheadType", "Solid");
            xml.writeAttribute("ArrowShaftSpacing", "300");
        } else {
            const QString h = cdHead(ar.endTip), t = cdHead(ar.startTip);
            if (!h.isEmpty()) xml.writeAttribute("ArrowheadHead", h);
            if (!t.isEmpty()) xml.writeAttribute("ArrowheadTail", t);
            xml.writeAttribute("ArrowheadType", (ar.endTip == ArrowTipStyle::HollowOpen) ? "Hollow"
                                                : (ar.endTip == ArrowTipStyle::Chevron ? "Angle" : "Solid"));
        }

        if (ar.pattern == StrokePattern::Dashed) xml.writeAttribute("LineType", "Dashed");
        else if (ar.pattern == StrokePattern::Wavy) xml.writeAttribute("LineType", "Wavy");
        else if (ar.pattern == StrokePattern::NoGoCross) xml.writeAttribute("NoGo", "Cross");
        else if (ar.pattern == StrokePattern::NoGoSlash) xml.writeAttribute("NoGo", "Hash");
        if (ar.customLineWidthPt) xml.writeAttribute("LineWidth", QString::number(*ar.customLineWidthPt, 'f', 2));
        if (ar.customColor) xml.writeAttribute("color", QString::number(registerColor(*ar.customColor)));
        xml.writeEndElement(); // arrow

        QJsonObject aro;
        aro.insert("ep", QJsonArray{double(ar.p0.x), double(ar.p0.y), double(ar.p3.x), double(ar.p3.y)});
        aro.insert("bez", QJsonArray{double(ar.p0.x), double(ar.p0.y), double(ar.p1.x), double(ar.p1.y),
                                     double(ar.p2.x), double(ar.p2.y), double(ar.p3.x), double(ar.p3.y)});
        const ArrowKind stdArKind = (ar.kind == ArrowKind::Equilibrium || ar.kind == ArrowKind::Retrosynthetic ||
                                     ar.kind == ArrowKind::HollowBlock || ar.kind == ArrowKind::Resonance ||
                                     (ar.kind == ArrowKind::CircularArc && ar.arcAngleRad > 0.05f))
                                    ? ar.kind : ArrowKind::Straight;
        const StrokePattern stdArPat = (ar.pattern == StrokePattern::Dotted) ? StrokePattern::Solid : ar.pattern;
        auto stdDecodedTip = [&](ArrowTipStyle t) -> ArrowTipStyle {
            if (t == ArrowTipStyle::None) return ArrowTipStyle::None;
            if (t == ArrowTipStyle::FishhookLeft) return ArrowTipStyle::FishhookLeft;
            if (t == ArrowTipStyle::FishhookRight) return ArrowTipStyle::FishhookRight;
            if (ar.endTip == ArrowTipStyle::HollowOpen) return ArrowTipStyle::HollowOpen;
            if (ar.endTip == ArrowTipStyle::Chevron) return ArrowTipStyle::Chevron;
            return ArrowTipStyle::Full;
        };
        aro.insert("sk", int(stdArKind));
        aro.insert("spat", int(stdArPat));
        aro.insert("sst", int(stdDecodedTip(ar.startTip)));
        aro.insert("set", int(stdDecodedTip(ar.endTip)));
        aro.insert("k", int(ar.kind));
        aro.insert("pat", int(ar.pattern));
        aro.insert("st", int(ar.startTip));
        aro.insert("et", int(ar.endTip));
        if (ar.arcAngleRad > 1e-4f) {
            aro.insert("ang", double(ar.arcAngleRad));
            aro.insert("fl", ar.arcFlip);
            aro.insert("sang", double(ar.arcFlip ? -ar.arcAngleRad : ar.arcAngleRad));
        }
        if (ar.pusherDots > 0) aro.insert("pd", int(ar.pusherDots));
        if (std::abs(ar.headScale - 1.0f) > 1e-3f) aro.insert("hs", double(ar.headScale));
        if (ar.customLineWidthPt) aro.insert("lw", double(*ar.customLineWidthPt));
        extArrows.insert(QString::number(arXmlId), aro);
    }

    // 7. Standard <graphic> elements for Rectangles & Ovals (strict CDXML OvalType vs RectangleType!)
    for (const auto& bx : graph.boxes()) {
        const uint32_t bxXmlId = boxToXmlId[bx.id];
        const bool isOval = (bx.shapeKind == BoxShapeKind::Oval);
        xml.writeStartElement("graphic");
        xml.writeAttribute("id", QString::number(bxXmlId));
        xml.writeAttribute("BoundingBox", QString("%1 %2 %3 %4")
            .arg(bx.rect.minX, 0, 'f', 2).arg(bx.rect.minY, 0, 'f', 2)
            .arg(bx.rect.maxX, 0, 'f', 2).arg(bx.rect.maxY, 0, 'f', 2));
        xml.writeAttribute("GraphicType", isOval ? "Oval" : "Rectangle");

        QStringList styleTokens;
        if (!isOval && bx.shapeKind == BoxShapeKind::RoundedRect) styleTokens << "RoundEdge";
        if (bx.dashed || bx.pattern == StrokePattern::Dashed) styleTokens << "Dashed";
        if (bx.visualStyle == BoxVisualStyle::Shadowed) styleTokens << (isOval ? "Shadowed" : "Shadow");
        else if (bx.visualStyle == BoxVisualStyle::Shaded) styleTokens << "Shaded";
        if (bx.fillColor) styleTokens << "Filled";

        if (isOval) {
            if (!styleTokens.isEmpty()) xml.writeAttribute("OvalType", styleTokens.join(' '));
            Vec2 c = bx.rect.center();
            float rx = bx.rect.width() * 0.5f;
            float ry = bx.rect.height() * 0.5f;
            xml.writeAttribute("Center3D", QString("%1 %2 0").arg(c.x, 0, 'f', 2).arg(c.y, 0, 'f', 2));
            xml.writeAttribute("MajorAxisEnd3D", QString("%1 %2 0").arg(c.x + rx, 0, 'f', 2).arg(c.y, 0, 'f', 2));
            xml.writeAttribute("MinorAxisEnd3D", QString("%1 %2 0").arg(c.x, 0, 'f', 2).arg(c.y + ry, 0, 'f', 2));
        } else {
            if (styleTokens.isEmpty()) styleTokens << "Plain";
            xml.writeAttribute("RectangleType", styleTokens.join(' '));
            if (bx.shapeKind == BoxShapeKind::RoundedRect) {
                xml.writeAttribute("CornerRadius", QString::number(int(std::round(bx.cornerRadiusPt * 100.0f))));
            }
        }
        xml.writeAttribute("LineWidth", QString::number(bx.lineWidthPt, 'f', 2));
        xml.writeAttribute("color", QString::number(registerColor(bx.borderColor)));
        xml.writeEndElement(); // graphic

        QJsonObject bxo;
        const BoxVisualStyle stdBxStyle = (bx.dashed || bx.pattern == StrokePattern::Dashed)
            ? BoxVisualStyle::Dashed : bx.visualStyle;
        const StrokePattern stdBxPat = (bx.dashed || bx.pattern == StrokePattern::Dashed)
            ? StrokePattern::Dashed : StrokePattern::Solid;
        bxo.insert("sshp", int(bx.shapeKind));
        bxo.insert("ssty", int(stdBxStyle));
        bxo.insert("spat", int(stdBxPat));
        bxo.insert("shape", int(bx.shapeKind));
        bxo.insert("style", int(bx.visualStyle));
        bxo.insert("cr", double(bx.cornerRadiusPt));
        bxo.insert("lw", double(bx.lineWidthPt));
        bxo.insert("pat", int(bx.pattern));
        bxo.insert("rgba", rgbaToJson(bx.borderColor));
        if (bx.fillColor) bxo.insert("fill", rgbaToJson(*bx.fillColor));
        extBoxes.insert(QString::number(bxXmlId), bxo);
    }

    // 8. Standard <curve> elements for PenCurves (use exact pre-registered blended fill color!)
    for (const auto& cv : graph.curves()) {
        if (cv.anchors.size() < 2) continue;
        const uint32_t cvXmlId = curveToXmlId[cv.id];
        PenCurve cdCv = cv;
        if (cv.fill != FillStyle::None) cdCv.closed = true;
        auto cdPoly = samplePenCurvePolyline(cdCv, 8);
        if (cdCv.closed && cdPoly.size() > 3) cdPoly.pop_back();
        if (cdPoly.size() >= 2) {
            xml.writeStartElement("curve");
            xml.writeAttribute("id", QString::number(cvXmlId));
            QStringList cps;
            for (const Vec2& p : cdPoly) {
                const QString xy = QString("%1 %2").arg(p.x, 0, 'f', 2).arg(p.y, 0, 'f', 2);
                cps << xy << xy << xy;
            }
            const ColorRGBA strokeCol = (cv.fill != FillStyle::None && cv.fillColor)
                ? blendOverWhiteCdxml(*cv.fillColor)
                : cv.color;
            xml.writeAttribute("color", QString::number(registerColor(strokeCol)));
            int ct = cdCv.closed ? 1 : 0;
            if (cv.pattern == StrokePattern::Dashed) ct |= 2;
            if (!cdCv.closed && cv.endTip != ArrowTipStyle::None) ct |= 8;
            if (!cdCv.closed && cv.startTip != ArrowTipStyle::None) ct |= 16;
            if (cv.fill == FillStyle::Solid) ct |= 128;
            if (cv.fill == FillStyle::Shaded || cv.fill == FillStyle::Faded) ct |= 256;
            xml.writeAttribute("CurveType", QString::number(ct));
            if (cv.fill == FillStyle::Shaded || cv.fill == FillStyle::Faded) xml.writeAttribute("FillType", "Shaded");
            else if (cv.fill == FillStyle::Solid) xml.writeAttribute("FillType", "Solid");
            if (cv.pattern == StrokePattern::Dashed) xml.writeAttribute("LineType", "Dashed");
            if (!cdCv.closed && cv.endTip != ArrowTipStyle::None) xml.writeAttribute("ArrowheadHead", cdHead(cv.endTip));
            if (!cdCv.closed && cv.startTip != ArrowTipStyle::None) xml.writeAttribute("ArrowheadTail", cdHead(cv.startTip));
            if (!cdCv.closed && (cv.endTip != ArrowTipStyle::None || cv.startTip != ArrowTipStyle::None)) {
                xml.writeAttribute("ArrowheadType", "Solid");
            }
            xml.writeAttribute("CurvePoints", cps.join(' '));
            xml.writeEndElement(); // curve
        }

        QJsonObject cvo;
        QJsonArray pts;
        for (const Vec2& p : cv.anchors) { pts.append(double(p.x)); pts.append(double(p.y)); }
        cvo.insert("pts", pts);
        if (cdPoly.size() >= 2) {
            Rect2D sbox{cdPoly[0].x, cdPoly[0].y, cdPoly[0].x, cdPoly[0].y};
            Vec2 sumP{0.0f, 0.0f};
            for (const Vec2& p : cdPoly) { sbox.include(p); sumP += p; }
            Vec2 scent = sumP / float(cdPoly.size());
            Vec2 smid = cdPoly[cdPoly.size() / 2];
            cvo.insert("sbox", rectToJson(sbox));
            cvo.insert("scent", QJsonArray{double(scent.x), double(scent.y)});
            cvo.insert("smid", QJsonArray{double(smid.x), double(smid.y)});
        }
        cvo.insert("sm", cv.smoothSpline);
        cvo.insert("cl", cv.closed);
        cvo.insert("pat", int(cv.pattern));
        cvo.insert("st", int(cv.startTip));
        cvo.insert("et", int(cv.endTip));
        if (std::abs(cv.headScale - 1.0f) > 1e-3f) cvo.insert("hs", double(cv.headScale));
        cvo.insert("lw", double(cv.lineWidthPt));
        cvo.insert("rgba", rgbaToJson(cv.color));
        if (cv.fill != FillStyle::None) {
            cvo.insert("fill", int(cv.fill));
            if (cv.fillColor) cvo.insert("fillRgba", rgbaToJson(*cv.fillColor));
            if (cv.hideOutline) cvo.insert("noOut", true);
        }
        extCurves.insert(QString::number(cvXmlId), cvo);
    }

    // 9. Standard <graphic GraphicType="Bracket"> elements
    for (const auto& br : graph.brackets()) {
        const uint32_t brXmlId = bracketToXmlId[br.id];
        xml.writeStartElement("graphic");
        xml.writeAttribute("id", QString::number(brXmlId));
        xml.writeAttribute("BoundingBox", QString("%1 %2 %3 %4")
            .arg(br.rect.minX, 0, 'f', 2).arg(br.rect.minY, 0, 'f', 2)
            .arg(br.rect.maxX, 0, 'f', 2).arg(br.rect.maxY, 0, 'f', 2));
        xml.writeAttribute("GraphicType", "Bracket");
        QString bType = "SquarePair";
        if (br.style == BracketStyle::Curly) bType = "CurlyPair";
        else if (br.style == BracketStyle::Round) bType = "RoundPair";
        xml.writeAttribute("BracketType", bType);
        xml.writeAttribute("LineWidth", QString::number(br.lineWidthPt, 'f', 2));
        xml.writeAttribute("color", QString::number(registerColor(br.color)));
        xml.writeEndElement(); // graphic

        QJsonObject bro;
        bro.insert("sst", int(br.style));
        bro.insert("st", int(br.style));
        if (!br.topRightSuperscript.empty()) bro.insert("sup", QString::fromStdString(br.topRightSuperscript));
        if (!br.bottomRightSubscript.empty()) bro.insert("sub", QString::fromStdString(br.bottomRightSubscript));
        bro.insert("lw", double(br.lineWidthPt));
        bro.insert("rgba", rgbaToJson(br.color));
        extBrackets.insert(QString::number(brXmlId), bro);
    }

    // 10. Standard <t> captions with registered font IDs and BoundingBox
    for (const auto& cap : graph.captions()) {
        if (stripChemMarkup(cap.text).empty()) continue;
        const uint32_t capXmlId = captionToXmlId[cap.id];
        const int fId = registerFont(cap.fontFamily);
        const int cIdx = registerColor(cap.color);
        Rect2D capBox = estimateCaptionWorldBounds(cap, style.fontFamily, true);
        QString capLineStarts;
        if (cap.wrapWidthPt > 0.5f) {
            const CaptionLayout capLay = layoutTextCaption(cap, style.fontFamily, true);
            if (capLay.lines.size() > 1) {
                // Reconstruct exact UTF-16 character offsets in the serialized plain text for soft-wrapped lines
                QString fullPlain;
                const QStringList rawParas = QString::fromStdString(cap.text).split('\n');
                for (int pi = 0; pi < rawParas.size(); ++pi) {
                    if (pi > 0) fullPlain += QLatin1Char('\n');
                    auto runs = parseChemRichTextLine(rawParas[pi].toStdString(), cap.bold, cap.italic, cap.scriptMode, cap.autoFormulaSubscript);
                    for (const auto& r : runs) fullPlain += QString::fromStdString(r.utf8Text);
                }
                QStringList starts;
                qsizetype cursor = 0;
                for (size_t li = 0; li < capLay.lines.size(); ++li) {
                    QString lnText;
                    for (const auto& run : capLay.lines[li].runs) lnText += QString::fromStdString(run.utf8Text);
                    if (li > 0) {
                        if (cursor < fullPlain.size() && fullPlain[cursor] == QChar('\n')) {
                            ++cursor; // Consume exactly one paragraph break so blank paragraphs advance uniquely
                        } else {
                            while (cursor < fullPlain.size() && (fullPlain[cursor] == QChar(' ') || fullPlain[cursor] == QChar('\t'))) {
                                ++cursor;
                            }
                        }
                        if (cursor > 0 && cursor <= fullPlain.size()) {
                            starts << QString::number(cursor);
                        }
                    }
                    if (!lnText.isEmpty()) {
                        qsizetype found = fullPlain.indexOf(lnText, cursor);
                        if (found >= 0) cursor = found + lnText.size();
                    }
                }
                if (!starts.isEmpty()) capLineStarts = starts.join(QLatin1Char(' '));
            }
        }
        writeStyledTextElement(xml, capXmlId, cap.pos, capBox, cap.text, fId, cap.fontSizePt, cIdx,
                               cap.bold, cap.italic, cap.scriptMode, cap.autoFormulaSubscript, cap.angleRad,
                               cap.wrapWidthPt, capLineStarts);

        QJsonObject co;
        co.insert("txt", QString::fromStdString(cap.text));
        co.insert("stxt", QString::fromStdString(stripChemMarkup(cap.text)));
        co.insert("p", QJsonArray{double(cap.pos.x), double(cap.pos.y)});
        co.insert("sz", double(cap.fontSizePt));
        if (std::abs(cap.angleRad) > 1e-4f) co.insert("ang", double(cap.angleRad));
        if (cap.wrapWidthPt > 0.5f) {
            co.insert("ww", double(cap.wrapWidthPt));
            co.insert("sww", qint64(std::max<long>(12L, std::lround(double(cap.wrapWidthPt)))));
        }
        if (cap.boxHeightPt > 0.5f) co.insert("bh", double(cap.boxHeightPt));
        if (!cap.fontFamily.empty()) co.insert("fn", QString::fromStdString(cap.fontFamily));
        co.insert("sb", cap.bold);
        co.insert("si", cap.italic);
        if (cap.bold) co.insert("b", true);
        if (cap.italic) co.insert("i", true);
        if (cap.scriptMode != TextScriptMode::Normal) co.insert("sc", int(cap.scriptMode));
        co.insert("as", cap.autoFormulaSubscript);
        co.insert("rgba", rgbaToJson(cap.color));
        if (cap.ownerKind != CaptionOwnerKind::None && cap.ownerId != 0) {
            uint32_t ownerXmlId = 0;
            if (cap.ownerKind == CaptionOwnerKind::StereoAtom && atomToXmlId.count(cap.ownerId)) ownerXmlId = atomToXmlId[cap.ownerId];
            else if (cap.ownerKind == CaptionOwnerKind::StereoBond && bondToXmlId.count(cap.ownerId)) ownerXmlId = bondToXmlId[cap.ownerId];
            else if ((cap.ownerKind == CaptionOwnerKind::ArrowAbove || cap.ownerKind == CaptionOwnerKind::ArrowBelow) &&
                     arrowToXmlId.count(cap.ownerId)) ownerXmlId = arrowToXmlId[cap.ownerId];
            if (ownerXmlId != 0) {
                co.insert("ok", int(cap.ownerKind));
                co.insert("oid", qint64(ownerXmlId));
                co.insert("off", QJsonArray{double(cap.localOffsetPt.x), double(cap.localOffsetPt.y)});
                co.insert("at", cap.isAutoText);
                co.insert("co", cap.hasCustomOffset);
            }
        }
        extCaptions.insert(QString::number(capXmlId), co);
    }

    // 11. Standard <tlcplate> with all 4 corner coordinates (strictly monotonic IDs)
    for (const auto& tp : graph.tlcPlates()) {
        const uint32_t tlcXmlId = allocId();
        tlcToXmlId[tp.id] = tlcXmlId;
        const int nLanes = std::max(1, tp.numLanes);
        xml.writeStartElement("tlcplate");
        xml.writeAttribute("id", QString::number(tlcXmlId));
        xml.writeAttribute("BoundingBox", QString("%1 %2 %3 %4")
            .arg(tp.rect.minX, 0, 'f', 2).arg(tp.rect.minY, 0, 'f', 2)
            .arg(tp.rect.maxX, 0, 'f', 2).arg(tp.rect.maxY, 0, 'f', 2));
        xml.writeAttribute("TopLeft", QString("%1 %2").arg(tp.rect.minX, 0, 'f', 2).arg(tp.rect.minY, 0, 'f', 2));
        xml.writeAttribute("TopRight", QString("%1 %2").arg(tp.rect.maxX, 0, 'f', 2).arg(tp.rect.minY, 0, 'f', 2));
        xml.writeAttribute("BottomRight", QString("%1 %2").arg(tp.rect.maxX, 0, 'f', 2).arg(tp.rect.maxY, 0, 'f', 2));
        xml.writeAttribute("BottomLeft", QString("%1 %2").arg(tp.rect.minX, 0, 'f', 2).arg(tp.rect.maxY, 0, 'f', 2));
        xml.writeAttribute("OriginFraction", QString::number(std::clamp(1.0f - tp.baselineRatio, 0.01f, 0.99f), 'f', 6));
        xml.writeAttribute("SolventFrontFraction", QString::number(std::clamp(tp.solventFrontRatio, 0.01f, 0.99f), 'f', 6));
        xml.writeAttribute("ShowBorders", "yes");
        xml.writeAttribute("ShowOrigin", "yes");
        xml.writeAttribute("ShowSolventFront", "yes");
        for (int li = 0; li < nLanes; ++li) {
            xml.writeStartElement("tlclane");
            xml.writeAttribute("id", QString::number(allocId()));
            for (const auto& sp : tp.spots) {
                if (sp.laneIndex != li) continue;
                xml.writeStartElement("tlcspot");
                xml.writeAttribute("id", QString::number(allocId()));
                xml.writeAttribute("Rf", QString::number(sp.rf, 'f', 6));
                xml.writeAttribute("Width", QString::number(sp.radiusPt * 2.0f, 'f', 2));
                xml.writeAttribute("Height", QString::number(sp.radiusPt * 2.0f, 'f', 2));
                xml.writeAttribute("Tail", QString::number(sp.tailing, 'f', 2));
                xml.writeAttribute("ShowRf", (tp.showRfLabels && sp.showRf) ? "yes" : "no");
                xml.writeAttribute("CurveType", sp.hollowUv ? "0" : "128");
                int spColIdx = registerColor(sp.color);
                if (spColIdx != 3) xml.writeAttribute("color", QString::number(spColIdx));
                xml.writeEndElement(); // tlcspot
            }
            xml.writeEndElement(); // tlclane
        }
        xml.writeEndElement(); // tlcplate

        QJsonObject tpo;
        tpo.insert("rect", rectToJson(tp.rect));
        tpo.insert("lanes", nLanes);
        tpo.insert("base", double(tp.baselineRatio));
        tpo.insert("front", double(tp.solventFrontRatio));
        tpo.insert("showRf", tp.showRfLabels);
        tpo.insert("eluent", QString::fromStdString(tp.eluentText));
        QJsonArray lArr;
        for (int li = 0; li < nLanes; ++li) {
            lArr.append((li < int(tp.laneCaptions.size())) ? QString::fromStdString(tp.laneCaptions[size_t(li)]) : QString());
        }
        tpo.insert("laneCaptions", lArr);
        QJsonArray sArr;
        for (int li = 0; li < nLanes; ++li) {
            for (const auto& sp : tp.spots) {
                if (sp.laneIndex != li) continue;
                QJsonObject so;
                so.insert("lane", sp.laneIndex);
                so.insert("rf", double(sp.rf));
                so.insert("rfDec", sp.rfDecimals);
                so.insert("r", double(sp.radiusPt));
                so.insert("tail", double(sp.tailing));
                so.insert("uv", sp.hollowUv);
                so.insert("showRf", sp.showRf);
                so.insert("rgba", rgbaToJson(sp.color));
                sArr.append(so);
            }
        }
        tpo.insert("spots", sArr);
        extTlcs.insert(QString::number(tlcXmlId), tpo);
    }

    // 12. Reaction Stoichiometry Tables: Standard visible CDXML <group> (lines + styled <t> cells)
    //     + ONE hidden persistent <objecttag Name="JChemDraftStoichiometryTableV1"> carrying exact fallback IDs!
    //     External CDXML editors render the table cleanly; JChemDraft restores the full editable table with zero
    //     orphaned duplicates and zero deletion of user-added artwork inside the group!
    for (const auto& st : graph.stoichiometryTables()) {
        const std::string fontFam = st.fontFamily.empty() ? defFam : st.fontFamily;
        const int fId = registerFont(fontFam);
        const int bColIdx = registerColor(st.borderColor);
        const int tColIdx = registerColor(st.textColor);
        StoichiometryTableLayout lay = computeStoichiometryTableLayout(st, fontFam);

        // Pre-allocate strictly monotonic XML IDs in EXACT document emission order!
        const uint32_t grpXmlId = allocId();
        const uint32_t tagXmlId = allocId();

        struct LineSpec { Vec2 a; Vec2 b; float lw; uint32_t xmlId; };
        std::vector<LineSpec> lineSpecs;
        std::vector<uint32_t> fbLineIds;
        auto planLine = [&](Vec2 a, Vec2 b, float lw) {
            uint32_t id = allocId();
            lineSpecs.push_back({a, b, lw, id});
            fbLineIds.push_back(id);
        };
        const Rect2D& r = lay.outerRect;
        planLine({r.minX, r.minY}, {r.maxX, r.minY}, st.borderWidthPt);
        planLine({r.minX, r.maxY}, {r.maxX, r.maxY}, st.borderWidthPt);
        planLine({r.minX, r.minY}, {r.minX, r.maxY}, st.borderWidthPt);
        planLine({r.maxX, r.minY}, {r.maxX, r.maxY}, st.borderWidthPt);
        for (size_t ci = 1; ci + 1 < lay.colX.size(); ++ci) {
            float lw = (ci == lay.productsSplitColIdx) ? (st.borderWidthPt * 1.12f) : st.borderWidthPt;
            planLine({lay.colX[ci], r.minY}, {lay.colX[ci], r.maxY}, lw);
        }

        std::vector<uint32_t> fbTextIds;
        const uint32_t hdrReactId = allocId();
        const uint32_t hdrProdId = allocId();
        fbTextIds.push_back(hdrReactId);
        fbTextIds.push_back(hdrProdId);

        const size_t numCols = (lay.colX.size() >= 2) ? (lay.colX.size() - 1) : 0;
        std::vector<std::pair<size_t, uint32_t>> cellSpecs;
        for (size_t idx = 0; idx < lay.cells.size(); ++idx) {
            const auto& cell = lay.cells[idx];
            if (cell.markupText.empty() || numCols == 0) continue;
            size_t row = idx / numCols;
            if (row >= lay.rowBaselineY.size()) continue;
            if (stripChemMarkup(cell.markupText).empty()) continue;
            uint32_t cid = allocId();
            cellSpecs.emplace_back(idx, cid);
            fbTextIds.push_back(cid);
        }

        xml.writeStartElement("group");
        xml.writeAttribute("id", QString::number(grpXmlId));
        xml.writeAttribute("BoundingBox", QString("%1 %2 %3 %4")
            .arg(lay.totalBoundsWithHeaders.minX, 0, 'f', 2).arg(lay.totalBoundsWithHeaders.minY, 0, 'f', 2)
            .arg(lay.totalBoundsWithHeaders.maxX, 0, 'f', 2).arg(lay.totalBoundsWithHeaders.maxY, 0, 'f', 2));

        // Hidden persistent <objecttag> carrying full editable table state + exact generated fallback XML IDs
        xml.writeStartElement("objecttag");
        xml.writeAttribute("id", QString::number(tagXmlId));
        xml.writeAttribute("TagType", "String");
        xml.writeAttribute("Name", "JChemDraftStoichiometryTableV1");
        xml.writeAttribute("Persistent", "yes");
        xml.writeAttribute("Visible", "no");
        xml.writeAttribute("Value", encodeStoichTableJson(st, lay.totalBoundsWithHeaders,
                                                          atomToXmlId, arrowToXmlId, curveToXmlId, captionToXmlId,
                                                          fbLineIds, fbTextIds));
        xml.writeEndElement(); // objecttag

        // Emit pre-planned outer border & vertical column divider lines (including explicit white if bColIdx == 2!)
        for (const auto& ls : lineSpecs) {
            xml.writeStartElement("graphic");
            xml.writeAttribute("id", QString::number(ls.xmlId));
            xml.writeAttribute("BoundingBox", QString("%1 %2 %3 %4")
                .arg(ls.a.x, 0, 'f', 2).arg(ls.a.y, 0, 'f', 2)
                .arg(ls.b.x, 0, 'f', 2).arg(ls.b.y, 0, 'f', 2));
            xml.writeAttribute("GraphicType", "Line");
            xml.writeAttribute("ArrowType", "NoHead");
            xml.writeAttribute("LineWidth", QString::number(ls.lw, 'f', 2));
            if (bColIdx != 3) xml.writeAttribute("color", QString::number(bColIdx));
            xml.writeEndElement();
        }

        // Visible tracked italic section headers ("R e a c t a n t s", "P r o d u c t s") matching canvas spacing
        writeStyledTextElement(xml, hdrReactId, {lay.reactantsHeaderX, lay.headerBaselineY},
                               {lay.reactantsHeaderX, lay.headerBaselineY - lay.headerFontSizePt,
                                lay.reactantsHeaderX + lay.headerFontSizePt * 7.2f, lay.headerBaselineY},
                               "<i>R e a c t a n t s</i>", fId, lay.headerFontSizePt, tColIdx,
                               false, true, TextScriptMode::Normal, false);
        writeStyledTextElement(xml, hdrProdId, {lay.productsHeaderX, lay.headerBaselineY},
                               {lay.productsHeaderX, lay.headerBaselineY - lay.headerFontSizePt,
                                lay.productsHeaderX + lay.headerFontSizePt * 6.5f, lay.headerBaselineY},
                               "<i>P r o d u c t s</i>", fId, lay.headerFontSizePt, tColIdx,
                               false, true, TextScriptMode::Normal, false);

        // Visible styled cells
        for (const auto& [idx, cid] : cellSpecs) {
            const auto& cell = lay.cells[idx];
            size_t row = idx / numCols;
            Vec2 basePt{cell.cellRect.minX + lay.cellPadXPt, lay.rowBaselineY[row]};
            writeStyledTextElement(xml, cid, basePt, cell.cellRect, cell.markupText, fId, lay.fontSizePt,
                                   tColIdx, false, false, TextScriptMode::Normal, false);
        }

        xml.writeEndElement(); // group
    }

    // 12b. Standard CDXML 1.0 <embeddedobject> elements for raster images (hex-encoded PNG/JPEG + preserved alternate blobs)
    auto bytesToUpperHex = [](const std::vector<uint8_t>& bytes) -> QString {
        static constexpr char kHex[] = "0123456789ABCDEF";
        QString out;
        out.resize(qsizetype(bytes.size() * 2));
        QChar* dst = out.data();
        for (size_t i = 0; i < bytes.size(); ++i) {
            const uint8_t b = bytes[i];
            dst[i * 2]     = QChar::fromLatin1(kHex[(b >> 4) & 0x0Fu]);
            dst[i * 2 + 1] = QChar::fromLatin1(kHex[b & 0x0Fu]);
        }
        return out;
    };
    auto replayPreservedObjectTagXml = [&](const std::string& rawXml) -> bool {
        if (rawXml.empty()) return false;
        const QByteArray bytes = QByteArray::fromStdString(rawXml);
        // Pass 1: allocate fresh document-unique IDs for the root <objecttag> and every nested element ID.
        std::unordered_map<std::string, std::string> idRemap;
        {
            QXmlStreamReader scan(bytes);
            int depth = 0;
            bool sawRoot = false;
            while (!scan.atEnd()) {
                scan.readNext();
                if (scan.hasError()) return false;
                if (scan.isStartElement()) {
                    if (!sawRoot) {
                        if (scan.name() != QLatin1String("objecttag")) return false;
                        sawRoot = true;
                    }
                    for (const QXmlStreamAttribute& attr : scan.attributes()) {
                        if (attr.namespaceUri().isEmpty() && attr.name() == QLatin1String("id")) {
                            const std::string oldId = attr.value().toString().trimmed().toStdString();
                            if (!oldId.empty() && idRemap.find(oldId) == idRemap.end()) {
                                idRemap.emplace(oldId, std::to_string(allocId()));
                            }
                        }
                    }
                    ++depth;
                } else if (scan.isEndElement() && depth > 0) {
                    --depth;
                }
            }
            if (scan.hasError() || !sawRoot || depth != 0) return false;
        }

        auto isSingleIdRefAttr = [](QStringView name) -> bool {
            return name == u"B" || name == u"E" || name == u"SupersededBy" ||
                   name == u"ObjectID" || name == u"BondID" || name == u"NodeID" ||
                   name == u"GraphicID" || name == u"AtomID" || name == u"TextID" ||
                   name == u"TargetID" || name == u"SourceID" || name == u"ParentID";
        };
        auto isIdListRefAttr = [](QStringView name) -> bool {
            return name == u"BracketedObjectIDs" || name == u"ReferencedObjects" ||
                   name == u"BondOrdering" || name == u"Attachments";
        };

        // Pass 2: replay qualified names, namespaces, remapped IDs/references, CDATA, and significant whitespace.
        QXmlStreamReader xr(bytes);
        int depth = 0;
        bool sawRoot = false;
        while (!xr.atEnd()) {
            xr.readNext();
            if (xr.hasError()) return false;
            if (xr.isStartElement()) {
                if (!sawRoot) {
                    if (xr.name() != QLatin1String("objecttag")) return false;
                    sawRoot = true;
                }
                xml.writeStartElement(xr.qualifiedName().toString());
                for (const auto& ns : xr.namespaceDeclarations()) {
                    if (ns.prefix().isEmpty()) {
                        xml.writeDefaultNamespace(ns.namespaceUri().toString());
                    } else {
                        xml.writeNamespace(ns.namespaceUri().toString(), ns.prefix().toString());
                    }
                }
                for (const QXmlStreamAttribute& attr : xr.attributes()) {
                    const QString qAttrName = attr.qualifiedName().toString();
                    const QString rawVal = attr.value().toString();
                    const bool isUnprefixed = attr.namespaceUri().isEmpty();
                    if (isUnprefixed && attr.name() == QLatin1String("id")) {
                        const std::string oldId = rawVal.trimmed().toStdString();
                        auto it = idRemap.find(oldId);
                        xml.writeAttribute(qAttrName, it != idRemap.end()
                            ? QString::fromStdString(it->second)
                            : QString::number(allocId()));
                    } else if (isUnprefixed && isSingleIdRefAttr(attr.name())) {
                        auto it = idRemap.find(rawVal.trimmed().toStdString());
                        xml.writeAttribute(qAttrName, it != idRemap.end()
                            ? QString::fromStdString(it->second)
                            : rawVal);
                    } else if (isUnprefixed && isIdListRefAttr(attr.name())) {
                        const QStringList toks = rawVal.split(QLatin1Char(' '), Qt::SkipEmptyParts);
                        QStringList remapped;
                        remapped.reserve(toks.size());
                        for (const QString& tok : toks) {
                            auto it = idRemap.find(tok.toStdString());
                            remapped.push_back(it != idRemap.end() ? QString::fromStdString(it->second) : tok);
                        }
                        xml.writeAttribute(qAttrName, remapped.join(QLatin1Char(' ')));
                    } else {
                        xml.writeAttribute(qAttrName, rawVal);
                    }
                }
                ++depth;
            } else if (xr.isCDATA() && depth > 0) {
                xml.writeCDATA(xr.text().toString());
            } else if (xr.isCharacters() && depth > 0) {
                const QString txt = xr.text().toString();
                if (!txt.isEmpty()) xml.writeCharacters(txt);
            } else if (xr.isEndElement() && depth > 0) {
                xml.writeEndElement();
                --depth;
            }
        }
        if (xr.hasError() || !sawRoot || depth != 0) return false;
        return true;
    };

    if (!omitImages) {
        for (const auto& im : graph.images()) {
            if (!im.blob) continue;
            const bool hasPrimary = !im.blob->encodedBytes.empty();
            const bool hasPreserved = !im.blob->preservedCdxmlRawAttrs.empty();
            const bool hasTags = !im.blob->preservedObjectTagsXml.empty();
            if (!hasPrimary && !hasPreserved && !hasTags) continue;

            const uint32_t imgXmlId = allocId();
            xml.writeStartElement("embeddedobject");
            for (const auto& [pref, uri] : im.blob->preservedCdxmlNamespaces) {
                if (!pref.empty() && !uri.empty()) {
                    xml.writeNamespace(QString::fromStdString(uri), QString::fromStdString(pref));
                }
            }
            xml.writeAttribute("id", QString::number(imgXmlId));
            xml.writeAttribute("BoundingBox", QString("%1 %2 %3 %4")
                .arg(im.rect.minX, 0, 'f', 2).arg(im.rect.minY, 0, 'f', 2)
                .arg(im.rect.maxX, 0, 'f', 2).arg(im.rect.maxY, 0, 'f', 2));
            if (im.zOrder != 0) {
                xml.writeAttribute("Z", QString::number(int(im.zOrder)));
            }
            if (std::abs(im.rotationDeg) >= 1e-3f) {
                long rotFixed = std::lround(double(im.rotationDeg) * 65536.0);
                xml.writeAttribute("RotationAngle", QString::number(rotFixed));
            }
            if (im.customColor) {
                xml.writeAttribute("color", QString::number(registerColor(*im.customColor)));
            }
            if (im.customBgColor) {
                xml.writeAttribute("bgcolor", QString::number(registerColor(*im.customBgColor)));
            }

            QString primaryAttr;
            if (hasPrimary) {
                primaryAttr = (im.blob->format == "JPEG") ? QStringLiteral("JPEG") : QStringLiteral("PNG");
                xml.writeAttribute(primaryAttr, bytesToUpperHex(im.blob->encodedBytes));
            }

            std::unordered_set<std::string> emittedAttrKey = {
                "id", "boundingbox", "z", "rotationangle", "color", "bgcolor"
            };
            if (!primaryAttr.isEmpty()) emittedAttrKey.insert(primaryAttr.toLower().toStdString());

            for (const auto& [k, v] : im.blob->preservedCdxmlRawAttrs) {
                QString qk = QString::fromStdString(k);
                const std::string dedupKey = qk.contains(QLatin1Char(':'))
                    ? qk.toStdString()
                    : qk.toLower().toStdString();
                if (dedupKey.empty() || !emittedAttrKey.insert(dedupKey).second) continue;
                xml.writeAttribute(qk, QString::fromStdString(v));
            }
            for (const std::string& tagXml : im.blob->preservedObjectTagsXml) {
                if (!replayPreservedObjectTagXml(tagXml)) {
                    if (outOk) *outOk = false;
                    return {};
                }
            }
            xml.writeEndElement(); // embeddedobject

            QJsonObject imo;
            const float clampedOp = std::clamp(im.opacity, 0.0f, 1.0f);
            if (clampedOp < 1.0f) imo.insert("op", double(clampedOp));
            if (!im.lockAspectRatio) imo.insert("la", false);
            if (!imo.isEmpty()) extImages.insert(QString::number(imgXmlId), imo);
        }
    }

    // 13. Symbols & Orbitals (standard CDXML <graphic GraphicType="Symbol"> where supported + lossless metadata in JChemDraftExtensionV1)
    auto cdxmlSymbolTypeName = [](ChemSymbolKind k) -> const char* {
        switch (k) {
            case ChemSymbolKind::PlusCircle:    return "CirclePlus";
            case ChemSymbolKind::MinusCircle:   return "CircleMinus";
            case ChemSymbolKind::RadicalDot:    return "Electron";
            case ChemSymbolKind::LonePairDots:  return "LonePair";
            case ChemSymbolKind::DoubleDagger:  return "DoubleDagger";
            case ChemSymbolKind::RadicalCation: return "RadicalCation";
            case ChemSymbolKind::RadicalAnion:  return "RadicalAnion";
            default:                            return nullptr;
        }
    };
    for (const auto& sym : graph.symbols()) {
        uint32_t symXmlId = 0;
        if (const char* symType = cdxmlSymbolTypeName(sym.kind)) {
            symXmlId = allocId();
            const float halfR = std::max(2.0f, sym.sizePt * 0.42f);
            xml.writeStartElement("graphic");
            xml.writeAttribute("id", QString::number(symXmlId));
            // CDXML GraphicType="Symbol" BoundingBox encodes center first (x1 y1) and radius/size reference second (x2 y2)
            xml.writeAttribute("BoundingBox", QString("%1 %2 %3 %4")
                .arg(sym.pos.x, 0, 'f', 2).arg(sym.pos.y, 0, 'f', 2)
                .arg(sym.pos.x + halfR, 0, 'f', 2).arg(sym.pos.y, 0, 'f', 2));
            xml.writeAttribute("GraphicType", "Symbol");
            xml.writeAttribute("SymbolType", QLatin1String(symType));
            xml.writeAttribute("LineWidth", QString::number(sym.lineWidthPt, 'f', 2));
            xml.writeAttribute("color", QString::number(registerColor(sym.color)));
            xml.writeEndElement(); // graphic
        }
        QJsonObject so;
        if (symXmlId != 0) so.insert("xid", qint64(symXmlId));
        so.insert("k", int(sym.kind));
        so.insert("p", QJsonArray{double(sym.pos.x), double(sym.pos.y)});
        if (sym.attachedAtomId != 0 && atomToXmlId.count(sym.attachedAtomId)) {
            so.insert("atom", qint64(atomToXmlId[sym.attachedAtomId]));
            so.insert("off", QJsonArray{double(sym.offsetFromAtom.x), double(sym.offsetFromAtom.y)});
            if (sym.attachedElementOccurrence >= 0 && !sym.attachedElementSymbol.empty()) {
                so.insert("elOcc", int(sym.attachedElementOccurrence));
                so.insert("elSym", QString::fromStdString(sym.attachedElementSymbol));
                so.insert("elOff", QJsonArray{double(sym.attachedElementRelOffsetPt.x), double(sym.attachedElementRelOffsetPt.y)});
                if (sym.attachedLabelWasReversed) so.insert("elRev", true);
            }
        }
        so.insert("ang", double(sym.angleRad));
        so.insert("sz", double(sym.sizePt));
        so.insert("lw", double(sym.lineWidthPt));
        so.insert("rgba", rgbaToJson(sym.color));
        extSymbols.append(so);
    }
    for (const auto& ob : graph.orbitals()) {
        QJsonObject oo;
        oo.insert("k", int(ob.kind));
        oo.insert("p", QJsonArray{double(ob.center.x), double(ob.center.y)});
        oo.insert("ang", double(ob.angleRad));
        oo.insert("len", double(ob.lengthPt));
        oo.insert("sh", ob.shaded);
        oo.insert("pm", int(ob.phaseMask));
        oo.insert("pos", rgbaToJson(ob.posColor));
        oo.insert("neg", rgbaToJson(ob.negColor));
        oo.insert("out", rgbaToJson(ob.outlineColor));
        extOrbitals.append(oo);
    }

    xml.writeEndElement(); // page

    // 14. Root <CDXML>-level hidden persistent <objecttag Name="JChemDraftExtensionV1"> (official CDXML SDK parent!)
    QJsonObject extRoot;
    extRoot.insert("v", 1);
    if (!extAtoms.isEmpty()) extRoot.insert("atoms", extAtoms);
    if (!extBonds.isEmpty()) extRoot.insert("bonds", extBonds);
    if (!extArrows.isEmpty()) extRoot.insert("arrows", extArrows);
    if (!extCurves.isEmpty()) extRoot.insert("curves", extCurves);
    if (!extBoxes.isEmpty()) extRoot.insert("boxes", extBoxes);
    if (!extBrackets.isEmpty()) extRoot.insert("brackets", extBrackets);
    if (!extCaptions.isEmpty()) extRoot.insert("captions", extCaptions);
    if (!extTlcs.isEmpty()) extRoot.insert("tlcs", extTlcs);
    if (!extRingFills.isEmpty()) extRoot.insert("ringFills", extRingFills);
    if (!extImages.isEmpty()) extRoot.insert("images", extImages);
    if (!extSymbols.isEmpty()) extRoot.insert("symbols", extSymbols);
    if (!extOrbitals.isEmpty()) extRoot.insert("orbitals", extOrbitals);

    if (extRoot.size() > 1) {
        xml.writeStartElement("objecttag");
        xml.writeAttribute("id", QString::number(allocId()));
        xml.writeAttribute("TagType", "String");
        xml.writeAttribute("Name", "JChemDraftExtensionV1");
        xml.writeAttribute("Persistent", "yes");
        xml.writeAttribute("Visible", "no");
        xml.writeAttribute("Value", QString::fromUtf8(QJsonDocument(extRoot).toJson(QJsonDocument::Compact)));
        xml.writeEndElement(); // objecttag
    }

    xml.writeEndElement(); // CDXML
    xml.writeEndDocument();
    return buf.toStdString();
}

bool decodeStoichiometryTablePayloadV1(const QString& jsonPayload, DecodedStoichTableEntry& outEntry) {
    QJsonParseError err;
    QJsonDocument doc = QJsonDocument::fromJson(jsonPayload.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) return false;
    QJsonObject root = doc.object();
    if (root.value("v").toInt(0) != 1) return false;
    if (!root.value("reactants").isArray() || !root.value("products").isArray()) return false;

    outEntry = DecodedStoichTableEntry{};
    StoichiometryTableAnnotation& st = outEntry.table;
    if (!jsonToRect(root.value("rect"), st.rect) ||
        !std::isfinite(st.rect.minX) || !std::isfinite(st.rect.minY) ||
        !std::isfinite(st.rect.maxX) || !std::isfinite(st.rect.maxY) ||
        st.rect.width() <= 1.0f || st.rect.height() <= 1.0f) {
        return false;
    }
    if (root.contains("groupBox")) {
        outEntry.hasEncodedGroupBox = jsonToRect(root.value("groupBox"), outEntry.encodedGroupBox);
    }
    for (const QJsonValue& fv : root.value("fbLines").toArray()) {
        uint32_t xid = uint32_t(fv.toInteger(0));
        if (xid != 0) outEntry.fallbackLineXmlIds.insert(xid);
    }
    for (const QJsonValue& fv : root.value("fbTexts").toArray()) {
        uint32_t xid = uint32_t(fv.toInteger(0));
        if (xid != 0) outEntry.fallbackTextXmlIds.insert(xid);
    }
    st.fontFamily = root.value("fontFamily").toString(QStringLiteral("Arial")).toStdString();
    st.fontSizePt = std::clamp(float(root.value("fontSizePt").toDouble(8.5)), 4.0f, 36.0f);
    st.borderWidthPt = std::clamp(float(root.value("borderWidthPt").toDouble(0.65)), 0.2f, 6.0f);
    jsonToRgba(root.value("borderRgba"), st.borderColor);
    jsonToRgba(root.value("textRgba"), st.textColor);
    st.showAbbrevTags = root.value("showAbbrevTags").toBool(false);
    st.experimentNumber = root.value("expNo").toString().toStdString();
    st.dateText = root.value("date").toString().toStdString();
    outEntry.rawSourceArrowXmlId = uint32_t(root.value("srcArrow").toInteger(0));
    int sak = root.value("srcArrowKind").toInt(outEntry.rawSourceArrowXmlId != 0 ? 1 : 0);
    st.sourceArrowKind = static_cast<ReactionArrowSourceKind>(std::clamp(sak, 0, 3));
    st.basisAnchor = static_cast<StoichiometryBasisAnchor>(std::clamp(root.value("basisAnchor").toInt(0), 0, 3));
    st.anchorQuantityValue = readOptDouble(root, "anchorVal");
    st.limitingBasisMoles = root.value("basisMoles").toDouble(0.0);
    if (!std::isfinite(st.limitingBasisMoles) || st.limitingBasisMoles < 0.0) st.limitingBasisMoles = 0.0;

    for (const QJsonValue& rv : root.value("reactants").toArray()) {
        if (!rv.isObject()) return false;
        QJsonObject ro = rv.toObject();
        // Reject malformed empty row objects like reactants:[{}]
        if (!ro.value("fm").isString() || !ro.value("mw").isDouble() || !std::isfinite(ro.value("mw").toDouble())) {
            return false;
        }
        StoichiometryReactant r;
        r.label = ro.value("lbl").toString().toStdString();
        r.formula = ro.value("fm").toString().toStdString();
        r.resolvedFullName = ro.value("fn").toString().toStdString();
        r.sourceAbbrev = ro.value("ab").toString().toStdString();
        r.fromCondition = ro.value("cond").toBool(false);
        r.fromAbbreviation = ro.value("fromAb").toBool(false);
        r.wasAmbiguous = ro.value("ambig").toBool(false);
        r.unresolved = ro.value("unres").toBool(false);
        r.mw = std::max(0.0, ro.value("mw").toDouble(0.0));
        r.isLimiting = ro.value("lim").toBool(false);
        r.equivalents = ro.value("eq").toDouble(1.0);
        if (!std::isfinite(r.equivalents) || r.equivalents <= 0.0) r.equivalents = 1.0;
        r.showEquivalents = ro.value("showEq").toBool(!r.isLimiting);
        r.weightPercent = readOptDouble(ro, "wt");
        r.molarityM = readOptDouble(ro, "M");
        r.densityGPerMl = readOptDouble(ro, "d");
        r.acceptedReferenceDensityGPerMl = readOptDouble(ro, "rd");
        r.sampleMassG = readOptDouble(ro, "sm");
        r.reactantMassG = readOptDouble(ro, "rm");
        r.reactantMoles = readOptDouble(ro, "rn");
        r.volumeMl = readOptDouble(ro, "vol");
        r.unscaledEntryKind = static_cast<StoichiometryBasisAnchor>(std::clamp(ro.value("uek").toInt(0), 0, 3));
        r.unscaledEntryValue = readOptDouble(ro, "uev");

        std::vector<uint32_t> rawAids;
        for (const QJsonValue& av : ro.value("atoms").toArray()) {
            uint32_t id = uint32_t(av.toInteger(0));
            if (id != 0) rawAids.push_back(id);
        }
        outEntry.rawReactantAtomXmlIds.push_back(std::move(rawAids));
        st.reactants.push_back(std::move(r));
    }

    for (const QJsonValue& pv : root.value("products").toArray()) {
        if (!pv.isObject()) return false;
        QJsonObject po = pv.toObject();
        if (!po.value("fm").isString() || !po.value("mw").isDouble() || !std::isfinite(po.value("mw").toDouble())) {
            return false;
        }
        StoichiometryProduct p;
        p.label = po.value("lbl").toString().toStdString();
        p.formula = po.value("fm").toString().toStdString();
        p.resolvedFullName = po.value("fn").toString().toStdString();
        p.sourceAbbrev = po.value("ab").toString().toStdString();
        p.fromAbbreviation = po.value("fromAb").toBool(false);
        p.wasAmbiguous = po.value("ambig").toBool(false);
        p.unresolved = po.value("unres").toBool(false);
        p.mw = std::max(0.0, po.value("mw").toDouble(0.0));
        p.equivalents = po.value("eq").toDouble(1.0);
        if (!std::isfinite(p.equivalents) || p.equivalents <= 0.0) p.equivalents = 1.0;
        p.showEquivalents = po.value("showEq").toBool(false);
        p.completionPercent = readOptDouble(po, "comp");
        p.expectedMassG = readOptDouble(po, "em");
        p.expectedMoles = readOptDouble(po, "en");
        p.measuredMassG = readOptDouble(po, "mm");
        p.purityPercent = readOptDouble(po, "pur");
        p.productMassG = readOptDouble(po, "pm");
        p.productMoles = readOptDouble(po, "pn");
        p.yieldPercent = readOptDouble(po, "yld");
        p.yieldSource = static_cast<ProductYieldSource>(std::clamp(po.value("ys").toInt(p.measuredMassG ? 1 : 0), 0, 2));

        std::vector<uint32_t> rawAids;
        for (const QJsonValue& av : po.value("atoms").toArray()) {
            uint32_t id = uint32_t(av.toInteger(0));
            if (id != 0) rawAids.push_back(id);
        }
        outEntry.rawProductAtomXmlIds.push_back(std::move(rawAids));
        st.products.push_back(std::move(p));
    }

    // Require at least one valid reactant or product so incomplete/corrupted payloads never destroy fallback graphics!
    if (st.reactants.empty() && st.products.empty()) return false;
    return true;
}

void resolveDecodedStoichiometryTableRefs(DecodedStoichTableEntry& entry, const CdxmlReadIdMaps& maps) {
    if (entry.rawSourceArrowXmlId != 0) {
        if (entry.table.sourceArrowKind == ReactionArrowSourceKind::PenCurve) {
            auto it = maps.curveToCurve.find(entry.rawSourceArrowXmlId);
            if (it != maps.curveToCurve.end()) entry.table.sourceArrowId = it->second;
        } else if (entry.table.sourceArrowKind == ReactionArrowSourceKind::TextCaption) {
            auto it = maps.captionToCaption.find(entry.rawSourceArrowXmlId);
            if (it != maps.captionToCaption.end()) entry.table.sourceArrowId = it->second;
        } else {
            auto it = maps.arrowToArrow.find(entry.rawSourceArrowXmlId);
            if (it != maps.arrowToArrow.end()) entry.table.sourceArrowId = it->second;
        }
        if (entry.table.sourceArrowId == 0) entry.table.sourceArrowKind = ReactionArrowSourceKind::None;
    }
    for (size_t i = 0; i < entry.table.reactants.size() && i < entry.rawReactantAtomXmlIds.size(); ++i) {
        entry.table.reactants[i].sourceAtomIds.clear();
        for (uint32_t xid : entry.rawReactantAtomXmlIds[i]) {
            auto it = maps.nodeToAtom.find(xid);
            if (it != maps.nodeToAtom.end()) entry.table.reactants[i].sourceAtomIds.push_back(it->second);
        }
    }
    for (size_t i = 0; i < entry.table.products.size() && i < entry.rawProductAtomXmlIds.size(); ++i) {
        entry.table.products[i].sourceAtomIds.clear();
        for (uint32_t xid : entry.rawProductAtomXmlIds[i]) {
            auto it = maps.nodeToAtom.find(xid);
            if (it != maps.nodeToAtom.end()) entry.table.products[i].sourceAtomIds.push_back(it->second);
        }
    }
}

bool applyCdxmlExtensionPayloadV1(const QString& jsonPayload,
                                  ChemGraph& graph,
                                  const CdxmlReadIdMaps& maps) {
    QJsonParseError err;
    QJsonDocument doc = QJsonDocument::fromJson(jsonPayload.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) return false;
    QJsonObject root = doc.object();
    if (root.value("v").toInt(0) != 1) return false;

    auto rgbClose = [](const ColorRGBA& a, const ColorRGBA& b) {
        return std::abs(a.r - b.r) < 0.04f && std::abs(a.g - b.g) < 0.04f && std::abs(a.b - b.b) < 0.04f;
    };

    // 1. Atoms (respect external label edits AND label removals!)
    QJsonObject atomsObj = root.value("atoms").toObject();
    for (auto it = atomsObj.begin(); it != atomsObj.end(); ++it) {
        uint32_t xid = it.key().toUInt();
        auto mit = maps.nodeToAtom.find(xid);
        if (mit == maps.nodeToAtom.end()) continue;
        Atom* a = graph.findAtomMutable(mit->second);
        if (!a || !it.value().isObject()) continue;
        QJsonObject ao = it.value().toObject();
        if (ao.contains("ds")) a->depthShade3D = ao.value("ds").toBool();
        if (ao.contains("hl")) { ColorRGBA c; if (jsonToRgba(ao.value("hl"), c)) a->highlightColor = c; }
        if (ao.contains("hs")) a->hideAutoStereo = ao.value("hs").toBool();
        if (ao.contains("nr")) a->newmanRingRadiusPt = float(ao.value("nr").toDouble());
        if (ao.contains("am")) a->atomMapNumber = static_cast<uint16_t>(ao.value("am").toInt());
        if (ao.contains("fn")) a->customFontFamily = ao.value("fn").toString().toStdString();
        if (ao.contains("fs")) a->customFontSizePt = float(ao.value("fs").toDouble());
        if (ao.contains("b")) a->bold = ao.value("b").toBool();
        if (ao.contains("i")) a->italic = ao.value("i").toBool();
        if (ao.contains("sc")) a->scriptMode = static_cast<TextScriptMode>(ao.value("sc").toInt());
        if (ao.contains("as")) a->autoSubscriptOverride = ao.value("as").toBool();
        if (ao.contains("eh") && a->customLabel.empty() && !a->explicitHydrogens.has_value()) {
            const bool elemUnchanged = !ao.contains("ez") || (int(a->atomicNumber) == ao.value("ez").toInt(-1));
            if (elemUnchanged) {
                a->explicitHydrogens = static_cast<int8_t>(std::clamp(ao.value("eh").toInt(), 0, 8));
            }
        }
        if (ao.contains("rsc") && a->radicalSpinCode == 0) {
            const bool elemUnchanged = !ao.contains("ez") || (int(a->atomicNumber) == ao.value("ez").toInt(-1));
            if (elemUnchanged) {
                const int rsc = ao.value("rsc").toInt(0);
                if (rsc == 1 || rsc == 3) a->radicalSpinCode = static_cast<uint8_t>(rsc);
            }
        }
        if (ao.contains("lbl")) {
            std::string curPlain = stripChemMarkup(a->customLabel);
            std::string expPlain = ao.contains("slbl") ? ao.value("slbl").toString().toStdString()
                                                       : stripChemMarkup(ao.value("lbl").toString().toStdString());
            // Require non-empty standard label matching exported plain label (removing a nickname stays removed!)
            if (!curPlain.empty() && curPlain == expPlain) {
                a->customLabel = ao.value("lbl").toString().toStdString();
            }
        }
    }

    // 2. Bonds (Standard CDXML chemical & alignment edits ALWAYS take precedence over extension JSON!)
    QJsonObject bondsObj = root.value("bonds").toObject();
    for (auto it = bondsObj.begin(); it != bondsObj.end(); ++it) {
        uint32_t xid = it.key().toUInt();
        auto mit = maps.bondToBond.find(xid);
        if (mit == maps.bondToBond.end()) continue;
        Bond* b = graph.findBondMutable(mit->second);
        if (!b || !it.value().isObject()) continue;
        QJsonObject bo = it.value().toObject();
        const bool hasStdSig = bo.contains("so") && bo.contains("sd");
        const bool stdMatches = !hasStdSig ||
            (int(b->order) == bo.value("so").toInt(-1) && int(b->stereo) == bo.value("sd").toInt(-1));
        if (stdMatches) {
            if (bo.contains("ord")) b->order = static_cast<BondOrder>(bo.value("ord").toInt());
            if (bo.contains("st")) b->stereo = static_cast<BondStereo>(bo.value("st").toInt());
            if (bo.value("sw").toBool(false)) std::swap(b->atomA, b->atomB);
        }
        if (bo.contains("al") && b->order == BondOrder::Double) {
            const bool alignMatches = !bo.contains("sal") || (int(b->doubleAlign) == bo.value("sal").toInt(-1));
            if (alignMatches) b->doubleAlign = static_cast<DoubleBondAlign>(bo.value("al").toInt());
        }
        if (bo.contains("hl")) { ColorRGBA c; if (jsonToRgba(bo.value("hl"), c)) b->highlightColor = c; }
        if (bo.contains("hs")) b->hideAutoStereo = bo.value("hs").toBool();
        if (bo.contains("z")) b->zLayer = bo.value("z").toInt();
    }

    // 3. Arrows (Respect external arrow endpoint moves, kind edits, tip edits, and pattern edits!)
    QJsonObject arrowsObj = root.value("arrows").toObject();
    for (auto it = arrowsObj.begin(); it != arrowsObj.end(); ++it) {
        uint32_t xid = it.key().toUInt();
        auto mit = maps.arrowToArrow.find(xid);
        if (mit == maps.arrowToArrow.end()) continue;
        ReactionArrow* ar = graph.findArrowMutable(mit->second);
        if (!ar || !it.value().isObject()) continue;
        QJsonObject aro = it.value().toObject();
        bool endpointsUnchanged = true;
        QJsonArray ep = aro.value("ep").toArray();
        if (ep.size() >= 4) {
            Vec2 exp0{float(ep[0].toDouble()), float(ep[1].toDouble())};
            Vec2 exp3{float(ep[2].toDouble()), float(ep[3].toDouble())};
            if (distance(ar->p0, exp0) > 1.2f || distance(ar->p3, exp3) > 1.2f) {
                endpointsUnchanged = false;
            }
        }
        const bool kindUnchanged = !aro.contains("sk") || (int(ar->kind) == aro.value("sk").toInt(-1));
        const bool patUnchanged  = !aro.contains("spat") || (int(ar->pattern) == aro.value("spat").toInt(-1));
        const bool startTipUnchanged = !aro.contains("sst") || (int(ar->startTip) == aro.value("sst").toInt(-1));
        const bool endTipUnchanged   = !aro.contains("set") || (int(ar->endTip) == aro.value("set").toInt(-1));
        bool arcSweepUnchanged = true;
        if (aro.contains("sang") || aro.contains("ang")) {
            const float expSigned = aro.contains("sang")
                ? float(aro.value("sang").toDouble())
                : (aro.value("fl").toBool(false) ? -float(aro.value("ang").toDouble())
                                                 : float(aro.value("ang").toDouble()));
            const float curSigned = ar->arcFlip ? -ar->arcAngleRad : ar->arcAngleRad;
            arcSweepUnchanged = (ar->kind == ArrowKind::CircularArc && std::abs(curSigned - expSigned) < 0.05f);
        }
        if (endpointsUnchanged && kindUnchanged) {
            if (arcSweepUnchanged) {
                QJsonArray bez = aro.value("bez").toArray();
                if (bez.size() >= 8) {
                    ar->p0 = {float(bez[0].toDouble()), float(bez[1].toDouble())};
                    ar->p1 = {float(bez[2].toDouble()), float(bez[3].toDouble())};
                    ar->p2 = {float(bez[4].toDouble()), float(bez[5].toDouble())};
                    ar->p3 = {float(bez[6].toDouble()), float(bez[7].toDouble())};
                }
                if (aro.contains("k")) ar->kind = static_cast<ArrowKind>(aro.value("k").toInt());
                if (aro.contains("ang")) ar->arcAngleRad = float(aro.value("ang").toDouble());
                if (aro.contains("fl")) ar->arcFlip = aro.value("fl").toBool();
            }
            if (startTipUnchanged && aro.contains("st")) ar->startTip = static_cast<ArrowTipStyle>(aro.value("st").toInt());
            if (endTipUnchanged && aro.contains("et")) ar->endTip = static_cast<ArrowTipStyle>(aro.value("et").toInt());
        }
        if (patUnchanged && aro.contains("pat")) {
            ar->pattern = static_cast<StrokePattern>(aro.value("pat").toInt());
        }
        if (aro.contains("pd")) ar->pusherDots = static_cast<uint8_t>(aro.value("pd").toInt());
        if (aro.contains("hs")) ar->headScale = std::clamp(float(aro.value("hs").toDouble()), 0.35f, 4.5f);
        if (aro.contains("lw") && !ar->customLineWidthPt) ar->customLineWidthPt = float(aro.value("lw").toDouble());
    }

    // 4. Curves (Respect external curve moves AND interior control-point reshapes!)
    QJsonObject curvesObj = root.value("curves").toObject();
    for (auto it = curvesObj.begin(); it != curvesObj.end(); ++it) {
        uint32_t xid = it.key().toUInt();
        auto mit = maps.curveToCurve.find(xid);
        if (mit == maps.curveToCurve.end()) continue;
        PenCurve* cv = graph.findCurveMutable(mit->second);
        if (!cv || !it.value().isObject()) continue;
        QJsonObject cvo = it.value().toObject();
        bool curveGeomUnchanged = true;
        if (cvo.contains("sbox") && !cv->anchors.empty()) {
            Rect2D expBox{};
            if (jsonToRect(cvo.value("sbox"), expBox)) {
                Rect2D curBox{cv->anchors[0].x, cv->anchors[0].y, cv->anchors[0].x, cv->anchors[0].y};
                Vec2 sumP{0.0f, 0.0f};
                for (const Vec2& p : cv->anchors) { curBox.include(p); sumP += p; }
                if (std::abs(curBox.minX - expBox.minX) > 1.5f || std::abs(curBox.minY - expBox.minY) > 1.5f ||
                    std::abs(curBox.maxX - expBox.maxX) > 1.5f || std::abs(curBox.maxY - expBox.maxY) > 1.5f) {
                    curveGeomUnchanged = false;
                }
                if (curveGeomUnchanged && cvo.contains("scent")) {
                    QJsonArray sc = cvo.value("scent").toArray();
                    if (sc.size() >= 2) {
                        Vec2 curCent = sumP / float(cv->anchors.size());
                        Vec2 expCent{float(sc[0].toDouble()), float(sc[1].toDouble())};
                        if (distance(curCent, expCent) > 1.5f) curveGeomUnchanged = false;
                    }
                }
                if (curveGeomUnchanged && cvo.contains("smid")) {
                    QJsonArray sm = cvo.value("smid").toArray();
                    if (sm.size() >= 2) {
                        Vec2 curMid = cv->anchors[cv->anchors.size() / 2];
                        Vec2 expMid{float(sm[0].toDouble()), float(sm[1].toDouble())};
                        if (distance(curMid, expMid) > 2.0f) curveGeomUnchanged = false;
                    }
                }
            }
        }
        if (curveGeomUnchanged) {
            QJsonArray pts = cvo.value("pts").toArray();
            if (pts.size() >= 4) {
                cv->anchors.clear();
                for (int i = 0; i + 1 < pts.size(); i += 2) {
                    cv->anchors.push_back({float(pts[i].toDouble()), float(pts[i + 1].toDouble())});
                }
            }
            if (cvo.contains("sm")) cv->smoothSpline = cvo.value("sm").toBool();
        }
        if (cvo.contains("cl") && cv->fill == FillStyle::None) {
            // Only preserve exact open/closed if fill matches
            if (cvo.value("cl").toBool() == cv->closed) cv->closed = cvo.value("cl").toBool();
        }
        if (cvo.contains("pat") && cv->pattern == StrokePattern::Solid &&
            static_cast<StrokePattern>(cvo.value("pat").toInt()) == StrokePattern::Dotted) {
            cv->pattern = StrokePattern::Dotted;
        }
        if (cvo.contains("hs")) cv->headScale = std::clamp(float(cvo.value("hs").toDouble()), 0.35f, 4.5f);
        if (cvo.contains("lw") && std::abs(cv->lineWidthPt - float(cvo.value("lw").toDouble())) < 0.05f) {
            cv->lineWidthPt = float(cvo.value("lw").toDouble());
        }
        if (cvo.contains("rgba")) {
            ColorRGBA rc;
            if (jsonToRgba(cvo.value("rgba"), rc) && rgbClose(cv->color, rc)) cv->color = rc;
        }
        if (cvo.contains("fill") && cv->fill != FillStyle::None) {
            FillStyle extFill = static_cast<FillStyle>(std::clamp(cvo.value("fill").toInt(), 0, 3));
            if (cv->fill == FillStyle::Shaded && extFill == FillStyle::Faded) cv->fill = FillStyle::Faded;
            if (cvo.contains("fillRgba")) {
                ColorRGBA fc;
                if (jsonToRgba(cvo.value("fillRgba"), fc)) {
                    ColorRGBA blended = blendOverWhiteCdxml(fc);
                    if (!cv->fillColor || rgbClose(*cv->fillColor, fc) || rgbClose(cv->color, blended)) {
                        cv->fillColor = fc;
                    }
                }
            }
            if (cvo.contains("noOut")) cv->hideOutline = cvo.value("noOut").toBool();
        }
    }

    // 5. Boxes (Restore ONLY extension-only details like alpha / Dotted when standard properties still match!)
    QJsonObject boxesObj = root.value("boxes").toObject();
    for (auto it = boxesObj.begin(); it != boxesObj.end(); ++it) {
        uint32_t xid = it.key().toUInt();
        auto mit = maps.boxToBox.find(xid);
        if (mit == maps.boxToBox.end()) continue;
        FrameBox* bx = graph.findBoxMutable(mit->second);
        if (!bx || !it.value().isObject()) continue;
        QJsonObject bxo = it.value().toObject();
        const bool shapeSame = !bxo.contains("sshp") || (int(bx->shapeKind) == bxo.value("sshp").toInt(-1));
        const bool styleSame = !bxo.contains("ssty") || (int(bx->visualStyle) == bxo.value("ssty").toInt(-1));
        const bool patSame   = !bxo.contains("spat") || (int(bx->pattern) == bxo.value("spat").toInt(-1));
        if (shapeSame && styleSame && patSame) {
            if (bxo.contains("style")) bx->visualStyle = static_cast<BoxVisualStyle>(bxo.value("style").toInt());
            if (bxo.contains("pat")) {
                bx->pattern = static_cast<StrokePattern>(bxo.value("pat").toInt());
                bx->dashed = (bx->pattern == StrokePattern::Dashed);
            }
        }
        if (bxo.contains("rgba")) {
            ColorRGBA rc;
            if (jsonToRgba(bxo.value("rgba"), rc) && rgbClose(bx->borderColor, rc)) bx->borderColor = rc;
        }
        if (bxo.contains("fill") && bx->fillColor) {
            ColorRGBA fc;
            if (jsonToRgba(bxo.value("fill"), fc)) bx->fillColor = fc;
        }
    }

    // 6. Brackets (Restore sup/sub + alpha; never overwrite externally edited style or lineWidth!)
    QJsonObject bracketsObj = root.value("brackets").toObject();
    for (auto it = bracketsObj.begin(); it != bracketsObj.end(); ++it) {
        uint32_t xid = it.key().toUInt();
        auto mit = maps.bracketToBracket.find(xid);
        if (mit == maps.bracketToBracket.end()) continue;
        BracketAnnotation* br = graph.findBracketMutable(mit->second);
        if (!br || !it.value().isObject()) continue;
        QJsonObject bro = it.value().toObject();
        if (bro.contains("sup") && br->topRightSuperscript.empty()) {
            br->topRightSuperscript = bro.value("sup").toString().toStdString();
        }
        if (bro.contains("sub") && br->bottomRightSubscript.empty()) {
            br->bottomRightSubscript = bro.value("sub").toString().toStdString();
        }
        if (bro.contains("rgba")) {
            ColorRGBA rc;
            if (jsonToRgba(bro.value("rgba"), rc) && rgbClose(br->color, rc)) br->color = rc;
        }
    }

    // 7. Captions (Respect external text, position, size, angle, and bold/italic formatting edits!)
    QJsonObject capsObj = root.value("captions").toObject();
    for (auto it = capsObj.begin(); it != capsObj.end(); ++it) {
        uint32_t xid = it.key().toUInt();
        auto mit = maps.captionToCaption.find(xid);
        if (mit == maps.captionToCaption.end()) continue;
        TextCaption* cap = graph.findCaptionMutable(mit->second);
        if (!cap || !it.value().isObject()) continue;
        QJsonObject co = it.value().toObject();
        bool textUnchanged = true;
        if (co.contains("txt")) {
            std::string curPlain = QString::fromStdString(stripChemMarkup(cap->text)).trimmed().toStdString();
            std::string expPlain = QString::fromStdString(
                co.contains("stxt") ? co.value("stxt").toString().toStdString()
                                    : stripChemMarkup(co.value("txt").toString().toStdString())).trimmed().toStdString();
            if (!curPlain.empty() && curPlain == expPlain) {
                // Also verify bold/italic face wasn't changed externally before restoring rich txt
                bool styleUnchanged = (!co.contains("sb") || cap->bold == co.value("sb").toBool()) &&
                                      (!co.contains("si") || cap->italic == co.value("si").toBool());
                if (styleUnchanged) {
                    cap->text = co.value("txt").toString().toStdString();
                } else {
                    textUnchanged = false;
                }
            } else {
                textUnchanged = false;
            }
        }
        bool posUnchanged = true;
        QJsonArray pa = co.value("p").toArray();
        if (pa.size() >= 2) {
            Vec2 expPos{float(pa[0].toDouble()), float(pa[1].toDouble())};
            if (distance(cap->pos, expPos) <= 1.2f) {
                cap->pos = expPos;
            } else {
                posUnchanged = false;
            }
        }
        if (co.contains("sz")) {
            float expSz = float(co.value("sz").toDouble());
            if (std::abs(cap->fontSizePt - expSz) <= 0.35f) cap->fontSizePt = expSz;
        }
        if (co.contains("ang")) {
            float expAng = float(co.value("ang").toDouble());
            if (std::abs(cap->angleRad - expAng) <= 0.02f) cap->angleRad = expAng;
        }
        if (co.contains("ww")) {
            float expWw = float(co.value("ww").toDouble());
            float sentWw = co.contains("sww") ? float(co.value("sww").toDouble()) : std::round(expWw);
            // Only restore fractional wrapWidthPt if WordWrapWidth was neither removed nor edited externally
            if (expWw > 0.5f && cap->wrapWidthPt > 0.5f && std::abs(cap->wrapWidthPt - sentWw) <= 0.6f) {
                cap->wrapWidthPt = expWw;
            }
        }
        if (co.contains("bh")) {
            float expBh = float(co.value("bh").toDouble());
            if (expBh > 0.5f) cap->boxHeightPt = expBh;
        }
        if (co.contains("fn") && cap->fontFamily.empty()) cap->fontFamily = co.value("fn").toString().toStdString();
        if (textUnchanged) {
            if (co.contains("sc")) cap->scriptMode = static_cast<TextScriptMode>(co.value("sc").toInt());
            if (co.contains("as")) cap->autoFormulaSubscript = co.value("as").toBool();
        }
        if (co.contains("rgba")) {
            ColorRGBA rc;
            if (jsonToRgba(co.value("rgba"), rc) && rgbClose(cap->color, rc)) {
                cap->color = rc;
            }
        }
        if (co.contains("ok") && co.contains("oid")) {
            auto ok = static_cast<CaptionOwnerKind>(co.value("ok").toInt());
            uint32_t ox = uint32_t(co.value("oid").toInteger(0));
            uint32_t resolvedOwner = 0;
            if (ok == CaptionOwnerKind::StereoAtom && maps.nodeToAtom.count(ox)) resolvedOwner = maps.nodeToAtom.at(ox);
            else if (ok == CaptionOwnerKind::StereoBond && maps.bondToBond.count(ox)) resolvedOwner = maps.bondToBond.at(ox);
            else if ((ok == CaptionOwnerKind::ArrowAbove || ok == CaptionOwnerKind::ArrowBelow) && maps.arrowToArrow.count(ox)) {
                resolvedOwner = maps.arrowToArrow.at(ox);
            }
            if (resolvedOwner != 0) {
                cap->ownerKind = ok;
                cap->ownerId = resolvedOwner;
                if (posUnchanged) {
                    QJsonArray off = co.value("off").toArray();
                    if (off.size() >= 2) cap->localOffsetPt = {float(off[0].toDouble()), float(off[1].toDouble())};
                    cap->hasCustomOffset = co.value("co").toBool(false);
                } else {
                    cap->hasCustomOffset = true;
                }
                cap->isAutoText = textUnchanged && co.value("at").toBool(false);
            }
        }
    }

    // 8. TLC Plates (Respect external BoundingBox moves AND external <tlcspot> edits — never wipe edited spots!)
    QJsonObject tlcsObj = root.value("tlcs").toObject();
    for (auto it = tlcsObj.begin(); it != tlcsObj.end(); ++it) {
        uint32_t xid = it.key().toUInt();
        auto mit = maps.tlcToTlc.find(xid);
        if (mit == maps.tlcToTlc.end()) continue;
        TlcPlateAnnotation* tp = graph.findTlcPlateMutable(mit->second);
        if (!tp || !it.value().isObject()) continue;
        QJsonObject tpo = it.value().toObject();
        Rect2D extRect{};
        if (jsonToRect(tpo.value("rect"), extRect)) {
            if (tp->rect.width() <= 1.0f || tp->rect.height() <= 1.0f ||
                (std::abs(tp->rect.minX - extRect.minX) <= 1.5f && std::abs(tp->rect.minY - extRect.minY) <= 1.5f &&
                 std::abs(tp->rect.maxX - extRect.maxX) <= 1.5f && std::abs(tp->rect.maxY - extRect.maxY) <= 1.5f)) {
                tp->rect = extRect;
            }
        }
        if (tp->numLanes <= 0) tp->numLanes = std::max(1, tpo.value("lanes").toInt(1));
        if (std::abs(tp->baselineRatio - float(tpo.value("base").toDouble(tp->baselineRatio))) < 0.02f) {
            tp->baselineRatio = float(tpo.value("base").toDouble(tp->baselineRatio));
        }
        if (std::abs(tp->solventFrontRatio - float(tpo.value("front").toDouble(tp->solventFrontRatio))) < 0.02f) {
            tp->solventFrontRatio = float(tpo.value("front").toDouble(tp->solventFrontRatio));
        }
        tp->showRfLabels = tpo.value("showRf").toBool(tp->showRfLabels);
        if (tp->eluentText.empty()) tp->eluentText = tpo.value("eluent").toString().toStdString();
        if (tpo.contains("laneCaptions") && tpo.value("laneCaptions").toArray().size() == tp->numLanes) {
            bool allImportedBlank = true;
            for (const auto& lc : tp->laneCaptions) if (!lc.empty()) { allImportedBlank = false; break; }
            if (allImportedBlank) {
                tp->laneCaptions.clear();
                for (const QJsonValue& lv : tpo.value("laneCaptions").toArray()) {
                    tp->laneCaptions.push_back(lv.toString().toStdString());
                }
            }
        }
        // Enrich JChemDraft-only per-spot fields (rfDecimals / alpha) ONLY on spots whose lane & Rf still match;
        // never recreate deleted spots or overwrite externally edited spot Rf / color / size!
        if (tpo.contains("spots")) {
            QJsonArray extSpots = tpo.value("spots").toArray();
            std::vector<bool> used(size_t(extSpots.size()), false);
            for (auto& dst : tp->spots) {
                int bestIdx = -1;
                float bestDiff = 0.0051f;
                for (int si = 0; si < extSpots.size(); ++si) {
                    if (used[size_t(si)]) continue;
                    QJsonObject so = extSpots[si].toObject();
                    int lane = std::clamp(so.value("lane").toInt(0), 0, std::max(1, tp->numLanes) - 1);
                    if (lane != dst.laneIndex) continue;
                    float rf = float(so.value("rf").toDouble(-1.0));
                    float diff = std::abs(dst.rf - rf);
                    if (diff < bestDiff) {
                        bestDiff = diff;
                        bestIdx = si;
                    }
                }
                if (bestIdx >= 0) {
                    used[size_t(bestIdx)] = true;
                    QJsonObject so = extSpots[bestIdx].toObject();
                    dst.rfDecimals = std::clamp(so.value("rfDec").toInt(dst.rfDecimals), 2, 4);
                    ColorRGBA sc;
                    if (jsonToRgba(so.value("rgba"), sc) && rgbClose(dst.color, sc)) dst.color = sc;
                }
            }
        }
    }

    // 9. RingFills (ONLY enrich EXISTING imported <coloredmoleculararea> fills — NEVER recreate a deleted ring fill!)
    QJsonObject rfObj = root.value("ringFills").toObject();
    for (auto it = rfObj.begin(); it != rfObj.end(); ++it) {
        if (!it.value().isObject()) continue;
        QJsonObject rfo = it.value().toObject();
        std::vector<uint32_t> mapped;
        for (const QJsonValue& av : rfo.value("atoms").toArray()) {
            uint32_t xaid = uint32_t(av.toInteger(0));
            auto mit = maps.nodeToAtom.find(xaid);
            if (mit != maps.nodeToAtom.end()) mapped.push_back(mit->second);
        }
        ColorRGBA col;
        if (mapped.size() >= 3 && jsonToRgba(rfo.value("rgba"), col)) {
            std::unordered_set<uint32_t> targetSet(mapped.begin(), mapped.end());
            bool existsInStandard = false;
            for (const auto& existingRf : graph.ringFills()) {
                if (existingRf.atomIds.size() == targetSet.size()) {
                    bool allIn = true;
                    for (uint32_t aid : existingRf.atomIds) {
                        if (!targetSet.count(aid)) { allIn = false; break; }
                    }
                    if (allIn) { existsInStandard = true; break; }
                }
            }
            if (existsInStandard) {
                FillStyle fs = static_cast<FillStyle>(std::clamp(rfo.value("style").toInt(1), 1, 3));
                graph.setOrUpdateRingFill(mapped, col, fs);
            }
        }
    }

    // 10. Symbols & Orbitals (Reconcile standard <graphic GraphicType="Symbol"> by XML ID to prevent duplicates!)
    for (const QJsonValue& sv : root.value("symbols").toArray()) {
        if (!sv.isObject()) continue;
        QJsonObject so = sv.toObject();
        const uint32_t xid = uint32_t(so.value("xid").toInteger(0));
        ChemSymbolAnnotation* existingSym = nullptr;
        if (xid != 0) {
            auto mit = maps.symbolToSymbol.find(xid);
            if (mit == maps.symbolToSymbol.end()) {
                // Standard <graphic GraphicType="Symbol"> was deleted externally -> do not resurrect it!
                continue;
            }
            existingSym = graph.findSymbolMutable(mit->second);
            if (!existingSym) continue;
        }

        auto applySymFields = [&](ChemSymbolAnnotation& sym, bool isExisting) {
            Vec2 expPos = sym.pos;
            QJsonArray pa = so.value("p").toArray();
            if (pa.size() >= 2) expPos = {float(pa[0].toDouble()), float(pa[1].toDouble())};
            bool posUnchanged = !isExisting || (distance(sym.pos, expPos) <= 1.5f);
            if (posUnchanged) {
                sym.pos = expPos;
            }
            if (!isExisting) {
                sym.kind = static_cast<ChemSymbolKind>(so.value("k").toInt(0));
            }
            uint32_t ax = uint32_t(so.value("atom").toInteger(0));
            // Respect explicit standard CDXML <represent> ownership already set on `sym.attachedAtomId`,
            // accept rigid external translations when the host-relative offset is unchanged, and do not pin
            // an independently relocated symbol back onto its obsolete extension host atom!
            QJsonArray oa = so.value("off").toArray();
            bool relOffsetUnchanged = false;
            if (isExisting && ax != 0 && maps.nodeToAtom.count(ax) && oa.size() >= 2) {
                if (const Atom* ha = graph.findAtom(maps.nodeToAtom.at(ax))) {
                    const Vec2 savedOff{float(oa[0].toDouble()), float(oa[1].toDouble())};
                    relOffsetUnchanged = (distance(sym.pos - ha->pos, savedOff) <= 1.8f);
                }
            }
            if (ax != 0 && maps.nodeToAtom.count(ax) && (!isExisting || sym.attachedAtomId == 0) &&
                (posUnchanged || relOffsetUnchanged)) {
                sym.attachedAtomId = maps.nodeToAtom.at(ax);
                if (oa.size() >= 2) sym.offsetFromAtom = {float(oa[0].toDouble()), float(oa[1].toDouble())};
                if (so.contains("elOcc") && so.contains("elSym")) {
                    sym.attachedElementOccurrence = static_cast<int16_t>(so.value("elOcc").toInt(-1));
                    sym.attachedElementSymbol = so.value("elSym").toString().toStdString();
                    sym.attachedLabelWasReversed = so.value("elRev").toBool(false);
                    QJsonArray eo = so.value("elOff").toArray();
                    if (eo.size() >= 2) {
                        sym.attachedElementRelOffsetPt = {float(eo[0].toDouble()), float(eo[1].toDouble())};
                    }
                }
            }
            sym.angleRad = float(so.value("ang").toDouble(0.0));
            const float savedSz = float(so.value("sz").toDouble(9.5));
            if (!isExisting || std::abs(sym.sizePt - savedSz) <= 0.6f) {
                sym.sizePt = savedSz;
            }
            if (!isExisting || std::abs(sym.lineWidthPt - float(so.value("lw").toDouble(0.65))) <= 0.15f) {
                sym.lineWidthPt = float(so.value("lw").toDouble(0.65));
            }
            ColorRGBA rc;
            if (jsonToRgba(so.value("rgba"), rc) && (!isExisting || rgbClose(sym.color, rc))) {
                sym.color = rc;
            }
        };

        if (existingSym) {
            applySymFields(*existingSym, true);
        } else {
            ChemSymbolAnnotation sym;
            applySymFields(sym, false);
            graph.addSymbol(sym);
        }
    }
    graph.syncAttachedSymbols("Arial", 10.0f, true, false);

    for (const QJsonValue& ov : root.value("orbitals").toArray()) {
        if (!ov.isObject()) continue;
        QJsonObject oo = ov.toObject();
        OrbitalAnnotation ob;
        ob.kind = static_cast<OrbitalKind>(oo.value("k").toInt(0));
        QJsonArray pa = oo.value("p").toArray();
        if (pa.size() >= 2) ob.center = {float(pa[0].toDouble()), float(pa[1].toDouble())};
        ob.angleRad = float(oo.value("ang").toDouble(-kPi * 0.5));
        ob.lengthPt = float(oo.value("len").toDouble(22.0));
        ob.shaded = oo.value("sh").toBool(true);
        ob.phaseMask = static_cast<uint8_t>(oo.value("pm").toInt(1));
        jsonToRgba(oo.value("pos"), ob.posColor);
        jsonToRgba(oo.value("neg"), ob.negColor);
        jsonToRgba(oo.value("out"), ob.outlineColor);
        graph.addOrbital(ob);
    }

    // 11. Embedded Raster Images (opacity & aspect-ratio lock)
    QJsonObject imgsObj = root.value("images").toObject();
    for (auto it = imgsObj.begin(); it != imgsObj.end(); ++it) {
        uint32_t xid = it.key().toUInt();
        auto mit = maps.imageToImage.find(xid);
        if (mit == maps.imageToImage.end()) continue;
        CanvasImageAnnotation* im = graph.findImageMutable(mit->second);
        if (!im || !it.value().isObject()) continue;
        QJsonObject imo = it.value().toObject();
        if (imo.contains("op")) im->opacity = std::clamp(float(imo.value("op").toDouble(1.0)), 0.0f, 1.0f);
        if (imo.contains("la")) im->lockAspectRatio = imo.value("la").toBool(true);
    }

    return true;
}

} // namespace xdc
