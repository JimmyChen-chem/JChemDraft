// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "Builder2DTo3D.hpp"
#include "ForceFieldUFF.hpp"
#include <cmath>
#include <queue>
#include <random>
#include <unordered_map>

namespace xdc::mol3d {

namespace {

double bondOrderToDouble(BondOrder bo, BondStereo st) {
    if (st == BondStereo::Dashed || bo == BondOrder::Zero) return 0.5;
    if (st == BondStereo::PartialDouble || st == BondStereo::DoubleResonance || bo == BondOrder::Aromatic) return 1.5;
    switch (bo) {
        case BondOrder::Single: return 1.0;
        case BondOrder::Double: return 2.0;
        case BondOrder::Triple: return 3.0;
        case BondOrder::Quadruple: return 4.0;
        default: return 1.0;
    }
}

// Signed 2D wedge elevation (+1 = towards viewer +Z, -1 = away from viewer -Z, 0 = in-plane)
// strictly respecting the IUPAC narrow-end stereocenter convention!
int wedgeElevationAtCenter(const Bond& b, uint32_t centerAtomId) {
    if (b.stereo == BondStereo::SolidWedge) {
        return (b.atomA == centerAtomId) ? +1 : 0;
    }
    if (b.stereo == BondStereo::SolidWedgeRev) {
        return (b.atomB == centerAtomId) ? +1 : 0;
    }
    if (b.stereo == BondStereo::HashedWedge) {
        return (b.atomA == centerAtomId) ? -1 : 0;
    }
    if (b.stereo == BondStereo::HashedWedgeRev) {
        return (b.atomB == centerAtomId) ? -1 : 0;
    }
    if (b.stereo == BondStereo::Bold) return +1;
    if (b.stereo == BondStereo::HashedParallel) return -1;
    return 0;
}

int implicitHydrogenTarget(int atomicNumber, int formalCharge, double valenceBondSum, bool hasAromatic) {
    return expectedImplicitHydrogenTarget3D(atomicNumber, formalCharge, valenceBondSum, hasAromatic);
}

// Picks an open 3D unit direction away from existing neighbors around atomIdx
Vec3d pickOpenDirection3D(const Mol3DDocument& doc, int atomIdx, const std::vector<int>& existingNbs, int slotIdx, int totalNew) {
    std::vector<Vec3d> uList;
    for (int nb : existingNbs) {
        Vec3d d = doc.atoms[size_t(nb)].pos - doc.atoms[size_t(atomIdx)].pos;
        if (d.normSq() > 1e-8) uList.push_back(d.normalized());
    }
    if (uList.empty()) {
        // Standard tetrahedral directions
        static const Vec3d tet[4] = {
            { 1.0,  1.0,  1.0},
            { 1.0, -1.0, -1.0},
            {-1.0,  1.0, -1.0},
            {-1.0, -1.0,  1.0}
        };
        return tet[size_t(slotIdx % 4)].normalized();
    }
    if (uList.size() == 1) {
        Vec3d u0 = uList[0];
        Vec3d ref = (std::abs(u0.z) < 0.85) ? Vec3d{0.0, 0.0, 1.0} : Vec3d{1.0, 0.0, 0.0};
        Vec3d e1 = u0.cross(ref).normalized();
        Vec3d e2 = u0.cross(e1).normalized();
        if (totalNew == 1) {
            // Check if sp linear or bent/sp2/sp3
            double maxBo = 1.0;
            for (const auto& b : doc.bonds) {
                if (b.atomA == atomIdx || b.atomB == atomIdx) maxBo = std::max(maxBo, b.order);
            }
            if (maxBo >= 2.5) return -u0;
            double ang = 109.47 * kDegToRadD;
            return (-u0 * std::cos( kPiD - ang ) + e1 * std::sin( kPiD - ang )).normalized();
        }
        if (totalNew == 2) {
            double phi = (slotIdx == 0 ? 1.0 : -1.0) * (120.0 * kDegToRadD);
            return (u0 * (-0.5) + (e1 * std::cos(phi) + e2 * std::sin(phi)) * 0.8660254).normalized();
        }
        double phi = double(slotIdx) * (2.0 * kPiD / double(std::max(1, totalNew)));
        double cosT = -1.0 / 3.0;
        double sinT = std::sqrt(8.0 / 9.0);
        return (u0 * cosT + (e1 * std::cos(phi) + e2 * std::sin(phi)) * sinT).normalized();
    }
    if (uList.size() == 2) {
        Vec3d sum = uList[0] + uList[1];
        Vec3d bis = (sum.normSq() > 1e-6) ? (-sum.normalized()) : uList[0].cross({0.0, 0.0, 1.0}).normalized();
        Vec3d perp = uList[0].cross(uList[1]);
        if (perp.normSq() < 1e-6) perp = bis.cross({0.0, 1.0, 0.1});
        perp = perp.normalized();
        if (totalNew == 1) {
            return bis;
        }
        // Two hydrogens on -CH2-: straddle above and below the u0-u1 plane!
        return (bis * 0.57735 + perp * (slotIdx == 0 ? 0.81650 : -0.81650)).normalized();
    }
    // 3 existing neighbors -> opposite to sum of 3 unit vectors
    Vec3d sum = uList[0] + uList[1] + uList[2];
    if (sum.normSq() > 1e-5) return (-sum).normalized();
    Vec3d nrm = (uList[1] - uList[0]).cross(uList[2] - uList[0]);
    return (nrm.normSq() > 1e-6) ? nrm.normalized() : Vec3d{0.0, 0.0, 1.0};
}

} // namespace

Build3DResult Builder2DTo3D::convertFrom2D(const ChemGraph& graph2D,
                                           const std::unordered_set<uint32_t>& selectedAtomIds,
                                           const Build3DOptions& opts) {
    Build3DResult res;
    if (graph2D.atoms().empty()) {
        res.errorMessage = "2D 画布中没有可转换的原子结构。";
        return res;
    }

    // 1. Expand any functional-group nicknames inside the active scope on a temporary copy
    //    so condensed groups (e.g. CH3-COO⊖, Ph, Boc, NO2, CF3) build full 3D atomic topology!
    std::unordered_set<uint32_t> scopeIds;
    if (selectedAtomIds.empty()) {
        for (const auto& a : graph2D.atoms()) scopeIds.insert(a.id);
    } else {
        scopeIds = selectedAtomIds;
    }

    ChemGraph expandedStorage;
    const ChemGraph* activeGraphPtr = &graph2D;
    std::unordered_set<uint32_t> expandedSyntheticAtomIds;
    bool hasInScopeNickname = false;
    for (const auto& a : graph2D.atoms()) {
        if (scopeIds.count(a.id) && a.nodeKind == SpecialNodeKind::StandardAtom && !a.customLabel.empty()) {
            hasInScopeNickname = true;
            break;
        }
    }
    if (hasInScopeNickname) {
        expandedStorage = graph2D;
        double estBondPt = 14.4;
        std::vector<double> initLens;
        for (const auto& b : expandedStorage.bonds()) {
            const Atom* a0 = expandedStorage.findAtom(b.atomA);
            const Atom* a1 = expandedStorage.findAtom(b.atomB);
            if (!a0 || !a1) continue;
            const double d = double(distance(a0->pos, a1->pos));
            if (d > 2.0 && d < 120.0) initLens.push_back(d);
        }
        if (!initLens.empty()) {
            std::sort(initLens.begin(), initLens.end());
            estBondPt = initLens[initLens.size() / 2];
        }
        for (int pass = 0; pass < 8; ++pass) {
            std::vector<uint32_t> toExpand;
            for (const auto& a : expandedStorage.atoms()) {
                if (scopeIds.count(a.id) && a.nodeKind == SpecialNodeKind::StandardAtom && !a.customLabel.empty()) {
                    toExpand.push_back(a.id);
                }
            }
            if (toExpand.empty()) break;
            std::unordered_set<uint32_t> beforeIds;
            beforeIds.reserve(expandedStorage.atoms().size());
            for (const auto& a : expandedStorage.atoms()) beforeIds.insert(a.id);
            bool anyExpanded = false;
            for (uint32_t nid : toExpand) {
                if (expandedStorage.expandNicknameAtom(nid, float(estBondPt))) {
                    anyExpanded = true;
                    expandedSyntheticAtomIds.insert(nid);
                }
            }
            if (!anyExpanded) break;
            for (const auto& a : expandedStorage.atoms()) {
                if (!beforeIds.count(a.id)) {
                    scopeIds.insert(a.id);
                    expandedSyntheticAtomIds.insert(a.id);
                }
            }
        }
        activeGraphPtr = &expandedStorage;
    }
    const ChemGraph& g2D = *activeGraphPtr;

    std::vector<const Atom*> stdAtoms2D;
    std::vector<const Atom*> multiAttach2D;
    for (const auto& a : g2D.atoms()) {
        if (!scopeIds.count(a.id)) continue;
        if (a.nodeKind == SpecialNodeKind::MultiAttachment) {
            multiAttach2D.push_back(&a);
            continue;
        }
        if (a.nodeKind != SpecialNodeKind::StandardAtom || a.atomicNumber == 0) continue;
        stdAtoms2D.push_back(&a);
    }

    if (stdAtoms2D.empty()) {
        res.errorMessage = "选区内未包含有效的真实化学原子。";
        return res;
    }

    // Compute median 2D bond length in pt so we map 2D (x, -y, posZ) -> physical Angstroms (~1.48 A)
    std::vector<double> lens2d;
    for (const auto& b : g2D.bonds()) {
        if (!scopeIds.count(b.atomA) || !scopeIds.count(b.atomB)) continue;
        const Atom* aa = g2D.findAtom(b.atomA);
        const Atom* ab = g2D.findAtom(b.atomB);
        if (!aa || !ab || aa->nodeKind != SpecialNodeKind::StandardAtom || ab->nodeKind != SpecialNodeKind::StandardAtom) continue;
        double dx = double(ab->pos.x - aa->pos.x);
        double dy = double(ab->pos.y - aa->pos.y);
        double dz = double(ab->posZ - aa->posZ);
        double d = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (d > 1.0) lens2d.push_back(d);
    }
    double medPt = 14.4;
    if (!lens2d.empty()) {
        std::sort(lens2d.begin(), lens2d.end());
        medPt = lens2d[lens2d.size() / 2];
    }
    const double ptToAng = 1.46 / std::max(2.0, medPt);

    // Center 2D centroid at (0, 0, 0) with right-handed physical axes: +X right, +Y up (-pos.y!), +Z towards viewer (+posZ!)
    Vec3d mean2D{};
    for (const Atom* a : stdAtoms2D) {
        mean2D += Vec3d{double(a->pos.x) * ptToAng, -double(a->pos.y) * ptToAng, double(a->posZ) * ptToAng};
    }
    mean2D = mean2D / double(stdAtoms2D.size());

    Mol3DDocument baseDoc;
    baseDoc.title = "JChemDraft 2D->3D Structure";
    std::unordered_map<uint32_t, int> id2Idx;
    std::unordered_map<int, uint32_t> idxToGraphAtomId;
    int totalCharge = 0;
    int totalRadicalElectrons = 0;
    bool hasTripletHint = false;
    bool hasSingletHint = false;
    for (const Atom* a : stdAtoms2D) {
        Vec3d p{double(a->pos.x) * ptToAng - mean2D.x,
                -double(a->pos.y) * ptToAng - mean2D.y,
                double(a->posZ) * ptToAng - mean2D.z};
        const int effCharge = g2D.effectiveAtomCharge(a->id);
        const int radElec = g2D.effectiveAtomRadicalElectrons(a->id);
        const uint32_t provenanceId = expandedSyntheticAtomIds.count(a->id) ? 0u : a->id;
        int idx = baseDoc.addAtom(int(a->atomicNumber), p, effCharge, int(a->isotope), provenanceId);
        baseDoc.atoms[size_t(idx)].customLabel = a->customLabel;
        baseDoc.atoms[size_t(idx)].radicalElectrons = radElec;
        id2Idx[a->id] = idx;
        idxToGraphAtomId[idx] = a->id;
        totalCharge += effCharge;
        totalRadicalElectrons += radElec;
        if (a->radicalSpinCode == 3 || (radElec >= 2 && a->radicalSpinCode != 1)) hasTripletHint = true;
        else if (a->radicalSpinCode == 1) hasSingletHint = true;
    }
    baseDoc.netCharge = totalCharge;
    if (hasTripletHint && totalRadicalElectrons >= 2) {
        baseDoc.spinMultiplicity = 3;
    } else if ((totalRadicalElectrons % 2) == 1 && baseDoc.spinMultiplicity == 1 && !hasSingletHint) {
        baseDoc.spinMultiplicity = 2;
    }

    // 2. Add internal bonds & detect severed selection boundary bonds
    struct SeveredCap {
        int hostIdx = -1;
        Vec3d dir2D{};
        int wedgeElev = 0;
        int capHCount = 1;
    };
    std::vector<SeveredCap> severedCaps;

    for (const auto& b : g2D.bonds()) {
        bool inA = id2Idx.count(b.atomA) > 0;
        bool inB = id2Idx.count(b.atomB) > 0;
        if (inA && inB) {
            int ia = id2Idx[b.atomA];
            int ib = id2Idx[b.atomB];
            bool arom = (b.order == BondOrder::Aromatic || b.stereo == BondStereo::PartialDouble);
            // Only mark explicitly authored dative/dashed/zero-order bonds as coordination so organometallic sigma bonds
            // (e.g. Me-Zn-Me, Ph-Pd-Br) count toward the main-group carbon's covalent valence (producing C2H6Zn, never C2H8Zn!)
            bool coord = (b.stereo == BondStereo::Dative || b.stereo == BondStereo::DativeRev ||
                          b.stereo == BondStereo::Dashed || b.order == BondOrder::Zero);
            baseDoc.addBond(ia, ib, bondOrderToDouble(b.order, b.stereo), arom, coord);
        } else if ((inA != inB) && !selectedAtomIds.empty()) {
            // Do not hydrogen-cap zero-order, dashed, or dative coordination cuts
            if (b.order == BondOrder::Zero || b.stereo == BondStereo::Dashed ||
                b.stereo == BondStereo::Dative || b.stereo == BondStereo::DativeRev) {
                continue;
            }
            uint32_t insideId = inA ? b.atomA : b.atomB;
            uint32_t outsideId = inA ? b.atomB : b.atomA;
            const Atom* outAtom = g2D.findAtom(outsideId);
            const Atom* inAtom = g2D.findAtom(insideId);
            if (inAtom && outAtom && outAtom->nodeKind == SpecialNodeKind::StandardAtom) {
                if (isTransitionOrInnerMetal3D(int(inAtom->atomicNumber)) ||
                    isTransitionOrInnerMetal3D(int(outAtom->atomicNumber))) {
                    continue;
                }
                Vec3d dir{double(outAtom->pos.x - inAtom->pos.x),
                         -double(outAtom->pos.y - inAtom->pos.y),
                          double(outAtom->posZ - inAtom->posZ)};
                int elev = wedgeElevationAtCenter(b, insideId);
                int nCap = std::clamp(int(std::round(bondOrderToDouble(b.order, b.stereo))), 1, 3);
                severedCaps.push_back({id2Idx[insideId], dir.normalized({1.0, 0.0, 0.0}), elev, nCap});
            }
        }
    }

    // Handle multihapto coordination (e.g. ferrocene eta5-Cp centroid -> Fe) WITHOUT adding fake dummy nuclei!
    for (const Atom* ma : multiAttach2D) {
        std::vector<int> ringIdxs;
        for (uint32_t hid : ma->attachmentAtomIds) {
            if (id2Idx.count(hid)) ringIdxs.push_back(id2Idx[hid]);
        }
        if (ringIdxs.empty()) continue;
        for (const auto& b : g2D.bonds()) {
            uint32_t otherId = (b.atomA == ma->id) ? b.atomB : ((b.atomB == ma->id) ? b.atomA : 0);
            if (otherId != 0 && id2Idx.count(otherId)) {
                int metalIdx = id2Idx[otherId];
                baseDoc.hapticGroups.push_back({metalIdx, ringIdxs});
                for (int rIdx : ringIdxs) {
                    baseDoc.addBond(metalIdx, rIdx, 0.5, false, true);
                }
            }
        }
    }

    // Map (centerIdx, neighborIdx) -> 2D wedge elevation (+1 front, -1 back, 0 plane)
    std::unordered_map<uint64_t, int> wedgeMap;
    auto pairKey = [](int a, int b) -> uint64_t {
        return (static_cast<uint64_t>(uint32_t(a)) << 32) | uint32_t(b);
    };

    // Optional hydrogen capping for severed partial-selection bonds (preserving wedge/hash Z elevation & covalent valence!)
    if (opts.capSeveredSelectionBondsWithHydrogen && !severedCaps.empty()) {
        for (const auto& cap : severedCaps) {
            double rCH = elementInfo3D(baseDoc.atoms[size_t(cap.hostIdx)].atomicNumber).covalentRadiusAng + 0.31;
            Vec3d perp = cap.dir2D.cross({0.0, 0.0, 1.0});
            if (perp.normSq() < 1e-4) perp = {0.0, 1.0, 0.0};
            perp = perp.normalized();
            for (int c = 0; c < cap.capHCount; ++c) {
                Vec3d d = cap.dir2D;
                if (cap.capHCount == 2) d = (cap.dir2D * 0.866 + perp * (c == 0 ? 0.5 : -0.5)).normalized();
                else if (cap.capHCount == 3) {
                    double phi = double(c) * (2.0 * kPiD / 3.0);
                    d = (cap.dir2D * 0.82 + perp * (0.57 * std::cos(phi)) + Vec3d{0.0, 0.0, 0.57 * std::sin(phi)}).normalized();
                }
                int hIdx = baseDoc.addAtom(1, baseDoc.atoms[size_t(cap.hostIdx)].pos + d * rCH);
                baseDoc.addBond(cap.hostIdx, hIdx, 1.0);
                if (cap.capHCount == 1 && cap.wedgeElev != 0) {
                    wedgeMap[pairKey(cap.hostIdx, hIdx)] = cap.wedgeElev;
                }
                ++res.severedBondsCapped;
            }
        }
    }

    // 3. Extract 2D Wedge/Hash Stereochemical Reference Frames BEFORE adding remaining implicit hydrogens,
    //    and materialize implicit hydrogens cleanly!
    const int heavyCount = static_cast<int>(stdAtoms2D.size());

    for (const auto& b2 : g2D.bonds()) {
        if (!id2Idx.count(b2.atomA) || !id2Idx.count(b2.atomB)) continue;
        int ia = id2Idx[b2.atomA];
        int ib = id2Idx[b2.atomB];
        int elevA = wedgeElevationAtCenter(b2, b2.atomA);
        int elevB = wedgeElevationAtCenter(b2, b2.atomB);
        if (elevA != 0) wedgeMap[pairKey(ia, ib)] = elevA;
        if (elevB != 0) wedgeMap[pairKey(ib, ia)] = elevB;
    }

    // Add explicit hydrogens to satisfy chemical valences
    if (opts.addExplicitHydrogens) {
        for (int i = 0; i < heavyCount; ++i) {
            const uint32_t gAtomId = idxToGraphAtomId.count(i) ? idxToGraphAtomId[i] : 0u;
            const Atom* srcA = (gAtomId != 0) ? g2D.findAtom(gAtomId) : nullptr;
            int z = baseDoc.atoms[size_t(i)].atomicNumber;
            if (z <= 1) continue;

            std::vector<int> nbs = baseDoc.neighborsOf(i, false);
            double boSum = 0.0;
            bool hasArom = false;
            int existingExplicitH = 0;
            for (const auto& bd : baseDoc.bonds) {
                if (bd.isCoordination) continue;
                if (bd.atomA == i || bd.atomB == i) {
                    boSum += bd.isAromatic ? 1.5 : bd.order;
                    if (bd.isAromatic) hasArom = true;
                    int other = (bd.atomA == i) ? bd.atomB : bd.atomA;
                    if (baseDoc.atoms[size_t(other)].atomicNumber == 1) ++existingExplicitH;
                }
            }

            int hToAdd = 0;
            if (srcA && srcA->explicitHydrogens.has_value()) {
                hToAdd = std::max(0, int(*srcA->explicitHydrogens));
            } else {
                const int fullTarget = implicitHydrogenTarget(z, baseDoc.atoms[size_t(i)].formalCharge, boSum, hasArom);
                const int radElec = std::max(0, baseDoc.atoms[size_t(i)].radicalElectrons);
                if (radElec > 0 && fullTarget == 0 && z == 6 && boSum >= 3.9) {
                    // Over-saturated quaternary carbon cannot hold an unpaired valence electron
                    baseDoc.atoms[size_t(i)].radicalElectrons = 0;
                    hToAdd = 0;
                } else {
                    hToAdd = std::max(0, fullTarget - radElec);
                }
            }
            (void)existingExplicitH;

            // Check if this atom has a single wedge/hash among 3 heavy neighbors -> implicit H goes to opposite Z!
            int sumWedge = 0;
            for (int nb : nbs) sumWedge += wedgeMap[pairKey(i, nb)];

            double rXH = elementInfo3D(z).covalentRadiusAng + 0.33;
            for (int h = 0; h < hToAdd; ++h) {
                Vec3d dir = pickOpenDirection3D(baseDoc, i, nbs, h, hToAdd);
                if (nbs.size() == 3 && hToAdd == 1 && sumWedge != 0) {
                    // Place implicit H strictly on the opposite side of the 2D drawing plane from the wedge/hash!
                    Vec2 sumXY{0.0f, 0.0f};
                    for (int nb : nbs) {
                        Vec3d d = (baseDoc.atoms[size_t(nb)].pos - baseDoc.atoms[size_t(i)].pos).normalized();
                        sumXY += Vec2{float(d.x), float(d.y)};
                    }
                    Vec3d xyOut{-double(sumXY.x), -double(sumXY.y), 0.0};
                    if (xyOut.normSq() < 1e-4) xyOut = {0.25, 0.25, 0.0};
                    else xyOut = xyOut.normalized() * 0.45;
                    double hz = (sumWedge > 0) ? -0.89 : +0.89;
                    dir = Vec3d{xyOut.x, xyOut.y, hz}.normalized();
                    int hIdx = baseDoc.addAtom(1, baseDoc.atoms[size_t(i)].pos + dir * rXH);
                    baseDoc.addBond(i, hIdx, 1.0);
                    wedgeMap[pairKey(i, hIdx)] = (sumWedge > 0) ? -1 : +1;
                } else {
                    int hIdx = baseDoc.addAtom(1, baseDoc.atoms[size_t(i)].pos + dir * rXH);
                    baseDoc.addBond(i, hIdx, 1.0);
                }
                nbs.push_back(static_cast<int>(baseDoc.atoms.size()) - 1);
            }
        }
    }

    // 4. Record Ordered 4-Ligand Tetrahedral Volume Constraints & Alkene E/Z Constraints from 2D Stereochemistry!
    if (opts.enforce2DStereo) {
        for (int i = 0; i < heavyCount; ++i) {
            // Check that no wavy ambiguous bond touches this atom
            uint32_t srcId = baseDoc.atoms[size_t(i)].sourceAtomId;
            bool hasWavy = false;
            if (srcId != 0) {
                for (const auto& b2 : graph2D.bonds()) {
                    if ((b2.atomA == srcId || b2.atomB == srcId) &&
                        (b2.stereo == BondStereo::Wavy || b2.stereo == BondStereo::WavyWedge || b2.stereo == BondStereo::WavyWedgeRev)) {
                        hasWavy = true;
                        break;
                    }
                }
            }
            if (hasWavy) continue;

            std::vector<int> nbs = baseDoc.neighborsOf(i, false);
            if (nbs.size() != 4) continue;

            bool hasAnyWedge = false;
            std::array<Vec3d, 4> refPos{};
            for (int k = 0; k < 4; ++k) {
                int nb = nbs[size_t(k)];
                int w = wedgeMap[pairKey(i, nb)];
                if (w != 0) hasAnyWedge = true;
                Vec3d rel = baseDoc.atoms[size_t(nb)].pos - baseDoc.atoms[size_t(i)].pos;
                Vec3d xy{rel.x, rel.y, 0.0};
                if (xy.normSq() > 1e-6) xy = xy.normalized();
                // Construct ideal reference 3D vector around center using 2D XY direction + wedge Z elevation!
                refPos[size_t(k)] = Vec3d{xy.x, xy.y, double(w) * 0.95}.normalized();
            }
            if (!hasAnyWedge) continue;

            Vec3d d0 = refPos[0] - refPos[3];
            Vec3d d1 = refPos[1] - refPos[3];
            Vec3d d2 = refPos[2] - refPos[3];
            double v6Ref = d0.dot(d1.cross(d2));
            if (std::abs(v6Ref) > 0.08) {
                TetrahedralStereoConstraint3D tc;
                tc.centerAtom = i;
                tc.ligands = {nbs[0], nbs[1], nbs[2], nbs[3]};
                tc.targetSign = (v6Ref > 0.0) ? +1 : -1;
                baseDoc.tetrahedralConstraints.push_back(tc);
            }
        }

        // Alkene E/Z constraints from 2D double-bond geometry
        for (const auto& b2 : graph2D.bonds()) {
            if (b2.order != BondOrder::Double) continue;
            if (b2.stereo == BondStereo::CrossedDouble || b2.stereo == BondStereo::Wavy) continue;
            if (!id2Idx.count(b2.atomA) || !id2Idx.count(b2.atomB)) continue;
            int ib = id2Idx[b2.atomA];
            int ic = id2Idx[b2.atomB];
            if (baseDoc.atoms[size_t(ib)].atomicNumber != 6 && baseDoc.atoms[size_t(ib)].atomicNumber != 7) continue;
            if (baseDoc.atoms[size_t(ic)].atomicNumber != 6 && baseDoc.atoms[size_t(ic)].atomicNumber != 7) continue;

            auto nbsB = baseDoc.neighborsOf(ib, false);
            auto nbsC = baseDoc.neighborsOf(ic, false);
            int refA = -1, refD = -1;
            for (int nb : nbsB) {
                if (nb != ic && (refA < 0 || baseDoc.atoms[size_t(nb)].atomicNumber > baseDoc.atoms[size_t(refA)].atomicNumber)) {
                    refA = nb;
                }
            }
            for (int nb : nbsC) {
                if (nb != ib && (refD < 0 || baseDoc.atoms[size_t(nb)].atomicNumber > baseDoc.atoms[size_t(refD)].atomicNumber)) {
                    refD = nb;
                }
            }
            if (refA < 0 || refD < 0) continue;

            Vec3d u = (baseDoc.atoms[size_t(ic)].pos - baseDoc.atoms[size_t(ib)].pos).normalized();
            Vec3d vA = baseDoc.atoms[size_t(refA)].pos - baseDoc.atoms[size_t(ib)].pos;
            Vec3d vD = baseDoc.atoms[size_t(refD)].pos - baseDoc.atoms[size_t(ic)].pos;
            Vec3d pA = vA - u * vA.dot(u);
            Vec3d pD = vD - u * vD.dot(u);
            if (pA.norm() > 0.2 && pD.norm() > 0.2) {
                double dotAD = pA.normalized().dot(pD.normalized());
                if (std::abs(dotAD) > 0.2) {
                    AlkeneStereoConstraint3D ac;
                    ac.atomB = ib;
                    ac.atomC = ic;
                    ac.refA = refA;
                    ac.refD = refD;
                    ac.targetSign = (dotAD > 0.0) ? +1 : -1;
                    baseDoc.alkeneConstraints.push_back(ac);
                }
            }
        }
    }

    // 5. Multi-Seed 3D Coordinate Lift + Stereo-Restrained UFF-Conj3D Optimization
    // Seed 0 uses wedge-guided Z-relief + small out-of-plane puckering for sp3 rings (e.g. cyclohexane chair & norbornane bridge!);
    // Additional seeds explore varied Z puckering if any ring/cage clash or stereo constraint fails on Seed 0!
    const int nTotal = static_cast<int>(baseDoc.atoms.size());
    SpinValidationResult sv = baseDoc.validateChargeAndSpin();
    if (!sv.valid) {
        baseDoc.spinMultiplicity = (baseDoc.totalElectrons() % 2 != 0) ? 2 : 1;
    }

    Mol3DDocument bestDoc = baseDoc;
    double bestEnergy = 1e30;
    bool foundStereoValid = false;

    const int seedsToRun = std::max(1, opts.optimizeWithUff ? opts.maxEmbeddingSeeds : 1);
    for (int seed = 0; seed < seedsToRun; ++seed) {
        Mol3DDocument cand = baseDoc;
        std::mt19937 rng(20260200u + uint32_t(seed * 7919));
        std::uniform_real_distribution<double> jitter(-0.32, 0.32);

        // Lift 2D Z coordinates using wedge hints, bridgehead relief, and sp3 alternating chair puckering
        for (int i = 0; i < nTotal; ++i) {
            auto nbs = cand.neighborsOf(i, false);
            bool isSp3 = (nbs.size() >= 3);
            for (const auto& bd : cand.bonds) {
                if ((bd.atomA == i || bd.atomB == i) && (bd.isAromatic || bd.order >= 1.7)) {
                    isSp3 = false;
                }
            }
            if (std::abs(cand.atoms[size_t(i)].pos.z) < 0.05) {
                double zPucker = isSp3 ? ((i % 2 == 0 ? 0.24 : -0.24) + (seed > 0 ? jitter(rng) : 0.04 * (i % 3 - 1)))
                                       : (seed > 0 ? jitter(rng) * 0.08 : 0.0);
                cand.atoms[size_t(i)].pos.z += zPucker;
            }
        }
        // Apply strong initial wedge Z offsets so chiral centers start in the right basin of attraction
        for (int i = 0; i < heavyCount; ++i) {
            for (int nb : cand.neighborsOf(i, false)) {
                auto it = wedgeMap.find(pairKey(i, nb));
                if (it != wedgeMap.end() && it->second != 0) {
                    double zLift = double(it->second) * (cand.atoms[size_t(nb)].atomicNumber == 1 ? 0.88 : 1.05);
                    if (seed % 2 == 1 && seed > 1) zLift *= 1.25;
                    cand.atoms[size_t(nb)].pos.z = cand.atoms[size_t(i)].pos.z + zLift;
                }
            }
        }

        double finalE = 0.0;
        if (opts.optimizeWithUff) {
            UffOptions uffOpts;
            uffOpts.maxSteps = opts.uffMaxSteps;
            uffOpts.includeStereoRestraints = opts.enforce2DStereo;
            uffOpts.rmsGradToleranceKcalAng = 0.04;
            ForceFieldUFF ff(cand, uffOpts);
            auto optRes = ff.optimize(cand);
            finalE = optRes.finalEnergyKcal;

            // Assign Gasteiger charges as default partial charges for electrostatic preview
            const auto& gq = ff.gasteigerCharges();
            for (size_t ai = 0; ai < cand.atoms.size() && ai < gq.size(); ++ai) {
                cand.atoms[ai].partialCharge = gq[ai];
                cand.atoms[ai].hasPartialCharge = true;
            }
            cand.partialChargeScheme = "Gasteiger";
            cand.energyMethodLabel = "UFF-Conj3D";
        }

        std::string stereoReport;
        bool stereoOk = !opts.enforce2DStereo || cand.verifyStereoConstraints(&stereoReport);
        if (stereoOk) {
            if (!foundStereoValid || finalE < bestEnergy) {
                foundStereoValid = true;
                bestEnergy = finalE;
                bestDoc = std::move(cand);
            }
            // If seed 0 already satisfied every stereochemical constraint with low strain energy, accept immediately!
            if (seed == 0 && finalE < 250.0) break;
        } else if (!foundStereoValid && finalE < bestEnergy) {
            bestEnergy = finalE;
            bestDoc = std::move(cand);
            res.warningMessage = stereoReport;
        }
    }

    // Re-center physical molecule cleanly at origin (0, 0, 0)
    Vec3d cFinal = bestDoc.centroid(false);
    for (auto& a : bestDoc.atoms) a.pos -= cFinal;
    bestDoc.bumpGeometryRevision();

    // Honestly count verified vs total stereochemical constraints on the final structure
    res.stereoCentersTotal = static_cast<int>(bestDoc.tetrahedralConstraints.size());
    res.alkeneBondsTotal = static_cast<int>(bestDoc.alkeneConstraints.size());
    int tetVerified = 0;
    for (const auto& tc : bestDoc.tetrahedralConstraints) {
        if (tc.targetSign == 0 ||
            double(tc.targetSign) * bestDoc.signedTetrahedralVolume6(tc.ligands[0], tc.ligands[1], tc.ligands[2], tc.ligands[3]) > 0.08) {
            ++tetVerified;
        }
    }
    int alkVerified = 0;
    for (const auto& ac : bestDoc.alkeneConstraints) {
        if (ac.targetSign == 0) { ++alkVerified; continue; }
        Vec3d u = (bestDoc.atoms[size_t(ac.atomC)].pos - bestDoc.atoms[size_t(ac.atomB)].pos).normalized();
        Vec3d pA = (bestDoc.atoms[size_t(ac.refA)].pos - bestDoc.atoms[size_t(ac.atomB)].pos);
        pA -= u * pA.dot(u);
        Vec3d pD = (bestDoc.atoms[size_t(ac.refD)].pos - bestDoc.atoms[size_t(ac.atomC)].pos);
        pD -= u * pD.dot(u);
        if (double(ac.targetSign) * pA.normalized().dot(pD.normalized()) > 0.25) ++alkVerified;
    }
    res.stereoCentersPreserved = tetVerified;
    res.alkeneBondsPreserved = alkVerified;
    res.finalUffEnergyKcal = bestEnergy;

    bool allCoordsFinite = std::isfinite(bestEnergy);
    for (const auto& a : bestDoc.atoms) {
        if (!std::isfinite(a.pos.x) || !std::isfinite(a.pos.y) || !std::isfinite(a.pos.z)) {
            allCoordsFinite = false;
            break;
        }
    }
    if (!allCoordsFinite) {
        res.errorMessage = "三维嵌入生成了非有限坐标，请检查 2D 键接拓扑。";
        res.success = false;
        return res;
    }

    std::string finalStereoReport;
    const bool strictVerifyOk = !opts.enforce2DStereo || bestDoc.verifyStereoConstraints(&finalStereoReport);
    res.allStereoVerified = strictVerifyOk &&
                            (tetVerified == res.stereoCentersTotal && alkVerified == res.alkeneBondsTotal);
    if (res.allStereoVerified) {
        res.warningMessage.clear();
    } else if (res.warningMessage.empty()) {
        res.warningMessage = finalStereoReport.empty()
            ? "部分高张力或冲突立体中心未能全部满足目标构型。"
            : finalStereoReport;
    }
    res.document = std::move(bestDoc);
    if (!res.allStereoVerified && opts.enforce2DStereo && !opts.allowImperfectStereoFallback) {
        res.errorMessage = res.warningMessage;
        res.success = false;
        return res;
    }
    res.success = true;
    return res;
}

bool Builder2DTo3D::projectBackTo2D(const Mol3DDocument& doc3D,
                                    ChemGraph& targetGraph2D,
                                    Vec2 targetCenterPt,
                                    float targetBondLengthPt) {
    if (doc3D.atoms.empty()) return false;
    const double scale = double(std::max(6.0f, targetBondLengthPt)) / 1.48;
    Vec3d c3 = doc3D.centroid(false);

    // Check if sourceAtomIds still exist in targetGraph2D (requiring at least 1 matched atom so fresh H2 appends cleanly!)
    bool allMatched = true;
    int matchedAtomCount = 0;
    for (const auto& a3 : doc3D.atoms) {
        if (a3.atomicNumber == 1 && a3.sourceAtomId == 0) continue; // Newly added explicit H
        if (a3.sourceAtomId == 0 || !targetGraph2D.findAtom(a3.sourceAtomId)) {
            allMatched = false;
            break;
        }
        ++matchedAtomCount;
    }
    if (matchedAtomCount == 0) allMatched = false;

    if (allMatched) {
        std::unordered_set<uint32_t> updated2DIds;
        for (const auto& a3 : doc3D.atoms) {
            if (a3.sourceAtomId != 0) updated2DIds.insert(a3.sourceAtomId);
        }
        struct FloatingSymSnap {
            uint32_t symId = 0;
            uint32_t hostId = 0;
            Vec2 offset{};
        };
        std::vector<FloatingSymSnap> floatingSnaps;
        for (const auto& s : targetGraph2D.symbols()) {
            if (s.attachedAtomId != 0) continue;
            const uint32_t hid = targetGraph2D.resolveSymbolHostAtomId(s);
            if (hid != 0 && updated2DIds.count(hid)) {
                if (const Atom* ha = targetGraph2D.findAtom(hid)) {
                    floatingSnaps.push_back({s.id, hid, s.pos - ha->pos});
                }
            }
        }
        for (const auto& a3 : doc3D.atoms) {
            if (a3.sourceAtomId == 0) continue;
            if (Atom* a2 = targetGraph2D.findAtomMutable(a3.sourceAtomId)) {
                Vec3d rel = (a3.pos - c3) * scale;
                a2->pos = {targetCenterPt.x + float(rel.x), targetCenterPt.y - float(rel.y)};
                a2->posZ = float(rel.z);
                a2->depthShade3D = true;
            }
        }
        for (const auto& fs : floatingSnaps) {
            const Atom* ha = targetGraph2D.findAtom(fs.hostId);
            ChemSymbolAnnotation* ms = targetGraph2D.findSymbolMutable(fs.symId);
            if (ha && ms) {
                const float maxKeep = std::max(10.0f, targetBondLengthPt * 0.80f);
                Vec2 adjOff = fs.offset;
                if (adjOff.length() > maxKeep) adjOff = adjOff.normalized() * maxKeep;
                ms->attachedAtomId = fs.hostId;
                ms->offsetFromAtom = adjOff;
                ms->pos = ha->pos + adjOff;
            }
        }
        targetGraph2D.syncMultiAttachmentNodes();
        targetGraph2D.syncAttachedSymbols();
        targetGraph2D.bumpRevision();
        return true;
    }

    // Otherwise append a clean 2D+Z structure onto targetGraph2D at targetCenterPt
    std::vector<uint32_t> newIds(doc3D.atoms.size(), 0);
    for (size_t i = 0; i < doc3D.atoms.size(); ++i) {
        const auto& a3 = doc3D.atoms[i];
        if (a3.atomicNumber <= 0 || a3.isGhost) continue;
        Vec3d rel = (a3.pos - c3) * scale;
        uint32_t nid = targetGraph2D.addAtom(
            {targetCenterPt.x + float(rel.x), targetCenterPt.y - float(rel.y)},
            static_cast<uint8_t>(std::clamp(a3.atomicNumber, 1, 118)));
        if (Atom* ma = targetGraph2D.findAtomMutable(nid)) {
            ma->posZ = float(rel.z);
            ma->charge = static_cast<int8_t>(std::clamp(a3.formalCharge, -8, 8));
            ma->isotope = static_cast<uint8_t>(std::clamp(a3.isotope, 0, 250));
            ma->depthShade3D = true;
            if (a3.radicalElectrons >= 2 && doc3D.spinMultiplicity == 1) {
                ma->radicalSpinCode = 1;
            } else if (a3.radicalElectrons >= 2 && doc3D.spinMultiplicity >= 3) {
                ma->radicalSpinCode = 3;
            }
        }
        newIds[i] = nid;
    }
    for (const auto& b3 : doc3D.bonds) {
        uint32_t ua = newIds[size_t(b3.atomA)];
        uint32_t ub = newIds[size_t(b3.atomB)];
        if (ua == 0 || ub == 0) continue;
        BondOrder bo = BondOrder::Single;
        BondStereo st = BondStereo::Plain;
        if (b3.isAromatic) bo = BondOrder::Aromatic;
        else if (b3.order >= 2.5) bo = BondOrder::Triple;
        else if (b3.order >= 1.75) bo = BondOrder::Double;
        else if (b3.isCoordination || b3.order < 0.75) st = BondStereo::Dashed;
        targetGraph2D.addBond(ua, ub, bo, st);
    }
    for (size_t i = 0; i < doc3D.atoms.size(); ++i) {
        const auto& a3 = doc3D.atoms[i];
        const uint32_t nid = newIds[i];
        if (nid == 0 || a3.radicalElectrons <= 0) continue;
        const Atom* ha = targetGraph2D.findAtom(nid);
        if (!ha) continue;
        const Vec2 outDir = targetGraph2D.computeSproutDirection(nid, ha->pos + Vec2{0.0f, -10.0f});
        auto addProjSym = [&](ChemSymbolKind kind, Vec2 lat) {
            ChemSymbolAnnotation rs;
            rs.kind = kind;
            rs.attachedAtomId = nid;
            rs.sizePt = 10.0f;
            rs.offsetFromAtom = outDir * 7.8f + lat;
            rs.pos = ha->pos + rs.offsetFromAtom;
            rs.angleRad = std::atan2(outDir.y, outDir.x);
            targetGraph2D.addSymbol(rs);
        };
        if (a3.radicalElectrons == 1) {
            addProjSym(ChemSymbolKind::RadicalDot, {0.0f, 0.0f});
        } else if (doc3D.spinMultiplicity == 1) {
            addProjSym(ChemSymbolKind::LonePairDots, {0.0f, 0.0f});
        } else {
            const Vec2 perp{-outDir.y, outDir.x};
            addProjSym(ChemSymbolKind::RadicalDot, perp * 2.2f);
            addProjSym(ChemSymbolKind::RadicalDot, perp * (-2.2f));
        }
    }
    targetGraph2D.bumpRevision();
    return true;
}

} // namespace xdc::mol3d
