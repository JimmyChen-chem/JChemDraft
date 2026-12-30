// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "Builder3DOps.hpp"
#include "ForceFieldUFF.hpp"
#include <cmath>
#include <queue>
#include <unordered_set>

namespace xdc::mol3d {

const std::vector<CoordGeometryPreset>& Builder3DOps::allCoordinationGeometries() {
    static const std::vector<CoordGeometryPreset> presets = []() {
        const double s3 = 1.0 / std::sqrt(3.0);
        const double c120 = -0.5, s120 = std::sqrt(3.0) * 0.5;
        const double bentHalf = 52.25 * kDegToRadD; // 104.5 deg total
        const double pyrTilt = 19.5 * kDegToRadD;
        const double cp = std::cos(pyrTilt), sp = -std::sin(pyrTilt);

        return std::vector<CoordGeometryPreset>{
            {ElementCoordGeometry::BareAtom, "单原子 / 离子 (0 价)", "Bare Atom / Ion (0)", {}},
            {ElementCoordGeometry::Monovalent, "端基单价 (1 键)", "Monovalent (1)",
                {{1.0, 0.0, 0.0}}},
            {ElementCoordGeometry::Linear, "直线形 sp (2 键, 180°)", "Linear sp (2, 180°)",
                {{1.0, 0.0, 0.0}, {-1.0, 0.0, 0.0}}},
            {ElementCoordGeometry::Bent, "折线形 V 型 (2 键, 104.5°)", "Bent / V-Shaped (2, 104.5°)",
                {{std::sin(bentHalf), std::cos(bentHalf), 0.0}, {-std::sin(bentHalf), std::cos(bentHalf), 0.0}}},
            {ElementCoordGeometry::TrigonalPlanar, "平面三角形 sp² (3 键, 120°)", "Trigonal Planar sp² (3, 120°)",
                {{1.0, 0.0, 0.0}, {c120, s120, 0.0}, {c120, -s120, 0.0}}},
            {ElementCoordGeometry::TrigonalPyramidal, "三角锥形 (3 键, ~107°)", "Trigonal Pyramidal (3, ~107°)",
                {{cp, 0.0, sp}, {cp * c120, cp * s120, sp}, {cp * c120, -cp * s120, sp}}},
            {ElementCoordGeometry::TShaped, "T 字形 (3 键, 90°/180°)", "T-Shaped (3, 90°/180°)",
                {{1.0, 0.0, 0.0}, {-1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}}},
            {ElementCoordGeometry::Tetrahedral, "正四面体 sp³ (4 键, 109.5°)", "Tetrahedral sp³ (4, 109.5°)",
                {{ s3,  s3,  s3}, { s3, -s3, -s3}, {-s3,  s3, -s3}, {-s3, -s3,  s3}}},
            {ElementCoordGeometry::SquarePlanar, "平面四方形 dsp² (4 键, 90°)", "Square Planar dsp² (4, 90°)",
                {{1.0, 0.0, 0.0}, {-1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, -1.0, 0.0}}},
            {ElementCoordGeometry::Seesaw, "跷跷板形 (4 键)", "Seesaw (4)",
                {{0.0, 0.0, 1.0}, {0.0, 0.0, -1.0}, {0.5, 0.8660254, 0.0}, {0.5, -0.8660254, 0.0}}},
            {ElementCoordGeometry::TrigonalBipyramidal, "三角双锥 sp³d (5 键)", "Trigonal Bipyramidal sp³d (5)",
                {{0.0, 0.0, 1.0}, {0.0, 0.0, -1.0}, {1.0, 0.0, 0.0}, {c120, s120, 0.0}, {c120, -s120, 0.0}}},
            {ElementCoordGeometry::SquarePyramidal, "四方锥形 (5 键)", "Square Pyramidal (5)",
                {{0.0, 0.0, 1.0}, {1.0, 0.0, 0.0}, {-1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, -1.0, 0.0}}},
            {ElementCoordGeometry::Octahedral, "正八面体 d²sp³ (6 键, 90°)", "Octahedral d²sp³ (6, 90°)",
                {{1.0, 0.0, 0.0}, {-1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, -1.0, 0.0}, {0.0, 0.0, 1.0}, {0.0, 0.0, -1.0}}}
        };
    }();
    return presets;
}

ElementCoordGeometry Builder3DOps::defaultGeometryForElement(int z) {
    if (z <= 0) return ElementCoordGeometry::BareAtom;
    if (z == 1 || z == 9 || z == 17 || z == 35 || z == 53) return ElementCoordGeometry::Monovalent;
    if (z == 2 || z == 10 || z == 18 || z == 36 || z == 54) return ElementCoordGeometry::BareAtom;
    if (z == 3 || z == 11 || z == 19) return ElementCoordGeometry::Monovalent;
    if (z == 4) return ElementCoordGeometry::Linear;
    if (z == 5 || z == 13) return ElementCoordGeometry::TrigonalPlanar;
    if (z == 6 || z == 14 || z == 32 || z == 50) return ElementCoordGeometry::Tetrahedral;
    if (z == 7 || z == 15 || z == 33) return ElementCoordGeometry::TrigonalPyramidal;
    if (z == 8 || z == 16 || z == 34) return ElementCoordGeometry::Bent;
    if (z == 28 || z == 46 || z == 78 || z == 79) return ElementCoordGeometry::SquarePlanar; // Ni, Pd, Pt, Au
    if (z >= 21 && z <= 30) return ElementCoordGeometry::Octahedral;
    if (z >= 39 && z <= 48) return ElementCoordGeometry::Octahedral;
    if (z >= 72 && z <= 80) return ElementCoordGeometry::Octahedral;
    return ElementCoordGeometry::Tetrahedral;
}

std::vector<ElementCoordGeometry> Builder3DOps::commonGeometriesForElement(int z) {
    if (z <= 0) {
        return {ElementCoordGeometry::BareAtom};
    }
    if (z == 1 || z == 9 || z == 17 || z == 35 || z == 53) {
        return {ElementCoordGeometry::Monovalent, ElementCoordGeometry::BareAtom, ElementCoordGeometry::Linear};
    }
    if (z == 6 || z == 14) {
        return {ElementCoordGeometry::Tetrahedral, ElementCoordGeometry::TrigonalPlanar,
                ElementCoordGeometry::Linear, ElementCoordGeometry::TrigonalPyramidal,
                ElementCoordGeometry::TrigonalBipyramidal, ElementCoordGeometry::BareAtom};
    }
    if (z == 7) {
        return {ElementCoordGeometry::TrigonalPyramidal, ElementCoordGeometry::TrigonalPlanar,
                ElementCoordGeometry::Tetrahedral, ElementCoordGeometry::Bent,
                ElementCoordGeometry::Linear, ElementCoordGeometry::Monovalent, ElementCoordGeometry::BareAtom};
    }
    if (z == 8) {
        return {ElementCoordGeometry::Bent, ElementCoordGeometry::Monovalent,
                ElementCoordGeometry::TrigonalPyramidal, ElementCoordGeometry::TrigonalPlanar,
                ElementCoordGeometry::BareAtom};
    }
    if (z == 15 || z == 33) {
        return {ElementCoordGeometry::TrigonalPyramidal, ElementCoordGeometry::Tetrahedral,
                ElementCoordGeometry::TrigonalBipyramidal, ElementCoordGeometry::Octahedral, ElementCoordGeometry::BareAtom};
    }
    if (z == 16 || z == 34) {
        return {ElementCoordGeometry::Bent, ElementCoordGeometry::TrigonalPyramidal,
                ElementCoordGeometry::Tetrahedral, ElementCoordGeometry::Seesaw,
                ElementCoordGeometry::Octahedral, ElementCoordGeometry::Monovalent, ElementCoordGeometry::BareAtom};
    }
    // Transition metals & main-group coordination centers: expose full coordination spectrum!
    return {
        ElementCoordGeometry::Octahedral,
        ElementCoordGeometry::SquarePlanar,
        ElementCoordGeometry::Tetrahedral,
        ElementCoordGeometry::TrigonalBipyramidal,
        ElementCoordGeometry::SquarePyramidal,
        ElementCoordGeometry::TrigonalPlanar,
        ElementCoordGeometry::TShaped,
        ElementCoordGeometry::Linear,
        ElementCoordGeometry::Bent,
        ElementCoordGeometry::Monovalent,
        ElementCoordGeometry::BareAtom
    };
}

std::string Builder3DOps::commonValenceSummaryForElement(int z, bool isGhostCenter, bool chinese) {
    if (z <= 0) {
        if (isGhostCenter) {
            return chinese
                ? "鬼原子 Bq (Z=0，无核电荷/无电子/无基函数)：用于 NICS(0) 环心、NICS(1) 环平面法向 ±1 Å 磁屏蔽与空间静电势探针。"
                : "Ghost Atom Bq (Z=0, no nuclear charge/electrons/basis): NICS(0)/NICS(1) magnetic shielding & spatial probe.";
        }
        return chinese
            ? "几何虚原子 X (Z=0，无物理核与基函数)：用于茂金属 η⁵ 环心辅助定位或 Z-Matrix 内坐标共线参考中心。"
            : "Dummy Atom X (Z=0, geometric helper): eta5-ring centroid or Z-Matrix collinear reference point.";
    }
    std::string ghostPrefix;
    if (isGhostCenter) {
        ghostPrefix = chinese
            ? "【带基组鬼原子 -Bq / ORCA : (BSSE Counterpoise)】 "
            : "[Basis Ghost -Bq / ORCA : (BSSE Counterpoise)] ";
    }
    if (z == 1) {
        return ghostPrefix + (chinese
            ? "常见价态: 1 价端基 (-H)；量化建模亦支持双配位桥氢 (B-H-B / 氢转移过渡态) 与自由质子/氢负离子。"
            : "Common: monovalent (-H); unrestricted building also supports bridging H (B-H-B / H-transfer TS) and bare H+/H-.");
    }
    if (z == 5 || z == 13 || z == 31 || z == 49) {
        return ghostPrefix + (chinese
            ? "常见价态/构型: 3 价平面三角形 sp² (BR₃)、4 价正四面体配位 (BH₄⁻ / 路易斯酸碱加合物)、5/6 配位超价簇。"
            : "Common: trivalent trigonal planar sp² (BR3), 4-coord tetrahedral adduct (BH4-), 5/6-coord complexes.");
    }
    if (z == 6 || z == 14 || z == 32 || z == 50) {
        return ghostPrefix + (chinese
            ? "常见价态/构型: 4 价正四面体 sp³ (-CH₃)、平面三角形 sp² (=CH₂/芳碳/碳正)、直线 sp (≡CH/炔腈)、五配位三角双锥 (SN2 过渡态)。"
            : "Common: tetravalent sp³ (-CH3), trigonal planar sp² (=CH2/aryl), linear sp (≡CH), 5-coord trigonal bipyramidal (SN2 TS).");
    }
    if (z == 7) {
        return ghostPrefix + (chinese
            ? "常见价态/构型: 3 价三角锥 (-NH₂/胺)、平面三角 sp² (酰胺/亚胺/芳氮)、4 价正四面体 (-NH₃⁺/季铵)、直线 sp (重氮/叠氮)。"
            : "Common: trivalent pyramidal (-NH2), planar sp² (amide/imine), 4-coord tetrahedral (-NH3+/ammonium), linear sp.");
    }
    if (z == 8) {
        return ghostPrefix + (chinese
            ? "常见价态/构型: 2 价折线形 (-OH/醚/水)、端基双键 (=O 羰基/亚砜)、3 价三角锥 (-OH₂⁺ 𨦡盐)、单原子氧离子。"
            : "Common: divalent bent (-OH/ether), terminal double (=O carbonyl), trivalent oxonium (-OH2+), bare oxide.");
    }
    if (z == 15 || z == 33 || z == 51) {
        return ghostPrefix + (chinese
            ? "常见价态/构型: 3 价三角锥 (PR₃)、4 价正四面体 (P=O 膦氧化物/鏻盐)、5 价三角双锥 (PF₅)、6 价正八面体 (PF₆⁻)。"
            : "Common: III pyramidal (PR3), V tetrahedral (R3P=O / PR4+), V trigonal bipyramidal (PF5), VI octahedral (PF6-).");
    }
    if (z == 16 || z == 34 || z == 52) {
        return ghostPrefix + (chinese
            ? "常见价态/构型: 2 价折线形 (-SH/硫醚)、3 价三角锥 (亚砜 R₂S=O)、4 价正四面体/跷跷板 (砜 R₂SO₂ / SF₄)、6 价正八面体 (SF₆)。"
            : "Common: II bent (-SH/thioether), IV pyramidal/seesaw (sulfoxide/SF4), VI tetrahedral/octahedral (sulfone/SF6).");
    }
    if (z == 9 || z == 17 || z == 35 || z == 53) {
        return ghostPrefix + (chinese
            ? "常见价态/构型: 1 价端基 (-X)、卤素负离子 (裸原子)；Cl/Br/I 亦支持 T 字形 (ClF₃)、四方锥 (IF₅) 及高价超卤素构型。"
            : "Common: monovalent (-X), bare halide (X-); heavy halogens also support T-shaped (XF3), square pyramidal (XF5), and bridging TS.");
    }
    if (isTransitionOrInnerMetal3D(z)) {
        return ghostPrefix + (chinese
            ? "过渡/内过渡金属配位中心: 支持正八面体 (6 配位)、平面四方 (d⁸ Pd/Pt/Ni/Au)、正四面体、三角双锥、四方锥与直线二配位，配位数无上限限制。"
            : "Transition metal center: Octahedral (6), Square Planar (d8), Tetrahedral (4), Trigonal Bipyramidal (5), Linear (2); unrestricted coordination.");
    }
    return ghostPrefix + (chinese
        ? "支持自由选择配位几何构型与键级，点击主视口任意原子或空白处即可无价态限制拼接建模。"
        : "Select any coordination geometry and bond order; splice freely without formal-valence restrictions.");
}

Vec3d Builder3DOps::findLeastCrowdedUnitDirection(const Mol3DDocument& doc, int anchorAtomIdx) {
    if (anchorAtomIdx < 0 || size_t(anchorAtomIdx) >= doc.atoms.size()) {
        return {1.0, 0.0, 0.0};
    }
    const Vec3d p0 = doc.atoms[size_t(anchorAtomIdx)].pos;
    const auto nbs = doc.neighborsOf(anchorAtomIdx, true);
    if (nbs.empty()) {
        if (doc.atoms.size() <= 1) return {1.0, 0.0, 0.0};
        Vec3d away = (p0 - doc.centroid(false));
        return (away.normSq() > 1e-6) ? away.normalized() : Vec3d{1.0, 0.0, 0.0};
    }
    if (nbs.size() == 1) {
        Vec3d u0 = (doc.atoms[size_t(nbs[0])].pos - p0).normalized({-1.0, 0.0, 0.0});
        const int zCenter = doc.atoms[size_t(anchorAtomIdx)].atomicNumber;
        int bi0 = doc.findBondIndex(anchorAtomIdx, nbs[0]);
        const double bo0 = (bi0 >= 0) ? (doc.bonds[size_t(bi0)].isAromatic ? 1.5 : doc.bonds[size_t(bi0)].order) : 1.0;
        const auto defGeom = defaultGeometryForElement(zCenter);
        double targetAngleDeg = 109.47122;
        if (defGeom == ElementCoordGeometry::Linear || bo0 >= 2.5) {
            return (-u0).normalized({1.0, 0.0, 0.0});
        } else if (defGeom == ElementCoordGeometry::Bent) {
            targetAngleDeg = (zCenter == 8) ? 104.5 : 96.0;
        } else if (defGeom == ElementCoordGeometry::TrigonalPyramidal) {
            targetAngleDeg = (zCenter == 7) ? 107.0 : 98.0;
        } else if (defGeom == ElementCoordGeometry::TrigonalPlanar || bo0 >= 1.4) {
            targetAngleDeg = 120.0;
        } else if (defGeom == ElementCoordGeometry::SquarePlanar || defGeom == ElementCoordGeometry::Octahedral) {
            targetAngleDeg = 90.0;
        }
        Vec3d helper = (std::abs(u0.z) < 0.85) ? Vec3d{0.0, 0.0, 1.0} : Vec3d{0.0, 1.0, 0.0};
        Vec3d perp = (helper - u0 * u0.dot(helper)).normalized({0.0, 1.0, 0.0});
        const double th = targetAngleDeg * kDegToRadD;
        return (u0 * std::cos(th) + perp * std::sin(th)).normalized({1.0, 0.0, 0.0});
    }

    std::vector<Vec3d> nbDirs;
    nbDirs.reserve(nbs.size());
    for (int nb : nbs) {
        Vec3d d = doc.atoms[size_t(nb)].pos - p0;
        if (d.normSq() > 1e-8) nbDirs.push_back(d.normalized());
    }
    if (nbDirs.empty()) return {1.0, 0.0, 0.0};

    if (nbDirs.size() == 3) {
        Vec3d s = nbDirs[0] + nbDirs[1] + nbDirs[2];
        if (s.norm() > 0.32) {
            return (-s).normalized();
        }
    }

    constexpr int kSamples = 162;
    const double goldenAngle = kPiD * (3.0 - std::sqrt(5.0));
    Vec3d bestDir{1.0, 0.0, 0.0};
    double bestScore = -1e30;
    for (int k = 0; k < kSamples; ++k) {
        double zk = 1.0 - (2.0 * (double(k) + 0.5)) / double(kSamples);
        double rxy = std::sqrt(std::max(0.0, 1.0 - zk * zk));
        double phik = double(k) * goldenAngle;
        Vec3d cand{rxy * std::cos(phik), rxy * std::sin(phik), zk};

        double minConeSep = 2.0;
        for (const Vec3d& u : nbDirs) {
            minConeSep = std::min(minConeSep, 1.0 - cand.dot(u));
        }
        double stericPenalty = 0.0;
        Vec3d probePt = p0 + cand * 1.45;
        for (size_t i = 0; i < doc.atoms.size(); ++i) {
            if (int(i) == anchorAtomIdx) continue;
            double d2 = (doc.atoms[i].pos - probePt).normSq();
            if (d2 < 20.25) stericPenalty += 0.015 / std::max(0.25, d2);
        }
        double score = minConeSep - stericPenalty;
        if (score > bestScore) {
            bestScore = score;
            bestDir = cand;
        }
    }
    return bestDir.normalized({1.0, 0.0, 0.0});
}

BuilderFragment3D Builder3DOps::makeElementFragment(int atomicNumber,
                                                     ElementCoordGeometry geom,
                                                     double centralBondOrder,
                                                     bool isGhostCenter) {
    const int clampedZ = std::clamp(atomicNumber, 0, 118);
    const auto& ei = elementInfo3D(clampedZ);
    const auto& allG = allCoordinationGeometries();
    const CoordGeometryPreset* preset = &allG[0];
    if (clampedZ > 0) {
        for (const auto& p : allG) {
            if (p.geometry == geom) { preset = &p; break; }
        }
    }

    const std::string symStr = (clampedZ == 0)
        ? (isGhostCenter ? "Bq" : "X")
        : (isGhostCenter ? (std::string(ei.symbol) + "-Bq") : std::string(ei.symbol));

    BuilderFragment3D frag;
    frag.id = std::string("elem_") + symStr + "_" + std::to_string(int(preset->geometry));
    frag.categoryId = "Element";
    frag.nameZh = symStr + " — " + preset->displayNameZh;
    frag.nameEn = symStr + " — " + preset->displayNameEn;
    frag.fragmentDoc.title = frag.nameEn;

    int cIdx = frag.fragmentDoc.addAtom(clampedZ, {0.0, 0.0, 0.0});
    frag.fragmentDoc.atoms[size_t(cIdx)].isGhost = isGhostCenter;
    frag.attachmentBondOrder = (clampedZ == 0 && centralBondOrder < 0.0)
        ? 0.0
        : std::clamp(centralBondOrder, 0.0, 3.0);

    if (clampedZ > 0 && !isGhostCenter) {
        double rXH = ei.covalentRadiusAng + 0.32;
        for (size_t i = 0; i < preset->unitDirections.size(); ++i) {
            if (clampedZ == 1) {
                break;
            }
            int hIdx = frag.fragmentDoc.addAtom(1, preset->unitDirections[i].normalized() * rXH);
            frag.fragmentDoc.addBond(cIdx, hIdx, 1.0);
        }
    }
    frag.linkAtomIndex = (frag.fragmentDoc.atoms.size() > 1) ? 1 : 0;
    return frag;
}

std::vector<BuilderFragment3D> Builder3DOps::builtinFragmentLibrary() {
    std::vector<BuilderFragment3D> lib;

    auto finishWithUff = [&](BuilderFragment3D& f, int defaultLinkH) {
        UffOptions uo;
        uo.maxSteps = 120;
        uo.rmsGradToleranceKcalAng = 0.03;
        ForceFieldUFF ff(f.fragmentDoc, uo);
        ff.optimize(f.fragmentDoc);
        Vec3d c = f.fragmentDoc.centroid(false);
        for (auto& a : f.fragmentDoc.atoms) a.pos -= c;
        f.linkAtomIndex = std::clamp(defaultLinkH, 0, int(f.fragmentDoc.atoms.size()) - 1);
        lib.push_back(std::move(f));
    };

    // 1. Methyl (-CH3): C0 + H1(link), H2, H3, H4
    {
        BuilderFragment3D f = makeElementFragment(6, ElementCoordGeometry::Tetrahedral);
        f.id = "rg_me"; f.categoryId = "R-Groups"; f.nameZh = "甲基 (-Me / -CH3)"; f.nameEn = "Methyl (-Me)";
        f.linkAtomIndex = 1;
        lib.push_back(std::move(f));
    }
    // 2. Ethyl (-Et / -CH2CH3)
    {
        BuilderFragment3D f;
        f.id = "rg_et"; f.categoryId = "R-Groups"; f.nameZh = "乙基 (-Et)"; f.nameEn = "Ethyl (-Et)";
        int c0 = f.fragmentDoc.addAtom(6, {0.0, 0.0, 0.0});
        int c1 = f.fragmentDoc.addAtom(6, {1.53, 0.0, 0.0});
        f.fragmentDoc.addBond(c0, c1, 1.0);
        int hLink = f.fragmentDoc.addAtom(1, {-0.55, 0.92, 0.0});
        int h0a = f.fragmentDoc.addAtom(1, {-0.55, -0.46, 0.80});
        int h0b = f.fragmentDoc.addAtom(1, {-0.55, -0.46, -0.80});
        f.fragmentDoc.addBond(c0, hLink, 1.0);
        f.fragmentDoc.addBond(c0, h0a, 1.0);
        f.fragmentDoc.addBond(c0, h0b, 1.0);
        int h1a = f.fragmentDoc.addAtom(1, {2.08, -0.92, 0.0});
        int h1b = f.fragmentDoc.addAtom(1, {2.08, 0.46, 0.80});
        int h1c = f.fragmentDoc.addAtom(1, {2.08, 0.46, -0.80});
        f.fragmentDoc.addBond(c1, h1a, 1.0);
        f.fragmentDoc.addBond(c1, h1b, 1.0);
        f.fragmentDoc.addBond(c1, h1c, 1.0);
        finishWithUff(f, hLink);
    }
    // 3. tert-Butyl (-tBu)
    {
        BuilderFragment3D f;
        f.id = "rg_tbu"; f.categoryId = "R-Groups"; f.nameZh = "叔丁基 (-tBu)"; f.nameEn = "tert-Butyl (-tBu)";
        int c0 = f.fragmentDoc.addAtom(6, {0.0, 0.0, 0.0});
        int hLink = f.fragmentDoc.addAtom(1, {0.0, 0.0, -1.09});
        f.fragmentDoc.addBond(c0, hLink, 1.0);
        const Vec3d dirs[3] = {{1.0, 0.0, 0.35}, {-0.5, 0.866, 0.35}, {-0.5, -0.866, 0.35}};
        for (int m = 0; m < 3; ++m) {
            Vec3d mcPos = dirs[m].normalized() * 1.53;
            int cm = f.fragmentDoc.addAtom(6, mcPos);
            f.fragmentDoc.addBond(c0, cm, 1.0);
            Vec3d u = dirs[m].normalized();
            Vec3d e1 = u.cross({0.0, 0.0, 1.0}).normalized({0.0, 1.0, 0.0});
            Vec3d e2 = u.cross(e1).normalized();
            for (int k = 0; k < 3; ++k) {
                double phi = (double(k) * 120.0 + 60.0) * kDegToRadD;
                Vec3d hd = (u * 0.33 + (e1 * std::cos(phi) + e2 * std::sin(phi)) * 0.94).normalized();
                int hm = f.fragmentDoc.addAtom(1, mcPos + hd * 1.09);
                f.fragmentDoc.addBond(cm, hm, 1.0);
            }
        }
        finishWithUff(f, hLink);
    }
    // 4. Phenyl / Benzene (C6H6 with H6 as default link -> -Ph, or placed alone as Benzene!)
    auto makeAromatic6 = [&](const char* id, const char* cat, const char* zh, const char* en, int heteroZAt0) {
        BuilderFragment3D f;
        f.id = id; f.categoryId = cat; f.nameZh = zh; f.nameEn = en;
        int ring[6];
        for (int k = 0; k < 6; ++k) {
            double ang = double(k) * 60.0 * kDegToRadD;
            int z = (k == 0 && heteroZAt0 > 0) ? heteroZAt0 : 6;
            ring[k] = f.fragmentDoc.addAtom(z, {1.395 * std::cos(ang), 1.395 * std::sin(ang), 0.0});
        }
        for (int k = 0; k < 6; ++k) {
            f.fragmentDoc.addBond(ring[k], ring[(k + 1) % 6], 1.5, true);
        }
        int firstH = 0;
        for (int k = 0; k < 6; ++k) {
            if (k == 0 && heteroZAt0 == 7) continue; // Pyridine N lone pair
            double ang = double(k) * 60.0 * kDegToRadD;
            int hk = f.fragmentDoc.addAtom(1, {2.48 * std::cos(ang), 2.48 * std::sin(ang), 0.0});
            f.fragmentDoc.addBond(ring[k], hk, 1.0);
            if (firstH == 0) firstH = hk;
        }
        finishWithUff(f, firstH);
    };
    makeAromatic6("ring_benzene", "Rings", "苯环 / 苯基 (Ph / C6H6)", "Benzene / Phenyl (-Ph)", 0);
    makeAromatic6("ring_pyridine", "Rings", "吡啶环 (Pyridine)", "Pyridine / Pyridyl", 7);

    // 5. Chair Cyclohexane (C6H12, equatorial H on C1 as default link)
    {
        BuilderFragment3D f;
        f.id = "ring_cyclohexane"; f.categoryId = "Rings";
        f.nameZh = "椅式环己烷 (Cyclohexane Chair)"; f.nameEn = "Cyclohexane (Chair)";
        int ring[6];
        for (int k = 0; k < 6; ++k) {
            double ang = double(k) * 60.0 * kDegToRadD;
            double z = (k % 2 == 0) ? 0.25 : -0.25;
            ring[k] = f.fragmentDoc.addAtom(6, {1.45 * std::cos(ang), 1.45 * std::sin(ang), z});
        }
        for (int k = 0; k < 6; ++k) f.fragmentDoc.addBond(ring[k], ring[(k + 1) % 6], 1.0);
        int eqH0 = 0;
        for (int k = 0; k < 6; ++k) {
            double ang = double(k) * 60.0 * kDegToRadD;
            double sgn = (k % 2 == 0) ? 1.0 : -1.0;
            int hAx = f.fragmentDoc.addAtom(1, f.fragmentDoc.atoms[size_t(ring[k])].pos + Vec3d{0.0, 0.0, sgn * 1.09});
            int hEq = f.fragmentDoc.addAtom(1, f.fragmentDoc.atoms[size_t(ring[k])].pos +
                                                Vec3d{std::cos(ang) * 1.02, std::sin(ang) * 1.02, -sgn * 0.35});
            f.fragmentDoc.addBond(ring[k], hAx, 1.0);
            f.fragmentDoc.addBond(ring[k], hEq, 1.0);
            if (k == 0) eqH0 = hEq;
        }
        finishWithUff(f, eqH0);
    }

    // 6. Cyclopentadienyl / Cyclopentane 5-ring (C5H5 / C5H6)
    {
        BuilderFragment3D f;
        f.id = "ring_cp"; f.categoryId = "Rings";
        f.nameZh = "环戊二烯 (Cyclopentadiene)"; f.nameEn = "Cyclopentadiene";
        int ring[5];
        for (int k = 0; k < 5; ++k) {
            double ang = double(k) * 72.0 * kDegToRadD;
            ring[k] = f.fragmentDoc.addAtom(6, {1.21 * std::cos(ang), 1.21 * std::sin(ang), 0.0});
        }
        f.fragmentDoc.addBond(ring[0], ring[1], 1.0);
        f.fragmentDoc.addBond(ring[1], ring[2], 2.0);
        f.fragmentDoc.addBond(ring[2], ring[3], 1.0);
        f.fragmentDoc.addBond(ring[3], ring[4], 2.0);
        f.fragmentDoc.addBond(ring[4], ring[0], 1.0);
        int h0a = f.fragmentDoc.addAtom(1, f.fragmentDoc.atoms[0].pos + Vec3d{0.85, 0.0, 0.72});
        int h0b = f.fragmentDoc.addAtom(1, f.fragmentDoc.atoms[0].pos + Vec3d{0.85, 0.0, -0.72});
        f.fragmentDoc.addBond(ring[0], h0a, 1.0);
        f.fragmentDoc.addBond(ring[0], h0b, 1.0);
        for (int k = 1; k < 5; ++k) {
            double ang = double(k) * 72.0 * kDegToRadD;
            int hk = f.fragmentDoc.addAtom(1, {2.28 * std::cos(ang), 2.28 * std::sin(ang), 0.0});
            f.fragmentDoc.addBond(ring[k], hk, 1.0);
        }
        finishWithUff(f, h0a);
    }

    // 7. Carboxyl (-COOH: H-COOH where H on C is the leaving link H!)
    {
        BuilderFragment3D f;
        f.id = "rg_cooh"; f.categoryId = "R-Groups";
        f.nameZh = "羧基 (-COOH)"; f.nameEn = "Carboxyl (-COOH)";
        int c = f.fragmentDoc.addAtom(6, {0.0, 0.0, 0.0});
        int o1 = f.fragmentDoc.addAtom(8, {0.62, 1.06, 0.0});
        int o2 = f.fragmentDoc.addAtom(8, {0.68, -1.12, 0.0});
        int ho = f.fragmentDoc.addAtom(1, {1.64, -1.05, 0.0});
        int hLink = f.fragmentDoc.addAtom(1, {-1.09, 0.0, 0.0});
        f.fragmentDoc.addBond(c, o1, 2.0);
        f.fragmentDoc.addBond(c, o2, 1.0);
        f.fragmentDoc.addBond(o2, ho, 1.0);
        f.fragmentDoc.addBond(c, hLink, 1.0);
        finishWithUff(f, hLink);
    }

    // 8. Formyl / Aldehyde (-CHO)
    {
        BuilderFragment3D f;
        f.id = "rg_cho"; f.categoryId = "R-Groups";
        f.nameZh = "醛基 (-CHO)"; f.nameEn = "Formyl (-CHO)";
        int c = f.fragmentDoc.addAtom(6, {0.0, 0.0, 0.0});
        int o = f.fragmentDoc.addAtom(8, {0.62, 1.06, 0.0});
        int ha = f.fragmentDoc.addAtom(1, {0.55, -0.95, 0.0});
        int hLink = f.fragmentDoc.addAtom(1, {-1.09, 0.0, 0.0});
        f.fragmentDoc.addBond(c, o, 2.0);
        f.fragmentDoc.addBond(c, ha, 1.0);
        f.fragmentDoc.addBond(c, hLink, 1.0);
        finishWithUff(f, hLink);
    }

    // 9. Cyano (-CN)
    {
        BuilderFragment3D f;
        f.id = "rg_cn"; f.categoryId = "R-Groups";
        f.nameZh = "氰基 (-CN)"; f.nameEn = "Cyano (-CN)";
        int c = f.fragmentDoc.addAtom(6, {0.0, 0.0, 0.0});
        int n = f.fragmentDoc.addAtom(7, {1.16, 0.0, 0.0});
        int hLink = f.fragmentDoc.addAtom(1, {-1.07, 0.0, 0.0});
        f.fragmentDoc.addBond(c, n, 3.0);
        f.fragmentDoc.addBond(c, hLink, 1.0);
        finishWithUff(f, hLink);
    }

    // 10. Trifluoromethyl (-CF3)
    {
        BuilderFragment3D f;
        f.id = "rg_cf3"; f.categoryId = "R-Groups";
        f.nameZh = "三氟甲基 (-CF3)"; f.nameEn = "Trifluoromethyl (-CF3)";
        int c = f.fragmentDoc.addAtom(6, {0.0, 0.0, 0.0});
        int hLink = f.fragmentDoc.addAtom(1, {-1.09, 0.0, 0.0});
        int f1 = f.fragmentDoc.addAtom(9, {0.45, 1.26, 0.0});
        int f2 = f.fragmentDoc.addAtom(9, {0.45, -0.63, 1.09});
        int f3 = f.fragmentDoc.addAtom(9, {0.45, -0.63, -1.09});
        f.fragmentDoc.addBond(c, hLink, 1.0);
        f.fragmentDoc.addBond(c, f1, 1.0);
        f.fragmentDoc.addBond(c, f2, 1.0);
        f.fragmentDoc.addBond(c, f3, 1.0);
        finishWithUff(f, hLink);
    }

    // 11. Nitro (-NO2)
    {
        BuilderFragment3D f;
        f.id = "rg_no2"; f.categoryId = "R-Groups";
        f.nameZh = "硝基 (-NO2)"; f.nameEn = "Nitro (-NO2)";
        int n = f.fragmentDoc.addAtom(7, {0.0, 0.0, 0.0}, +1);
        int o1 = f.fragmentDoc.addAtom(8, {0.62, 1.08, 0.0});
        int o2 = f.fragmentDoc.addAtom(8, {0.62, -1.08, 0.0}, -1);
        int hLink = f.fragmentDoc.addAtom(1, {-1.02, 0.0, 0.0});
        f.fragmentDoc.addBond(n, o1, 2.0);
        f.fragmentDoc.addBond(n, o2, 1.0);
        f.fragmentDoc.addBond(n, hLink, 1.0);
        finishWithUff(f, hLink);
    }

    // 12. Hydroxyl (-OH) & Amino (-NH2)
    {
        BuilderFragment3D f = makeElementFragment(8, ElementCoordGeometry::Bent);
        f.id = "rg_oh"; f.categoryId = "R-Groups"; f.nameZh = "羟基 (-OH / H2O)"; f.nameEn = "Hydroxyl (-OH / H2O)";
        f.linkAtomIndex = 1;
        lib.push_back(std::move(f));
    }
    {
        BuilderFragment3D f = makeElementFragment(7, ElementCoordGeometry::TrigonalPyramidal);
        f.id = "rg_nh2"; f.categoryId = "R-Groups"; f.nameZh = "氨基 (-NH2 / NH3)"; f.nameEn = "Amino (-NH2 / NH3)";
        f.linkAtomIndex = 1;
        lib.push_back(std::move(f));
    }
    // 13. Carbonyl Ligand (CO) for Organometallic Complexes
    {
        BuilderFragment3D f;
        f.id = "lig_co"; f.categoryId = "Ligands";
        f.nameZh = "羰基配体 (-CO)"; f.nameEn = "Carbonyl Ligand (-CO)";
        int c = f.fragmentDoc.addAtom(6, {0.0, 0.0, 0.0});
        int o = f.fragmentDoc.addAtom(8, {1.14, 0.0, 0.0});
        int hLink = f.fragmentDoc.addAtom(1, {-1.08, 0.0, 0.0});
        f.fragmentDoc.addBond(c, o, 3.0);
        f.fragmentDoc.addBond(c, hLink, 1.0);
        f.linkAtomIndex = hLink;
        lib.push_back(std::move(f));
    }

    return lib;
}

bool Builder3DOps::spliceFragmentOntoDocument(Mol3DDocument& hostDoc,
                                               int targetAtomIndex,
                                               const BuilderFragment3D& fragment,
                                               const Vec3d& emptyPlacementPos,
                                               double* outChosenDihedralDeg) {
    const auto& fDoc = fragment.fragmentDoc;
    if (fDoc.atoms.empty()) return false;

    // Case 1: Empty host document or standalone placement (`targetAtomIndex < 0`)
    if (hostDoc.atoms.empty() || targetAtomIndex < 0 || size_t(targetAtomIndex) >= hostDoc.atoms.size()) {
        Vec3d fc = fDoc.centroid(false);
        int baseIdx = static_cast<int>(hostDoc.atoms.size());
        int nextFragId = 1;
        for (const auto& a : hostDoc.atoms) nextFragId = std::max(nextFragId, a.fragmentId + 1);
        for (const auto& fa : fDoc.atoms) {
            int idx = hostDoc.addAtom(fa.atomicNumber, fa.pos - fc + emptyPlacementPos, fa.formalCharge, fa.isotope);
            hostDoc.atoms[size_t(idx)].customLabel = fa.customLabel;
            hostDoc.atoms[size_t(idx)].isGhost = fa.isGhost;
            hostDoc.atoms[size_t(idx)].fragmentId = nextFragId;
        }
        for (const auto& fb : fDoc.bonds) {
            hostDoc.addBond(baseIdx + fb.atomA, baseIdx + fb.atomB, fb.order, fb.isAromatic, fb.isCoordination);
        }
        hostDoc.netCharge += fDoc.netCharge;
        if (outChosenDihedralDeg) *outChosenDihedralDeg = 0.0;
        return true;
    }

    // Case 1b: In-place element / ghost transmutation mode (`transmuteTargetElementOnly == true`)
    if (fragment.transmuteTargetElementOnly) {
        int srcIdx = (fragment.categoryId == "Element")
            ? 0
            : std::clamp(fragment.linkAtomIndex, 0, int(fDoc.atoms.size()) - 1);
        const auto& srcAtom = fDoc.atoms[size_t(srcIdx)];
        auto hostNbs = hostDoc.neighborsOf(targetAtomIndex, true);
        if (hostNbs.size() == 1 && srcAtom.atomicNumber > 0 && hostDoc.atoms[size_t(hostNbs[0])].atomicNumber > 0) {
            int parent = hostNbs[0];
            Vec3d dir = (hostDoc.atoms[size_t(targetAtomIndex)].pos - hostDoc.atoms[size_t(parent)].pos).normalized({1.0, 0.0, 0.0});
            double rBond = elementInfo3D(hostDoc.atoms[size_t(parent)].atomicNumber).covalentRadiusAng +
                           elementInfo3D(srcAtom.atomicNumber).covalentRadiusAng;
            hostDoc.atoms[size_t(targetAtomIndex)].pos = hostDoc.atoms[size_t(parent)].pos + dir * rBond;
        }
        auto& dstAtom = hostDoc.atoms[size_t(targetAtomIndex)];
        if (dstAtom.atomicNumber != srcAtom.atomicNumber) {
            dstAtom.isotope = srcAtom.isotope;
            dstAtom.customMassAmu = srcAtom.customMassAmu;
            dstAtom.partialCharge = 0.0;
            dstAtom.hasPartialCharge = false;
        }
        dstAtom.atomicNumber = srcAtom.atomicNumber;
        dstAtom.isGhost = srcAtom.isGhost;
        hostDoc.bumpGeometryRevision();
        if (outChosenDihedralDeg) *outChosenDihedralDeg = 0.0;
        return true;
    }

    // Case 1c: Non-bonded placement (`attachmentBondOrder <= 0.05`, e.g. placing a Ghost `Bq` probe or detached molecule near targetAtomIndex)
    if (fragment.attachmentBondOrder <= 0.05) {
        Vec3d uOpen = findLeastCrowdedUnitDirection(hostDoc, targetAtomIndex);
        int linkIdx0 = std::clamp(fragment.linkAtomIndex, 0, int(fDoc.atoms.size()) - 1);
        double rHost = (hostDoc.atoms[size_t(targetAtomIndex)].atomicNumber > 0)
            ? elementInfo3D(hostDoc.atoms[size_t(targetAtomIndex)].atomicNumber).covalentRadiusAng
            : 0.50;
        double rFrag = (fDoc.atoms[size_t(linkIdx0)].atomicNumber > 0)
            ? elementInfo3D(fDoc.atoms[size_t(linkIdx0)].atomicNumber).covalentRadiusAng
            : 0.50;
        double dist = (fDoc.atoms.size() == 1 && fDoc.atoms[0].atomicNumber == 0)
            ? 1.00
            : (rHost + rFrag + 1.35);
        Vec3d anchorTarget = hostDoc.atoms[size_t(targetAtomIndex)].pos + uOpen * dist;
        Vec3d refPt = fDoc.atoms[size_t(linkIdx0)].pos;
        int baseIdx = static_cast<int>(hostDoc.atoms.size());
        int nextFragId = 1;
        for (const auto& a : hostDoc.atoms) nextFragId = std::max(nextFragId, a.fragmentId + 1);
        for (const auto& fa : fDoc.atoms) {
            int idx = hostDoc.addAtom(fa.atomicNumber, fa.pos - refPt + anchorTarget, fa.formalCharge, fa.isotope);
            hostDoc.atoms[size_t(idx)].customLabel = fa.customLabel;
            hostDoc.atoms[size_t(idx)].isGhost = fa.isGhost;
            hostDoc.atoms[size_t(idx)].fragmentId = nextFragId;
        }
        for (const auto& fb : fDoc.bonds) {
            hostDoc.addBond(baseIdx + fb.atomA, baseIdx + fb.atomB, fb.order, fb.isAromatic, fb.isCoordination);
        }
        hostDoc.netCharge += fDoc.netCharge;
        if (outChosenDihedralDeg) *outChosenDihedralDeg = 0.0;
        return true;
    }

    // Case 2: Single-atom bonded attachment (`fDoc.atoms.size() == 1`, e.g. Hydrogen `-H`, Bare Atom/Ion, or bonded `Bq`/`X`)
    if (fDoc.atoms.size() == 1) {
        const auto& srcAtom = fDoc.atoms[0];
        const int newZ = srcAtom.atomicNumber;
        const double bo = std::clamp(fragment.attachmentBondOrder, 0.5, 3.0);
        const bool clickedTerminalH = (hostDoc.atoms[size_t(targetAtomIndex)].atomicNumber == 1 &&
                                       !hostDoc.atoms[size_t(targetAtomIndex)].isGhost &&
                                       hostDoc.neighborsOf(targetAtomIndex, true).size() == 1);
        if (clickedTerminalH && fragment.preferReplaceTerminalH && !(newZ == 1 && !srcAtom.isGhost && bo <= 1.05)) {
            int parent = hostDoc.neighborsOf(targetAtomIndex, true)[0];
            Vec3d dir = (hostDoc.atoms[size_t(targetAtomIndex)].pos - hostDoc.atoms[size_t(parent)].pos).normalized({1.0, 0.0, 0.0});
            double rParent = (hostDoc.atoms[size_t(parent)].atomicNumber > 0)
                ? elementInfo3D(hostDoc.atoms[size_t(parent)].atomicNumber).covalentRadiusAng : 0.65;
            double rNew = (newZ > 0) ? elementInfo3D(newZ).covalentRadiusAng : 0.65;
            double rBond = rParent + rNew;
            if (bo >= 2.5) rBond *= 0.80;
            else if (bo >= 1.75) rBond *= 0.88;
            hostDoc.atoms[size_t(targetAtomIndex)].atomicNumber = newZ;
            hostDoc.atoms[size_t(targetAtomIndex)].isGhost = srcAtom.isGhost;
            hostDoc.atoms[size_t(targetAtomIndex)].pos = hostDoc.atoms[size_t(parent)].pos + dir * rBond;
            int bi = hostDoc.findBondIndex(parent, targetAtomIndex);
            bool isCoord = (bo <= 0.6) || isTransitionOrInnerMetal3D(hostDoc.atoms[size_t(parent)].atomicNumber) ||
                           isTransitionOrInnerMetal3D(newZ);
            if (bi >= 0) {
                hostDoc.bonds[size_t(bi)].order = bo;
                hostDoc.bonds[size_t(bi)].isAromatic = (std::abs(bo - 1.5) < 0.12);
                hostDoc.bonds[size_t(bi)].isCoordination = isCoord;
            }
            hostDoc.bumpGeometryRevision();
            if (outChosenDihedralDeg) *outChosenDihedralDeg = 0.0;
            return true;
        }

        int hostAnchor = targetAtomIndex;
        Vec3d uHost = findLeastCrowdedUnitDirection(hostDoc, hostAnchor);
        std::vector<int> dropHs;
        if (fragment.preferReplaceTerminalH && !(newZ == 1 && !srcAtom.isGhost)) {
            int needed = std::max(1, int(std::round(bo)));
            std::vector<std::pair<double, int>> candHs;
            for (int nb : hostDoc.neighborsOf(hostAnchor, false)) {
                if (hostDoc.atoms[size_t(nb)].atomicNumber == 1 && !hostDoc.atoms[size_t(nb)].isGhost &&
                    hostDoc.neighborsOf(nb, true).size() == 1) {
                    double crowd = 0.0;
                    for (size_t k = 0; k < hostDoc.atoms.size(); ++k) {
                        if (int(k) == nb || int(k) == hostAnchor) continue;
                        double d = (hostDoc.atoms[k].pos - hostDoc.atoms[size_t(nb)].pos).norm();
                        crowd += 1.0 / std::max(0.25, d * d);
                    }
                    candHs.push_back({crowd, nb});
                }
            }
            std::sort(candHs.begin(), candHs.end());
            if (!candHs.empty()) {
                uHost = (hostDoc.atoms[size_t(candHs[0].second)].pos - hostDoc.atoms[size_t(hostAnchor)].pos).normalized(uHost);
                for (size_t k = 0; k < candHs.size() && int(k) < needed; ++k) {
                    dropHs.push_back(candHs[k].second);
                }
            }
        }
        const int fragId = hostDoc.atoms[size_t(hostAnchor)].fragmentId;
        if (!dropHs.empty()) {
            std::sort(dropHs.rbegin(), dropHs.rend());
            for (int dh : dropHs) {
                hostDoc.removeAtomAndRemap(dh);
                if (hostAnchor > dh) --hostAnchor;
            }
        }
        double rHost = (hostDoc.atoms[size_t(hostAnchor)].atomicNumber > 0)
            ? elementInfo3D(hostDoc.atoms[size_t(hostAnchor)].atomicNumber).covalentRadiusAng : 0.65;
        double rNew = (newZ > 0) ? elementInfo3D(newZ).covalentRadiusAng : 0.65;
        double rBond = rHost + rNew;
        if (bo >= 2.5) rBond *= 0.80;
        else if (bo >= 1.75) rBond *= 0.88;
        else if (bo <= 0.6) rBond *= 1.18;
        int ni = hostDoc.addAtom(newZ, hostDoc.atoms[size_t(hostAnchor)].pos + uHost * rBond,
                                 srcAtom.formalCharge, srcAtom.isotope);
        hostDoc.atoms[size_t(ni)].isGhost = srcAtom.isGhost;
        hostDoc.atoms[size_t(ni)].fragmentId = fragId;
        bool isCoord = (bo <= 0.6) || isTransitionOrInnerMetal3D(hostDoc.atoms[size_t(hostAnchor)].atomicNumber) ||
                       isTransitionOrInnerMetal3D(newZ);
        hostDoc.addBond(hostAnchor, ni, bo, std::abs(bo - 1.5) < 0.12, isCoord);
        hostDoc.netCharge += fDoc.netCharge;
        hostDoc.bumpGeometryRevision();
        if (outChosenDihedralDeg) *outChosenDihedralDeg = 0.0;
        return true;
    }

    // Case 3: General Multi-Atom 3D Fragment Splicing using user-chosen `fragment.linkAtomIndex`:
    // Unrestricted quantum modeling: replaces available terminal H(s) when `preferReplaceTerminalH` is active,
    // and seamlessly sprouts along the least-crowded 3D cone whenever no leaving H is present!
    int hostAnchor = targetAtomIndex;
    int hostLeavingH = -1;
    Vec3d uHost = findLeastCrowdedUnitDirection(hostDoc, hostAnchor);

    if (fragment.preferReplaceTerminalH &&
        hostDoc.atoms[size_t(targetAtomIndex)].atomicNumber == 1 &&
        !hostDoc.atoms[size_t(targetAtomIndex)].isGhost &&
        hostDoc.neighborsOf(targetAtomIndex, true).size() == 1) {
        auto nbs = hostDoc.neighborsOf(targetAtomIndex, true);
        hostAnchor = nbs[0];
        hostLeavingH = targetAtomIndex;
        uHost = (hostDoc.atoms[size_t(hostLeavingH)].pos - hostDoc.atoms[size_t(hostAnchor)].pos).normalized(uHost);
    } else if (fragment.preferReplaceTerminalH) {
        auto nbs = hostDoc.neighborsOf(hostAnchor, true);
        double leastCrowd = 1e30;
        for (int nb : nbs) {
            if (hostDoc.atoms[size_t(nb)].atomicNumber == 1 && !hostDoc.atoms[size_t(nb)].isGhost &&
                hostDoc.neighborsOf(nb, true).size() == 1) {
                double crowd = 0.0;
                for (size_t k = 0; k < hostDoc.atoms.size(); ++k) {
                    if (int(k) == nb || int(k) == hostAnchor) continue;
                    double d = (hostDoc.atoms[k].pos - hostDoc.atoms[size_t(nb)].pos).norm();
                    crowd += 1.0 / std::max(0.25, d * d);
                }
                if (crowd < leastCrowd) {
                    leastCrowd = crowd;
                    hostLeavingH = nb;
                    uHost = (hostDoc.atoms[size_t(nb)].pos - hostDoc.atoms[size_t(hostAnchor)].pos).normalized(uHost);
                }
            }
        }
        if (hostLeavingH < 0) {
            uHost = findLeastCrowdedUnitDirection(hostDoc, hostAnchor);
        }
    }

    int linkIdx = std::clamp(fragment.linkAtomIndex, 0, int(fDoc.atoms.size()) - 1);
    int fragAnchor = linkIdx;
    int fragLeavingH = -1;
    Vec3d uFrag{-1.0, 0.0, 0.0};
    double newBondOrder = std::clamp(fragment.attachmentBondOrder, 0.5, 3.0);

    if (fDoc.atoms[size_t(linkIdx)].atomicNumber == 1 && !fDoc.atoms[size_t(linkIdx)].isGhost &&
        fDoc.neighborsOf(linkIdx, true).size() == 1) {
        fragLeavingH = linkIdx;
        fragAnchor = fDoc.neighborsOf(linkIdx, true)[0];
        uFrag = (fDoc.atoms[size_t(fragLeavingH)].pos - fDoc.atoms[size_t(fragAnchor)].pos).normalized(uFrag);
    } else {
        auto fNbs = fDoc.neighborsOf(fragAnchor, true);
        for (int nb : fNbs) {
            if (fDoc.atoms[size_t(nb)].atomicNumber == 1 && !fDoc.atoms[size_t(nb)].isGhost &&
                fDoc.neighborsOf(nb, true).size() == 1) {
                fragLeavingH = nb;
                uFrag = (fDoc.atoms[size_t(nb)].pos - fDoc.atoms[size_t(fragAnchor)].pos).normalized(uFrag);
                break;
            }
        }
        if (fragLeavingH < 0) {
            uFrag = findLeastCrowdedUnitDirection(fDoc, fragAnchor);
        }
    }

    auto collectExtraTerminalHs = [](const Mol3DDocument& d, int anchor, int primaryH) {
        std::vector<int> hs;
        for (int nb : d.neighborsOf(anchor, false)) {
            if (nb != primaryH && d.atoms[size_t(nb)].atomicNumber == 1 && !d.atoms[size_t(nb)].isGhost &&
                d.neighborsOf(nb, true).size() == 1) {
                hs.push_back(nb);
            }
        }
        return hs;
    };

    const int zHost0 = hostDoc.atoms[size_t(hostAnchor)].atomicNumber;
    const int zFrag0 = fDoc.atoms[size_t(fragAnchor)].atomicNumber;
    const bool isCoordBond = (newBondOrder <= 0.6) ||
                             isTransitionOrInnerMetal3D(zHost0) || isTransitionOrInnerMetal3D(zFrag0);

    std::vector<int> hostDropHs;
    if (hostLeavingH >= 0) hostDropHs.push_back(hostLeavingH);
    std::vector<int> fragDropHs;
    if (fragLeavingH >= 0) fragDropHs.push_back(fragLeavingH);

    if (!isCoordBond) {
        const int neededVal = std::max(1, int(std::round(newBondOrder)));
        if (fragment.preferReplaceTerminalH && !hostDropHs.empty() && !isTransitionOrInnerMetal3D(zHost0)) {
            auto extraHs = collectExtraTerminalHs(hostDoc, hostAnchor, hostLeavingH);
            while (!extraHs.empty() && int(hostDropHs.size()) < neededVal) {
                hostDropHs.push_back(extraHs.back());
                extraHs.pop_back();
            }
            if (hostDropHs.size() >= 2) {
                Vec3d avgLeaveDir{0.0, 0.0, 0.0};
                for (int dh : hostDropHs) {
                    avgLeaveDir += (hostDoc.atoms[size_t(dh)].pos - hostDoc.atoms[size_t(hostAnchor)].pos).normalized();
                }
                if (avgLeaveDir.normSq() > 1e-6) {
                    uHost = avgLeaveDir.normalized(uHost);
                }
            }
        }
    }

    const int inheritedFragId = hostDoc.atoms[size_t(hostAnchor)].fragmentId;
    if (!hostDropHs.empty()) {
        std::sort(hostDropHs.rbegin(), hostDropHs.rend());
        for (int dh : hostDropHs) {
            hostDoc.removeAtomAndRemap(dh);
            if (hostAnchor > dh) --hostAnchor;
        }
    }

    // Compute bond length |A - B| and base rotation aligning uFrag -> -uHost
    const int zA = hostDoc.atoms[size_t(hostAnchor)].atomicNumber;
    const int zB = fDoc.atoms[size_t(fragAnchor)].atomicNumber;
    double rA = (zA > 0) ? elementInfo3D(zA).covalentRadiusAng : 0.65;
    double rB = (zB > 0) ? elementInfo3D(zB).covalentRadiusAng : 0.65;
    double rAB = rA + rB;
    if (newBondOrder >= 2.5) rAB *= 0.80;
    else if (newBondOrder >= 1.75) rAB *= 0.88;
    else if (newBondOrder <= 0.6) rAB *= 1.18;

    Vec3d posA = hostDoc.atoms[size_t(hostAnchor)].pos;
    Vec3d posB = posA + uHost * rAB;
    Vec3d targetUFrag = -uHost;

    Mat3d baseRot = Mat3d::identity();
    {
        Vec3d cr = uFrag.cross(targetUFrag);
        double sinA = cr.norm();
        double cosA = std::clamp(uFrag.dot(targetUFrag), -1.0, 1.0);
        if (sinA > 1e-8) {
            baseRot = Mat3d::axisAngle(cr / sinA, std::atan2(sinA, cosA));
        } else if (cosA < 0.0) {
            Vec3d ref = (std::abs(uFrag.z) < 0.85) ? Vec3d{0.0, 0.0, 1.0} : Vec3d{1.0, 0.0, 0.0};
            baseRot = Mat3d::axisAngle(uFrag.cross(ref).normalized(), kPiD);
        }
    }

    // Prepare retained fragment atoms (excluding all eliminated fragDropHs)
    auto isFragDropped = [&](int idx) {
        return std::find(fragDropHs.begin(), fragDropHs.end(), idx) != fragDropHs.end();
    };
    std::vector<int> fMap(fDoc.atoms.size(), -1);
    std::vector<Vec3d> fRelAligned;
    std::vector<int> fZ;
    for (size_t i = 0; i < fDoc.atoms.size(); ++i) {
        if (isFragDropped(int(i))) continue;
        fMap[i] = static_cast<int>(fRelAligned.size());
        Vec3d rel = fDoc.atoms[i].pos - fDoc.atoms[size_t(fragAnchor)].pos;
        fRelAligned.push_back(baseRot * rel);
        fZ.push_back(fDoc.atoms[i].atomicNumber);
    }
    const int mappedFragAnchor = fMap[size_t(fragAnchor)];

    // Find reference dihedral substituent on hostAnchor and on fragAnchor so the 3-fold staggered term varies with phi!
    Vec3d hostRefPerp{};
    for (int nb : hostDoc.neighborsOf(hostAnchor, true)) {
        Vec3d v = hostDoc.atoms[size_t(nb)].pos - posA;
        Vec3d p = v - uHost * v.dot(uHost);
        if (p.normSq() > 1e-4) { hostRefPerp = p.normalized(); break; }
    }
    Vec3d fragRefPerp0{};
    for (int nb : fDoc.neighborsOf(fragAnchor, true)) {
        if (isFragDropped(nb)) continue;
        int mIdx = fMap[size_t(nb)];
        if (mIdx >= 0) {
            Vec3d v = fRelAligned[size_t(mIdx)];
            Vec3d p = v - uHost * v.dot(uHost);
            if (p.normSq() > 1e-4) { fragRefPerp0 = p.normalized(); break; }
        }
    }

    // 72-Step (5 degree) Steric-Repulsion + Staggered Dihedral Scan around bond axis `uHost`!
    // For double bonds (newBondOrder >= 1.75), first align fragRefPerp0 with hostRefPerp so the 2 planar candidates
    // (0 and 180 deg) test the true coplanar cis/trans alkene/imine configurations!
    double doubleBondPhaseOffset = 0.0;
    if (newBondOrder >= 1.75 && hostRefPerp.normSq() > 0.5 && fragRefPerp0.normSq() > 0.5) {
        double x = fragRefPerp0.dot(hostRefPerp);
        double y = uHost.dot(fragRefPerp0.cross(hostRefPerp));
        doubleBondPhaseOffset = std::atan2(y, x);
    }

    double bestPhiRad = doubleBondPhaseOffset;
    double bestScore = 1e30;
    const int nSteps = (newBondOrder >= 1.75) ? 2 : 72;
    for (int step = 0; step < nSteps; ++step) {
        double phi = (nSteps == 2)
            ? (doubleBondPhaseOffset + double(step) * kPiD)
            : (double(step) * 5.0 * kDegToRadD);
        Mat3d spin = Mat3d::axisAngle(uHost, phi);

        double score = 0.0;
        for (size_t fj = 0; fj < fRelAligned.size(); ++fj) {
            if (int(fj) == mappedFragAnchor) continue; // Direct bonded partner B
            Vec3d pj = posB + spin * fRelAligned[fj];
            double rVdwJ = elementInfo3D(fZ[fj]).vdwRadiusAng;

            for (size_t hi = 0; hi < hostDoc.atoms.size(); ++hi) {
                if (int(hi) == hostAnchor) continue;
                double d = (hostDoc.atoms[hi].pos - pj).norm();
                double rSum = (elementInfo3D(hostDoc.atoms[hi].atomicNumber).vdwRadiusAng + rVdwJ) * 0.82;
                double ratio = rSum / std::max(0.35, d);
                if (ratio > 0.55) {
                    double r6 = ratio * ratio * ratio;
                    r6 *= r6;
                    score += r6 * r6; // Softened 1/r^12 steric clash penalty
                }
            }
        }
        // Genuine phi-dependent 3-fold staggered preference (+0.25 * (1 + cos(3 * dihedral))) -> min at 60/180/300 deg!
        if (hostRefPerp.normSq() > 0.5 && fragRefPerp0.normSq() > 0.5) {
            Vec3d fPerp = spin * fragRefPerp0;
            double c = std::clamp(hostRefPerp.dot(fPerp), -1.0, 1.0);
            double cos3 = 4.0 * c * c * c - 3.0 * c;
            score += 0.25 * (1.0 + cos3);
        }

        if (score < bestScore) {
            bestScore = score;
            bestPhiRad = phi;
        }
    }

    if (outChosenDihedralDeg) *outChosenDihedralDeg = bestPhiRad * kRadToDegD;
    Mat3d bestSpin = Mat3d::axisAngle(uHost, bestPhiRad);

    // Append transformed fragment atoms and bonds into hostDoc
    std::vector<int> fToHost(fDoc.atoms.size(), -1);
    for (size_t i = 0; i < fDoc.atoms.size(); ++i) {
        if (isFragDropped(int(i))) continue;
        int mIdx = fMap[i];
        Vec3d worldPos = posB + bestSpin * fRelAligned[size_t(mIdx)];
        const auto& fa = fDoc.atoms[i];
        fToHost[i] = hostDoc.addAtom(fa.atomicNumber, worldPos, fa.formalCharge, fa.isotope);
        hostDoc.atoms[size_t(fToHost[i])].customLabel = fa.customLabel;
        hostDoc.atoms[size_t(fToHost[i])].isGhost = fa.isGhost;
        hostDoc.atoms[size_t(fToHost[i])].fragmentId = inheritedFragId;
    }
    for (const auto& fb : fDoc.bonds) {
        if (isFragDropped(fb.atomA) || isFragDropped(fb.atomB)) continue;
        hostDoc.addBond(fToHost[size_t(fb.atomA)], fToHost[size_t(fb.atomB)], fb.order, fb.isAromatic, fb.isCoordination);
    }
    hostDoc.addBond(hostAnchor, fToHost[size_t(fragAnchor)], newBondOrder, false, isCoordBond);
    hostDoc.netCharge += fDoc.netCharge;
    hostDoc.bumpGeometryRevision();
    return true;
}

namespace {

// BFS reachable subgraph starting from `startAtom` when edges `{blockA, blockB}` are cut.
// Returns `isCyclic = true` if `blockedTarget` is still reachable (i.e. inside a closed ring!).
bool collectBranchSubgraph(const Mol3DDocument& doc,
                           int startAtom,
                           int cutPartner,
                           int blockedTarget,
                           std::vector<int>& outSubgraph) {
    outSubgraph.clear();
    const int n = static_cast<int>(doc.atoms.size());
    if (startAtom < 0 || startAtom >= n) return false;
    std::vector<uint8_t> vis(size_t(n), 0);
    std::queue<int> q;
    q.push(startAtom);
    vis[size_t(startAtom)] = 1;
    bool hitTarget = false;

    while (!q.empty()) {
        int u = q.front();
        q.pop();
        outSubgraph.push_back(u);
        for (int v : doc.neighborsOf(u, true)) {
            if ((u == startAtom && v == cutPartner) || (u == cutPartner && v == startAtom)) continue;
            if (v == blockedTarget) hitTarget = true;
            if (!vis[size_t(v)]) {
                vis[size_t(v)] = 1;
                q.push(v);
            }
        }
    }
    return hitTarget;
}

} // namespace

InternalEditResult Builder3DOps::modifyBondLength(Mol3DDocument& doc,
                                                   const std::vector<Vec3d>& initialSnapshot,
                                                   int atomA,
                                                   int atomB,
                                                   double targetLengthAng,
                                                   InternalMovePolicy policyA,
                                                   InternalMovePolicy policyB,
                                                   std::optional<double> newBondOrder) {
    InternalEditResult res;
    if (atomA < 0 || atomB < 0 || atomA == atomB ||
        size_t(atomA) >= doc.atoms.size() || size_t(atomB) >= doc.atoms.size() ||
        initialSnapshot.size() != doc.atoms.size()) {
        return res;
    }
    if (policyA == InternalMovePolicy::Fixed && policyB == InternalMovePolicy::Fixed) {
        res.achievedValue = doc.bondLength(atomA, atomB);
        res.statusMessage = "Both endpoints are marked Fixed.";
        return res;
    }
    doc.applyPositions(initialSnapshot);
    targetLengthAng = std::clamp(targetLengthAng, 0.45, 12.0);

    if (newBondOrder.has_value()) {
        if (*newBondOrder <= 0.05) {
            int bi = doc.findBondIndex(atomA, atomB);
            if (bi >= 0) doc.bonds.erase(doc.bonds.begin() + bi);
        } else {
            doc.addBond(atomA, atomB, *newBondOrder, std::abs(*newBondOrder - 1.5) < 0.1);
        }
    }

    std::vector<int> groupB, groupA;
    bool cyclic = collectBranchSubgraph(doc, atomB, atomA, atomA, groupB);
    if (!cyclic) collectBranchSubgraph(doc, atomA, atomB, atomB, groupA);

    if (cyclic && (policyA == InternalMovePolicy::MoveGroup || policyB == InternalMovePolicy::MoveGroup)) {
        // Ring-safe constrained UFF relaxation honoring Fixed endpoint pinning!
        bool savedFA = doc.atoms[size_t(atomA)].frozen;
        bool savedFB = doc.atoms[size_t(atomB)].frozen;
        if (policyA == InternalMovePolicy::Fixed) doc.atoms[size_t(atomA)].frozen = true;
        if (policyB == InternalMovePolicy::Fixed) doc.atoms[size_t(atomB)].frozen = true;
        UffOptions uo;
        uo.maxSteps = 90;
        uo.rmsGradToleranceKcalAng = 0.05;
        InternalCoordTarget3D tr{InternalCoordKind::BondLength, {atomA, atomB, -1, -1}, targetLengthAng, 900.0};
        ForceFieldUFF ff(doc, uo, {tr});
        ff.optimize(doc);
        doc.atoms[size_t(atomA)].frozen = savedFA;
        doc.atoms[size_t(atomB)].frozen = savedFB;
        res.usedConstrainedRingRelaxation = true;
        res.achievedValue = doc.bondLength(atomA, atomB);
        res.success = true;
        return res;
    }

    Vec3d d = doc.atoms[size_t(atomB)].pos - doc.atoms[size_t(atomA)].pos;
    double curLen = d.norm();
    Vec3d u = (curLen > 1e-8) ? (d / curLen) : Vec3d{1.0, 0.0, 0.0};
    double delta = targetLengthAng - curLen;

    double wA = (policyA == InternalMovePolicy::Fixed) ? 0.0 : 1.0;
    double wB = (policyB == InternalMovePolicy::Fixed) ? 0.0 : 1.0;
    if (wA + wB < 1e-6) wB = 1.0;
    double fracA = -wA / (wA + wB);
    double fracB =  wB / (wA + wB);

    if (std::abs(fracA) > 1e-9) {
        Vec3d shiftA = u * (delta * fracA);
        if (policyA == InternalMovePolicy::MoveSingleAtom || cyclic) doc.atoms[size_t(atomA)].pos += shiftA;
        else for (int idx : groupA) doc.atoms[size_t(idx)].pos += shiftA;
    }
    if (std::abs(fracB) > 1e-9) {
        Vec3d shiftB = u * (delta * fracB);
        if (policyB == InternalMovePolicy::MoveSingleAtom || cyclic) doc.atoms[size_t(atomB)].pos += shiftB;
        else for (int idx : groupB) doc.atoms[size_t(idx)].pos += shiftB;
    }

    doc.bumpGeometryRevision();
    res.achievedValue = doc.bondLength(atomA, atomB);
    res.success = true;
    return res;
}

InternalEditResult Builder3DOps::modifyBondAngle(Mol3DDocument& doc,
                                                  const std::vector<Vec3d>& initialSnapshot,
                                                  int atomA,
                                                  int atomB,
                                                  int atomC,
                                                  double targetAngleDeg,
                                                  InternalMovePolicy policyA,
                                                  InternalMovePolicy policyC) {
    InternalEditResult res;
    if (atomA < 0 || atomB < 0 || atomC < 0 ||
        size_t(atomA) >= doc.atoms.size() || size_t(atomB) >= doc.atoms.size() || size_t(atomC) >= doc.atoms.size() ||
        atomA == atomB || atomB == atomC || atomA == atomC ||
        initialSnapshot.size() != doc.atoms.size()) {
        return res;
    }
    if (policyA == InternalMovePolicy::Fixed && policyC == InternalMovePolicy::Fixed) {
        res.achievedValue = doc.bondAngleDeg(atomA, atomB, atomC);
        res.statusMessage = "Both endpoints are marked Fixed.";
        return res;
    }
    doc.applyPositions(initialSnapshot);
    double targetRad = std::clamp(targetAngleDeg, 5.0, 179.5) * kDegToRadD;

    std::vector<int> groupC, groupA;
    bool cycC = collectBranchSubgraph(doc, atomC, atomB, atomA, groupC);
    bool cycA = collectBranchSubgraph(doc, atomA, atomB, atomC, groupA);
    // Remove vertex atomB if accidentally reached
    groupC.erase(std::remove(groupC.begin(), groupC.end(), atomB), groupC.end());
    groupA.erase(std::remove(groupA.begin(), groupA.end(), atomB), groupA.end());

    if ((cycC || cycA) && (policyA == InternalMovePolicy::MoveGroup || policyC == InternalMovePolicy::MoveGroup)) {
        bool sA = doc.atoms[size_t(atomA)].frozen, sB = doc.atoms[size_t(atomB)].frozen, sC = doc.atoms[size_t(atomC)].frozen;
        if (policyA == InternalMovePolicy::Fixed) { doc.atoms[size_t(atomA)].frozen = true; doc.atoms[size_t(atomB)].frozen = true; }
        if (policyC == InternalMovePolicy::Fixed) { doc.atoms[size_t(atomC)].frozen = true; doc.atoms[size_t(atomB)].frozen = true; }
        UffOptions uo;
        uo.maxSteps = 100;
        InternalCoordTarget3D tr{InternalCoordKind::BondAngle, {atomA, atomB, atomC, -1}, targetRad, 700.0};
        ForceFieldUFF ff(doc, uo, {tr});
        ff.optimize(doc);
        doc.atoms[size_t(atomA)].frozen = sA; doc.atoms[size_t(atomB)].frozen = sB; doc.atoms[size_t(atomC)].frozen = sC;
        res.usedConstrainedRingRelaxation = true;
        res.achievedValue = doc.bondAngleDeg(atomA, atomB, atomC);
        res.success = true;
        return res;
    }

    const Vec3d pivot = doc.atoms[size_t(atomB)].pos;
    Vec3d uA = (doc.atoms[size_t(atomA)].pos - pivot).normalized();
    Vec3d uC = (doc.atoms[size_t(atomC)].pos - pivot).normalized();
    double curRad = std::acos(std::clamp(uA.dot(uC), -1.0, 1.0));
    double deltaRad = targetRad - curRad;

    // Safe normal handling near 0 or 180 degrees!
    Vec3d nrm = uA.cross(uC);
    if (nrm.normSq() < 1e-8) {
        Vec3d ref = (std::abs(uA.z) < 0.85) ? Vec3d{0.0, 0.0, 1.0} : Vec3d{1.0, 0.0, 0.0};
        nrm = uA.cross(ref);
    }
    nrm = nrm.normalized();

    double wA = (policyA == InternalMovePolicy::Fixed) ? 0.0 : 1.0;
    double wC = (policyC == InternalMovePolicy::Fixed) ? 0.0 : 1.0;
    if (wA + wC < 1e-6) wC = 1.0;
    double angA = -deltaRad * (wA / (wA + wC));
    double angC =  deltaRad * (wC / (wA + wC));

    if (std::abs(angA) > 1e-9) {
        Mat3d rotA = Mat3d::axisAngle(nrm, angA);
        if (policyA == InternalMovePolicy::MoveSingleAtom) {
            doc.atoms[size_t(atomA)].pos = pivot + rotA * (doc.atoms[size_t(atomA)].pos - pivot);
        } else {
            for (int idx : groupA) doc.atoms[size_t(idx)].pos = pivot + rotA * (doc.atoms[size_t(idx)].pos - pivot);
        }
    }
    if (std::abs(angC) > 1e-9) {
        Mat3d rotC = Mat3d::axisAngle(nrm, angC);
        if (policyC == InternalMovePolicy::MoveSingleAtom) {
            doc.atoms[size_t(atomC)].pos = pivot + rotC * (doc.atoms[size_t(atomC)].pos - pivot);
        } else {
            for (int idx : groupC) doc.atoms[size_t(idx)].pos = pivot + rotC * (doc.atoms[size_t(idx)].pos - pivot);
        }
    }

    doc.bumpGeometryRevision();
    res.achievedValue = doc.bondAngleDeg(atomA, atomB, atomC);
    res.success = true;
    return res;
}

InternalEditResult Builder3DOps::modifyDihedralAngle(Mol3DDocument& doc,
                                                      const std::vector<Vec3d>& initialSnapshot,
                                                      int atomA,
                                                      int atomB,
                                                      int atomC,
                                                      int atomD,
                                                      double targetDihedralDeg,
                                                      InternalMovePolicy policyA,
                                                      InternalMovePolicy policyD) {
    InternalEditResult res;
    if (atomA < 0 || atomB < 0 || atomC < 0 || atomD < 0 ||
        size_t(atomA) >= doc.atoms.size() || size_t(atomB) >= doc.atoms.size() ||
        size_t(atomC) >= doc.atoms.size() || size_t(atomD) >= doc.atoms.size() ||
        atomA == atomB || atomB == atomC || atomC == atomD || atomA == atomC || atomB == atomD || atomA == atomD ||
        initialSnapshot.size() != doc.atoms.size()) {
        return res;
    }
    if (policyA == InternalMovePolicy::Fixed && policyD == InternalMovePolicy::Fixed) {
        res.achievedValue = doc.dihedralAngleDeg(atomA, atomB, atomC, atomD);
        res.statusMessage = "Both endpoints are marked Fixed.";
        return res;
    }
    doc.applyPositions(initialSnapshot);
    double targetRad = targetDihedralDeg * kDegToRadD;

    std::vector<int> groupC, groupB;
    bool cyclic = collectBranchSubgraph(doc, atomC, atomB, atomB, groupC);
    if (!cyclic) collectBranchSubgraph(doc, atomB, atomC, atomC, groupB);

    if (cyclic && (policyA == InternalMovePolicy::MoveGroup || policyD == InternalMovePolicy::MoveGroup)) {
        bool sA = doc.atoms[size_t(atomA)].frozen, sB = doc.atoms[size_t(atomB)].frozen;
        bool sC = doc.atoms[size_t(atomC)].frozen, sD = doc.atoms[size_t(atomD)].frozen;
        if (policyA == InternalMovePolicy::Fixed) { doc.atoms[size_t(atomA)].frozen = true; doc.atoms[size_t(atomB)].frozen = true; }
        if (policyD == InternalMovePolicy::Fixed) { doc.atoms[size_t(atomD)].frozen = true; doc.atoms[size_t(atomC)].frozen = true; }
        UffOptions uo;
        uo.maxSteps = 120;
        InternalCoordTarget3D tr{InternalCoordKind::Dihedral, {atomA, atomB, atomC, atomD}, targetRad, 650.0};
        ForceFieldUFF ff(doc, uo, {tr});
        ff.optimize(doc);
        doc.atoms[size_t(atomA)].frozen = sA; doc.atoms[size_t(atomB)].frozen = sB;
        doc.atoms[size_t(atomC)].frozen = sC; doc.atoms[size_t(atomD)].frozen = sD;
        res.usedConstrainedRingRelaxation = true;
        res.achievedValue = doc.dihedralAngleDeg(atomA, atomB, atomC, atomD);
        res.success = true;
        return res;
    }

    double curRad = doc.dihedralAngleRad(atomA, atomB, atomC, atomD);
    double deltaRad = std::atan2(std::sin(targetRad - curRad), std::cos(targetRad - curRad));
    Vec3d axis = (doc.atoms[size_t(atomC)].pos - doc.atoms[size_t(atomB)].pos).normalized();
    const Vec3d pivot = doc.atoms[size_t(atomB)].pos;

    double wA = (policyA == InternalMovePolicy::Fixed) ? 0.0 : 1.0;
    double wD = (policyD == InternalMovePolicy::Fixed) ? 0.0 : 1.0;
    if (wA + wD < 1e-6) wD = 1.0;
    double rotAngA = -deltaRad * (wA / (wA + wD));
    double rotAngD =  deltaRad * (wD / (wA + wD));

    if (std::abs(rotAngA) > 1e-9) {
        Mat3d rA = Mat3d::axisAngle(axis, rotAngA);
        if (policyA == InternalMovePolicy::MoveSingleAtom || cyclic) {
            doc.atoms[size_t(atomA)].pos = pivot + rA * (doc.atoms[size_t(atomA)].pos - pivot);
        } else {
            for (int idx : groupB) {
                if (idx == atomB) continue;
                doc.atoms[size_t(idx)].pos = pivot + rA * (doc.atoms[size_t(idx)].pos - pivot);
            }
        }
    }
    if (std::abs(rotAngD) > 1e-9) {
        Mat3d rD = Mat3d::axisAngle(axis, rotAngD);
        if (policyD == InternalMovePolicy::MoveSingleAtom || cyclic) {
            doc.atoms[size_t(atomD)].pos = pivot + rD * (doc.atoms[size_t(atomD)].pos - pivot);
        } else {
            for (int idx : groupC) {
                if (idx == atomC) continue;
                doc.atoms[size_t(idx)].pos = pivot + rD * (doc.atoms[size_t(idx)].pos - pivot);
            }
        }
    }

    doc.bumpGeometryRevision();
    res.achievedValue = doc.dihedralAngleDeg(atomA, atomB, atomC, atomD);
    res.success = true;
    return res;
}

void Builder3DOps::rotateConnectedFragment(Mol3DDocument& doc, int seedAtomIdx, const Quatd& deltaRot) {
    if (seedAtomIdx < 0 || size_t(seedAtomIdx) >= doc.atoms.size()) return;
    auto comps = doc.connectedComponents();
    for (const auto& comp : comps) {
        if (std::find(comp.begin(), comp.end(), seedAtomIdx) != comp.end()) {
            Vec3d c{};
            for (int idx : comp) c += doc.atoms[size_t(idx)].pos;
            c = c / double(comp.size());
            Mat3d R = deltaRot.toMatrix();
            for (int idx : comp) {
                doc.atoms[size_t(idx)].pos = c + R * (doc.atoms[size_t(idx)].pos - c);
            }
            doc.bumpGeometryRevision();
            return;
        }
    }
}

void Builder3DOps::translateConnectedFragment(Mol3DDocument& doc, int seedAtomIdx, const Vec3d& deltaWorldAng) {
    if (seedAtomIdx < 0 || size_t(seedAtomIdx) >= doc.atoms.size()) return;
    auto comps = doc.connectedComponents();
    for (const auto& comp : comps) {
        if (std::find(comp.begin(), comp.end(), seedAtomIdx) != comp.end()) {
            for (int idx : comp) doc.atoms[size_t(idx)].pos += deltaWorldAng;
            doc.bumpGeometryRevision();
            return;
        }
    }
}

void Builder3DOps::rotateAtomSubset(Mol3DDocument& doc, const std::vector<int>& atomIndices, const Quatd& deltaRot) {
    std::vector<int> valid;
    for (int idx : atomIndices) {
        if (idx >= 0 && size_t(idx) < doc.atoms.size() &&
            std::find(valid.begin(), valid.end(), idx) == valid.end()) {
            valid.push_back(idx);
        }
    }
    if (valid.empty()) return;
    Vec3d c{};
    for (int idx : valid) c += doc.atoms[size_t(idx)].pos;
    c = c / double(valid.size());
    Mat3d R = deltaRot.toMatrix();
    for (int idx : valid) {
        doc.atoms[size_t(idx)].pos = c + R * (doc.atoms[size_t(idx)].pos - c);
    }
    doc.bumpGeometryRevision();
}

void Builder3DOps::translateAtomSubset(Mol3DDocument& doc, const std::vector<int>& atomIndices, const Vec3d& deltaWorldAng) {
    bool moved = false;
    std::unordered_set<int> seen;
    for (int idx : atomIndices) {
        if (idx >= 0 && size_t(idx) < doc.atoms.size() && seen.insert(idx).second) {
            doc.atoms[size_t(idx)].pos += deltaWorldAng;
            moved = true;
        }
    }
    if (moved) doc.bumpGeometryRevision();
}

int Builder3DOps::addHydrogensValenceFill(Mol3DDocument& doc,
                                          const std::vector<int>& targetAtoms,
                                          bool relaxNewHydrogensOnly) {
    if (doc.atoms.empty()) return 0;
    const size_t nOrig = doc.atoms.size();
    std::unordered_set<int> filter(targetAtoms.begin(), targetAtoms.end());
    int added = 0;

    for (size_t i = 0; i < nOrig; ++i) {
        if (!filter.empty() && !filter.count(int(i))) continue;
        if (doc.atoms[i].isGhost) continue;
        int z = doc.atoms[i].atomicNumber;
        if (z <= 1) continue;

        double curBoSum = 0.0;
        bool hasArom = false;
        for (int nb : doc.neighborsOf(int(i), false)) {
            int bi = doc.findBondIndex(int(i), nb);
            if (bi >= 0 && doc.bonds[size_t(bi)].isAromatic) hasArom = true;
            curBoSum += (bi >= 0) ? (doc.bonds[size_t(bi)].isAromatic ? 1.5 : doc.bonds[size_t(bi)].order) : 1.0;
        }
        int missingH = std::max(0, expectedImplicitHydrogenTarget3D(z, doc.atoms[i].formalCharge, curBoSum, hasArom) -
                                   std::max(0, doc.atoms[i].radicalElectrons));
        if (missingH <= 0) continue;

        double rXH = elementInfo3D(z).covalentRadiusAng + 0.32;
        for (int h = 0; h < missingH; ++h) {
            Vec3d bestDir = findLeastCrowdedUnitDirection(doc, int(i));
            int hi = doc.addAtom(1, doc.atoms[i].pos + bestDir * rXH);
            doc.atoms[size_t(hi)].fragmentId = doc.atoms[i].fragmentId;
            doc.addBond(int(i), hi, 1.0);
            ++added;
        }
    }

    if (added > 0 && relaxNewHydrogensOnly) {
        std::vector<bool> savedFrozen(doc.atoms.size(), false);
        for (size_t i = 0; i < doc.atoms.size(); ++i) {
            savedFrozen[i] = doc.atoms[i].frozen;
            if (i < nOrig) doc.atoms[i].frozen = true;
        }
        UffOptions opt;
        opt.maxSteps = 90;
        ForceFieldUFF uff(doc, opt);
        uff.optimize(doc);
        for (size_t i = 0; i < doc.atoms.size(); ++i) doc.atoms[i].frozen = savedFrozen[i];
    }
    if (added > 0) doc.bumpGeometryRevision();
    return added;
}

int Builder3DOps::appendSingleHydrogenUnrestricted(Mol3DDocument& doc, int targetAtomIndex, double bondOrder) {
    if (targetAtomIndex < 0 || size_t(targetAtomIndex) >= doc.atoms.size()) return -1;
    const int z = doc.atoms[size_t(targetAtomIndex)].atomicNumber;
    const double rHost = (z > 0) ? elementInfo3D(z).covalentRadiusAng : 0.65;
    const double bo = std::clamp(bondOrder, 0.5, 3.0);
    const double rBond = (rHost + 0.32) * ((bo <= 0.6) ? 1.18 : 1.0);
    Vec3d dir = findLeastCrowdedUnitDirection(doc, targetAtomIndex);
    int hi = doc.addAtom(1, doc.atoms[size_t(targetAtomIndex)].pos + dir * rBond);
    doc.atoms[size_t(hi)].fragmentId = doc.atoms[size_t(targetAtomIndex)].fragmentId;
    doc.addBond(targetAtomIndex, hi, bo, false, bo <= 0.6 || isTransitionOrInnerMetal3D(z));
    doc.bumpGeometryRevision();
    return hi;
}

int Builder3DOps::removeHydrogens(Mol3DDocument& doc, const std::vector<int>& targetAtoms) {
    if (doc.atoms.empty()) return 0;
    std::vector<int> toRemove;
    if (targetAtoms.empty()) {
        for (size_t i = 0; i < doc.atoms.size(); ++i) {
            if (doc.atoms[i].atomicNumber == 1 && !doc.atoms[i].isGhost) {
                toRemove.push_back(int(i));
            }
        }
    } else {
        std::unordered_set<int> sel(targetAtoms.begin(), targetAtoms.end());
        std::unordered_set<int> remSet;
        for (int idx : targetAtoms) {
            if (idx < 0 || size_t(idx) >= doc.atoms.size()) continue;
            if (doc.atoms[size_t(idx)].atomicNumber == 1 && !doc.atoms[size_t(idx)].isGhost) {
                remSet.insert(idx);
            } else {
                for (int nb : doc.neighborsOf(idx, true)) {
                    if (doc.atoms[size_t(nb)].atomicNumber == 1 && !doc.atoms[size_t(nb)].isGhost &&
                        (doc.neighborsOf(nb, true).size() == 1 || sel.count(nb))) {
                        remSet.insert(nb);
                    }
                }
            }
        }
        toRemove.assign(remSet.begin(), remSet.end());
    }
    if (toRemove.empty()) return 0;
    std::sort(toRemove.rbegin(), toRemove.rend());
    for (int idx : toRemove) doc.removeAtomAndRemap(idx);
    return static_cast<int>(toRemove.size());
}

int Builder3DOps::cleanHydrogensOnly(Mol3DDocument& doc) {
    int hCount = 0;
    std::vector<bool> savedFrozen(doc.atoms.size(), false);
    for (size_t i = 0; i < doc.atoms.size(); ++i) {
        savedFrozen[i] = doc.atoms[i].frozen;
        if (doc.atoms[i].atomicNumber == 1 && !doc.atoms[i].isGhost) {
            ++hCount;
        } else {
            doc.atoms[i].frozen = true;
        }
    }
    if (hCount > 0) {
        UffOptions opt;
        opt.maxSteps = 160;
        ForceFieldUFF uff(doc, opt);
        uff.optimize(doc);
        doc.bumpGeometryRevision();
    }
    for (size_t i = 0; i < doc.atoms.size(); ++i) doc.atoms[i].frozen = savedFrozen[i];
    return hCount;
}

int Builder3DOps::addCentroidProbeAtom(Mol3DDocument& doc, const std::vector<int>& selection, bool asGhostBq) {
    std::vector<Vec3d> pts;
    for (int idx : selection) {
        if (idx >= 0 && size_t(idx) < doc.atoms.size()) pts.push_back(doc.atoms[size_t(idx)].pos);
    }
    if (pts.empty()) {
        for (const auto& a : doc.atoms) {
            if (a.atomicNumber > 1 && !a.isGhost) pts.push_back(a.pos);
        }
    }
    if (pts.empty()) {
        for (const auto& a : doc.atoms) pts.push_back(a.pos);
    }
    Vec3d c{};
    if (!pts.empty()) {
        for (const Vec3d& p : pts) c += p;
        c = c / double(pts.size());
    }
    int maxFrag = 0;
    for (const auto& a : doc.atoms) maxFrag = std::max(maxFrag, a.fragmentId);
    int idx = doc.addAtom(0, c);
    doc.atoms[size_t(idx)].isGhost = asGhostBq;
    doc.atoms[size_t(idx)].fragmentId = std::max(1, maxFrag + 1);
    doc.atoms[size_t(idx)].customLabel = asGhostBq ? "Bq" : "X";
    return idx;
}

std::vector<int> Builder3DOps::addNormalOffsetGhostProbes(Mol3DDocument& doc,
                                                          const std::vector<int>& selection,
                                                          double offsetAng,
                                                          bool bothSides) {
    std::vector<Vec3d> pts;
    for (int idx : selection) {
        if (idx >= 0 && size_t(idx) < doc.atoms.size()) pts.push_back(doc.atoms[size_t(idx)].pos);
    }
    if (pts.size() < 3) {
        pts.clear();
        for (const auto& a : doc.atoms) {
            if (a.atomicNumber > 1 && !a.isGhost) pts.push_back(a.pos);
        }
    }
    if (pts.empty()) return {};

    Vec3d c{};
    for (const Vec3d& p : pts) c += p;
    c = c / double(pts.size());

    Vec3d normal{0.0, 0.0, 1.0};
    if (pts.size() >= 3) {
        Mat3d cov = Mat3d::zero();
        for (const Vec3d& p : pts) {
            Vec3d d = p - c;
            for (int r = 0; r < 3; ++r)
                for (int col = 0; col < 3; ++col)
                    cov.m[r][col] += d[r] * d[col];
        }
        std::array<double, 3> evals{};
        Mat3d evecs;
        jacobiEigenSymmetric3x3(cov, evals, evecs);
        normal = Vec3d{evecs.m[0][2], evecs.m[1][2], evecs.m[2][2]}.normalized({0.0, 0.0, 1.0});
    } else if (pts.size() == 2) {
        Vec3d u = (pts[1] - pts[0]).normalized({1.0, 0.0, 0.0});
        Vec3d ref = (std::abs(u.z) < 0.85) ? Vec3d{0.0, 0.0, 1.0} : Vec3d{0.0, 1.0, 0.0};
        normal = u.cross(ref).normalized({0.0, 0.0, 1.0});
    }

    int maxFrag = 0;
    for (const auto& a : doc.atoms) maxFrag = std::max(maxFrag, a.fragmentId);
    const double d = (std::abs(offsetAng) < 1e-4) ? 1.0 : offsetAng;
    std::vector<int> added;

    int iPlus = doc.addAtom(0, c + normal * d);
    doc.atoms[size_t(iPlus)].isGhost = true;
    doc.atoms[size_t(iPlus)].fragmentId = ++maxFrag;
    doc.atoms[size_t(iPlus)].customLabel = "Bq";
    added.push_back(iPlus);

    if (bothSides) {
        int iMinus = doc.addAtom(0, c - normal * d);
        doc.atoms[size_t(iMinus)].isGhost = true;
        doc.atoms[size_t(iMinus)].fragmentId = ++maxFrag;
        doc.atoms[size_t(iMinus)].customLabel = "Bq";
        added.push_back(iMinus);
    }
    return added;
}

int Builder3DOps::toggleBasisGhostAtoms(Mol3DDocument& doc, const std::vector<int>& selection) {
    int count = 0;
    for (int idx : selection) {
        if (idx >= 0 && size_t(idx) < doc.atoms.size() && doc.atoms[size_t(idx)].atomicNumber > 0) {
            doc.atoms[size_t(idx)].isGhost = !doc.atoms[size_t(idx)].isGhost;
            ++count;
        }
    }
    if (count > 0) doc.bumpGeometryRevision();
    return count;
}

void Builder3DOps::centerDocumentAtOrigin(Mol3DDocument& doc, bool massWeighted) {
    if (doc.atoms.empty()) return;
    Vec3d c = doc.centroid(massWeighted);
    for (auto& a : doc.atoms) a.pos -= c;
    for (auto& fr : doc.trajectory) {
        for (auto& p : fr.positions) p -= c;
    }
    for (auto& rp : doc.reactionPath) {
        for (auto& p : rp.positions) p -= c;
    }
    doc.bumpGeometryRevision();
}

void Builder3DOps::alignDocumentToPrincipalAxes(Mol3DDocument& doc) {
    if (doc.atoms.empty()) return;
    centerDocumentAtOrigin(doc, true);
    if (doc.atoms.size() < 2) return;

    Mat3d cov = Mat3d::zero();
    for (const auto& a : doc.atoms) {
        if (a.atomicNumber <= 0 && a.isGhost) continue;
        double m = std::max(1.0, a.effectiveMassAmu());
        for (int r = 0; r < 3; ++r)
            for (int col = 0; col < 3; ++col)
                cov.m[r][col] += m * a.pos[r] * a.pos[col];
    }
    std::array<double, 3> evals{};
    Mat3d evecs;
    jacobiEigenSymmetric3x3(cov, evals, evecs);
    Mat3d R = evecs.transposed();
    if (R.determinant() < 0.0) {
        for (int c = 0; c < 3; ++c) R.m[2][c] = -R.m[2][c];
    }
    doc.applyRigidRotationToDocument(R, {0.0, 0.0, 0.0});
}

namespace {

bool checkSymmetryOp(const Mol3DDocument& doc,
                     const Vec3d& com,
                     const Mat3d& op,
                     double tolAng,
                     std::vector<int>* outPerm = nullptr,
                     double* outRmsd = nullptr) {
    const size_t n = doc.atoms.size();
    if (outPerm) outPerm->assign(n, -1);
    std::vector<uint8_t> used(n, 0);
    double sqSum = 0.0;
    for (size_t i = 0; i < n; ++i) {
        Vec3d target = com + op * (doc.atoms[i].pos - com);
        int bestJ = -1;
        double bestD = tolAng;
        for (size_t j = 0; j < n; ++j) {
            if (used[j] || doc.atoms[j].atomicNumber != doc.atoms[i].atomicNumber) continue;
            double d = (doc.atoms[j].pos - target).norm();
            if (d <= bestD) {
                bestD = d;
                bestJ = int(j);
            }
        }
        if (bestJ < 0) return false;
        used[size_t(bestJ)] = 1;
        if (outPerm) (*outPerm)[i] = bestJ;
        sqSum += bestD * bestD;
    }
    if (outRmsd) *outRmsd = std::sqrt(sqSum / double(std::max<size_t>(1, n)));
    return true;
}

Mat3d reflectionMatrix(const Vec3d& normalUnit) {
    Vec3d n = normalUnit.normalized();
    Mat3d M = Mat3d::identity();
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            M.m[r][c] -= 2.0 * n[r] * n[c];
    return M;
}

} // namespace

SymmetryDetectionResult Builder3DOps::detectPointGroup(const Mol3DDocument& doc, double toleranceAng) {
    SymmetryDetectionResult res;
    if (doc.atoms.size() <= 1) {
        res.pointGroup = doc.atoms.empty() ? "C1" : "Kh";
        return res;
    }
    const Vec3d com = doc.centroid(true);

    // Principal inertia tensor I
    Mat3d I = Mat3d::zero();
    for (const auto& a : doc.atoms) {
        double m = std::max(1.0, elementInfo3D(a.atomicNumber).atomicMass);
        Vec3d r = a.pos - com;
        double r2 = r.normSq();
        for (int p = 0; p < 3; ++p) {
            I.m[p][p] += m * r2;
            for (int q = 0; q < 3; ++q) I.m[p][q] -= m * r[p] * r[q];
        }
    }
    std::array<double, 3> moments{};
    Mat3d axesM;
    jacobiEigenSymmetric3x3(I, moments, axesM);
    Vec3d pAxes[3] = {
        {axesM.m[0][0], axesM.m[1][0], axesM.m[2][0]},
        {axesM.m[0][1], axesM.m[1][1], axesM.m[2][1]},
        {axesM.m[0][2], axesM.m[1][2], axesM.m[2][2]}
    };

    Mat3d invOp = Mat3d::zero();
    invOp.m[0][0] = invOp.m[1][1] = invOp.m[2][2] = -1.0;
    double rmsdInv = 0.0;
    const bool hasInversion = checkSymmetryOp(doc, com, invOp, toleranceAng, nullptr, &rmsdInv);

    // Linear molecule check (smallest moment ~ 0)
    if (moments[2] < 1e-4 && moments[0] > 1e-2) {
        res.pointGroup = hasInversion ? "Dinfh" : "Cinfv";
        res.symmetryRmsdAng = hasInversion ? rmsdInv : 0.0;
        return res;
    }

    // Spherical top check (Ia ~ Ib ~ Ic -> Td, Oh, Ih)
    if (moments[0] > 1e-2 && std::abs(moments[0] - moments[2]) / moments[0] < 0.05) {
        res.pointGroup = hasInversion ? "Oh" : "Td";
        res.symmetryRmsdAng = hasInversion ? rmsdInv : 0.02;
        return res;
    }

    // Search highest Cn order (n = 6 down to 2) along candidate principal axes + atom-pair midpoints
    std::vector<Vec3d> candAxes = {pAxes[0], pAxes[1], pAxes[2]};
    for (size_t i = 0; i < std::min<size_t>(doc.atoms.size(), 16); ++i) {
        Vec3d ri = doc.atoms[i].pos - com;
        if (ri.norm() > 0.25) candAxes.push_back(ri.normalized());
        for (size_t j = i + 1; j < std::min<size_t>(doc.atoms.size(), 16); ++j) {
            if (doc.atoms[i].atomicNumber == doc.atoms[j].atomicNumber) {
                Vec3d mid = (doc.atoms[i].pos + doc.atoms[j].pos) * 0.5 - com;
                if (mid.norm() > 0.20) candAxes.push_back(mid.normalized());
            }
        }
    }

    int bestN = 1;
    Vec3d mainAxis = pAxes[0];
    double bestAxisRmsd = 0.0;
    for (int n = 6; n >= 2; --n) {
        for (const Vec3d& ax : candAxes) {
            double r = 0.0;
            if (checkSymmetryOp(doc, com, Mat3d::axisAngle(ax, 2.0 * kPiD / double(n)), toleranceAng, nullptr, &r)) {
                bestN = n;
                mainAxis = ax;
                bestAxisRmsd = r;
                break;
            }
        }
        if (bestN > 1) break;
    }

    if (bestN == 1) {
        // Check mirror plane Cs or inversion Ci
        for (const Vec3d& ax : candAxes) {
            double r = 0.0;
            if (checkSymmetryOp(doc, com, reflectionMatrix(ax), toleranceAng, nullptr, &r)) {
                res.pointGroup = "Cs";
                res.symmetryRmsdAng = r;
                return res;
            }
        }
        if (hasInversion) {
            res.pointGroup = "Ci";
            res.symmetryRmsdAng = rmsdInv;
            return res;
        }
        res.pointGroup = "C1";
        return res;
    }

    // Check perpendicular C2 axis -> Dn family vs Cn family
    bool hasPerpC2 = false;
    bool hasSigmaH = checkSymmetryOp(doc, com, reflectionMatrix(mainAxis), toleranceAng);
    bool hasSigmaV = false;
    for (const Vec3d& ax : candAxes) {
        if (std::abs(ax.dot(mainAxis)) < 0.12) {
            if (checkSymmetryOp(doc, com, Mat3d::axisAngle(ax, kPiD), toleranceAng)) hasPerpC2 = true;
            if (checkSymmetryOp(doc, com, reflectionMatrix(ax), toleranceAng)) hasSigmaV = true;
        }
    }

    res.symmetryRmsdAng = bestAxisRmsd;
    if (hasPerpC2) {
        if (hasSigmaH) res.pointGroup = "D" + std::to_string(bestN) + "h";
        else if (hasSigmaV || hasInversion) res.pointGroup = "D" + std::to_string(bestN) + "d";
        else res.pointGroup = "D" + std::to_string(bestN);
    } else {
        if (hasSigmaH) res.pointGroup = "C" + std::to_string(bestN) + "h";
        else if (hasSigmaV) res.pointGroup = "C" + std::to_string(bestN) + "v";
        else res.pointGroup = "C" + std::to_string(bestN);
    }
    return res;
}

SymmetryDetectionResult Builder3DOps::symmetrizeDocument(Mol3DDocument& doc, double toleranceAng) {
    SymmetryDetectionResult det = detectPointGroup(doc, toleranceAng);
    if (doc.atoms.size() <= 1 || det.pointGroup == "C1") return det;

    // Symmetrize by averaging each atom with its inverse-mapped partner across all valid symmetry operations
    // discovered within toleranceAng!
    const Vec3d com = doc.centroid(true);
    Mat3d I = Mat3d::zero();
    for (const auto& a : doc.atoms) {
        double m = std::max(1.0, elementInfo3D(a.atomicNumber).atomicMass);
        Vec3d r = a.pos - com;
        double r2 = r.normSq();
        for (int p = 0; p < 3; ++p) {
            I.m[p][p] += m * r2;
            for (int q = 0; q < 3; ++q) I.m[p][q] -= m * r[p] * r[q];
        }
    }
    std::array<double, 3> moments{};
    Mat3d axesM;
    jacobiEigenSymmetric3x3(I, moments, axesM);

    std::vector<Mat3d> groupOps = {Mat3d::identity()};
    Mat3d invOp = Mat3d::zero();
    invOp.m[0][0] = invOp.m[1][1] = invOp.m[2][2] = -1.0;
    if (checkSymmetryOp(doc, com, invOp, toleranceAng)) groupOps.push_back(invOp);

    for (int col = 0; col < 3; ++col) {
        Vec3d ax{axesM.m[0][col], axesM.m[1][col], axesM.m[2][col]};
        Mat3d refl = reflectionMatrix(ax);
        if (checkSymmetryOp(doc, com, refl, toleranceAng)) groupOps.push_back(refl);
        for (int n = 2; n <= 6; ++n) {
            Mat3d rot = Mat3d::axisAngle(ax, 2.0 * kPiD / double(n));
            if (checkSymmetryOp(doc, com, rot, toleranceAng)) {
                for (int k = 1; k < n; ++k) {
                    groupOps.push_back(Mat3d::axisAngle(ax, 2.0 * kPiD * double(k) / double(n)));
                }
            }
        }
    }

    const size_t n = doc.atoms.size();
    std::vector<Vec3d> avgPos(n, Vec3d{});
    std::vector<int> counts(n, 0);
    for (const Mat3d& op : groupOps) {
        std::vector<int> perm;
        if (!checkSymmetryOp(doc, com, op, toleranceAng, &perm)) continue;
        Mat3d opInv = op.transposed(); // All orthogonal O(3) operations satisfy O^-1 = O^T!
        for (size_t i = 0; i < n; ++i) {
            int j = perm[i];
            if (j >= 0) {
                avgPos[i] += com + opInv * (doc.atoms[size_t(j)].pos - com);
                counts[i] += 1;
            }
        }
    }
    for (size_t i = 0; i < n; ++i) {
        if (counts[i] > 0) doc.atoms[i].pos = avgPos[i] / double(counts[i]);
    }
    doc.bumpGeometryRevision();
    return detectPointGroup(doc, toleranceAng * 0.5);
}

int Builder3DOps::assignFragmentIdsByConnectivity(Mol3DDocument& doc) {
    auto comps = doc.connectedComponents();
    std::map<int, std::pair<int, int>> remappedFragChargeMult;
    if (!doc.fragmentChargeMult.empty()) {
        std::map<int, int> oldIdUsageCount;
        std::vector<int> compUniformOldId(comps.size(), -1);
        for (size_t ci = 0; ci < comps.size(); ++ci) {
            if (comps[ci].empty()) continue;
            const int firstOld = doc.atoms[size_t(comps[ci][0])].fragmentId;
            bool uniform = (firstOld > 0);
            for (int idx : comps[ci]) {
                if (doc.atoms[size_t(idx)].fragmentId != firstOld) {
                    uniform = false;
                    break;
                }
            }
            if (uniform) {
                compUniformOldId[ci] = firstOld;
                oldIdUsageCount[firstOld] += 1;
            }
        }
        for (size_t ci = 0; ci < comps.size(); ++ci) {
            int oldId = compUniformOldId[ci];
            if (oldId > 0 && oldIdUsageCount[oldId] == 1) {
                auto it = doc.fragmentChargeMult.find(oldId);
                if (it != doc.fragmentChargeMult.end()) {
                    remappedFragChargeMult[int(ci) + 1] = it->second;
                }
            }
        }
    }
    for (size_t ci = 0; ci < comps.size(); ++ci) {
        for (int idx : comps[ci]) {
            doc.atoms[size_t(idx)].fragmentId = int(ci) + 1;
        }
    }
    if (!doc.fragmentChargeMult.empty()) {
        doc.fragmentChargeMult = std::move(remappedFragChargeMult);
    }
    doc.bumpGeometryRevision();
    return static_cast<int>(comps.size());
}

namespace {

Mol3DDocument makeSolventMolecule(const std::string& id, Vec3d& outApproachAxis) {
    Mol3DDocument s;
    outApproachAxis = {1.0, 0.0, 0.0}; // Unit vector on solvent pointing TOWARDS solute site!
    if (id == "h2o") {
        int o = s.addAtom(8, {0.0, 0.0, 0.0});
        int h1 = s.addAtom(1, {0.586, 0.757, 0.0});
        int h2 = s.addAtom(1, {0.586, -0.757, 0.0});
        s.addBond(o, h1, 1.0); s.addBond(o, h2, 1.0);
        outApproachAxis = {1.0, 0.0, 0.0}; // Bisector of O-H bonds
    } else if (id == "nh3") {
        auto f = Builder3DOps::makeElementFragment(7, ElementCoordGeometry::TrigonalPyramidal);
        s = f.fragmentDoc;
        outApproachAxis = {0.0, 0.0, 1.0}; // Lone pair direction
    } else if (id == "co2") {
        int c = s.addAtom(6, {0.0, 0.0, 0.0});
        int o1 = s.addAtom(8, {1.16, 0.0, 0.0});
        int o2 = s.addAtom(8, {-1.16, 0.0, 0.0});
        s.addBond(c, o1, 2.0); s.addBond(c, o2, 2.0);
        outApproachAxis = {0.0, 1.0, 0.0};
    } else if (id == "meoh") {
        int o = s.addAtom(8, {0.0, 0.0, 0.0});
        int ho = s.addAtom(1, {0.96, 0.0, 0.0});
        int c = s.addAtom(6, {-0.72, 1.22, 0.0});
        int h1 = s.addAtom(1, {-1.78, 1.02, 0.0});
        int h2 = s.addAtom(1, {-0.46, 1.80, 0.89});
        int h3 = s.addAtom(1, {-0.46, 1.80, -0.89});
        s.addBond(o, ho, 1.0); s.addBond(o, c, 1.0);
        s.addBond(c, h1, 1.0); s.addBond(c, h2, 1.0); s.addBond(c, h3, 1.0);
        outApproachAxis = {1.0, 0.0, 0.0};
    } else if (id == "mecn") {
        int n = s.addAtom(7, {1.16, 0.0, 0.0});
        int c1 = s.addAtom(6, {0.0, 0.0, 0.0});
        int c2 = s.addAtom(6, {-1.46, 0.0, 0.0});
        int h1 = s.addAtom(1, {-1.84, 1.02, 0.0});
        int h2 = s.addAtom(1, {-1.84, -0.51, 0.88});
        int h3 = s.addAtom(1, {-1.84, -0.51, -0.88});
        s.addBond(c1, n, 3.0); s.addBond(c1, c2, 1.0);
        s.addBond(c2, h1, 1.0); s.addBond(c2, h2, 1.0); s.addBond(c2, h3, 1.0);
        outApproachAxis = {1.0, 0.0, 0.0}; // N lone pair points toward +X
    } else if (id == "thf") {
        // Authentic 3D Tetrahydrofuran (C4H8O, 13 atoms, envelope puckered ring, O lone-pair approach +X)
        int o  = s.addAtom(8, { 1.18,  0.00,  0.00});
        int c2 = s.addAtom(6, { 0.34,  1.16, -0.14});
        int c3 = s.addAtom(6, {-1.08,  0.73,  0.22});
        int c4 = s.addAtom(6, {-1.08, -0.73, -0.22});
        int c5 = s.addAtom(6, { 0.34, -1.16,  0.14});
        s.addBond(o, c2, 1.0); s.addBond(c2, c3, 1.0); s.addBond(c3, c4, 1.0);
        s.addBond(c4, c5, 1.0); s.addBond(c5, o, 1.0);
        int h2a = s.addAtom(1, { 0.68,  1.96,  0.52});
        int h2b = s.addAtom(1, { 0.40,  1.51, -1.17});
        int h3a = s.addAtom(1, {-1.83,  1.32, -0.30});
        int h3b = s.addAtom(1, {-1.25,  0.83,  1.29});
        int h4a = s.addAtom(1, {-1.83, -1.32,  0.30});
        int h4b = s.addAtom(1, {-1.25, -0.83, -1.29});
        int h5a = s.addAtom(1, { 0.68, -1.96, -0.52});
        int h5b = s.addAtom(1, { 0.40, -1.51,  1.17});
        s.addBond(c2, h2a, 1.0); s.addBond(c2, h2b, 1.0);
        s.addBond(c3, h3a, 1.0); s.addBond(c3, h3b, 1.0);
        s.addBond(c4, h4a, 1.0); s.addBond(c4, h4b, 1.0);
        s.addBond(c5, h5a, 1.0); s.addBond(c5, h5b, 1.0);
        outApproachAxis = {1.0, 0.0, 0.0};
    } else if (id == "dmso") {
        // Authentic 3D Dimethyl Sulfoxide ((CH3)2S=O, 10 atoms, pyramidal S=O oxygen facing +X)
        int sv = s.addAtom(16, { 0.00,  0.00,  0.00});
        int o  = s.addAtom(8,  { 1.49,  0.00,  0.00});
        int c1 = s.addAtom(6,  {-0.68,  1.38, -0.94});
        int c2 = s.addAtom(6,  {-0.68, -1.38, -0.94});
        s.addBond(sv, o, 2.0); s.addBond(sv, c1, 1.0); s.addBond(sv, c2, 1.0);
        int h1a = s.addAtom(1, {-1.77,  1.36, -0.88});
        int h1b = s.addAtom(1, {-0.32,  2.33, -0.54});
        int h1c = s.addAtom(1, {-0.37,  1.28, -1.98});
        int h2a = s.addAtom(1, {-1.77, -1.36, -0.88});
        int h2b = s.addAtom(1, {-0.32, -2.33, -0.54});
        int h2c = s.addAtom(1, {-0.37, -1.28, -1.98});
        s.addBond(c1, h1a, 1.0); s.addBond(c1, h1b, 1.0); s.addBond(c1, h1c, 1.0);
        s.addBond(c2, h2a, 1.0); s.addBond(c2, h2b, 1.0); s.addBond(c2, h2c, 1.0);
        outApproachAxis = {1.0, 0.0, 0.0};
    } else if (id == "dcm") {
        // Dichloromethane (CH2Cl2, 5 atoms)
        int c = s.addAtom(6, {0.0, 0.0, 0.0});
        int cl1 = s.addAtom(17, {-0.95, 1.48, 0.0});
        int cl2 = s.addAtom(17, {-0.95, -1.48, 0.0});
        int h1 = s.addAtom(1, {0.63, 0.0, 0.89});
        int h2 = s.addAtom(1, {0.63, 0.0, -0.89});
        s.addBond(c, cl1, 1.0); s.addBond(c, cl2, 1.0); s.addBond(c, h1, 1.0); s.addBond(c, h2, 1.0);
        outApproachAxis = {1.0, 0.0, 0.0};
    } else {
        // Unknown solvent identifier -> return empty document so caller rejects cleanly
        return s;
    }
    Vec3d c = s.centroid(false);
    for (auto& a : s.atoms) a.pos -= c;
    return s;
}

} // namespace

int Builder3DOps::buildMolecularCluster(Mol3DDocument& doc, const ClusterBuildOptions& opts) {
    if (doc.atoms.empty() || opts.count <= 0) return 0;
    const int nToAdd = std::clamp(opts.count, 1, 32);

    // Ensure existing solute atoms have persistent fragmentId >= 1 and mark original solute count
    int maxFragId = 1;
    const size_t soluteAtomCount = doc.atoms.size();
    for (auto& a : doc.atoms) {
        if (a.fragmentId <= 0) a.fragmentId = 1;
        maxFragId = std::max(maxFragId, a.fragmentId);
    }

    Vec3d approachAxis{1.0, 0.0, 0.0};
    Mol3DDocument monomer;
    int monomerCharge = 0;
    int monomerUnpairedElectrons = 0;
    if (opts.solventId == "self_copy") {
        monomer.atoms = doc.atoms;
        monomer.bonds = doc.bonds;
        monomerCharge = doc.netCharge;
        monomerUnpairedElectrons = std::max(0, doc.spinMultiplicity - 1);
        Vec3d cm = monomer.centroid(false);
        for (auto& a : monomer.atoms) a.pos -= cm;
    } else {
        monomer = makeSolventMolecule(opts.solventId, approachAxis);
        if (monomer.atoms.empty()) return 0; // Reject unknown solvent identifier
    }
    const double monomerRad = monomer.boundingRadius({0.0, 0.0, 0.0}) * 0.55;
    const Vec3d soluteCenter = doc.centroid(false);

    // Build primary directions uniformly over all 4*pi steradians for `nToAdd` first, followed by
    // secondary oversampled fallback directions so unobstructed placements are never biased to one pole!
    const double goldenAngle = kPiD * (3.0 - std::sqrt(5.0));
    std::vector<Vec3d> candidateRays;
    candidateRays.reserve(size_t(nToAdd + 48));
    for (int k = 0; k < nToAdd; ++k) {
        double zk = (nToAdd == 1) ? 0.0 : (1.0 - (2.0 * (double(k) + 0.5)) / double(nToAdd));
        double rxy = std::sqrt(std::max(0.0, 1.0 - zk * zk));
        double phik = double(k) * goldenAngle;
        candidateRays.push_back({rxy * std::cos(phik), rxy * std::sin(phik), zk});
    }
    const int nFallback = 48;
    for (int k = 0; k < nFallback; ++k) {
        double zk = 1.0 - (2.0 * (double(k) + 0.5)) / double(nFallback);
        double rxy = std::sqrt(std::max(0.0, 1.0 - zk * zk));
        double phik = (double(k) + 0.37) * goldenAngle;
        candidateRays.push_back({rxy * std::cos(phik), rxy * std::sin(phik), zk});
    }

    int added = 0;
    size_t rayCursor = 0;
    const size_t totalRays = candidateRays.size();
    for (int m = 0; m < nToAdd; ++m) {
        bool placedOne = false;
        double extraShell = 0.0;
        for (size_t attempt = 0; attempt < totalRays * 2 && !placedOne; ++attempt) {
            const Vec3d& uRay = candidateRays[(rayCursor++) % totalRays];
            if (attempt == totalRays) extraShell += 1.6;

            // Compute molecular envelope extent along uRay across solute + ALREADY PLACED cluster monomers!
            double maxProj = 0.5;
            for (const auto& ha : doc.atoms) {
                Vec3d rel = ha.pos - soluteCenter;
                double proj = rel.dot(uRay) + elementInfo3D(ha.atomicNumber).vdwRadiusAng * 0.85;
                maxProj = std::max(maxProj, proj);
            }
            double placeDist = maxProj + std::max(1.6, opts.clearanceAng * 0.65) + monomerRad * 0.45 + extraShell;
            Vec3d targetCenter = soluteCenter + uRay * placeDist;

            // Align monomer's approachAxis toward `-uRay` (facing the solute!)
            Vec3d wantAxis = -uRay;
            Mat3d alignR = Mat3d::identity();
            Vec3d cr = approachAxis.cross(wantAxis);
            double sinA = cr.norm();
            double cosA = std::clamp(approachAxis.dot(wantAxis), -1.0, 1.0);
            if (sinA > 1e-8) alignR = Mat3d::axisAngle(cr / sinA, std::atan2(sinA, cosA));
            else if (cosA < 0.0) alignR = Mat3d::axisAngle({0.0, 0.0, 1.0}, kPiD);

            // 72-step (5 deg) axial rotation scan checking hard clash against BOTH solute and previously accepted solvents!
            double bestScore = 1e30;
            Mat3d bestRot = alignR;
            double bestMinDist = 0.0;
            for (int rotStep = 0; rotStep < 72; ++rotStep) {
                Mat3d R = Mat3d::axisAngle(uRay, double(rotStep) * 5.0 * kDegToRadD) * alignR;
                double score = 0.0;
                double minDist = 1e30;
                for (const auto& sa : monomer.atoms) {
                    Vec3d wp = targetCenter + R * sa.pos;
                    double rS = elementInfo3D(sa.atomicNumber).vdwRadiusAng;
                    for (const auto& ha : doc.atoms) {
                        double d = (wp - ha.pos).norm();
                        minDist = std::min(minDist, d);
                        double rSum = (rS + elementInfo3D(ha.atomicNumber).vdwRadiusAng) * 0.80;
                        if (d < rSum) {
                            double ratio = rSum / std::max(0.4, d);
                            double p6 = ratio * ratio * ratio; p6 *= p6;
                            score += p6 * p6;
                        } else if ((sa.atomicNumber == 1 && (ha.atomicNumber == 7 || ha.atomicNumber == 8)) ||
                                   (ha.atomicNumber == 1 && (sa.atomicNumber == 7 || sa.atomicNumber == 8))) {
                            // Favorable H-bond attraction around 1.85..2.35 A!
                            if (d >= 1.65 && d <= 2.65) score -= 1.8 / d;
                        }
                    }
                }
                if (score < bestScore) {
                    bestScore = score;
                    bestRot = R;
                    bestMinDist = minDist;
                }
            }

            if (bestMinDist >= 1.55) {
                ++maxFragId;
                int baseIdx = static_cast<int>(doc.atoms.size());
                for (const auto& sa : monomer.atoms) {
                    int ni = doc.addAtom(sa.atomicNumber, targetCenter + bestRot * sa.pos, sa.formalCharge, sa.isotope);
                    doc.atoms[size_t(ni)].fragmentId = maxFragId;
                    doc.atoms[size_t(ni)].customLabel = sa.customLabel;
                    doc.atoms[size_t(ni)].isGhost = sa.isGhost;
                    doc.atoms[size_t(ni)].radicalElectrons = sa.radicalElectrons;
                }
                // Preserve ONLY intramolecular covalent bonds inside this monomer (NEVER rebond globally across cluster!)
                for (const auto& sb : monomer.bonds) {
                    doc.addBond(baseIdx + sb.atomA, baseIdx + sb.atomB, sb.order, sb.isAromatic, sb.isCoordination);
                }
                doc.netCharge += monomerCharge;
                ++added;
                placedOne = true;
            }
        }
    }

    if (added > 0 && monomerUnpairedElectrons > 0) {
        if (opts.highSpinOpenShellCoupling) {
            doc.spinMultiplicity = 1 + (added + 1) * monomerUnpairedElectrons;
        } else {
            // Default antiferromagnetic low-spin pairing (e.g. 2 doublets -> singlet 2S+1 = 1; 3 doublets -> doublet 2S+1 = 2)
            doc.spinMultiplicity = 1 + (((added + 1) * monomerUnpairedElectrons) % 2);
        }
    }

    if (added > 0 && opts.relaxSolventWithUff) {
        std::vector<bool> savedFrozen(doc.atoms.size(), false);
        for (size_t i = 0; i < doc.atoms.size(); ++i) {
            savedFrozen[i] = doc.atoms[i].frozen;
            if (opts.freezeSoluteDuringRelax && i < soluteAtomCount) doc.atoms[i].frozen = true;
        }
        UffOptions uo;
        uo.maxSteps = 90;
        uo.rmsGradToleranceKcalAng = 0.08;
        ForceFieldUFF ff(doc, uo);
        ff.optimize(doc);
        for (size_t i = 0; i < doc.atoms.size(); ++i) doc.atoms[i].frozen = savedFrozen[i];
    }
    doc.bumpGeometryRevision();
    return added;
}

} // namespace xdc::mol3d
