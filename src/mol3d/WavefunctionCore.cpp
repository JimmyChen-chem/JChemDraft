// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "WavefunctionCore.hpp"
#include "ForceFieldUFF.hpp"
#include "SpectroscopyAndHessian.hpp"
#include "../core/ParallelExecutor.hpp"
#include <algorithm>
#include <cmath>
#include <sstream>

namespace xdc::mol3d {

double VolumetricGrid3D::voxelVolumeBohr3() const {
    Mat3d A;
    A.m[0][0] = axisXBohr.x; A.m[0][1] = axisYBohr.x; A.m[0][2] = axisZBohr.x;
    A.m[1][0] = axisXBohr.y; A.m[1][1] = axisYBohr.y; A.m[1][2] = axisZBohr.y;
    A.m[2][0] = axisXBohr.z; A.m[2][1] = axisYBohr.z; A.m[2][2] = axisZBohr.z;
    return std::abs(A.determinant());
}

float VolumetricGrid3D::sampleTrilinearBohr(const Vec3d& ptBohr, bool* outInside) const {
    if (nx < 2 || ny < 2 || nz < 2 || values.size() < voxelCount()) {
        if (outInside) *outInside = false;
        return 0.0f;
    }
    Mat3d A;
    A.m[0][0] = axisXBohr.x; A.m[0][1] = axisYBohr.x; A.m[0][2] = axisZBohr.x;
    A.m[1][0] = axisXBohr.y; A.m[1][1] = axisYBohr.y; A.m[1][2] = axisZBohr.y;
    A.m[2][0] = axisXBohr.z; A.m[2][1] = axisYBohr.z; A.m[2][2] = axisZBohr.z;
    bool ok = false;
    Mat3d Ainv = A.inverse(&ok);
    if (!ok) {
        if (outInside) *outInside = false;
        return 0.0f;
    }
    Vec3d uvw = Ainv * (ptBohr - originBohr);
    if (uvw.x < 0.0 || uvw.y < 0.0 || uvw.z < 0.0 ||
        uvw.x > double(nx - 1) || uvw.y > double(ny - 1) || uvw.z > double(nz - 1)) {
        if (outInside) *outInside = false;
        return 0.0f;
    }
    if (outInside) *outInside = true;
    int i0 = std::clamp(int(std::floor(uvw.x)), 0, nx - 2);
    int j0 = std::clamp(int(std::floor(uvw.y)), 0, ny - 2);
    int k0 = std::clamp(int(std::floor(uvw.z)), 0, nz - 2);
    float fx = float(uvw.x - double(i0));
    float fy = float(uvw.y - double(j0));
    float fz = float(uvw.z - double(k0));

    auto at = [&](int i, int j, int k) -> float {
        return values[(size_t(i) * size_t(ny) + size_t(j)) * size_t(nz) + size_t(k)];
    };
    float c00 = at(i0, j0, k0) * (1.0f - fx) + at(i0 + 1, j0, k0) * fx;
    float c01 = at(i0, j0, k0 + 1) * (1.0f - fx) + at(i0 + 1, j0, k0 + 1) * fx;
    float c10 = at(i0, j0 + 1, k0) * (1.0f - fx) + at(i0 + 1, j0 + 1, k0) * fx;
    float c11 = at(i0, j0 + 1, k0 + 1) * (1.0f - fx) + at(i0 + 1, j0 + 1, k0 + 1) * fx;
    float c0 = c00 * (1.0f - fy) + c10 * fy;
    float c1 = c01 * (1.0f - fy) + c11 * fy;
    return c0 * (1.0f - fz) + c1 * fz;
}

int WavefunctionData::findHomoIndex(SpinChannel spin) const {
    int best = -1;
    double bestE = -1e30;
    for (size_t i = 0; i < orbitals.size(); ++i) {
        if (orbitals[i].spin != spin) continue;
        if (orbitals[i].occupancy > 0.05) {
            if (best < 0 || orbitals[i].energyHartree >= bestE - 1e-12) {
                bestE = orbitals[i].energyHartree;
                best = static_cast<int>(i);
            }
        }
    }
    return best;
}

int WavefunctionData::findLumoIndex(SpinChannel spin) const {
    if (!hasVirtualOrbitals) return -1;
    int best = -1;
    double bestE = +1e30;
    for (size_t i = 0; i < orbitals.size(); ++i) {
        if (orbitals[i].spin != spin) continue;
        if (orbitals[i].occupancy <= 0.05) {
            if (best < 0 || orbitals[i].energyHartree < bestE) {
                bestE = orbitals[i].energyHartree;
                best = static_cast<int>(i);
            }
        }
    }
    return best;
}

std::optional<double> WavefunctionData::homoLumoGapEv(SpinChannel spin) const {
    int h = findHomoIndex(spin);
    int l = findLumoIndex(spin);
    if (h < 0 || l < 0) return std::nullopt;
    return (orbitals[size_t(l)].energyHartree - orbitals[size_t(h)].energyHartree) * kHartreeToEv;
}

int BasisConventions::doubleFactorialOdd(int twoNMinus1) {
    if (twoNMinus1 <= 1) return 1;
    int prod = 1;
    for (int k = twoNMinus1; k >= 3; k -= 2) prod *= k;
    return prod;
}

int BasisConventions::cartesianComponentCount(int L) {
    return (L >= 0) ? ((L + 1) * (L + 2)) / 2 : 0;
}

int BasisConventions::pureComponentCount(int L) {
    return (L >= 0) ? (2 * L + 1) : 0;
}

const std::vector<CartesianMonomial>& BasisConventions::canonicalCartesianMonomials(int L) {
    static const std::vector<CartesianMonomial> mS = {{0, 0, 0}};
    static const std::vector<CartesianMonomial> mP = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    // Gaussian & Molden 6D: XX, YY, ZZ, XY, XZ, YZ
    static const std::vector<CartesianMonomial> mD = {
        {2, 0, 0}, {0, 2, 0}, {0, 0, 2}, {1, 1, 0}, {1, 0, 1}, {0, 1, 1}
    };
    // Gaussian & Molden 10F: XXX, YYY, ZZZ, XYY, XXY, XXZ, XZZ, YZZ, YYZ, XYZ
    static const std::vector<CartesianMonomial> mF = {
        {3, 0, 0}, {0, 3, 0}, {0, 0, 3},
        {1, 2, 0}, {2, 1, 0}, {2, 0, 1},
        {1, 0, 2}, {0, 1, 2}, {0, 2, 1},
        {1, 1, 1}
    };
    // Canonical & Molden 15G: XXXX, YYYY, ZZZZ, XXXY, XXXZ, XYYY, YYYZ, XZZZ, YZZZ, XXYY, XXZZ, YYZZ, XXYZ, XYYZ, XYZZ
    static const std::vector<CartesianMonomial> mG = {
        {4, 0, 0}, {0, 4, 0}, {0, 0, 4},
        {3, 1, 0}, {3, 0, 1}, {1, 3, 0}, {0, 3, 1}, {1, 0, 3}, {0, 1, 3},
        {2, 2, 0}, {2, 0, 2}, {0, 2, 2},
        {2, 1, 1}, {1, 2, 1}, {1, 1, 2}
    };
    static const std::vector<CartesianMonomial> empty;
    switch (L) {
        case 0: return mS;
        case 1: return mP;
        case 2: return mD;
        case 3: return mF;
        case 4: return mG;
        default: return empty;
    }
}

const std::array<int, 15>& BasisConventions::gaussian15GToCanonicalMap() {
    // Gaussian FCHK 15G order:
    //  0:ZZZZ, 1:YZZZ, 2:YYZZ, 3:YYYZ, 4:YYYY,
    //  5:XZZZ, 6:XYZZ, 7:XYYZ, 8:XYYY,
    //  9:XXZZ, 10:XXYZ, 11:XXYY,
    //  12:XXXZ, 13:XXXY, 14:XXXX
    // Maps canonical index [0..14] -> source index in Gaussian FCHK 15G block!
    static constexpr std::array<int, 15> kGatherFromGaussian = {
        14, 4, 0,
        13, 12, 8, 3, 5, 1,
        11, 9, 2,
        10, 7, 6
    };
    return kGatherFromGaussian;
}

double BasisConventions::radialNormalizerKL(int L, double alpha) {
    if (alpha <= 0.0) return 0.0;
    return std::pow(2.0 * alpha / kPiD, 0.75) * std::pow(4.0 * alpha, 0.5 * double(L));
}

double BasisConventions::cartesianAngularFactor(int ax, int ay, int az) {
    double denom = double(doubleFactorialOdd(2 * ax - 1)) *
                   double(doubleFactorialOdd(2 * ay - 1)) *
                   double(doubleFactorialOdd(2 * az - 1));
    return 1.0 / std::sqrt(denom);
}

double BasisConventions::cartesianPrimitiveNormalizer(int ax, int ay, int az, double alpha) {
    return radialNormalizerKL(ax + ay + az, alpha) * cartesianAngularFactor(ax, ay, az);
}

double BasisConventions::purePrimitiveNormalizer(int L, double alpha) {
    return radialNormalizerKL(L, alpha) / std::sqrt(double(doubleFactorialOdd(2 * L - 1)));
}

void BasisConventions::expandShellAoToCartesianWeights(const CanonicalShell& shell,
                                                       const double* c,
                                                       double* w) {
    const int L = shell.angularMomentum;
    const int nCart = cartesianComponentCount(L);
    for (int i = 0; i < nCart; ++i) w[i] = 0.0;

    if (!shell.isPureSpherical || L <= 1) {
        const auto& mons = canonicalCartesianMonomials(L);
        for (int i = 0; i < nCart; ++i) {
            w[i] = c[i] * cartesianAngularFactor(mons[size_t(i)].ax, mons[size_t(i)].ay, mons[size_t(i)].az);
        }
        return;
    }

    if (L == 2) {
        // 5D pure real solid harmonics (0, +1, -1, +2, -2), scaled by 1/sqrt(3!!) = 1/sqrt(3)
        // Canonical 6D indices: 0:XX, 1:YY, 2:ZZ, 3:XY, 4:XZ, 5:YZ
        const double invS3 = 1.0 / std::sqrt(3.0);
        const double s3 = std::sqrt(3.0);
        const double c0 = c[0] * invS3;
        const double cp1 = c[1] * invS3;
        const double cm1 = c[2] * invS3;
        const double cp2 = c[3] * invS3;
        const double cm2 = c[4] * invS3;

        w[0] = -0.5 * c0 + 0.5 * s3 * cp2; // XX
        w[1] = -0.5 * c0 - 0.5 * s3 * cp2; // YY
        w[2] =  1.0 * c0;                  // ZZ
        w[3] =  s3 * cm2;                  // XY
        w[4] =  s3 * cp1;                  // XZ
        w[5] =  s3 * cm1;                  // YZ
        return;
    }

    if (L == 3) {
        // 7F pure real solid harmonics (0, +1, -1, +2, -2, +3, -3), scaled by 1/sqrt(5!!) = 1/sqrt(15)
        // Canonical 10F indices:
        // 0:XXX, 1:YYY, 2:ZZZ, 3:XYY, 4:XXY, 5:XXZ, 6:XZZ, 7:YZZ, 8:YYZ, 9:XYZ
        const double invS15 = 1.0 / std::sqrt(15.0);
        const double k1 = std::sqrt(3.0 / 8.0);
        const double k2 = 0.5 * std::sqrt(15.0);
        const double k3 = std::sqrt(5.0 / 8.0);

        const double c0  = c[0] * invS15;
        const double cp1 = c[1] * invS15;
        const double cm1 = c[2] * invS15;
        const double cp2 = c[3] * invS15;
        const double cm2 = c[4] * invS15;
        const double cp3 = c[5] * invS15;
        const double cm3 = c[6] * invS15;

        w[0] = -k1 * cp1 + k3 * cp3;              // XXX
        w[1] = -k1 * cm1 - k3 * cm3;              // YYY
        w[2] =  1.0 * c0;                         // ZZZ
        w[3] = -k1 * cp1 - 3.0 * k3 * cp3;        // XYY
        w[4] = -k1 * cm1 + 3.0 * k3 * cm3;        // XXY
        w[5] = -1.5 * c0 + k2 * cp2;              // XXZ
        w[6] =  4.0 * k1 * cp1;                   // XZZ
        w[7] =  4.0 * k1 * cm1;                   // YZZ
        w[8] = -1.5 * c0 - k2 * cp2;              // YYZ
        w[9] =  2.0 * k2 * cm2;                   // XYZ
        return;
    }

    if (L == 4) {
        // 9G pure real solid harmonics (0, +1, -1, +2, -2, +3, -3, +4, -4), scaled by 1/sqrt(7!!) = 1/sqrt(105)
        // Canonical 15G indices:
        //  0:XXXX, 1:YYYY, 2:ZZZZ,
        //  3:XXXY, 4:XXXZ, 5:XYYY, 6:YYYZ, 7:XZZZ, 8:YZZZ,
        //  9:XXYY, 10:XXZZ, 11:YYZZ,
        //  12:XXYZ, 13:XYYZ, 14:XYZZ
        const double invS105 = 1.0 / std::sqrt(105.0);
        const double k1 = std::sqrt(5.0 / 8.0);
        const double k2 = 0.25 * std::sqrt(5.0);
        const double k3 = std::sqrt(35.0 / 8.0);
        const double k4 = 0.125 * std::sqrt(35.0);

        const double c0  = c[0] * invS105;
        const double cp1 = c[1] * invS105;
        const double cm1 = c[2] * invS105;
        const double cp2 = c[3] * invS105;
        const double cm2 = c[4] * invS105;
        const double cp3 = c[5] * invS105;
        const double cm3 = c[6] * invS105;
        const double cp4 = c[7] * invS105;
        const double cm4 = c[8] * invS105;

        w[0]  =  0.375 * c0 - k2 * cp2 + k4 * cp4;         // XXXX
        w[1]  =  0.375 * c0 + k2 * cp2 + k4 * cp4;         // YYYY
        w[2]  =  1.0 * c0;                                 // ZZZZ
        w[3]  = -2.0 * k2 * cm2 + 4.0 * k4 * cm4;          // XXXY
        w[4]  = -3.0 * k1 * cp1 + k3 * cp3;                // XXXZ
        w[5]  = -2.0 * k2 * cm2 - 4.0 * k4 * cm4;          // XYYY
        w[6]  = -3.0 * k1 * cm1 - k3 * cm3;                // YYYZ
        w[7]  =  4.0 * k1 * cp1;                           // XZZZ
        w[8]  =  4.0 * k1 * cm1;                           // YZZZ
        w[9]  =  0.75 * c0 - 6.0 * k4 * cp4;               // XXYY
        w[10] = -3.0 * c0 + 6.0 * k2 * cp2;                // XXZZ
        w[11] = -3.0 * c0 - 6.0 * k2 * cp2;                // YYZZ
        w[12] = -3.0 * k1 * cm1 + 3.0 * k3 * cm3;          // XXYZ
        w[13] = -3.0 * k1 * cp1 - 3.0 * k3 * cp3;          // XYYZ
        w[14] =  12.0 * k2 * cm2;                          // XYZZ
    }
}

double BasisConventions::computeShellCutoffBohr(int L,
                                                const std::vector<double>& exponents,
                                                const std::vector<double>& radialCoeffs,
                                                double maxWeightScale,
                                                double amplitudeEps) {
    if (exponents.empty() || exponents.size() != radialCoeffs.size()) return 0.0;
    double alphaMin = 1e30;
    for (double a : exponents) {
        if (a > 0.0) alphaMin = std::min(alphaMin, a);
    }
    if (alphaMin >= 1e29) return 0.0;

    // Start strictly beyond the outermost radial maximum r_max = sqrt(L / (2 * alpha_min))
    double rLow = (L > 0) ? std::sqrt(double(L) / (2.0 * alphaMin)) : 0.0;
    auto boundAt = [&](double r) -> double {
        double rPow = (L > 0) ? std::pow(r, L) : 1.0;
        double sum = 0.0;
        double r2 = r * r;
        for (size_t k = 0; k < exponents.size(); ++k) {
            sum += std::abs(radialCoeffs[k]) * std::exp(-exponents[k] * r2);
        }
        return std::max(1e-12, maxWeightScale) * rPow * sum;
    };

    double eps = std::max(1e-11, amplitudeEps);
    double rHigh = std::max(rLow + 2.0, std::sqrt(24.0 / alphaMin));
    while (boundAt(rHigh) > eps && rHigh < 250.0) {
        rHigh *= 1.5;
    }
    for (int iter = 0; iter < 32; ++iter) {
        double mid = 0.5 * (rLow + rHigh);
        if (boundAt(mid) > eps) rLow = mid;
        else rHigh = mid;
    }
    return rHigh;
}

namespace {

// Exact 1D Obara-Saika Gaussian overlap integral:
//   int_{-inf}^{+inf} (x - Ax)^i * (x - Bx)^j * exp(-alpha*(x-Ax)^2 - beta*(x-Bx)^2) dx
double overlap1DObaraSaika(int maxI, int maxJ, double Ax, double Bx, double alpha, double beta) {
    double p = alpha + beta;
    double mu = (alpha * beta) / p;
    double Px = (alpha * Ax + beta * Bx) / p;
    double PAx = Px - Ax;
    double PBx = Px - Bx;
    double inv2p = 0.5 / p;

    double S[6][6]{};
    S[0][0] = std::sqrt(kPiD / p) * std::exp(-mu * (Ax - Bx) * (Ax - Bx));
    for (int i = 0; i < maxI; ++i) {
        S[i + 1][0] = PAx * S[i][0] + (i > 0 ? double(i) * inv2p * S[i - 1][0] : 0.0);
    }
    for (int j = 0; j < maxJ; ++j) {
        for (int i = 0; i <= maxI; ++i) {
            S[i][j + 1] = PBx * S[i][j]
                        + (i > 0 ? double(i) * inv2p * S[i - 1][j] : 0.0)
                        + (j > 0 ? double(j) * inv2p * S[i][j - 1] : 0.0);
        }
    }
    return S[maxI][maxJ];
}

} // namespace

double GaussianIntegrals::primitiveCartesianOverlap(const Vec3d& A, int a1, int b1, int c1, double alpha1,
                                                    const Vec3d& B, int a2, int b2, int c2, double alpha2) {
    return overlap1DObaraSaika(a1, a2, A.x, B.x, alpha1, alpha2) *
           overlap1DObaraSaika(b1, b2, A.y, B.y, alpha1, alpha2) *
           overlap1DObaraSaika(c1, c2, A.z, B.z, alpha1, alpha2);
}

double GaussianIntegrals::computeShellFirstAoSelfOverlap(const CanonicalShell& sh) {
    if (sh.basisCount <= 0 || sh.exponents.empty() || sh.exponents.size() != sh.radialCoeffs.size()) return 1.0;
    const int L = sh.angularMomentum;
    const int nCart = BasisConventions::cartesianComponentCount(L);
    const auto& mons = BasisConventions::canonicalCartesianMonomials(L);
    std::vector<double> unit(size_t(sh.basisCount), 0.0);
    unit[0] = 1.0;
    std::vector<double> w0(size_t(nCart), 0.0);
    BasisConventions::expandShellAoToCartesianWeights(sh, unit.data(), w0.data());

    double s00 = 0.0;
    for (int ca = 0; ca < nCart; ++ca) {
        if (std::abs(w0[size_t(ca)]) < 1e-16) continue;
        for (int cb = 0; cb < nCart; ++cb) {
            if (std::abs(w0[size_t(cb)]) < 1e-16) continue;
            double primSum = 0.0;
            for (size_t ka = 0; ka < sh.exponents.size(); ++ka) {
                for (size_t kb = 0; kb < sh.exponents.size(); ++kb) {
                    primSum += sh.radialCoeffs[ka] * sh.radialCoeffs[kb] *
                        primitiveCartesianOverlap(sh.centerBohr, mons[size_t(ca)].ax, mons[size_t(ca)].ay, mons[size_t(ca)].az, sh.exponents[ka],
                                                  sh.centerBohr, mons[size_t(cb)].ax, mons[size_t(cb)].ay, mons[size_t(cb)].az, sh.exponents[kb]);
                }
            }
            s00 += w0[size_t(ca)] * primSum * w0[size_t(cb)];
        }
    }
    return s00;
}

bool GaussianIntegrals::computeMullikenGrossAtomPopulations(const WavefunctionData& wfn,
                                                            size_t atomCount,
                                                            std::vector<double>& outGrossAtomPop) {
    outGrossAtomPop.assign(atomCount, 0.0);
    const int nBasis = wfn.totalBasisFunctions;
    if (atomCount == 0 || nBasis <= 0 || nBasis > 32768 || wfn.shells.empty()) {
        return false;
    }

    const bool hasPackedP =
        (wfn.packedTotalDensity.size() == (static_cast<size_t>(nBasis) * static_cast<size_t>(nBasis + 1)) / 2);
    std::vector<const MolecularOrbital*> occMos;
    if (!hasPackedP) {
        for (const auto& mo : wfn.orbitals) {
            if (mo.occupancy > 1e-8 && int(mo.coefficients.size()) >= nBasis) {
                occMos.push_back(&mo);
            }
        }
        if (occMos.empty()) return false;
    }

    // Pre-expand AO -> Cartesian monomial weights once for all shells (tiny O(N_basis * 15) table)
    struct ShellCartInfo {
        int nCart = 1;
        std::vector<double> weights; // basisCount x nCart
    };
    const size_t nShells = wfn.shells.size();
    std::vector<ShellCartInfo> cartInfos(nShells);
    int maxShellAos = 1;
    for (size_t s = 0; s < nShells; ++s) {
        const auto& sh = wfn.shells[s];
        if (sh.basisCount <= 0 || sh.firstBasisIndex < 0 || sh.firstBasisIndex + sh.basisCount > nBasis) {
            return false;
        }
        maxShellAos = std::max(maxShellAos, sh.basisCount);
        const int nCart = BasisConventions::cartesianComponentCount(sh.angularMomentum);
        cartInfos[s].nCart = nCart;
        cartInfos[s].weights.assign(size_t(sh.basisCount * nCart), 0.0);
        std::vector<double> unit(size_t(sh.basisCount), 0.0);
        for (int mu = 0; mu < sh.basisCount; ++mu) {
            std::fill(unit.begin(), unit.end(), 0.0);
            unit[size_t(mu)] = 1.0;
            BasisConventions::expandShellAoToCartesianWeights(sh, unit.data(), &cartInfos[s].weights[size_t(mu * nCart)]);
        }
    }

    // Reusable shell-row overlap buffer: at most maxShellAos x nBasis doubles (e.g. 15 * 20,000 * 8 = 2.4 MB!)
    std::vector<double> sRows(static_cast<size_t>(maxShellAos) * static_cast<size_t>(nBasis), 0.0);
    auto pkIdx = [](int r, int c) -> size_t {
        if (r < c) std::swap(r, c);
        return (static_cast<size_t>(r) * static_cast<size_t>(r + 1)) / 2 + static_cast<size_t>(c);
    };

    for (size_t sa = 0; sa < nShells; ++sa) {
        const auto& shA = wfn.shells[sa];
        if (shA.atomIndex < 0 || size_t(shA.atomIndex) >= atomCount) continue;
        const int nCartA = cartInfos[sa].nCart;
        const auto& monsA = BasisConventions::canonicalCartesianMonomials(shA.angularMomentum);
        const auto& weightsA = cartInfos[sa].weights;

        std::fill(sRows.begin(), sRows.begin() + static_cast<size_t>(shA.basisCount) * static_cast<size_t>(nBasis), 0.0);

        for (size_t sb = 0; sb < nShells; ++sb) {
            const auto& shB = wfn.shells[sb];
            const int nCartB = cartInfos[sb].nCart;
            const auto& monsB = BasisConventions::canonicalCartesianMonomials(shB.angularMomentum);
            const auto& weightsB = cartInfos[sb].weights;

            // Fast center-separation exponential screening for negligible shell pairs
            const double dist2 = (shA.centerBohr - shB.centerBohr).normSq();
            if (dist2 > 0.0) {
                double minMuDist2 = 1e30;
                for (double aa : shA.exponents) {
                    for (double bb : shB.exponents) {
                        if (aa + bb > 0.0) minMuDist2 = std::min(minMuDist2, (aa * bb / (aa + bb)) * dist2);
                    }
                }
                if (minMuDist2 > 46.0) continue; // exp(-46) < 1e-20
            }

            double cartBlock[225]{}; // max nCart is 15 (G-shell): 15 x 15 = 225 stack doubles!
            for (size_t ka = 0; ka < shA.exponents.size(); ++ka) {
                for (size_t kb = 0; kb < shB.exponents.size(); ++kb) {
                    double radProd = shA.radialCoeffs[ka] * shB.radialCoeffs[kb];
                    for (int ca = 0; ca < nCartA; ++ca) {
                        for (int cb = 0; cb < nCartB; ++cb) {
                            cartBlock[ca * nCartB + cb] += radProd *
                                primitiveCartesianOverlap(shA.centerBohr, monsA[size_t(ca)].ax, monsA[size_t(ca)].ay, monsA[size_t(ca)].az, shA.exponents[ka],
                                                          shB.centerBohr, monsB[size_t(cb)].ax, monsB[size_t(cb)].ay, monsB[size_t(cb)].az, shB.exponents[kb]);
                        }
                    }
                }
            }

            for (int mu = 0; mu < shA.basisCount; ++mu) {
                double* dstRow = &sRows[static_cast<size_t>(mu) * static_cast<size_t>(nBasis)];
                for (int nu = 0; nu < shB.basisCount; ++nu) {
                    double val = 0.0;
                    for (int ca = 0; ca < nCartA; ++ca) {
                        double wa = weightsA[size_t(mu * nCartA + ca)];
                        if (std::abs(wa) < 1e-16) continue;
                        for (int cb = 0; cb < nCartB; ++cb) {
                            val += wa * cartBlock[ca * nCartB + cb] * weightsB[size_t(nu * nCartB + cb)];
                        }
                    }
                    dstRow[shB.firstBasisIndex + nu] = val;
                }
            }
        }

        double shellPop = 0.0;
        if (hasPackedP) {
            for (int muLoc = 0; muLoc < shA.basisCount; ++muLoc) {
                const int mu = shA.firstBasisIndex + muLoc;
                const double* sRow = &sRows[static_cast<size_t>(muLoc) * static_cast<size_t>(nBasis)];
                double psDiag = 0.0;
                for (int nu = 0; nu < nBasis; ++nu) {
                    psDiag += wfn.packedTotalDensity[pkIdx(mu, nu)] * sRow[nu];
                }
                shellPop += psDiag;
            }
        } else {
            for (const MolecularOrbital* mo : occMos) {
                const double occ = mo->occupancy;
                const double* c = mo->coefficients.data();
                for (int muLoc = 0; muLoc < shA.basisCount; ++muLoc) {
                    const int mu = shA.firstBasisIndex + muLoc;
                    const double cMu = c[mu];
                    if (std::abs(cMu) < 1e-15) continue;
                    const double* sRow = &sRows[static_cast<size_t>(muLoc) * static_cast<size_t>(nBasis)];
                    double scDot = 0.0;
                    for (int nu = 0; nu < nBasis; ++nu) {
                        scDot += sRow[nu] * c[nu];
                    }
                    shellPop += occ * cMu * scDot;
                }
            }
        }
        outGrossAtomPop[size_t(shA.atomIndex)] += shellPop;
    }
    return true;
}

std::vector<double> GaussianIntegrals::computeOverlapMatrix(const WavefunctionData& wfn) {
    const int nBasis = wfn.totalBasisFunctions;
    std::vector<double> S(size_t(nBasis) * size_t(nBasis), 0.0);
    if (nBasis <= 0) return S;

    const size_t nShells = wfn.shells.size();
    for (size_t sa = 0; sa < nShells; ++sa) {
        const auto& shA = wfn.shells[sa];
        const int LA = shA.angularMomentum;
        const int nCartA = BasisConventions::cartesianComponentCount(LA);
        const auto& monsA = BasisConventions::canonicalCartesianMonomials(LA);

        // Pre-expand each AO of shell A into Cartesian weights
        std::vector<double> weightsA(size_t(shA.basisCount * nCartA), 0.0);
        std::vector<double> unitA(size_t(shA.basisCount), 0.0);
        for (int mu = 0; mu < shA.basisCount; ++mu) {
            std::fill(unitA.begin(), unitA.end(), 0.0);
            unitA[size_t(mu)] = 1.0;
            BasisConventions::expandShellAoToCartesianWeights(shA, unitA.data(), &weightsA[size_t(mu * nCartA)]);
        }

        for (size_t sb = sa; sb < nShells; ++sb) {
            const auto& shB = wfn.shells[sb];
            const int LB = shB.angularMomentum;
            const int nCartB = BasisConventions::cartesianComponentCount(LB);
            const auto& monsB = BasisConventions::canonicalCartesianMonomials(LB);

            std::vector<double> weightsB(size_t(shB.basisCount * nCartB), 0.0);
            std::vector<double> unitB(size_t(shB.basisCount), 0.0);
            for (int nu = 0; nu < shB.basisCount; ++nu) {
                std::fill(unitB.begin(), unitB.end(), 0.0);
                unitB[size_t(nu)] = 1.0;
                BasisConventions::expandShellAoToCartesianWeights(shB, unitB.data(), &weightsB[size_t(nu * nCartB)]);
            }

            // Contracted Cartesian overlap block I_cart[cA, cB]
            std::vector<double> cartBlock(size_t(nCartA * nCartB), 0.0);
            for (size_t ka = 0; ka < shA.exponents.size(); ++ka) {
                for (size_t kb = 0; kb < shB.exponents.size(); ++kb) {
                    double radProd = shA.radialCoeffs[ka] * shB.radialCoeffs[kb];
                    for (int ca = 0; ca < nCartA; ++ca) {
                        for (int cb = 0; cb < nCartB; ++cb) {
                            cartBlock[size_t(ca * nCartB + cb)] += radProd *
                                primitiveCartesianOverlap(shA.centerBohr, monsA[size_t(ca)].ax, monsA[size_t(ca)].ay, monsA[size_t(ca)].az, shA.exponents[ka],
                                                          shB.centerBohr, monsB[size_t(cb)].ax, monsB[size_t(cb)].ay, monsB[size_t(cb)].az, shB.exponents[kb]);
                        }
                    }
                }
            }

            // Transform Cartesian overlap block to AO overlap block: S_AO = W_A * I_cart * W_B^T
            for (int mu = 0; mu < shA.basisCount; ++mu) {
                for (int nu = 0; nu < shB.basisCount; ++nu) {
                    double val = 0.0;
                    for (int ca = 0; ca < nCartA; ++ca) {
                        double wa = weightsA[size_t(mu * nCartA + ca)];
                        if (std::abs(wa) < 1e-16) continue;
                        for (int cb = 0; cb < nCartB; ++cb) {
                            val += wa * cartBlock[size_t(ca * nCartB + cb)] * weightsB[size_t(nu * nCartB + cb)];
                        }
                    }
                    int row = shA.firstBasisIndex + mu;
                    int col = shB.firstBasisIndex + nu;
                    S[size_t(row * nBasis + col)] = val;
                    S[size_t(col * nBasis + row)] = val;
                }
            }
        }
    }
    return S;
}

WavefunctionQualityMetrics GaussianIntegrals::verifyWavefunctionOrthonormality(const WavefunctionData& wfn) {
    WavefunctionQualityMetrics qm;
    const int nB = wfn.totalBasisFunctions;
    if (nB <= 0 || wfn.shells.empty()) return qm;

    double zEffSum = 0.0;
    for (size_t i = 0; i < wfn.atomicNumbers.size(); ++i) {
        double ze = (i < wfn.effectiveNuclearCharges.size() && wfn.effectiveNuclearCharges[i] >= 0.0)
            ? wfn.effectiveNuclearCharges[i]
            : double(wfn.atomicNumbers[i]);
        zEffSum += ze;
    }
    qm.expectedElectrons = zEffSum - double(wfn.charge);
    if (nB > 32768) {
        qm.note = "Basis exceeds 32768 AOs verification limit.";
        qm.maxOrthonormalityError = 1.0e9;
        qm.verified = false;
        return qm;
    }
    if (nB > 4096) {
        // Shell-row-blocked verification for large basis sets (4097..32768 AOs): avoids O(N_b^2) overlap matrices
        // while still computing exact Tr(P*S) and frontier/occupied MO orthonormality (< 8 MB working memory)!
        std::vector<double> grossPop;
        if (!computeMullikenGrossAtomPopulations(wfn, std::max<size_t>(1, wfn.atomicNumbers.size()), grossPop)) {
            qm.maxOrthonormalityError = 1.0e9;
            qm.verified = false;
            return qm;
        }
        double tr = 0.0;
        for (double gp : grossPop) tr += gp;
        qm.electronCountTracePS = tr;

        double maxOrthoErr = 0.0;
        const size_t nShells = wfn.shells.size();
        struct ShCart {
            int nCart = 1;
            std::vector<double> weights;
        };
        std::vector<ShCart> cartInfos(nShells);
        int maxShellAos = 1;
        for (size_t s = 0; s < nShells; ++s) {
            const auto& sh = wfn.shells[s];
            maxShellAos = std::max(maxShellAos, sh.basisCount);
            int nC = BasisConventions::cartesianComponentCount(sh.angularMomentum);
            cartInfos[s].nCart = nC;
            cartInfos[s].weights.assign(size_t(sh.basisCount * nC), 0.0);
            std::vector<double> unit(size_t(sh.basisCount), 0.0);
            for (int mu = 0; mu < sh.basisCount; ++mu) {
                std::fill(unit.begin(), unit.end(), 0.0);
                unit[size_t(mu)] = 1.0;
                BasisConventions::expandShellAoToCartesianWeights(sh, unit.data(), &cartInfos[s].weights[size_t(mu * nC)]);
            }
        }

        for (SpinChannel sp : {SpinChannel::Alpha, SpinChannel::Beta}) {
            std::vector<const MolecularOrbital*> sampleMos;
            for (const auto& mo : wfn.orbitals) {
                if (mo.spin == sp && int(mo.coefficients.size()) == nB && mo.occupancy > 1e-8) {
                    sampleMos.push_back(&mo);
                    if (sampleMos.size() >= 24) break;
                }
            }
            for (const auto& mo : wfn.orbitals) {
                if (sampleMos.size() >= 32) break;
                if (mo.spin == sp && int(mo.coefficients.size()) == nB && mo.occupancy <= 1e-8) {
                    sampleMos.push_back(&mo);
                }
            }
            if (sampleMos.empty()) continue;

            const size_t nM = sampleMos.size();
            std::vector<double> SC(static_cast<size_t>(nB) * nM, 0.0);
            std::vector<double> sRows(static_cast<size_t>(maxShellAos) * static_cast<size_t>(nB), 0.0);

            for (size_t sa = 0; sa < nShells; ++sa) {
                const auto& shA = wfn.shells[sa];
                const int nCartA = cartInfos[sa].nCart;
                const auto& monsA = BasisConventions::canonicalCartesianMonomials(shA.angularMomentum);
                const auto& weightsA = cartInfos[sa].weights;
                std::fill(sRows.begin(), sRows.begin() + static_cast<size_t>(shA.basisCount) * static_cast<size_t>(nB), 0.0);

                for (size_t sb = 0; sb < nShells; ++sb) {
                    const auto& shB = wfn.shells[sb];
                    const double dist2 = (shA.centerBohr - shB.centerBohr).normSq();
                    if (dist2 > 0.0) {
                        double minMuDist2 = 1e30;
                        for (double aa : shA.exponents) {
                            for (double bb : shB.exponents) {
                                if (aa + bb > 0.0) minMuDist2 = std::min(minMuDist2, (aa * bb / (aa + bb)) * dist2);
                            }
                        }
                        if (minMuDist2 > 46.0) continue;
                    }
                    const int nCartB = cartInfos[sb].nCart;
                    const auto& monsB = BasisConventions::canonicalCartesianMonomials(shB.angularMomentum);
                    const auto& weightsB = cartInfos[sb].weights;
                    double cartBlock[225]{};
                    for (size_t ka = 0; ka < shA.exponents.size(); ++ka) {
                        for (size_t kb = 0; kb < shB.exponents.size(); ++kb) {
                            double radProd = shA.radialCoeffs[ka] * shB.radialCoeffs[kb];
                            for (int ca = 0; ca < nCartA; ++ca) {
                                for (int cb = 0; cb < nCartB; ++cb) {
                                    cartBlock[ca * nCartB + cb] += radProd *
                                        primitiveCartesianOverlap(shA.centerBohr, monsA[size_t(ca)].ax, monsA[size_t(ca)].ay, monsA[size_t(ca)].az, shA.exponents[ka],
                                                                  shB.centerBohr, monsB[size_t(cb)].ax, monsB[size_t(cb)].ay, monsB[size_t(cb)].az, shB.exponents[kb]);
                                }
                            }
                        }
                    }
                    for (int mu = 0; mu < shA.basisCount; ++mu) {
                        double* dstRow = &sRows[static_cast<size_t>(mu) * static_cast<size_t>(nB)];
                        for (int nu = 0; nu < shB.basisCount; ++nu) {
                            double val = 0.0;
                            for (int ca = 0; ca < nCartA; ++ca) {
                                double wa = weightsA[size_t(mu * nCartA + ca)];
                                if (std::abs(wa) < 1e-16) continue;
                                for (int cb = 0; cb < nCartB; ++cb) {
                                    val += wa * cartBlock[ca * nCartB + cb] * weightsB[size_t(nu * nCartB + cb)];
                                }
                            }
                            dstRow[shB.firstBasisIndex + nu] = val;
                        }
                    }
                }

                for (int muLoc = 0; muLoc < shA.basisCount; ++muLoc) {
                    const int mu = shA.firstBasisIndex + muLoc;
                    const double* sRow = &sRows[static_cast<size_t>(muLoc) * static_cast<size_t>(nB)];
                    for (size_t j = 0; j < nM; ++j) {
                        const double* cj = sampleMos[j]->coefficients.data();
                        double acc = 0.0;
                        for (int nu = 0; nu < nB; ++nu) acc += sRow[nu] * cj[nu];
                        SC[static_cast<size_t>(mu) * nM + j] = acc;
                    }
                }
            }

            for (size_t i = 0; i < nM; ++i) {
                const double* ci = sampleMos[i]->coefficients.data();
                for (size_t j = i; j < nM; ++j) {
                    double ov = 0.0;
                    for (int mu = 0; mu < nB; ++mu) ov += ci[mu] * SC[static_cast<size_t>(mu) * nM + j];
                    double expected = (i == j) ? 1.0 : 0.0;
                    maxOrthoErr = std::max(maxOrthoErr, std::abs(ov - expected));
                }
            }
        }

        qm.maxOrthonormalityError = maxOrthoErr;
        bool elecOk = true;
        if (qm.expectedElectrons > 0.5 && wfn.formatId != "wfn" && wfn.formatId != "wfx") {
            elecOk = (std::abs(qm.electronCountTracePS - qm.expectedElectrons) < 0.06);
        }
        qm.verified = (maxOrthoErr < 5e-3) && elecOk;
        qm.note = "Shell-row-blocked large-basis verification.";
        return qm;
    }

    std::vector<double> S = computeOverlapMatrix(wfn);

    // Check Alpha & Beta MO subspaces separately
    double maxOrthoErr = 0.0;
    for (SpinChannel sp : {SpinChannel::Alpha, SpinChannel::Beta}) {
        std::vector<const MolecularOrbital*> mos;
        for (const auto& mo : wfn.orbitals) {
            if (mo.spin == sp && int(mo.coefficients.size()) == nB) {
                mos.push_back(&mo);
            }
        }
        if (mos.empty()) continue;

        // Precompute S * C_j for each MO j
        const size_t nM = mos.size();
        std::vector<double> SC(size_t(nB) * nM, 0.0);
        for (size_t j = 0; j < nM; ++j) {
            const auto& cj = mos[j]->coefficients;
            for (int mu = 0; mu < nB; ++mu) {
                double acc = 0.0;
                const double* sRow = &S[size_t(mu * nB)];
                for (int nu = 0; nu < nB; ++nu) acc += sRow[nu] * cj[size_t(nu)];
                SC[size_t(mu) * nM + j] = acc;
            }
        }
        for (size_t i = 0; i < nM; ++i) {
            const auto& ci = mos[i]->coefficients;
            for (size_t j = i; j < nM; ++j) {
                double ov = 0.0;
                for (int mu = 0; mu < nB; ++mu) ov += ci[size_t(mu)] * SC[size_t(mu) * nM + j];
                double expected = (i == j) ? 1.0 : 0.0;
                maxOrthoErr = std::max(maxOrthoErr, std::abs(ov - expected));
            }
        }
    }

    // If packed SCF density matrix is stored, compute exact Tr(P*S); otherwise use sum_i occ_i * <psi_i|psi_i>
    if (int(wfn.packedTotalDensity.size()) == (nB * (nB + 1)) / 2) {
        double tr = 0.0;
        for (int i = 0; i < nB; ++i) {
            for (int j = 0; j <= i; ++j) {
                double pij = wfn.packedTotalDensity[size_t((i * (i + 1)) / 2 + j)];
                double sij = S[size_t(i * nB + j)];
                tr += (i == j) ? (pij * sij) : (2.0 * pij * sij);
            }
        }
        qm.electronCountTracePS = tr;
    } else {
        double tr = 0.0;
        for (const auto& mo : wfn.orbitals) {
            if (mo.occupancy <= 0.0 || int(mo.coefficients.size()) != nB) continue;
            double norm = 0.0;
            for (int mu = 0; mu < nB; ++mu) {
                double sc = 0.0;
                const double* sRow = &S[size_t(mu * nB)];
                for (int nu = 0; nu < nB; ++nu) sc += sRow[nu] * mo.coefficients[size_t(nu)];
                norm += mo.coefficients[size_t(mu)] * sc;
            }
            tr += mo.occupancy * norm;
        }
        qm.electronCountTracePS = tr;
    }

    qm.maxOrthonormalityError = maxOrthoErr;
    bool elecOk = true;
    if (qm.expectedElectrons > 0.5 && wfn.formatId != "wfn" && wfn.formatId != "wfx") {
        elecOk = (std::abs(qm.electronCountTracePS - qm.expectedElectrons) < 0.06);
    }
    qm.verified = (maxOrthoErr < 5e-3) && elecOk;
    return qm;
}

VolumetricGrid3D OrbitalCpuEvaluator::makeAlignedSamplingGrid(const WavefunctionData& wfn,
                                                              const GridBuildOptions& opts) {
    VolumetricGrid3D grid;
    if (wfn.nuclearCoordsBohr.empty()) return grid;

    // Build bounding box in DISPLAY space (converted to Bohr), then map origin & step axes once into WFN Bohr frame!
    Vec3d minB{1e30, 1e30, 1e30};
    Vec3d maxB{-1e30, -1e30, -1e30};
    const bool hasAlign = wfn.attachment.attached && wfn.attachment.alignment.valid;

    for (size_t i = 0; i < wfn.nuclearCoordsBohr.size(); ++i) {
        Vec3d ptDispBohr = wfn.nuclearCoordsBohr[i];
        if (hasAlign) {
            Vec3d wfnAng = ptDispBohr * kBohrToAngstrom;
            Vec3d dispAng = wfn.attachment.alignment.forwardToDisplay(wfnAng);
            ptDispBohr = dispAng * kAngstromToBohr;
        }
        double pad = opts.paddingBohr + elementInfo3D(wfn.atomicNumbers[i]).vdwRadiusAng * kAngstromToBohr * 0.65;
        minB.x = std::min(minB.x, ptDispBohr.x - pad);
        minB.y = std::min(minB.y, ptDispBohr.y - pad);
        minB.z = std::min(minB.z, ptDispBohr.z - pad);
        maxB.x = std::max(maxB.x, ptDispBohr.x + pad);
        maxB.y = std::max(maxB.y, ptDispBohr.y + pad);
        maxB.z = std::max(maxB.z, ptDispBohr.z + pad);
    }

    Vec3d span = maxB - minB;
    double maxSpan = std::max({span.x, span.y, span.z, 4.0});
    int nTarget = std::clamp(opts.targetAxisPoints, 24, 240);
    double h = maxSpan / double(nTarget - 1);

    grid.nx = std::clamp(int(std::ceil(span.x / h)) + 1, 20, 256);
    grid.ny = std::clamp(int(std::ceil(span.y / h)) + 1, 20, 256);
    grid.nz = std::clamp(int(std::ceil(span.z / h)) + 1, 20, 256);

    // Center display box accurately
    Vec3d centerDispBohr = (minB + maxB) * 0.5;
    Vec3d originDispBohr = centerDispBohr - Vec3d{double(grid.nx - 1) * h * 0.5,
                                                  double(grid.ny - 1) * h * 0.5,
                                                  double(grid.nz - 1) * h * 0.5};
    Vec3d axDisp{h, 0.0, 0.0};
    Vec3d ayDisp{0.0, h, 0.0};
    Vec3d azDisp{0.0, 0.0, h};

    if (hasAlign) {
        // Pre-transform grid origin & step vectors via inverse Kabsch R^T:
        //   r_wfn = R^T * (r_disp - c_dst) + c_src
        const Mat3d Rt = wfn.attachment.alignment.rotation.transposed();
        Vec3d origDispAng = originDispBohr * kBohrToAngstrom;
        Vec3d origWfnAng = wfn.attachment.alignment.inverseToSource(origDispAng);
        grid.originBohr = origWfnAng * kAngstromToBohr;
        grid.axisXBohr = Rt * axDisp;
        grid.axisYBohr = Rt * ayDisp;
        grid.axisZBohr = Rt * azDisp;
    } else {
        grid.originBohr = originDispBohr;
        grid.axisXBohr = axDisp;
        grid.axisYBohr = ayDisp;
        grid.axisZBohr = azDisp;
    }
    return grid;
}

namespace {

inline double evalCartesianPolyDouble(int L, const Vec3d& d, const double* w) {
    if (L == 0) return w[0];
    const double x = d.x, y = d.y, z = d.z;
    if (L == 1) return w[0] * x + w[1] * y + w[2] * z;
    const double xx = x * x, yy = y * y, zz = z * z;
    if (L == 2) {
        return w[0] * xx + w[1] * yy + w[2] * zz
             + w[3] * (x * y) + w[4] * (x * z) + w[5] * (y * z);
    }
    if (L == 3) {
        return w[0] * (xx * x) + w[1] * (yy * y) + w[2] * (zz * z)
             + w[3] * (x * yy) + w[4] * (xx * y) + w[5] * (xx * z)
             + w[6] * (x * zz) + w[7] * (y * zz) + w[8] * (yy * z)
             + w[9] * (x * y * z);
    }
    const double xxx = xx * x, yyy = yy * y, zzz = zz * z;
    return w[0] * (xx * xx) + w[1] * (yy * yy) + w[2] * (zz * zz)
         + w[3] * (xxx * y) + w[4] * (xxx * z) + w[5] * (x * yyy)
         + w[6] * (yyy * z) + w[7] * (x * zzz) + w[8] * (y * zzz)
         + w[9] * (xx * yy) + w[10] * (xx * zz) + w[11] * (yy * zz)
         + w[12] * (xx * y * z) + w[13] * (x * yy * z) + w[14] * (x * y * zz);
}

} // namespace

bool OrbitalCpuEvaluator::evaluateMolecularOrbital(const WavefunctionData& wfn,
                                                   int orbitalIndex,
                                                   VolumetricGrid3D& inoutGrid) {
    if (orbitalIndex < 0 || size_t(orbitalIndex) >= wfn.orbitals.size()) return false;
    const auto& mo = wfn.orbitals[size_t(orbitalIndex)];
    if (int(mo.coefficients.size()) < wfn.totalBasisFunctions) return false;
    const size_t totalVoxels = inoutGrid.voxelCount();
    if (totalVoxels == 0) return false;

    // Pre-expand MO weights into canonical Cartesian monomials and exact shell cutoff radii
    struct PreparedShell {
        Vec3d center;
        double cutoffSq = 0.0;
        int L = 0;
        size_t weightOffset = 0;
        const CanonicalShell* src = nullptr;
    };
    std::vector<PreparedShell> prep;
    prep.reserve(wfn.shells.size());
    std::vector<double> cartWeights;

    for (const auto& sh : wfn.shells) {
        int nCart = BasisConventions::cartesianComponentCount(sh.angularMomentum);
        size_t wOff = cartWeights.size();
        cartWeights.resize(wOff + size_t(nCart), 0.0);
        BasisConventions::expandShellAoToCartesianWeights(
            sh, &mo.coefficients[size_t(sh.firstBasisIndex)], &cartWeights[wOff]);

        double maxW = 0.0;
        for (int c = 0; c < nCart; ++c) maxW = std::max(maxW, std::abs(cartWeights[wOff + size_t(c)]));
        if (maxW < 1e-13) continue;
        double rCut = BasisConventions::computeShellCutoffBohr(sh.angularMomentum, sh.exponents, sh.radialCoeffs, maxW, 1e-8);
        prep.push_back({sh.centerBohr, rCut * rCut, sh.angularMomentum, wOff, &sh});
    }

    inoutGrid.kind = VolumetricFieldKind::MolecularOrbital;
    inoutGrid.values.assign(totalVoxels, 0.0f);

    const int nx = inoutGrid.nx, ny = inoutGrid.ny, nz = inoutGrid.nz;
    ParallelExecutor::instance().parallelForRange(size_t(nx), 2, [&](size_t xBegin, size_t xEnd, size_t) {
        for (size_t ix = xBegin; ix < xEnd; ++ix) {
            Vec3d baseX = inoutGrid.originBohr + inoutGrid.axisXBohr * double(ix);
            for (int iy = 0; iy < ny; ++iy) {
                Vec3d baseXY = baseX + inoutGrid.axisYBohr * double(iy);
                size_t rowOff = (ix * size_t(ny) + size_t(iy)) * size_t(nz);
                for (int iz = 0; iz < nz; ++iz) {
                    Vec3d pos = baseXY + inoutGrid.axisZBohr * double(iz);
                    double psi = 0.0;
                    for (const auto& ps : prep) {
                        Vec3d d = pos - ps.center;
                        double r2 = d.normSq();
                        if (r2 > ps.cutoffSq) continue;
                        double rad = 0.0;
                        const auto& exps = ps.src->exponents;
                        const auto& rads = ps.src->radialCoeffs;
                        for (size_t k = 0; k < exps.size(); ++k) {
                            rad += rads[k] * std::exp(-exps[k] * r2);
                        }
                        psi += rad * evalCartesianPolyDouble(ps.L, d, &cartWeights[ps.weightOffset]);
                    }
                    inoutGrid.values[rowOff + size_t(iz)] = static_cast<float>(psi);
                }
            }
        }
    });
    return true;
}

bool OrbitalCpuEvaluator::evaluateElectronDensity(const WavefunctionData& wfn,
                                                  bool spinDensityDifference,
                                                  VolumetricGrid3D& inoutGrid) {
    const size_t totalVoxels = inoutGrid.voxelCount();
    if (totalVoxels == 0 || wfn.shells.empty()) return false;

    std::vector<const MolecularOrbital*> activeMos;
    std::vector<double> signedOcc;
    for (const auto& mo : wfn.orbitals) {
        if (std::abs(mo.occupancy) <= 1e-8 || int(mo.coefficients.size()) < wfn.totalBasisFunctions) continue;
        double occ = mo.occupancy;
        if (spinDensityDifference) {
            if (!wfn.isUnrestricted && occ >= 1.999) continue; // Closed-shell doubly occupied cancels to 0
            if (mo.spin == SpinChannel::Beta) occ = -occ;
        }
        activeMos.push_back(&mo);
        signedOcc.push_back(occ);
    }

    inoutGrid.kind = spinDensityDifference
        ? VolumetricFieldKind::SpinDensity
        : VolumetricFieldKind::TotalElectronDensity;
    inoutGrid.values.assign(totalVoxels, 0.0f);
    if (activeMos.empty()) return true;

    const size_t nM = activeMos.size();
    size_t cartStride = 0;
    std::vector<size_t> shellOffsets(wfn.shells.size(), 0);
    std::vector<double> shellCutoffSq(wfn.shells.size(), 0.0);
    for (size_t s = 0; s < wfn.shells.size(); ++s) {
        shellOffsets[s] = cartStride;
        cartStride += size_t(BasisConventions::cartesianComponentCount(wfn.shells[s].angularMomentum));
    }

    std::vector<double> allWeights(nM * cartStride, 0.0);
    for (size_t s = 0; s < wfn.shells.size(); ++s) {
        const auto& sh = wfn.shells[s];
        int nCart = BasisConventions::cartesianComponentCount(sh.angularMomentum);
        double maxW = 0.0;
        for (size_t m = 0; m < nM; ++m) {
            double* dst = &allWeights[m * cartStride + shellOffsets[s]];
            BasisConventions::expandShellAoToCartesianWeights(
                sh, &activeMos[m]->coefficients[size_t(sh.firstBasisIndex)], dst);
            for (int c = 0; c < nCart; ++c) maxW = std::max(maxW, std::abs(dst[c]));
        }
        double rCut = BasisConventions::computeShellCutoffBohr(sh.angularMomentum, sh.exponents, sh.radialCoeffs, maxW, 1e-8);
        shellCutoffSq[s] = rCut * rCut;
    }

    const int nx = inoutGrid.nx, ny = inoutGrid.ny, nz = inoutGrid.nz;
    ParallelExecutor::instance().parallelForRange(size_t(nx), 2, [&](size_t xBegin, size_t xEnd, size_t) {
        std::vector<double> psiM(nM, 0.0);
        for (size_t ix = xBegin; ix < xEnd; ++ix) {
            Vec3d baseX = inoutGrid.originBohr + inoutGrid.axisXBohr * double(ix);
            for (int iy = 0; iy < ny; ++iy) {
                Vec3d baseXY = baseX + inoutGrid.axisYBohr * double(iy);
                size_t rowOff = (ix * size_t(ny) + size_t(iy)) * size_t(nz);
                for (int iz = 0; iz < nz; ++iz) {
                    Vec3d pos = baseXY + inoutGrid.axisZBohr * double(iz);
                    std::fill(psiM.begin(), psiM.end(), 0.0);
                    for (size_t s = 0; s < wfn.shells.size(); ++s) {
                        const auto& sh = wfn.shells[s];
                        Vec3d d = pos - sh.centerBohr;
                        double r2 = d.normSq();
                        if (r2 > shellCutoffSq[s]) continue;
                        double rad = 0.0;
                        for (size_t k = 0; k < sh.exponents.size(); ++k) {
                            rad += sh.radialCoeffs[k] * std::exp(-sh.exponents[k] * r2);
                        }
                        size_t sOff = shellOffsets[s];
                        for (size_t m = 0; m < nM; ++m) {
                            psiM[m] += rad * evalCartesianPolyDouble(sh.angularMomentum, d, &allWeights[m * cartStride + sOff]);
                        }
                    }
                    double rho = 0.0;
                    for (size_t m = 0; m < nM; ++m) rho += signedOcc[m] * psiM[m] * psiM[m];
                    inoutGrid.values[rowOff + size_t(iz)] = static_cast<float>(rho);
                }
            }
        }
    });
    return true;
}

bool OrbitalCpuEvaluator::buildRefinedEspChargeCloudBohr(
    const WavefunctionData& wfn,
    const VolumetricGrid3D& wfnSpaceDensityGrid,
    std::vector<EspChargeSampleBohr>& outSamples,
    float* outEquivBallRadiusBohr,
    double* outIntegratedElectrons) {
    outSamples.clear();
    if (outIntegratedElectrons) *outIntegratedElectrons = 0.0;

    // Prepare active occupied MOs & pre-expanded shell Cartesian weights for analytical diffuse-converged + core-refined quadrature
    std::vector<const MolecularOrbital*> activeMos;
    std::vector<double> occs;
    double expectedElectrons = 0.0;
    for (const auto& mo : wfn.orbitals) {
        if (mo.occupancy > 1e-8 && int(mo.coefficients.size()) >= wfn.totalBasisFunctions) {
            activeMos.push_back(&mo);
            occs.push_back(mo.occupancy);
            expectedElectrons += mo.occupancy;
        }
    }

    const bool canRefineAnalytically = !activeMos.empty() && !wfn.shells.empty() && !wfn.nuclearCoordsBohr.empty();
    if (!canRefineAnalytically) {
        // Fallback for density-only preloaded .cube without basis shells:
        // Require a confirmed TotalElectronDensity field (never an unsigned/ambiguous MO or ESP cube),
        // non-negative values everywhere, a known expected electron count, and strict charge conservation!
        if (!wfn.hasKnownCharge ||
            wfnSpaceDensityGrid.kind != VolumetricFieldKind::TotalElectronDensity ||
            wfnSpaceDensityGrid.voxelCount() == 0 ||
            wfn.atomicNumbers.empty()) {
            return false;
        }
        double zEffSum = 0.0;
        for (size_t a = 0; a < wfn.atomicNumbers.size(); ++a) {
            double ze = (a < wfn.effectiveNuclearCharges.size() && wfn.effectiveNuclearCharges[a] >= 0.0)
                ? wfn.effectiveNuclearCharges[a]
                : double(wfn.atomicNumbers[a]);
            zEffSum += ze;
        }
        const double expectedCubeElectrons = zEffSum - double(wfn.charge);
        if (expectedCubeElectrons <= 0.0) return false;

        const double dV = wfnSpaceDensityGrid.voxelVolumeBohr3();
        if (dV <= 1e-12) return false;
        const float rEq = static_cast<float>(std::cbrt((3.0 * dV) / (4.0 * kPiD)));
        if (outEquivBallRadiusBohr) *outEquivBallRadiusBohr = rEq;

        double elecSum = 0.0;
        for (int ix = 0; ix < wfnSpaceDensityGrid.nx; ++ix) {
            for (int iy = 0; iy < wfnSpaceDensityGrid.ny; ++iy) {
                for (int iz = 0; iz < wfnSpaceDensityGrid.nz; ++iz) {
                    float rho = wfnSpaceDensityGrid.values[(size_t(ix) * size_t(wfnSpaceDensityGrid.ny) + size_t(iy)) *
                                                           size_t(wfnSpaceDensityGrid.nz) + size_t(iz)];
                    if (!std::isfinite(rho) || rho < -1.0e-5f) {
                        // Signed field (MO / spin density / ESP cube) cannot be integrated as total electron density!
                        outSamples.clear();
                        return false;
                    }
                    if (rho > 1e-8f) {
                        Vec3d p = wfnSpaceDensityGrid.voxelPosBohr(ix, iy, iz);
                        double q = double(rho) * dV;
                        elecSum += q;
                        outSamples.push_back({float(p.x), float(p.y), float(p.z), float(q), rEq});
                    }
                }
            }
        }
        if (outIntegratedElectrons) *outIntegratedElectrons = elecSum;
        const double tol = std::max(0.05, 0.015 * expectedCubeElectrons);
        if (outSamples.empty() || std::abs(elecSum - expectedCubeElectrons) > tol) {
            outSamples.clear();
            return false;
        }
        return true;
    }

    int cartStride = 0;
    std::vector<int> shellCartOff(wfn.shells.size(), 0);
    for (size_t s = 0; s < wfn.shells.size(); ++s) {
        shellCartOff[s] = cartStride;
        cartStride += BasisConventions::cartesianComponentCount(wfn.shells[s].angularMomentum);
    }
    const size_t nM = activeMos.size();
    std::vector<double> moCartWeights(nM * size_t(cartStride), 0.0);
    std::vector<double> shellCutSq(wfn.shells.size(), 0.0);

    // Determine independent basis-converged ESP integration domain in wfn Bohr space (covers diffuse anions like H- alpha=0.0186!)
    Vec3d minB = wfn.nuclearCoordsBohr.front();
    Vec3d maxB = wfn.nuclearCoordsBohr.front();
    for (const auto& nuc : wfn.nuclearCoordsBohr) {
        minB.x = std::min(minB.x, nuc.x - 6.0);
        minB.y = std::min(minB.y, nuc.y - 6.0);
        minB.z = std::min(minB.z, nuc.z - 6.0);
        maxB.x = std::max(maxB.x, nuc.x + 6.0);
        maxB.y = std::max(maxB.y, nuc.y + 6.0);
        maxB.z = std::max(maxB.z, nuc.z + 6.0);
    }
    for (size_t s = 0; s < wfn.shells.size(); ++s) {
        const auto& sh = wfn.shells[s];
        int nC = BasisConventions::cartesianComponentCount(sh.angularMomentum);
        double maxW = 0.0;
        for (size_t m = 0; m < nM; ++m) {
            double* dst = &moCartWeights[m * size_t(cartStride) + size_t(shellCartOff[s])];
            BasisConventions::expandShellAoToCartesianWeights(
                sh, &activeMos[m]->coefficients[size_t(sh.firstBasisIndex)], dst);
            for (int c = 0; c < nC; ++c) maxW = std::max(maxW, std::abs(dst[c]));
        }
        double rc = BasisConventions::computeShellCutoffBohr(sh.angularMomentum, sh.exponents, sh.radialCoeffs, maxW, 1e-9);
        shellCutSq[s] = rc * rc;
        if (maxW > 1e-10 && !sh.exponents.empty()) {
            double minAlpha = *std::min_element(sh.exponents.begin(), sh.exponents.end());
            if (minAlpha > 1e-6) {
                // exp(-2 * minAlpha * R^2) ~ 1e-7 => R = sqrt(8.1 / minAlpha), clamped to [6.0, 28.0] Bohr
                double rTail = std::clamp(std::sqrt(8.1 / minAlpha), 6.0, 28.0);
                minB.x = std::min(minB.x, sh.centerBohr.x - rTail);
                minB.y = std::min(minB.y, sh.centerBohr.y - rTail);
                minB.z = std::min(minB.z, sh.centerBohr.z - rTail);
                maxB.x = std::max(maxB.x, sh.centerBohr.x + rTail);
                maxB.y = std::max(maxB.y, sh.centerBohr.y + rTail);
                maxB.z = std::max(maxB.z, sh.centerBohr.z + rTail);
            }
        }
    }

    Vec3d span = maxB - minB;
    double maxSpan = std::max({span.x, span.y, span.z, 8.0});
    const double hStep = std::clamp(maxSpan / 68.0, 0.18, 0.65);
    const int nx = std::clamp(int(std::ceil(span.x / hStep)) + 1, 24, 160);
    const int ny = std::clamp(int(std::ceil(span.y / hStep)) + 1, 24, 160);
    const int nz = std::clamp(int(std::ceil(span.z / hStep)) + 1, 24, 160);
    const Vec3d boxCenter = (minB + maxB) * 0.5;
    const Vec3d origin = boxCenter - Vec3d{double(nx - 1) * hStep * 0.5,
                                           double(ny - 1) * hStep * 0.5,
                                           double(nz - 1) * hStep * 0.5};
    const double dV = hStep * hStep * hStep;
    const float rEqBase = static_cast<float>(std::cbrt((3.0 * dV) / (4.0 * kPiD)));
    if (outEquivBallRadiusBohr) *outEquivBallRadiusBohr = rEqBase;

    auto evalAnalyticRhoAt = [&](const Vec3d& posBohr, std::vector<double>& moPsiScratch) -> double {
        std::fill(moPsiScratch.begin(), moPsiScratch.end(), 0.0);
        for (size_t s = 0; s < wfn.shells.size(); ++s) {
            const auto& sh = wfn.shells[s];
            Vec3d d = posBohr - sh.centerBohr;
            double r2 = d.normSq();
            if (r2 > shellCutSq[s]) continue;
            double rad = 0.0;
            for (size_t k = 0; k < sh.exponents.size(); ++k) {
                double ar2 = sh.exponents[k] * r2;
                if (ar2 < 46.0) rad += sh.radialCoeffs[k] * std::exp(-ar2);
            }
            if (std::abs(rad) < 1e-13) continue;
            const auto& mons = BasisConventions::canonicalCartesianMonomials(sh.angularMomentum);
            double poly[15];
            for (size_t c = 0; c < mons.size(); ++c) {
                double p = rad;
                for (int px = 0; px < mons[c].ax; ++px) p *= d.x;
                for (int py = 0; py < mons[c].ay; ++py) p *= d.y;
                for (int pz = 0; pz < mons[c].az; ++pz) p *= d.z;
                poly[c] = p;
            }
            int baseOff = shellCartOff[s];
            for (size_t m = 0; m < nM; ++m) {
                const double* wPtr = &moCartWeights[m * size_t(cartStride) + size_t(baseOff)];
                double acc = 0.0;
                for (size_t c = 0; c < mons.size(); ++c) acc += wPtr[c] * poly[c];
                moPsiScratch[m] += acc;
            }
        }
        double rho = 0.0;
        for (size_t m = 0; m < nM; ++m) rho += occs[m] * moPsiScratch[m] * moPsiScratch[m];
        return rho;
    };

    const double rTier0 = std::max(0.36, 1.25 * hStep);
    const double rTier1 = std::max(0.95, 2.75 * hStep);
    const double rTier2 = std::max(2.85, 5.20 * hStep);
    const double rTier0Sq = rTier0 * rTier0;
    const double rTier1Sq = rTier1 * rTier1;
    const double rTier2Sq = rTier2 * rTier2;
    const int valenceSubdiv = (wfn.nuclearCoordsBohr.size() > 36) ? 2 : 3;

    std::vector<std::vector<EspChargeSampleBohr>> perSliceSamples(static_cast<size_t>(nx));
    std::vector<double> perSliceElec(static_cast<size_t>(nx), 0.0);

    ParallelExecutor::instance().parallelForRange(size_t(nx), 1, [&](size_t xb, size_t xe, size_t) {
        std::vector<double> scratch(nM, 0.0);
        for (size_t ix = xb; ix < xe; ++ix) {
            auto& dst = perSliceSamples[ix];
            double locElec = 0.0;
            const double cx = origin.x + double(ix) * hStep;
            for (int iy = 0; iy < ny; ++iy) {
                const double cy = origin.y + double(iy) * hStep;
                for (int iz = 0; iz < nz; ++iz) {
                    const Vec3d center{cx, cy, origin.z + double(iz) * hStep};
                    double minD2 = 1e30;
                    for (const auto& nuc : wfn.nuclearCoordsBohr) {
                        minD2 = std::min(minD2, (center - nuc).normSq());
                    }
                    int M = 1;
                    if (minD2 < rTier0Sq) {
                        M = std::clamp(int(std::ceil(hStep / 0.022)), 6, 18);
                    } else if (minD2 < rTier1Sq) {
                        M = std::clamp(int(std::ceil(hStep / 0.055)), 4, 9);
                    } else if (minD2 < rTier2Sq) {
                        M = valenceSubdiv;
                    }
                    if (M == 1) {
                        double rho = evalAnalyticRhoAt(center, scratch);
                        double q = rho * dV;
                        if (q > 1e-9) {
                            locElec += q;
                            dst.push_back({float(center.x), float(center.y), float(center.z), float(q), rEqBase});
                        }
                    } else {
                        const double invM = 1.0 / double(M);
                        const double subDv = dV * invM * invM * invM;
                        const float subREq = static_cast<float>(double(rEqBase) * invM);
                        for (int sx = 0; sx < M; ++sx) {
                            const double px = center.x + ((double(sx) + 0.5) * invM - 0.5) * hStep;
                            for (int sy = 0; sy < M; ++sy) {
                                const double py = center.y + ((double(sy) + 0.5) * invM - 0.5) * hStep;
                                for (int sz = 0; sz < M; ++sz) {
                                    const double pz = center.z + ((double(sz) + 0.5) * invM - 0.5) * hStep;
                                    double rho = evalAnalyticRhoAt({px, py, pz}, scratch);
                                    double q = rho * subDv;
                                    if (q > 1e-11) {
                                        locElec += q;
                                        dst.push_back({float(px), float(py), float(pz), float(q), subREq});
                                    }
                                }
                            }
                        }
                    }
                }
            }
            perSliceElec[ix] = locElec;
        }
    });

    double elecSum = 0.0;
    size_t totalCount = 0;
    for (size_t ix = 0; ix < size_t(nx); ++ix) {
        elecSum += perSliceElec[ix];
        totalCount += perSliceSamples[ix].size();
    }
    outSamples.reserve(totalCount);
    for (size_t ix = 0; ix < size_t(nx); ++ix) {
        outSamples.insert(outSamples.end(), perSliceSamples[ix].begin(), perSliceSamples[ix].end());
    }
    if (outIntegratedElectrons) *outIntegratedElectrons = elecSum;

    // Require strict electron conservation against Tr(PS) / sum(occupancy) before reporting converged quantitative ESP
    if (expectedElectrons > 0.0 &&
        std::abs(elecSum - expectedElectrons) > std::max(0.05, 0.015 * expectedElectrons)) {
        outSamples.clear();
        return false;
    }
    return !outSamples.empty();
}

std::vector<float> OrbitalCpuEvaluator::evaluateWavefunctionCoulombEspAtVertices(
    const WavefunctionData& wfn,
    const VolumetricGrid3D& wfnSpaceDensityGrid,
    const std::vector<SurfaceVertex3D>& displayVertices) {
    if (displayVertices.empty() || wfn.nuclearCoordsBohr.empty()) return {};

    float rEqF = 0.1f;
    std::vector<EspChargeSampleBohr> qSamples;
    if (!buildRefinedEspChargeCloudBohr(wfn, wfnSpaceDensityGrid, qSamples, &rEqF, nullptr) || qSamples.empty()) {
        return {};
    }
    std::vector<float> out(displayVertices.size(), 0.0f);

    const bool hasAlign = wfn.attachment.attached && wfn.attachment.alignment.valid;
    ParallelExecutor::instance().parallelForRange(displayVertices.size(), 64, [&](size_t b, size_t e, size_t) {
        for (size_t vi = b; vi < e; ++vi) {
            const Vec3& vp = displayVertices[vi].posAngstrom;
            Vec3d dispAng{double(vp.x), double(vp.y), double(vp.z)};
            Vec3d wfnBohr = (hasAlign ? wfn.attachment.alignment.inverseToSource(dispAng) : dispAng) * kAngstromToBohr;

            double nucPot = 0.0;
            for (size_t a = 0; a < wfn.nuclearCoordsBohr.size(); ++a) {
                double ze = (a < wfn.effectiveNuclearCharges.size() && wfn.effectiveNuclearCharges[a] >= 0.0)
                    ? wfn.effectiveNuclearCharges[a]
                    : double(wfn.atomicNumbers[a]);
                if (ze <= 0.0) continue;
                double dist = std::sqrt(std::max(1e-8, (wfnBohr - wfn.nuclearCoordsBohr[a]).normSq()));
                nucPot += ze / dist;
            }
            double elecPot = 0.0;
            for (const auto& qs : qSamples) {
                double dx = wfnBohr.x - double(qs.x);
                double dy = wfnBohr.y - double(qs.y);
                double dz = wfnBohr.z - double(qs.z);
                double d2 = dx * dx + dy * dy + dz * dz;
                double rEq = std::max(1e-4, double(qs.rEqBohr));
                double rEqSq = rEq * rEq;
                if (d2 >= rEqSq) {
                    elecPot += double(qs.qElec) / std::sqrt(d2);
                } else {
                    elecPot += double(qs.qElec) * (1.5 - 0.5 * (d2 / rEqSq)) / rEq;
                }
            }
            out[vi] = static_cast<float>(nucPot - elecPot);
        }
    });
    return out;
}

std::vector<float> OrbitalCpuEvaluator::evaluateApproxChargePotentialAtVertices(
    const Mol3DDocument& doc,
    const std::vector<SurfaceVertex3D>& displayVertices) {
    std::vector<float> out(displayVertices.size(), 0.0f);
    if (displayVertices.empty() || doc.atoms.empty()) return out;

    std::vector<double> q = ForceFieldUFF::computeGasteigerCharges(doc);
    for (size_t i = 0; i < doc.atoms.size(); ++i) {
        if (doc.atoms[i].hasPartialCharge) q[i] = doc.atoms[i].partialCharge;
    }

    ParallelExecutor::instance().parallelForRange(displayVertices.size(), 128, [&](size_t b, size_t e, size_t) {
        for (size_t vi = b; vi < e; ++vi) {
            const Vec3& vp = displayVertices[vi].posAngstrom;
            Vec3d rvBohr = Vec3d{double(vp.x), double(vp.y), double(vp.z)} * kAngstromToBohr;
            double pot = 0.0;
            for (size_t a = 0; a < doc.atoms.size(); ++a) {
                if (doc.atoms[a].atomicNumber <= 0) continue;
                Vec3d raBohr = doc.atoms[a].pos * kAngstromToBohr;
                double dist = std::sqrt(std::max(1e-4, (rvBohr - raBohr).normSq()));
                pot += q[a] / dist;
            }
            out[vi] = static_cast<float>(pot);
        }
    });
    return out;
}

namespace {

// Backtracking topology-preserving graph isomorphism if atom order differs between loaded structure and wavefunction!
bool findTopologyPreservingAtomMapping(const Mol3DDocument& doc,
                                       const WavefunctionData& wfn,
                                       std::vector<int>& outWfnToDoc) {
    const size_t n = doc.atoms.size();
    if (wfn.atomicNumbers.size() != n) return false;

    Mol3DDocument wfnDoc;
    for (size_t i = 0; i < n; ++i) {
        wfnDoc.addAtom(wfn.atomicNumbers[i], wfn.nuclearCoordsBohr[i] * kBohrToAngstrom);
    }
    wfnDoc.perceiveBondsFromDistances(1.26);

    Mol3DDocument refDoc = doc;
    if (refDoc.bonds.empty()) refDoc.perceiveBondsFromDistances(1.26);

    std::vector<int> degWfn(n, 0), degDoc(n, 0);
    std::vector<std::vector<uint8_t>> adjWfn(n, std::vector<uint8_t>(n, 0));
    std::vector<std::vector<uint8_t>> adjDoc(n, std::vector<uint8_t>(n, 0));
    for (const auto& b : wfnDoc.bonds) {
        adjWfn[size_t(b.atomA)][size_t(b.atomB)] = adjWfn[size_t(b.atomB)][size_t(b.atomA)] = 1;
        degWfn[size_t(b.atomA)]++; degWfn[size_t(b.atomB)]++;
    }
    for (const auto& b : refDoc.bonds) {
        adjDoc[size_t(b.atomA)][size_t(b.atomB)] = adjDoc[size_t(b.atomB)][size_t(b.atomA)] = 1;
        degDoc[size_t(b.atomA)]++; degDoc[size_t(b.atomB)]++;
    }

    // Order wfn atoms by rarer element & higher degree first for rapid pruning
    std::vector<int> order(n);
    for (size_t i = 0; i < n; ++i) order[i] = int(i);
    std::sort(order.begin(), order.end(), [&](int a, int b) {
        if (degWfn[size_t(a)] != degWfn[size_t(b)]) return degWfn[size_t(a)] > degWfn[size_t(b)];
        return wfn.atomicNumbers[size_t(a)] > wfn.atomicNumbers[size_t(b)];
    });

    std::vector<int> mapW2D(n, -1);
    std::vector<uint8_t> usedDoc(n, 0);
    std::vector<int> bestMap;
    double bestRmsd = 1e30;
    int solutionsChecked = 0;
    int nodesVisited = 0;

    auto dfs = [&](auto& self, size_t depth) -> void {
        if (solutionsChecked >= 64 || nodesVisited >= 25000) return;
        ++nodesVisited;
        if (depth == n) {
            ++solutionsChecked;
            std::vector<Vec3d> src(n), dst(n);
            for (size_t i = 0; i < n; ++i) {
                src[i] = wfnDoc.atoms[i].pos;
                dst[i] = refDoc.atoms[size_t(mapW2D[i])].pos;
            }
            KabschResult3D kab = solveProperKabschSO3(src, dst);
            if (kab.valid && kab.rmsd < bestRmsd) {
                bestRmsd = kab.rmsd;
                bestMap = mapW2D;
            }
            return;
        }
        int wi = order[depth];
        for (size_t di = 0; di < n; ++di) {
            if (usedDoc[di]) continue;
            if (refDoc.atoms[di].atomicNumber != wfn.atomicNumbers[size_t(wi)]) continue;
            if (degDoc[di] != degWfn[size_t(wi)]) continue;
            bool ok = true;
            for (size_t prev = 0; prev < depth; ++prev) {
                int wp = order[prev];
                int dp = mapW2D[size_t(wp)];
                if (adjWfn[size_t(wi)][size_t(wp)] != adjDoc[di][size_t(dp)]) {
                    ok = false;
                    break;
                }
            }
            if (!ok) continue;
            usedDoc[di] = 1;
            mapW2D[size_t(wi)] = int(di);
            self(self, depth + 1);
            mapW2D[size_t(wi)] = -1;
            usedDoc[di] = 0;
        }
    };

    dfs(dfs, 0);
    if (bestMap.empty()) return false;
    outWfnToDoc = std::move(bestMap);
    return true;
}

} // namespace

WavefunctionAttachReport WavefunctionAlignment::analyzeAttachment(const Mol3DDocument& doc,
                                                                  const WavefunctionData& wfn) {
    WavefunctionAttachReport rep;
    const size_t n = wfn.atomicNumbers.size();
    if (doc.atoms.empty() || n == 0 || wfn.nuclearCoordsBohr.size() != n || n > doc.atoms.size()) {
        rep.decision = AttachmentDecision::IncompatibleStoichiometry;
        rep.message = "波函数原子总数与当前 3D 结构不一致，无法叠加挂载。";
        return rep;
    }

    // Match wavefunction centers against:
    //  (1) All document centers (exact 1-to-1 when wfn includes Bq/ghost centers),
    //  (2) All Z > 0 centers (including El-Bq basis-carrying counterpoise ghosts, omitting Z=0 Bq/X point probes),
    //  (3) All physical non-ghost nuclei (Z > 0 && !isGhost, omitting Bq, X, and El-Bq probes).
    std::vector<int> candidateDocIndices;
    auto trySubset = [&](bool requirePositiveZ, bool requireNonGhost) -> bool {
        std::vector<int> idxs;
        idxs.reserve(doc.atoms.size());
        for (size_t i = 0; i < doc.atoms.size(); ++i) {
            if (requirePositiveZ && doc.atoms[i].atomicNumber <= 0) continue;
            if (requireNonGhost && doc.atoms[i].isGhost) continue;
            idxs.push_back(int(i));
        }
        if (idxs.size() != n) return false;
        std::vector<int> zDocSorted(n), zWfnSorted = wfn.atomicNumbers;
        for (size_t k = 0; k < n; ++k) zDocSorted[k] = doc.atoms[size_t(idxs[k])].atomicNumber;
        std::sort(zDocSorted.begin(), zDocSorted.end());
        std::sort(zWfnSorted.begin(), zWfnSorted.end());
        if (zDocSorted != zWfnSorted) return false;
        candidateDocIndices = std::move(idxs);
        return true;
    };

    if (!trySubset(false, false) && !trySubset(true, false) && !trySubset(true, true)) {
        // Distinguish pure atom-count mismatch vs element-composition mismatch for clear diagnostics
        size_t nPhys = 0;
        for (const auto& a : doc.atoms) {
            if (a.atomicNumber > 0 && !a.isGhost) ++nPhys;
        }
        rep.decision = AttachmentDecision::IncompatibleStoichiometry;
        if (n != doc.atoms.size() && n != nPhys) {
            rep.message = "波函数原子总数与当前 3D 结构不一致，无法叠加挂载。";
        } else {
            rep.message = "波函数化学式（元素组成）与当前 3D 结构不匹配，已拒绝错误挂载。";
        }
        return rep;
    }

    bool directSequenceMatch = true;
    for (size_t k = 0; k < n; ++k) {
        if (doc.atoms[size_t(candidateDocIndices[k])].atomicNumber != wfn.atomicNumbers[k]) {
            directSequenceMatch = false;
            break;
        }
    }

    auto findIsoOnCandidateSubset = [&](std::vector<int>& outMappedDocIndices) -> bool {
        if (candidateDocIndices.size() == doc.atoms.size()) {
            return findTopologyPreservingAtomMapping(doc, wfn, outMappedDocIndices);
        }
        Mol3DDocument subDoc;
        std::vector<int> docToSub(doc.atoms.size(), -1);
        for (size_t k = 0; k < candidateDocIndices.size(); ++k) {
            int di = candidateDocIndices[k];
            docToSub[size_t(di)] = int(k);
            subDoc.atoms.push_back(doc.atoms[size_t(di)]);
        }
        for (const auto& b : doc.bonds) {
            int sa = (b.atomA >= 0 && size_t(b.atomA) < docToSub.size()) ? docToSub[size_t(b.atomA)] : -1;
            int sb = (b.atomB >= 0 && size_t(b.atomB) < docToSub.size()) ? docToSub[size_t(b.atomB)] : -1;
            if (sa >= 0 && sb >= 0) subDoc.addBond(sa, sb, b.order, b.isAromatic, b.isCoordination);
        }
        std::vector<int> subMap;
        if (!findTopologyPreservingAtomMapping(subDoc, wfn, subMap) || subMap.size() != n) return false;
        outMappedDocIndices.resize(n);
        for (size_t k = 0; k < n; ++k) {
            outMappedDocIndices[k] = candidateDocIndices[size_t(subMap[k])];
        }
        return true;
    };

    // Prefer 1-to-1 job atom indices FIRST when element sequence matches; if identity RMSD exceeds exact
    // auto-attach tolerance (e.g. same-element atoms were swapped), also test topology-preserving isomorphism!
    rep.wfnToDocAtomMap.resize(n);
    if (directSequenceMatch) {
        rep.wfnToDocAtomMap = candidateDocIndices;
    } else {
        if (!findIsoOnCandidateSubset(rep.wfnToDocAtomMap)) {
            rep.decision = AttachmentDecision::IncompatibleStoichiometry;
            rep.message = "原子顺序不同且未找到拓扑一致的化学图同构映射。";
            return rep;
        }
        rep.reorderedByGraphIsomorphism = true;
    }

    auto solveForMap = [&](const std::vector<int>& m) {
        std::vector<Vec3d> srcWfnAng(n), dstDocAng(n);
        std::vector<double> weights(n, 1.0);
        for (size_t i = 0; i < n; ++i) {
            srcWfnAng[i] = wfn.nuclearCoordsBohr[i] * kBohrToAngstrom;
            int docIdx = m[i];
            dstDocAng[i] = doc.atoms[size_t(docIdx)].pos;
            weights[i] = std::max(1.0, elementInfo3D(wfn.atomicNumbers[i]).atomicMass);
        }
        return solveProperKabschSO3(srcWfnAng, dstDocAng, &weights);
    };

    rep.alignment = solveForMap(rep.wfnToDocAtomMap);
    if (directSequenceMatch && (!rep.alignment.valid || rep.alignment.rmsd > kAutoAttachMaxRmsdAng)) {
        std::vector<int> isoMap;
        if (findIsoOnCandidateSubset(isoMap) && isoMap != rep.wfnToDocAtomMap) {
            KabschResult3D isoKab = solveForMap(isoMap);
            const bool isoReachesExact =
                (isoKab.rmsd <= kAutoAttachMaxRmsdAng && isoKab.maxAtomResidual <= kAutoAttachMaxAtomResidualAng);
            if (isoKab.valid && (!rep.alignment.valid || isoReachesExact || isoKab.rmsd + 1e-4 < rep.alignment.rmsd)) {
                rep.wfnToDocAtomMap = std::move(isoMap);
                rep.alignment = isoKab;
                rep.reorderedByGraphIsomorphism = true;
            }
        }
    }
    if (!rep.alignment.valid) {
        rep.decision = AttachmentDecision::IncompatibleStoichiometry;
        rep.message = "Kabsch SO(3) 刚体对齐求解失败。";
        return rep;
    }

    std::ostringstream msg;
    msg.setf(std::ios::fixed);
    msg.precision(5);
    if (rep.alignment.rmsd <= kAutoAttachMaxRmsdAng &&
        rep.alignment.maxAtomResidual <= kAutoAttachMaxAtomResidualAng) {
        rep.decision = AttachmentDecision::AutoAttachedExact;
        msg << "波函数已精确刚体对齐挂载 (RMSD = " << rep.alignment.rmsd
            << " Å, 最大原子残差 = " << rep.alignment.maxAtomResidual << " Å)。";
    } else {
        rep.decision = AttachmentDecision::NeedsGeometryReconciliation;
        msg << "检测到波函数几何与当前结构存在构象差异 (RMSD = " << rep.alignment.rmsd
            << " Å, 最大原子残差 = " << rep.alignment.maxAtomResidual
            << " Å)，请选择更新为波函数收敛几何或按近似刚体对齐叠加。";
    }
    rep.message = msg.str();
    return rep;
}

bool WavefunctionAlignment::commitAttachment(Mol3DDocument& doc,
                                             WavefunctionData& wfn,
                                             const WavefunctionAttachReport& report,
                                             bool adoptWavefunctionGeometry) {
    const size_t nWfn = wfn.atomicNumbers.size();
    if (report.decision == AttachmentDecision::IncompatibleStoichiometry ||
        nWfn == 0 || report.wfnToDocAtomMap.size() != nWfn ||
        wfn.nuclearCoordsBohr.size() != nWfn || nWfn > doc.atoms.size()) {
        return false;
    }
    std::vector<uint8_t> seenDocIdx(doc.atoms.size(), 0);
    for (int di : report.wfnToDocAtomMap) {
        if (di < 0 || size_t(di) >= doc.atoms.size() || seenDocIdx[size_t(di)]) return false;
        seenDocIdx[size_t(di)] = 1;
    }

    if (adoptWavefunctionGeometry) {
        // Invalidate pre-existing geometry-dependent properties before adopting replacement wavefunction geometry!
        doc.hasEnergy = false;
        doc.energyHartree = 0.0;
        doc.energyMethodLabel.clear();
        doc.hasDipole = false;
        doc.dipoleDebye = {};
        doc.normalModes.clear();
        doc.cartesianHessian = {};
        doc.electronicTransitions.clear();
        doc.trajectory.clear();
        doc.reactionPath.clear();
        doc.reactionPathKind = ReactionPathKind::None;
        doc.partialChargeScheme.clear();
        const bool wfnSuppliesMasses = (wfn.atomicMassesAmu.size() == nWfn);
        for (auto& a : doc.atoms) {
            a.partialCharge = 0.0;
            a.hasPartialCharge = false;
            if (wfnSuppliesMasses && a.isotope == 0) {
                a.customMassAmu = 0.0;
            }
        }
        // Transform wavefunction nuclear coordinates through Kabsch forward rotation/translation so camera orientation
        // stays smooth while adopting the exact wavefunction bond lengths and angles!
        for (size_t wi = 0; wi < wfn.nuclearCoordsBohr.size(); ++wi) {
            int di = report.wfnToDocAtomMap[wi];
            Vec3d wfnAng = wfn.nuclearCoordsBohr[wi] * kBohrToAngstrom;
            doc.atoms[size_t(di)].pos = report.alignment.forwardToDisplay(wfnAng);
        }
        // Preserve authored aromaticity / bond orders unless document had no connectivity yet
        if (doc.bonds.empty()) {
            doc.perceiveBondsFromDistances(1.24);
        }
        doc.bumpGeometryRevision();
    }

    // Recompute exact alignment at committed geometry revision
    std::vector<Vec3d> srcWfnAng(wfn.nuclearCoordsBohr.size());
    std::vector<Vec3d> dstDocAng(wfn.nuclearCoordsBohr.size());
    std::vector<double> weights(wfn.nuclearCoordsBohr.size(), 1.0);
    for (size_t wi = 0; wi < wfn.nuclearCoordsBohr.size(); ++wi) {
        srcWfnAng[wi] = wfn.nuclearCoordsBohr[wi] * kBohrToAngstrom;
        dstDocAng[wi] = doc.atoms[size_t(report.wfnToDocAtomMap[wi])].pos;
        weights[wi] = std::max(1.0, elementInfo3D(wfn.atomicNumbers[wi]).atomicMass);
    }

    wfn.attachment.alignment = solveProperKabschSO3(srcWfnAng, dstDocAng, &weights);
    wfn.attachment.wfnToDocAtomMap = report.wfnToDocAtomMap;
    wfn.attachment.attached = wfn.attachment.alignment.valid;
    wfn.attachment.staleDueToGeometryEdit = false;
    wfn.attachment.attachedAtGeometryRevision = doc.geometryRevision;
    wfn.attachment.provenanceSummary = report.message;

    if (wfn.attachment.attached && wfn.atomicMassesAmu.size() == nWfn) {
        for (size_t wi = 0; wi < wfn.atomicMassesAmu.size(); ++wi) {
            int di = report.wfnToDocAtomMap[wi];
            if (wfn.atomicMassesAmu[wi] > 0.05 &&
                doc.atoms[size_t(di)].isotope == 0 &&
                doc.atoms[size_t(di)].customMassAmu <= 0.05) {
                doc.atoms[size_t(di)].customMassAmu = wfn.atomicMassesAmu[wi];
            }
        }
    }

    if (wfn.hasTotalEnergy) {
        doc.energyHartree = wfn.totalEnergyHartree;
        doc.hasEnergy = true;
        doc.energyMethodLabel = wfn.methodAndBasis.empty() ? wfn.producerProgram : wfn.methodAndBasis;
    }

    if (wfn.attachment.attached && wfn.hasDipole) {
        doc.dipoleDebye = wfn.attachment.alignment.rotation * wfn.dipoleDebye;
        if (!doc.atoms.empty()) doc.dipoleFrameRefPos0 = doc.atoms[0].pos;
        doc.hasDipole = true;
    }

    // Populate mapped Mulliken partial charges when adopting wavefunction geometry or when document lacks partial charges
    const bool docHasAnyCharges = std::any_of(doc.atoms.begin(), doc.atoms.end(),
                                              [](const Atom3D& a) { return a.hasPartialCharge; });
    if (wfn.attachment.attached && !wfn.isApproximatePreview && (!docHasAnyCharges || adoptWavefunctionGeometry) &&
        !wfn.shells.empty() && wfn.totalBasisFunctions > 0 && wfn.atomicNumbers.size() == nWfn) {
        std::vector<double> grossPop;
        if (GaussianIntegrals::computeMullikenGrossAtomPopulations(wfn, nWfn, grossPop)) {
            for (size_t wi = 0; wi < nWfn; ++wi) {
                int di = report.wfnToDocAtomMap[wi];
                double zEff = (wi < wfn.effectiveNuclearCharges.size() && wfn.effectiveNuclearCharges[wi] >= 0.0)
                    ? wfn.effectiveNuclearCharges[wi]
                    : double(wfn.atomicNumbers[wi]);
                doc.atoms[size_t(di)].partialCharge = zEff - grossPop[wi];
                doc.atoms[size_t(di)].hasPartialCharge = true;
            }
            doc.partialChargeScheme = "Mulliken";
        }
    }

    // Transfer & congruently rotate analytical Cartesian Hessian (R * H_{wi,wj} * R^T) and dipole derivatives
    // into the displayed document atom order and 3D coordinate frame!
    const size_t nA = doc.atoms.size();
    const size_t dim = 3 * nA;
    if (wfn.attachment.attached && wfn.cartesianHessian.valid &&
        wfn.cartesianHessian.hessianMatrixEhBohr2.size() == dim * dim &&
        report.wfnToDocAtomMap.size() == nA) {
        const Mat3d R = wfn.attachment.alignment.rotation;
        const Mat3d RT = R.transposed();
        StoredCartesianHessian3D trHess;
        trHess.valid = true;
        trHess.equilibriumCoordsBohr.resize(nA);
        for (size_t wi = 0; wi < nA; ++wi) {
            int di = report.wfnToDocAtomMap[wi];
            Vec3d eqBohr = (wi < wfn.cartesianHessian.equilibriumCoordsBohr.size())
                ? wfn.cartesianHessian.equilibriumCoordsBohr[wi]
                : wfn.nuclearCoordsBohr[wi];
            Vec3d dispAng = wfn.attachment.alignment.forwardToDisplay(eqBohr * kBohrToAngstrom);
            trHess.equilibriumCoordsBohr[size_t(di)] = dispAng * kAngstromToBohr;
        }
        trHess.hessianMatrixEhBohr2.assign(dim * dim, 0.0);
        for (size_t wi = 0; wi < nA; ++wi) {
            int di = report.wfnToDocAtomMap[wi];
            for (size_t wj = 0; wj < nA; ++wj) {
                int dj = report.wfnToDocAtomMap[wj];
                Mat3d blk;
                for (int a = 0; a < 3; ++a)
                    for (int b = 0; b < 3; ++b)
                        blk.m[a][b] = wfn.cartesianHessian.hessianMatrixEhBohr2[(3 * wi + size_t(a)) * dim + (3 * wj + size_t(b))];
                Mat3d rotBlk = R * blk * RT;
                for (int a = 0; a < 3; ++a)
                    for (int b = 0; b < 3; ++b)
                        trHess.hessianMatrixEhBohr2[(3 * size_t(di) + size_t(a)) * dim + (3 * size_t(dj) + size_t(b))] = rotBlk.m[a][b];
            }
        }
        if (wfn.cartesianHessian.dipoleDerivativesAu.size() == 3 * dim) {
            trHess.dipoleDerivativesAu.assign(3 * dim, 0.0);
            for (size_t wi = 0; wi < nA; ++wi) {
                int di = report.wfnToDocAtomMap[wi];
                Mat3d dBlk;
                for (int alpha = 0; alpha < 3; ++alpha)
                    for (int beta = 0; beta < 3; ++beta)
                        dBlk.m[alpha][beta] = wfn.cartesianHessian.dipoleDerivativesAu[size_t(alpha) * dim + (3 * wi + size_t(beta))];
                Mat3d rotD = R * dBlk * RT;
                for (int alpha = 0; alpha < 3; ++alpha)
                    for (int beta = 0; beta < 3; ++beta)
                        trHess.dipoleDerivativesAu[size_t(alpha) * dim + (3 * size_t(di) + size_t(beta))] = rotD.m[alpha][beta];
            }
        }
        doc.cartesianHessian = std::move(trHess);
        SpectroscopyAndHessian::recomputeVibrationsFromHessian(doc);
    }

    return wfn.attachment.attached;
}

// ============================================================================
// Clean-Room Dual-Phase Marching Cubes via Tetrahedral / Lorensen Decomposition
// Wait: Decomposition of each voxel cube into 6 space-filling Kuhn tetrahedra (Marching Tetrahedra!)
// is 100% clean-room mathematical geometry (zero external lookup tables needed!), guarantees
// 100% manifold topology with ZERO ambiguous Marching Cubes face holes, and produces super smooth
// surfaces with exact trilinear affine gradient normals!
// ============================================================================
namespace {

struct KuhnTet {
    int v[4];
};

// Standard 6-tetrahedra Kuhn subdivision of unit cube [0,1]^3 sharing main diagonal (0 -> 7)
// Cube vertex numbering: v = (dx) + 2*(dy) + 4*(dz) for dx,dy,dz in {0,1}
constexpr KuhnTet kKuhnTets[6] = {
    {{0, 1, 3, 7}},
    {{0, 1, 5, 7}},
    {{0, 2, 3, 7}},
    {{0, 2, 6, 7}},
    {{0, 4, 5, 7}},
    {{0, 4, 6, 7}}
};

} // namespace

IsosurfaceMesh3D MarchingCubes3D::extractIsosurface(const VolumetricGrid3D& grid,
                                                    float isovalue,
                                                    bool extractNegativeLobe,
                                                    ColorRGBA positiveColor,
                                                    ColorRGBA negativeColor,
                                                    const WavefunctionAttachmentState* attachment) {
    IsosurfaceMesh3D mesh;
    mesh.isovalue = std::max(1e-5f, std::abs(isovalue));
    if (grid.nx < 2 || grid.ny < 2 || grid.nz < 2 || grid.values.size() < grid.voxelCount()) {
        return mesh;
    }

    const int nx = grid.nx, ny = grid.ny, nz = grid.nz;
    Mat3d A;
    A.m[0][0] = grid.axisXBohr.x; A.m[0][1] = grid.axisYBohr.x; A.m[0][2] = grid.axisZBohr.x;
    A.m[1][0] = grid.axisXBohr.y; A.m[1][1] = grid.axisYBohr.y; A.m[1][2] = grid.axisZBohr.y;
    A.m[2][0] = grid.axisXBohr.z; A.m[2][1] = grid.axisYBohr.z; A.m[2][2] = grid.axisZBohr.z;
    bool invOk = false;
    const Mat3d AinvT = A.inverse(&invOk).transposed();

    const bool hasAlign = (attachment != nullptr && attachment->attached && attachment->alignment.valid);

    auto valAt = [&](int i, int j, int k) -> float {
        return grid.values[(size_t(i) * size_t(ny) + size_t(j)) * size_t(nz) + size_t(k)];
    };

    // Central difference gradient in index space -> physical wfn Bohr gradient via A^-T -> display frame via R!
    auto gradDisplayAtCorner = [&](int i, int j, int k) -> Vec3d {
        double dfdi = (i > 0 && i + 1 < nx) ? 0.5 * double(valAt(i + 1, j, k) - valAt(i - 1, j, k))
                    : ((i + 1 < nx) ? double(valAt(i + 1, j, k) - valAt(i, j, k))
                                    : double(valAt(i, j, k) - valAt(i - 1, j, k)));
        double dfdj = (j > 0 && j + 1 < ny) ? 0.5 * double(valAt(i, j + 1, k) - valAt(i, j - 1, k))
                    : ((j + 1 < ny) ? double(valAt(i, j + 1, k) - valAt(i, j, k))
                                    : double(valAt(i, j, k) - valAt(i, j - 1, k)));
        double dfdk = (k > 0 && k + 1 < nz) ? 0.5 * double(valAt(i, j, k + 1) - valAt(i, j, k - 1))
                    : ((k + 1 < nz) ? double(valAt(i, j, k + 1) - valAt(i, j, k))
                                    : double(valAt(i, j, k) - valAt(i, j, k - 1)));
        Vec3d gBohr = invOk ? (AinvT * Vec3d{dfdi, dfdj, dfdk}) : Vec3d{dfdi, dfdj, dfdk};
        return hasAlign ? (attachment->alignment.rotation * gBohr) : gBohr;
    };

    auto posDisplayAtCorner = [&](int i, int j, int k) -> Vec3d {
        Vec3d wfnAng = grid.voxelPosAngstrom(i, j, k);
        return hasAlign ? attachment->alignment.forwardToDisplay(wfnAng) : wfnAng;
    };

    const uint32_t maxThreads = std::max(1u, ParallelExecutor::instance().workerCount());
    struct ThreadBucket {
        std::vector<SurfaceVertex3D> posV;
        std::vector<uint32_t> posI;
        std::vector<SurfaceVertex3D> negV;
        std::vector<uint32_t> negI;
    };
    std::vector<ThreadBucket> buckets(maxThreads + 2);

    auto emitTetIso = [&](const std::array<Vec3d, 8>& cPos,
                          const std::array<Vec3d, 8>& cGrad,
                          const std::array<float, 8>& cVal,
                          float isoTarget,
                          bool positiveSign,
                          ColorRGBA col,
                          std::vector<SurfaceVertex3D>& outV,
                          std::vector<uint32_t>& outI) {
        auto interpEdge = [&](int a, int b) -> SurfaceVertex3D {
            float va = cVal[size_t(a)], vb = cVal[size_t(b)];
            double t = (std::abs(vb - va) > 1e-12f) ? std::clamp(double((isoTarget - va) / (vb - va)), 0.0, 1.0) : 0.5;
            Vec3d p = cPos[size_t(a)] * (1.0 - t) + cPos[size_t(b)] * t;
            // Outward normal points along -grad(psi) for positive lobe (psi >= +iso) and +grad(psi) for negative lobe (psi <= -iso)
            Vec3d g = cGrad[size_t(a)] * (1.0 - t) + cGrad[size_t(b)] * t;
            Vec3d n = (positiveSign ? (-g) : g).normalized({0.0, 0.0, 1.0});
            return {p.toFloat(), n.toFloat(), col};
        };

        auto pushTri = [&](SurfaceVertex3D v0, SurfaceVertex3D v1, SurfaceVertex3D v2) {
            Vec3 e1 = v1.posAngstrom - v0.posAngstrom;
            Vec3 e2 = v2.posAngstrom - v0.posAngstrom;
            Vec3 fn = e1.cross(e2);
            if (fn.dot(v0.normalWorld) < 0.0f) std::swap(v1, v2);
            uint32_t base = static_cast<uint32_t>(outV.size());
            outV.push_back(v0);
            outV.push_back(v1);
            outV.push_back(v2);
            outI.push_back(base);
            outI.push_back(base + 1);
            outI.push_back(base + 2);
        };

        for (const auto& kt : kKuhnTets) {
            int inIdx[4], outIdx[4];
            int nIn = 0, nOut = 0;
            for (int k = 0; k < 4; ++k) {
                int cv = kt.v[k];
                bool inside = positiveSign ? (cVal[size_t(cv)] >= isoTarget) : (cVal[size_t(cv)] <= isoTarget);
                if (inside) inIdx[nIn++] = cv;
                else outIdx[nOut++] = cv;
            }
            if (nIn == 0 || nIn == 4) continue;
            if (nIn == 1) {
                pushTri(interpEdge(inIdx[0], outIdx[0]),
                        interpEdge(inIdx[0], outIdx[1]),
                        interpEdge(inIdx[0], outIdx[2]));
            } else if (nIn == 3) {
                pushTri(interpEdge(outIdx[0], inIdx[0]),
                        interpEdge(outIdx[0], inIdx[1]),
                        interpEdge(outIdx[0], inIdx[2]));
            } else {
                // nIn == 2, nOut == 2 -> quad split into 2 triangles
                SurfaceVertex3D p00 = interpEdge(inIdx[0], outIdx[0]);
                SurfaceVertex3D p01 = interpEdge(inIdx[0], outIdx[1]);
                SurfaceVertex3D p10 = interpEdge(inIdx[1], outIdx[0]);
                SurfaceVertex3D p11 = interpEdge(inIdx[1], outIdx[1]);
                pushTri(p00, p01, p11);
                pushTri(p00, p11, p10);
            }
        }
    };

    const float iso = mesh.isovalue;
    ParallelExecutor::instance().parallelForRange(size_t(nx - 1), 2, [&](size_t xb, size_t xe, size_t tid) {
        auto& bkt = buckets[std::min(tid, buckets.size() - 1)];
        for (size_t ix = xb; ix < xe; ++ix) {
            for (int iy = 0; iy < ny - 1; ++iy) {
                for (int iz = 0; iz < nz - 1; ++iz) {
                    std::array<float, 8> cVal{};
                    float vMin = 1e30f, vMax = -1e30f;
                    for (int c = 0; c < 8; ++c) {
                        int dx = c & 1, dy = (c >> 1) & 1, dz = (c >> 2) & 1;
                        float v = valAt(int(ix) + dx, iy + dy, iz + dz);
                        cVal[size_t(c)] = v;
                        vMin = std::min(vMin, v);
                        vMax = std::max(vMax, v);
                    }
                    bool hitPos = (vMin <= iso && vMax >= iso);
                    bool hitNeg = extractNegativeLobe && (vMin <= -iso && vMax >= -iso);
                    if (!hitPos && !hitNeg) continue;

                    std::array<Vec3d, 8> cPos{};
                    std::array<Vec3d, 8> cGrad{};
                    for (int c = 0; c < 8; ++c) {
                        int dx = c & 1, dy = (c >> 1) & 1, dz = (c >> 2) & 1;
                        cPos[size_t(c)] = posDisplayAtCorner(int(ix) + dx, iy + dy, iz + dz);
                        cGrad[size_t(c)] = gradDisplayAtCorner(int(ix) + dx, iy + dy, iz + dz);
                    }

                    if (hitPos) {
                        emitTetIso(cPos, cGrad, cVal, +iso, true, positiveColor, bkt.posV, bkt.posI);
                    }
                    if (hitNeg) {
                        emitTetIso(cPos, cGrad, cVal, -iso, false, negativeColor, bkt.negV, bkt.negI);
                    }
                }
            }
        }
    });

    for (const auto& bkt : buckets) {
        uint32_t baseP = static_cast<uint32_t>(mesh.positiveVertices.size());
        mesh.positiveVertices.insert(mesh.positiveVertices.end(), bkt.posV.begin(), bkt.posV.end());
        for (uint32_t idx : bkt.posI) mesh.positiveIndices.push_back(baseP + idx);

        uint32_t baseN = static_cast<uint32_t>(mesh.negativeVertices.size());
        mesh.negativeVertices.insert(mesh.negativeVertices.end(), bkt.negV.begin(), bkt.negV.end());
        for (uint32_t idx : bkt.negI) mesh.negativeIndices.push_back(baseN + idx);
    }
    return mesh;
}

void MarchingCubes3D::applyEspPotentialColors(std::vector<SurfaceVertex3D>& vertices,
                                              const std::vector<float>& potentialsAu,
                                              float minAu,
                                              float maxAu,
                                              float alpha) {
    if (vertices.empty() || potentialsAu.size() != vertices.size()) return;
    float span = std::max(1e-5f, maxAu - minAu);
    for (size_t i = 0; i < vertices.size(); ++i) {
        // Classic quantum chemistry ESP color scale (Multiwfn / VMD / 3D):
        // Negative potential (electron-rich, nucleophilic) = Crimson Red
        // Zero / mid potential = Clean Pearl White / Soft Green-White
        // Positive potential (electron-poor, electrophilic) = Royal Cobalt Blue
        float t = std::clamp((potentialsAu[i] - minAu) / span, 0.0f, 1.0f);
        ColorRGBA col;
        if (t < 0.5f) {
            float u = t * 2.0f; // 0 (Red) -> 1 (White)
            col = {
                0.88f + 0.10f * u,
                0.14f + 0.84f * u,
                0.14f + 0.84f * u,
                alpha
            };
        } else {
            float u = (t - 0.5f) * 2.0f; // 0 (White) -> 1 (Royal Blue)
            col = {
                0.98f * (1.0f - u) + 0.12f * u,
                0.98f * (1.0f - u) + 0.34f * u,
                0.98f * (1.0f - u) + 0.92f * u,
                alpha
            };
        }
        vertices[i].color = col;
    }
}

} // namespace xdc::mol3d
