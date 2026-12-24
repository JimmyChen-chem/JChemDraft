// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "Mol3DTypes.hpp"
#include <string>
#include <vector>

namespace xdc::mol3d {

// 3D Builder Element Coordination / Valence Geometries
enum class ElementCoordGeometry : uint8_t {
    BareAtom = 0,            // 0 valences (naked atom / ion)
    Monovalent = 1,          // 1 bond (-X-H)
    Linear = 2,              // 2 bonds, 180 deg (sp, BeCl2, AuL2)
    Bent = 3,                // 2 bonds, ~104.5-109.5 deg (H2O, -O-, -S-)
    TrigonalPlanar = 4,      // 3 bonds, 120 deg planar (sp2 C, BF3, amide N)
    TrigonalPyramidal = 5,   // 3 bonds, ~107 deg pyramidal (NH3, PR3)
    TShaped = 6,             // 3 bonds, 90/180 deg T-shaped (ClF3, d8 3-coord)
    Tetrahedral = 7,         // 4 bonds, 109.47 deg (sp3 C, Si, NH4+)
    SquarePlanar = 8,        // 4 bonds, 90 deg planar (d8 Pt(II), Pd(II), Ni(II))
    Seesaw = 9,              // 4 bonds, SF4 seesaw
    TrigonalBipyramidal = 10,// 5 bonds, PCl5 / Fe(CO)5
    SquarePyramidal = 11,    // 5 bonds, IF5 / VO2+
    Octahedral = 12          // 6 bonds, 90 deg (SF6, Fe/Ru/Co/Cr complexes)
};

struct CoordGeometryPreset {
    ElementCoordGeometry geometry = ElementCoordGeometry::Tetrahedral;
    std::string displayNameZh;
    std::string displayNameEn;
    std::vector<Vec3d> unitDirections;
};

// A self-contained 3D Builder Fragment displayed in the 3D Dual-View Fragment Preview Canvas!
// Users can click ANY atom inside `fragmentDoc` in the preview canvas to set `linkAtomIndex`:
// - If `linkAtomIndex` is a terminal hydrogen (Z == 1 bonded to heavy atom `host`), splicing connects
//   via `host` along the `host -> linkH` valence vector (deleting `linkH`).
// - If `linkAtomIndex` is a heavy atom (e.g. C1 of phenyl or N of pyridine), splicing picks its best
//   available terminal H (if any) as leaving H, or sprouts a new VSEPR valence direction on `linkAtomIndex`!
struct BuilderFragment3D {
    std::string id;
    std::string categoryId;
    std::string nameZh;
    std::string nameEn;
    Mol3DDocument fragmentDoc;
    int linkAtomIndex = 0;          // Active hot-link atom highlighted in the Fragment Preview Canvas!
    double attachmentBondOrder = 1.0; // Desired splice bond order (0.0 = unbonded placement, 0.5 = TS/coord, 1..3 = covalent)
    bool preferReplaceTerminalH = true; // True = substitute terminal H if available, else sprout open direction; False = always append ligand
    bool transmuteTargetElementOnly = false; // True = replace clicked atom's element/ghost type in-place without adding new atoms
};

// 3D Builder SmartSlide Movement Policies for Modify Bond / Angle / Dihedral
enum class InternalMovePolicy : uint8_t {
    MoveGroup = 0,       // Translate/rotate entire connected substituent subgraph
    MoveSingleAtom = 1,  // Move only the terminal selected atom
    Fixed = 2            // Keep immobile
};

struct InternalEditResult {
    bool success = false;
    bool usedConstrainedRingRelaxation = false;
    double achievedValue = 0.0; // Angstroms or degrees
    std::string statusMessage;
};

struct SymmetryDetectionResult {
    std::string pointGroup = "C1"; // C1, Cs, Ci, C2..C8, C2v..C6v, C2h..C6h, D2..D6, D2h..D6h, D2d..D3d, Td, Oh, Ih
    double symmetryRmsdAng = 0.0;
};

struct ClusterBuildOptions {
    std::string solventId = "h2o"; // "h2o", "meoh", "mecn", "thf", "dcm", "dmso", "nh3", "co2", or "self_copy"
    int count = 4;                 // Number of cluster/solvent molecules to place (1..32)
    double clearanceAng = 2.75;    // Target intermolecular H-bond / vdW shell clearance
    bool relaxSolventWithUff = true;
    bool freezeSoluteDuringRelax = true;
    bool highSpinOpenShellCoupling = false; // False = low-spin antiferromagnetic pairing; True = ferromagnetic high-spin
};

class Builder3DOps {
public:
    // Element coordination presets & default coordination for any Z=0..118 (Z=0 supports Ghost `Bq` & Dummy `X`)
    static const std::vector<CoordGeometryPreset>& allCoordinationGeometries();
    static std::vector<ElementCoordGeometry> commonGeometriesForElement(int atomicNumber);
    static ElementCoordGeometry defaultGeometryForElement(int atomicNumber);
    static std::string commonValenceSummaryForElement(int atomicNumber, bool isGhostCenter = false, bool chinese = true);

    // Builds a 3D element-coordination fragment (central element Z + terminal valence hydrogens; Z=0 builds `Bq` or `X`)
    static BuilderFragment3D makeElementFragment(int atomicNumber,
                                                 ElementCoordGeometry geom,
                                                 double centralBondOrder = 1.0,
                                                 bool isGhostCenter = false);

    // Finds the least sterically hindered 3D unit vector around `anchorAtomIdx` across 4*pi steradians
    static Vec3d findLeastCrowdedUnitDirection(const Mol3DDocument& doc, int anchorAtomIdx);

    // Built-in 3D Rings & Functional R-Groups library (Ph, Bn, tBu, iPr, Et, Me, CF3, CN, NO2, COOH, CHO, Ac, Boc, TMS,
    // Benzene, Cyclohexane Chair, Cyclopentadienyl, Pyridine, Furan, Thiophene, Naphthalene, Norbornane, Adamantane, PPh3, CO, etc.)
    static std::vector<BuilderFragment3D> builtinFragmentLibrary();

    // Splices `fragment` (using its user-selected `fragment.linkAtomIndex`) onto `targetAtomIndex` of `hostDoc`
    // (or places `fragment` at `worldPos` if `hostDoc` is empty or `targetAtomIndex < 0`),
    // automatically performing a 72-step (5 deg) rigid dihedral steric scan to minimize van der Waals clash!
    static bool spliceFragmentOntoDocument(Mol3DDocument& hostDoc,
                                           int targetAtomIndex,
                                           const BuilderFragment3D& fragment,
                                           const Vec3d& emptyPlacementPos = {0.0, 0.0, 0.0},
                                           double* outChosenDihedralDeg = nullptr);

    // 3D Snapshot-Anchored (zero cumulative drift!) Internal Coordinate Editors
    static InternalEditResult modifyBondLength(Mol3DDocument& doc,
                                               const std::vector<Vec3d>& initialSnapshot,
                                               int atomA,
                                               int atomB,
                                               double targetLengthAng,
                                               InternalMovePolicy policyA = InternalMovePolicy::Fixed,
                                               InternalMovePolicy policyB = InternalMovePolicy::MoveGroup,
                                               std::optional<double> newBondOrder = std::nullopt);

    static InternalEditResult modifyBondAngle(Mol3DDocument& doc,
                                              const std::vector<Vec3d>& initialSnapshot,
                                              int atomA,
                                              int atomB,
                                              int atomC,
                                              double targetAngleDeg,
                                              InternalMovePolicy policyA = InternalMovePolicy::Fixed,
                                              InternalMovePolicy policyC = InternalMovePolicy::MoveGroup);

    static InternalEditResult modifyDihedralAngle(Mol3DDocument& doc,
                                                  const std::vector<Vec3d>& initialSnapshot,
                                                  int atomA,
                                                  int atomB,
                                                  int atomC,
                                                  int atomD,
                                                  double targetDihedralDeg,
                                                  InternalMovePolicy policyA = InternalMovePolicy::Fixed,
                                                  InternalMovePolicy policyD = InternalMovePolicy::MoveGroup);

    // Independent single-fragment or explicit atom-subset rigid 3D rotation & translation (Option/Alt + Drag!)
    static void rotateConnectedFragment(Mol3DDocument& doc, int seedAtomIdx, const Quatd& deltaRot);
    static void translateConnectedFragment(Mol3DDocument& doc, int seedAtomIdx, const Vec3d& deltaWorldAng);
    static void rotateAtomSubset(Mol3DDocument& doc, const std::vector<int>& atomIndices, const Quatd& deltaRot);
    static void translateAtomSubset(Mol3DDocument& doc, const std::vector<int>& atomIndices, const Vec3d& deltaWorldAng);

    // Comprehensive Hydrogen & Ghost (`Bq`) / Dummy (`X`) Auxiliary Modeling Tools
    static int addHydrogensValenceFill(Mol3DDocument& doc,
                                       const std::vector<int>& targetAtoms = {},
                                       bool relaxNewHydrogensOnly = true);
    static int appendSingleHydrogenUnrestricted(Mol3DDocument& doc, int targetAtomIndex, double bondOrder = 1.0);
    static int removeHydrogens(Mol3DDocument& doc, const std::vector<int>& targetAtoms = {});
    static int cleanHydrogensOnly(Mol3DDocument& doc);

    // Places `Bq` (NICS(0) ghost probe) or `X` (geometric dummy centroid) at centroid of `selection` (or all heavy atoms if empty)
    static int addCentroidProbeAtom(Mol3DDocument& doc, const std::vector<int>& selection, bool asGhostBq = true);
    // Places `Bq` probes at +-offsetAng along the least-squares plane normal of `selection` (e.g. NICS(1) / NICS(1)_zz!)
    static std::vector<int> addNormalOffsetGhostProbes(Mol3DDocument& doc,
                                                       const std::vector<int>& selection,
                                                       double offsetAng = 1.0,
                                                       bool bothSides = true);
    // Toggles selected real atoms (Z >= 1) between normal nuclei and BSSE counterpoise basis-ghost centers (`El-Bq` / `El:`)
    static int toggleBasisGhostAtoms(Mol3DDocument& doc, const std::vector<int>& selection);

    // Genuine Cartesian coordinate frame standardization utilities
    static void centerDocumentAtOrigin(Mol3DDocument& doc, bool massWeighted = true);
    static void alignDocumentToPrincipalAxes(Mol3DDocument& doc);

    // Point-group perception & exact coordinate symmetrization within tolerance
    static SymmetryDetectionResult detectPointGroup(const Mol3DDocument& doc, double toleranceAng = 0.12);
    static SymmetryDetectionResult symmetrizeDocument(Mol3DDocument& doc, double toleranceAng = 0.18);

    // Fibonacci-sphere + H-bond-oriented Micro-Solvation & Molecular Cluster Builder (preserves persistent fragmentId!)
    static int buildMolecularCluster(Mol3DDocument& inoutDoc, const ClusterBuildOptions& opts);

    // Assigns fragmentId (1..K) automatically from connected components
    static int assignFragmentIdsByConnectivity(Mol3DDocument& inoutDoc);
};

} // namespace xdc::mol3d
