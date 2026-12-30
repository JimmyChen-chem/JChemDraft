// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "../src/core/ChemGraph.hpp"
#include "../src/core/ParallelExecutor.hpp"
#include "../src/gpu3d/VulkanMol3DTypes.hpp"
#include "../src/gpu3d/VulkanOffscreen3D.hpp"
#include "../src/gpu3d/VulkanOrbitalCompute.hpp"
#include "../src/mol3d/Builder2DTo3D.hpp"
#include "../src/mol3d/ExtendedHuckel.hpp"
#include "../src/mol3d/ForceFieldUFF.hpp"
#include "../src/mol3d/Builder3DOps.hpp"
#include "../src/mol3d/Mol3DTypes.hpp"
#include "../src/mol3d/QmIo.hpp"
#include "../src/mol3d/SpectroscopyAndHessian.hpp"
#include "../src/mol3d/WavefunctionCore.hpp"
#include "../src/mol3d/WavefunctionPlugins.hpp"
#include "../src/ui/I18n.hpp"
#include "../src/ui3d/AnalysisPlotsDialog.hpp"
#include "../src/ui3d/Mol3DColorPrefsWidget.hpp"
#include "../src/ui3d/Mol3DWorkbenchWindow.hpp"
#include "../src/ui3d/QmInputDialog.hpp"

#include <QDirIterator>
#include <QFile>
#include <QScrollArea>
#include <QTemporaryDir>
#include <QToolBar>
#include <QToolButton>
#include <QtTest>
#include <cmath>
#include <sstream>

using namespace xdc;
using namespace xdc::mol3d;
using namespace xdc::gpu3d;

namespace {

// Self-consistent H2O / STO-3G RHF Formatted Checkpoint (.fchk) fixture with SP (-1) shell,
// historical Gaussian "Number of independant functions" spelling, Dipole Moment, and analytical Cartesian Hessian!
std::string makeWaterSto3gFchkText() {
    // Geometry in Bohr: O(0,0,0.2217), H(0, +1.4309, -0.8867), H(0, -1.4309, -0.8867)
    // Basis: O 1s (3 prim), O 2sp (-1, 3 prim -> 4 AOs), H1 1s (3 prim), H2 1s (3 prim) => 7 AOs total!
    // We generate an exact orthonormal MO coefficient matrix C (C^T * S * C = I) dynamically from our overlap matrix
    // or use a canonical STO-3G RHF MO matrix! Even better: let's build the exact STO-3G shells, compute S via
    // Obara-Saika, orthonormalize realistic RHF MOs via Gram-Schmidt in S-metric so C^T*S*C == I to 1e-14,
    // and serialize into exact Gaussian .fchk format!
    WavefunctionData ref;
    ref.atomicNumbers = {8, 1, 1};
    ref.nuclearCoordsBohr = {{0.0, 0.0, 0.221665}, {0.0, 1.430900, -0.886660}, {0.0, -1.430900, -0.886660}};

    const double o1s_exp[3]  = {130.7093200, 23.8088610, 6.4436083};
    const double o1s_c[3]    = {0.15432897, 0.53532814, 0.44463454};
    const double o2sp_exp[3] = {5.0331513, 1.1695961, 0.3803890};
    const double o2s_c[3]    = {-0.09996723, 0.39951283, 0.70011547};
    const double o2p_c[3]    = {0.15591627, 0.60768372, 0.39195739};
    const double h1s_exp[3]  = {3.42525091, 0.62391373, 0.16885540};
    const double h1s_c[3]    = {0.15432897, 0.53532814, 0.44463454};

    auto addSh = [&](int atom, int L, int firstAo, const double* ex, const double* cs) {
        CanonicalShell sh;
        sh.atomIndex = atom;
        sh.angularMomentum = L;
        sh.isPureSpherical = false;
        sh.centerBohr = ref.nuclearCoordsBohr[size_t(atom)];
        sh.firstBasisIndex = firstAo;
        sh.basisCount = (L == 0) ? 1 : 3;
        for (int k = 0; k < 3; ++k) {
            sh.exponents.push_back(ex[k]);
            sh.radialCoeffs.push_back(cs[k] * BasisConventions::radialNormalizerKL(L, ex[k]));
        }
        ref.shells.push_back(sh);
    };
    addSh(0, 0, 0, o1s_exp, o1s_c);
    addSh(0, 0, 1, o2sp_exp, o2s_c);
    addSh(0, 1, 2, o2sp_exp, o2p_c);
    addSh(1, 0, 5, h1s_exp, h1s_c);
    addSh(2, 0, 6, h1s_exp, h1s_c);
    ref.totalBasisFunctions = 7;

    std::vector<double> S = GaussianIntegrals::computeOverlapMatrix(ref);
    // Construct 7 linearly independent trial MOs (core 1a1, 2a1, 1b2, 3a1, 1b1 lone pair, 4a1* LUMO, 2b2*)
    // and S-orthonormalize them so C^T * S * C == I_7 to machine precision!
    double C[7][7] = {
        {0.994, 0.025, 0.0, 0.0,  0.004, -0.006, -0.006},
        {-0.23, 0.840, 0.0, 0.0,  0.120,  0.155,  0.155},
        {0.0,   0.0,   0.0, 0.61, 0.0,    0.440, -0.440},
        {0.10, -0.52,  0.0, 0.0,  0.760,  0.290,  0.290},
        {0.0,   0.0,   1.0, 0.0,  0.0,    0.0,    0.0  },
        {0.10, -0.75,  0.0, 0.0, -0.65,   0.780,  0.780},
        {0.0,   0.0,   0.0, 0.95, 0.0,   -0.820,  0.820}
    };
    for (int m = 0; m < 7; ++m) {
        for (int prev = 0; prev < m; ++prev) {
            double dot = 0.0;
            for (int i = 0; i < 7; ++i)
                for (int j = 0; j < 7; ++j)
                    dot += C[m][i] * S[size_t(i * 7 + j)] * C[prev][j];
            for (int i = 0; i < 7; ++i) C[m][i] -= dot * C[prev][i];
        }
        double nrmSq = 0.0;
        for (int i = 0; i < 7; ++i)
            for (int j = 0; j < 7; ++j)
                nrmSq += C[m][i] * S[size_t(i * 7 + j)] * C[m][j];
        double invN = 1.0 / std::sqrt(nrmSq);
        for (int i = 0; i < 7; ++i) C[m][i] *= invN;
    }

    // Build physical harmonic spring Hessian in Eh/Bohr^2 for H2O (k_OH = 0.542 Eh/Bohr^2, k_HH_bend = 0.075 Eh/Bohr^2)
    double H[9][9]{};
    auto addSpring = [&](int a, int b, double kAu) {
        Vec3d u = (ref.nuclearCoordsBohr[size_t(b)] - ref.nuclearCoordsBohr[size_t(a)]).normalized();
        for (int p = 0; p < 3; ++p) {
            for (int q = 0; q < 3; ++q) {
                double v = kAu * u[p] * u[q];
                H[3 * a + p][3 * a + q] += v;
                H[3 * b + p][3 * b + q] += v;
                H[3 * a + p][3 * b + q] -= v;
                H[3 * b + p][3 * a + q] -= v;
            }
        }
    };
    addSpring(0, 1, 0.542);
    addSpring(0, 2, 0.542);
    addSpring(1, 2, 0.088);

    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss << std::scientific << std::setprecision(8);
    oss << "H2O STO-3G RHF Freq Test\n";
    oss << "FOpt      RHF       STO-3G\n";
    oss << "Number of atoms                            I                3\n";
    oss << "Charge                                     I                0\n";
    oss << "Multiplicity                               I                1\n";
    oss << "Number of electrons                        I               10\n";
    oss << "Number of alpha electrons                  I                5\n";
    oss << "Number of beta electrons                   I                5\n";
    oss << "Number of basis functions                  I                7\n";
    oss << "Number of independant functions            I                7\n";
    oss << "Total Energy                               R     -7.49659012E+01\n";
    oss << "Atomic numbers                             I   N=           3\n";
    oss << "           8           1           1\n";
    oss << "Nuclear charges                            R   N=           3\n";
    oss << "  8.00000000E+00  1.00000000E+00  1.00000000E+00\n";
    oss << "Current cartesian coordinates              R   N=           9\n";
    for (int a = 0; a < 3; ++a)
        oss << " " << ref.nuclearCoordsBohr[size_t(a)].x
            << " " << ref.nuclearCoordsBohr[size_t(a)].y
            << " " << ref.nuclearCoordsBohr[size_t(a)].z << "\n";
    oss << "Real atomic weights                        R   N=           3\n";
    oss << "  1.59949146E+01  1.00782503E+00  1.00782503E+00\n";
    oss << "Shell types                                I   N=           4\n";
    oss << "           0          -1           0           0\n";
    oss << "Number of primitives per shell             I   N=           4\n";
    oss << "           3           3           3           3\n";
    oss << "Shell to atom map                          I   N=           4\n";
    oss << "           1           1           2           3\n";
    oss << "Primitive exponents                        R   N=          12\n";
    for (int k = 0; k < 3; ++k) oss << " " << o1s_exp[k];
    oss << "\n";
    for (int k = 0; k < 3; ++k) oss << " " << o2sp_exp[k];
    oss << "\n";
    for (int k = 0; k < 3; ++k) oss << " " << h1s_exp[k];
    oss << "\n";
    for (int k = 0; k < 3; ++k) oss << " " << h1s_exp[k];
    oss << "\n";
    oss << "Contraction coefficients                   R   N=          12\n";
    for (int k = 0; k < 3; ++k) oss << " " << o1s_c[k];
    oss << "\n";
    for (int k = 0; k < 3; ++k) oss << " " << o2s_c[k];
    oss << "\n";
    for (int k = 0; k < 3; ++k) oss << " " << h1s_c[k];
    oss << "\n";
    for (int k = 0; k < 3; ++k) oss << " " << h1s_c[k];
    oss << "\n";
    oss << "P(S=P) Contraction coefficients            R   N=          12\n";
    oss << "  0.00000000E+00  0.00000000E+00  0.00000000E+00\n";
    for (int k = 0; k < 3; ++k) oss << " " << o2p_c[k];
    oss << "\n";
    oss << "  0.00000000E+00  0.00000000E+00  0.00000000E+00\n";
    oss << "  0.00000000E+00  0.00000000E+00  0.00000000E+00\n";
    oss << "Alpha Orbital Energies                     R   N=           7\n";
    oss << " -2.02420000E+01 -1.26500000E+00 -6.12000000E-01 -4.53000000E-01 -3.91000000E-01\n";
    oss << "  6.03000000E-01  7.38000000E-01\n";
    oss << "Alpha MO coefficients                      R   N=          49\n";
    int cnt = 0;
    for (int m = 0; m < 7; ++m) {
        for (int mu = 0; mu < 7; ++mu) {
            oss << " " << C[m][mu];
            if (++cnt % 5 == 0) oss << "\n";
        }
    }
    if (cnt % 5 != 0) oss << "\n";
    oss << "Dipole Moment                              R   N=           3\n";
    oss << "  0.00000000E+00  0.00000000E+00 -6.82000000E-01\n";
    oss << "Cartesian Force Constants                  R   N=          45\n";
    cnt = 0;
    for (int r = 0; r < 9; ++r) {
        for (int c = 0; c <= r; ++c) {
            oss << " " << H[r][c];
            if (++cnt % 5 == 0) oss << "\n";
        }
    }
    if (cnt % 5 != 0) oss << "\n";
    return oss.str();
}

} // namespace

class TestMol3DAndQm : public QObject {
    Q_OBJECT
private slots:
    void testUffAnalyticVsFiniteDifferenceGradients() {
        // Distorted ethanol-like chiral/alkene test system exercising stretch, bend, torsion, OOP, vdW, QEq, chiral & target terms
        Mol3DDocument doc;
        int c0 = doc.addAtom(6, {0.05, 0.02, 0.01});
        int c1 = doc.addAtom(6, {1.49, 0.14, -0.08});
        int o2 = doc.addAtom(8, {2.12, 1.38, 0.12});
        int n3 = doc.addAtom(7, {-0.62, 1.24, 0.31});
        int h4 = doc.addAtom(1, {-0.45, -0.82, 0.56});
        int h5 = doc.addAtom(1, {0.11, -0.28, -1.05});
        int h6 = doc.addAtom(1, {2.05, -0.68, -0.52});
        int h7 = doc.addAtom(1, {3.04, 1.22, 0.35});
        doc.addBond(c0, c1, 2.0); // Alkene double bond (triggers sp2 OOP + E/Z restraint)
        doc.addBond(c1, o2, 1.0);
        doc.addBond(c0, n3, 1.0);
        doc.addBond(c0, h4, 1.0);
        doc.addBond(c1, h6, 1.0);
        doc.addBond(o2, h7, 1.0);
        doc.addBond(n3, h5, 1.0);

        doc.tetrahedralConstraints.push_back({c0, {c1, n3, h4, h5}, +1});
        doc.alkeneConstraints.push_back({c0, c1, n3, o2, -1}); // E-configured

        std::vector<InternalCoordTarget3D> targets;
        targets.push_back({InternalCoordKind::BondLength, {c0, c1, -1, -1}, 1.35, 120.0});
        targets.push_back({InternalCoordKind::BondAngle, {n3, c0, c1, -1}, 121.0 * kDegToRadD, 80.0});
        targets.push_back({InternalCoordKind::Dihedral, {n3, c0, c1, o2}, 170.0 * kDegToRadD, 60.0});

        ForceFieldUFF uff(doc, {}, targets);
        auto gv = uff.verifyAnalyticGradients(doc.snapshotPositions(), 1e-5);
        QVERIFY2(gv.passed, qPrintable(QStringLiteral("UFF analytic gradient mismatch: maxAbs=%1, maxRel=%2")
                                           .arg(gv.maxAbsError).arg(gv.maxRelError)));
        QVERIFY(gv.maxRelError < 5.0e-3);
    }

    void test2DTo3DStereochemistryAndSeveredCapping() {
        // Build (2R) vs (2S) 2-butanol in 2D: chiral C2 bonded to Me (left-down), Et (right-down), OH (up wedge vs hash)
        auto makeButanol2D = [](BondStereo stereoOH) {
            ChemGraph g;
            uint32_t c2 = g.addAtom({0.0f, 0.0f}, 6);
            uint32_t c1 = g.addAtom({-12.5f, 7.2f}, 6);
            uint32_t c3 = g.addAtom({12.5f, 7.2f}, 6);
            uint32_t c4 = g.addAtom({25.0f, 0.0f}, 6);
            uint32_t o  = g.addAtom({0.0f, -14.4f}, 8);
            g.addBond(c2, c1, BondOrder::Single);
            g.addBond(c2, c3, BondOrder::Single);
            g.addBond(c3, c4, BondOrder::Single);
            uint32_t bo = g.addBond(c2, o, BondOrder::Single);
            if (Bond* b = g.findBondMutable(bo)) {
                b->stereo = stereoOH; // Narrow end at c2 (atomA), wide end at O (atomB)
            }
            return std::make_pair(g, c3);
        };

        auto [gWedge, c3W] = makeButanol2D(BondStereo::SolidWedge);
        auto [gHash,  c3H] = makeButanol2D(BondStereo::HashedWedge);

        auto rWedge = Builder2DTo3D::convertFrom2D(gWedge);
        auto rHash  = Builder2DTo3D::convertFrom2D(gHash);
        QVERIFY2(rWedge.success, rWedge.errorMessage.c_str());
        QVERIFY2(rHash.success, rHash.errorMessage.c_str());
        QCOMPARE(rWedge.document.atoms.size(), size_t(15)); // C4H10O = 15 atoms!
        QVERIFY(rWedge.document.verifyStereoConstraints());
        QVERIFY(rHash.document.verifyStereoConstraints());
        QCOMPARE(rWedge.document.tetrahedralConstraints.size(), size_t(1));
        QCOMPARE(rHash.document.tetrahedralConstraints.size(), size_t(1));
        // Opposite chiralities MUST have opposite target 4-ligand signed volumes!
        QCOMPARE(rWedge.document.tetrahedralConstraints[0].targetSign,
                 -rHash.document.tetrahedralConstraints[0].targetSign);

        // Severed subgraph selection test: select ONLY ethyl (c3, c4) from 2-butanol -> capped cleanly to Ethane (C2H6 = 8 atoms)!
        uint32_t c4Id = 0;
        for (const auto& a : gWedge.atoms()) if (a.pos.x > 20.0f) c4Id = a.id;
        auto rSub = Builder2DTo3D::convertFrom2D(gWedge, {c3W, c4Id});
        QVERIFY(rSub.success);
        QCOMPARE(rSub.severedBondsCapped, 1);
        QCOMPARE(rSub.document.atoms.size(), size_t(8)); // C2H6

        // Trans (E) vs Cis (Z) but-2-ene 2D -> 3D test
        auto makeAlkene2D = [](bool transE) {
            ChemGraph g;
            uint32_t b = g.addAtom({0.0f, 0.0f}, 6);
            uint32_t c = g.addAtom({14.4f, 0.0f}, 6);
            uint32_t a = g.addAtom({-7.2f, -12.4f}, 6);
            uint32_t d = g.addAtom({21.6f, transE ? 12.4f : -12.4f}, 6);
            g.addBond(b, c, BondOrder::Double);
            g.addBond(b, a, BondOrder::Single);
            g.addBond(c, d, BondOrder::Single);
            return g;
        };
        auto rE = Builder2DTo3D::convertFrom2D(makeAlkene2D(true));
        auto rZ = Builder2DTo3D::convertFrom2D(makeAlkene2D(false));
        QVERIFY(rE.success && rZ.success);
        QVERIFY(rE.document.verifyStereoConstraints());
        QVERIFY(rZ.document.verifyStereoConstraints());
        double dihE = std::abs(rE.document.dihedralAngleDeg(2, 0, 1, 3));
        double dihZ = std::abs(rZ.document.dihedralAngleDeg(2, 0, 1, 3));
        QVERIFY2(dihE > 155.0, qPrintable(QStringLiteral("Expected trans (E) ~180 deg, got %1").arg(dihE)));
        QVERIFY2(dihZ < 25.0, qPrintable(QStringLiteral("Expected cis (Z) ~0 deg, got %1").arg(dihZ)));
    }

    void testBuilder3DDualViewLinkPointSlidersAndClusters() {
        // 1. Verify octahedral Fe preset has 1 Fe + 6 H = 7 atoms
        auto octFe = Builder3DOps::makeElementFragment(26, ElementCoordGeometry::Octahedral);
        QCOMPARE(octFe.fragmentDoc.atoms.size(), size_t(7));

        // 2. Dual-Viewport Link-Point Splicing: Methane + Phenyl (via Phenyl's linkAtomIndex) -> Toluene (C7H8 = 15 atoms)
        Mol3DDocument doc = Builder3DOps::makeElementFragment(6, ElementCoordGeometry::Tetrahedral).fragmentDoc;
        QCOMPARE(doc.atoms.size(), size_t(5));
        const auto lib = Builder3DOps::builtinFragmentLibrary();
        const BuilderFragment3D* phenyl = nullptr;
        const BuilderFragment3D* cycHex = nullptr;
        for (const auto& f : lib) {
            if (f.id == "ring_benzene") phenyl = &f;
            if (f.id == "ring_cyclohexane") cycHex = &f;
        }
        QVERIFY(phenyl != nullptr && cycHex != nullptr);
        double chosenDih = 0.0;
        QVERIFY(Builder3DOps::spliceFragmentOntoDocument(doc, 1, *phenyl, {0, 0, 0}, &chosenDih));
        QCOMPARE(doc.atoms.size(), size_t(15)); // C7H8

        // 3. Snapshot-anchored slider drift test: slide C-C bond 20 times and return to original value -> 0 drift!
        const auto snap0 = doc.snapshotPositions();
        int cMe = 0, cIp = -1;
        for (int nb : doc.neighborsOf(0, false)) if (doc.atoms[size_t(nb)].atomicNumber == 6) cIp = nb;
        QVERIFY(cIp > 0);
        const double origLen = doc.bondLength(cMe, cIp);
        for (int step = 0; step < 20; ++step) {
            double target = 1.32 + 0.03 * (step % 7);
            auto er = Builder3DOps::modifyBondLength(doc, snap0, cMe, cIp, target);
            QVERIFY(er.success);
            QVERIFY(std::abs(doc.bondLength(cMe, cIp) - target) < 1e-4);
        }
        Builder3DOps::modifyBondLength(doc, snap0, cMe, cIp, origLen);
        QVERIFY(std::abs(doc.bondLength(cMe, cIp) - origLen) < 1e-9);

        // 4. Ring-safe constrained UFF relaxation when stretching a bond inside Cyclohexane chair
        Mol3DDocument ringDoc = cycHex->fragmentDoc;
        const auto ringSnap = ringDoc.snapshotPositions();
        auto ringRes = Builder3DOps::modifyBondLength(ringDoc, ringSnap, 0, 1, 1.64);
        QVERIFY(ringRes.success);
        QVERIFY(ringRes.usedConstrainedRingRelaxation);

        // 5. Micro-solvation cluster builder preserves fragmentId 1..5
        Mol3DDocument clusterDoc = Builder3DOps::makeElementFragment(8, ElementCoordGeometry::Bent).fragmentDoc;
        ClusterBuildOptions cOpts;
        cOpts.solventId = "h2o";
        cOpts.count = 4;
        cOpts.clearanceAng = 2.80;
        cOpts.relaxSolventWithUff = false;
        int placed = Builder3DOps::buildMolecularCluster(clusterDoc, cOpts);
        QCOMPARE(placed, 4);
        QCOMPARE(clusterDoc.atoms.size(), size_t(15)); // 5 H2O molecules
        QCOMPARE(clusterDoc.atoms.front().fragmentId, 1);
        QCOMPARE(clusterDoc.atoms.back().fragmentId, 5);
    }

    void testQmInputGenerationIsotopesAndConstraints() {
        Mol3DDocument doc = Builder3DOps::makeElementFragment(6, ElementCoordGeometry::Tetrahedral).fragmentDoc;
        // Add a second fragment H2O + isotope 13C + deuterium 2H + dummy Z=0 pseudoatom (must be excluded from export!)
        doc.atoms[0].isotope = 13;
        doc.atoms[0].frozen = true;
        doc.atoms[1].isotope = 2;
        int dummyIdx = doc.addAtom(0, {9.0, 9.0, 9.0}); // Pseudoatom Z=0
        Q_UNUSED(dummyIdx);
        int oIdx = doc.addAtom(8, {3.2, 0.0, 0.0});
        int hA = doc.addAtom(1, {3.8, 0.75, 0.0});
        int hB = doc.addAtom(1, {3.8, -0.75, 0.0});
        doc.atoms[size_t(oIdx)].fragmentId = 2;
        doc.atoms[size_t(hA)].fragmentId = 2;
        doc.atoms[size_t(hB)].fragmentId = 2;
        doc.addBond(oIdx, hA, 1.0);
        doc.addBond(oIdx, hB, 1.0);

        QmJobSpec spec;
        spec.charge = 0;
        spec.multiplicity = 1;
        spec.cpuCores = 8;
        spec.totalMemoryMB = 16000;
        spec.extraKeywords = "Int=UltraFine";
        // Constraint between atom 0 (export idx 0 -> G16 1, ORCA 0) and oIdx (after skipping dummyIdx -> export idx 5 -> G16 6, ORCA 5!)
        QmConstraintSpec cst;
        cst.kind = InternalCoordKind::BondLength;
        cst.atomIndices0Based = {0, oIdx, -1, -1};
        cst.isScan = false;
        spec.constraints.push_back(cst);

        // 1. Gaussian 16 .gjf verification
        spec.engine = QmEngineTarget::Gaussian16;
        std::string gjf = QmIo::generateGaussianInput(doc, spec);
        QVERIFY(gjf.size() >= 2 && gjf.substr(gjf.size() - 2) == "\n\n"); // Mandatory trailing blank line!
        QVERIFY(gjf.find("C(Iso=13,Fragment=1)") != std::string::npos);
        QVERIFY(gjf.find("H(Iso=2,Fragment=1)") != std::string::npos);
        QVERIFY(gjf.find("O(Fragment=2)") != std::string::npos);
        QVERIFY(gjf.find("B 1 6 F\n") != std::string::npos); // 1-based after filtering Z=0!
        QVERIFY(gjf.find("9.00000000") == std::string::npos); // Dummy Z=0 excluded!

        Mol3DDocument roundGjf;
        std::string err;
        QVERIFY2(QmIo::parseGaussianInputText(gjf, roundGjf, &err), err.c_str());
        QCOMPARE(roundGjf.atoms.size(), size_t(8));
        QCOMPARE(roundGjf.atoms[0].isotope, 13);
        QVERIFY(roundGjf.atoms[0].frozen);
        QCOMPARE(roundGjf.atoms[1].isotope, 2);
        QCOMPARE(roundGjf.atoms[5].fragmentId, 2);

        // 2. ORCA 6 .inp verification
        spec.engine = QmEngineTarget::Orca6;
        std::string inp = QmIo::generateOrcaInput(doc, spec);
        QVERIFY(inp.find("%maxcore 1500\n\n") != std::string::npos); // 75% * 16000 / 8 = 1500 MB, NO `end`!
        QVERIFY(inp.find("{ B 0 5 C }") != std::string::npos);       // 0-based ORCA constraint!
        QVERIFY(inp.find("M = 13.0033548") != std::string::npos);
        QVERIFY(inp.find("O(2)") != std::string::npos);

        Mol3DDocument roundInp;
        QVERIFY2(QmIo::parseOrcaInputText(inp, roundInp, &err), err.c_str());
        QCOMPARE(roundInp.atoms.size(), size_t(8));
        QCOMPARE(roundInp.atoms[0].isotope, 13);
        QCOMPARE(roundInp.atoms[1].isotope, 2);
        QCOMPARE(roundInp.atoms[5].fragmentId, 2);

        // 3. Spin / Electron Parity Validator
        Mol3DDocument badSpin = roundGjf;
        badSpin.netCharge = 0; // Even electrons (18 e-)
        badSpin.spinMultiplicity = 2; // Doublet requires odd electrons!
        QVERIFY(!badSpin.validateChargeAndSpin().valid);
    }

    void testGaussianAndOrcaOutputParsers() {
        // 1. Compound Gaussian Opt + Link1 + Freq=HPModes + TD-DFT ECD output
        const std::string gOut = R"(
 Entering Gaussian System, Link 0=g16
 #p B3LYP/def2SVP Opt Freq=HPModes TD(NStates=2)
 Charge =  0 Multiplicity = 1
 Standard orientation:
 ---------------------------------------------------------------------
 Center     Atomic      Atomic             Coordinates (Angstroms)
 Number     Number       Type             X           Y           Z
 ---------------------------------------------------------------------
      1          8           0        0.000000    0.000000    0.120000
      2          1           0        0.000000    0.780000   -0.480000
      3          1           0        0.000000   -0.780000   -0.480000
 ---------------------------------------------------------------------
 SCF Done:  E(RB3LYP) =  -76.381000000     A.U. after    8 cycles
         Item               Value     Threshold  Converged?
 Maximum Force            0.012400     0.000450     NO
 RMS     Force            0.008100     0.000300     NO
 Maximum Displacement     0.025000     0.001800     NO
 RMS     Displacement     0.016000     0.001200     NO
 Standard orientation:
 ---------------------------------------------------------------------
 Center     Atomic      Atomic             Coordinates (Angstroms)
 Number     Number       Type             X           Y           Z
 ---------------------------------------------------------------------
      1          8           0        0.000000    0.000000    0.117300
      2          1           0        0.000000    0.757200   -0.469200
      3          1           0        0.000000   -0.757200   -0.469200
 ---------------------------------------------------------------------
 SCF Done:  E(RB3LYP) =  -76.385500000     A.U. after    6 cycles
         Item               Value     Threshold  Converged?
 Maximum Force            0.000020     0.000450     YES
 RMS     Force            0.000012     0.000300     YES
 Maximum Displacement     0.000110     0.001800     YES
 RMS     Displacement     0.000070     0.001200     YES
 Normal termination of Gaussian 16
 Link1:  Proceeding to internal job step number  2.
 Entering Link 1 = /opt/g16/l1.exe
 Charge =  0 Multiplicity = 1
 Standard orientation:
 ---------------------------------------------------------------------
 Center     Atomic      Atomic             Coordinates (Angstroms)
 Number     Number       Type             X           Y           Z
 ---------------------------------------------------------------------
      1          8           0        0.000000    0.000000    0.117300
      2          1           0        0.000000    0.757200   -0.469200
      3          1           0        0.000000   -0.757200   -0.469200
 ---------------------------------------------------------------------
 SCF Done:  E(RB3LYP) =  -76.385500000     A.U. after    1 cycles
 Dipole moment (field-independent basis, Debye):
    X=              0.0000    Y=              0.0000    Z=             -1.8540  Tot=              1.8540
 Excited State   1:      Singlet-B1     7.4500 eV  166.42 nm  f=0.0520  <S**2>=0.000
 Excited State   2:      Singlet-A1     9.6800 eV  128.08 nm  f=0.1180  <S**2>=0.000
 1/2[<0|r|b>*<b|rxdel|0> + (<0|rxdel|b>*<b|r|0>)*]
 Rotatory Strengths (R) in cgs (10**-40 erg-esu-cm/Gauss)
       state          XX          YY          ZZ     R(velocity)     E-M Angle
         1          0.0000      0.0000    -37.5000    -12.5000         180.00
         2          0.0000      0.0000     25.2000      8.4000           0.00
                           1                  2                  3
                          A1                 A1                 B2
       Frequencies ---   -412.3500          1638.4200          3812.1500
    Reduced masses ---      1.0820             1.0830             1.0450
   Force constants ---      0.1084             1.7120             8.9410
    IR Intensities ---     15.2000            72.4500            48.1000
 Coord Atom Element:
   1     1     8          0.00000            0.00000            0.00000
   2     1     8          0.00000            0.00000            0.07012
   3     1     8          0.06810           -0.07020            0.00000
   4     2     1          0.00000            0.00000            0.00000
   5     2     1          0.42100            0.42800           -0.55600
   6     2     1         -0.54200            0.55800           -0.43100
   7     3     1          0.00000            0.00000            0.00000
   8     3     1         -0.42100           -0.42800           -0.55600
   9     3     1         -0.54200            0.55800            0.43100
)";
        Mol3DDocument gDoc;
        std::string err;
        QVERIFY2(QmIo::parseGaussianOutputText(gOut, gDoc, &err), err.c_str());
        // Link1 Freq step MUST NOT overwrite the 2-step Opt trajectory!
        QCOMPARE(gDoc.trajectory.size(), size_t(2));
        QVERIFY(gDoc.trajectory[0].hasMaxForce);
        QVERIFY(std::abs(gDoc.trajectory[0].maxForceAu - 0.0124) < 1e-6);
        QVERIFY(gDoc.hasDipole && std::abs(gDoc.dipoleDebye.z + 1.854) < 1e-4);
        QCOMPARE(gDoc.normalModes.size(), size_t(3));
        QVERIFY(std::abs(gDoc.normalModes[0].frequencyCm1 + 412.35) < 1e-2); // Imaginary mode preserved!
        QCOMPARE(gDoc.electronicTransitions.size(), size_t(2));
        QVERIFY(gDoc.electronicTransitions[0].hasRotatoryVelocity);
        QVERIFY(std::abs(gDoc.electronicTransitions[0].rotatoryStrengthVelocityCgs + 12.5) < 1e-4);

        // 2. ORCA 6 output with prose + symmetry row in NORMAL MODES, IRC PATH SUMMARY (<= TS), and `0-1A -> 1-1A` TD-DFT!
        const std::string oOut = R"(
                                 *****************
                                 * O   R   C   A *
                                 *****************
 Total Charge           Charge          ....    0
 Multiplicity           Mult            ....    1
---------------------------------
CARTESIAN COORDINATES (ANGSTROEM)
---------------------------------
  O      0.000000    0.000000    0.117300
  H      0.000000    0.757200   -0.469200
  H      0.000000   -0.757200   -0.469200

FINAL SINGLE POINT ENERGY       -76.412345678
Total Dipole Moment    :      0.00000      0.00000     -0.72850

                       IRC PATH SUMMARY
---------------------------------------------------------------
Step        E(Eh)      dE(kcal/mol)  max(|G|)   RMS(G)
  1     -76.43000000      -11.08     0.00120   0.00080
  2     -76.41234568        0.00     0.00002   0.00001 <= TS
  3     -76.44500000      -20.49     0.00090   0.00050

-----------------------
VIBRATIONAL FREQUENCIES
-----------------------
   0:         0.00 cm**-1
   1:         0.00 cm**-1
   2:         0.00 cm**-1
   3:         0.00 cm**-1
   4:         0.00 cm**-1
   5:         0.00 cm**-1
   6:      -520.40 cm**-1 ***imaginary mode***
   7:      1640.10 cm**-1
   8:      3820.50 cm**-1

-----------
IR SPECTRUM
-----------
 Mode   freq       eps      Int      T**2         TX        TY        TZ
----------------------------------------------------------------------------
  7:   1640.10   0.014312   72.30  0.002810  (  0.000000  0.000000 -0.053009)
  8:   3820.50   0.004120   48.50  0.000810  (  0.000000 -0.028460  0.000000)

------------
NORMAL MODES
------------
These modes are the Cartesian displacements weighted by the diagonal matrix
M(i,i)=1/sqrt(m[i]) and normalized to 1.0
Point group: C2v
                  6          7          8
                  B1         A1         B2
      0       0.000000   0.000000   0.000000
      1       0.000000   0.000000   0.070120
      2       0.068100  -0.070200   0.000000
      3       0.000000   0.000000   0.000000
      4       0.421000   0.428000  -0.556000
      5      -0.542000   0.558000  -0.431000
      6       0.000000   0.000000   0.000000
      7      -0.421000  -0.428000  -0.556000
      8      -0.542000   0.558000   0.431000

------------------------------------------------------------------------------------------
         ABSORPTION SPECTRUM VIA TRANSITION ELECTRIC DIPOLE MOMENTS
------------------------------------------------------------------------------------------
     Transition      Energy     Energy  Wavelength fosc(D2)      D2        DX        DY        DZ
                      (eV)      (cm-1)    (nm)                 (au**2)    (au)      (au)      (au)
------------------------------------------------------------------------------------------
  0-1A  ->  1-1B1   7.450000    60088.3   166.42   0.052000000   0.28100   0.53009   0.00000   0.00000
  0-1A  ->  1-3B1   6.800000    54845.7   182.33   spin forbidden
  0-1A  ->  2-1A1   9.680000    78074.5   128.08   0.118000000   0.49200   0.00000   0.00000   0.70143

------------------------------------------------------------------------------------------
                              CD SPECTRUM
------------------------------------------------------------------------------------------
     Transition      Energy     Energy  Wavelength    R         MX        MY        MZ
                      (eV)      (cm-1)    (nm)   (1e40*cgs)    (au)      (au)      (au)
------------------------------------------------------------------------------------------
  0-1A  ->  1-1B1   7.450000    60088.3   166.42  -14.25000    0.12000   0.00000   0.00000
)";
        Mol3DDocument oDoc;
        QVERIFY2(QmIo::parseOrcaOutputText(oOut, oDoc, &err), err.c_str());
        QCOMPARE(oDoc.normalModes.size(), size_t(3));
        QVERIFY(std::abs(oDoc.normalModes[0].frequencyCm1 + 520.40) < 1e-2);
        QVERIFY(std::abs(oDoc.normalModes[1].irIntensity - 72.30) < 1e-2);
        QVERIFY(oDoc.normalModes[1].displacements[1].norm() > 0.5);
        QCOMPARE(oDoc.reactionPathKind, ReactionPathKind::IntrinsicReactionCoord);
        QCOMPARE(oDoc.reactionPath.size(), size_t(3));
        QVERIFY(oDoc.reactionPath[1].isTransitionState);
        QCOMPARE(oDoc.reactionPath[1].reactionCoord, 0.0);
        QCOMPARE(oDoc.electronicTransitions.size(), size_t(3));
        QVERIFY(std::abs(oDoc.electronicTransitions[0].oscillatorStrength - 0.052) < 1e-6);
        QVERIFY(oDoc.electronicTransitions[1].spinForbidden);
        QVERIFY(std::abs(oDoc.electronicTransitions[0].rotatoryStrengthLengthCgs + 14.25) < 1e-4);
    }

    void testWavefunctionConventionsAndKabschStructureFirstAttach() {
        // 1. Parse H2O / STO-3G FCHK (SP shell + Cartesian Force Constants)
        const std::string fchkTxt = makeWaterSto3gFchkText();
        WavefunctionData wfn;
        std::string err;
        QVERIFY2(WavefunctionPluginRegistry::parseGaussianFchkText(fchkTxt, wfn, &err), err.c_str());
        QCOMPARE(wfn.totalBasisFunctions, 7);
        QCOMPARE(wfn.orbitals.size(), size_t(7));
        QVERIFY(std::abs(wfn.quality.electronCountTracePS - 10.0) < 1e-4);
        QVERIFY(wfn.quality.maxOrthonormalityError < 1e-5);
        QVERIFY(wfn.cartesianHessian.valid);

        // Extract reference vibrational frequencies in original frame
        Mol3DDocument refDoc = WavefunctionPluginRegistry::documentFromWavefunction(wfn);
        QCOMPARE(refDoc.normalModes.size(), size_t(3));
        const double refNu0 = refDoc.normalModes[0].frequencyCm1;
        const double refNu2 = refDoc.normalModes[2].frequencyCm1;
        QVERIFY(refNu0 > 800.0 && refNu2 > 2500.0);

        // 2. "Import Structure First, Then Attach Wavefunction":
        // Create an XYZ structure rotated by an arbitrary proper SO(3) rotation + translation AND swap H1/H2 order!
        Mat3d rot = Quatd::fromAxisAngle(Vec3d{0.37, -0.82, 0.44}.normalized(), 1.2345).toMatrix();
        QVERIFY(std::abs(rot.determinant() - 1.0) < 1e-12);
        Vec3d shift{4.25, -2.75, 1.60};

        Mol3DDocument xyzFirstDoc;
        // Permuted atom order: H2, O, H1!
        xyzFirstDoc.addAtom(1, rot * (wfn.nuclearCoordsBohr[2] * kBohrToAngstrom) + shift);
        xyzFirstDoc.addAtom(8, rot * (wfn.nuclearCoordsBohr[0] * kBohrToAngstrom) + shift);
        xyzFirstDoc.addAtom(1, rot * (wfn.nuclearCoordsBohr[1] * kBohrToAngstrom) + shift);
        xyzFirstDoc.perceiveBondsFromDistances();

        WavefunctionData wfnAttach = wfn;
        auto attachRep = WavefunctionAlignment::analyzeAttachment(xyzFirstDoc, wfnAttach);
        QCOMPARE(attachRep.decision, AttachmentDecision::AutoAttachedExact);
        QVERIFY(attachRep.reorderedByGraphIsomorphism);
        QVERIFY(attachRep.alignment.rmsd < 1e-5);
        QVERIFY(std::abs(attachRep.alignment.rotation.determinant() - 1.0) < 1e-12);

        QVERIFY(WavefunctionAlignment::commitAttachment(xyzFirstDoc, wfnAttach, attachRep, false));
        QVERIFY(xyzFirstDoc.cartesianHessian.valid);
        QCOMPARE(xyzFirstDoc.normalModes.size(), size_t(3));
        // Congruently transformed Hessian R * H * R^T MUST yield identical vibrational frequencies!
        QVERIFY(std::abs(xyzFirstDoc.normalModes[0].frequencyCm1 - refNu0) < 0.02);
        QVERIFY(std::abs(xyzFirstDoc.normalModes[2].frequencyCm1 - refNu2) < 0.02);

        // 3. ORCA 6 JSON P-shell [Pz, Px, Py] -> canonical [Px, Py, Pz] permutation test!
        // Single Carbon atom at origin with 1 P shell (alpha=1.0, d=1.0): native ORCA MO = [1.0, 0.0, 0.0] (pure Pz!)
        const std::string orcaJson = R"({
            "Molecule": {
                "Charge": 0, "Multiplicity": 1, "HFTyp": "RHF", "CoordinateUnits": "Bohr",
                "Atoms": [{
                    "ElementLabel": "C", "ElementNumber": 6, "NuclearCharge": 6.0, "Coords": [0.0, 0.0, 0.0],
                    "Basis": [{"Shell": "p", "Exponents": [1.0], "Coefficients": [1.0]}]
                }],
                "MolecularOrbitals": {
                    "EnergyUnit": "Eh",
                    "MOs": [{"OrbitalEnergy": -0.5, "Occupancy": 2.0, "OrbitalSymmetry": "A", "MOCoefficients": [1.0, 0.0, 0.0]}]
                }
            }
        })";
        WavefunctionData jWfn;
        QVERIFY2(WavefunctionPluginRegistry::parseOrcaJsonBytes(orcaJson, jWfn, &err), err.c_str());
        QCOMPARE(jWfn.totalBasisFunctions, 3);
        // After permuting [Pz, Px, Py] -> [Px, Py, Pz], canonical coefficients MUST be [0, 0, 1] (pure Pz)!
        QCOMPARE(jWfn.orbitals[0].coefficients[0], 0.0);
        QCOMPARE(jWfn.orbitals[0].coefficients[1], 0.0);
        QCOMPARE(jWfn.orbitals[0].coefficients[2], 1.0);

        // 4. ORCA `orca_2mkl` Molden pure 7F high-|m| (m = +/-3) sign flip & radial scale verification!
        const std::string orcaMolden = R"([Molden Format]
[Title]
 Molden file created by orca_2mkl
[Atoms] AU
C   1   6   0.000000   0.000000   0.000000
[5D7F]
[9G]
[GTO]
  1 0
 f   1 1.00
   1.0000000000   0.8511380527
 g   1 1.00
   1.0000000000   0.4914048701

[MO]
 Sym= A
 Ene= -0.4000
 Spin= Alpha
 Occup= 2.0
   1   0.0000000000
   2   0.0000000000
   3   0.0000000000
   4   0.0000000000
   5   0.0000000000
   6   1.0000000000
   7   0.0000000000
   8   0.0000000000
   9   0.0000000000
  10   0.0000000000
  11   0.0000000000
  12   0.0000000000
  13   0.0000000000
  14   0.0000000000
  15   0.0000000000
  16   0.0000000000
)";
        // Note: N_{111}(1.0) = (2/pi)^(3/4) * 2^3 = 8 * (2/pi)^(3/4) ... wait: radialNormalizerKL(3, 1.0) = (2/pi)^(3/4) * 8 = 5.7016438;
        // pure 7F self-overlap S_ii == 1 when radialCoeff = K_3(1.0)! Let's check that m=+3 (AO 6 -> idx 5) sign was flipped to -1.0!
        WavefunctionData mWfn;
        QVERIFY2(WavefunctionPluginRegistry::parseMoldenText(orcaMolden, mWfn, &err), err.c_str());
        QCOMPARE(mWfn.totalBasisFunctions, 16); // 7F + 9G = 16
        QCOMPARE(mWfn.orbitals[0].coefficients[5], -1.0); // Pure 7F m=+3 sign flipped!
        // And G-shell radialCoeff = c1 * sqrt(3.0)!
        QVERIFY(std::abs(mWfn.shells[1].radialCoeffs[0] - 0.4914048701 * std::sqrt(3.0)) < 1e-9);
    }

    void testIsotopeHessianLinearEckartAndMultiwfnSpectraGolden() {
        // 1. H2O -> D2O isotopic frequency scaling from analytical FCHK Hessian
        WavefunctionData wfn;
        QVERIFY(WavefunctionPluginRegistry::parseGaussianFchkText(makeWaterSto3gFchkText(), wfn));
        Mol3DDocument h2o = WavefunctionPluginRegistry::documentFromWavefunction(wfn);
        QCOMPARE(h2o.normalModes.size(), size_t(3));
        const double nuStretchH = h2o.normalModes[2].frequencyCm1;

        // Switch both Hydrogens to Deuterium (2H, isotope = 2) -> recompute frequencies in < 1 ms!
        h2o.atoms[1].isotope = 2;
        h2o.atoms[2].isotope = 2;
        QVERIFY(SpectroscopyAndHessian::recomputeVibrationsFromHessian(h2o));
        QCOMPARE(h2o.normalModes.size(), size_t(3));
        const double ratio = h2o.normalModes[2].frequencyCm1 / nuStretchH;
        // Theoretical O-D / O-H harmonic ratio = sqrt((1/m_D + 1/m_O)/(1/m_H + 1/m_O)) ~ 0.7276!
        QVERIFY2(ratio > 0.715 && ratio < 0.740, qPrintable(QStringLiteral("Unexpected D2O/H2O ratio: %1").arg(ratio)));

        // 2. Linear Triatomic CO2 Eckart Projection Rank = 5 -> MUST yield 3N - 5 = 4 vibrational modes!
        Mol3DDocument co2;
        co2.addAtom(6, {0.0, 0.0, 0.0});
        co2.addAtom(8, {0.0, 0.0, 1.16});
        co2.addAtom(8, {0.0, 0.0, -1.16});
        co2.cartesianHessian.valid = true;
        co2.cartesianHessian.equilibriumCoordsBohr = {
            {0.0, 0.0, 0.0}, {0.0, 0.0, 1.16 * kAngstromToBohr}, {0.0, 0.0, -1.16 * kAngstromToBohr}
        };
        co2.cartesianHessian.hessianMatrixEhBohr2.assign(81, 0.0);
        auto add1DSpringZ = [&](int a, int b, double kz, double kBendXY) {
            for (int xy = 0; xy < 2; ++xy) {
                co2.cartesianHessian.hessianMatrixEhBohr2[size_t((3 * a + xy) * 9 + (3 * a + xy))] += kBendXY;
                co2.cartesianHessian.hessianMatrixEhBohr2[size_t((3 * b + xy) * 9 + (3 * b + xy))] += kBendXY;
                co2.cartesianHessian.hessianMatrixEhBohr2[size_t((3 * a + xy) * 9 + (3 * b + xy))] -= kBendXY;
                co2.cartesianHessian.hessianMatrixEhBohr2[size_t((3 * b + xy) * 9 + (3 * a + xy))] -= kBendXY;
            }
            co2.cartesianHessian.hessianMatrixEhBohr2[size_t((3 * a + 2) * 9 + (3 * a + 2))] += kz;
            co2.cartesianHessian.hessianMatrixEhBohr2[size_t((3 * b + 2) * 9 + (3 * b + 2))] += kz;
            co2.cartesianHessian.hessianMatrixEhBohr2[size_t((3 * a + 2) * 9 + (3 * b + 2))] -= kz;
            co2.cartesianHessian.hessianMatrixEhBohr2[size_t((3 * b + 2) * 9 + (3 * a + 2))] -= kz;
        };
        add1DSpringZ(0, 1, 1.02, 0.055);
        add1DSpringZ(0, 2, 1.02, 0.055);
        add1DSpringZ(1, 2, 0.08, -0.0275); // Restoring degenerate bend
        QVERIFY(SpectroscopyAndHessian::recomputeVibrationsFromHessian(co2));
        QCOMPARE(co2.normalModes.size(), size_t(4)); // 3*3 - 5 = 4 modes for linear CO2!

        // 3. Manual Imaginary-Mode Displacement exact max-atom amplitude check (`alpha = +0.300000 A`)
        const auto initPos = h2o.snapshotPositions();
        QVERIFY(SpectroscopyAndHessian::applyNormalModeDisplacement(h2o, initPos, 0, 0.30));
        double maxDisp = 0.0;
        for (size_t i = 0; i < h2o.atoms.size(); ++i) {
            maxDisp = std::max(maxDisp, (h2o.atoms[i].pos - initPos[i]).norm());
        }
        QVERIFY(std::abs(maxDisp - 0.30) < 1e-9);

        // 4. Multiwfn / SpecDis UV-Vis & ECD Golden Numerical Verification
        // E_k = 4.0 eV, f = 0.1, R = -10.0, Delta_{1/e} = 0.16 eV => FWHM = 2*sqrt(ln 2)*0.16 = 0.2664174762 eV
        ElectronicTransition3D tr;
        tr.stateNumber = 1;
        tr.label = "S1";
        tr.excitationEnergyEv = 4.0;
        tr.wavelengthNm = 1239.841984 / 4.0;
        tr.oscillatorStrength = 0.1;
        tr.rotatoryStrengthVelocityCgs = -10.0;
        tr.hasRotatoryVelocity = true;

        const double fwhmGolden = 2.0 * std::sqrt(std::log(2.0)) * 0.16;
        ElectronicSpectrumOptions uvOpts;
        uvOpts.ecdMode = false;
        uvOpts.lineshape = BroadeningLineshape::Gaussian;
        uvOpts.fwhmEv = fwhmGolden;
        uvOpts.xUnit = SpectrumDomainUnit::EnergyEv;
        uvOpts.minEv = 4.0;
        uvOpts.maxEv = 4.0; // Sample right at E = 4.0 eV peak!
        uvOpts.gridPoints = 100;
        uvOpts.specDisRoundedUvPrefactor = true;
        auto uvCurve = SpectroscopyAndHessian::simulateElectronicSpectrum({tr}, uvOpts);
        QVERIFY(!uvCurve.yValues.empty());
        QVERIFY2(std::abs(uvCurve.yValues.front() - 10120.15065) < 0.05,
                 qPrintable(QStringLiteral("UV-Vis golden peak mismatch: %1").arg(uvCurve.yValues.front(), 0, 'f', 5)));

        ElectronicSpectrumOptions ecdOpts = uvOpts;
        ecdOpts.ecdMode = true;
        auto ecdCurve = SpectroscopyAndHessian::simulateElectronicSpectrum({tr}, ecdOpts);
        QVERIFY(!ecdCurve.yValues.empty());
        QVERIFY2(std::abs(ecdCurve.yValues.front() - (-6.14317926)) < 1e-4,
                 qPrintable(QStringLiteral("ECD golden peak mismatch: %1").arg(ecdCurve.yValues.front(), 0, 'f', 8)));

        ecdOpts.invertEnantiomerEcd = true;
        auto ecdFlip = SpectroscopyAndHessian::simulateElectronicSpectrum({tr}, ecdOpts);
        QVERIFY(std::abs(ecdFlip.yValues.front() - (+6.14317926)) < 1e-4);
    }

    void testPhysicalHardwareGpuAdapter() {
        auto& gpuSvc = VulkanOrbitalCompute::instance();
        QVERIFY2(gpuSvc.isAvailable(), "VulkanOrbitalCompute MUST be available!");
        if (!gpuSvc.isPhysicalHardwareGpu() && qEnvironmentVariableIntValue("JCHEMDRAFT_ALLOW_SOFTWARE_VULKAN") == 1) {
            QSKIP("Physical Metal/Vulkan adapter is sandboxed in this environment; software Vulkan tested in next slot.");
        }
        QVERIFY2(gpuSvc.isPhysicalHardwareGpu(),
                 qPrintable(QStringLiteral("Expected physical hardware GPU adapter, got: %1")
                                .arg(QString::fromStdString(gpuSvc.adapterName()))));
    }

    void testRealVulkanGpuOrbitalComputeAndOffscreenRender() {
        auto& gpuSvc = VulkanOrbitalCompute::instance();
        QVERIFY2(gpuSvc.isAvailable(), "VulkanOrbitalCompute MUST be available on Vulkan 1.2!");

        WavefunctionData wfn;
        QVERIFY(WavefunctionPluginRegistry::parseGaussianFchkText(makeWaterSto3gFchkText(), wfn));
        Mol3DDocument doc = WavefunctionPluginRegistry::documentFromWavefunction(wfn);
        auto rep = WavefunctionAlignment::analyzeAttachment(doc, wfn);
        QVERIFY(WavefunctionAlignment::commitAttachment(doc, wfn, rep, false));

        const int homo = wfn.findHomoIndex();
        QCOMPARE(homo, 4);

        // Non-cubic, non-multiple-of-8 grid (97 x 83 x 71 = 571,621 voxels) testing boundary threads & barriers!
        VolumetricGrid3D gpuGrid = OrbitalCpuEvaluator::makeAlignedSamplingGrid(wfn);
        gpuGrid.nx = 97;
        gpuGrid.ny = 83;
        gpuGrid.nz = 71;
        VolumetricGrid3D cpuGrid = gpuGrid;

        ComputeTelemetry telem{};
        QVERIFY(gpuSvc.evaluateMolecularOrbitalGpu(wfn, homo, gpuGrid, &telem));
        QVERIFY(telem.completedDispatches >= 1);
        QVERIFY2(telem.sentinelOverwritten, "GPU SSBO sentinel -1.234567e9f was not overwritten — fake GPU dispatch detected!");
        QCOMPARE(telem.processedVoxels, uint64_t(97ULL * 83ULL * 71ULL));

        QVERIFY(OrbitalCpuEvaluator::evaluateMolecularOrbital(wfn, homo, cpuGrid));
        double maxMoDiff = 0.0;
        for (size_t i = 0; i < gpuGrid.values.size(); ++i) {
            maxMoDiff = std::max(maxMoDiff, std::abs(double(gpuGrid.values[i]) - double(cpuGrid.values[i])));
        }
        QVERIFY2(maxMoDiff < 1.0e-4, qPrintable(QStringLiteral("GPU vs CPU MO max diff too large: %1").arg(maxMoDiff)));

        // Mode 1: GPU Electron Density vs CPU Electron Density
        VolumetricGrid3D gpuRho = OrbitalCpuEvaluator::makeAlignedSamplingGrid(wfn);
        VolumetricGrid3D cpuRho = gpuRho;
        ComputeTelemetry rhoTelem{};
        QVERIFY(gpuSvc.evaluateElectronDensityGpu(wfn, false, gpuRho, &rhoTelem));
        QVERIFY(rhoTelem.sentinelOverwritten);
        QVERIFY(OrbitalCpuEvaluator::evaluateElectronDensity(wfn, false, cpuRho));
        double maxRhoRelDiff = 0.0;
        double maxValenceRhoDiff = 0.0;
        for (size_t i = 0; i < gpuRho.values.size(); ++i) {
            double gVal = double(gpuRho.values[i]);
            double cVal = double(cpuRho.values[i]);
            double absD = std::abs(gVal - cVal);
            maxRhoRelDiff = std::max(maxRhoRelDiff, absD / std::max(1.0, std::abs(cVal)));
            if (std::abs(cVal) <= 2.0) maxValenceRhoDiff = std::max(maxValenceRhoDiff, absD);
        }
        QVERIFY2(maxRhoRelDiff < 2.0e-5 && maxValenceRhoDiff < 2.0e-5,
                 qPrintable(QStringLiteral("GPU vs CPU Density diff too large: rel=%1, valenceAbs=%2")
                                .arg(maxRhoRelDiff).arg(maxValenceRhoDiff)));

        // Extract dual-phase HOMO mesh + Mode 2 GPU Coulomb ESP on density surface + VulkanOffscreen3D render!
        IsosurfaceMesh3D homoMesh = MarchingCubes3D::extractIsosurface(
            gpuGrid, 0.05f, true,
            {0.13f, 0.46f, 0.89f, 0.78f},
            {0.87f, 0.21f, 0.18f, 0.78f},
            &wfn.attachment);
        QVERIFY(homoMesh.triangleCount() > 100);
        QVERIFY(!homoMesh.positiveVertices.empty() && !homoMesh.negativeVertices.empty());

        IsosurfaceMesh3D rhoMesh = MarchingCubes3D::extractIsosurface(
            gpuRho, 0.02f, false, {0.9f, 0.9f, 0.9f, 0.85f}, {0, 0, 0, 0}, &wfn.attachment);
        std::vector<float> gpuEsp;
        ComputeTelemetry espTelem{};
        QVERIFY(gpuSvc.evaluateWavefunctionCoulombEspGpu(wfn, gpuRho, rhoMesh.positiveVertices, gpuEsp, &espTelem));
        QVERIFY(espTelem.sentinelOverwritten);
        auto cpuEsp = OrbitalCpuEvaluator::evaluateWavefunctionCoulombEspAtVertices(wfn, cpuRho, rhoMesh.positiveVertices);
        QCOMPARE(gpuEsp.size(), cpuEsp.size());
        double maxEspDiff = 0.0;
        for (size_t i = 0; i < gpuEsp.size(); ++i) {
            maxEspDiff = std::max(maxEspDiff, std::abs(double(gpuEsp[i]) - double(cpuEsp[i])));
        }
        QVERIFY2(maxEspDiff < 5.0e-4, qPrintable(QStringLiteral("GPU vs CPU Coulomb ESP diff: %1").arg(maxEspDiff)));

        // Offscreen Hardware Vulkan 3D Render test (spheres + cylinders + translucent dual-phase HOMO lobes!)
        Mol3DCameraState cam;
        cam.fitToDocument(doc);
        Mol3DBuildOptions bOpts;
        bOpts.showDipoleVector = true;
        Mol3DRenderBatch batch;
        const QSize imgSz(640, 480);
        Mol3DSceneBatchBuilder::buildSceneBatch(doc, &homoMesh, cam, imgSz, bOpts, true, batch);

        OffscreenRender3DTelemetry rTelem{};
        QImage img = VulkanOffscreen3D::renderBatchToImage(batch, imgSz, &rTelem);
        QVERIFY(!img.isNull());
        QVERIFY2(rTelem.renderedOnVulkanGpu, "VulkanOffscreen3D did not render on hardware Vulkan pipeline!");
        int nonTrans = 0, bluePixels = 0, redPixels = 0;
        for (int y = 0; y < img.height(); ++y) {
            for (int x = 0; x < img.width(); ++x) {
                QColor c = img.pixelColor(x, y);
                if (c.alpha() > 15) {
                    ++nonTrans;
                    if (c.blue() > c.red() + 45) ++bluePixels;
                    if (c.red() > c.blue() + 45) ++redPixels;
                }
            }
        }
        QVERIFY2(nonTrans > 4000, qPrintable(QStringLiteral("Too few rendered 3D pixels: %1").arg(nonTrans)));
        QVERIFY2(bluePixels > 200 && redPixels > 200,
                 qPrintable(QStringLiteral("Expected both +blue (%1) and -red (%2) orbital lobes!").arg(bluePixels).arg(redPixels)));
    }

    void testEnglishUiZeroUntranslatedStrings() {
        const auto savedPref = i18n::preference();
        i18n::setPreference(i18n::LanguagePreference::English);

        ui3d::Mol3DWorkbenchWindow wb(nullptr, true);
        int u1 = i18n::inspectUi(&wb, true);
        int uFloating = 0;
        for (QDialog* dlg : wb.floatingToolWindows()) {
            uFloating += i18n::inspectUi(dlg, true);
        }
        ui3d::QmInputDialog qm(wb.document(), {0, 1}, QmEngineTarget::Gaussian16);
        int u2 = i18n::inspectUi(&qm, true);
        Mol3DDocument doc = wb.document();
        ui3d::AnalysisPlotsDialog plots(&doc);
        int u3 = i18n::inspectUi(&plots, true);
        ui3d::Mol3DColorPrefsWidget colorPrefs;
        int u4 = i18n::inspectUi(&colorPrefs, true);

        i18n::setPreference(savedPref);
        QCOMPARE(u1, 0);
        QCOMPARE(uFloating, 0);
        QCOMPARE(u2, 0);
        QCOMPARE(u3, 0);
        QCOMPARE(u4, 0);
    }

    void testAnalyticalAndDiffuseAnionEsp() {
        // 1. Exact Analytical Boys-Integral H2O STO-3G Coulomb ESP vs Coarse 64^3 Refined GPU/CPU ESP
        {
            WavefunctionData wfn;
            QVERIFY(WavefunctionPluginRegistry::parseGaussianFchkText(makeWaterSto3gFchkText(), wfn));
            Mol3DDocument doc = WavefunctionPluginRegistry::documentFromWavefunction(wfn);
            auto rep = WavefunctionAlignment::analyzeAttachment(doc, wfn);
            QVERIFY(WavefunctionAlignment::commitAttachment(doc, wfn, rep, false));

            auto boysF = [](int m, double T) -> double {
                if (T < 1e-8) return 1.0 / double(2 * m + 1) - T / double(2 * m + 3);
                double sqT = std::sqrt(T);
                double f0 = 0.5 * std::sqrt(kPiD / T) * std::erf(sqT);
                if (m == 0) return f0;
                double eT = std::exp(-T);
                double f1 = (f0 - eT) / (2.0 * T);
                if (m == 1) return f1;
                return (3.0 * f1 - eT) / (2.0 * T);
            };
            struct PrimAO {
                int aoIdx;
                Vec3d A;
                double alpha;
                double coeff;
                int ax[3];
            };
            std::vector<PrimAO> prims;
            for (const auto& sh : wfn.shells) {
                if (sh.angularMomentum == 0) {
                    for (size_t k = 0; k < sh.exponents.size(); ++k) {
                        prims.push_back({sh.firstBasisIndex, sh.centerBohr, sh.exponents[k], sh.radialCoeffs[k], {0, 0, 0}});
                    }
                } else if (sh.angularMomentum == 1) {
                    for (int c = 0; c < 3; ++c) {
                        for (size_t k = 0; k < sh.exponents.size(); ++k) {
                            PrimAO p{sh.firstBasisIndex + c, sh.centerBohr, sh.exponents[k], sh.radialCoeffs[k], {0, 0, 0}};
                            p.ax[c] = 1;
                            prims.push_back(p);
                        }
                    }
                }
            }
            const int nb = wfn.totalBasisFunctions;
            std::vector<double> P(size_t(nb * nb), 0.0);
            for (const auto& mo : wfn.orbitals) {
                if (mo.occupancy <= 1e-8) continue;
                for (int mu = 0; mu < nb; ++mu)
                    for (int nu = 0; nu < nb; ++nu)
                        P[size_t(mu * nb + nu)] += mo.occupancy * mo.coefficients[size_t(mu)] * mo.coefficients[size_t(nu)];
            }
            const Vec3d probeBohr{0.0, 0.0, 2.9301};
            double vNuc = 0.0;
            for (size_t a = 0; a < wfn.atomicNumbers.size(); ++a) {
                vNuc += double(wfn.atomicNumbers[a]) / (probeBohr - wfn.nuclearCoordsBohr[a]).norm();
            }
            double vElec = 0.0;
            for (const auto& p1 : prims) {
                for (const auto& p2 : prims) {
                    double pDens = P[size_t(p1.aoIdx * nb + p2.aoIdx)];
                    if (std::abs(pDens) < 1e-15) continue;
                    double p = p1.alpha + p2.alpha;
                    double mu = (p1.alpha * p2.alpha) / p;
                    Vec3d AB = p1.A - p2.A;
                    double K = std::exp(-mu * AB.normSq());
                    Vec3d Pcen = (p1.A * p1.alpha + p2.A * p2.alpha) / p;
                    Vec3d PA = Pcen - p1.A;
                    Vec3d PB = Pcen - p2.A;
                    Vec3d PC = Pcen - probeBohr;
                    double T = p * PC.normSq();
                    double Ex[3]{}, Ey[3]{}, Ez[3]{};
                    auto fillE = [&](int i, int j, double pa, double pb, double E[3]) {
                        if (i == 0 && j == 0) { E[0] = 1.0; }
                        else if (i == 1 && j == 0) { E[0] = pa; E[1] = 1.0 / (2.0 * p); }
                        else if (i == 0 && j == 1) { E[0] = pb; E[1] = 1.0 / (2.0 * p); }
                        else { E[0] = pa * pb + 1.0 / (2.0 * p); E[1] = (pa + pb) / (2.0 * p); E[2] = 1.0 / (4.0 * p * p); }
                    };
                    fillE(p1.ax[0], p2.ax[0], PA.x, PB.x, Ex);
                    fillE(p1.ax[1], p2.ax[1], PA.y, PB.y, Ey);
                    fillE(p1.ax[2], p2.ax[2], PA.z, PB.z, Ez);
                    auto Rfn = [&](int t, int u, int v) -> double {
                        int tot = t + u + v;
                        if (tot == 0) return (2.0 * kPiD / p) * boysF(0, T);
                        if (tot == 1) {
                            double pc = (t == 1) ? PC.x : ((u == 1) ? PC.y : PC.z);
                            return (2.0 * kPiD / p) * (-2.0 * p * pc) * boysF(1, T);
                        }
                        if (t == 2 || u == 2 || v == 2) {
                            double pc = (t == 2) ? PC.x : ((u == 2) ? PC.y : PC.z);
                            return (2.0 * kPiD / p) * (4.0 * p * p * pc * pc * boysF(2, T) - 2.0 * p * boysF(1, T));
                        }
                        double pc1 = (t == 1) ? PC.x : PC.y;
                        double pc2 = (v == 1) ? PC.z : PC.y;
                        return (2.0 * kPiD / p) * (4.0 * p * p * pc1 * pc2 * boysF(2, T));
                    };
                    double primInt = 0.0;
                    for (int t = 0; t <= p1.ax[0] + p2.ax[0]; ++t)
                        for (int u = 0; u <= p1.ax[1] + p2.ax[1]; ++u)
                            for (int v = 0; v <= p1.ax[2] + p2.ax[2]; ++v)
                                primInt += Ex[t] * Ey[u] * Ez[v] * Rfn(t, u, v);
                    vElec += pDens * p1.coeff * p2.coeff * K * primInt;
                }
            }
            const double exactEsp = vNuc - vElec;
            QVERIFY2(exactEsp < -0.040 && exactEsp > -0.080,
                     qPrintable(QStringLiteral("Unexpected exact Boys ESP on H2O lone pair: %1").arg(exactEsp, 0, 'f', 6)));

            GridBuildOptions coarseOpts;
            coarseOpts.targetAxisPoints = 64;
            coarseOpts.paddingBohr = 5.2;
            VolumetricGrid3D rho64 = OrbitalCpuEvaluator::makeAlignedSamplingGrid(wfn, coarseOpts);
            QVERIFY(OrbitalCpuEvaluator::evaluateElectronDensity(wfn, false, rho64));

            float rEq = 0.0f;
            double integratedElec = 0.0;
            std::vector<OrbitalCpuEvaluator::EspChargeSampleBohr> cloud;
            QVERIFY(OrbitalCpuEvaluator::buildRefinedEspChargeCloudBohr(wfn, rho64, cloud, &rEq, &integratedElec));
            QVERIFY2(std::abs(integratedElec - 10.0) < 0.04,
                     qPrintable(QStringLiteral("64^3 refined ESP integrated electrons=%1 (expected 10.0)").arg(integratedElec, 0, 'f', 5)));

            SurfaceVertex3D probeVtx{};
            Vec3d probeAng = probeBohr * kBohrToAngstrom;
            probeVtx.posAngstrom = {float(probeAng.x), float(probeAng.y), float(probeAng.z)};
            auto cpuEspVec = OrbitalCpuEvaluator::evaluateWavefunctionCoulombEspAtVertices(wfn, rho64, {probeVtx});
            QCOMPARE(cpuEspVec.size(), size_t(1));
            QVERIFY2(cpuEspVec[0] < -0.035f && std::abs(double(cpuEspVec[0]) - exactEsp) < 0.0045,
                     qPrintable(QStringLiteral("Coarse 64^3 CPU ESP=%1 vs exact Boys=%2")
                                    .arg(cpuEspVec[0], 0, 'f', 6).arg(exactEsp, 0, 'f', 6)));
            if (VulkanOrbitalCompute::instance().isAvailable()) {
                std::vector<float> gpuEspVec;
                QVERIFY(VulkanOrbitalCompute::instance().evaluateWavefunctionCoulombEspGpu(wfn, rho64, {probeVtx}, gpuEspVec));
                QCOMPARE(gpuEspVec.size(), size_t(1));
                QVERIFY(std::abs(double(gpuEspVec[0]) - double(cpuEspVec[0])) < 2.0e-4);
            }
        }

        // 2. Diffuse Anion Benchmark: Hydride H- (1 normalized S primitive, alpha = 0.0186 Bohr^-2, 2.0 e)
        // Analytical potential at rho = 0.002 surface (r = 2.610415 Bohr): V(r) = 1/r - 2*erf(sqrt(2*alpha)*r)/r = -0.018040 a.u.
        {
            const double alpha = 0.0186;
            const double rProbeBohr = 2.610415;
            const double exactHydrideEsp = (1.0 - 2.0 * std::erf(std::sqrt(2.0 * alpha) * rProbeBohr)) / rProbeBohr;
            QVERIFY(std::abs(exactHydrideEsp - (-0.018040)) < 1.0e-4);

            WavefunctionData hMinus;
            hMinus.charge = -1;
            hMinus.multiplicity = 1;
            hMinus.atomicNumbers = {1};
            hMinus.effectiveNuclearCharges = {1.0};
            hMinus.nuclearCoordsBohr = {{0.0, 0.0, 0.0}};
            hMinus.totalBasisFunctions = 1;

            CanonicalShell sh;
            sh.atomIndex = 0;
            sh.angularMomentum = 0;
            sh.isPureSpherical = false;
            sh.centerBohr = {0.0, 0.0, 0.0};
            sh.exponents = {alpha};
            sh.radialCoeffs = {BasisConventions::radialNormalizerKL(0, alpha)};
            sh.firstBasisIndex = 0;
            sh.basisCount = 1;
            sh.baseCutoffBohr = BasisConventions::computeShellCutoffBohr(0, sh.exponents, sh.radialCoeffs, 1.0, 1e-8);
            hMinus.shells.push_back(sh);

            MolecularOrbital mo;
            mo.index1Based = 1;
            mo.occupancy = 2.0;
            mo.energyHartree = -0.03;
            mo.coefficients = {1.0};
            hMinus.orbitals.push_back(mo);
            hMinus.attachment.attached = true;

            SurfaceVertex3D vtx{};
            vtx.posAngstrom = {float(rProbeBohr * kBohrToAngstrom), 0.0f, 0.0f};

            for (int presetPts : {64, 88, 116}) {
                GridBuildOptions gOpts;
                gOpts.targetAxisPoints = presetPts;
                gOpts.paddingBohr = 5.2;
                VolumetricGrid3D dispGrid = OrbitalCpuEvaluator::makeAlignedSamplingGrid(hMinus, gOpts);
                QVERIFY(OrbitalCpuEvaluator::evaluateElectronDensity(hMinus, false, dispGrid));

                double elecSum = 0.0;
                std::vector<OrbitalCpuEvaluator::EspChargeSampleBohr> cloud;
                QVERIFY2(OrbitalCpuEvaluator::buildRefinedEspChargeCloudBohr(hMinus, dispGrid, cloud, nullptr, &elecSum),
                         qPrintable(QStringLiteral("Diffuse H- ESP charge cloud did not converge at %1^3").arg(presetPts)));
                QVERIFY2(std::abs(elecSum - 2.0) < 0.025,
                         qPrintable(QStringLiteral("Diffuse H- integrated electrons=%1 at %2^3 (expected 2.00)")
                                        .arg(elecSum, 0, 'f', 5).arg(presetPts)));

                auto cpuEsp = OrbitalCpuEvaluator::evaluateWavefunctionCoulombEspAtVertices(hMinus, dispGrid, {vtx});
                QCOMPARE(cpuEsp.size(), size_t(1));
                QVERIFY2(cpuEsp[0] < -0.014f && std::abs(double(cpuEsp[0]) - exactHydrideEsp) < 0.0035,
                         qPrintable(QStringLiteral("Diffuse H- CPU ESP=%1 vs exact=%2 at %3^3")
                                        .arg(cpuEsp[0], 0, 'f', 6).arg(exactHydrideEsp, 0, 'f', 6).arg(presetPts)));

                if (VulkanOrbitalCompute::instance().isAvailable()) {
                    std::vector<float> gpuEsp;
                    QVERIFY(VulkanOrbitalCompute::instance().evaluateWavefunctionCoulombEspGpu(hMinus, dispGrid, {vtx}, gpuEsp));
                    QCOMPARE(gpuEsp.size(), size_t(1));
                    QVERIFY(std::abs(double(gpuEsp[0]) - double(cpuEsp[0])) < 2.5e-4);
                }
            }
        }
    }

    void testChemicalValenceAndBuilderInvariants() {
        // 1. CH3Br (5 atoms), Cl- (1 atom), Organometallic C-Zn-C -> C2H6Zn (9 atoms), Aromatic Thiophene C4H4S (9 atoms)
        QVERIFY(isTransitionOrInnerMetal3D(26));
        QVERIFY(!isTransitionOrInnerMetal3D(35));
        QVERIFY(!isTransitionOrInnerMetal3D(53));
        QVERIFY(!isTransitionOrInnerMetal3D(50));
        QVERIFY(!isTransitionOrInnerMetal3D(82));

        {
            ChemGraph gBr;
            uint32_t cId = gBr.addAtom({0.0f, 0.0f}, 6);
            uint32_t brId = gBr.addAtom({28.0f, 0.0f}, 35);
            gBr.addBond(cId, brId, BondOrder::Single);
            auto resBr = Builder2DTo3D::convertFrom2D(gBr);
            QVERIFY(resBr.success);
            QCOMPARE(resBr.document.atoms.size(), size_t(5));
            QCOMPARE(QString::fromStdString(resBr.document.molecularFormula()), QStringLiteral("CH3Br"));

            ChemGraph gClMinus;
            uint32_t clId = gClMinus.addAtom({0.0f, 0.0f}, 17);
            gClMinus.findAtomMutable(clId)->charge = -1;
            auto resCl = Builder2DTo3D::convertFrom2D(gClMinus);
            QVERIFY(resCl.success);
            QCOMPARE(resCl.document.atoms.size(), size_t(1));
            QCOMPARE(resCl.document.netCharge, -1);

            // Dimethylzinc C-Zn-C with explicit covalent single bonds -> C2H6Zn (3 Hs on each C, NOT 4!)
            ChemGraph gZn;
            uint32_t c1 = gZn.addAtom({-20.0f, 0.0f}, 6);
            uint32_t zn = gZn.addAtom({0.0f, 0.0f}, 30);
            uint32_t c2 = gZn.addAtom({20.0f, 0.0f}, 6);
            gZn.addBond(c1, zn, BondOrder::Single);
            gZn.addBond(zn, c2, BondOrder::Single);
            auto resZn = Builder2DTo3D::convertFrom2D(gZn);
            QVERIFY2(resZn.success, resZn.errorMessage.c_str());
            QCOMPARE(resZn.document.atoms.size(), size_t(9));
            QCOMPARE(QString::fromStdString(resZn.document.molecularFormula()), QStringLiteral("C2H6Zn"));

            // Aromatic thiophene ring (4 C + 1 S with aromatic bonds) -> C4H4S (0 implicit H on aromatic sulfur!)
            ChemGraph gThio;
            uint32_t s0 = gThio.addAtom({0.0f, -15.0f}, 16);
            uint32_t tc1 = gThio.addAtom({14.0f, -4.0f}, 6);
            uint32_t tc2 = gThio.addAtom({9.0f, 12.0f}, 6);
            uint32_t tc3 = gThio.addAtom({-9.0f, 12.0f}, 6);
            uint32_t tc4 = gThio.addAtom({-14.0f, -4.0f}, 6);
            gThio.addBond(s0, tc1, BondOrder::Aromatic);
            gThio.addBond(tc1, tc2, BondOrder::Aromatic);
            gThio.addBond(tc2, tc3, BondOrder::Aromatic);
            gThio.addBond(tc3, tc4, BondOrder::Aromatic);
            gThio.addBond(tc4, s0, BondOrder::Aromatic);
            auto resThio = Builder2DTo3D::convertFrom2D(gThio);
            QVERIFY2(resThio.success, resThio.errorMessage.c_str());
            QCOMPARE(resThio.document.atoms.size(), size_t(9));
            QCOMPARE(QString::fromStdString(resThio.document.molecularFormula()), QStringLiteral("C4H4S"));
        }

        // 2. UFF analytic torsion gradient + dynamic spatial neighbor rebuild + signed ±35° ring dihedral
        {
            Mol3DDocument hooh;
            hooh.addAtom(1, {0.95, 0.85, 0.30});
            hooh.addAtom(8, {0.00, 0.00, 0.00});
            hooh.addAtom(8, {1.45, 0.05, 0.02});
            hooh.addAtom(1, {1.92, -0.45, 0.78});
            hooh.addBond(0, 1, 1.0);
            hooh.addBond(1, 2, 1.0);
            hooh.addBond(2, 3, 1.0);

            InternalCoordTarget3D dihRestraint;
            dihRestraint.kind = InternalCoordKind::Dihedral;
            dihRestraint.atoms = {0, 1, 2, 3};
            dihRestraint.targetValue = 35.0 * kDegToRadD;
            dihRestraint.forceConstantKcal = 200.0;

            ForceFieldUFF ff(hooh, {}, {dihRestraint});
            auto gVer = ff.verifyAnalyticGradients(hooh.snapshotPositions(), 1.0e-6);
            QVERIFY2(gVer.passed && gVer.maxAbsError < 5.0e-4,
                     qPrintable(QStringLiteral("UFF analytic vs FD gradient err: %1").arg(gVer.maxAbsError)));

            // Two Neon atoms initially 30.0 A apart (outside 16.0 A neighbor-list cell cutoff) move to 3.2 A apart
            Mol3DDocument twoNe;
            twoNe.addAtom(10, {0.0, 0.0, 0.0});
            twoNe.addAtom(10, {30.0, 0.0, 0.0});
            ForceFieldUFF ffFar(twoNe);
            std::vector<Vec3d> closePos = {{0.0, 0.0, 0.0}, {3.2, 0.0, 0.0}};
            double eRebuilt = ffFar.evaluateEnergyAndGradient(closePos, nullptr);
            twoNe.applyPositions(closePos);
            ForceFieldUFF ffDirect(twoNe);
            double eDirect = ffDirect.evaluateEnergyAndGradient(closePos, nullptr);
            QVERIFY(std::abs(eDirect) > 1e-3);
            QVERIFY(std::abs(eRebuilt - eDirect) < 1e-12);

            BuilderFragment3D cycHex;
            for (const auto& f : Builder3DOps::builtinFragmentLibrary()) {
                if (f.id == "ring_cyclohexane") { cycHex = f; break; }
            }
            QVERIFY(!cycHex.fragmentDoc.atoms.empty());
            const auto snap = cycHex.fragmentDoc.snapshotPositions();
            QVERIFY(!Builder3DOps::modifyDihedralAngle(cycHex.fragmentDoc, snap, 0, 1, 2, 3, 25.0,
                                                       InternalMovePolicy::Fixed, InternalMovePolicy::Fixed).success);
            Mol3DDocument cycPos = cycHex.fragmentDoc;
            QVERIFY(Builder3DOps::modifyDihedralAngle(cycPos, snap, 0, 1, 2, 3, +35.0,
                                                      InternalMovePolicy::Fixed, InternalMovePolicy::MoveGroup).success);
            QVERIFY((cycPos.atoms[0].pos - snap[0]).norm() < 1e-8);
            QVERIFY(cycPos.dihedralAngleDeg(0, 1, 2, 3) > 20.0 && std::abs(cycPos.dihedralAngleDeg(0, 1, 2, 3) - 35.0) < 4.0);

            Mol3DDocument cycNeg = cycHex.fragmentDoc;
            QVERIFY(Builder3DOps::modifyDihedralAngle(cycNeg, snap, 0, 1, 2, 3, -35.0,
                                                      InternalMovePolicy::Fixed, InternalMovePolicy::MoveGroup).success);
            QVERIFY(cycNeg.dihedralAngleDeg(0, 1, 2, 3) < -20.0 && std::abs(cycNeg.dihedralAngleDeg(0, 1, 2, 3) + 35.0) < 4.0);
        }

        // 3. Unrestricted quantum chemistry building (hypervalent / TS / quaternary N / screenshot C2H6 + tetrahedral N=),
        //    post-splice bounds guard, and open-shell cluster spin coupling
        {
            auto c2Frag = Builder3DOps::makeElementFragment(6, ElementCoordGeometry::TrigonalPlanar, 2.0);
            auto ch4 = Builder3DOps::makeElementFragment(6, ElementCoordGeometry::Tetrahedral, 1.0).fragmentDoc;
            Mol3DDocument ethDoc = ch4;
            QVERIFY(Builder3DOps::spliceFragmentOntoDocument(ethDoc, 1, c2Frag));
            QCOMPARE(ethDoc.atoms.size(), size_t(6));
            QCOMPARE(QString::fromStdString(ethDoc.molecularFormula()), QStringLiteral("C2H4"));

            // Unrestricted quantum building: splicing onto saturated tBu central carbon, H2, and neutral tertiary NMe3 MUST succeed!
            BuilderFragment3D tBuFrag;
            for (const auto& f : Builder3DOps::builtinFragmentLibrary()) {
                if (f.id == "rg_tbu") { tBuFrag = f; break; }
            }
            QVERIFY2(!tBuFrag.fragmentDoc.atoms.empty(), "rg_tbu fragment not found in library!");
            Mol3DDocument tBuDoc = tBuFrag.fragmentDoc;
            QVERIFY(Builder3DOps::spliceFragmentOntoDocument(tBuDoc, 0, c2Frag));

            Mol3DDocument h2Doc;
            h2Doc.addAtom(1, {0.0, 0.0, 0.0});
            h2Doc.addAtom(1, {0.74, 0.0, 0.0});
            h2Doc.addBond(0, 1, 1.0);
            BuilderFragment3D h2Append = c2Frag;
            h2Append.preferReplaceTerminalH = false;
            QVERIFY(Builder3DOps::spliceFragmentOntoDocument(h2Doc, 0, h2Append));

            // Neutral NMe3 spliced with Me -> quaternary N(CH3)4 framework (17 atoms) succeeds without valence blocking!
            Mol3DDocument nme3;
            int nIdx = nme3.addAtom(7, {0.0, 0.0, 0.0});
            int mc1 = nme3.addAtom(6, {1.45, 0.0, 0.0});
            int mc2 = nme3.addAtom(6, {-0.72, 1.25, 0.0});
            int mc3 = nme3.addAtom(6, {-0.72, -1.25, 0.0});
            nme3.addBond(nIdx, mc1, 1.0);
            nme3.addBond(nIdx, mc2, 1.0);
            nme3.addBond(nIdx, mc3, 1.0);
            auto me1Frag = Builder3DOps::makeElementFragment(6, ElementCoordGeometry::Tetrahedral, 1.0);
            QVERIFY(Builder3DOps::spliceFragmentOntoDocument(nme3, nIdx, me1Frag));
            QCOMPARE(nme3.neighborsOf(nIdx, true).size(), size_t(4));

            // Splicing =O onto CH4 reduces atom count (5 -> 4 atoms CH2O); out-of-range atom index 4 is safely rejected
            auto o2Frag = Builder3DOps::makeElementFragment(8, ElementCoordGeometry::Monovalent, 2.0);
            Mol3DDocument ch2o = ch4;
            QVERIFY(Builder3DOps::spliceFragmentOntoDocument(ch2o, 1, o2Frag));
            QCOMPARE(ch2o.atoms.size(), size_t(4)); // Formaldehyde CH2O
            const auto ch2oSnap = ch2o.snapshotPositions();
            QVERIFY(!Builder3DOps::modifyBondAngle(ch2o, ch2oSnap, 1, 0, 4, 120.0).success); // Stale index 4 rejected safely!

            // Cluster builder: THF (13), DMSO (10), Ca2+ dimer (+4), and open-shell doublet dimer (low-spin singlet vs high-spin triplet)
            Mol3DDocument clDoc = ch4;
            ClusterBuildOptions cOpts;
            cOpts.solventId = "thf";
            cOpts.count = 1;
            cOpts.relaxSolventWithUff = false;
            QCOMPARE(Builder3DOps::buildMolecularCluster(clDoc, cOpts), 1);
            QCOMPARE(clDoc.atoms.size(), size_t(5 + 13));
            cOpts.solventId = "dmso";
            QCOMPARE(Builder3DOps::buildMolecularCluster(clDoc, cOpts), 1);
            QCOMPARE(clDoc.atoms.size(), size_t(5 + 13 + 10));
            cOpts.solventId = "nonexistent_solvent";
            QCOMPARE(Builder3DOps::buildMolecularCluster(clDoc, cOpts), 0);

            Mol3DDocument radLow;
            radLow.addAtom(6, {0.0, 0.0, 0.0});
            radLow.addAtom(1, {1.08, 0.0, 0.0});
            radLow.addAtom(1, {-0.54, 0.93, 0.0});
            radLow.addAtom(1, {-0.54, -0.93, 0.0});
            radLow.addBond(0, 1, 1.0); radLow.addBond(0, 2, 1.0); radLow.addBond(0, 3, 1.0);
            radLow.netCharge = 0;
            radLow.spinMultiplicity = 2; // Methyl radical (doublet, 9 e)
            Mol3DDocument radHigh = radLow;

            cOpts.solventId = "self_copy";
            cOpts.count = 1;
            cOpts.highSpinOpenShellCoupling = false;
            QCOMPARE(Builder3DOps::buildMolecularCluster(radLow, cOpts), 1);
            QCOMPARE(radLow.spinMultiplicity, 1); // Antiferromagnetic singlet (18 e)
            QVERIFY(radLow.validateChargeAndSpin().valid);

            cOpts.highSpinOpenShellCoupling = true;
            QCOMPARE(Builder3DOps::buildMolecularCluster(radHigh, cOpts), 1);
            QCOMPARE(radHigh.spinMultiplicity, 3); // Ferromagnetic triplet (18 e)
            QVERIFY(radHigh.validateChargeAndSpin().valid);
        }
    }

    void testQmIoConstraintsGhostsAndMultiStepIsolation() {
        // 1. SinglePoint with explicit QmConstraintSpec, RelaxedScan missing scan rejection, per-process memory gate
        Mol3DDocument gDoc;
        gDoc.addAtom(8, {0.0, 0.0, 0.0});
        gDoc.addAtom(1, {0.96, 0.0, 0.0});
        gDoc.addAtom(1, {-0.24, 0.93, 0.0});
        int gh = gDoc.addAtom(10, {0.0, 0.0, 2.5}); // Ghost Ne
        gDoc.atoms[size_t(gh)].isGhost = true;
        gDoc.atoms[0].fragmentId = 1; gDoc.atoms[1].fragmentId = 1; gDoc.atoms[2].fragmentId = 1;
        gDoc.atoms[size_t(gh)].fragmentId = 2;
        gDoc.fragmentChargeMult[1] = {0, 1};
        gDoc.fragmentChargeMult[2] = {0, 1};
        gDoc.atoms[0].frozen = true;
        QCOMPARE(gDoc.totalElectrons(), 10);

        QmJobSpec spCfg;
        spCfg.engine = QmEngineTarget::Gaussian16;
        spCfg.jobKind = QmJobKind::SinglePoint;
        // Explicitly attach a constraint to SinglePoint to prove it does NOT mutate into Opt=ModRedundant or %geom!
        QmConstraintSpec explicitCst;
        explicitCst.kind = InternalCoordKind::BondLength;
        explicitCst.atomIndices0Based = {0, 1, -1, -1};
        explicitCst.isScan = false;
        spCfg.constraints.push_back(explicitCst);

        std::string warnMsg;
        std::string gjf = QmIo::generateGaussianInput(gDoc, spCfg, &warnMsg);
        QVERIFY(!gjf.empty());
        QVERIFY(gjf.find("ModRedundant") == std::string::npos);
        QVERIFY(gjf.find("Opt") == std::string::npos);
        QVERIFY(gjf.find("0 1 0 1 0 1\n") != std::string::npos); // Multi-fragment charge/mult preserved!
        QVERIFY(gjf.find("Ne-Bq") != std::string::npos);

        Mol3DDocument roundGjf;
        QVERIFY(QmIo::parseGaussianInputText(gjf, roundGjf));
        QCOMPARE(roundGjf.atoms.size(), size_t(4));
        QVERIFY(roundGjf.atoms[3].isGhost);
        QCOMPARE(roundGjf.fragmentChargeMult.size(), size_t(2));
        QCOMPARE(roundGjf.totalElectrons(), 10);

        spCfg.engine = QmEngineTarget::Orca6;
        std::string inp = QmIo::generateOrcaInput(gDoc, spCfg, &warnMsg);
        QVERIFY(!inp.empty());
        QVERIFY(inp.find("%geom") == std::string::npos); // SinglePoint preserved!
        QVERIFY(inp.find("Ne:") != std::string::npos);
        Mol3DDocument roundInp1, roundInp2;
        QVERIFY(QmIo::parseOrcaInputText(inp, roundInp1));
        QCOMPARE(roundInp1.atoms.size(), size_t(4));
        QVERIFY(roundInp1.atoms[3].isGhost);

        // Also verify two-token ORCA ghost syntax `Ne : x y z` + explicit `M = 12.000000` and custom `M = 12.345600`!
        const std::string spacedGhostInp =
            "! B3LYP def2-SVP\n* xyz 0 1\n  C   0.0 0.0 0.0   M = 12.000000\n  O   1.2 0.0 0.0   M = 15.999999\n  Ne : 0.0 0.0 2.5\n*\n";
        QVERIFY(QmIo::parseOrcaInputText(spacedGhostInp, roundInp2));
        QCOMPARE(roundInp2.atoms.size(), size_t(3));
        QVERIFY(roundInp2.atoms[2].isGhost);
        QCOMPARE(roundInp2.atoms[0].isotope, 12); // Explicit C-12 preserved!
        QVERIFY(std::abs(roundInp2.atoms[1].effectiveMassAmu() - 15.999999) < 1e-6);

        // XYZ export MUST exclude ghost atoms!
        const std::string xyzTxt = QmIo::writeXyzString(gDoc);
        QVERIFY(xyzTxt.rfind("3\n", 0) == 0);
        QVERIFY(xyzTxt.find("Ne") == std::string::npos);

        // RelaxedScan without any valid scan coordinate MUST be blocked!
        QmJobSpec badScan = spCfg;
        badScan.jobKind = QmJobKind::RelaxedScan;
        std::string blockErr;
        QVERIFY(!QmIo::validateJobSpecForGeneration(gDoc, badScan, &blockErr));
        QVERIFY(QmIo::generateGaussianInput(gDoc, badScan).empty());
        QVERIFY(QmIo::generateOrcaInput(gDoc, badScan).empty());

        // Insufficient per-process memory (1024 MB / 32 cores -> 24 MB/core < 64 MB) MUST be blocked!
        QmJobSpec badMem;
        badMem.engine = QmEngineTarget::Orca6;
        badMem.jobKind = QmJobKind::SinglePoint;
        badMem.totalMemoryMB = 1024;
        badMem.cpuCores = 32;
        QVERIFY(!QmIo::validateJobSpecForGeneration(gDoc, badMem, &blockErr));
        QVERIFY(QmIo::generateOrcaInput(gDoc, badMem).empty());

        // 2. Multi-step Gaussian Link1 job-local isolation (no state/dipole/ECD leakage across jobs)
        const std::string multiJobLog =
            " Entering Gaussian System, Link 0=g16\n"
            " Charge = -1 Multiplicity = 2\n"
            " Atom  1 has atomic number  8 and mass  17.99916\n"
            " Standard orientation:\n"
            " ---------------------------------------------------------------------\n"
            " Center     Atomic      Atomic             Coordinates (Angstroms)\n"
            " Number     Number       Type             X           Y           Z\n"
            " ---------------------------------------------------------------------\n"
            "      1          8           0        0.000000    0.000000    0.000000\n"
            "      2          1           0        0.000000    0.000000    0.970000\n"
            " ---------------------------------------------------------------------\n"
            " SCF Done:  E(UB3LYP) =  -75.800000000     A.U. after   10 cycles\n"
            " Dipole moment (field-independent basis, Debye):\n"
            "    X=     0.0000    Y=     0.0000    Z=    -4.5000  Tot=     4.5000\n"
            " Rotatory Strengths (R) in cgs (10**-40 erg-esu-cm/Gauss)\n"
            "       state          XX          YY          ZZ     R(velocity)    E-M Angle\n"
            "         1        -30.0000    -30.0000    -39.0000     -99.0000       88.0\n"
            " Excited State   1:      Doublet-A      3.2000 eV  387.45 nm  f=0.0100\n"
            " Normal termination of Gaussian 16\n"
            " Entering Link 1 = /opt/g16/l1.exe\n"
            " Charge =  0 Multiplicity = 1\n"
            " Standard orientation:\n"
            " ---------------------------------------------------------------------\n"
            " Center     Atomic      Atomic             Coordinates (Angstroms)\n"
            " Number     Number       Type             X           Y           Z\n"
            " ---------------------------------------------------------------------\n"
            "      1          8           0        0.000000    0.000000    0.117300\n"
            "      2          1           0        0.000000    0.757200   -0.469200\n"
            "      3          1           0        0.000000   -0.757200   -0.469200\n"
            " ---------------------------------------------------------------------\n"
            " SCF Done:  E(RB3LYP) =  -76.385500000     A.U. after    6 cycles\n"
            " Excited State   1:      Singlet-A      7.4500 eV  166.42 nm  f=0.0520\n"
            " Normal termination of Gaussian 16\n";
        Mol3DDocument linkDoc;
        QVERIFY(QmIo::parseGaussianOutputText(multiJobLog, linkDoc));
        QCOMPARE(linkDoc.atoms.size(), size_t(3));
        QCOMPARE(linkDoc.netCharge, 0);
        QCOMPARE(linkDoc.spinMultiplicity, 1);
        QVERIFY(!linkDoc.hasDipole); // Job 1's -4.50 D dipole did NOT leak!
        QCOMPARE(linkDoc.atoms[0].isotope, 0); // Job 1's 18O mass did NOT leak!
        QCOMPARE(linkDoc.electronicTransitions.size(), size_t(1));
        QVERIFY(!linkDoc.electronicTransitions[0].hasRotatoryVelocity); // Job 1's -99.0 cgs R(vel) did NOT leak!

        // Within a single job, early R(velocity) table printed BEFORE Excited State 1 still joins properly!
        const std::string gTdLog =
            " Entering Gaussian System, Link 0=g16\n"
            " Standard orientation:\n"
            " ---------------------------------------------------------------------\n"
            " Center     Atomic      Atomic             Coordinates (Angstroms)\n"
            " Number     Number       Type             X           Y           Z\n"
            " ---------------------------------------------------------------------\n"
            "      1          8           0        0.000000    0.000000    0.117300\n"
            "      2          1           0        0.000000    0.757200   -0.469200\n"
            "      3          1           0        0.000000   -0.757200   -0.469200\n"
            " ---------------------------------------------------------------------\n"
            " Rotatory Strengths (R) in cgs (10**-40 erg-esu-cm/Gauss)\n"
            "       state          XX          YY          ZZ     R(velocity)    E-M Angle\n"
            "         1         -5.0000     -5.0000     -8.5000     -18.5000       88.0\n"
            " Excited State   1:      Singlet-A      7.4500 eV  166.42 nm  f=0.0520\n"
            " Normal termination of Gaussian 16\n";
        Mol3DDocument tdDoc;
        QVERIFY(QmIo::parseGaussianOutputText(gTdLog, tdDoc));
        QCOMPARE(tdDoc.electronicTransitions.size(), size_t(1));
        QVERIFY(tdDoc.electronicTransitions[0].hasRotatoryVelocity);
        QVERIFY(std::abs(tdDoc.electronicTransitions[0].rotatoryStrengthVelocityCgs - (-18.5)) < 1e-4);

        // ORCA 6 CD SPECTRUM conflicting label must NOT corrupt a nearby spin-forbidden state!
        const std::string orcaCdConflict = R"(
                                 * O   R   C   A *
CARTESIAN COORDINATES (ANGSTROEM)
---------------------------------
  O      0.000000    0.000000    0.117300
  H      0.000000    0.757200   -0.469200
  H      0.000000   -0.757200   -0.469200

         ABSORPTION SPECTRUM VIA TRANSITION ELECTRIC DIPOLE MOMENTS
------------------------------------------------------------------------------------------
     Transition      Energy     Energy  Wavelength fosc(D2)
                      (eV)      (cm-1)    (nm)
------------------------------------------------------------------------------------------
  0-1A  ->  1-1B1   7.450000    60088.3   166.42   0.052000000
  0-1A  ->  1-3A2   7.452000    60104.4   166.37   spin forbidden

                              CD SPECTRUM
------------------------------------------------------------------------------------------
     Transition      Energy     Energy  Wavelength    R
                      (eV)      (cm-1)    (nm)   (1e40*cgs)
------------------------------------------------------------------------------------------
  0-1A  ->  2-1A1   7.451500    60100.4   166.38   88.00000
  0-1A  ->  1-1B1   7.450000    60088.3   166.42  -14.25000
)";
        Mol3DDocument oCdDoc;
        QVERIFY(QmIo::parseOrcaOutputText(orcaCdConflict, oCdDoc));
        QCOMPARE(oCdDoc.electronicTransitions.size(), size_t(2));
        QVERIFY(std::abs(oCdDoc.electronicTransitions[0].rotatoryStrengthLengthCgs + 14.25) < 1e-4);
        QVERIFY(!oCdDoc.electronicTransitions[1].hasRotatoryLength); // 1-3A2 did NOT inherit 2-1A1's 88.0!
    }

    void testRotatedHessianWavefunctionValidationAndNarrowSpectra() {
        // 1. In-memory Rotated + Translated ORCA .hess coordinate-frame & Eckart projection invariance
        // (runs cleanly even on read-only sandbox filesystems)
        WavefunctionData wfnH2o;
        QVERIFY(WavefunctionPluginRegistry::parseGaussianFchkText(makeWaterSto3gFchkText(), wfnH2o));
        std::ostringstream hessOss;
        hessOss.imbue(std::locale::classic());
        hessOss << std::fixed << std::setprecision(10);
        hessOss << "\n$orca_hessian_file\n\n$atoms\n3\n";
        const char* syms[3] = {"O", "H", "H"};
        const double masses[3] = {15.99491462, 1.00782503, 1.00782503};
        for (int a = 0; a < 3; ++a) {
            hessOss << " " << syms[a] << "  " << masses[a]
                    << "  " << wfnH2o.nuclearCoordsBohr[size_t(a)].x
                    << "  " << wfnH2o.nuclearCoordsBohr[size_t(a)].y
                    << "  " << wfnH2o.nuclearCoordsBohr[size_t(a)].z << "\n";
        }
        hessOss << "\n$hessian\n9\n";
        for (int colStart = 0; colStart < 9; colStart += 5) {
            int colEnd = std::min(9, colStart + 5);
            hessOss << "        ";
            for (int c = colStart; c < colEnd; ++c) hessOss << std::setw(12) << c;
            hessOss << "\n";
            for (int r = 0; r < 9; ++r) {
                hessOss << std::setw(6) << r << "  ";
                for (int c = colStart; c < colEnd; ++c) {
                    hessOss << std::setw(18) << wfnH2o.cartesianHessian.hessianMatrixEhBohr2[size_t(r * 9 + c)];
                }
                hessOss << "\n";
            }
        }
        hessOss << "\n$end\n";
        const std::string hessText = hessOss.str();

        Mol3DDocument unrotDoc;
        std::string err;
        QVERIFY2(SpectroscopyAndHessian::applyOrcaHessianText(hessText, unrotDoc, &err), err.c_str());
        QCOMPARE(unrotDoc.normalModes.size(), size_t(3));

        // Rotate H2O by 90 deg around (1, 1, 1) and translate by (5.0, -3.0, 2.0) A, then attach the unrotated .hess!
        const Mat3d rot90 = Quatd::fromAxisAngle(Vec3d{1.0, 1.0, 1.0}.normalized(), 0.5 * kPiD).toMatrix();
        const Vec3d shiftAng{5.0, -3.0, 2.0};
        Mol3DDocument rotDoc;
        for (int a = 0; a < 3; ++a) {
            rotDoc.addAtom(wfnH2o.atomicNumbers[size_t(a)],
                           rot90 * (wfnH2o.nuclearCoordsBohr[size_t(a)] * kBohrToAngstrom) + shiftAng);
        }
        QVERIFY2(SpectroscopyAndHessian::applyOrcaHessianText(hessText, rotDoc, &err), err.c_str());
        QCOMPARE(rotDoc.normalModes.size(), size_t(3));
        for (size_t m = 0; m < 3; ++m) {
            QVERIFY2(std::abs(rotDoc.normalModes[m].frequencyCm1 - unrotDoc.normalModes[m].frequencyCm1) < 0.05,
                     qPrintable(QStringLiteral("Rotated .hess mode %1 mismatch: %2 vs %3")
                                    .arg(m).arg(rotDoc.normalModes[m].frequencyCm1).arg(unrotDoc.normalModes[m].frequencyCm1)));
        }

        // Non-congruent geometry (stretched O-H by 0.8 A -> RMSD > 0.15 A) MUST be rejected!
        Mol3DDocument distortedDoc = rotDoc;
        distortedDoc.atoms[1].pos += Vec3d{0.85, 0.0, 0.0};
        QVERIFY(!SpectroscopyAndHessian::applyOrcaHessianText(hessText, distortedDoc, &err));

        // Dimension-only `$hessian` lacking `$atoms` MUST be rejected when attaching onto an existing structure!
        std::ostringstream headlessHessOss;
        headlessHessOss.imbue(std::locale::classic());
        headlessHessOss << "\n$orca_hessian_file\n\n$hessian\n9\n";
        for (int colStart = 0; colStart < 9; colStart += 5) {
            int colEnd = std::min(9, colStart + 5);
            headlessHessOss << "        ";
            for (int c = colStart; c < colEnd; ++c) headlessHessOss << std::setw(12) << c;
            headlessHessOss << "\n";
            for (int r = 0; r < 9; ++r) {
                headlessHessOss << std::setw(6) << r << "  ";
                for (int c = colStart; c < colEnd; ++c) {
                    headlessHessOss << std::setw(18) << wfnH2o.cartesianHessian.hessianMatrixEhBohr2[size_t(r * 9 + c)];
                }
                headlessHessOss << "\n";
            }
        }
        headlessHessOss << "\n$end\n";
        Mol3DDocument targetAttachDoc = rotDoc;
        QVERIFY(!SpectroscopyAndHessian::applyOrcaHessianText(headlessHessOss.str(), targetAttachDoc, &err));

        // 2. MoH2 (8 valence e), f-block rejection, Be2+ vs xTB populations, strict parser validation
        double lv = 0.0;
        QVERIFY(parseDoubleC("1.25D-03", lv) && std::abs(lv - 1.25e-3) < 1e-12);
        QVERIFY(!parseDoubleC("1,25", lv));
        QVERIFY(!parseDoubleC("1.25abc", lv));

        Mol3DDocument moDoc;
        moDoc.addAtom(42, {0.0, 0.0, 0.0}); // Mo (Group 6 -> 6 valence electrons!)
        moDoc.addAtom(1, {1.65, 0.0, 0.0});
        moDoc.addAtom(1, {-1.65, 0.0, 0.0});
        auto moEht = ExtendedHuckelSolver::computePreview(moDoc);
        QVERIFY2(moEht.success, moEht.diagnostic.c_str());
        QCOMPARE(moEht.wavefunction.totalBasisFunctions, 11);
        QVERIFY(std::abs(moEht.wavefunction.quality.electronCountTracePS - 8.0) < 1e-4);

        Mol3DDocument euDoc;
        euDoc.addAtom(63, {0.0, 0.0, 0.0}); // Eu (f-block -> explicitly rejected by EHT)
        QVERIFY(!ExtendedHuckelSolver::computePreview(euDoc).success);

        // All-electron Be2+ (BOTH tight alpha = 36.0 AND diffuse alpha = 4.0!) MUST stay +2 (never misclassified as xTB!)
        for (double beAlpha : {36.0, 4.0}) {
            std::ostringstream beOss;
            beOss.imbue(std::locale::classic());
            beOss << "[Molden Format]\n[Atoms] Angs\nBe 1 4 0.0 0.0 0.0\n[GTO]\n 1 0\n s 1 1.00\n "
                  << std::fixed << std::setprecision(6) << beAlpha << " 1.000000\n\n"
                  << "[MO]\n Ene= -5.50\n Spin= Alpha\n Occup= 2.000000\n 1 1.000000\n";
            WavefunctionData beWfn;
            QVERIFY(WavefunctionPluginRegistry::parseMoldenText(beOss.str(), beWfn));
            QCOMPARE(beWfn.charge, +2);
            Mol3DDocument beDoc = WavefunctionPluginRegistry::documentFromWavefunction(beWfn);
            QCOMPARE(beDoc.netCharge, +2);
            QVERIFY(beDoc.atoms[0].hasPartialCharge);
            QVERIFY(std::abs(beDoc.atoms[0].partialCharge - 2.0) < 1e-4);
        }

        // Valence-only xTB H2O Molden (explicit `[Title] Molden file created by xtb`, 8 valence electrons -> neutral Mulliken sum == 0)
        const std::string xtbMolden =
            "[Molden Format]\n[Title]\n Molden file created by xtb\n[Atoms] Angs\n"
            "O   1   8   0.000000   0.000000   0.117300\n"
            "H   2   1   0.000000   0.757200  -0.469200\n"
            "H   3   1   0.000000  -0.757200  -0.469200\n"
            "[GTO]\n  1 0\n s   1 1.00\n   1.2000000   1.0000000\n p   1 1.00\n   1.1000000   1.0000000\n\n"
            "  2 0\n s   1 1.00\n   1.2000000   1.0000000\n\n"
            "  3 0\n s   1 1.00\n   1.2000000   1.0000000\n\n"
            "[MO]\n"
            " Ene= -0.95\n Spin= Alpha\n Occup= 2.0\n 1 1.0\n 2 0.0\n 3 0.0\n 4 0.0\n 5 0.0\n 6 0.0\n"
            " Ene= -0.50\n Spin= Alpha\n Occup= 2.0\n 1 0.0\n 2 1.0\n 3 0.0\n 4 0.0\n 5 0.0\n 6 0.0\n"
            " Ene= -0.45\n Spin= Alpha\n Occup= 2.0\n 1 0.0\n 2 0.0\n 3 1.0\n 4 0.0\n 5 0.0\n 6 0.0\n"
            " Ene= -0.40\n Spin= Alpha\n Occup= 2.0\n 1 0.0\n 2 0.0\n 3 0.0\n 4 0.0\n 5 0.70710678\n 6 0.70710678\n";
        WavefunctionData xtbWfn;
        QVERIFY(WavefunctionPluginRegistry::parseMoldenText(xtbMolden, xtbWfn));
        Mol3DDocument xtbDoc = WavefunctionPluginRegistry::documentFromWavefunction(xtbWfn);
        double qSum = 0.0;
        for (const auto& a : xtbDoc.atoms) {
            QVERIFY(a.hasPartialCharge);
            qSum += a.partialCharge;
        }
        QVERIFY2(std::abs(qSum) < 0.05, qPrintable(QStringLiteral("xTB Mulliken charge sum not neutral: %1").arg(qSum)));

        // Malformed Molden (missing AO & duplicate AO), partially tagged ORCA JSON, missing WFX spin, oversized & malformed Cube
        WavefunctionData badWfn;
        const std::string incompleteMolden =
            "[Molden Format]\n[Atoms] Angs\nH 1 1 0 0 0\nH 2 1 0 0 0.74\n"
            "[GTO]\n 1 0\n s 1 1.0\n 1.2 1.0\n\n 2 0\n s 1 1.0\n 1.2 1.0\n\n"
            "[MO]\n Ene= -0.5\n Spin= Alpha\n Occup= 2.0\n 1 1.0\n"; // Missing AO 2!
        QVERIFY(!WavefunctionPluginRegistry::parseMoldenText(incompleteMolden, badWfn));

        const std::string duplicateAoMolden =
            "[Molden Format]\n[Atoms] Angs\nH 1 1 0 0 0\nH 2 1 0 0 0.74\n"
            "[GTO]\n 1 0\n s 1 1.0\n 1.2 1.0\n\n 2 0\n s 1 1.0\n 1.2 1.0\n\n"
            "[MO]\n Ene= -0.5\n Spin= Alpha\n Occup= 2.0\n 1 0.7071\n 1 0.7071\n"; // Duplicate AO 1, missing AO 2!
        QVERIFY(!WavefunctionPluginRegistry::parseMoldenText(duplicateAoMolden, badWfn));

        const std::string ambiguousUhfJson = R"({
            "Molecule": {
                "Charge": 0, "Multiplicity": 2, "HFTyp": "UHF", "CoordinateUnits": "Bohr",
                "Atoms": [{"ElementLabel": "H", "ElementNumber": 1, "Coords": [0,0,0],
                           "Basis": [{"Shell": "s", "Exponents": [1.0], "Coefficients": [1.0]}]}],
                "MolecularOrbitals": {"MOs": [{"OrbitalEnergy": -0.5, "Occupancy": 1.0, "MOCoefficients": [1.0]}]}
            }
        })";
        QVERIFY(!WavefunctionPluginRegistry::parseOrcaJsonBytes(ambiguousUhfJson, badWfn));

        const std::string partiallyTaggedJson = R"({
            "Molecule": {
                "Charge": 0, "Multiplicity": 2, "HFTyp": "UHF", "CoordinateUnits": "Bohr",
                "Atoms": [{"ElementLabel": "H", "ElementNumber": 1, "Coords": [0,0,0],
                           "Basis": [{"Shell": "s", "Exponents": [1.0], "Coefficients": [1.0]}]}],
                "MolecularOrbitals": {"MOs": [
                    {"OrbitalEnergy": -0.5, "Occupancy": 1.0, "Spin": "Alpha", "MOCoefficients": [1.0]},
                    {"OrbitalEnergy":  0.2, "Occupancy": 0.0, "MOCoefficients": [1.0]}
                ]}
            }
        })";
        QVERIFY(!WavefunctionPluginRegistry::parseOrcaJsonBytes(partiallyTaggedJson, badWfn));

        // WFX missing <Molecular Orbital Spin Types> entirely MUST be rejected!
        const std::string missingSpinWfx =
            "<Atomic Numbers>\n 1\n</Atomic Numbers>\n"
            "<Nuclear Charges>\n 1.0\n</Nuclear Charges>\n"
            "<Nuclear Cartesian Coordinates>\n 0.0 0.0 0.0\n</Nuclear Cartesian Coordinates>\n"
            "<Primitive Centers>\n 1\n</Primitive Centers>\n"
            "<Primitive Types>\n 1\n</Primitive Types>\n"
            "<Primitive Exponents>\n 1.0\n</Primitive Exponents>\n"
            "<Molecular Orbital Occupation Numbers>\n 1.0\n</Molecular Orbital Occupation Numbers>\n"
            "<Molecular Orbital Energies>\n -0.5\n</Molecular Orbital Energies>\n"
            "<Molecular Orbital Primitive Coefficients>\n<MO Number>\n 1\n</MO Number>\n 1.0\n</Molecular Orbital Primitive Coefficients>\n";
        QVERIFY(!WavefunctionPluginRegistry::parseWfxText(missingSpinWfx, badWfn));

        const std::string validSpinWfx = missingSpinWfx +
            "<Molecular Orbital Spin Types>\n Alpha\n</Molecular Orbital Spin Types>\n";
        WavefunctionData okWfx;
        QVERIFY(WavefunctionPluginRegistry::parseWfxText(validSpinWfx, okWfx));
        QCOMPARE(okWfx.orbitals.size(), size_t(1));

        const std::string overflowCube =
            "Overflow Cube\nTest\n 1 0.0 0.0 0.0\n 1 0.2 0.0 0.0\n 1 0.0 0.2 0.0\n 1 0.0 0.0 0.2\n"
            " 1 1.0 0.0 0.0 0.0\n 1.0e200\n";
        QVERIFY(!WavefunctionPluginRegistry::parseGaussianCubeText(overflowCube, badWfn));

        // Oversized 2000^3 Cube (8e9 voxels > 256 MiB budget), malformed `1x` dataset count, and trailing float payload MUST fail!
        const std::string oversizedCube =
            "Oversized Cube\nTest\n 1 0.0 0.0 0.0\n 2000 0.1 0.0 0.0\n 2000 0.0 0.1 0.0\n 2000 0.0 0.0 0.1\n"
            " 1 1.0 0.0 0.0 0.0\n 0.0\n";
        QVERIFY(!WavefunctionPluginRegistry::parseGaussianCubeText(oversizedCube, badWfn));

        const std::string malformedDatasetCube =
            "Malformed Dataset Cube\nTest\n -1 0.0 0.0 0.0\n 1 0.2 0.0 0.0\n 1 0.0 0.2 0.0\n 1 0.0 0.0 0.2\n"
            " 1 1.0 0.0 0.0 0.0\n 1x 5 0.125\n";
        QVERIFY(!WavefunctionPluginRegistry::parseGaussianCubeText(malformedDatasetCube, badWfn));

        const std::string trailingFloatCube =
            "Trailing Payload Cube\nTest\n 1 0.0 0.0 0.0\n 1 0.2 0.0 0.0\n 1 0.0 0.2 0.0\n 1 0.0 0.0 0.2\n"
            " 1 1.0 0.0 0.0 0.0\n 0.125 0.250\n";
        QVERIFY(!WavefunctionPluginRegistry::parseGaussianCubeText(trailingFloatCube, badWfn));

        // 3. Exact narrow Lorentzian height (including 100/ln(10) prefactor) and 0.02 cm^-1 Gaussian unit trapezoidal area
        {
            NormalMode3D sharpMode;
            sharpMode.frequencyCm1 = 1715.37;
            sharpMode.irIntensity = 120.0;
            sharpMode.hasIrIntensity = true;
            VibrationalSpectrumOptions vOpts;
            vOpts.fwhmCm1 = 0.5;
            vOpts.plotIrAsPercentTransmittance = false;
            vOpts.lineshape = BroadeningLineshape::Lorentzian;
            auto irSharp = SpectroscopyAndHessian::simulateVibrationalSpectrum({sharpMode}, vOpts);
            double maxPeak = 0.0;
            for (double y : irSharp.yValues) maxPeak = std::max(maxPeak, y);
            const double irPrefactor = 100.0 / std::log(10.0);
            const double exactPeak = irPrefactor * 120.0 / (kPiD * 0.25); // ~ 6635.5282 L/(mol*cm)
            QVERIFY2(std::abs(maxPeak - exactPeak) / exactPeak < 1e-4,
                     qPrintable(QStringLiteral("Narrow Lorentzian peak mismatch: got %1 vs exact %2").arg(maxPeak).arg(exactPeak)));

            // Ultra-narrow 0.02 cm^-1 Gaussian at 2200.0 cm^-1 over 400..4000 cm^-1 -> normalized area MUST be 1.000!
            NormalMode3D ultraNarrow;
            ultraNarrow.frequencyCm1 = 2200.0;
            ultraNarrow.irIntensity = 1.0;
            ultraNarrow.hasIrIntensity = true;
            VibrationalSpectrumOptions gOpts;
            gOpts.fwhmCm1 = 0.02;
            gOpts.minCm1 = 400.0;
            gOpts.maxCm1 = 4000.0;
            gOpts.reverseWavenumberAxis = false;
            gOpts.plotIrAsPercentTransmittance = false;
            gOpts.lineshape = BroadeningLineshape::Gaussian;
            auto irGauss = SpectroscopyAndHessian::simulateVibrationalSpectrum({ultraNarrow}, gOpts);
            double trapArea = 0.0;
            for (size_t i = 1; i < irGauss.xValues.size(); ++i) {
                double dx = std::abs(irGauss.xValues[i] - irGauss.xValues[i - 1]);
                trapArea += 0.5 * (irGauss.yValues[i] + irGauss.yValues[i - 1]) * dx;
            }
            const double normalizedArea = trapArea / irPrefactor;
            QVERIFY2(std::abs(normalizedArea - 1.0) < 0.015,
                     qPrintable(QStringLiteral("0.02 cm^-1 Gaussian normalized trapezoidal area=%1 (expected 1.000)")
                                    .arg(normalizedArea, 0, 'f', 5)));
        }

        // 4. Multi-shell 3-range batch build & dynamic opacity scaling
        {
            IsosurfaceMesh3D sh0, sh1, sh2;
            SurfaceVertex3D sv{{0, 0, 0}, {0, 0, 1}, {0.3f, 0.6f, 0.9f, 0.20f}};
            sh0.positiveVertices = {sv, sv, sv}; sh0.positiveIndices = {0, 1, 2};
            sv.color.a = 0.35f; sh1.positiveVertices = {sv, sv, sv}; sh1.positiveIndices = {0, 1, 2};
            sv.color.a = 0.55f; sh2.positiveVertices = {sv, sv, sv}; sh2.positiveIndices = {0, 1, 2};
            std::vector<IsosurfaceMesh3D> extras{sh1, sh2};
            Mol3DCameraState cam;
            Mol3DBuildOptions mOpts;
            mOpts.surfaceOpacity = 0.37f; // Half of default 0.74
            Mol3DRenderBatch mBatch;
            Mol3DSceneBatchBuilder::buildSceneBatch(xtbDoc, &sh0, cam, QSize(320, 240), mOpts, false, mBatch, &extras);
            QCOMPARE(mBatch.meshShellRanges.size(), size_t(3));
            QVERIFY(std::abs(mBatch.meshVertices[0].a - 0.10f) < 0.01f);
        }
    }

    void testWavefunctionEspAndQmIntegrityInvariants() {
        // 1. Truncated +-5.2 Bohr Cube of diffuse H- (alpha = 0.0186 Bohr^-2, integrating ~1.23 e of 2.00 e)
        // must never produce sign-reversed (+0.079 a.u.) quantitative Coulomb ESP
        {
            const double alpha = 0.0186;
            const double normRho = std::pow(2.0 * alpha / kPiD, 1.5); // int exp(-2*alpha*r^2) d^3r = (pi/(2*alpha))^(3/2)
            const int n = 32;
            const double boxMin = -5.2;
            const double step = 10.4 / double(n - 1);
            std::ostringstream cubeOss;
            cubeOss.imbue(std::locale::classic());
            cubeOss << "Diffuse H- Truncated Box\nElectron Density\n"
                    << " 1 " << boxMin << " " << boxMin << " " << boxMin << "\n"
                    << " " << n << " " << step << " 0.0 0.0\n"
                    << " " << n << " 0.0 " << step << " 0.0\n"
                    << " " << n << " 0.0 0.0 " << step << "\n"
                    << " 1 1.0 0.0 0.0 0.0\n" << std::scientific << std::setprecision(7);
            for (int ix = 0; ix < n; ++ix) {
                double x = boxMin + ix * step;
                for (int iy = 0; iy < n; ++iy) {
                    double y = boxMin + iy * step;
                    for (int iz = 0; iz < n; ++iz) {
                        double z = boxMin + iz * step;
                        double rho = 2.0 * normRho * std::exp(-2.0 * alpha * (x * x + y * y + z * z));
                        cubeOss << " " << rho;
                        if ((iz % 6) == 5) cubeOss << "\n";
                    }
                    cubeOss << "\n";
                }
            }
            WavefunctionData hMinusCube;
            std::string err;
            QVERIFY2(WavefunctionPluginRegistry::parseGaussianCubeText(cubeOss.str(), hMinusCube, &err), err.c_str());
            QVERIFY(!hMinusCube.hasKnownCharge);

            std::vector<SurfaceVertex3D> probeVerts(1);
            probeVerts[0].posAngstrom = {float(2.610415 * kBohrToAngstrom), 0.0f, 0.0f};
            auto cpuPots = OrbitalCpuEvaluator::evaluateWavefunctionCoulombEspAtVertices(
                hMinusCube, hMinusCube.preloadedGrids[0], probeVerts);
            QVERIFY(cpuPots.empty());

            std::vector<float> gpuPots;
            QVERIFY(!VulkanOrbitalCompute::instance().evaluateWavefunctionCoulombEspGpu(
                hMinusCube, hMinusCube.preloadedGrids[0], probeVerts, gpuPots, nullptr));

            // Even if net charge -1 and TotalElectronDensity semantics are explicitly supplied, the +-5.2 Bohr box
            // captures only ~1.23 e of 2.00 e and MUST still be rejected by electron-conservation enforcement!
            hMinusCube.hasKnownCharge = true;
            hMinusCube.charge = -1;
            hMinusCube.preloadedGrids[0].kind = VolumetricFieldKind::TotalElectronDensity;
            auto truncatedPots = OrbitalCpuEvaluator::evaluateWavefunctionCoulombEspAtVertices(
                hMinusCube, hMinusCube.preloadedGrids[0], probeVerts);
            QVERIFY(truncatedPots.empty());
        }

        // 2. Aromatic pyrrole N-methylation (C4H5N + CH3 -> C5H7N, 13 atoms)
        {
            Mol3DDocument pyrrole;
            // Regular pentagon ring in XY plane (radius 1.18 A): N0, C1, C2, C3, C4
            const int ringZ[5] = {7, 6, 6, 6, 6};
            for (int k = 0; k < 5; ++k) {
                double th = 2.0 * kPiD * double(k) / 5.0;
                pyrrole.addAtom(ringZ[k], {1.18 * std::cos(th), 1.18 * std::sin(th), 0.0});
            }
            for (int k = 0; k < 5; ++k) {
                pyrrole.addBond(k, (k + 1) % 5, 1.5, /*aromatic=*/true);
            }
            // Radial N-H (atom 5) and four C-H hydrogens (atoms 6..9)
            int nhIdx = -1;
            for (int k = 0; k < 5; ++k) {
                double th = 2.0 * kPiD * double(k) / 5.0;
                double r = (k == 0) ? 2.19 : 2.26;
                int hi = pyrrole.addAtom(1, {r * std::cos(th), r * std::sin(th), 0.0});
                pyrrole.addBond(k, hi, 1.0, false);
                if (k == 0) nhIdx = hi;
            }
            QCOMPARE(pyrrole.atoms.size(), size_t(10));
            BuilderFragment3D methylFrag = Builder3DOps::makeElementFragment(6, ElementCoordGeometry::Tetrahedral);
            QVERIFY(Builder3DOps::spliceFragmentOntoDocument(pyrrole, nhIdx, methylFrag));
            QCOMPARE(pyrrole.atoms.size(), size_t(13)); // C5H7N
            QCOMPARE(pyrrole.molecularFormula(), std::string("C5H7N"));
        }

        // 3. Non-contiguous remaining fragments {2, 3} + signed antiferromagnetic fragment multiplicity (-2)
        {
            Mol3DDocument fragDoc;
            int a1 = fragDoc.addAtom(2, {0.0, 0.0, 0.0});  fragDoc.atoms[size_t(a1)].fragmentId = 1;
            int a2 = fragDoc.addAtom(1, {0.0, 0.0, 3.0});  fragDoc.atoms[size_t(a2)].fragmentId = 2;
            int a3 = fragDoc.addAtom(1, {0.0, 0.0, 6.0});  fragDoc.atoms[size_t(a3)].fragmentId = 3;
            fragDoc.netCharge = 0;
            fragDoc.spinMultiplicity = 1;
            fragDoc.fragmentChargeMult[1] = {0, 1};
            fragDoc.fragmentChargeMult[2] = {0, 2};
            fragDoc.fragmentChargeMult[3] = {0, -2}; // Antiferromagnetic beta-spin H radical!
            QVERIFY(fragDoc.removeAtomAndRemap(0)); // Remove fragment 1 -> remaining fragment IDs are {2, 3}!

            QmJobSpec spec;
            spec.engine = QmEngineTarget::Gaussian16;
            spec.jobKind = QmJobKind::SinglePoint;
            spec.charge = 0;
            spec.multiplicity = 1;
            spec.emitFragmentTags = true;
            std::string warn;
            const std::string gjf = QmIo::generateGaussianInput(fragDoc, spec, &warn);
            QVERIFY(!gjf.empty());

            Mol3DDocument reimported;
            std::string pErr;
            QVERIFY2(QmIo::parseGaussianInputText(gjf, reimported, &pErr), pErr.c_str());
            QCOMPARE(reimported.atoms.size(), size_t(2));
            QCOMPARE(reimported.atoms[0].fragmentId, 1);
            QCOMPARE(reimported.atoms[1].fragmentId, 2);
            QCOMPARE(reimported.fragmentChargeMult[1], std::make_pair(0, 2));
            QCOMPARE(reimported.fragmentChargeMult[2], std::make_pair(0, -2));
        }

        // 4. Multi-step Link1 where preceding Job 1 prints no orientation table must not leak isotope/dipole/ECD
        {
            const std::string geometrylessJob1Log =
                " Entering Gaussian System, Link 0=g16\n"
                " Charge = -1 Multiplicity = 2\n"
                " Atom  1 has atomic number  8 and mass  17.99916\n"
                " Dipole moment (field-independent basis, Debye):\n"
                "    X=     0.0000    Y=     0.0000    Z=    -4.5000  Tot=     4.5000\n"
                " Rotatory Strengths (R) in cgs (10**-40 erg-esu-cm/Gauss)\n"
                "       state          XX          YY          ZZ     R(velocity)    E-M Angle\n"
                "         1        -30.0000    -30.0000    -39.0000     -99.0000       88.0\n"
                " Entering Link 1 = /opt/g16/l1.exe\n"
                " Charge =  0 Multiplicity = 1\n"
                " Standard orientation:\n"
                " ---------------------------------------------------------------------\n"
                " Center     Atomic      Atomic             Coordinates (Angstroms)\n"
                " Number     Number       Type             X           Y           Z\n"
                " ---------------------------------------------------------------------\n"
                "      1          8           0        0.000000    0.000000    0.117300\n"
                "      2          1           0        0.000000    0.757200   -0.469200\n"
                "      3          1           0        0.000000   -0.757200   -0.469200\n"
                " ---------------------------------------------------------------------\n"
                " SCF Done:  E(RB3LYP) =  -76.385500000     A.U. after    6 cycles\n"
                " Excited State   1:      Singlet-A      7.4500 eV  166.42 nm  f=0.0520\n"
                " Normal termination of Gaussian 16\n";
            Mol3DDocument linkDoc;
            QVERIFY(QmIo::parseGaussianOutputText(geometrylessJob1Log, linkDoc));
            QCOMPARE(linkDoc.netCharge, 0);
            QCOMPARE(linkDoc.spinMultiplicity, 1);
            QVERIFY(!linkDoc.hasDipole);
            QCOMPARE(linkDoc.atoms[0].isotope, 0);
            QCOMPARE(linkDoc.electronicTransitions.size(), size_t(1));
            QVERIFY(!linkDoc.electronicTransitions[0].hasRotatoryVelocity);
        }

        // 5. High-spin mult=17 preservation, scan range bounds, strict ORCA/Gaussian charge/mult overflow guards,
        //    exact custom decimal masses (12.001), ghost-center (ZA=0) Coulomb ESP, large-basis (>4096 AOs) dialect
        //    orthonormality verification, and [Title] producer disambiguation
        {
            Mol3DDocument highSpinO2;
            for (int k = 0; k < 8; ++k) {
                int a = highSpinO2.addAtom(8, {double(k) * 3.5, 0.0, 0.0});
                int b = highSpinO2.addAtom(8, {double(k) * 3.5, 0.0, 1.21});
                highSpinO2.addBond(a, b, 2.0);
            }
            highSpinO2.spinMultiplicity = 17; // 8 * 2 + 1 = 17
            ui3d::QmInputDialog dlg(highSpinO2, {}, QmEngineTarget::Gaussian16);
            QCOMPARE(dlg.currentJobSpec().multiplicity, 17);

            Mol3DDocument h2o;
            h2o.addAtom(8, {0.0, 0.0, 0.1173});
            h2o.addAtom(1, {0.0, 0.7572, -0.4692});
            h2o.addAtom(1, {0.0, -0.7572, -0.4692});
            QmJobSpec badBondScan;
            badBondScan.jobKind = QmJobKind::RelaxedScan;
            QmConstraintSpec csB;
            csB.kind = InternalCoordKind::BondLength;
            csB.atomIndices0Based = {0, 1, -1, -1};
            csB.isScan = true;
            csB.scanSteps = 5;
            csB.scanEndValue = -0.5;
            badBondScan.constraints = {csB};
            std::string bErr;
            QVERIFY(!QmIo::validateJobSpecForGeneration(h2o, badBondScan, &bErr, nullptr));

            QmJobSpec badAngleScan = badBondScan;
            badAngleScan.constraints[0].kind = InternalCoordKind::BondAngle;
            badAngleScan.constraints[0].atomIndices0Based = {1, 0, 2, -1};
            badAngleScan.constraints[0].scanEndValue = 185.0;
            QVERIFY(!QmIo::validateJobSpecForGeneration(h2o, badAngleScan, &bErr, nullptr));

            Mol3DDocument badOrcaDoc;
            QVERIFY(!QmIo::parseOrcaInputText("! B3LYP def2-SVP\n* xyz bad 0\nH 0 0 0\nH 0 0 0.74\n*\n", badOrcaDoc));

            Mol3DDocument customMassDoc;
            QVERIFY(QmIo::parseOrcaInputText("! B3LYP def2-SVP\n* xyz 0 1\nC 0 0 0 M = 12.001\nO 0 0 1.13\n*\n", customMassDoc));
            QCOMPARE(customMassDoc.atoms[0].isotope, 0);
            QVERIFY(std::abs(customMassDoc.atoms[0].effectiveMassAmu() - 12.001) < 1e-8);

            WavefunctionData customMassWfn;
            customMassWfn.atomicNumbers = {6};
            customMassWfn.nuclearCoordsBohr = {{0.0, 0.0, 0.0}};
            customMassWfn.atomicMassesAmu = {12.001};
            Mol3DDocument fromWfnMass = WavefunctionPluginRegistry::documentFromWavefunction(customMassWfn);
            QCOMPARE(fromWfnMass.atoms[0].isotope, 0);
            QVERIFY(std::abs(fromWfnMass.atoms[0].effectiveMassAmu() - 12.001) < 1e-8);

            // Truncated FCHK Alpha MO coefficients (N=7 instead of 49 for nBasis=7, nIndep=7) MUST fail!
            std::string truncFchk = makeWaterSto3gFchkText();
            const std::string coeffHdr = "Alpha MO coefficients                      R   N=          49";
            const auto posCoeff = truncFchk.find(coeffHdr);
            QVERIFY(posCoeff != std::string::npos);
            truncFchk.replace(posCoeff, coeffHdr.size(), "Alpha MO coefficients                      R   N=           7");
            // Keep only 7 floats after header by truncating right before Dipole Moment or end
            const auto posAfterHdr = truncFchk.find('\n', posCoeff);
            const auto posSecondLine = truncFchk.find('\n', posAfterHdr + 1);
            const auto posThirdLine = truncFchk.find('\n', posSecondLine + 1);
            truncFchk.erase(posThirdLine + 1);
            WavefunctionData badFchk;
            QVERIFY(!WavefunctionPluginRegistry::parseGaussianFchkText(truncFchk, badFchk));

            // Malformed ORCA .out nuclear charge ZA MUST fail!
            const std::string badOrcaZaOut =
                "BASIS SET IN INPUT FORMAT\n-------------------------\n# Basis set for element H\nNewGTO H\nS 1\n1 1.20 1.00\nend\n----\n"
                "CARTESIAN COORDINATES (A.U.)\n----------------------------\n  NO LB      ZA    FRAG     MASS         X           Y           Z\n"
                "   0 H     badZA    0     1.008      0.0000      0.0000      0.0000\n\n"
                "MOLECULAR ORBITALS\n------------------\n                      0\n                  -0.5000\n                   2.0000\n                  --------\n  0H   1s        1.000000\n";
            WavefunctionData badOrcaOutWfn;
            QVERIFY(!WavefunctionPluginRegistry::parseOrcaOutWavefunctionText(badOrcaZaOut, badOrcaOutWfn));

            // Adopting replacement wavefunction geometry clears stale dipole, transitions, and partial charges
            // while preserving user-authored custom decimal masses (12.001) when the wavefunction has no mass table
            WavefunctionData cleanWfn;
            QVERIFY(WavefunctionPluginRegistry::parseGaussianFchkText(makeWaterSto3gFchkText(), cleanWfn));
            cleanWfn.hasDipole = false;
            cleanWfn.dipoleDebye = {};
            cleanWfn.cartesianHessian = {};
            cleanWfn.atomicMassesAmu.clear();
            Mol3DDocument staleDoc;
            staleDoc.addAtom(8, {0.0, 0.0, 0.12});
            staleDoc.addAtom(1, {0.0, 0.92, -0.47}); // Distorted so NeedsGeometryReconciliation triggers
            staleDoc.addAtom(1, {0.0, -0.76, -0.47});
            staleDoc.atoms[0].customMassAmu = 15.999123;
            staleDoc.hasDipole = true;
            staleDoc.dipoleDebye = {1.0, 2.0, -9.5};
            ElectronicTransition3D staleTr;
            staleTr.stateNumber = 1;
            staleTr.excitationEnergyEv = 5.0;
            staleTr.wavelengthNm = 248.0;
            staleTr.oscillatorStrength = 0.2;
            staleDoc.electronicTransitions.push_back(staleTr);
            staleDoc.atoms[0].partialCharge = -9.99;
            staleDoc.atoms[0].hasPartialCharge = true;
            auto rep = WavefunctionAlignment::analyzeAttachment(staleDoc, cleanWfn);
            QVERIFY(WavefunctionAlignment::commitAttachment(staleDoc, cleanWfn, rep, /*adoptWavefunctionGeometry=*/true));
            QVERIFY(!staleDoc.hasDipole);
            QVERIFY(staleDoc.electronicTransitions.empty());
            QVERIFY(staleDoc.atoms[0].hasPartialCharge);
            QVERIFY(std::abs(staleDoc.atoms[0].partialCharge - (-9.99)) > 5.0);
            QVERIFY(std::abs(staleDoc.atoms[0].effectiveMassAmu() - 15.999123) < 1e-8);

            // 64-bit integer narrowing overflow on charge/multiplicity (`4294967296 -4294967295`) must be rejected!
            Mol3DDocument overflowOrcaDoc, overflowGaussDoc;
            QVERIFY(!QmIo::parseOrcaInputText("! B3LYP def2-SVP\n* xyz 4294967296 -4294967295\nH 0 0 0\nH 0 0 0.74\n*\n", overflowOrcaDoc));
            QVERIFY(!QmIo::parseGaussianInputText("#p B3LYP/def2SVP\n\ntest\n\n4294967296 -4294967295\nH 0.0 0.0 0.0\nH 0.0 0.0 0.74\n\n", overflowGaussDoc));

            // All-electron calculations on xTB-generated geometries must NEVER be misclassified as xTB valence wavefunctions!
            for (const char* titleLine : {
                     " All-electron Be2+ single point on xTB geometry",
                     " B3LYP single point on geometry generated by xTB",
                     " All-electron Be2+ on structure created by xTB"}) {
                const std::string beOnXtbGeomMolden =
                    std::string("[Molden Format]\n[Title]\n") + titleLine + "\n"
                    "[Atoms] Angs\nBe 1 4 0.0 0.0 0.0\n[GTO]\n 1 0\n s 1 1.00\n 4.000000 1.000000\n\n"
                    "[MO]\n Ene= -5.50\n Spin= Alpha\n Occup= 2.000000\n 1 1.000000\n";
                WavefunctionData beTitleWfn;
                QVERIFY(WavefunctionPluginRegistry::parseMoldenText(beOnXtbGeomMolden, beTitleWfn));
                QCOMPARE(beTitleWfn.charge, +2);
                Mol3DDocument beTitleDoc = WavefunctionPluginRegistry::documentFromWavefunction(beTitleWfn);
                QVERIFY(std::abs(beTitleDoc.atoms[0].partialCharge - 2.0) < 1e-4);
            }

            // ORCA ghost basis center (ZA = 0.0000) must contribute ZERO nuclear charge to both CPU and GPU Coulomb ESP!
            const std::string orcaGhostOut =
                "BASIS SET IN INPUT FORMAT\n-------------------------\n"
                "# Basis set for element He\nNewGTO He\nS 1\n1 2.000000 1.000000\nend\n"
                "# Basis set for element H\nNewGTO H\nS 1\n1 1.000000 1.000000\nend\n----\n"
                "CARTESIAN COORDINATES (A.U.)\n----------------------------\n"
                "  NO LB      ZA    FRAG     MASS         X           Y           Z\n"
                "   0 He    2.0000    0     4.0026      0.0000      0.0000      0.0000\n"
                "   1 H:    0.0000    0     0.0000      0.0000      0.0000      6.0000\n\n"
                "MOLECULAR ORBITALS\n------------------\n"
                "                      0\n                  -0.9180\n                   2.0000\n                  --------\n"
                "  0He  1s        1.000000\n"
                "  1H:  1s        0.000000\n";
            WavefunctionData ghostWfn;
            QVERIFY(WavefunctionPluginRegistry::parseOrcaOutWavefunctionText(orcaGhostOut, ghostWfn));
            QCOMPARE(ghostWfn.effectiveNuclearCharges.size(), size_t(2));
            QVERIFY(std::abs(ghostWfn.effectiveNuclearCharges[1]) < 1e-12);
            GridBuildOptions ghostGridOpts;
            ghostGridOpts.targetAxisPoints = 64;
            ghostGridOpts.paddingBohr = 5.2;
            VolumetricGrid3D ghostRho = OrbitalCpuEvaluator::makeAlignedSamplingGrid(ghostWfn, ghostGridOpts);
            QVERIFY(OrbitalCpuEvaluator::evaluateElectronDensity(ghostWfn, false, ghostRho));
            // Probe 1.0 Bohr from the ghost H: center (at z = 7.0 Bohr): neutral He at z = 0 has V ~ 0, ghost H: has ZA = 0!
            SurfaceVertex3D ghostProbe{};
            ghostProbe.posAngstrom = {0.0f, 0.0f, float(7.0 * kBohrToAngstrom)};
            auto ghostCpuEsp = OrbitalCpuEvaluator::evaluateWavefunctionCoulombEspAtVertices(ghostWfn, ghostRho, {ghostProbe});
            QCOMPARE(ghostCpuEsp.size(), size_t(1));
            QVERIFY2(std::abs(ghostCpuEsp[0]) < 0.02f,
                     qPrintable(QStringLiteral("Ghost H: leaked nuclear charge into CPU ESP: %1 a.u.").arg(ghostCpuEsp[0])));
            if (VulkanOrbitalCompute::instance().isAvailable()) {
                std::vector<float> ghostGpuEsp;
                QVERIFY(VulkanOrbitalCompute::instance().evaluateWavefunctionCoulombEspGpu(
                    ghostWfn, ghostRho, {ghostProbe}, ghostGpuEsp));
                QCOMPARE(ghostGpuEsp.size(), size_t(1));
                QVERIFY2(std::abs(ghostGpuEsp[0]) < 0.02f,
                         qPrintable(QStringLiteral("Ghost H: leaked nuclear charge into GPU ESP: %1 a.u.").arg(ghostGpuEsp[0])));
            }

            // Large-basis (> 4096 AOs) untitled ORCA-style He Molden fixture (alpha = 4.0 + 4096 unused AOs):
            // shell-row-blocked verification must detect non-unit standard-Molden norm, select ORCA radial convention,
            // and produce neutral Mulliken charge 0.000000 (never -6.127185)!
            {
                std::ostringstream bigMolden;
                bigMolden.imbue(std::locale::classic());
                bigMolden << "[Molden Format]\n[Atoms] AU\n"
                          << "He 1 2 0.0 0.0 0.0\n"
                          << "H  2 1 0.0 0.0 25.0\n"
                          << "[GTO]\n 1 0\n s 1 1.00\n 4.0000000000 "
                          << std::fixed << std::setprecision(10) << BasisConventions::radialNormalizerKL(0, 4.0) << "\n\n"
                          << " 2 0\n";
                for (int s = 0; s < 4096; ++s) {
                    bigMolden << " s 1 1.00\n 1.0000000000 "
                              << BasisConventions::radialNormalizerKL(0, 1.0) << "\n";
                }
                bigMolden << "\n[MO]\n Ene= -0.92\n Spin= Alpha\n Occup= 2.0\n 1 1.0000000000\n";
                for (int ao = 2; ao <= 4097; ++ao) {
                    bigMolden << " " << ao << " 0.0\n";
                }
                WavefunctionData bigHeWfn;
                QVERIFY(WavefunctionPluginRegistry::parseMoldenText(bigMolden.str(), bigHeWfn));
                QCOMPARE(bigHeWfn.totalBasisFunctions, 4097);
                QVERIFY(bigHeWfn.quality.verified);
                Mol3DDocument bigHeDoc = WavefunctionPluginRegistry::documentFromWavefunction(bigHeWfn);
                QVERIFY(bigHeDoc.atoms[0].hasPartialCharge);
                QVERIFY2(std::abs(bigHeDoc.atoms[0].partialCharge) < 1.0e-4,
                         qPrintable(QStringLiteral("Large-basis untitled ORCA He Mulliken charge=%1 (expected 0.0)")
                                        .arg(bigHeDoc.atoms[0].partialCharge, 0, 'f', 6)));
            }
        }
    }

    void testOrcaHessianDiskFileAndSiblingMasses() {
        QTemporaryDir tmpDir;
        if (!tmpDir.isValid()) {
            QSKIP("Filesystem is read-only; skipping disk .hess I/O slot (covered in-memory above).");
        }
        WavefunctionData wfnH2o;
        QVERIFY(WavefunctionPluginRegistry::parseGaussianFchkText(makeWaterSto3gFchkText(), wfnH2o));
        std::ostringstream hessOss;
        hessOss.imbue(std::locale::classic());
        hessOss << std::fixed << std::setprecision(10);
        hessOss << "\n$orca_hessian_file\n\n$atoms\n3\n";
        const char* syms[3] = {"O", "H", "H"};
        const double customMasses[3] = {15.99491462, 2.01410178, 2.01410178}; // D2O masses in sibling .hess!
        for (int a = 0; a < 3; ++a) {
            hessOss << " " << syms[a] << "  " << customMasses[a]
                    << "  " << wfnH2o.nuclearCoordsBohr[size_t(a)].x
                    << "  " << wfnH2o.nuclearCoordsBohr[size_t(a)].y
                    << "  " << wfnH2o.nuclearCoordsBohr[size_t(a)].z << "\n";
        }
        hessOss << "\n$hessian\n9\n";
        for (int colStart = 0; colStart < 9; colStart += 5) {
            int colEnd = std::min(9, colStart + 5);
            hessOss << "        ";
            for (int c = colStart; c < colEnd; ++c) hessOss << std::setw(12) << c;
            hessOss << "\n";
            for (int r = 0; r < 9; ++r) {
                hessOss << std::setw(6) << r << "  ";
                for (int c = colStart; c < colEnd; ++c) {
                    hessOss << std::setw(18) << wfnH2o.cartesianHessian.hessianMatrixEhBohr2[size_t(r * 9 + c)];
                }
                hessOss << "\n";
            }
        }
        hessOss << "\n$end\n";

        const QString hessPath = tmpDir.filePath(QStringLiteral("sibling_d2o.hess"));
        {
            QFile hf(hessPath);
            QVERIFY(hf.open(QIODevice::WriteOnly));
            const QByteArray bytes = QByteArray::fromStdString(hessOss.str());
            QCOMPARE(hf.write(bytes), qint64(bytes.size()));
        }
        const QString outPath = tmpDir.filePath(QStringLiteral("sibling_d2o.out"));
        {
            std::ostringstream outOss;
            outOss.imbue(std::locale::classic());
            outOss << std::fixed << std::setprecision(8)
                   << "                                 * O   R   C   A *\n"
                   << "CARTESIAN COORDINATES (ANGSTROEM)\n---------------------------------\n";
            for (int a = 0; a < 3; ++a) {
                Vec3d pAng = wfnH2o.nuclearCoordsBohr[size_t(a)] * kBohrToAngstrom;
                outOss << "  " << syms[a] << "  " << pAng.x << "  " << pAng.y << "  " << pAng.z << "\n";
            }
            outOss << "\nFINAL SINGLE POINT ENERGY      -74.96590119\n";
            QFile of(outPath);
            QVERIFY(of.open(QIODevice::WriteOnly));
            const QByteArray bytes = QByteArray::fromStdString(outOss.str());
            QCOMPARE(of.write(bytes), qint64(bytes.size()));
        }

        Mol3DDocument loadedOrca;
        std::string err;
        QVERIFY2(QmIo::loadStructureFile(outPath.toStdString(), loadedOrca, &err), err.c_str());
        QVERIFY(loadedOrca.cartesianHessian.valid);
        QCOMPARE(loadedOrca.normalModes.size(), size_t(3));
        // Sibling .hess Deuterium masses MUST be committed onto loadedOrca.atoms!
        QVERIFY(std::abs(loadedOrca.atoms[1].effectiveMassAmu() - 2.01410178) < 1e-5);
        QVERIFY(std::abs(loadedOrca.atoms[2].effectiveMassAmu() - 2.01410178) < 1e-5);
    }

    void testGhostAtomsHydrogenToolsZMatrixAnd22KeqcSuite() {
        // 1. Exact user screenshot case: Ethane (C2H6) + Tetrahedral N (Z=7, 4 Hs) with Double Bond (2.0), linkAtomIndex = 0 (N)
        {
            Mol3DDocument ethane = Builder3DOps::makeElementFragment(6, ElementCoordGeometry::Tetrahedral, 1.0).fragmentDoc;
            auto meFrag = Builder3DOps::makeElementFragment(6, ElementCoordGeometry::Tetrahedral, 1.0);
            QVERIFY(Builder3DOps::spliceFragmentOntoDocument(ethane, 1, meFrag));
            QCOMPARE(ethane.atoms.size(), size_t(8)); // C2H6

            BuilderFragment3D nTetDouble = Builder3DOps::makeElementFragment(7, ElementCoordGeometry::Tetrahedral, 2.0);
            nTetDouble.linkAtomIndex = 0; // Direct skeletal N link point (as in user screenshot!)
            QVERIFY(Builder3DOps::spliceFragmentOntoDocument(ethane, 0, nTetDouble));
            QCOMPARE(ethane.atoms.size(), size_t(10)); // CH3-CH=NH3 (10 atoms: preserves tetrahedral N coordination without valence blocking!)

            // Hydrogen tools: strip all H -> 3 heavy atoms (C-C=N), re-add open-valence H preserving heavy coords, then +1 H unrestricted
            const Vec3d c0Before = ethane.atoms[0].pos;
            int stripped = Builder3DOps::removeHydrogens(ethane);
            QCOMPARE(stripped, 7);
            QCOMPARE(ethane.atoms.size(), size_t(3));
            int addedBack = Builder3DOps::addHydrogensValenceFill(ethane, {}, true);
            QVERIFY(addedBack >= 5);
            QVERIFY((ethane.atoms[0].pos - c0Before).norm() < 1e-9); // Heavy-atom skeleton strictly preserved!
            int extraH = Builder3DOps::appendSingleHydrogenUnrestricted(ethane, 0, 1.0);
            QVERIFY(extraH >= 0);
            QVERIFY(Builder3DOps::cleanHydrogensOnly(ethane) > 0);
        }

        // 2. Ghost Atoms (`Bq` NICS(0) & NICS(1) probes + `C-Bq` BSSE basis ghost + `X` dummy) + Vulkan 3D scene & G16/ORCA round-trip
        {
            BuilderFragment3D bz;
            for (const auto& f : Builder3DOps::builtinFragmentLibrary()) {
                if (f.id == "ring_benzene") { bz = f; break; }
            }
            Mol3DDocument nicsDoc = bz.fragmentDoc; // Benzene in XY plane centered at (0,0,0)
            std::vector<int> ring6 = {0, 1, 2, 3, 4, 5};
            int bq0 = Builder3DOps::addCentroidProbeAtom(nicsDoc, ring6, true);
            QVERIFY(bq0 >= 0);
            QCOMPARE(nicsDoc.atoms[size_t(bq0)].atomicNumber, 0);
            QVERIFY(nicsDoc.atoms[size_t(bq0)].isGhost);
            QVERIFY(nicsDoc.atoms[size_t(bq0)].pos.norm() < 1e-2);

            auto bq1Pair = Builder3DOps::addNormalOffsetGhostProbes(nicsDoc, ring6, 1.0, true);
            QCOMPARE(bq1Pair.size(), size_t(2));
            double dPlus = (nicsDoc.atoms[size_t(bq1Pair[0])].pos - nicsDoc.atoms[size_t(bq0)].pos).norm();
            double dMinus = (nicsDoc.atoms[size_t(bq1Pair[1])].pos - nicsDoc.atoms[size_t(bq0)].pos).norm();
            QVERIFY(std::abs(dPlus - 1.0) < 1e-6 && std::abs(dMinus - 1.0) < 1e-6);

            // Toggle C1 to basis-carrying ghost `C-Bq`
            QCOMPARE(Builder3DOps::toggleBasisGhostAtoms(nicsDoc, {0}), 1);
            QCOMPARE(nicsDoc.atoms[0].displaySymbol(), std::string("C-Bq"));

            // Ensure `Bq` spheres are emitted in 3D render batches and do not crash UFF or EHT!
            gpu3d::Mol3DCameraState cam;
            cam.fitToDocument(nicsDoc);
            gpu3d::Mol3DBuildOptions vOpts;
            gpu3d::Mol3DRenderBatch batch;
            gpu3d::Mol3DSceneBatchBuilder::buildSceneBatch(nicsDoc, nullptr, cam, QSize(800, 600), vOpts, false, batch);
            QCOMPARE(batch.spheres.size(), nicsDoc.atoms.size());
            auto ehtRes = ExtendedHuckelSolver::computePreview(nicsDoc);
            QVERIFY(ehtRes.success);

            // Gaussian `.gjf` & ORCA `.inp` round-trip with `Bq` and `C-Bq` / `DA` and `C:`
            QmJobSpec gSpec;
            gSpec.engine = QmEngineTarget::Gaussian16;
            gSpec.jobKind = QmJobKind::NmrShielding;
            std::string gjf = QmIo::generateGaussianInput(nicsDoc, gSpec);
            QVERIFY(gjf.find("Bq") != std::string::npos);
            QVERIFY(gjf.find("C-Bq") != std::string::npos);
            Mol3DDocument parsedGjf;
            std::string err;
            QVERIFY2(QmIo::parseGaussianInputText(gjf, parsedGjf, &err), err.c_str());
            QCOMPARE(parsedGjf.atoms.size(), nicsDoc.atoms.size());
            QCOMPARE(parsedGjf.atoms[size_t(bq0)].displaySymbol(), std::string("Bq"));
            QCOMPARE(parsedGjf.atoms[0].displaySymbol(), std::string("C-Bq"));

            QmJobSpec oSpec;
            oSpec.engine = QmEngineTarget::Orca6;
            oSpec.jobKind = QmJobKind::NmrShielding;
            std::string inp = QmIo::generateOrcaInput(nicsDoc, oSpec);
            QVERIFY(inp.find("DA") != std::string::npos);
            QVERIFY(inp.find("C:") != std::string::npos);
            Mol3DDocument parsedInp;
            QVERIFY2(QmIo::parseOrcaInputText(inp, parsedInp, &err), err.c_str());
            QCOMPARE(parsedInp.atoms.size(), nicsDoc.atoms.size());
            QCOMPARE(parsedInp.atoms[size_t(bq0)].displaySymbol(), std::string("Bq"));
            QCOMPARE(parsedInp.atoms[0].displaySymbol(), std::string("C-Bq"));
        }

        // 3. Internal Coordinate (Z-Matrix) Perception, In-Frame NeRF Reconstruction & Gaussian/ORCA Z-Matrix Round-Trip
        {
            Mol3DDocument h2o2;
            h2o2.addAtom(8, {0.000,  0.000, 0.000});
            h2o2.addAtom(8, {0.000,  0.000, 1.450});
            h2o2.addAtom(1, {0.890,  0.000, -0.380});
            h2o2.addAtom(1, {0.420,  0.790, 1.830});
            h2o2.perceiveBondsFromDistances(1.24);

            auto zrows = QmIo::buildZMatrixFromDocument(h2o2);
            QCOMPARE(zrows.size(), size_t(4));
            std::vector<Vec3d> reconPos;
            std::string err;
            QVERIFY2(QmIo::reconstructPositionsFromZMatrix(zrows, reconPos, &h2o2, &err), err.c_str());
            for (size_t i = 0; i < 4; ++i) {
                QVERIFY2((reconPos[i] - h2o2.atoms[i].pos).norm() < 1e-6,
                         "In-frame Z-Matrix NeRF reconstruction drifted from original Cartesian coordinates!");
            }

            // Export Gaussian symbolic Z-Matrix `.gjf` & ORCA `* gzmt` `.inp` and verify exact Kabsch SO(3) distance invariance!
            QmJobSpec zmGSpec;
            zmGSpec.engine = QmEngineTarget::Gaussian16;
            zmGSpec.useInternalZMatrix = true;
            std::string zmGjf = QmIo::generateGaussianInput(h2o2, zmGSpec);
            QVERIFY(zmGjf.find("B1") != std::string::npos && zmGjf.find("D1") != std::string::npos);
            Mol3DDocument fromZmGjf;
            QVERIFY2(QmIo::parseGaussianInputText(zmGjf, fromZmGjf, &err), err.c_str());
            QCOMPARE(fromZmGjf.atoms.size(), size_t(4));
            auto kabG = solveProperKabschSO3(fromZmGjf.snapshotPositions(), h2o2.snapshotPositions());
            QVERIFY(kabG.valid && kabG.rmsd < 1e-5);

            QmJobSpec zmOSpec;
            zmOSpec.engine = QmEngineTarget::Orca6;
            zmOSpec.useInternalZMatrix = true;
            std::string zmInp = QmIo::generateOrcaInput(h2o2, zmOSpec);
            QVERIFY(zmInp.find("* gzmt") != std::string::npos);
            Mol3DDocument fromZmInp;
            QVERIFY2(QmIo::parseOrcaInputText(zmInp, fromZmInp, &err), err.c_str());
            auto kabO = solveProperKabschSO3(fromZmInp.snapshotPositions(), h2o2.snapshotPositions());
            QVERIFY(kabO.valid && kabO.rmsd < 1e-4);

            // Verify Z-Matrix frozen-atom & isotope/dummy preservation, XYZ ghost round-trip, element transmutation,
            // bent water Fill-H, and reordered fragmentChargeMult preservation:
            {
                Mol3DDocument dIso = h2o2;
                dIso.atoms[0].frozen = true;
                dIso.atoms[2].isotope = 2; // Deuterium
                int xIdx = dIso.addAtom(0, {0.0, 0.0, 0.725}); // X dummy (`isGhost == false`)
                dIso.atoms[size_t(xIdx)].isGhost = false;
                int bqIdx = dIso.addAtom(0, {1.2, 0.0, 0.725}); // Bq ghost (`isGhost == true`)
                dIso.atoms[size_t(bqIdx)].isGhost = true;

                QmJobSpec gZm;
                gZm.engine = QmEngineTarget::Gaussian16;
                gZm.useInternalZMatrix = true;
                std::string gZmTxt = QmIo::generateGaussianInput(dIso, gZm);
                Mol3DDocument gZmParsed;
                QVERIFY2(QmIo::parseGaussianInputText(gZmTxt, gZmParsed, &err), err.c_str());
                QVERIFY(gZmParsed.atoms[0].frozen);
                QCOMPARE(gZmParsed.atoms[2].isotope, 2);
                QCOMPARE(gZmParsed.atoms[size_t(xIdx)].displaySymbol(), std::string("X"));
                QCOMPARE(gZmParsed.atoms[size_t(bqIdx)].displaySymbol(), std::string("Bq"));

                QmJobSpec oZm;
                oZm.engine = QmEngineTarget::Orca6;
                oZm.useInternalZMatrix = true;
                std::string oZmTxt = QmIo::generateOrcaInput(dIso, oZm);
                Mol3DDocument oZmParsed;
                QVERIFY2(QmIo::parseOrcaInputText(oZmTxt, oZmParsed, &err), err.c_str());
                QCOMPARE(oZmParsed.atoms[2].isotope, 2);
                QCOMPARE(oZmParsed.atoms[size_t(xIdx)].displaySymbol(), std::string("X"));
                QCOMPARE(oZmParsed.atoms[size_t(bqIdx)].displaySymbol(), std::string("Bq"));

                std::string xyzTxt = QmIo::writeXyzString(dIso, true);
                Mol3DDocument xyzParsed;
                QVERIFY2(QmIo::parseXyzText(xyzTxt, xyzParsed, &err), err.c_str());
                QCOMPARE(xyzParsed.atoms.size(), size_t(5)); // 4 physical + 1 Bq (X dummy omitted)
                QCOMPARE(xyzParsed.atoms.back().displaySymbol(), std::string("Bq"));

                // Transmute 13CH4 carbon -> Bent O (Z=8, linkAtomIndex=1 is H, MUST transmute to O and clear 13C isotope!)
                Mol3DDocument ch4 = Builder3DOps::makeElementFragment(6, ElementCoordGeometry::Tetrahedral, 1.0).fragmentDoc;
                ch4.atoms[0].isotope = 13;
                BuilderFragment3D bentO = Builder3DOps::makeElementFragment(8, ElementCoordGeometry::Bent, 1.0);
                bentO.transmuteTargetElementOnly = true;
                QVERIFY(Builder3DOps::spliceFragmentOntoDocument(ch4, 0, bentO));
                QCOMPARE(ch4.atoms[0].atomicNumber, 8);
                QCOMPARE(ch4.atoms[0].isotope, 0);

                // Bare oxygen + Fill H MUST relax to bent H2O (~104.5 deg), NEVER stuck at 180 deg!
                Mol3DDocument bareO;
                bareO.addAtom(8, {0.0, 0.0, 0.0});
                QCOMPARE(Builder3DOps::addHydrogensValenceFill(bareO, {}, true), 2);
                double hohDeg = bareO.bondAngleDeg(1, 0, 2);
                QVERIFY2(hohDeg > 95.0 && hohDeg < 118.0, "Water H-O-H angle stuck at linear 180 deg after Fill H!");

                // Reordered fragmentChargeMult preservation across assignFragmentIdsByConnectivity
                Mol3DDocument cpDoc;
                int a0 = cpDoc.addAtom(9, {0.0, 0.0, 0.0});
                int a1 = cpDoc.addAtom(11, {2.5, 0.0, 0.0});
                cpDoc.atoms[size_t(a0)].fragmentId = 2;
                cpDoc.atoms[size_t(a1)].fragmentId = 1;
                cpDoc.fragmentChargeMult[2] = {-1, 1};
                cpDoc.fragmentChargeMult[1] = {+1, 1};
                Builder3DOps::assignFragmentIdsByConnectivity(cpDoc);
                QCOMPARE(cpDoc.atoms[size_t(a0)].fragmentId, 1);
                QCOMPARE(cpDoc.atoms[size_t(a1)].fragmentId, 2);
                QCOMPARE(cpDoc.fragmentChargeMult[1].first, -1);
                QCOMPARE(cpDoc.fragmentChargeMult[2].first, +1);
            }
        }

        // 4. Real-World `22KEQC` Gaussian Archive Verification (Z-Matrix scans, Dummy `X`, QST2, Rigid/Relaxed PES Scan, HPC IRC)
        const QString keqcRoot = QStringLiteral("/Users/jim/box/workshop/22KEQC/file");
        if (QFileInfo::exists(keqcRoot)) {
            std::string err;
            Mol3DDocument dZmat1, dZmat2, dZrCp, dNh3Clf, dQst2, dRigidScan, dButaneOut, dAr2Out, dOh2Irc, dHpcIrc;
            QVERIFY2(QmIo::loadStructureFile((keqcRoot + QStringLiteral("/scan/H2O2_1D_G16.gjf")).toStdString(), dZmat1, &err), err.c_str());
            QCOMPARE(dZmat1.atoms.size(), size_t(4));

            QVERIFY2(QmIo::loadStructureFile((keqcRoot + QStringLiteral("/scan/exercise/butane_relax.gjf")).toStdString(), dZmat2, &err), err.c_str());
            QCOMPARE(dZmat2.atoms.size(), size_t(14)); // C4H10

            QVERIFY2(QmIo::loadStructureFile((keqcRoot + QStringLiteral("/06_practice/pp028_1.gjf")).toStdString(), dNh3Clf, &err), err.c_str());
            QCOMPARE(dNh3Clf.bonds.size(), size_t(4)); // Authoritative geom=connectivity: 3 N-H + 1 Cl-F, NO spurious N-Cl bond!

            QVERIFY2(QmIo::loadStructureFile((keqcRoot + QStringLiteral("/06_practice/pp020_建立Zirconocene dichloride_标准.gjf")).toStdString(), dZrCp, &err), err.c_str());
            QCOMPARE(dZrCp.atoms.size(), size_t(25)); // Includes the 2 `X` Cp centroid dummy atoms!
            QVERIFY(dZrCp.findBondIndex(0, 23) >= 0 && dZrCp.findBondIndex(0, 24) >= 0); // Zn(0) bonded to Cl(23) & Cl(24)!

            QVERIFY2(QmIo::loadStructureFile((keqcRoot + QStringLiteral("/TS/butadiene_cyc_QST2.gjf")).toStdString(), dQst2, &err), err.c_str());
            QCOMPARE(dQst2.atoms.size(), size_t(10));
            QCOMPARE(dQst2.trajectory.size(), size_t(2)); // Reactant + Product frames with distinct explicit connectivity!
            QVERIFY(dQst2.trajectory[0].hasExplicitBonds && dQst2.trajectory[1].hasExplicitBonds);
            QCOMPARE(dQst2.trajectory[0].bonds.size(), size_t(9));  // Acyclic butadiene (9 bonds)
            QCOMPARE(dQst2.trajectory[1].bonds.size(), size_t(10)); // Cyclic cyclobutene product (10 bonds, 1-8 ring closure!)

            QVERIFY2(QmIo::loadStructureFile((keqcRoot + QStringLiteral("/scan/H2O2_1D.out")).toStdString(), dRigidScan, &err), err.c_str());
            QCOMPARE(dRigidScan.reactionPath.size(), size_t(19));
            QCOMPARE(dRigidScan.reactionPath.front().positions.size(), size_t(4));
            QCOMPARE(dRigidScan.reactionPath.back().positions.size(), size_t(4));

            QVERIFY2(QmIo::loadStructureFile((keqcRoot + QStringLiteral("/scan/exercise/butane_relax.out")).toStdString(), dButaneOut, &err), err.c_str());
            QCOMPARE(dButaneOut.reactionCoordUnitLabel, std::string("D9"));
            QVERIFY(dButaneOut.reactionPath.size() >= 10);
            QVERIFY(std::abs(dButaneOut.reactionPath[0].reactionCoord - 0.0) < 0.05);
            QVERIFY(std::abs(dButaneOut.reactionPath[1].reactionCoord - 18.0) < 0.05);

            QVERIFY2(QmIo::loadStructureFile((keqcRoot + QStringLiteral("/scan/exercise/Ar2.out")).toStdString(), dAr2Out, &err), err.c_str());
            QCOMPARE(dAr2Out.reactionPath.size(), size_t(21));
            QVERIFY(std::abs(dAr2Out.reactionPath.front().energyHartree - (-1054.77172)) < 1e-4);

            QVERIFY2(QmIo::loadStructureFile((keqcRoot + QStringLiteral("/IRC/exercise/O+H2/IRC.out")).toStdString(), dOh2Irc, &err), err.c_str());
            QVERIFY(!dOh2Irc.reactionPath.empty());
            bool foundExactCorrectedOh2 = false;
            for (const auto& pt : dOh2Irc.reactionPath) {
                if (!pt.positions.empty() && std::abs(pt.positions[0].x - 1.958964) < 1e-5) {
                    foundExactCorrectedOh2 = true;
                    break;
                }
            }
            QVERIFY2(foundExactCorrectedOh2, "Missing corrected CURRENT STRUCTURE IRC geometry (1.958964 A)!");

            QVERIFY2(QmIo::loadStructureFile((keqcRoot + QStringLiteral("/IRC/HCN.out")).toStdString(), dHpcIrc, &err), err.c_str());
            QCOMPARE(dHpcIrc.reactionPath.size(), size_t(21));
            QCOMPARE(dHpcIrc.reactionPath.front().positions.size(), size_t(3));
            QVERIFY(std::abs(dHpcIrc.reactionPath[10].reactionCoord) < 1e-6); // TS at center index 10!

            // Full recursive sweep across all .gjf / .out / .log / .fch / .fchk files in 22KEQC
            int gjfPass = 0, gjfGeomCheck = 0, gjfUnexpectedFail = 0;
            int outPass = 0, outNoGeomJob = 0, outUnexpectedFail = 0;
            int fchPass = 0, fchFail = 0;
            QDirIterator it(keqcRoot, QDir::Files, QDirIterator::Subdirectories);
            while (it.hasNext()) {
                const QString fp = it.next();
                const QString ext = QFileInfo(fp).suffix().toLower();
                if (ext == QStringLiteral("gjf") || ext == QStringLiteral("com")) {
                    Mol3DDocument doc;
                    std::string perr;
                    if (QmIo::loadStructureFile(fp.toStdString(), doc, &perr)) {
                        ++gjfPass;
                    } else {
                        QFile qf(fp);
                        QString raw;
                        if (qf.open(QIODevice::ReadOnly)) raw = QString::fromUtf8(qf.readAll());
                        if (raw.contains(QStringLiteral("geom=check"), Qt::CaseInsensitive) ||
                            raw.contains(QStringLiteral("geom=allcheck"), Qt::CaseInsensitive) ||
                            raw.contains(QStringLiteral("geom(check"), Qt::CaseInsensitive) ||
                            raw.contains(QStringLiteral("geom=(check"), Qt::CaseInsensitive) ||
                            raw.contains(QStringLiteral("geom=(allcheck"), Qt::CaseInsensitive)) {
                            ++gjfGeomCheck;
                        } else {
                            ++gjfUnexpectedFail;
                            qWarning() << "[22KEQC GJF FAIL]" << fp << "->" << QString::fromStdString(perr);
                        }
                    }
                } else if (ext == QStringLiteral("out") || ext == QStringLiteral("log")) {
                    Mol3DDocument doc;
                    std::string perr;
                    if (QmIo::loadStructureFile(fp.toStdString(), doc, &perr)) {
                        ++outPass;
                    } else {
                        QFile qf(fp);
                        QString head;
                        if (qf.open(QIODevice::ReadOnly)) head = QString::fromUtf8(qf.read(16384));
                        if (!head.contains(QStringLiteral("Entering Gaussian System"), Qt::CaseInsensitive) &&
                            !head.contains(QStringLiteral("Entering Link 1"), Qt::CaseInsensitive) &&
                            !head.contains(QStringLiteral("O   R   C   A"))) {
                            ++outNoGeomJob;
                        } else {
                            ++outUnexpectedFail;
                            qWarning() << "[22KEQC OUT FAIL]" << fp << "->" << QString::fromStdString(perr);
                        }
                    }
                } else if (ext == QStringLiteral("fch") || ext == QStringLiteral("fchk")) {
                    WavefunctionData wfn;
                    std::string perr;
                    if (WavefunctionPluginRegistry::instance().loadWavefunctionFile(fp.toStdString(), wfn, &perr)) {
                        ++fchPass;
                    } else {
                        ++fchFail;
                        qWarning() << "[22KEQC FCHK FAIL]" << fp << "->" << QString::fromStdString(perr);
                    }
                }
            }
            qInfo() << "[22KEQC Corpus Summary] GJF pass:" << gjfPass << "geom=check:" << gjfGeomCheck
                    << "unexpectedFail:" << gjfUnexpectedFail
                    << "| OUT pass:" << outPass << "nonQmOut:" << outNoGeomJob
                    << "unexpectedFail:" << outUnexpectedFail
                    << "| FCHK pass:" << fchPass << "fail:" << fchFail;
            QCOMPARE(gjfUnexpectedFail, 0);
            QCOMPARE(outUnexpectedFail, 0);
            QCOMPARE(fchFail, 0);
        }
    }

    void testUnifiedToolboxLassoLabelsAndColorPrefs() {
        auto& colorPrefs = Mol3DColorPreferences::instance();
        const auto savedColorSnap = colorPrefs.snapshot();

        // 1. Verify unified 4x4 icon floating toolbox, peer auto-sink windowing, adaptive resizing & zero QToolBar
        ui3d::Mol3DWorkbenchWindow wb(nullptr, true);
        QVERIFY2(wb.findChildren<QToolBar*>().isEmpty(),
                 "Mol3DWorkbenchWindow must not use QToolBar (prevents macOS `>>` QToolBarExtension overflow glitch over QVulkanWindow)");
        QDialog* toolbox = wb.builderToolboxWindow();
        QVERIFY(toolbox != nullptr);
        // Must be an independent peer window (`parentWidget == nullptr`, unpinned by default) so clicking main 3D window sinks it!
        QCOMPARE(toolbox->parentWidget(), nullptr);
        QVERIFY(!wb.isToolboxPinned());
        QVERIFY(!toolbox->windowFlags().testFlag(Qt::WindowStaysOnTopHint));
        for (QDialog* peerDlg : wb.floatingToolWindows()) {
            QCOMPARE(peerDlg->parentWidget(), nullptr);
            QVERIFY(!peerDlg->windowFlags().testFlag(Qt::WindowStaysOnTopHint));
        }

        // Pin toggle must dynamically set & clear WindowStaysOnTopHint
        wb.setToolboxPinned(true);
        QVERIFY(wb.isToolboxPinned());
        QVERIFY(toolbox->windowFlags().testFlag(Qt::WindowStaysOnTopHint));
        wb.setToolboxPinned(false);
        QVERIFY(!wb.isToolboxPinned());
        QVERIFY(!toolbox->windowFlags().testFlag(Qt::WindowStaysOnTopHint));

        // Adaptive resizing parity with 2D MainWindow (no giant rigid minimum size!)
        QVERIFY2(wb.minimumWidth() <= 600 && wb.minimumHeight() <= 460,
                 qPrintable(QStringLiteral("3D workbench minimumSize too rigid: %1x%2")
                                .arg(wb.minimumWidth()).arg(wb.minimumHeight())));
        wb.resize(620, 480);
        QVERIFY(wb.width() <= 640 && wb.height() <= 500);
        QVERIFY(toolbox->minimumWidth() <= 420 && toolbox->minimumHeight() <= 460);
        toolbox->resize(420, 480);
        QVERIFY(toolbox->width() <= 440 && toolbox->height() <= 500);
        toolbox->resize(900, 820);
        QVERIFY(toolbox->width() >= 880 && toolbox->height() >= 800);

        wb.onShowBuilderPalette();
        int iconTileCount = 0;
        int visualGeomBtnCount = 0;
        QToolButton* activeVisualGeomBtn = nullptr;
        for (auto* tb : toolbox->findChildren<QToolButton*>()) {
            if (tb->toolButtonStyle() == Qt::ToolButtonTextUnderIcon && !tb->icon().isNull()) {
                ++iconTileCount;
            } else if (tb->toolButtonStyle() == Qt::ToolButtonIconOnly && !tb->icon().isNull()) {
                ++visualGeomBtnCount;
                if (tb->styleSheet().contains(QStringLiteral("#E0F2FE"))) {
                    activeVisualGeomBtn = tb;
                }
            }
        }
        QCOMPARE(iconTileCount, 16); // Exact 4x4 rounded-square icon grid!
        QVERIFY2(visualGeomBtnCount >= 4,
                 qPrintable(QStringLiteral("Expected GV6-style visual coordination fragment buttons for Carbon, got %1")
                                .arg(visualGeomBtnCount)));
        // Regression test (Loop 1 P1-2): clicking the ALREADY-SELECTED coordination thumbnail from Delete mode MUST activate BuildSplice!
        QVERIFY(activeVisualGeomBtn != nullptr);
        wb.setToolMode(ui3d::Mol3DToolMode::DeleteAtomBond);
        QCOMPARE(wb.activeToolMode(), ui3d::Mol3DToolMode::DeleteAtomBond);
        activeVisualGeomBtn->click();
        QCOMPARE(wb.activeToolMode(), ui3d::Mol3DToolMode::BuildSplice);

        // Adaptive header geometry bounds check (Loop 1 P2-11 & Loop 2 #15): require scroll container, enforce <=582px viewport, zero horizontal clip in ZH+EN!
        for (auto langPref : {i18n::LanguagePreference::Chinese, i18n::LanguagePreference::English}) {
            const auto savedLang = i18n::preference();
            i18n::setPreference(langPref);
            ui3d::Mol3DWorkbenchWindow wbNarrow(nullptr, true);
            wbNarrow.resize(580, 440);
            wbNarrow.show();
            QCoreApplication::processEvents();
            auto* hdrScroll = qobject_cast<QScrollArea*>(wbNarrow.topHeaderScrollWidget());
            QVERIFY2(hdrScroll != nullptr, "Top header scroll area container must exist");
            const int vpW = hdrScroll->viewport()->width();
            QVERIFY2(vpW > 400 && vpW <= 582,
                     qPrintable(QStringLiteral("Expected narrow 580px header viewport width in (400, 582], got %1").arg(vpW)));
            for (QWidget* child : hdrScroll->widget()->findChildren<QWidget*>(QString(), Qt::FindDirectChildrenOnly)) {
                if (!child->isVisible()) continue;
                QVERIFY2(child->geometry().right() <= vpW + 2,
                         qPrintable(QStringLiteral("Top header control clipped horizontally: right=%1 > viewport=%2")
                                        .arg(child->geometry().right()).arg(vpW)));
            }
            wbNarrow.hide();
            i18n::setPreference(savedLang);
        }

        // 2. Verify Atom Label formatting (`C` for element label, `(7,C)` when file atom serial index is active on 7th atom)
        Mol3DDocument doc;
        // Place 8 atoms along X from -3.5 to +3.5 A; 7th atom (0-based index 6) is Carbon!
        const int zSeq[8] = {1, 6, 7, 8, 6, 1, 6, 1};
        for (int i = 0; i < 8; ++i) {
            Atom3D a;
            a.atomicNumber = zSeq[i];
            a.pos = {-3.5 + double(i) * 1.0, (i % 2 == 0) ? 0.35 : -0.35, 0.0};
            doc.atoms.push_back(a);
        }
        doc.perceiveBondsFromDistances(1.65);

        QCOMPARE(Mol3DSceneBatchBuilder::formatAtomViewportLabel(6, doc.atoms[6], false, false), QString());
        QCOMPARE(Mol3DSceneBatchBuilder::formatAtomViewportLabel(6, doc.atoms[6], true, false), QStringLiteral("C"));
        QCOMPARE(Mol3DSceneBatchBuilder::formatAtomViewportLabel(6, doc.atoms[6], false, true), QStringLiteral("(7,C)"));
        QCOMPARE(Mol3DSceneBatchBuilder::formatAtomViewportLabel(6, doc.atoms[6], true, true), QStringLiteral("(7,C)"));

        // 3. Verify Bulk Freehand Lasso Select, Bulk Lasso Deselect, Select All, Invert & Clear Selection
        wb.setDocument(doc, true);
        const QSize vpSz(800, 600);
        // Right-half lasso polygon (x in [400, 795], y in [5, 595]) encloses the 4 atoms with x > 0 (indices 4, 5, 6, 7)
        QPolygonF rightHalfLasso({QPointF(400, 5), QPointF(795, 5), QPointF(795, 595), QPointF(400, 595)});
        int addedRight = wb.applyLassoSelectionPolygon(rightHalfLasso, vpSz, /*deselectMode=*/false);
        QCOMPARE(addedRight, 4);
        QCOMPARE(wb.selectedAtoms().size(), size_t(4));

        wb.onSelectAllAtoms();
        QCOMPARE(wb.selectedAtoms().size(), size_t(8));

        int removedRight = wb.applyLassoSelectionPolygon(rightHalfLasso, vpSz, /*deselectMode=*/true);
        QCOMPARE(removedRight, 4);
        QCOMPARE(wb.selectedAtoms().size(), size_t(4));
        for (int idx : wb.selectedAtoms()) {
            QVERIFY(idx >= 0 && idx < 4); // Only left-half atoms remain!
        }

        wb.onInvertAtomSelection();
        QCOMPARE(wb.selectedAtoms().size(), size_t(4));
        for (int idx : wb.selectedAtoms()) {
            QVERIFY(idx >= 4 && idx < 8);
        }

        wb.onClearAtomSelection();
        QVERIFY(wb.selectedAtoms().empty());

        // 4. Verify Custom Label Color & Per-Element Color Preferences + HUD Overlay Rendering
        colorPrefs.setLabelColor({0.05f, 0.92f, 0.35f, 1.0f}, /*persist=*/false);
        colorPrefs.setLabelHaloEnabled(false, /*persist=*/false);
        colorPrefs.setCustomElementColor(6, false, {0.92f, 0.15f, 0.82f, 1.0f}, /*persist=*/false);
        QVERIFY(colorPrefs.hasCustomElementColor(6, false));

        ColorRGBA customC = Mol3DSceneBatchBuilder::atomColor(doc.atoms[6], Mol3DMaterialPreset::StudioMatte, false);
        QVERIFY(std::abs(customC.r - 0.92f) < 1e-3f && std::abs(customC.g - 0.15f) < 1e-3f && std::abs(customC.b - 0.82f) < 1e-3f);

        Mol3DCameraState cam;
        cam.fitToDocument(doc);
        Mol3DBuildOptions bOpts;
        bOpts.showAtomIndexLabels = true;
        bOpts.dpr = 2.0f;
        bOpts.lassoLogicalPoints = {QPointF(100, 100), QPointF(300, 100), QPointF(300, 300)};
        Mol3DRenderBatch batch;
        Mol3DSceneBatchBuilder::buildSceneBatch(doc, nullptr, cam, QSize(640, 480), bOpts, false, batch);
        QVERIFY(!batch.hudOverlayImage.isNull());

        QImage rendered = VulkanOffscreen3D::renderBatchToImage(batch, QSize(640, 480));
        QVERIFY(!rendered.isNull());
        int greenLabelPixels = 0;
        for (int y = 0; y < rendered.height(); ++y) {
            for (int x = 0; x < rendered.width(); ++x) {
                QColor px = rendered.pixelColor(x, y);
                if (px.green() > 190 && px.red() < 80 && px.blue() < 130) {
                    ++greenLabelPixels;
                }
            }
        }
        QVERIFY2(greenLabelPixels > 40,
                 qPrintable(QStringLiteral("Expected custom green `(7,C)` atom label pixels in rendered 3D image, got %1")
                                .arg(greenLabelPixels)));

        colorPrefs.resetAllElementColors(/*persist=*/false);
        QVERIFY(!colorPrefs.hasCustomElementColor(6, false));
        colorPrefs.restoreSnapshot(savedColorSnap, /*persist=*/false);
    }

    void testVmdGpuMaterialsCpkAndAdaptiveDialogs() {
        // 1. Build a compact 3D ethanol/ethane test document with 2 fragments and partial charges
        Mol3DDocument doc = Builder3DOps::makeElementFragment(6, ElementCoordGeometry::Tetrahedral).fragmentDoc;
        BuilderFragment3D ohFrag = Builder3DOps::makeElementFragment(8, ElementCoordGeometry::Bent);
        QVERIFY(Builder3DOps::spliceFragmentOntoDocument(doc, 1, ohFrag));
        Builder3DOps::assignFragmentIdsByConnectivity(doc);
        doc.atoms[0].partialCharge = +0.42;
        doc.atoms[5].partialCharge = -0.58;

        // 2. Verify VMD Classic cyan Carbon coloring, AtomIndex spectrum, Fragment categorical, and CPK / Lines radii
        ColorRGBA vmdC = Mol3DSceneBatchBuilder::atomColor(
            doc.atoms[0], Mol3DMaterialPreset::StudioMatte, false, Mol3DColoringMethod::ElementVmd, 0, int(doc.atoms.size()));
        QVERIFY2(vmdC.r < 0.35f && vmdC.g > 0.65f && vmdC.b > 0.65f,
                 "VMD Classic Carbon must be signature cyan");

        ColorRGBA idx0 = Mol3DSceneBatchBuilder::atomColor(
            doc.atoms[0], Mol3DMaterialPreset::StudioMatte, false, Mol3DColoringMethod::AtomIndex, 0, 10);
        ColorRGBA idx9 = Mol3DSceneBatchBuilder::atomColor(
            doc.atoms[0], Mol3DMaterialPreset::StudioMatte, false, Mol3DColoringMethod::AtomIndex, 9, 10);
        QVERIFY(std::abs(idx0.r - idx9.r) + std::abs(idx0.b - idx9.b) > 0.5f);

        const double rCpkDefault = Mol3DSceneBatchBuilder::atomDisplayRadius(6, Mol3DRepresentation::Cpk, 1.0f);
        const double rCpkBig = Mol3DSceneBatchBuilder::atomDisplayRadius(6, Mol3DRepresentation::Cpk, 1.5f);
        const double rLines = Mol3DSceneBatchBuilder::atomDisplayRadius(6, Mol3DRepresentation::Lines, 1.0f);
        QVERIFY(rCpkBig > rCpkDefault * 1.45);
        QVERIFY(rLines < rCpkDefault * 0.35);

        // 3. Verify exact-first Lines picking (Loop 1 P1-3) and selected-H visibility parity (Loop 1 P2-1)
        {
            Mol3DDocument pickDoc;
            Atom3D fgAtom; fgAtom.atomicNumber = 6; fgAtom.pos = {0.12, 0.0, 2.0};  // Foreground offset by 0.12 A
            Atom3D bgAtom; bgAtom.atomicNumber = 6; bgAtom.pos = {0.0,  0.0, -2.0}; // Background centered at click
            Atom3D selH;   selH.atomicNumber = 1;   selH.pos = {-1.8, 0.0, 0.0};    // Selected H when showHydrogens=false
            pickDoc.atoms = {fgAtom, bgAtom, selH};
            Mol3DCameraState orthoCam;
            orthoCam.orthographic = true;
            orthoCam.pivot = {0.0, 0.0, 0.0};
            orthoCam.distance = 8.0;
            const QSize vp(640, 480);
            QPointF bgPx;
            QVERIFY(orthoCam.worldToLogicalScreen(bgAtom.pos, vp, bgPx));
            // At Lines + min sphereScale (0.15 -> rendered radius 0.0054 A), clicking exact bgAtom center MUST pick bgAtom (1), NOT fgAtom (0)!
            int hitBg = Mol3DSceneBatchBuilder::pickAtom(
                pickDoc, orthoCam, bgPx, vp, Mol3DRepresentation::Lines, true, 0.15f);
            QCOMPARE(hitBg, 1);

            QPointF hPx;
            QVERIFY(orthoCam.worldToLogicalScreen(selH.pos, vp, hPx));
            std::vector<int> selList = {2};
            // Hidden H (not selected) is unpickable, while SELECTED H (retained visible by renderer) IS pickable!
            QCOMPARE(Mol3DSceneBatchBuilder::pickAtom(pickDoc, orthoCam, hPx, vp, Mol3DRepresentation::Cpk, false, 1.0f, nullptr), -1);
            QCOMPARE(Mol3DSceneBatchBuilder::pickAtom(pickDoc, orthoCam, hPx, vp, Mol3DRepresentation::Cpk, false, 1.0f, &selList), 2);

            // Loop 2 #1: In Lines Delete mode, direct bond midpoint hit MUST beat a 4px atom near-miss!
            Mol3DDocument delDoc;
            Atom3D bA; bA.atomicNumber = 6; bA.pos = {-1.5, 0.0, 0.0};
            Atom3D bB; bB.atomicNumber = 6; bB.pos = {+1.5, 0.0, 0.0};
            Atom3D nearAtom; nearAtom.atomicNumber = 6; nearAtom.pos = {0.0, 0.055, 0.0}; // ~4 px above bond midpoint (outside Lines atom radius, inside 7px slop)
            delDoc.atoms = {bA, bB, nearAtom};
            delDoc.bonds.push_back({1, 0, 1, 1.0, false, false});
            QPointF midPx;
            QVERIFY(orthoCam.worldToLogicalScreen({0.0, 0.0, 0.0}, vp, midPx));
            const Mol3DPickHit delHit = Mol3DSceneBatchBuilder::pickAtomOrBond(
                delDoc, orthoCam, midPx, vp, Mol3DRepresentation::Lines, true, 1.0f, 1.0f, true);
            QCOMPARE(delHit.kind, Mol3DPickHit::Kind::Bond);
            QCOMPARE(delHit.index, 0);
            QVERIFY(delHit.exact);

            // Loop 2 #4: At 0.25x bondRadiusScale, a BallAndStick double bond has two offset sticks with an empty central gap!
            Mol3DDocument dblDoc;
            Atom3D d0; d0.atomicNumber = 6; d0.pos = {-1.5, 0.0, 0.0};
            Atom3D d1; d1.atomicNumber = 6; d1.pos = {+1.5, 0.0, 0.0};
            Atom3D bgThruGap; bgThruGap.atomicNumber = 6; bgThruGap.pos = {0.0, 0.0, -2.5};
            dblDoc.atoms = {d0, d1, bgThruGap};
            dblDoc.bonds.push_back({1, 0, 1, 2.0, false, false});
            Mol3DCameraState closeOrtho = orthoCam;
            closeOrtho.distance = 3.0;
            QPointF gapPx;
            QVERIFY(closeOrtho.worldToLogicalScreen({0.0, 0.0, 0.0}, vp, gapPx));
            // Clicking through the empty central gap between double-bond sticks hits background atom 2 (NOT a phantom center stick)!
            const Mol3DPickHit gapHit = Mol3DSceneBatchBuilder::pickAtomOrBond(
                dblDoc, closeOrtho, gapPx, vp, Mol3DRepresentation::BallAndStick, true, 1.0f, 0.25f, true);
            QCOMPARE(gapHit.kind, Mol3DPickHit::Kind::Atom);
            QCOMPARE(gapHit.index, 2);
            QVERIFY(gapHit.exact);
            // Clicking directly on an offset stick hits double bond 0 exactly!
            Mol3DRenderBatch dblBatch;
            Mol3DBuildOptions dblOpts;
            dblOpts.representation = Mol3DRepresentation::BallAndStick;
            dblOpts.bondRadiusScale = 0.25f;
            dblOpts.showMultipleBonds = true;
            Mol3DSceneBatchBuilder::buildSceneBatch(dblDoc, nullptr, closeOrtho, vp, dblOpts, false, dblBatch);
            QCOMPARE(dblBatch.cylinders.size(), size_t(2)); // 2 offset sticks (each split-color cylinder)
            const auto& firstHalf = dblBatch.cylinders.front();
            Vec3d stickMid{double(firstHalf.p0x + firstHalf.p1x) * 0.5,
                           double(firstHalf.p0y + firstHalf.p1y) * 0.5,
                           double(firstHalf.p0z + firstHalf.p1z) * 0.5};
            QPointF stickPx;
            QVERIFY(closeOrtho.worldToLogicalScreen(stickMid, vp, stickPx));
            const Mol3DPickHit stickHit = Mol3DSceneBatchBuilder::pickAtomOrBond(
                dblDoc, closeOrtho, stickPx, vp, Mol3DRepresentation::BallAndStick, true, 1.0f, 0.25f, true);
            QCOMPARE(stickHit.kind, Mol3DPickHit::Kind::Bond);
            QCOMPARE(stickHit.index, 0);
            QVERIFY(stickHit.exact);

            // Loop 2 #6: Zooming inside a space-filling VDW sphere picks its visible interior exit hit, NOT a distant sphere behind it!
            Mol3DDocument insideDoc;
            Atom3D enclosing; enclosing.atomicNumber = 6; enclosing.pos = {0.0, 0.0, -0.5}; // VDW R=1.70 encloses eye at (0,0,0), exit at z=-2.2
            Atom3D behind;    behind.atomicNumber = 6;    behind.pos = {0.0, 0.0, -5.0};    // Entry at z=-3.3 (behind exit of atom 0!)
            insideDoc.atoms = {enclosing, behind};
            Mol3DCameraState insideCam;
            insideCam.orthographic = false;
            insideCam.pivot = {0.0, 0.0, -3.0};
            insideCam.distance = 3.0; // Camera eye at world (0,0,0) looking along -Z
            const int hitInside = Mol3DSceneBatchBuilder::pickAtom(
                insideDoc, insideCam, QPointF(vp.width() * 0.5, vp.height() * 0.5), vp,
                Mol3DRepresentation::VdwSpacefill, true, 1.0f);
            QCOMPARE(hitInside, 0);
        }

        // 4. Verify Vulkan 1.2 GPU shader UBO, analytical AO, single-pass translucent bond alpha, interleaved ordering, and fog on transparent PNG
        Mol3DCameraState cam;
        cam.fitToDocument(doc);
        const QSize sz(320, 240);

        auto renderGpuFixed = [&](Mol3DRepresentation rep, Mol3DSurfaceMaterial mat,
                                  Mol3DColoringMethod col, float fog, bool transparentBg,
                                  Mol3DRenderBatch& outBatch, OffscreenRender3DTelemetry& outTel) {
            Mol3DBuildOptions opts;
            opts.representation = rep;
            opts.surfaceMaterial = mat;
            opts.coloringMethod = col;
            opts.depthFogStrength = fog;
            opts.sphereScale = 1.15f;
            opts.bondRadiusScale = 1.10f;
            Mol3DSceneBatchBuilder::buildSceneBatch(doc, nullptr, cam, sz, opts, transparentBg, outBatch);
            return VulkanOffscreen3D::renderBatchToImage(outBatch, sz, &outTel);
        };

        Mol3DRenderBatch bAoChalky, bGoodsell, bGlass, bFogTrans;
        OffscreenRender3DTelemetry telChalky{}, telGoodsell{}, telGlass{}, telFog{};
        // Hold representation (`Cpk`) and coloring (`ElementCpk`) strictly constant to prove pure material shader differences on Vulkan GPU!
        QImage imgChalky = renderGpuFixed(Mol3DRepresentation::Cpk, Mol3DSurfaceMaterial::AOChalky,
                                          Mol3DColoringMethod::ElementCpk, 0.0f, false, bAoChalky, telChalky);
        QImage imgGoodsell = renderGpuFixed(Mol3DRepresentation::Cpk, Mol3DSurfaceMaterial::Goodsell,
                                            Mol3DColoringMethod::ElementCpk, 0.0f, false, bGoodsell, telGoodsell);
        QImage imgGlass = renderGpuFixed(Mol3DRepresentation::Cpk, Mol3DSurfaceMaterial::Glass,
                                         Mol3DColoringMethod::ElementCpk, 0.0f, false, bGlass, telGlass);
        QImage imgFogTrans = renderGpuFixed(Mol3DRepresentation::Cpk, Mol3DSurfaceMaterial::Opaque,
                                            Mol3DColoringMethod::ElementCpk, 0.85f, true, bFogTrans, telFog);

        QVERIFY(!imgChalky.isNull() && !imgGoodsell.isNull() && !imgGlass.isNull() && !imgFogTrans.isNull());
        QVERIFY2(telChalky.renderedOnVulkanGpu && telGoodsell.renderedOnVulkanGpu && telGlass.renderedOnVulkanGpu && telFog.renderedOnVulkanGpu,
                 "VMD material GPU test must execute on Vulkan 1.2 GPU renderer (not silently fall back to CPU)");

        // Analytical GPU AO must be enabled on AOChalky (`vmdMatParams1[1] > 0.7`) and produce per-atom AO values in [0.18, 1.0]
        QVERIFY(bAoChalky.ubo.vmdMatParams1[1] > 0.70f);
        QVERIFY(!bAoChalky.spheres.empty());
        for (const auto& sp : bAoChalky.spheres) {
            QVERIFY(sp.outlineScale >= 0.17f && sp.outlineScale <= 1.01f);
        }
        // Goodsell sets shadingMode == 1 (`vmdMatParams1[3]`), Glass sets opacity < 0.5, Fresnel transMode == 1, AND unified interleaved runs!
        QCOMPARE(int(std::lround(bGoodsell.ubo.vmdMatParams1[3])), 1);
        QVERIFY(bGlass.ubo.vmdMatParams0[2] < 0.55f);
        QVERIFY(bGlass.ubo.vmdMatParams1[2] > 0.5f);
        QVERIFY(isMoleculeBatchTranslucent(bGlass.ubo));
        QVERIFY2(!bGlass.translucentMoleculeRuns.empty(), "Translucent Glass batch must emit unified back-to-front draw runs");
        // Transparent PNG export MUST keep theme fog RGB in `bgAndFogColor.rgb` while clearing background to alpha=0 (Loop 1 P2-3)
        QVERIFY(bFogTrans.ubo.bgAndFogColor[0] > 0.8f && bFogTrans.ubo.bgAndFogColor[1] > 0.8f);
        QCOMPARE(imgFogTrans.pixelColor(2, 2).alpha(), 0);

        auto meanAbsDiff = [](const QImage& a, const QImage& b) {
            double acc = 0.0;
            const int n = a.width() * a.height();
            for (int y = 0; y < a.height(); ++y) {
                for (int x = 0; x < a.width(); ++x) {
                    const QColor ca = a.pixelColor(x, y);
                    const QColor cb = b.pixelColor(x, y);
                    acc += std::abs(ca.red() - cb.red()) + std::abs(ca.green() - cb.green()) + std::abs(ca.blue() - cb.blue());
                }
            }
            return acc / double(std::max(1, n * 3));
        };
        QVERIFY2(meanAbsDiff(imgChalky, imgGoodsell) > 0.8, "AOChalky and Goodsell GPU renders (fixed Cpk/ElementCpk) must visibly differ");
        QVERIFY2(meanAbsDiff(imgChalky, imgGlass) > 0.8, "AOChalky and Glass GPU renders (fixed Cpk/ElementCpk) must visibly differ");

        // 5. Isolated translucent bond alpha test (Loop 1 P1-5): exact single-pass 0.32 alpha (zero 2x double-blending -> 0.538 bug!)
        {
            Mol3DDocument bondDoc;
            Atom3D a0; a0.atomicNumber = 6; a0.pos = {-1.5, 0.0, 0.0};
            Atom3D a1; a1.atomicNumber = 6; a1.pos = {+1.5, 0.0, 0.0};
            bondDoc.atoms = {a0, a1};
            bondDoc.bonds.push_back({1, 0, 1, 1.0, false, false});
            Mol3DCameraState bCam;
            bCam.orthographic = true;
            bCam.pivot = {0.0, 0.0, 0.0};
            bCam.distance = 6.0;
            Mol3DBuildOptions bOpts;
            bOpts.representation = Mol3DRepresentation::Licorice;
            bOpts.surfaceMaterial = Mol3DSurfaceMaterial::Custom;
            bOpts.customMaterial = Mol3DCustomMaterialParams::forPreset(Mol3DSurfaceMaterial::Opaque, Mol3DMaterialPreset::StudioMatte);
            bOpts.customMaterial.opacity = 0.32f;
            bOpts.customMaterial.fresnelGlass = false;
            bOpts.bondRadiusScale = 1.4f;
            Mol3DRenderBatch bondBatch;
            Mol3DSceneBatchBuilder::buildSceneBatch(bondDoc, nullptr, bCam, QSize(240, 180), bOpts, true, bondBatch);
            // Keep ONLY the isolated cylinder so spheres don't overlap the center pixel
            bondBatch.spheres.clear();
            bondBatch.translucentMoleculeRuns = {{false, 0u, static_cast<uint32_t>(bondBatch.cylinders.size())}};
            OffscreenRender3DTelemetry bondTel{};
            QImage bondImg = VulkanOffscreen3D::renderBatchToImage(bondBatch, QSize(240, 180), &bondTel);
            QVERIFY(bondTel.renderedOnVulkanGpu);
            const int centerAlpha = bondImg.pixelColor(120, 90).alpha();
            // Expected ~0.32 * 255 = 82 (double-composited bug produced ~137!)
            QVERIFY2(centerAlpha >= 66 && centerAlpha <= 98,
                     qPrintable(QStringLiteral("Expected single-pass translucent bond alpha ~82 (0.32), got %1").arg(centerAlpha)));

            // Also verify software fallback produces clean single-stroke translucent midpoint alpha without bead overlap!
            QImage swBondImg = VulkanOffscreen3D::renderBatchSoftwareFallback(bondBatch, QSize(240, 180));
            const int swMidAlpha = swBondImg.pixelColor(120, 90).alpha();
            QVERIFY2(swMidAlpha >= 66 && swMidAlpha <= 98,
                     qPrintable(QStringLiteral("Expected single-stroke software bond alpha ~82 (0.32), got %1").arg(swMidAlpha)));

            // Verify opaque mesh BEHIND a translucent Glass sphere blends properly against a single-layer reference (Loop 1 P1-4 & Loop 2 #15)!
            Mol3DDocument emptyDoc;
            Mol3DDocument glassDoc;
            Atom3D frontN; frontN.atomicNumber = 7; frontN.pos = {0.0, 0.0, +1.5}; // Blue Nitrogen in front
            glassDoc.atoms = {frontN};
            IsosurfaceMesh3D backRedMesh;
            backRedMesh.positiveVertices = {
                {{-3.0f, -3.0f, -1.5f}, {0.0f, 0.0f, 1.0f}, {0.95f, 0.10f, 0.10f, 1.0f}},
                {{ 3.0f, -3.0f, -1.5f}, {0.0f, 0.0f, 1.0f}, {0.95f, 0.10f, 0.10f, 1.0f}},
                {{ 0.0f,  3.0f, -1.5f}, {0.0f, 0.0f, 1.0f}, {0.95f, 0.10f, 0.10f, 1.0f}},
            };
            backRedMesh.positiveIndices = {0, 1, 2};
            Mol3DBuildOptions gOpts;
            gOpts.representation = Mol3DRepresentation::VdwSpacefill;
            gOpts.surfaceMaterial = Mol3DSurfaceMaterial::Custom;
            gOpts.customMaterial = Mol3DCustomMaterialParams::forPreset(Mol3DSurfaceMaterial::Opaque, Mol3DMaterialPreset::StudioMatte);
            gOpts.customMaterial.opacity = 0.50f;
            gOpts.surfaceTranslucent = false; // Opaque mesh behind translucent Glass sphere!
            gOpts.surfaceOpacity = 1.0f;

            Mol3DRenderBatch refRedBatch;
            Mol3DSceneBatchBuilder::buildSceneBatch(emptyDoc, &backRedMesh, bCam, QSize(240, 180), gOpts, false, refRedBatch);
            OffscreenRender3DTelemetry refTel{};
            QImage refRedImg = VulkanOffscreen3D::renderBatchToImage(refRedBatch, QSize(240, 180), &refTel);
            QVERIFY(refTel.renderedOnVulkanGpu);
            const QColor refPx = refRedImg.pixelColor(120, 90);
            QVERIFY2(refPx.red() > 160 && refPx.blue() < 60 && refPx.green() < 60,
                     qPrintable(QStringLiteral("Reference opaque red mesh pixel unexpected: rgb(%1,%2,%3)")
                                    .arg(refPx.red()).arg(refPx.green()).arg(refPx.blue())));

            Mol3DRenderBatch gBatch;
            Mol3DSceneBatchBuilder::buildSceneBatch(glassDoc, &backRedMesh, bCam, QSize(240, 180), gOpts, false, gBatch);
            OffscreenRender3DTelemetry gTel{};
            QImage gImg = VulkanOffscreen3D::renderBatchToImage(gBatch, QSize(240, 180), &gTel);
            QVERIFY(gTel.renderedOnVulkanGpu);
            const QColor midPx = gImg.pixelColor(120, 90);
            // Must show true blue-over-red blend (blue jumps far above refPx, red stays strong, green stays well below white clear color!)
            QVERIFY2(midPx.blue() > refPx.blue() + 45 && midPx.red() > 65 && midPx.green() < 150,
                     qPrintable(QStringLiteral("Expected translucent blue sphere blended OVER opaque red mesh, got rgb(%1,%2,%3) vs ref rgb(%4,%5,%6)")
                                    .arg(midPx.red()).arg(midPx.green()).arg(midPx.blue())
                                    .arg(refPx.red()).arg(refPx.green()).arg(refPx.blue())));

            // Loop 2 #7: Rear translucent orbital mesh behind foreground Glass sphere MUST blend behind it, NOT over it!
            Mol3DBuildOptions tOpts = gOpts;
            tOpts.surfaceTranslucent = true;
            tOpts.surfaceOpacity = 0.55f;
            Mol3DRenderBatch rearMeshBatch;
            Mol3DSceneBatchBuilder::buildSceneBatch(glassDoc, &backRedMesh, bCam, QSize(240, 180), tOpts, true, rearMeshBatch);
            QVERIFY2(rearMeshBatch.translucentMeshBehindMolecule, "Rear translucent mesh behind Glass sphere must flag translucentMeshBehindMolecule");
            OffscreenRender3DTelemetry rearTel{};
            QImage rearImg = VulkanOffscreen3D::renderBatchToImage(rearMeshBatch, QSize(240, 180), &rearTel);
            QVERIFY(rearTel.renderedOnVulkanGpu);

            IsosurfaceMesh3D frontRedMesh = backRedMesh;
            for (auto& v : frontRedMesh.positiveVertices) v.posAngstrom.z = +3.5f;
            Mol3DRenderBatch frontMeshBatch;
            Mol3DSceneBatchBuilder::buildSceneBatch(glassDoc, &frontRedMesh, bCam, QSize(240, 180), tOpts, true, frontMeshBatch);
            QVERIFY(!frontMeshBatch.translucentMeshBehindMolecule);
            OffscreenRender3DTelemetry frontTel{};
            QImage frontImg = VulkanOffscreen3D::renderBatchToImage(frontMeshBatch, QSize(240, 180), &frontTel);
            QVERIFY(frontTel.renderedOnVulkanGpu);
            const QColor rearPx = rearImg.pixelColor(120, 90);
            const QColor frontPx = frontImg.pixelColor(120, 90);
            QVERIFY2(rearPx.blue() > frontPx.blue() + 18 && frontPx.red() > rearPx.red() + 18,
                     qPrintable(QStringLiteral("Rear vs front translucent mesh ordering failed: rear=rgb(%1,%2,%3) front=rgb(%4,%5,%6)")
                                    .arg(rearPx.red()).arg(rearPx.green()).arg(rearPx.blue())
                                    .arg(frontPx.red()).arg(frontPx.green()).arg(frontPx.blue())));

            // Loop 2 #10 & #11: Software fallback must honor ambient/diffuse/shininess AND render radially symmetric Fresnel Glass alpha!
            Mol3DDocument swDoc;
            Atom3D swC; swC.atomicNumber = 6; swC.pos = {0.0, 0.0, 0.0};
            swDoc.atoms = {swC};
            auto meanOpaqueLum = [](const QImage& img) {
                double sum = 0.0; int cnt = 0;
                for (int y = 0; y < img.height(); ++y) {
                    for (int x = 0; x < img.width(); ++x) {
                        const QColor c = img.pixelColor(x, y);
                        if (c.alpha() > 20) { sum += 0.299 * c.red() + 0.587 * c.green() + 0.114 * c.blue(); ++cnt; }
                    }
                }
                return cnt > 0 ? sum / double(cnt) : 0.0;
            };
            auto renderSwCustom = [&](const Mol3DCustomMaterialParams& mp, bool customLight, float azDeg) {
                Mol3DBuildOptions o;
                o.representation = Mol3DRepresentation::VdwSpacefill;
                o.surfaceMaterial = Mol3DSurfaceMaterial::Custom;
                o.customMaterial = mp;
                o.useCustomLightDir = customLight;
                o.lightAzimuthDeg = azDeg;
                o.lightElevationDeg = 5.0f;
                Mol3DRenderBatch b;
                Mol3DSceneBatchBuilder::buildSceneBatch(swDoc, nullptr, bCam, QSize(200, 200), o, true, b);
                return VulkanOffscreen3D::renderBatchSoftwareFallback(b, QSize(200, 200));
            };
            Mol3DCustomMaterialParams mpBase = Mol3DCustomMaterialParams::forPreset(Mol3DSurfaceMaterial::Opaque, Mol3DMaterialPreset::StudioMatte);
            mpBase.specular = 0.0f;
            Mol3DCustomMaterialParams mpLowAmb = mpBase;  mpLowAmb.ambient = 0.05f; mpLowAmb.diffuse = 0.40f;
            Mol3DCustomMaterialParams mpHighAmb = mpBase; mpHighAmb.ambient = 0.85f; mpHighAmb.diffuse = 0.40f;
            QVERIFY(meanOpaqueLum(renderSwCustom(mpHighAmb, false, 0.0f)) > meanOpaqueLum(renderSwCustom(mpLowAmb, false, 0.0f)) + 15.0);

            Mol3DCustomMaterialParams mpLowDiff = mpBase;  mpLowDiff.ambient = 0.10f; mpLowDiff.diffuse = 0.10f;
            Mol3DCustomMaterialParams mpHighDiff = mpBase; mpHighDiff.ambient = 0.10f; mpHighDiff.diffuse = 1.25f;
            QVERIFY(meanOpaqueLum(renderSwCustom(mpHighDiff, false, 0.0f)) > meanOpaqueLum(renderSwCustom(mpLowDiff, false, 0.0f)) + 15.0);

            Mol3DCustomMaterialParams mpWideSpec = mpBase;  mpWideSpec.specular = 1.0f; mpWideSpec.shininess = 8.0f;
            Mol3DCustomMaterialParams mpTightSpec = mpBase; mpTightSpec.specular = 1.0f; mpTightSpec.shininess = 140.0f;
            QVERIFY(meanAbsDiff(renderSwCustom(mpWideSpec, false, 0.0f), renderSwCustom(mpTightSpec, false, 0.0f)) > 0.5);

            Mol3DCustomMaterialParams mpGlass = Mol3DCustomMaterialParams::forPreset(Mol3DSurfaceMaterial::Glass, Mol3DMaterialPreset::StudioMatte);
            QImage swGlassPos = renderSwCustom(mpGlass, /*customLight=*/true, /*azDeg=*/+75.0f);
            QImage swGlassNeg = renderSwCustom(mpGlass, /*customLight=*/true, /*azDeg=*/-75.0f);
            // Sphere center is at (100.0, 100.0), radPx ~= 74 px: pixels x=33 (center 33.5) and x=166 (center 166.5) are equidistant (66.5 px)
            const int alphaCtr = swGlassPos.pixelColor(100, 100).alpha();
            const int alphaL = swGlassPos.pixelColor(33, 100).alpha();
            const int alphaR = swGlassPos.pixelColor(166, 100).alpha();
            const int alphaRNeg = swGlassNeg.pixelColor(166, 100).alpha();
            QVERIFY2(std::abs(alphaL - alphaR) <= 2 && std::abs(alphaR - alphaRNeg) <= 2 && alphaL > alphaCtr + 35,
                     qPrintable(QStringLiteral("Software Fresnel Glass alpha must be light-independent & rim-bright: center=%1 left=%2 right=%3 rightNeg=%4")
                                    .arg(alphaCtr).arg(alphaL).arg(alphaR).arg(alphaRNeg)));
        }

        // 6. Verify Workbench VMD API & adaptive resizing on all secondary 3D dialogs
        ui3d::Mol3DWorkbenchWindow wb(nullptr, true);
        wb.setRepresentation(Mol3DRepresentation::Cpk);
        wb.setSurfaceMaterial(Mol3DSurfaceMaterial::AOShiny);
        wb.setColoringMethod(Mol3DColoringMethod::ElementVmd);
        wb.setSphereAndBondScale(1.25f, 0.85f);
        QCOMPARE(wb.viewOptions().representation, Mol3DRepresentation::Cpk);
        QCOMPARE(wb.viewOptions().surfaceMaterial, Mol3DSurfaceMaterial::AOShiny);
        QCOMPARE(wb.viewOptions().coloringMethod, Mol3DColoringMethod::ElementVmd);
        QVERIFY(std::abs(wb.viewOptions().sphereScale - 1.25f) < 1e-4f);
        QVERIFY(std::abs(wb.viewOptions().bondRadiusScale - 0.85f) < 1e-4f);

        QDialog* rmDlg = wb.renderMaterialWindow();
        QVERIFY(rmDlg != nullptr);
        QCOMPARE(rmDlg->parentWidget(), nullptr);
        QVERIFY(rmDlg->minimumWidth() <= 400 && rmDlg->minimumHeight() <= 440);

        ui3d::AnalysisPlotsDialog plots(&doc, nullptr);
        QCOMPARE(plots.parentWidget(), nullptr);
        QVERIFY(plots.minimumWidth() <= 540 && plots.minimumHeight() <= 420);
        ui3d::QmInputDialog qm(doc, {0, 1}, QmEngineTarget::Gaussian16);
        QVERIFY(qm.minimumWidth() <= 580 && qm.minimumHeight() <= 460);
    }

    void test2DSymbolFormalChargeAndRadicalTo3D() {
        auto countElectrons3D = [](const Mol3DDocument& d) {
            int zSum = 0;
            for (const auto& a : d.atoms) {
                if (!a.isGhost && a.atomicNumber > 0) zSum += int(a.atomicNumber);
            }
            return zSum - d.netCharge;
        };

        // 1. Trivalent carbocation (CH3)3C + floating ⊕ -> C4H9+ (13 atoms, netCharge=+1, 32 e-, multiplicity=1)
        {
            ChemGraph g;
            const uint32_t c0 = g.addAtom({100.0f, 100.0f}, 6);
            g.addBond(c0, g.addAtom({100.0f,  85.6f}, 6), BondOrder::Single);
            g.addBond(c0, g.addAtom({ 87.5f, 107.2f}, 6), BondOrder::Single);
            g.addBond(c0, g.addAtom({112.5f, 107.2f}, 6), BondOrder::Single);
            ChemSymbolAnnotation sym;
            sym.kind = ChemSymbolKind::PlusCircle;
            sym.attachedAtomId = 0;
            sym.pos = {106.0f, 94.5f};
            g.addSymbol(sym);

            Build3DOptions opts;
            opts.optimizeWithUff = false;
            auto res = Builder2DTo3D::convertFrom2D(g, {}, opts);
            QVERIFY2(res.success, qPrintable(QString::fromStdString(res.errorMessage)));
            QCOMPARE(int(res.document.atoms.size()), 13); // 4 C + 9 H (NO phantom 10th H on C+!)
            QCOMPARE(res.document.netCharge, 1);
            QCOMPARE(res.document.spinMultiplicity, 1);
            QCOMPARE(countElectrons3D(res.document), 32);
        }

        // 2. Zwitterionic glycine +H3N-CH2-C(=O)O- with floating ⊕ and ⊖ -> C2H5NO2 (10 atoms, netCharge=0, 40 e-, mult=1)
        {
            ChemGraph g;
            const uint32_t nId = g.addAtom({ 85.6f, 100.0f}, 7);
            const uint32_t ca  = g.addAtom({100.0f, 100.0f}, 6);
            const uint32_t cc  = g.addAtom({114.4f, 100.0f}, 6);
            const uint32_t oxo = g.addAtom({121.6f,  87.5f}, 8);
            const uint32_t oNeg = g.addAtom({121.6f, 112.5f}, 8);
            g.findAtomMutable(nId)->explicitHydrogens = int8_t(3);
            g.findAtomMutable(oNeg)->explicitHydrogens = int8_t(0);
            g.addBond(nId, ca, BondOrder::Single);
            g.addBond(ca, cc, BondOrder::Single);
            g.addBond(cc, oxo, BondOrder::Double);
            g.addBond(cc, oNeg, BondOrder::Single);

            ChemSymbolAnnotation pSym;
            pSym.kind = ChemSymbolKind::PlusCircle;
            pSym.attachedAtomId = 0;
            pSym.pos = {79.5f, 94.0f};
            g.addSymbol(pSym);

            ChemSymbolAnnotation mSym;
            mSym.kind = ChemSymbolKind::MinusCircle;
            mSym.attachedAtomId = 0;
            mSym.pos = {128.0f, 116.5f};
            g.addSymbol(mSym);

            Build3DOptions opts;
            opts.optimizeWithUff = false;
            auto res = Builder2DTo3D::convertFrom2D(g, {}, opts);
            QVERIFY2(res.success, qPrintable(QString::fromStdString(res.errorMessage)));
            QCOMPARE(int(res.document.atoms.size()), 10); // 2 C + 1 N + 2 O + 5 H
            QCOMPARE(res.document.netCharge, 0);
            QCOMPARE(res.document.spinMultiplicity, 1);
            QCOMPARE(countElectrons3D(res.document), 40);
        }

        // 3. tert-Butyl radical (CH3)3C• -> C4H9• (13 atoms, netCharge=0, 33 e-, doublet spinMultiplicity=2)
        {
            ChemGraph g;
            const uint32_t c0 = g.addAtom({100.0f, 100.0f}, 6);
            g.addBond(c0, g.addAtom({100.0f,  85.6f}, 6), BondOrder::Single);
            g.addBond(c0, g.addAtom({ 87.5f, 107.2f}, 6), BondOrder::Single);
            g.addBond(c0, g.addAtom({112.5f, 107.2f}, 6), BondOrder::Single);
            ChemSymbolAnnotation sym;
            sym.kind = ChemSymbolKind::RadicalDot;
            sym.attachedAtomId = c0;
            sym.pos = {106.0f, 94.5f};
            g.addSymbol(sym);

            Build3DOptions opts;
            opts.optimizeWithUff = false;
            auto res = Builder2DTo3D::convertFrom2D(g, {}, opts);
            QVERIFY2(res.success, qPrintable(QString::fromStdString(res.errorMessage)));
            QCOMPARE(int(res.document.atoms.size()), 13);
            QCOMPARE(res.document.netCharge, 0);
            QCOMPARE(res.document.spinMultiplicity, 2);
            QCOMPARE(countElectrons3D(res.document), 33);

            // Subsequent 3D Add Hydrogens must NOT destroy the radical site by adding a 14th atom!
            QCOMPARE(Builder3DOps::addHydrogensValenceFill(res.document), 0);
            QCOMPARE(int(res.document.atoms.size()), 13);

            // Projecting back onto a fresh 2D graph preserves the radical dot and 0 extra implicit H!
            ChemGraph proj2D;
            QVERIFY(Builder2DTo3D::projectBackTo2D(res.document, proj2D, {100.0f, 100.0f}, 14.4f));
            int radSum2D = 0;
            for (const auto& a2 : proj2D.atoms()) {
                radSum2D += proj2D.effectiveAtomRadicalElectrons(a2.id);
                QCOMPARE(proj2D.implicitHydrogens(a2.id), 0);
            }
            QCOMPARE(radSum2D, 1);
        }

        // 4. Condensed carboxylate CH3-COO⊖ expands automatically during 2D->3D -> C2H3O2- (7 atoms, 32 e-, singlet)
        {
            ChemGraph g;
            const uint32_t cMe = g.addAtom({100.0f, 100.0f}, 6);
            const uint32_t cCoo = g.addAtom({114.4f, 100.0f}, 6);
            g.findAtomMutable(cCoo)->customLabel = "COO";
            g.addBond(cMe, cCoo, BondOrder::Single);
            ChemSymbolAnnotation mSym;
            mSym.kind = ChemSymbolKind::MinusCircle;
            mSym.attachedAtomId = cCoo;
            mSym.pos = {124.0f, 94.0f};
            g.addSymbol(mSym);

            Build3DOptions opts;
            opts.optimizeWithUff = false;
            auto res = Builder2DTo3D::convertFrom2D(g, {}, opts);
            QVERIFY2(res.success, qPrintable(QString::fromStdString(res.errorMessage)));
            QCOMPARE(int(res.document.atoms.size()), 7); // 2 C + 2 O + 3 H
            QCOMPARE(res.document.netCharge, -1);
            QCOMPARE(res.document.spinMultiplicity, 1);
            QCOMPARE(countElectrons3D(res.document), 32);
        }

        // 5. Imported V2000 triplet carbene (radicalSpinCode = 3) preserves spinMultiplicity = 3 in 3D
        {
            ChemGraph g;
            const uint32_t c0 = g.addAtom({100.0f, 100.0f}, 6);
            g.findAtomMutable(c0)->radicalSpinCode = 3;
            for (float dx : {-2.0f, 2.0f}) {
                ChemSymbolAnnotation rd;
                rd.kind = ChemSymbolKind::RadicalDot;
                rd.attachedAtomId = c0;
                rd.pos = {100.0f + dx, 92.0f};
                g.addSymbol(rd);
            }
            Build3DOptions opts;
            opts.optimizeWithUff = false;
            auto res = Builder2DTo3D::convertFrom2D(g, {}, opts);
            QVERIFY2(res.success, qPrintable(QString::fromStdString(res.errorMessage)));
            QCOMPARE(int(res.document.atoms.size()), 3); // CH2
            QCOMPARE(res.document.spinMultiplicity, 3);
            QCOMPARE(countElectrons3D(res.document), 8);
        }

        // 6. Loop-2 3D invariants: two authored RadicalDots -> triplet CH2, BrZn partial conversion -> 0 H caps on Zn,
        //    and fresh H2 (sourceAtomId=0) projectBackTo2D creates 2 atoms!
        {
            ChemGraph gTwoDots;
            const uint32_t c0 = gTwoDots.addAtom({100.0f, 100.0f}, 6);
            for (float dx : {-2.0f, 2.0f}) {
                ChemSymbolAnnotation rd;
                rd.kind = ChemSymbolKind::RadicalDot;
                rd.attachedAtomId = c0;
                rd.pos = {100.0f + dx, 92.0f};
                gTwoDots.addSymbol(rd);
            }
            Build3DOptions opts;
            opts.optimizeWithUff = false;
            auto resTri = Builder2DTo3D::convertFrom2D(gTwoDots, {}, opts);
            QVERIFY(resTri.success);
            QCOMPARE(int(resTri.document.atoms.size()), 3);
            QCOMPARE(resTri.document.spinMultiplicity, 3);

            ChemGraph gBrZn;
            const uint32_t cHost = gBrZn.addAtom({114.4f, 100.0f}, 6);
            const uint32_t znNick = gBrZn.addAtom({100.0f, 100.0f}, 6);
            gBrZn.findAtomMutable(znNick)->customLabel = "BrZn";
            gBrZn.addBond(cHost, znNick, BondOrder::Single);
            auto resZn = Builder2DTo3D::convertFrom2D(gBrZn, {znNick}, opts);
            QVERIFY(resZn.success);
            QCOMPARE(int(resZn.document.atoms.size()), 2); // Zn + Br only (0 spurious H cap on Zn!)

            Mol3DDocument freshH2;
            const int h0 = freshH2.addAtom(1, {-0.37, 0.0, 0.0});
            const int h1 = freshH2.addAtom(1, { 0.37, 0.0, 0.0});
            freshH2.addBond(h0, h1, 1.0);
            ChemGraph outH2;
            QVERIFY(Builder2DTo3D::projectBackTo2D(freshH2, outH2, {100.0f, 100.0f}, 14.4f));
            QCOMPARE(int(outH2.atoms().size()), 2);
        }
    }

    void cleanupTestCase() {
        VulkanOrbitalCompute::instance().shutdown();
        ParallelExecutor::instance().shutdown();
    }
};

QTEST_MAIN(TestMol3DAndQm)
#include "test_mol3d_and_qm.moc"
