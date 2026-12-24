// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "Mol3DTypes.hpp"
#include <string>
#include <vector>

namespace xdc::mol3d {

// Multiwfn Main Function 11 normalized unit-area broadening profiles sharing exact user-specified FWHM!
enum class BroadeningLineshape : uint8_t {
    Gaussian = 0,     // Default for UV-Vis & ECD: G(x) = exp(-(x/w)^2) / (sqrt(pi)*w), w = FWHM / (2*sqrt(ln 2))
    Lorentzian = 1,   // Default for IR & Raman:   L(x) = gamma / (pi * (x^2 + gamma^2)), gamma = FWHM / 2
    PseudoVoigt = 2   // P(x) = wGauss * G(x) + (1 - wGauss) * L(x), 0 <= wGauss <= 1
};

enum class SpectrumDomainUnit : uint8_t {
    WavenumberCm1 = 0, // IR & Raman (cm^-1)
    WavelengthNm = 1,  // UV-Vis & ECD (nm, evaluated at E = 1239.841984 / lambda_nm)
    EnergyEv = 2       // UV-Vis & ECD (eV)
};

struct SpectrumStick {
    int index = 0;       // Mode index (IR/Raman) or Excited-state number (UV-Vis/ECD)
    double positionX = 0.0; // cm^-1, nm, or eV matching plotted X axis
    double rawStrength = 0.0; // km/mol (IR), Raman intensity, fosc (UV-Vis), or R in 10^-40 cgs (ECD)
    std::string label;
};

struct SimulatedSpectrumCurve {
    std::string title;
    std::string xAxisLabel;
    std::string yAxisLabel;
    std::string stickAxisLabel;
    bool reversedXAxis = false; // e.g. 4000 -> 400 cm^-1 conventional IR layout
    bool isSignedSignal = false;// True for ECD (+/- Cotton effect around y = 0)
    std::vector<double> xValues;
    std::vector<double> yValues;
    std::vector<SpectrumStick> sticks;
};

struct VibrationalSpectrumOptions {
    bool ramanMode = false;
    BroadeningLineshape lineshape = BroadeningLineshape::Lorentzian;
    double fwhmCm1 = 12.0;          // Multiwfn-style FWHM in cm^-1
    double pseudoVoigtGaussWeight = 0.5;
    double frequencyScaleFactor = 1.0000;
    double minCm1 = 400.0;
    double maxCm1 = 4000.0;
    int gridPoints = 1800;
    bool plotIrAsPercentTransmittance = true; // Peak-down %T = 100 * 10^(-A) vs peak-up epsilon (L mol^-1 cm^-1)
    bool reverseWavenumberAxis = true;        // Classic 4000 -> 400 cm^-1
    double irConcentrationMolL = 0.015;       // Effective c*l (mol L^-1 cm) for %T display scaling
    double ramanLaserNm = 532.0;              // Excitation laser wavelength for Stokes Raman factor
    double temperatureK = 298.15;
};

struct ElectronicSpectrumOptions {
    bool ecdMode = false;
    BroadeningLineshape lineshape = BroadeningLineshape::Gaussian;
    double fwhmEv = 0.40;           // Multiwfn-style FWHM in eV (note: Delta_{1/e} = FWHM / (2*sqrt(ln 2)))
    double pseudoVoigtGaussWeight = 0.5;
    SpectrumDomainUnit xUnit = SpectrumDomainUnit::WavelengthNm;
    double minNm = 180.0;
    double maxNm = 550.0;
    double minEv = 1.8;
    double maxEv = 7.5;
    int gridPoints = 1200;
    double energyShiftEv = 0.0;     // Calibration shift applied to excitation energies E_k
    bool preferVelocityGauge = true;// R(velocity) (origin-independent!) vs R(length) for ECD
    bool invertEnantiomerEcd = false;// Multiplies Delta-epsilon & R by -1 for mirror-enantiomer comparison!
    bool specDisRoundedUvPrefactor = true; // 28700.0 (SpecDis standard) vs 28706.6910
};

class SpectroscopyAndHessian {
public:
    // Multiwfn normalized unit-area broadening kernel P(dx; fwhm)
    static double evaluateNormalizedLineshape(double dx,
                                              double fwhm,
                                              BroadeningLineshape shape,
                                              double pseudoVoigtGaussWeight = 0.5);

    // IR & Stokes Raman spectrum simulation
    static SimulatedSpectrumCurve simulateVibrationalSpectrum(const std::vector<NormalMode3D>& modes,
                                                              const VibrationalSpectrumOptions& opts = {});

    // UV-Vis (epsilon in L mol^-1 cm^-1) & ECD (Delta-epsilon in L mol^-1 cm^-1) simulation
    static SimulatedSpectrumCurve simulateElectronicSpectrum(const std::vector<ElectronicTransition3D>& transitions,
                                                             const ElectronicSpectrumOptions& opts = {});

    // Exports any simulated spectrum + stick table to CSV text
    static std::string exportSpectrumCsv(const SimulatedSpectrumCurve& curve);

    // 3D Manual Displacement along a vibrational normal mode (e.g., to eliminate an imaginary saddle-point frequency!):
    //   r_i(alpha) = r_i^(0) + alpha * (d_{i,m} / max_j ||d_{j,m}||)
    // so `alphaAng = +0.30` moves the most displaced atom by EXACTLY 0.30 Angstroms without cumulative drift!
    static bool applyNormalModeDisplacement(Mol3DDocument& inoutDoc,
                                            const std::vector<Vec3d>& immutableInitialPositions,
                                            int modeIndex,
                                            double alphaMaxAtomDispAng);

    // Exact Isotopologue Mass-Weighted Hessian Eckart Projection & Re-Diagonalization (`5140.4871436 cm^-1`):
    // Projects out the exact rigid-body translation + rotation subspace D (rank 6 nonlinear, rank 5 linear, rank 3 atom)
    // via its orthonormal vibrational complement B (B^T B = I, D^T B = 0), diagonalizes B^T F B, and updates
    // `inoutDoc.normalModes` using each atom's current `effectiveMassAmu()` (e.g. 2H/D, 13C, 15N, 18O)!
    static bool recomputeVibrationsFromHessian(Mol3DDocument& inoutDoc,
                                               std::string* outDiagnostic = nullptr);

    // Parses an external ORCA `.hess` file (`$hessian` + `$atoms`) into `StoredCartesianHessian3D` (and optionally updates modes)
    static bool loadOrcaHessianFile(const std::string& filePath,
                                    Mol3DDocument& inoutDoc,
                                    std::string* outError = nullptr);
    static bool applyOrcaHessianText(const std::string& text,
                                     Mol3DDocument& inoutDoc,
                                     std::string* outError = nullptr);
    static bool parseOrcaHessianText(const std::string& text,
                                     StoredCartesianHessian3D& outHessian,
                                     std::vector<int>* outAtomicNumbers = nullptr,
                                     std::vector<double>* outMassesAmu = nullptr,
                                     std::string* outError = nullptr);
};

} // namespace xdc::mol3d
