// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "SpectroscopyAndHessian.hpp"
#include <QFile>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <iomanip>
#include <sstream>

namespace xdc::mol3d {

namespace {

// NIST CODATA 2022 exact conversion factor: (1 / (2*pi*c*100)) * sqrt(E_h / (a_0^2 * m_u)) = 5140.4871436 cm^-1
constexpr double kHessianAuToCm1 = 5140.4871436;
constexpr double kEvNmProduct = 1239.841984332; // h*c in eV*nm

// General dense symmetric NxN Jacobi eigensolver: A = V * diag(evals) * V^T (sorted ascending)
void jacobiSymmetricDense(int n, const std::vector<double>& symA,
                          std::vector<double>& outEvals,
                          std::vector<double>& outEvecsColMajor) {
    std::vector<double> A = symA;
    std::vector<double> V(size_t(n * n), 0.0);
    for (int i = 0; i < n; ++i) V[size_t(i * n + i)] = 1.0;

    for (int sweep = 0; sweep < 80; ++sweep) {
        double maxOff = 0.0;
        for (int p = 0; p < n; ++p)
            for (int q = p + 1; q < n; ++q)
                maxOff = std::max(maxOff, std::abs(A[size_t(p * n + q)]));
        if (maxOff < 1e-13) break;

        for (int p = 0; p < n; ++p) {
            for (int q = p + 1; q < n; ++q) {
                double apq = A[size_t(p * n + q)];
                if (std::abs(apq) < 1e-14) continue;
                double app = A[size_t(p * n + p)];
                double aqq = A[size_t(q * n + q)];
                double tau = (aqq - app) / (2.0 * apq);
                double t = (tau >= 0.0)
                    ? (1.0 / (tau + std::sqrt(1.0 + tau * tau)))
                    : (-1.0 / (-tau + std::sqrt(1.0 + tau * tau)));
                double c = 1.0 / std::sqrt(1.0 + t * t);
                double s = t * c;

                A[size_t(p * n + p)] = app - t * apq;
                A[size_t(q * n + q)] = aqq + t * apq;
                A[size_t(p * n + q)] = A[size_t(q * n + p)] = 0.0;

                for (int r = 0; r < n; ++r) {
                    if (r == p || r == q) continue;
                    double arp = A[size_t(r * n + p)];
                    double arq = A[size_t(r * n + q)];
                    A[size_t(r * n + p)] = A[size_t(p * n + r)] = c * arp - s * arq;
                    A[size_t(r * n + q)] = A[size_t(q * n + r)] = s * arp + c * arq;
                }
                for (int r = 0; r < n; ++r) {
                    double vrp = V[size_t(r * n + p)];
                    double vrq = V[size_t(r * n + q)];
                    V[size_t(r * n + p)] = c * vrp - s * vrq;
                    V[size_t(r * n + q)] = s * vrp + c * vrq;
                }
            }
        }
    }

    std::vector<int> order(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) order[size_t(i)] = i;
    std::sort(order.begin(), order.end(), [&](int a, int b) {
        return A[size_t(a * n + a)] < A[size_t(b * n + b)];
    });

    outEvals.resize(size_t(n));
    outEvecsColMajor.assign(size_t(n * n), 0.0);
    for (int col = 0; col < n; ++col) {
        int src = order[size_t(col)];
        outEvals[size_t(col)] = A[size_t(src * n + src)];
        for (int row = 0; row < n; ++row) {
            outEvecsColMajor[size_t(col * n + row)] = V[size_t(row * n + src)];
        }
    }
}

} // namespace

double SpectroscopyAndHessian::evaluateNormalizedLineshape(double dx,
                                                           double fwhm,
                                                           BroadeningLineshape shape,
                                                           double pseudoVoigtGaussWeight) {
    const double safeFwhm = std::max(1e-6, fwhm);
    const double w = safeFwhm / (2.0 * std::sqrt(std::log(2.0))); // Delta_{1/e}: G(0) = 1 / (sqrt(pi) * w)
    const double u = dx / w;
    const double g = (std::abs(u) < 16.0) ? (std::exp(-u * u) / (std::sqrt(kPiD) * w)) : 0.0;

    if (shape == BroadeningLineshape::Gaussian) return g;

    const double gamma = 0.5 * safeFwhm;
    const double l = gamma / (kPiD * (dx * dx + gamma * gamma));
    if (shape == BroadeningLineshape::Lorentzian) return l;

    const double wg = std::clamp(pseudoVoigtGaussWeight, 0.0, 1.0);
    return wg * g + (1.0 - wg) * l;
}

SimulatedSpectrumCurve SpectroscopyAndHessian::simulateVibrationalSpectrum(
    const std::vector<NormalMode3D>& modes,
    const VibrationalSpectrumOptions& opts) {
    SimulatedSpectrumCurve curve;
    curve.reversedXAxis = opts.reverseWavenumberAxis;
    curve.xAxisLabel = "Wavenumber (cm⁻¹)";
    if (opts.ramanMode) {
        curve.title = "Simulated Raman Spectrum";
        curve.yAxisLabel = "Raman Scattering Intensity (arb. units)";
        curve.stickAxisLabel = "Raman Activity (Å⁴/amu)";
    } else if (opts.plotIrAsPercentTransmittance) {
        curve.title = "Simulated IR Spectrum (% Transmittance)";
        curve.yAxisLabel = "Transmittance (%T)";
        curve.stickAxisLabel = "IR Intensity (km/mol)";
    } else {
        curve.title = "Simulated IR Absorption Spectrum";
        curve.yAxisLabel = "Molar Absorptivity ε (L·mol⁻¹·cm⁻¹)";
        curve.stickAxisLabel = "IR Intensity (km/mol)";
    }

    const double xMin = std::min(opts.minCm1, opts.maxCm1);
    const double xMax = std::max(opts.minCm1 + 10.0, opts.maxCm1);
    const double fwhmSafe = std::max(0.05, opts.fwhmCm1);
    const int minAdaptivePts = static_cast<int>(std::ceil((xMax - xMin) / std::max(0.02, fwhmSafe / 6.0))) + 1;
    const int nBasePts = std::clamp(std::max(opts.gridPoints, minAdaptivePts), 100, 36000);

    const double nu0 = 1.0e7 / std::max(100.0, opts.ramanLaserNm); // Laser wavenumber in cm^-1
    const double tempK = std::max(10.0, opts.temperatureK);
    const double irPrefactor = 100.0 / std::log(10.0); // Decadic molar absorptivity prefactor from km/mol

    struct ActivePeak {
        double nuScaled = 0.0;
        double intensity = 0.0;
    };
    std::vector<ActivePeak> peaks;

    for (size_t m = 0; m < modes.size(); ++m) {
        const auto& md = modes[m];
        if (md.frequencyCm1 <= 0.5) continue; // Exclude imaginary (<0) and zero modes from IR/Stokes Raman
        double nu = md.frequencyCm1 * opts.frequencyScaleFactor;
        double strength = 0.0;
        if (opts.ramanMode) {
            if (!md.hasRamanActivity && md.ramanActivity <= 0.0) continue;
            double dNu = std::max(1.0, nu0 - nu);
            // Boltzmann Bose-Einstein factor 1 - exp(-h*c*nu / (k_B * T)), h*c/k_B = 1.438776877 cm*K
            double bose = -std::expm1(-1.438776877 * nu / tempK);
            strength = 1.0e-12 * std::pow(dNu, 4.0) * md.ramanActivity / (nu * std::max(1e-8, bose));
        } else {
            if (!md.hasIrIntensity) continue;
            strength = std::max(0.0, md.irIntensity);
        }
        peaks.push_back({nu, strength});
        curve.sticks.push_back({int(m), nu, opts.ramanMode ? md.ramanActivity : md.irIntensity,
                                md.symmetry.empty() ? ("Mode " + std::to_string(m + 1)) : md.symmetry});
    }

    // Merge uniform FWHM-adaptive grid with dense local peak-neighborhood points (+-8*FWHM at dx = FWHM/8)
    // so even ultra-narrow 0.02 cm^-1 peaks over 400..4000 cm^-1 preserve BOTH exact peak height AND exact unit area!
    curve.xValues.reserve(size_t(nBasePts) + peaks.size() * 130);
    for (int i = 0; i < nBasePts; ++i) {
        curve.xValues.push_back(xMin + (xMax - xMin) * double(i) / double(nBasePts - 1));
    }
    const double localStep = std::max(1e-4, std::max(0.005, opts.fwhmCm1) / 8.0);
    for (const auto& pk : peaks) {
        for (int k = -64; k <= 64; ++k) {
            double xLoc = pk.nuScaled + double(k) * localStep;
            if (xLoc >= xMin && xLoc <= xMax) curve.xValues.push_back(xLoc);
        }
    }
    std::sort(curve.xValues.begin(), curve.xValues.end());
    curve.xValues.erase(std::unique(curve.xValues.begin(), curve.xValues.end(),
                                    [](double a, double b) { return std::abs(a - b) < 1e-7; }),
                        curve.xValues.end());
    const size_t nPts = curve.xValues.size();
    curve.yValues.assign(nPts, (!opts.ramanMode && opts.plotIrAsPercentTransmittance) ? 100.0 : 0.0);

    for (size_t i = 0; i < nPts; ++i) {
        double x = curve.xValues[i];
        double sumVal = 0.0;
        for (const auto& pk : peaks) {
            double prof = evaluateNormalizedLineshape(x - pk.nuScaled, opts.fwhmCm1,
                                                      opts.lineshape, opts.pseudoVoigtGaussWeight);
            sumVal += pk.intensity * prof;
        }
        if (opts.ramanMode) {
            curve.yValues[i] = sumVal;
        } else {
            double eps = irPrefactor * sumVal;
            if (opts.plotIrAsPercentTransmittance) {
                double absorbance = eps * std::max(1e-5, opts.irConcentrationMolL);
                curve.yValues[i] = 100.0 * std::pow(10.0, - std::min(4.0, absorbance));
            } else {
                curve.yValues[i] = eps;
            }
        }
    }
    return curve;
}

SimulatedSpectrumCurve SpectroscopyAndHessian::simulateElectronicSpectrum(
    const std::vector<ElectronicTransition3D>& transitions,
    const ElectronicSpectrumOptions& opts) {
    SimulatedSpectrumCurve curve;
    curve.isSignedSignal = opts.ecdMode;
    const bool plotNm = (opts.xUnit == SpectrumDomainUnit::WavelengthNm);
    curve.xAxisLabel = plotNm ? "Wavelength λ (nm)" : "Excitation Energy E (eV)";
    if (opts.ecdMode) {
        curve.title = opts.invertEnantiomerEcd
            ? "Simulated ECD Spectrum (Inverted Enantiomer −Δε)"
            : "Simulated Electronic Circular Dichroism (ECD)";
        curve.yAxisLabel = "Δε (L·mol⁻¹·cm⁻¹)";
        curve.stickAxisLabel = opts.preferVelocityGauge
            ? "R(velocity) (10⁻⁴⁰ cgs)"
            : "R(length) (10⁻⁴⁰ cgs)";
    } else {
        curve.title = "Simulated UV-Vis Absorption Spectrum";
        curve.yAxisLabel = "ε (L·mol⁻¹·cm⁻¹)";
        curve.stickAxisLabel = "Oscillator Strength f";
    }

    const double xMin = plotNm ? std::max(40.0, std::min(opts.minNm, opts.maxNm)) : std::max(0.1, std::min(opts.minEv, opts.maxEv));
    const double xMax = plotNm ? std::max(xMin + 10.0, opts.maxNm) : std::max(xMin + 0.2, opts.maxEv);
    const double eSpan = plotNm ? std::abs(kEvNmProduct / xMin - kEvNmProduct / xMax) : (xMax - xMin);
    const int minElecPts = static_cast<int>(std::ceil(eSpan / std::max(0.002, opts.fwhmEv / 8.0))) + 1;
    const int nBasePts = std::clamp(std::max(opts.gridPoints, minElecPts), 100, 36000);

    const double uvCoeff = opts.specDisRoundedUvPrefactor ? 28700.0 : 28706.6910;
    const double ecdSign = opts.invertEnantiomerEcd ? -1.0 : 1.0;

    struct ActiveElec {
        double energyEv = 0.0;
        double strength = 0.0;
    };
    std::vector<ActiveElec> active;
    bool usedVel = false, usedLen = false;

    for (const auto& tr : transitions) {
        double Ek = tr.excitationEnergyEv + opts.energyShiftEv;
        if (Ek <= 0.05 && tr.wavelengthNm > 1.0) {
            Ek = (kEvNmProduct / tr.wavelengthNm) + opts.energyShiftEv;
        }
        if (Ek <= 0.05) continue;

        double sVal = 0.0;
        if (opts.ecdMode) {
            if (opts.preferVelocityGauge && tr.hasRotatoryVelocity) { sVal = tr.rotatoryStrengthVelocityCgs; usedVel = true; }
            else if (tr.hasRotatoryLength) { sVal = tr.rotatoryStrengthLengthCgs; usedLen = true; }
            else if (tr.hasRotatoryVelocity) { sVal = tr.rotatoryStrengthVelocityCgs; usedVel = true; }
            else continue;
            sVal *= ecdSign;
        } else {
            sVal = std::max(0.0, tr.oscillatorStrength);
        }

        double stickX = plotNm ? (kEvNmProduct / Ek) : Ek;
        curve.sticks.push_back({tr.stateNumber, stickX, sVal,
                                tr.label.empty() ? ("S" + std::to_string(tr.stateNumber)) : tr.label});
        active.push_back({Ek, sVal});
    }
    if (opts.ecdMode) {
        if (usedVel && usedLen) curve.stickAxisLabel = "R(mixed vel/len) (10⁻⁴⁰ cgs)";
        else if (usedLen)       curve.stickAxisLabel = "R(length) (10⁻⁴⁰ cgs)";
        else                    curve.stickAxisLabel = "R(velocity) (10⁻⁴⁰ cgs)";
    }

    curve.xValues.reserve(size_t(nBasePts) + active.size() * 98);
    for (int i = 0; i < nBasePts; ++i) {
        curve.xValues.push_back(xMin + (xMax - xMin) * double(i) / double(nBasePts - 1));
    }
    const double eStepLoc = std::max(1e-4, std::max(0.005, opts.fwhmEv) / 8.0);
    for (const auto& pk : active) {
        for (int k = -48; k <= 48; ++k) {
            double eLoc = pk.energyEv + double(k) * eStepLoc;
            if (eLoc <= 0.02) continue;
            double xLoc = plotNm ? (kEvNmProduct / eLoc) : eLoc;
            if (xLoc >= xMin && xLoc <= xMax) curve.xValues.push_back(xLoc);
        }
    }
    std::sort(curve.xValues.begin(), curve.xValues.end());
    curve.xValues.erase(std::unique(curve.xValues.begin(), curve.xValues.end(),
                                    [](double a, double b) { return std::abs(a - b) < 1e-7; }),
                        curve.xValues.end());
    const size_t nPts = curve.xValues.size();
    curve.yValues.assign(nPts, 0.0);

    for (size_t i = 0; i < nPts; ++i) {
        double x = curve.xValues[i];
        double E = plotNm ? (kEvNmProduct / x) : x;
        double val = 0.0;
        for (const auto& pk : active) {
            double prof = evaluateNormalizedLineshape(E - pk.energyEv, opts.fwhmEv,
                                                      opts.lineshape, opts.pseudoVoigtGaussWeight);
            if (opts.ecdMode) {
                val += (pk.energyEv * pk.strength * prof) / 22.96;
            } else {
                val += uvCoeff * pk.strength * prof;
            }
        }
        curve.yValues[i] = val;
    }
    return curve;
}

std::string SpectroscopyAndHessian::exportSpectrumCsv(const SimulatedSpectrumCurve& curve) {
    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss << "# " << curve.title << "\n";
    if (!curve.sticks.empty()) {
        oss << "# Underlying Transitions / Vibrational Sticks (" << curve.xAxisLabel << ", " << curve.stickAxisLabel << "):\n";
        oss << std::fixed << std::setprecision(6);
        for (const auto& st : curve.sticks) {
            oss << "#   [" << st.index << "] " << st.label << ": " << st.positionX << ", " << st.rawStrength << "\n";
        }
    }
    oss << "\"" << curve.xAxisLabel << "\",\"" << curve.yAxisLabel << "\"\n";
    oss << std::fixed << std::setprecision(6);
    for (size_t i = 0; i < std::min(curve.xValues.size(), curve.yValues.size()); ++i) {
        oss << curve.xValues[i] << "," << curve.yValues[i] << "\n";
    }
    return oss.str();
}

bool SpectroscopyAndHessian::applyNormalModeDisplacement(Mol3DDocument& doc,
                                                         const std::vector<Vec3d>& immutableInitialPositions,
                                                         int modeIndex,
                                                         double alphaMaxAtomDispAng) {
    if (modeIndex < 0 || size_t(modeIndex) >= doc.normalModes.size()) return false;
    const auto& nm = doc.normalModes[size_t(modeIndex)];
    if (nm.displacements.size() != doc.atoms.size() || immutableInitialPositions.size() != doc.atoms.size()) {
        return false;
    }

    double maxAtomNorm = 0.0;
    for (const auto& d : nm.displacements) {
        maxAtomNorm = std::max(maxAtomNorm, d.norm());
    }
    if (maxAtomNorm < 1e-10) return false;

    const double scale = alphaMaxAtomDispAng / maxAtomNorm;
    for (size_t i = 0; i < doc.atoms.size(); ++i) {
        doc.atoms[i].pos = immutableInitialPositions[i] + nm.displacements[i] * scale;
    }
    doc.bumpGeometryRevision();
    return true;
}

bool SpectroscopyAndHessian::recomputeVibrationsFromHessian(Mol3DDocument& doc,
                                                            std::string* outDiagnostic) {
    const size_t nAtoms = doc.atoms.size();
    const int dim = int(3 * nAtoms);
    if (nAtoms == 0 || !doc.cartesianHessian.valid ||
        doc.cartesianHessian.hessianMatrixEhBohr2.size() != size_t(dim * dim)) {
        if (outDiagnostic) {
            *outDiagnostic = "当前未加载完整直角坐标力常数矩阵 (Hessian)，请挂载含 Cartesian Force Constants 的 .fchk 或 ORCA .hess 文件以精确重算同位素频移。";
        }
        return false;
    }

    const auto& H = doc.cartesianHessian.hessianMatrixEhBohr2;
    std::vector<Vec3d> coordsBohr(nAtoms);
    if (doc.cartesianHessian.equilibriumCoordsBohr.size() == nAtoms) {
        coordsBohr = doc.cartesianHessian.equilibriumCoordsBohr;
    } else {
        for (size_t i = 0; i < nAtoms; ++i) coordsBohr[i] = doc.atoms[i].pos * kAngstromToBohr;
    }

    // 1. Recompute isotopic masses m_i (u) and mass-weighted COM in Bohr
    std::vector<double> mass(nAtoms, 1.0);
    std::vector<double> invSqrtM(size_t(dim), 1.0);
    double totalMass = 0.0;
    Vec3d comBohr{};
    for (size_t i = 0; i < nAtoms; ++i) {
        mass[i] = std::max(0.5, doc.atoms[i].effectiveMassAmu());
        double ism = 1.0 / std::sqrt(mass[i]);
        invSqrtM[i * 3 + 0] = invSqrtM[i * 3 + 1] = invSqrtM[i * 3 + 2] = ism;
        comBohr += coordsBohr[i] * mass[i];
        totalMass += mass[i];
    }
    comBohr = comBohr / std::max(1e-12, totalMass);

    // 2. Mass-weighted symmetric Hessian F_{ab} = 0.5 * (H_{ab} + H_{ba}) / sqrt(m_a * m_b)
    std::vector<double> F(size_t(dim * dim), 0.0);
    for (int r = 0; r < dim; ++r) {
        for (int c = r; c < dim; ++c) {
            double hSym = 0.5 * (H[size_t(r * dim + c)] + H[size_t(c * dim + r)]);
            double fVal = hSym * invSqrtM[size_t(r)] * invSqrtM[size_t(c)];
            F[size_t(r * dim + c)] = F[size_t(c * dim + r)] = fVal;
        }
    }

    // 3. Construct the 6 candidate Eckart translation + rotation vectors in mass-weighted space,
    //    orthonormalize via modified Gram-Schmidt with rank threshold to get D (rank 3 atom, 5 linear, 6 nonlinear),
    //    and complete D into an exact orthonormal basis [D | B] so B^T B = I and D^T B = 0!
    std::vector<std::vector<double>> candD(6, std::vector<double>(size_t(dim), 0.0));
    for (size_t i = 0; i < nAtoms; ++i) {
        double sm = std::sqrt(mass[i]);
        Vec3d q = coordsBohr[i] - comBohr;
        // Translations T_x, T_y, T_z
        candD[0][i * 3 + 0] = sm;
        candD[1][i * 3 + 1] = sm;
        candD[2][i * 3 + 2] = sm;
        // Infinitesimal Rotations R_alpha = sqrt(m_i) * (e_alpha x q_i)
        Vec3d rx = Vec3d{1.0, 0.0, 0.0}.cross(q) * sm;
        Vec3d ry = Vec3d{0.0, 1.0, 0.0}.cross(q) * sm;
        Vec3d rz = Vec3d{0.0, 0.0, 1.0}.cross(q) * sm;
        candD[3][i * 3 + 0] = rx.x; candD[3][i * 3 + 1] = rx.y; candD[3][i * 3 + 2] = rx.z;
        candD[4][i * 3 + 0] = ry.x; candD[4][i * 3 + 1] = ry.y; candD[4][i * 3 + 2] = ry.z;
        candD[5][i * 3 + 0] = rz.x; candD[5][i * 3 + 1] = rz.y; candD[5][i * 3 + 2] = rz.z;
    }

    auto vecDot = [&](const std::vector<double>& a, const std::vector<double>& b) -> double {
        double s = 0.0;
        for (int k = 0; k < dim; ++k) s += a[size_t(k)] * b[size_t(k)];
        return s;
    };

    std::vector<std::vector<double>> D;
    for (auto& v : candD) {
        // Two-pass Modified Gram-Schmidt for machine-precision orthogonality
        for (int pass = 0; pass < 2; ++pass) {
            for (const auto& dCol : D) {
                double p = vecDot(v, dCol);
                for (int k = 0; k < dim; ++k) v[size_t(k)] -= p * dCol[size_t(k)];
            }
        }
        double nrm = std::sqrt(vecDot(v, v));
        if (nrm > 1e-6) {
            for (double& x : v) x /= nrm;
            D.push_back(std::move(v));
        }
    }

    // Build orthonormal vibrational complement B (columns of size dim, count nVib = dim - D.size())
    std::vector<std::vector<double>> B;
    const int nVib = dim - int(D.size());
    if (nVib <= 0) {
        doc.normalModes.clear();
        return true;
    }
    B.reserve(size_t(nVib));
    for (int e = 0; e < dim && int(B.size()) < nVib; ++e) {
        std::vector<double> v(size_t(dim), 0.0);
        v[size_t(e)] = 1.0;
        for (int pass = 0; pass < 2; ++pass) {
            for (const auto& dCol : D) {
                double p = vecDot(v, dCol);
                for (int k = 0; k < dim; ++k) v[size_t(k)] -= p * dCol[size_t(k)];
            }
            for (const auto& bCol : B) {
                double p = vecDot(v, bCol);
                for (int k = 0; k < dim; ++k) v[size_t(k)] -= p * bCol[size_t(k)];
            }
        }
        double nrm = std::sqrt(vecDot(v, v));
        if (nrm > 1e-5) {
            for (double& x : v) x /= nrm;
            B.push_back(std::move(v));
        }
    }

    // 4. Form F_vib = B^T * F * B (nVib x nVib) and diagonalize!
    const int mVib = int(B.size());
    std::vector<double> FB(size_t(dim * mVib), 0.0);
    for (int j = 0; j < mVib; ++j) {
        for (int r = 0; r < dim; ++r) {
            double acc = 0.0;
            for (int k = 0; k < dim; ++k) acc += F[size_t(r * dim + k)] * B[size_t(j)][size_t(k)];
            FB[size_t(j * dim + r)] = acc;
        }
    }
    std::vector<double> Fvib(size_t(mVib * mVib), 0.0);
    for (int i = 0; i < mVib; ++i) {
        for (int j = i; j < mVib; ++j) {
            double acc = 0.0;
            for (int k = 0; k < dim; ++k) acc += B[size_t(i)][size_t(k)] * FB[size_t(j * dim + k)];
            Fvib[size_t(i * mVib + j)] = Fvib[size_t(j * mVib + i)] = acc;
        }
    }

    std::vector<double> lambdas, uCols;
    jacobiSymmetricDense(mVib, Fvib, lambdas, uCols);

    const bool hasDipDeriv = (doc.cartesianHessian.dipoleDerivativesAu.size() == size_t(3 * dim));
    std::vector<NormalMode3D> newModes;
    newModes.reserve(size_t(mVib));

    for (int m = 0; m < mVib; ++m) {
        double lam = lambdas[size_t(m)];
        NormalMode3D nm;
        nm.frequencyCm1 = (lam >= 0.0 ? 1.0 : -1.0) * kHessianAuToCm1 * std::sqrt(std::abs(lam));

        // v_m = M^(-1/2) * B * u_m
        std::vector<double> vCart(size_t(dim), 0.0);
        for (int j = 0; j < mVib; ++j) {
            double ujm = uCols[size_t(m * mVib + j)];
            for (int r = 0; r < dim; ++r) vCart[size_t(r)] += B[size_t(j)][size_t(r)] * ujm;
        }
        double vNormSq = 0.0;
        for (int r = 0; r < dim; ++r) {
            vCart[size_t(r)] *= invSqrtM[size_t(r)];
            vNormSq += vCart[size_t(r)] * vCart[size_t(r)];
        }
        nm.reducedMassAmu = (vNormSq > 1e-16) ? (1.0 / vNormSq) : 0.0;
        // Preserve negative curvature sign for imaginary saddle-point modes!
        double curvSign = (lam >= 0.0) ? 1.0 : -1.0;
        nm.forceConstantMdyneAng = curvSign * 5.89182e-7 * nm.frequencyCm1 * nm.frequencyCm1 * nm.reducedMassAmu;

        // If Cartesian dipole derivatives (3 x 3N in atomic units e) exist (e.g. from Gaussian .fchk!),
        // recompute exact isotopic IR intensity in km/mol: I_m = 974.88011 * sum_{alpha=0..2} (dmu_alpha/dQ_m)^2!
        if (hasDipDeriv) {
            double dmuSq = 0.0;
            for (int alpha = 0; alpha < 3; ++alpha) {
                double acc = 0.0;
                for (int r = 0; r < dim; ++r) {
                    acc += doc.cartesianHessian.dipoleDerivativesAu[size_t(alpha * dim + r)] * vCart[size_t(r)];
                }
                dmuSq += acc * acc;
            }
            nm.irIntensity = 974.88011 * dmuSq;
            nm.hasIrIntensity = true;
        } else {
            nm.irIntensity = 0.0;
            nm.hasIrIntensity = false; // IR intensities require analytical dipole derivatives
        }

        double vNorm = std::sqrt(std::max(1e-24, vNormSq));
        nm.displacements.resize(nAtoms);
        for (size_t a = 0; a < nAtoms; ++a) {
            nm.displacements[a] = {
                vCart[a * 3 + 0] / vNorm,
                vCart[a * 3 + 1] / vNorm,
                vCart[a * 3 + 2] / vNorm
            };
        }
        newModes.push_back(std::move(nm));
    }

    doc.normalModes = std::move(newModes);
    return true;
}

bool SpectroscopyAndHessian::parseOrcaHessianText(const std::string& text,
                                                  StoredCartesianHessian3D& outHessian,
                                                  std::vector<int>* outAtomicNumbers,
                                                  std::vector<double>* outMassesAmu,
                                                  std::string* outError) {
    std::istringstream iss(text);
    std::vector<std::string> lines;
    std::string ln;
    while (std::getline(iss, ln)) {
        if (!ln.empty() && ln.back() == '\r') ln.pop_back();
        lines.push_back(ln);
    }

    outHessian = {};
    if (outAtomicNumbers) outAtomicNumbers->clear();
    if (outMassesAmu) outMassesAmu->clear();

    auto splitW = [](const std::string& s) {
        std::vector<std::string> t;
        std::istringstream ss(s);
        std::string w;
        while (ss >> w) t.push_back(w);
        return t;
    };

    for (size_t i = 0; i < lines.size(); ++i) {
        std::string tr = lines[i];
        while (!tr.empty() && std::isspace(static_cast<unsigned char>(tr.front()))) tr.erase(tr.begin());
        while (!tr.empty() && std::isspace(static_cast<unsigned char>(tr.back()))) tr.pop_back();

        if (tr == "$atoms" && i + 1 < lines.size()) {
            int nAtoms = std::atoi(lines[++i].c_str());
            if (nAtoms < 0 || nAtoms > 2000) {
                if (outError) *outError = "ORCA .hess $atoms 原子数越界。";
                return false;
            }
            for (int a = 0; a < nAtoms; ++a) {
                if (i + 1 >= lines.size()) {
                    if (outError) *outError = "ORCA .hess $atoms 块不完整。";
                    return false;
                }
                auto toks = splitW(lines[++i]);
                double m = 0, x = 0, y = 0, zc = 0;
                int z = (toks.size() >= 5) ? atomicNumberFromSymbol3D(toks[0]) : 0;
                if (z <= 0 || !parseDoubleC(toks[1], m) ||
                    !parseDoubleC(toks[2], x) || !parseDoubleC(toks[3], y) || !parseDoubleC(toks[4], zc)) {
                    if (outError) *outError = "ORCA .hess $atoms 坐标或质量解析失败。";
                    return false;
                }
                if (outAtomicNumbers) outAtomicNumbers->push_back(z);
                if (outMassesAmu) outMassesAmu->push_back(m);
                outHessian.equilibriumCoordsBohr.push_back({x, y, zc});
            }
        } else if (tr == "$hessian" && i + 1 < lines.size()) {
            int dim = std::atoi(lines[++i].c_str());
            if (dim <= 0 || dim > 6000 || (dim % 3) != 0) {
                if (outError) *outError = "ORCA .hess $hessian 矩阵维度非法。";
                return false;
            }
            outHessian.hessianMatrixEhBohr2.assign(size_t(dim) * size_t(dim), 0.0);
            std::vector<uint8_t> filled(size_t(dim) * size_t(dim), 0);
            size_t filledCount = 0;
            size_t k = i + 1;
            while (k < lines.size()) {
                auto colHdr = splitW(lines[k]);
                if (colHdr.empty() || colHdr[0][0] == '$') break;
                std::vector<int> cols;
                bool okCols = true;
                for (const auto& ct : colHdr) {
                    char* ep = nullptr;
                    long cv = std::strtol(ct.c_str(), &ep, 10);
                    if (ep == ct.c_str() || *ep != '\0' || cv < 0 || cv >= dim) { okCols = false; break; }
                    cols.push_back(int(cv));
                }
                if (!okCols || cols.empty()) break;
                ++k;
                for (int r = 0; r < dim && k < lines.size(); ++r, ++k) {
                    auto rowT = splitW(lines[k]);
                    if (rowT.size() < 1 + cols.size()) break;
                    char* rep = nullptr;
                    long rowIdx = std::strtol(rowT[0].c_str(), &rep, 10);
                    if (rep == rowT[0].c_str() || *rep != '\0' || rowIdx < 0 || rowIdx >= dim) break;
                    for (size_t c = 0; c < cols.size(); ++c) {
                        double hv = 0.0;
                        if (!parseDoubleC(rowT[1 + c], hv)) {
                            if (outError) *outError = "ORCA .hess $hessian 包含非法浮点值。";
                            return false;
                        }
                        size_t idx = size_t(rowIdx) * size_t(dim) + size_t(cols[c]);
                        if (!filled[idx]) { filled[idx] = 1; ++filledCount; }
                        outHessian.hessianMatrixEhBohr2[idx] = hv;
                    }
                }
            }
            if (filledCount != size_t(dim) * size_t(dim)) {
                if (outError) *outError = "ORCA .hess $hessian 数据被截断，未填满完整 3N×3N 矩阵。";
                return false;
            }
            // Verify approximate symmetry and symmetrize numerical noise
            for (int r = 0; r < dim; ++r) {
                for (int c = r + 1; c < dim; ++c) {
                    double a = outHessian.hessianMatrixEhBohr2[size_t(r * dim + c)];
                    double b = outHessian.hessianMatrixEhBohr2[size_t(c * dim + r)];
                    if (std::abs(a - b) > 1e-2 * std::max(1.0, std::max(std::abs(a), std::abs(b)))) {
                        if (outError) *outError = "ORCA .hess $hessian 矩阵严重非对称。";
                        return false;
                    }
                    double sym = 0.5 * (a + b);
                    outHessian.hessianMatrixEhBohr2[size_t(r * dim + c)] = sym;
                    outHessian.hessianMatrixEhBohr2[size_t(c * dim + r)] = sym;
                }
            }
            outHessian.valid = true;
            i = k - 1;
        } else if (tr == "$dipole_derivatives" && i + 1 < lines.size()) {
            int dim = std::atoi(lines[++i].c_str());
            if (dim > 0 && dim <= 6000) {
                std::vector<double> dd(size_t(3 * dim), 0.0);
                int readRows = 0;
                for (int r = 0; r < dim && i + 1 < lines.size(); ++r) {
                    auto rowT = splitW(lines[++i]);
                    double d0 = 0, d1 = 0, d2 = 0;
                    if (rowT.size() < 3 || !parseDoubleC(rowT[0], d0) ||
                        !parseDoubleC(rowT[1], d1) || !parseDoubleC(rowT[2], d2)) break;
                    dd[size_t(0 * dim + r)] = d0;
                    dd[size_t(1 * dim + r)] = d1;
                    dd[size_t(2 * dim + r)] = d2;
                    ++readRows;
                }
                if (readRows == dim) {
                    outHessian.dipoleDerivativesAu = std::move(dd);
                }
            }
        }
    }

    if (!outHessian.valid) {
        if (outError) *outError = "ORCA .hess 文件中未找到有效的 $hessian 数据块。";
        return false;
    }
    return true;
}

bool SpectroscopyAndHessian::loadOrcaHessianFile(const std::string& filePath,
                                                 Mol3DDocument& inoutDoc,
                                                 std::string* outError) {
    QFile f(QString::fromStdString(filePath));
    if (!f.open(QIODevice::ReadOnly)) {
        if (outError) *outError = "无法打开 ORCA .hess 文件: " + filePath;
        return false;
    }
    QByteArray b = f.readAll();
    std::string txt(b.constData(), size_t(b.size()));
    return applyOrcaHessianText(txt, inoutDoc, outError);
}

bool SpectroscopyAndHessian::applyOrcaHessianText(const std::string& txt,
                                                  Mol3DDocument& inoutDoc,
                                                  std::string* outError) {
    StoredCartesianHessian3D hess;
    std::vector<int> zVec;
    std::vector<double> mVec;
    if (!parseOrcaHessianText(txt, hess, &zVec, &mVec, outError)) return false;

    if (inoutDoc.atoms.empty()) {
        if (zVec.empty() || zVec.size() != hess.equilibriumCoordsBohr.size() ||
            hess.hessianMatrixEhBohr2.size() != size_t(9) * zVec.size() * zVec.size()) {
            if (outError) *outError = "ORCA .hess 文件缺少完整的 $atoms 元素与平衡坐标记录，无法独立构建分子几何。";
            return false;
        }
        for (size_t i = 0; i < zVec.size(); ++i) {
            int ai = inoutDoc.addAtom(zVec[i], hess.equilibriumCoordsBohr[i] * kBohrToAngstrom);
            if (i < mVec.size() && mVec[i] > 0.05) {
                double m = mVec[i];
                inoutDoc.atoms[size_t(ai)].customMassAmu = m;
                int roundedA = static_cast<int>(std::lround(m));
                double stdM = elementInfo3D(zVec[i]).atomicMass;
                if (roundedA > 0 && std::abs(m - exactIsotopeMass3D(zVec[i], roundedA)) < 1.0e-4 &&
                    (std::abs(m - stdM) > 0.08 || (zVec[i] == 1 && roundedA >= 2))) {
                    inoutDoc.atoms[size_t(ai)].isotope = roundedA;
                }
            }
        }
        inoutDoc.perceiveBondsFromDistances(1.24);
    } else {
        if (hess.hessianMatrixEhBohr2.size() != size_t(9) * inoutDoc.atoms.size() * inoutDoc.atoms.size()) {
            if (outError) *outError = "ORCA .hess 原子数与当前 3D 结构不一致。";
            return false;
        }
        // Require complete $atoms element and equilibrium-coordinate records before attaching onto an existing structure!
        if (zVec.empty() || zVec.size() != inoutDoc.atoms.size() ||
            hess.equilibriumCoordsBohr.size() != inoutDoc.atoms.size()) {
            if (outError) {
                *outError = "ORCA .hess 缺少完整的 $atoms 元素与平衡坐标记录，已拒绝仅凭矩阵维度盲目挂载。";
            }
            return false;
        }
        for (size_t i = 0; i < zVec.size(); ++i) {
            if (zVec[i] != inoutDoc.atoms[i].atomicNumber) {
                if (outError) *outError = "ORCA .hess 元素序列与当前 3D 结构不匹配，已拒绝错误挂载。";
                return false;
            }
        }
        // Congruently rotate Hessian if `.hess` equilibrium coordinates are rotated relative to `inoutDoc`!
        std::vector<Vec3d> srcAng(zVec.size()), dstAng(zVec.size());
        for (size_t i = 0; i < zVec.size(); ++i) {
            srcAng[i] = hess.equilibriumCoordsBohr[i] * kBohrToAngstrom;
            dstAng[i] = inoutDoc.atoms[i].pos;
        }
        KabschResult3D kab = solveProperKabschSO3(srcAng, dstAng);
        if (!kab.valid || kab.rmsd > 0.15) {
            if (outError) {
                *outError = "ORCA .hess 平衡几何构型与当前 3D 结构不一致 (RMSD > 0.15 Å)，已拒绝错位力常数挂载。";
            }
            return false;
        }
        const size_t nA = inoutDoc.atoms.size();
        for (size_t wi = 0; wi < std::min(nA, mVec.size()); ++wi) {
            if (mVec[wi] > 0.05 && inoutDoc.atoms[wi].isotope == 0 && inoutDoc.atoms[wi].customMassAmu <= 0.05) {
                inoutDoc.atoms[wi].customMassAmu = mVec[wi];
            }
        }
        const size_t dim = 3 * nA;
        const Mat3d R = kab.rotation;
        const Mat3d RT = R.transposed();
        // Transform equilibrium coordinates into the exact same rotated display Bohr frame as `rotH`
        // so Eckart translation/rotation projection (r_eq x e_rot) matches the rotated Hessian tensor!
        for (size_t wi = 0; wi < nA; ++wi) {
            hess.equilibriumCoordsBohr[wi] = kab.forwardToDisplay(srcAng[wi]) * kAngstromToBohr;
        }
        std::vector<double> rotH(dim * dim, 0.0);
        for (size_t wi = 0; wi < nA; ++wi) {
            for (size_t wj = 0; wj < nA; ++wj) {
                Mat3d blk;
                for (int a = 0; a < 3; ++a)
                    for (int b = 0; b < 3; ++b)
                        blk.m[a][b] = hess.hessianMatrixEhBohr2[(3 * wi + size_t(a)) * dim + (3 * wj + size_t(b))];
                Mat3d rb = R * blk * RT;
                for (int a = 0; a < 3; ++a)
                    for (int b = 0; b < 3; ++b)
                        rotH[(3 * wi + size_t(a)) * dim + (3 * wj + size_t(b))] = rb.m[a][b];
            }
        }
        hess.hessianMatrixEhBohr2 = std::move(rotH);
        if (hess.dipoleDerivativesAu.size() == 3 * dim) {
            std::vector<double> rotD(3 * dim, 0.0);
            for (size_t wi = 0; wi < nA; ++wi) {
                Mat3d dBlk;
                for (int al = 0; al < 3; ++al)
                    for (int be = 0; be < 3; ++be)
                        dBlk.m[al][be] = hess.dipoleDerivativesAu[size_t(al) * dim + (3 * wi + size_t(be))];
                Mat3d rd = R * dBlk * RT;
                for (int al = 0; al < 3; ++al)
                    for (int be = 0; be < 3; ++be)
                        rotD[size_t(al) * dim + (3 * wi + size_t(be))] = rd.m[al][be];
            }
            hess.dipoleDerivativesAu = std::move(rotD);
        }
    }

    inoutDoc.cartesianHessian = std::move(hess);
    return recomputeVibrationsFromHessian(inoutDoc, outError);
}

} // namespace xdc::mol3d
