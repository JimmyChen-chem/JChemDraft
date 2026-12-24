// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "../core/ChemTypes.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace xdc::mol3d {

inline constexpr double kPiD = 3.14159265358979323846264338327950288;
inline constexpr double kDegToRadD = kPiD / 180.0;
inline constexpr double kRadToDegD = 180.0 / kPiD;
inline constexpr double kBohrToAngstrom = 0.529177210903;
inline constexpr double kAngstromToBohr = 1.0 / kBohrToAngstrom;
inline constexpr double kHartreeToEv = 27.211386245988;
inline constexpr double kHartreeToKcalMol = 627.5094740631;

struct Vec3d {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;

    constexpr Vec3d() = default;
    constexpr Vec3d(double x_, double y_, double z_) : x(x_), y(y_), z(z_) {}

    double& operator[](int i) { return (i == 0) ? x : ((i == 1) ? y : z); }
    double operator[](int i) const { return (i == 0) ? x : ((i == 1) ? y : z); }

    constexpr Vec3d operator+(const Vec3d& o) const { return {x + o.x, y + o.y, z + o.z}; }
    constexpr Vec3d operator-(const Vec3d& o) const { return {x - o.x, y - o.y, z - o.z}; }
    constexpr Vec3d operator-() const { return {-x, -y, -z}; }
    constexpr Vec3d operator*(double s) const { return {x * s, y * s, z * s}; }
    constexpr Vec3d operator/(double s) const { return {x / s, y / s, z / s}; }
    constexpr Vec3d& operator+=(const Vec3d& o) { x += o.x; y += o.y; z += o.z; return *this; }
    constexpr Vec3d& operator-=(const Vec3d& o) { x -= o.x; y -= o.y; z -= o.z; return *this; }
    constexpr Vec3d& operator*=(double s) { x *= s; y *= s; z *= s; return *this; }

    constexpr double dot(const Vec3d& o) const { return x * o.x + y * o.y + z * o.z; }
    constexpr Vec3d cross(const Vec3d& o) const {
        return {y * o.z - z * o.y, z * o.x - x * o.z, x * o.y - y * o.x};
    }
    double normSq() const { return x * x + y * y + z * z; }
    double norm() const { return std::sqrt(normSq()); }
    Vec3d normalized(Vec3d fallback = {1.0, 0.0, 0.0}) const {
        double l = norm();
        return (l > 1e-12) ? (*this / l) : fallback;
    }
    Vec3 toFloat() const { return {static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)}; }
};

inline constexpr Vec3d operator*(double s, const Vec3d& v) { return v * s; }

struct Mat3d {
    // Row-major 3x3 matrix: m[row][col]
    double m[3][3] = {{1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0}};

    static Mat3d identity() { return Mat3d{}; }
    static Mat3d zero() {
        Mat3d r;
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) r.m[i][j] = 0.0;
        return r;
    }

    Vec3d operator*(const Vec3d& v) const {
        return {
            m[0][0] * v.x + m[0][1] * v.y + m[0][2] * v.z,
            m[1][0] * v.x + m[1][1] * v.y + m[1][2] * v.z,
            m[2][0] * v.x + m[2][1] * v.y + m[2][2] * v.z
        };
    }

    Mat3d operator*(const Mat3d& b) const {
        Mat3d r = zero();
        for (int i = 0; i < 3; ++i)
            for (int k = 0; k < 3; ++k)
                for (int j = 0; j < 3; ++j)
                    r.m[i][j] += m[i][k] * b.m[k][j];
        return r;
    }

    Mat3d transposed() const {
        Mat3d r;
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) r.m[i][j] = m[j][i];
        return r;
    }

    double determinant() const {
        return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1])
             - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0])
             + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
    }

    Mat3d inverse(bool* outOk = nullptr) const;
    static Mat3d axisAngle(const Vec3d& axisUnit, double angleRad);
};

struct Quatd {
    double w = 1.0;
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;

    static Quatd identity() { return {}; }
    static Quatd fromAxisAngle(const Vec3d& axis, double angleRad) {
        Vec3d u = axis.normalized({0.0, 0.0, 1.0});
        double half = 0.5 * angleRad;
        double s = std::sin(half);
        return {std::cos(half), u.x * s, u.y * s, u.z * s};
    }

    Quatd normalized() const {
        double n = std::sqrt(w * w + x * x + y * y + z * z);
        if (n < 1e-12) return identity();
        return {w / n, x / n, y / n, z / n};
    }

    Quatd conjugate() const { return {w, -x, -y, -z}; }

    Quatd operator*(const Quatd& b) const {
        return {
            w * b.w - x * b.x - y * b.y - z * b.z,
            w * b.x + x * b.w + y * b.z - z * b.y,
            w * b.y - x * b.z + y * b.w + z * b.x,
            w * b.z + x * b.y - y * b.x + z * b.w
        };
    }

    Mat3d toMatrix() const {
        Quatd q = normalized();
        Mat3d r;
        double xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
        double xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
        double wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
        r.m[0][0] = 1.0 - 2.0 * (yy + zz);
        r.m[0][1] = 2.0 * (xy - wz);
        r.m[0][2] = 2.0 * (xz + wy);
        r.m[1][0] = 2.0 * (xy + wz);
        r.m[1][1] = 1.0 - 2.0 * (xx + zz);
        r.m[1][2] = 2.0 * (yz - wx);
        r.m[2][0] = 2.0 * (xz - wy);
        r.m[2][1] = 2.0 * (yz + wx);
        r.m[2][2] = 1.0 - 2.0 * (xx + yy);
        return r;
    }

    Vec3d rotate(const Vec3d& v) const { return toMatrix() * v; }
};

struct KabschResult3D {
    bool valid = false;
    Mat3d rotation = Mat3d::identity(); // Proper SO(3), det(R) = +1: x_dst ~ R * y_src + translation
    Vec3d centroidSrc{};
    Vec3d centroidDst{};
    Vec3d translation{};                // centroidDst - R * centroidSrc
    std::array<double, 3> singularValues{0.0, 0.0, 0.0};
    int geometricRank = 0;              // 3 = general 3D, 2 = planar, 1 = collinear, 0 = point
    double rmsd = 0.0;
    double maxAtomResidual = 0.0;

    Vec3d forwardToDisplay(const Vec3d& srcPt) const {
        return rotation * srcPt + translation;
    }
    Vec3d inverseToSource(const Vec3d& dstPt) const {
        return rotation.transposed() * (dstPt - centroidDst) + centroidSrc;
    }
};

// Solves symmetric 3x3 eigenproblem A = V * diag(evals) * V^T with evals sorted descending
void jacobiEigenSymmetric3x3(const Mat3d& symA, std::array<double, 3>& outEvals, Mat3d& outEvecs);

// Solves proper SO(3) Kabsch alignment mapping srcPts -> dstPts (det(R) == +1 guaranteed)
KabschResult3D solveProperKabschSO3(const std::vector<Vec3d>& srcPts,
                                    const std::vector<Vec3d>& dstPts,
                                    const std::vector<double>* optionalWeights = nullptr);

struct ElementInfo3D {
    int atomicNumber = 6;
    const char* symbol = "C";
    double atomicMass = 12.011;
    double covalentRadiusAng = 0.76;
    double vdwRadiusAng = 1.70;
    double paulingEN = 2.55;
    int valenceElectrons = 4;
    int typicalMaxValence = 4;
    uint32_t studioHex = 0x909090;
    uint32_t glossyHex = 0x808080;
    uint32_t classicHex = 0x888888;
    // Base UFF natural parameters (Rappe et al., JACS 1992, 114, 10024)
    double uffRadiusAng = 0.757;
    double uffTheta0Deg = 109.47;
    double uffVdwX1Ang = 3.851;
    double uffVdwD1Kcal = 0.105;
    double uffEffectiveZ = 1.912;
};

struct IsotopeOption3D {
    int massNumber = 0;       // e.g. 1, 2 (D), 3 (T), 12, 13, 14, 15, 16, 18, 35, 37...
    double exactMassAmu = 0.0;// NIST CODATA / AME exact nuclide atomic mass in u
    const char* label = "";   // e.g. "2H (D)", "13C", "18O"
};

const ElementInfo3D& elementInfo3D(int atomicNumber);
int atomicNumberFromSymbol3D(std::string_view sym);
std::vector<IsotopeOption3D> commonIsotopesForElement3D(int atomicNumber);
double exactIsotopeMass3D(int atomicNumber, int isotopeMassNumber);

// True ONLY for d-block and f-block transition/inner-transition metals (excludes p-block main-group elements like Br, I, Se, Sn, Pb, Bi, Xe!)
bool isTransitionOrInnerMetal3D(int atomicNumber);

// Charge- and bond-order-aware main-group implicit hydrogen count (returns 0 for anions like Cl-/Br-/O2- and metals)
int expectedImplicitHydrogenTarget3D(int atomicNumber, int formalCharge, double covalentBondOrderSum, bool hasAromatic);

// Locale-independent C-locale scientific floating-point parser (supports Fortran D/d exponents, requires full consumption & finite value)
bool parseDoubleC(std::string_view token, double& outVal);

struct Atom3D {
    uint64_t id = 0;
    uint32_t sourceAtomId = 0; // Provenance back to 2D ChemGraph::Atom::id (0 if created in 3D)
    int atomicNumber = 6;
    int isotope = 0;           // 0 = natural standard atomic weight; >0 = specific mass number A (e.g. 2 for D, 13 for 13C)
    double customMassAmu = 0.0;// >0 = explicit custom mass override (e.g. from ORCA `M = ...` or `.fchk`)
    int fragmentId = 1;        // Persistent 1-based fragment/cluster group ID (for Counterpoise, clusters, independent drag)
    int formalCharge = 0;
    int radicalElectrons = 0;
    double partialCharge = 0.0;
    bool hasPartialCharge = false;
    bool frozen = false;
    bool isGhost = false;      // Ghost probe (`Z=0`: Gaussian `Bq` / ORCA `DA`) or counterpoise basis ghost (`Z>0`: `El-Bq` / `El:`)
    Vec3d pos{};               // Physical coordinates in Angstroms
    std::string customLabel;

    std::string displaySymbol() const {
        if (atomicNumber <= 0) return isGhost ? "Bq" : "X";
        std::string s = elementInfo3D(atomicNumber).symbol;
        if (isGhost) s += "-Bq";
        return s;
    }

    double effectiveMassAmu() const {
        if ((atomicNumber <= 0 || isGhost) && customMassAmu <= 0.05) return 0.0;
        if (isotope > 0) return exactIsotopeMass3D(atomicNumber, isotope);
        if (customMassAmu > 0.05) return customMassAmu;
        return elementInfo3D(atomicNumber).atomicMass;
    }
};

struct Bond3D {
    uint64_t id = 0;
    int atomA = 0;             // 0-based index into Mol3DDocument::atoms
    int atomB = 0;
    double order = 1.0;        // 1.0, 1.5, 2.0, 3.0, or 0.5 (TS / coordination / H-bond)
    bool isAromatic = false;
    bool isCoordination = false;
};

// Ordered 4-ligand signed tetrahedral volume V6 = (r0 - r3) . ((r1 - r3) x (r2 - r3))
struct TetrahedralStereoConstraint3D {
    int centerAtom = -1;
    std::array<int, 4> ligands{-1, -1, -1, -1};
    int targetSign = 0;        // +1 or -1
};

// Alkene E/Z constraint around double bond atomB == atomC with reference ligands refA (on B) and refD (on C)
struct AlkeneStereoConstraint3D {
    int atomB = -1;
    int atomC = -1;
    int refA = -1;
    int refD = -1;
    int targetSign = 0;        // +1 for Z (cis: pA . pD > 0), -1 for E (trans: pA . pD < 0)
};

// Multihapto (e.g. eta5-Cp in ferrocene) visual & restraint group (never exported as a dummy nucleus!)
struct HapticCoordination3D {
    int metalAtom = -1;
    std::vector<int> ligandAtoms;
};

enum class InternalCoordKind : uint8_t {
    BondLength = 0,
    BondAngle = 1,
    Dihedral = 2
};

struct InternalCoordTarget3D {
    InternalCoordKind kind = InternalCoordKind::BondLength;
    std::array<int, 4> atoms{-1, -1, -1, -1};
    double targetValue = 0.0;  // Angstroms for BondLength; radians for BondAngle / Dihedral
    double forceConstantKcal = 250.0;
};

struct NormalMode3D {
    double frequencyCm1 = 0.0;        // Negative values indicate imaginary saddle-point modes!
    double reducedMassAmu = 0.0;
    double forceConstantMdyneAng = 0.0;
    double irIntensity = 0.0;         // km/mol
    bool hasIrIntensity = true;
    double ramanActivity = 0.0;       // A^4 / amu
    bool hasRamanActivity = false;
    std::string symmetry;
    std::vector<Vec3d> displacements; // Normalized unweighted Cartesian direction vectors (sum ||d_i||^2 ~ 1)
};

struct TrajectoryFrame3D {
    int stepNumber = 0;
    double energyHartree = 0.0;
    bool hasEnergy = false;
    double energyChangeHartree = 0.0;
    double energyChangeThreshold = 0.0;
    bool hasEnergyChange = false;
    double maxForceAu = 0.0;
    double maxForceThreshold = 0.000450;
    bool hasMaxForce = false;
    double rmsForceAu = 0.0;
    double rmsForceThreshold = 0.000300;
    bool hasRmsForce = false;
    double maxDisplacementAu = 0.0;
    double maxDispThreshold = 0.001800;
    bool hasMaxDisplacement = false;
    double rmsDisplacementAu = 0.0;
    double rmsDispThreshold = 0.001200;
    bool hasRmsDisplacement = false;
    double cartesianMaxForceEhBohr = 0.0;
    double cartesianRmsForceEhBohr = 0.0;
    bool hasCartesianForces = false;
    std::string comment;
    std::vector<Vec3d> positions;     // Angstroms
    std::vector<Bond3D> bonds;        // Optional per-frame explicit connectivity (e.g. QST2 / QST3 reactant vs product)
    bool hasExplicitBonds = false;
};

enum class ReactionPathKind : uint8_t {
    None = 0,
    IntrinsicReactionCoord = 1,
    RelaxedPesScan = 2
};

struct ReactionPathPoint3D {
    int pointIndex = 0;
    double reactionCoord = 0.0;       // Signed IRC coordinate (amu^(1/2)*Bohr or Bohr) or scanned coordinate (Ang or deg)
    double energyHartree = 0.0;
    bool hasEnergy = false;
    double maxGradientAu = 0.0;
    double rmsGradientAu = 0.0;
    bool hasGradient = false;
    bool isTransitionState = false;
    std::vector<Vec3d> positions;     // Optional geometry at this IRC / Scan point (Angstroms)
};

struct ElectronicTransition3D {
    int stateNumber = 1;
    std::string label;                // e.g. "Singlet-A", "0-1 A -> 1-1 A"
    double excitationEnergyEv = 0.0;
    double wavelengthNm = 0.0;
    double oscillatorStrength = 0.0;  // dimensionless f
    double rotatoryStrengthVelocityCgs = 0.0; // 10^-40 erg*esu*cm/Gauss
    double rotatoryStrengthLengthCgs = 0.0;   // 10^-40 erg*esu*cm/Gauss
    bool hasRotatoryVelocity = false;
    bool hasRotatoryLength = false;
    bool spinForbidden = false;
};

struct StoredCartesianHessian3D {
    bool valid = false;
    std::vector<Vec3d> equilibriumCoordsBohr;
    std::vector<double> hessianMatrixEhBohr2; // Full symmetric (3N x 3N) row-major in Eh / Bohr^2
    std::vector<double> dipoleDerivativesAu;  // Optional (3 x 3N) row-major d(mu_alpha)/dX_k in e/Bohr^0 (atomic units)
};

struct SpinValidationResult {
    bool valid = true;
    int totalElectrons = 0;
    int alphaElectrons = 0;
    int betaElectrons = 0;
    std::string diagnostic;
};

class Mol3DDocument {
public:
    std::vector<Atom3D> atoms;
    std::vector<Bond3D> bonds;
    std::vector<TetrahedralStereoConstraint3D> tetrahedralConstraints;
    std::vector<AlkeneStereoConstraint3D> alkeneConstraints;
    std::vector<HapticCoordination3D> hapticGroups;
    std::vector<NormalMode3D> normalModes;
    std::vector<TrajectoryFrame3D> trajectory;
    ReactionPathKind reactionPathKind = ReactionPathKind::None;
    std::string reactionCoordUnitLabel;
    std::vector<ReactionPathPoint3D> reactionPath;
    std::vector<ElectronicTransition3D> electronicTransitions;
    StoredCartesianHessian3D cartesianHessian;

    std::string title = "JChemDraft 3D Molecule";
    int netCharge = 0;
    int spinMultiplicity = 1;
    std::map<int, std::pair<int, int>> fragmentChargeMult; // Optional 1-based fragmentId -> (charge, multiplicity)
    double energyHartree = 0.0;
    bool hasEnergy = false;
    Vec3d dipoleDebye{};
    Vec3d dipoleFrameRefPos0{}; // Reference atom 0 check / dipole stored in current document coordinate frame
    bool hasDipole = false;
    std::string energyMethodLabel;
    std::string partialChargeScheme;

    uint64_t documentId = 1;
    uint64_t geometryRevision = 1;
    uint64_t nextEntityId = 1;

    void clear();
    void bumpGeometryRevision() { ++geometryRevision; }

    int addAtom(int atomicNumber, const Vec3d& posAng, int formalCharge = 0, int isotope = 0, uint32_t srcId = 0);
    // Safely deletes an atom and atomically remaps all bonds, stereo constraints, haptic groups, trajectories & modes!
    bool removeAtomAndRemap(int atomIdx);
    int addBond(int idxA, int idxB, double order = 1.0, bool aromatic = false, bool coordination = false);
    int findBondIndex(int idxA, int idxB) const;
    std::vector<int> neighborsOf(int atomIdx, bool includeCoordination = true) const;

    // Automatic covalent bond perception for coordinate-only formats (.xyz, .out, .fchk, .cube)
    void perceiveBondsFromDistances(double toleranceScale = 1.24);

    Vec3d centroid(bool massWeighted = false) const;
    Vec3d centerOfNuclearCharge() const;
    void applyRigidRotationToDocument(const Mat3d& properRot, const Vec3d& pivot);
    double boundingRadius(const Vec3d& center) const;
    std::vector<std::vector<int>> connectedComponents() const;

    double bondLength(int a, int b) const;
    double bondAngleRad(int a, int b, int c) const;
    double bondAngleDeg(int a, int b, int c) const { return bondAngleRad(a, b, c) * kRadToDegD; }
    double dihedralAngleRad(int a, int b, int c, int d) const;
    double dihedralAngleDeg(int a, int b, int c, int d) const { return dihedralAngleRad(a, b, c, d) * kRadToDegD; }

    double signedTetrahedralVolume6(int l0, int l1, int l2, int l3) const;
    bool verifyStereoConstraints(std::string* outFailureReport = nullptr) const;

    int totalElectrons() const;
    SpinValidationResult validateChargeAndSpin() const;
    std::string molecularFormula() const;
    double molecularWeight() const;

    std::vector<Vec3d> snapshotPositions() const;
    void applyPositions(const std::vector<Vec3d>& pos);
};

} // namespace xdc::mol3d
