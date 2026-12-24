// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "Mol3DTypes.hpp"
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace xdc::mol3d {

enum class SpinChannel : uint8_t {
    Alpha = 0,
    Beta = 1
};

enum class VolumetricFieldKind : uint8_t {
    MolecularOrbital = 0,
    TotalElectronDensity = 1,
    SpinDensity = 2,
    WavefunctionCoulombEsp = 3,
    ImportedCubeField = 4,
    ApproxChargePotential = 5
};

enum class EspColorSource : uint8_t {
    None = 0,
    WavefunctionCoulomb = 1,  // True nuclear + electronic density Coulomb integral V_ESP(r)
    ImportedEspCube = 2,      // Resampled from a user-loaded external ESP .cube file
    ApproxAtomicCharges = 3   // Approximate point-charge potential sum_A q_A / |r - R_A|
};

struct CartesianMonomial {
    int ax = 0;
    int ay = 0;
    int az = 0;
};

// Canonical Cartesian-expanded shell (all coordinates in Bohr, exponents in Bohr^-2).
// Every source shell (S, P, SP, 6D, 5D, 10F, 7F, 15G, 9G, or WFN primitive) is converted into
// a set of AO basis functions expressed over canonical Cartesian monomials of angular momentum L (0..4).
struct CanonicalShell {
    int atomIndex = 0;
    int angularMomentum = 0;             // L in 0..4 (S=0, P=1, D=2, F=3, G=4)
    bool isPureSpherical = false;        // False = Cartesian (1,3,6,10,15 AOs), True = Pure Real Solid Harmonics (1,3,5,7,9 AOs)
    Vec3d centerBohr{};                  // Nuclear / shell center in Bohr
    std::vector<double> exponents;       // alpha_k in Bohr^-2
    std::vector<double> radialCoeffs;    // c_k^rad = d_k * K_L(alpha_k) (WITHOUT angular double-factorial / solid-harmonic factor!)
    int firstBasisIndex = 0;             // Starting AO index in WavefunctionData (0-based)
    int basisCount = 1;                  // Number of AOs belonging to this shell
    double baseCutoffBohr = 12.0;        // Conservative max cutoff radius in Bohr
};

struct MolecularOrbital {
    int index1Based = 1;
    SpinChannel spin = SpinChannel::Alpha;
    double energyHartree = 0.0;
    double occupancy = 0.0;
    std::string symmetry = "A";
    std::vector<double> coefficients;    // Length == totalBasisFunctions
};

// General affine 3D volumetric grid: r_{ijk} = originBohr + i * axisXBohr + j * axisYBohr + k * axisZBohr
// Flattened index: (ix * ny + iy) * nz + iz
struct VolumetricGrid3D {
    Vec3d originBohr{};
    Vec3d axisXBohr{0.25, 0.0, 0.0};
    Vec3d axisYBohr{0.0, 0.25, 0.0};
    Vec3d axisZBohr{0.0, 0.0, 0.25};
    int nx = 0;
    int ny = 0;
    int nz = 0;
    VolumetricFieldKind kind = VolumetricFieldKind::MolecularOrbital;
    std::string label;
    std::vector<float> values;

    size_t voxelCount() const {
        if (nx <= 0 || ny <= 0 || nz <= 0) return 0;
        return static_cast<size_t>(nx) * static_cast<size_t>(ny) * static_cast<size_t>(nz);
    }
    double voxelVolumeBohr3() const;
    Vec3d voxelPosBohr(int ix, int iy, int iz) const {
        return originBohr + axisXBohr * double(ix) + axisYBohr * double(iy) + axisZBohr * double(iz);
    }
    Vec3d voxelPosAngstrom(int ix, int iy, int iz) const {
        return voxelPosBohr(ix, iy, iz) * kBohrToAngstrom;
    }
    // Trilinear sample at an arbitrary world point in Bohr (returns 0 outside grid bounds)
    float sampleTrilinearBohr(const Vec3d& ptBohr, bool* outInside = nullptr) const;
};

struct SurfaceVertex3D {
    Vec3 posAngstrom{};
    Vec3 normalWorld{};
    ColorRGBA color{};
};

struct IsosurfaceMesh3D {
    std::vector<SurfaceVertex3D> positiveVertices;
    std::vector<uint32_t> positiveIndices;
    std::vector<SurfaceVertex3D> negativeVertices;
    std::vector<uint32_t> negativeIndices;
    float isovalue = 0.04f;
    EspColorSource espSource = EspColorSource::None;
    float espMinAu = -0.05f;
    float espMaxAu = +0.05f;

    bool empty() const { return positiveIndices.empty() && negativeIndices.empty(); }
    size_t triangleCount() const { return (positiveIndices.size() + negativeIndices.size()) / 3; }
};

struct WavefunctionQualityMetrics {
    bool verified = false;
    double electronCountTracePS = 0.0;
    double expectedElectrons = 0.0;
    double maxOrthonormalityError = 0.0; // max |C^T * S * C - I|
    std::string note;
};

struct WavefunctionAttachmentState {
    bool attached = false;
    bool staleDueToGeometryEdit = false;
    uint64_t attachedAtGeometryRevision = 0;
    uint64_t attachedAtMutationEpoch = 0;
    KabschResult3D alignment;            // Maps wavefunction nuclear coords (Ang) -> displayed Mol3DDocument coords (Ang)
    std::vector<int> wfnToDocAtomMap;    // 0-based index mapping
    std::string provenanceSummary;
};

struct WavefunctionData {
    std::string sourcePath;
    std::string formatId;                // "fchk", "molden", "orca_molden", "orca_json", "wfn", "wfx", "cube", "eht_preview"
    std::string producerProgram;         // "Gaussian", "ORCA", "xTB", "Multiwfn", "Built-in EHT"
    std::string methodAndBasis;
    bool isApproximatePreview = false;   // True for Built-in Extended Huckel Preview (EHT)
    bool isUnrestricted = false;
    bool hasVirtualOrbitals = true;
    bool hasKnownCharge = true;          // False for basis-less .cube headers that do not specify molecular net charge

    int charge = 0;
    int multiplicity = 1;
    double totalEnergyHartree = 0.0;
    bool hasTotalEnergy = false;
    Vec3d dipoleDebye{};
    bool hasDipole = false;

    // Nuclear frame stored in Wavefunction's native coordinate system
    std::vector<int> atomicNumbers;
    std::vector<double> effectiveNuclearCharges; // Accounts for ECP core replacement when Z_eff < Z!
    std::vector<double> atomicMassesAmu;         // Optional explicit isotopic masses (e.g. from FCHK Real atomic weights)
    std::vector<Vec3d> nuclearCoordsBohr;

    // Optional analytical Cartesian Hessian & dipole derivatives (e.g. from Freq .fchk)
    StoredCartesianHessian3D cartesianHessian;

    // Canonical GTO basis & MOs
    int totalBasisFunctions = 0;
    std::vector<CanonicalShell> shells;
    std::vector<MolecularOrbital> orbitals; // Alpha (and Beta if unrestricted)

    // Optional pre-stored symmetric packed SCF / Spin density matrices or preloaded volumetric cubes
    std::vector<double> packedTotalDensity;
    std::vector<double> packedSpinDensity;
    std::vector<VolumetricGrid3D> preloadedGrids;

    WavefunctionQualityMetrics quality;
    WavefunctionAttachmentState attachment;

    int findHomoIndex(SpinChannel spin = SpinChannel::Alpha) const; // Index into `orbitals`, or -1
    int findLumoIndex(SpinChannel spin = SpinChannel::Alpha) const; // Index into `orbitals`, or -1
    std::optional<double> homoLumoGapEv(SpinChannel spin = SpinChannel::Alpha) const;
};

class BasisConventions {
public:
    static int doubleFactorialOdd(int twoNMinus1);
    static int cartesianComponentCount(int L);
    static int pureComponentCount(int L);
    static const std::vector<CartesianMonomial>& canonicalCartesianMonomials(int L);

    // Radial primitive normalizer K_L(alpha) = (2*alpha/pi)^(3/4) * (4*alpha)^(L/2)
    static double radialNormalizerKL(int L, double alpha);
    // Cartesian component factor [(2a-1)!!(2b-1)!!(2c-1)!!]^(-1/2)
    static double cartesianAngularFactor(int ax, int ay, int az);
    // Full normalized Cartesian primitive prefactor N_{abc}(alpha) = K_L(alpha) * cartesianAngularFactor
    static double cartesianPrimitiveNormalizer(int ax, int ay, int az, double alpha);
    // Pure real solid harmonic radial prefactor N_L(alpha) = K_L(alpha) / sqrt((2L-1)!!)
    static double purePrimitiveNormalizer(int L, double alpha);

    // Expands one shell's AO coefficients (either Cartesian or Pure Real Solid Harmonics 0,+1,-1,+2,-2...)
    // into canonical Cartesian monomial weights W[0 .. nCart(L)-1] such that:
    //   sum_{mu in shell} C_mu * chi_mu(r) == (sum_k radialCoeffs[k] * exp(-alpha_k * r^2)) * sum_c W[c] * x^ax y^ay z^az!
    static void expandShellAoToCartesianWeights(const CanonicalShell& shell,
                                                const double* shellAoCoeffs,
                                                double* outCartesianWeights);

    // Numerically computes conservative decreasing-tail cutoff radius R_cut (Bohr) beyond r_max = sqrt(L/(2*alpha_min))
    // such that the shell's radial envelope is strictly below `amplitudeEps`!
    static double computeShellCutoffBohr(int L,
                                         const std::vector<double>& exponents,
                                         const std::vector<double>& radialCoeffs,
                                         double maxWeightScale = 1.0,
                                         double amplitudeEps = 1e-7);

    // Permutation index mapping Gaussian FCHK 15G AO index (0..14) -> Canonical/Molden 15G index (0..14)
    static const std::array<int, 15>& gaussian15GToCanonicalMap();
};

class GaussianIntegrals {
public:
    // Exact 3D overlap integral between two unnormalized Cartesian primitives:
    //   int (x-Ax)^a1 (y-Ay)^b1 (z-Az)^c1 exp(-alpha1 |r-A|^2) * (x-Bx)^a2 (y-By)^b2 (z-Bz)^c2 exp(-alpha2 |r-B|^2) d^3r
    static double primitiveCartesianOverlap(const Vec3d& A, int a1, int b1, int c1, double alpha1,
                                            const Vec3d& B, int a2, int b2, int c2, double alpha2);

    // Self-overlap S_{00} of a single contracted shell's first AO (O(K_prim^2), zero global N_b^2 allocation)
    static double computeShellFirstAoSelfOverlap(const CanonicalShell& sh);

    // Shell-row-blocked Mulliken gross atomic population accumulation (O(maxShellAo * N_basis) memory, <= 32768 AOs)
    static bool computeMullikenGrossAtomPopulations(const WavefunctionData& wfn,
                                                    size_t atomCount,
                                                    std::vector<double>& outGrossAtomPop);

    // Builds full N_basis x N_basis AO overlap matrix S (row-major) for canonical WavefunctionData
    static std::vector<double> computeOverlapMatrix(const WavefunctionData& wfn);

    // Verifies Tr(P*S) electron count and max |C^T * S * C - I| MO orthonormality
    static WavefunctionQualityMetrics verifyWavefunctionOrthonormality(const WavefunctionData& wfn);
};

struct GridBuildOptions {
    int targetAxisPoints = 88;        // Adaptive resolution along longest molecular dimension
    double paddingBohr = 4.5;         // Padding around nuclear van der Waals envelope in Bohr
    double cutoffAmplitudeEps = 1e-7;
};

class OrbitalCpuEvaluator {
public:
    // Builds an oriented display-space VolumetricGrid3D whose origin & axes are already mapped into
    // wavefunction nuclear coordinates via `wfn.attachment.alignment` (zero per-voxel matrix transforms!)
    static VolumetricGrid3D makeAlignedSamplingGrid(const WavefunctionData& wfn,
                                                    const GridBuildOptions& opts = {});

    // Multi-threaded double-precision reference evaluation via ParallelExecutor
    static bool evaluateMolecularOrbital(const WavefunctionData& wfn,
                                         int orbitalIndex,
                                         VolumetricGrid3D& inoutGrid);

    static bool evaluateElectronDensity(const WavefunctionData& wfn,
                                        bool spinDensityDifference,
                                        VolumetricGrid3D& inoutGrid);

    struct EspChargeSampleBohr {
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
        float qElec = 0.0f;
        float rEqBohr = 0.1f;
    };

    // Builds an independent diffuse-converged & nuclear-core sub-voxel refined electronic charge cloud from `wfn`
    // (falling back to `wfnSpaceDensityGrid` only for basis-less density cubes), carrying per-sample `rEqBohr`
    // and verifying total electron conservation against occupied MOs (`returns false` if unconverged!).
    static bool buildRefinedEspChargeCloudBohr(const WavefunctionData& wfn,
                                               const VolumetricGrid3D& wfnSpaceDensityGrid,
                                               std::vector<EspChargeSampleBohr>& outSamples,
                                               float* outEquivBallRadiusBohr = nullptr,
                                               double* outIntegratedElectrons = nullptr);

    // Evaluates true Wavefunction Coulomb ESP V_ESP(r_v) at arbitrary surface vertices
    static std::vector<float> evaluateWavefunctionCoulombEspAtVertices(
        const WavefunctionData& wfn,
        const VolumetricGrid3D& wfnSpaceDensityGrid,
        const std::vector<SurfaceVertex3D>& displayVertices);

    // Evaluates clearly-labeled Approximate Atomic-Charge Potential sum_A q_A / |r_v - R_A| (in a.u.)
    static std::vector<float> evaluateApproxChargePotentialAtVertices(
        const Mol3DDocument& doc,
        const std::vector<SurfaceVertex3D>& displayVertices);
};

enum class AttachmentDecision : uint8_t {
    AutoAttachedExact = 0,          // RMSD <= 0.002 A and maxResidual <= 0.005 A
    NeedsGeometryReconciliation = 1,// Same formula/elements, but geometry differs (e.g. initial .gjf vs optimized .fchk)
    IncompatibleStoichiometry = 2   // Different atom count or elements
};

struct WavefunctionAttachReport {
    AttachmentDecision decision = AttachmentDecision::IncompatibleStoichiometry;
    KabschResult3D alignment;
    std::vector<int> wfnToDocAtomMap;
    bool reorderedByGraphIsomorphism = false;
    std::string message;
};

class WavefunctionAlignment {
public:
    static constexpr double kAutoAttachMaxRmsdAng = 0.002;
    static constexpr double kAutoAttachMaxAtomResidualAng = 0.005;

    // Evaluates Kabsch SO(3) correspondence between `wfn` and currently displayed `doc`
    static WavefunctionAttachReport analyzeAttachment(const Mol3DDocument& doc,
                                                      const WavefunctionData& wfn);

    // Commits attachment onto `wfn` (either keeping `doc` display coordinates via inverse Kabsch grid transform,
    // or updating `doc` nuclear coordinates to match `wfn` when `adoptWavefunctionGeometry == true`).
    static bool commitAttachment(Mol3DDocument& doc,
                                 WavefunctionData& wfn,
                                 const WavefunctionAttachReport& report,
                                 bool adoptWavefunctionGeometry);
};

class MarchingCubes3D {
public:
    // Extracts smooth dual-phase (+isovalue and -isovalue) or single-phase (+isovalue) triangle meshes
    // in display Angstrom coordinates using `ParallelExecutor`, transforming grid-space gradients via A^-T
    // and back-rotating from wavefunction Bohr frame to display Angstrom frame when `alignment` is active!
    static IsosurfaceMesh3D extractIsosurface(const VolumetricGrid3D& wfnSpaceGrid,
                                              float isovalue,
                                              bool extractNegativeLobe,
                                              ColorRGBA positiveColor,
                                              ColorRGBA negativeColor,
                                              const WavefunctionAttachmentState* attachment = nullptr);

    // Colors positiveVertices of a density isosurface using a continuous red (negative, nucleophilic) ->
    // white (neutral) -> blue (positive, electrophilic) scientific ESP color ramp!
    static void applyEspPotentialColors(std::vector<SurfaceVertex3D>& vertices,
                                        const std::vector<float>& potentialsAu,
                                        float minAu,
                                        float maxAu,
                                        float alpha = 0.88f);
};

} // namespace xdc::mol3d
