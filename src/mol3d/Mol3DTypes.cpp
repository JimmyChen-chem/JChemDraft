// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "Mol3DTypes.hpp"
#include <cctype>
#include <clocale>
#include <cstdlib>
#include <cstring>
#include <locale>
#include <map>
#include <queue>
#include <sstream>
#if defined(__APPLE__)
#include <xlocale.h>
#elif defined(__linux__)
#include <locale.h>
#endif

namespace xdc::mol3d {

Mat3d Mat3d::inverse(bool* outOk) const {
    double det = determinant();
    if (std::abs(det) < 1e-14) {
        if (outOk) *outOk = false;
        return identity();
    }
    if (outOk) *outOk = true;
    double invDet = 1.0 / det;
    Mat3d r;
    r.m[0][0] =  (m[1][1] * m[2][2] - m[1][2] * m[2][1]) * invDet;
    r.m[0][1] = -(m[0][1] * m[2][2] - m[0][2] * m[2][1]) * invDet;
    r.m[0][2] =  (m[0][1] * m[1][2] - m[0][2] * m[1][1]) * invDet;
    r.m[1][0] = -(m[1][0] * m[2][2] - m[1][2] * m[2][0]) * invDet;
    r.m[1][1] =  (m[0][0] * m[2][2] - m[0][2] * m[2][0]) * invDet;
    r.m[1][2] = -(m[0][0] * m[1][2] - m[0][2] * m[1][0]) * invDet;
    r.m[2][0] =  (m[1][0] * m[2][1] - m[1][1] * m[2][0]) * invDet;
    r.m[2][1] = -(m[0][0] * m[2][1] - m[0][1] * m[2][0]) * invDet;
    r.m[2][2] =  (m[0][0] * m[1][1] - m[0][1] * m[1][0]) * invDet;
    return r;
}

Mat3d Mat3d::axisAngle(const Vec3d& axisUnit, double angleRad) {
    Vec3d k = axisUnit.normalized({0.0, 0.0, 1.0});
    double c = std::cos(angleRad);
    double s = std::sin(angleRad);
    double omc = 1.0 - c;
    Mat3d r;
    r.m[0][0] = c + k.x * k.x * omc;
    r.m[0][1] = k.x * k.y * omc - k.z * s;
    r.m[0][2] = k.x * k.z * omc + k.y * s;
    r.m[1][0] = k.y * k.x * omc + k.z * s;
    r.m[1][1] = c + k.y * k.y * omc;
    r.m[1][2] = k.y * k.z * omc - k.x * s;
    r.m[2][0] = k.z * k.x * omc - k.y * s;
    r.m[2][1] = k.z * k.y * omc + k.x * s;
    r.m[2][2] = c + k.z * k.z * omc;
    return r;
}

void jacobiEigenSymmetric3x3(const Mat3d& symA, std::array<double, 3>& outEvals, Mat3d& outEvecs) {
    Mat3d A = symA;
    outEvecs = Mat3d::identity();

    for (int iter = 0; iter < 48; ++iter) {
        int p = 0, q = 1;
        double maxOff = std::abs(A.m[0][1]);
        if (std::abs(A.m[0][2]) > maxOff) { maxOff = std::abs(A.m[0][2]); p = 0; q = 2; }
        if (std::abs(A.m[1][2]) > maxOff) { maxOff = std::abs(A.m[1][2]); p = 1; q = 2; }
        if (maxOff < 1e-15) break;

        double app = A.m[p][p];
        double aqq = A.m[q][q];
        double apq = A.m[p][q];
        double tau = (aqq - app) / (2.0 * apq);
        double t = (tau >= 0.0)
            ? (1.0 / (tau + std::sqrt(1.0 + tau * tau)))
            : (-1.0 / (-tau + std::sqrt(1.0 + tau * tau)));
        double c = 1.0 / std::sqrt(1.0 + t * t);
        double s = t * c;

        A.m[p][p] = app - t * apq;
        A.m[q][q] = aqq + t * apq;
        A.m[p][q] = A.m[q][p] = 0.0;

        for (int r = 0; r < 3; ++r) {
            if (r == p || r == q) continue;
            double arp = A.m[r][p];
            double arq = A.m[r][q];
            A.m[r][p] = A.m[p][r] = c * arp - s * arq;
            A.m[r][q] = A.m[q][r] = s * arp + c * arq;
        }
        for (int r = 0; r < 3; ++r) {
            double vrp = outEvecs.m[r][p];
            double vrq = outEvecs.m[r][q];
            outEvecs.m[r][p] = c * vrp - s * vrq;
            outEvecs.m[r][q] = s * vrp + c * vrq;
        }
    }

    outEvals = {A.m[0][0], A.m[1][1], A.m[2][2]};
    // Sort eigenvalues descending while keeping right-handed eigenvectors
    int order[3] = {0, 1, 2};
    std::sort(order, order + 3, [&](int a, int b) { return outEvals[size_t(a)] > outEvals[size_t(b)]; });
    std::array<double, 3> sortedVals{};
    Mat3d sortedVecs;
    for (int col = 0; col < 3; ++col) {
        sortedVals[size_t(col)] = outEvals[size_t(order[col])];
        for (int row = 0; row < 3; ++row) {
            sortedVecs.m[row][col] = outEvecs.m[row][order[col]];
        }
    }
    if (sortedVecs.determinant() < 0.0) {
        for (int row = 0; row < 3; ++row) sortedVecs.m[row][2] = -sortedVecs.m[row][2];
    }
    outEvals = sortedVals;
    outEvecs = sortedVecs;
}

KabschResult3D solveProperKabschSO3(const std::vector<Vec3d>& srcPts,
                                    const std::vector<Vec3d>& dstPts,
                                    const std::vector<double>* optionalWeights) {
    KabschResult3D res;
    if (srcPts.empty() || srcPts.size() != dstPts.size()) return res;
    const size_t n = srcPts.size();

    double wSum = 0.0;
    Vec3d cSrc{}, cDst{};
    for (size_t i = 0; i < n; ++i) {
        double w = (optionalWeights && i < optionalWeights->size()) ? std::max(1e-6, (*optionalWeights)[i]) : 1.0;
        cSrc += srcPts[i] * w;
        cDst += dstPts[i] * w;
        wSum += w;
    }
    cSrc = cSrc / wSum;
    cDst = cDst / wSum;
    res.centroidSrc = cSrc;
    res.centroidDst = cDst;

    if (n == 1) {
        res.valid = true;
        res.rotation = Mat3d::identity();
        res.translation = cDst - cSrc;
        res.geometricRank = 0;
        return res;
    }

    // Covariance H = sum_i w_i * (y_i - y_bar) * (x_i - x_bar)^T
    Mat3d H = Mat3d::zero();
    double scaleNorm = 0.0;
    for (size_t i = 0; i < n; ++i) {
        double w = (optionalWeights && i < optionalWeights->size()) ? std::max(1e-6, (*optionalWeights)[i]) : 1.0;
        Vec3d y = srcPts[i] - cSrc;
        Vec3d x = dstPts[i] - cDst;
        scaleNorm += w * (y.normSq() + x.normSq());
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                H.m[r][c] += w * y[r] * x[c];
    }

    if (scaleNorm < 1e-16) {
        res.valid = true;
        res.rotation = Mat3d::identity();
        res.translation = cDst - cSrc;
        res.geometricRank = 0;
        return res;
    }

    // Compute SVD H = U * Sigma * V^T via symmetric eigendecomposition of H^T * H
    Mat3d HtH = H.transposed() * H;
    std::array<double, 3> eigVals{};
    Mat3d V;
    jacobiEigenSymmetric3x3(HtH, eigVals, V);

    for (int i = 0; i < 3; ++i) {
        res.singularValues[size_t(i)] = std::sqrt(std::max(0.0, eigVals[size_t(i)]));
    }

    const double s0 = res.singularValues[0];
    const double rankTol = std::max(1e-10, s0 * 1e-7);
    int rank = 0;
    for (int i = 0; i < 3; ++i) {
        if (res.singularValues[size_t(i)] > rankTol) ++rank;
    }
    res.geometricRank = rank;

    if (rank <= 1) {
        // Collinear (e.g. CO2, C2H2) or point molecule: align principal molecular axis deterministically
        // with minimal rotation (Rodrigues shortest arc) so transverse roll never spins randomly!
        Vec3d dirSrc{}, dirDst{};
        double bestLen = 0.0;
        for (size_t i = 0; i < n; ++i) {
            Vec3d ys = srcPts[i] - cSrc;
            double l = ys.norm();
            if (l > bestLen) {
                bestLen = l;
                dirSrc = ys / l;
                dirDst = (dstPts[i] - cDst).normalized(dirSrc);
            }
        }
        if (bestLen < 1e-9) {
            res.rotation = Mat3d::identity();
        } else {
            Vec3d cr = dirSrc.cross(dirDst);
            double sinA = cr.norm();
            double cosA = std::clamp(dirSrc.dot(dirDst), -1.0, 1.0);
            if (sinA > 1e-10) {
                res.rotation = Mat3d::axisAngle(cr / sinA, std::atan2(sinA, cosA));
            } else if (cosA >= 0.0) {
                res.rotation = Mat3d::identity();
            } else {
                // 180-degree rotation around deterministic perpendicular axis
                Vec3d ref = (std::abs(dirSrc.z) < 0.9) ? Vec3d{0.0, 0.0, 1.0} : Vec3d{1.0, 0.0, 0.0};
                Vec3d perp = dirSrc.cross(ref).normalized();
                res.rotation = Mat3d::axisAngle(perp, kPiD);
            }
        }
    } else {
        // Rank 2 (planar, e.g. benzene, H2O) or Rank 3 (general 3D, e.g. methane, chiral molecules):
        // Construct orthonormal U columns u_i = (H * v_i) / sigma_i for non-zero singular values,
        // and complete u_2 = u_0 x u_1 when rank == 2!
        auto colOf = [](const Mat3d& M, int c) -> Vec3d {
            return {M.m[0][c], M.m[1][c], M.m[2][c]};
        };
        auto setCol = [](Mat3d& M, int c, const Vec3d& v) {
            M.m[0][c] = v.x; M.m[1][c] = v.y; M.m[2][c] = v.z;
        };

        Vec3d v0 = colOf(V, 0).normalized();
        Vec3d v1 = colOf(V, 1);
        v1 = (v1 - v0 * v0.dot(v1)).normalized();
        Vec3d v2 = v0.cross(v1).normalized();
        setCol(V, 0, v0);
        setCol(V, 1, v1);
        setCol(V, 2, v2);

        Vec3d u0 = (H * v0).normalized();
        Vec3d u1 = (H * v1);
        u1 = (u1 - u0 * u0.dot(u1)).normalized();
        Vec3d u2;
        if (rank == 3 && res.singularValues[2] > rankTol) {
            u2 = (H * v2);
            u2 = (u2 - u0 * u0.dot(u2) - u1 * u1.dot(u2)).normalized(u0.cross(u1));
        } else {
            u2 = u0.cross(u1).normalized();
        }
        Mat3d U;
        setCol(U, 0, u0);
        setCol(U, 1, u1);
        setCol(U, 2, u2);

        Mat3d VUt = V * U.transposed();
        double d = (VUt.determinant() >= 0.0) ? 1.0 : -1.0;
        Mat3d D = Mat3d::identity();
        D.m[2][2] = d;
        res.rotation = V * D * U.transposed();
    }

    res.translation = cDst - res.rotation * cSrc;
    double sqSum = 0.0;
    double maxRes = 0.0;
    for (size_t i = 0; i < n; ++i) {
        Vec3d pred = res.forwardToDisplay(srcPts[i]);
        double dist = (pred - dstPts[i]).norm();
        sqSum += dist * dist;
        maxRes = std::max(maxRes, dist);
    }
    res.rmsd = std::sqrt(sqSum / static_cast<double>(n));
    res.maxAtomResidual = maxRes;
    res.valid = true;
    return res;
}

namespace {

// Curated Periodic Table Z=1..118 with IUPAC masses, Alvarez/Cordero covalent radii, Bondi/Alvarez vdW radii,
// ChimeraX / VMD / 3D color schemes, and Rappe UFF base parameters.
const std::array<ElementInfo3D, 119>& buildElementTable() {
    static const std::array<ElementInfo3D, 119> tbl = []() {
        std::array<ElementInfo3D, 119> t{};
        auto setE = [&](int Z, const char* sym, double mass, double rCov, double rVdw, double en,
                        int valE, int maxV, uint32_t cxCol, uint32_t vmdCol, uint32_t gvCol,
                        double uffR, double uffTh, double uffX, double uffD, double uffZ) {
            t[size_t(Z)] = {Z, sym, mass, rCov, rVdw, en, valE, maxV, cxCol, vmdCol, gvCol,
                            uffR, uffTh, uffX, uffD, uffZ};
        };
        setE(0,  "X",   0.000, 0.50, 1.20, 2.00, 0, 0, 0xFF66CC, 0xFF66CC, 0xFF66CC, 0.700, 109.47, 3.500, 0.050, 1.000);
        setE(1,  "H",   1.008, 0.31, 1.20, 2.20, 1, 1, 0xFFFFFF, 0xFFFFFF, 0xEAEAEA, 0.354, 180.00, 2.886, 0.044, 0.712);
        setE(2,  "He",  4.003, 0.28, 1.40, 0.00, 2, 0, 0xD9FFFF, 0xD9FFFF, 0xD9FFFF, 0.849,  90.00, 2.362, 0.056, 0.098);
        setE(3,  "Li",  6.941, 1.28, 1.82, 0.98, 1, 1, 0xCC80FF, 0xCC80FF, 0xCC80FF, 1.336, 180.00, 2.451, 0.025, 1.026);
        setE(4,  "Be",  9.012, 0.96, 1.53, 1.57, 2, 4, 0xC2FF00, 0xC2FF00, 0xC2FF00, 1.074, 109.47, 2.745, 0.085, 1.565);
        setE(5,  "B",  10.811, 0.84, 1.92, 2.04, 3, 4, 0xFFB5B5, 0xFFB5B5, 0xFFB5B5, 0.838, 120.00, 4.083, 0.180, 1.755);
        setE(6,  "C",  12.011, 0.76, 1.70, 2.55, 4, 4, 0x909090, 0x707880, 0x8A8A8A, 0.757, 109.47, 3.851, 0.105, 1.912);
        setE(7,  "N",  14.007, 0.71, 1.55, 3.04, 5, 4, 0x3050F8, 0x2B63F6, 0x3858F8, 0.700, 106.70, 3.660, 0.069, 2.544);
        setE(8,  "O",  15.999, 0.66, 1.52, 3.44, 6, 2, 0xFF0D0D, 0xEE1C1C, 0xF01818, 0.658, 104.51, 3.500, 0.060, 2.300);
        setE(9,  "F",  18.998, 0.57, 1.47, 3.98, 7, 1, 0x90E050, 0x80E848, 0x80E050, 0.668, 180.00, 3.364, 0.050, 1.735);
        setE(10, "Ne", 20.180, 0.58, 1.54, 0.00, 8, 0, 0xB3E3F5, 0xB3E3F5, 0xB3E3F5, 0.920,  90.00, 3.243, 0.042, 0.194);
        setE(11, "Na", 22.990, 1.66, 2.27, 0.93, 1, 1, 0xAB5CF2, 0xAB5CF2, 0xAB5CF2, 1.539, 180.00, 2.983, 0.030, 1.081);
        setE(12, "Mg", 24.305, 1.41, 1.73, 1.31, 2, 6, 0x8AFF00, 0x8AFF00, 0x8AFF00, 1.421, 109.47, 3.021, 0.111, 1.787);
        setE(13, "Al", 26.982, 1.21, 1.84, 1.61, 3, 6, 0xBFA6A6, 0xBFA6A6, 0xBFA6A6, 1.244, 109.47, 4.499, 0.505, 1.792);
        setE(14, "Si", 28.086, 1.11, 2.10, 1.90, 4, 6, 0xF0C8A0, 0xF0C8A0, 0xE6BE94, 1.117, 109.47, 4.295, 0.402, 2.323);
        setE(15, "P",  30.974, 1.07, 1.80, 2.19, 5, 5, 0xFF8000, 0xFF8000, 0xFF8000, 1.101,  93.80, 4.147, 0.305, 2.863);
        setE(16, "S",  32.065, 1.05, 1.80, 2.58, 6, 6, 0xFFFF30, 0xF2D61D, 0xF0D820, 1.064,  92.10, 4.035, 0.274, 2.703);
        setE(17, "Cl", 35.453, 1.02, 1.75, 3.16, 7, 1, 0x1FF01F, 0x1EE01E, 0x20E020, 1.044, 180.00, 3.947, 0.227, 2.348);
        setE(18, "Ar", 39.948, 1.06, 1.88, 0.00, 8, 0, 0x80D1E3, 0x80D1E3, 0x80D1E3, 1.032,  90.00, 3.868, 0.185, 0.300);
        setE(19, "K",  39.098, 2.03, 2.75, 0.82, 1, 1, 0x8F40D4, 0x8F40D4, 0x8F40D4, 1.953, 180.00, 3.812, 0.035, 1.165);
        setE(20, "Ca", 40.078, 1.76, 2.31, 1.00, 2, 6, 0x3DFF00, 0x3DFF00, 0x3DFF00, 1.761,  90.00, 3.399, 0.238, 2.141);
        setE(21, "Sc", 44.956, 1.70, 2.15, 1.36, 3, 6, 0xE6E6E6, 0xE6E6E6, 0xE6E6E6, 1.513, 109.47, 3.295, 0.019, 2.592);
        setE(22, "Ti", 47.867, 1.60, 2.11, 1.54, 4, 6, 0xBFC2C7, 0xBFC2C7, 0xBFC2C7, 1.412,  90.00, 3.175, 0.017, 2.659);
        setE(23, "V",  50.942, 1.53, 2.07, 1.63, 5, 6, 0xA6A6AB, 0xA6A6AB, 0xA6A6AB, 1.402,  90.00, 3.144, 0.016, 2.679);
        setE(24, "Cr", 51.996, 1.39, 2.06, 1.66, 6, 6, 0x8A99C7, 0x8A99C7, 0x8A99C7, 1.345,  90.00, 3.023, 0.015, 2.463);
        setE(25, "Mn", 54.938, 1.39, 2.05, 1.55, 7, 6, 0x9C7AC7, 0x9C7AC7, 0x9C7AC7, 1.382,  90.00, 2.961, 0.013, 2.430);
        setE(26, "Fe", 55.845, 1.32, 2.04, 1.83, 8, 6, 0xE06633, 0xE06633, 0xE06633, 1.335,  90.00, 2.912, 0.013, 2.430);
        setE(27, "Co", 58.933, 1.26, 2.00, 1.88, 9, 6, 0xF090A0, 0xF090A0, 0xF090A0, 1.241,  90.00, 2.872, 0.014, 2.430);
        setE(28, "Ni", 58.693, 1.24, 1.63, 1.91, 10, 6, 0x50D050, 0x50D050, 0x50D050, 1.164, 90.00, 2.834, 0.015, 2.430);
        setE(29, "Cu", 63.546, 1.32, 1.40, 1.90, 11, 6, 0xC88033, 0xC88033, 0xC88033, 1.302, 109.47, 3.495, 0.005, 1.756);
        setE(30, "Zn", 65.380, 1.22, 1.39, 1.65, 12, 6, 0x7D80B0, 0x7D80B0, 0x7D80B0, 1.193, 109.47, 2.763, 0.124, 1.308);
        setE(31, "Ga", 69.723, 1.22, 1.87, 1.81, 3, 6, 0xC28F8F, 0xC28F8F, 0xC28F8F, 1.260, 109.47, 4.383, 0.415, 1.821);
        setE(32, "Ge", 72.640, 1.20, 2.11, 2.01, 4, 6, 0x668F8F, 0x668F8F, 0x668F8F, 1.197, 109.47, 4.280, 0.379, 2.789);
        setE(33, "As", 74.922, 1.19, 1.85, 2.18, 5, 5, 0xBD80E3, 0xBD80E3, 0xBD80E3, 1.211,  92.10, 4.230, 0.309, 2.864);
        setE(34, "Se", 78.960, 1.20, 1.90, 2.55, 6, 6, 0xFFA100, 0xFFA100, 0xFFA100, 1.190,  90.60, 4.205, 0.291, 2.764);
        setE(35, "Br", 79.904, 1.20, 1.85, 2.96, 7, 1, 0xA62929, 0xA62929, 0xA62929, 1.192, 180.00, 4.189, 0.251, 2.519);
        setE(36, "Kr", 83.798, 1.16, 2.02, 3.00, 8, 0, 0x5CB8D1, 0x5CB8D1, 0x5CB8D1, 1.147,  90.00, 4.141, 0.220, 0.452);

        static const char* const restSyms[83] = {
            "Rb","Sr","Y","Zr","Nb","Mo","Tc","Ru","Rh","Pd","Ag","Cd","In","Sn","Sb","Te","I","Xe",
            "Cs","Ba","La","Ce","Pr","Nd","Pm","Sm","Eu","Gd","Tb","Dy","Ho","Er","Tm","Yb","Lu",
            "Hf","Ta","W","Re","Os","Ir","Pt","Au","Hg","Tl","Pb","Bi","Po","At","Rn",
            "Fr","Ra","Ac","Th","Pa","U","Np","Pu","Am","Cm","Bk","Cf","Es","Fm","Md","No","Lr",
            "Rf","Db","Sg","Bh","Hs","Mt","Ds","Rg","Cn","Nh","Fl","Mc","Lv","Ts","Og","X"
        };
        // IUPAC 2021 standard atomic weights / longest-lived nuclide masses for Z = 37..118
        static const double restMasses[82] = {
            85.468,  87.62,   88.906,  91.224,  92.906,  95.95,   98.0,    101.07,  102.906, 106.42,  107.868, 112.414,
            114.818, 118.710, 121.760, 127.60,  126.904, 131.293, 132.905, 137.327, 138.905, 140.116, 140.908, 144.242,
            145.0,   150.36,  151.964, 157.25,  158.925, 162.500, 164.930, 167.259, 168.934, 173.045, 174.967, 178.486,
            180.948, 183.84,  186.207, 190.23,  192.217, 195.084, 196.967, 200.592, 204.38,  207.2,   208.980, 209.0,
            210.0,   222.0,   223.0,   226.0,   227.0,   232.038, 231.036, 238.029, 237.0,   244.0,   243.0,   247.0,
            247.0,   251.0,   252.0,   257.0,   258.0,   259.0,   266.0,   267.0,   268.0,   269.0,   270.0,   277.0,
            278.0,   281.0,   282.0,   285.0,   286.0,   289.0,   290.0,   293.0,   294.0,   294.0
        };
        for (int Z = 37; Z <= 118; ++Z) {
            const char* sym = restSyms[Z - 37];
            double mass = restMasses[Z - 37];
            double rCov = 1.45;
            double rVdw = 2.05;
            double en = 1.90;
            int valE = 4;
            if (Z == 37 || Z == 55 || Z == 87) valE = 1;
            else if (Z == 38 || Z == 56 || Z == 88) valE = 2;
            else if (Z >= 39 && Z <= 48) valE = Z - 36;        // Y(3)..Mo(6)..Cd(12)
            else if (Z >= 49 && Z <= 54) valE = Z - 46;        // In(3)..Xe(8)
            else if (Z >= 57 && Z <= 71) valE = 3;             // Lanthanoids
            else if (Z >= 72 && Z <= 80) valE = Z - 68;        // Hf(4)..W(6)..Hg(12)
            else if (Z >= 81 && Z <= 86) valE = Z - 78;        // Tl(3)..Rn(8)
            else if (Z >= 89 && Z <= 103) valE = 3;            // Actinoids
            else if (Z >= 104 && Z <= 112) valE = Z - 100;     // Rf(4)..Cn(12)
            else if (Z >= 113 && Z <= 118) valE = Z - 110;     // Nh(3)..Og(8)
            int maxV = 6;
            uint32_t col = 0x7090A8;
            double uffR = 1.38, uffTh = 90.0, uffX = 3.20, uffD = 0.05, uffZ = 2.20;
            if (Z == 37) { rCov = 2.20; rVdw = 3.03; en = 0.82; valE = 1; maxV = 1; col = 0x702EB0; uffR = 2.260; uffTh = 180.0; } // Rb
            else if (Z == 38) { rCov = 1.95; rVdw = 2.49; en = 0.95; valE = 2; maxV = 6; col = 0x00FF00; uffR = 2.052; } // Sr
            else if (Z == 44) { rCov = 1.46; col = 0x248F8F; uffR = 1.478; valE = 8; } // Ru
            else if (Z == 45) { rCov = 1.42; col = 0x0A7D8C; uffR = 1.332; valE = 9; } // Rh
            else if (Z == 46) { rCov = 1.39; col = 0x006985; uffR = 1.338; valE = 10; } // Pd
            else if (Z == 47) { rCov = 1.45; col = 0xC0C0C0; uffR = 1.386; valE = 11; } // Ag
            else if (Z == 48) { rCov = 1.44; col = 0xFFD98F; uffR = 1.403; valE = 12; uffTh = 109.47; } // Cd
            else if (Z == 49) { rCov = 1.42; rVdw = 1.93; en = 1.78; valE = 3; maxV = 6; col = 0xA67573; uffR = 1.459; uffTh = 109.47; } // In
            else if (Z == 50) { rCov = 1.39; rVdw = 2.17; en = 1.96; valE = 4; maxV = 6; col = 0x668080; uffR = 1.398; uffTh = 109.47; } // Sn
            else if (Z == 51) { rCov = 1.39; rVdw = 2.06; en = 2.05; valE = 5; maxV = 5; col = 0x9E63B5; uffR = 1.407; uffTh = 91.6; } // Sb
            else if (Z == 52) { rCov = 1.38; rVdw = 2.06; en = 2.10; valE = 6; maxV = 6; col = 0xD47A00; uffR = 1.386; uffTh = 90.25; } // Te
            else if (Z == 53) { rCov = 1.39; rVdw = 1.98; en = 2.66; valE = 7; maxV = 1; col = 0x940094;
                                uffR = 1.382; uffTh = 180.0; uffX = 4.50; uffD = 0.339; uffZ = 2.65; } // I
            else if (Z == 54) { rCov = 1.40; rVdw = 2.16; en = 2.60; valE = 8; maxV = 0; col = 0x429EB0; uffR = 1.267; } // Xe
            else if (Z == 55) { rCov = 2.44; rVdw = 3.43; en = 0.79; valE = 1; maxV = 1; col = 0x57178F; uffR = 2.570; uffTh = 180.0; } // Cs
            else if (Z == 56) { rCov = 2.15; rVdw = 2.68; en = 0.89; valE = 2; maxV = 6; col = 0x00C900; uffR = 2.277; } // Ba
            else if (Z == 77) { rCov = 1.41; col = 0x175487; uffR = 1.371; valE = 9; } // Ir
            else if (Z == 78) { rCov = 1.36; col = 0xD0D0E0; uffR = 1.364; valE = 10; } // Pt
            else if (Z == 79) { rCov = 1.36; col = 0xFFD123; uffR = 1.262; valE = 11; } // Au
            else if (Z == 80) { rCov = 1.32; col = 0xB8B8D0; uffR = 1.340; valE = 12; } // Hg
            else if (Z == 81) { rCov = 1.45; valE = 3; maxV = 3; col = 0xA6544D; uffR = 1.518; } // Tl
            else if (Z == 82) { rCov = 1.46; valE = 4; maxV = 4; col = 0x575961; uffR = 1.459; uffTh = 109.47; } // Pb
            else if (Z == 83) { rCov = 1.48; valE = 5; maxV = 5; col = 0x9E4FB5; uffR = 1.512; } // Bi
            else if (Z == 85) { rCov = 1.50; valE = 7; maxV = 1; col = 0x754F45; uffR = 1.545; uffTh = 180.0; } // At
            else if (Z == 86) { rCov = 1.50; valE = 8; maxV = 0; col = 0x428296; uffR = 1.42; } // Rn
            else if (Z == 92) { rCov = 1.96; col = 0x008FFF; uffR = 1.684; valE = 6; } // U
            setE(Z, sym, mass, rCov, rVdw, en, valE, maxV, col, col, col, uffR, uffTh, uffX, uffD, uffZ);
        }
        return t;
    }();
    return tbl;
}

} // namespace

const ElementInfo3D& elementInfo3D(int atomicNumber) {
    const auto& tbl = buildElementTable();
    if (atomicNumber < 0 || atomicNumber > 118) return tbl[6];
    return tbl[size_t(atomicNumber)];
}

int atomicNumberFromSymbol3D(std::string_view sym) {
    while (!sym.empty() && std::isspace(static_cast<unsigned char>(sym.front()))) sym.remove_prefix(1);
    while (!sym.empty() && std::isspace(static_cast<unsigned char>(sym.back()))) sym.remove_suffix(1);
    if (sym.empty()) return 0;

    // Accept numeric atomic number string directly ("6", "8", etc.)
    bool allDigits = true;
    for (char ch : sym) {
        if (!std::isdigit(static_cast<unsigned char>(ch))) { allDigits = false; break; }
    }
    if (allDigits) {
        int z = std::atoi(std::string(sym).c_str());
        return (z >= 1 && z <= 118) ? z : 0;
    }

    std::string norm;
    for (char ch : sym) {
        if (std::isalpha(static_cast<unsigned char>(ch))) norm.push_back(ch);
        else break;
    }
    if (norm.empty()) return 0;
    norm[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(norm[0])));
    for (size_t i = 1; i < norm.size(); ++i) {
        norm[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(norm[i])));
    }
    if (norm == "D" || norm == "T") return 1;
    if (norm == "Bq" || norm == "X" || norm == "Xx") return 0;

    const auto& tbl = buildElementTable();
    for (int z = 1; z <= 118; ++z) {
        if (norm == tbl[size_t(z)].symbol) return z;
    }
    return 0;
}

std::vector<IsotopeOption3D> commonIsotopesForElement3D(int z) {
    switch (z) {
        case 1:  return {{1, 1.00782503223, "1H"}, {2, 2.01410177812, "2H (D)"}, {3, 3.01604928199, "3H (T)"}};
        case 6:  return {{12, 12.0000000000, "12C"}, {13, 13.00335483507, "13C"}, {14, 14.0032419884, "14C"}};
        case 7:  return {{14, 14.00307400443, "14N"}, {15, 15.00010889888, "15N"}};
        case 8:  return {{16, 15.99491461957, "16O"}, {17, 16.99913175650, "17O"}, {18, 17.99915961286, "18O"}};
        case 9:  return {{19, 18.99840316273, "19F"}};
        case 14: return {{28, 27.97692653465, "28Si"}, {29, 28.97649466490, "29Si"}, {30, 29.973770136, "30Si"}};
        case 15: return {{31, 30.97376199842, "31P"}};
        case 16: return {{32, 31.9720711744, "32S"}, {33, 32.9714589098, "33S"}, {34, 33.967867004, "34S"}};
        case 17: return {{35, 34.968852682, "35Cl"}, {37, 36.965902602, "37Cl"}};
        case 35: return {{79, 78.9183376, "79Br"}, {81, 80.9162897, "81Br"}};
        case 53: return {{127, 126.9044719, "127I"}};
        default: {
            int approxA = std::max(1, int(std::round(elementInfo3D(z).atomicMass)));
            return {{approxA, elementInfo3D(z).atomicMass, "Natural"}};
        }
    }
}

double exactIsotopeMass3D(int atomicNumber, int isotopeMassNumber) {
    if (isotopeMassNumber <= 0) return elementInfo3D(atomicNumber).atomicMass;
    for (const auto& opt : commonIsotopesForElement3D(atomicNumber)) {
        if (opt.massNumber == isotopeMassNumber) return opt.exactMassAmu;
    }
    return double(isotopeMassNumber);
}

bool isTransitionOrInnerMetal3D(int z) {
    return (z >= 21 && z <= 30) || (z >= 39 && z <= 48) ||
           (z >= 57 && z <= 80) || (z >= 89 && z <= 112);
}

int expectedImplicitHydrogenTarget3D(int z, int formalCharge, double covalentBondOrderSum, bool hasAromatic) {
    if (z <= 0) return 0;
    if (z == 1) {
        if (formalCharge != 0) return 0;
        return (covalentBondOrderSum < 0.5) ? 1 : 0;
    }
    // Exclude transition/inner metals, s-block alkali/alkaline-earth metals, and noble gases
    if (isTransitionOrInnerMetal3D(z)) return 0;
    if (z == 2 || z == 10 || z == 18 || z == 36 || z == 54 || z == 86 || z == 118) return 0;
    if (z == 3 || z == 4 || z == 11 || z == 12 || z == 19 || z == 20 ||
        z == 37 || z == 38 || z == 55 || z == 56 || z == 87 || z == 88) {
        return 0;
    }

    int targetVal = 0;
    switch (z) {
        case 5: // Boron (BH4- = 4; neutral BH3 = 3)
            targetVal = (formalCharge < 0) ? (3 - formalCharge) : std::max(0, 3 - formalCharge);
            break;
        case 13: case 31: case 49: case 81: // Heavy Group 13 metals (Al3+, Ga3+, In3+, Tl+ ions carry 0 implicit H)
            targetVal = (formalCharge == 0) ? 3 : 0;
            break;
        case 6: case 14: case 32: // Group 14 nonmetals/metalloids (CH3+, SiH3+, GeH3+ = 3)
            targetVal = std::max(0, 4 - std::abs(formalCharge));
            break;
        case 50: case 82: // Heavy Group 14 metals (Sn2+, Pb2+ ions carry 0 implicit H)
            targetVal = (formalCharge == 0) ? 4 : 0;
            break;
        case 7: case 15: case 33: // Group 15 pnictogens (NH4+, PH4+, AsH4+ = 4; R2N- = 2)
            if (formalCharge > 0) {
                targetVal = 3 + formalCharge;
            } else if (formalCharge < 0) {
                targetVal = std::max(0, 3 + formalCharge);
            } else {
                targetVal = (!hasAromatic && z >= 15 && covalentBondOrderSum > 3.1) ? 5 : 3;
            }
            break;
        case 51: case 83: // Heavy Group 15 (Sb, Bi3+ ions carry 0 implicit H when charged)
            targetVal = (formalCharge == 0) ? ((!hasAromatic && covalentBondOrderSum > 3.1) ? 5 : 3) : 0;
            break;
        case 8: case 16: case 34: case 52: // Group 16 chalcogens (O, S, Se, Te)
            if (formalCharge > 0) {
                targetVal = 2 + formalCharge;
            } else if (formalCharge < 0) {
                targetVal = std::max(0, 2 + formalCharge);
            } else if (hasAromatic) {
                // Aromatic furan O / thiophene S / selenophene Se is divalent (two aromatic bonds => 0 implicit H!)
                return 0;
            } else if (z >= 16 && covalentBondOrderSum > 4.1) {
                targetVal = 6;
            } else if (z >= 16 && covalentBondOrderSum > 2.1) {
                targetVal = 4;
            } else {
                targetVal = 2;
            }
            break;
        case 84: // Polonium
            targetVal = (formalCharge == 0) ? 2 : 0;
            break;
        case 9: case 17: case 35: case 53: case 85: // Group 17 (F, Cl, Br, I, At)
            if (formalCharge < 0) {
                return 0; // Halide anions (F-, Cl-, Br-, I-) carry 0 implicit H
            } else if (formalCharge > 0) {
                targetVal = 1 + formalCharge; // Halonium ions (R2Br+, R2I+)
            } else {
                targetVal = (covalentBondOrderSum > 1.05) ? 0 : 1;
            }
            break;
        default:
            return 0;
    }

    int needed = static_cast<int>(std::floor(static_cast<double>(targetVal) - covalentBondOrderSum + 0.05));
    return std::max(0, needed);
}

bool parseDoubleC(std::string_view token, double& outVal) {
    while (!token.empty() && std::isspace(static_cast<unsigned char>(token.front()))) token.remove_prefix(1);
    while (!token.empty() && std::isspace(static_cast<unsigned char>(token.back()))) token.remove_suffix(1);
    if (token.empty() || token.size() >= 120) return false;

    char buf[128];
    for (size_t i = 0; i < token.size(); ++i) {
        char c = token[i];
        if (c == 'D' || c == 'd') c = 'E';
        buf[i] = c;
    }
    buf[token.size()] = '\0';

#if defined(__APPLE__) || defined(__linux__)
    static const locale_t kCLocale = newlocale(LC_NUMERIC_MASK, "C", nullptr);
    char* endPtr = nullptr;
    errno = 0;
    double v = strtod_l(buf, &endPtr, kCLocale);
    if (endPtr != buf + token.size() || errno == ERANGE || !std::isfinite(v)) return false;
    outVal = v;
    return true;
#elif defined(_WIN32)
    static const _locale_t kCLocale = _create_locale(LC_NUMERIC, "C");
    char* endPtr = nullptr;
    errno = 0;
    double v = _strtod_l(buf, &endPtr, kCLocale);
    if (endPtr != buf + token.size() || errno == ERANGE || !std::isfinite(v)) return false;
    outVal = v;
    return true;
#else
    std::istringstream iss(std::string(buf, token.size()));
    iss.imbue(std::locale::classic());
    double v = 0.0;
    iss >> v;
    if (!iss || !iss.eof() || !std::isfinite(v)) return false;
    outVal = v;
    return true;
#endif
}

void Mol3DDocument::clear() {
    atoms.clear();
    bonds.clear();
    tetrahedralConstraints.clear();
    alkeneConstraints.clear();
    hapticGroups.clear();
    normalModes.clear();
    trajectory.clear();
    reactionPathKind = ReactionPathKind::None;
    reactionCoordUnitLabel.clear();
    reactionPath.clear();
    electronicTransitions.clear();
    cartesianHessian = {};
    netCharge = 0;
    spinMultiplicity = 1;
    fragmentChargeMult.clear();
    energyHartree = 0.0;
    hasEnergy = false;
    dipoleDebye = {};
    hasDipole = false;
    energyMethodLabel.clear();
    partialChargeScheme.clear();
    ++geometryRevision;
}

int Mol3DDocument::addAtom(int atomicNumber, const Vec3d& posAng, int formalCharge, int isotope, uint32_t srcId) {
    Atom3D a;
    a.id = nextEntityId++;
    a.sourceAtomId = srcId;
    a.atomicNumber = std::clamp(atomicNumber, 0, 118);
    a.formalCharge = formalCharge;
    a.isotope = isotope;
    a.pos = posAng;
    atoms.push_back(std::move(a));
    ++geometryRevision;
    return static_cast<int>(atoms.size()) - 1;
}

bool Mol3DDocument::removeAtomAndRemap(int atomIdx) {
    if (atomIdx < 0 || size_t(atomIdx) >= atoms.size()) return false;
    auto remapIdx = [&](int idx) -> int {
        if (idx == atomIdx) return -1;
        return (idx > atomIdx) ? (idx - 1) : idx;
    };

    atoms.erase(atoms.begin() + atomIdx);

    std::vector<Bond3D> keptBonds;
    keptBonds.reserve(bonds.size());
    for (auto b : bonds) {
        b.atomA = remapIdx(b.atomA);
        b.atomB = remapIdx(b.atomB);
        if (b.atomA >= 0 && b.atomB >= 0) keptBonds.push_back(b);
    }
    bonds = std::move(keptBonds);

    std::vector<TetrahedralStereoConstraint3D> keptTet;
    for (auto tc : tetrahedralConstraints) {
        tc.centerAtom = remapIdx(tc.centerAtom);
        bool ok = (tc.centerAtom >= 0);
        for (int& l : tc.ligands) {
            l = remapIdx(l);
            if (l < 0) ok = false;
        }
        if (ok) keptTet.push_back(tc);
    }
    tetrahedralConstraints = std::move(keptTet);

    std::vector<AlkeneStereoConstraint3D> keptAlk;
    for (auto ac : alkeneConstraints) {
        ac.atomB = remapIdx(ac.atomB);
        ac.atomC = remapIdx(ac.atomC);
        ac.refA = remapIdx(ac.refA);
        ac.refD = remapIdx(ac.refD);
        if (ac.atomB >= 0 && ac.atomC >= 0 && ac.refA >= 0 && ac.refD >= 0) keptAlk.push_back(ac);
    }
    alkeneConstraints = std::move(keptAlk);

    std::vector<HapticCoordination3D> keptHap;
    for (auto hg : hapticGroups) {
        hg.metalAtom = remapIdx(hg.metalAtom);
        if (hg.metalAtom < 0) continue;
        std::vector<int> nl;
        for (int l : hg.ligandAtoms) {
            int rl = remapIdx(l);
            if (rl >= 0) nl.push_back(rl);
        }
        if (!nl.empty()) {
            hg.ligandAtoms = std::move(nl);
            keptHap.push_back(std::move(hg));
        }
    }
    hapticGroups = std::move(keptHap);

    // Changing atom count invalidates old fixed-dimension Hessian / normal modes / trajectory frames cleanly
    normalModes.clear();
    trajectory.clear();
    reactionPath.clear();
    cartesianHessian = {};
    ++geometryRevision;
    return true;
}

int Mol3DDocument::findBondIndex(int idxA, int idxB) const {
    for (size_t i = 0; i < bonds.size(); ++i) {
        if ((bonds[i].atomA == idxA && bonds[i].atomB == idxB) ||
            (bonds[i].atomA == idxB && bonds[i].atomB == idxA)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

int Mol3DDocument::addBond(int idxA, int idxB, double order, bool aromatic, bool coordination) {
    if (idxA < 0 || idxB < 0 || idxA == idxB ||
        size_t(idxA) >= atoms.size() || size_t(idxB) >= atoms.size()) {
        return -1;
    }
    int existing = findBondIndex(idxA, idxB);
    if (existing >= 0) {
        bonds[size_t(existing)].order = order;
        bonds[size_t(existing)].isAromatic = aromatic;
        bonds[size_t(existing)].isCoordination = coordination;
        ++geometryRevision;
        return existing;
    }
    Bond3D b;
    b.id = nextEntityId++;
    b.atomA = idxA;
    b.atomB = idxB;
    b.order = order;
    b.isAromatic = aromatic;
    b.isCoordination = coordination;
    bonds.push_back(b);
    ++geometryRevision;
    return static_cast<int>(bonds.size()) - 1;
}

std::vector<int> Mol3DDocument::neighborsOf(int atomIdx, bool includeCoordination) const {
    std::vector<int> out;
    for (const auto& b : bonds) {
        if (!includeCoordination && (b.isCoordination || b.order <= 0.25)) continue;
        if (b.atomA == atomIdx) out.push_back(b.atomB);
        else if (b.atomB == atomIdx) out.push_back(b.atomA);
    }
    return out;
}

void Mol3DDocument::perceiveBondsFromDistances(double toleranceScale) {
    bonds.clear();
    const int n = static_cast<int>(atoms.size());
    for (int i = 0; i < n; ++i) {
        if (atoms[size_t(i)].atomicNumber <= 0 || atoms[size_t(i)].isGhost) continue;
        const auto& ei = elementInfo3D(atoms[size_t(i)].atomicNumber);
        for (int j = i + 1; j < n; ++j) {
            if (atoms[size_t(j)].atomicNumber <= 0 || atoms[size_t(j)].isGhost) continue;
            // H-H only bonds in molecular H2 (<= 0.92 Angstrom)
            if (atoms[size_t(i)].atomicNumber == 1 && atoms[size_t(j)].atomicNumber == 1) {
                double d = (atoms[size_t(i)].pos - atoms[size_t(j)].pos).norm();
                if (d > 0.35 && d <= 0.92) addBond(i, j, 1.0);
                continue;
            }
            const auto& ej = elementInfo3D(atoms[size_t(j)].atomicNumber);
            double rSum = ei.covalentRadiusAng + ej.covalentRadiusAng;
            double d = (atoms[size_t(i)].pos - atoms[size_t(j)].pos).norm();
            if (d <= 0.30 || d > rSum * toleranceScale + 0.08) continue;

            // Estimate bond order for common organic second-row pairs (C, N, O, S)
            double bo = 1.0;
            bool arom = false;
            int zi = atoms[size_t(i)].atomicNumber;
            int zj = atoms[size_t(j)].atomicNumber;
            if (zi >= 6 && zi <= 8 && zj >= 6 && zj <= 8) {
                double ratio = d / rSum;
                if (ratio < 0.81) bo = 3.0;
                else if (ratio < 0.905) bo = 2.0;
                else if (ratio < 0.945 && zi == 6 && zj <= 7) { bo = 1.5; arom = true; }
            }
            bool coord = isTransitionOrInnerMetal3D(zi) || isTransitionOrInnerMetal3D(zj);
            addBond(i, j, bo, arom, coord);
        }
    }
}

Vec3d Mol3DDocument::centroid(bool massWeighted) const {
    if (atoms.empty()) return {};
    Vec3d acc{};
    double wSum = 0.0;
    for (const auto& a : atoms) {
        if (massWeighted && a.isGhost) continue;
        double w = massWeighted ? std::max(1.0, a.effectiveMassAmu()) : 1.0;
        acc += a.pos * w;
        wSum += w;
    }
    return (wSum > 0.0) ? (acc / wSum) : Vec3d{};
}

Vec3d Mol3DDocument::centerOfNuclearCharge() const {
    if (atoms.empty()) return {};
    Vec3d acc{};
    double zSum = 0.0;
    for (const auto& a : atoms) {
        if (a.atomicNumber <= 0 || a.isGhost) continue;
        double z = double(a.atomicNumber);
        acc += a.pos * z;
        zSum += z;
    }
    return (zSum > 0.0) ? (acc / zSum) : centroid(false);
}

void Mol3DDocument::applyRigidRotationToDocument(const Mat3d& properRot, const Vec3d& pivot) {
    for (auto& a : atoms) {
        a.pos = pivot + properRot * (a.pos - pivot);
    }
    if (hasDipole) {
        dipoleDebye = properRot * dipoleDebye;
    }
    for (auto& nm : normalModes) {
        for (auto& d : nm.displacements) d = properRot * d;
    }
    ++geometryRevision;
}

double Mol3DDocument::boundingRadius(const Vec3d& center) const {
    double rMax = 2.0;
    for (const auto& a : atoms) {
        double d = (a.pos - center).norm() + elementInfo3D(a.atomicNumber).vdwRadiusAng;
        rMax = std::max(rMax, d);
    }
    return rMax;
}

std::vector<std::vector<int>> Mol3DDocument::connectedComponents() const {
    const int n = static_cast<int>(atoms.size());
    std::vector<uint8_t> vis(size_t(n), 0);
    std::vector<std::vector<int>> comps;
    for (int i = 0; i < n; ++i) {
        if (vis[size_t(i)]) continue;
        std::vector<int> comp;
        std::queue<int> q;
        q.push(i);
        vis[size_t(i)] = 1;
        while (!q.empty()) {
            int u = q.front();
            q.pop();
            comp.push_back(u);
            for (int nb : neighborsOf(u, true)) {
                if (!vis[size_t(nb)]) {
                    vis[size_t(nb)] = 1;
                    q.push(nb);
                }
            }
        }
        comps.push_back(std::move(comp));
    }
    return comps;
}

double Mol3DDocument::bondLength(int a, int b) const {
    if (a < 0 || b < 0 || size_t(a) >= atoms.size() || size_t(b) >= atoms.size()) return 0.0;
    return (atoms[size_t(a)].pos - atoms[size_t(b)].pos).norm();
}

double Mol3DDocument::bondAngleRad(int a, int b, int c) const {
    if (a < 0 || b < 0 || c < 0 ||
        size_t(a) >= atoms.size() || size_t(b) >= atoms.size() || size_t(c) >= atoms.size()) return 0.0;
    Vec3d u = (atoms[size_t(a)].pos - atoms[size_t(b)].pos).normalized();
    Vec3d v = (atoms[size_t(c)].pos - atoms[size_t(b)].pos).normalized();
    return std::acos(std::clamp(u.dot(v), -1.0, 1.0));
}

double Mol3DDocument::dihedralAngleRad(int a, int b, int c, int d) const {
    if (a < 0 || b < 0 || c < 0 || d < 0 ||
        size_t(a) >= atoms.size() || size_t(b) >= atoms.size() ||
        size_t(c) >= atoms.size() || size_t(d) >= atoms.size()) return 0.0;
    Vec3d b0 = atoms[size_t(a)].pos - atoms[size_t(b)].pos; // b -> a
    Vec3d b1 = atoms[size_t(c)].pos - atoms[size_t(b)].pos; // b -> c
    Vec3d b2 = atoms[size_t(d)].pos - atoms[size_t(c)].pos; // c -> d
    Vec3d b1u = b1.normalized();
    Vec3d v = b0 - b1u * b0.dot(b1u);
    Vec3d w = b2 - b1u * b2.dot(b1u);
    if (v.normSq() < 1e-16 || w.normSq() < 1e-16) return 0.0;
    double x = v.dot(w);
    double y = (b1u.cross(v)).dot(w);
    // IUPAC torsion convention: 0 = cis (synperiplanar), +/-pi = trans (antiperiplanar)
    return std::atan2(y, x);
}

double Mol3DDocument::signedTetrahedralVolume6(int l0, int l1, int l2, int l3) const {
    if (l0 < 0 || l1 < 0 || l2 < 0 || l3 < 0 ||
        size_t(l0) >= atoms.size() || size_t(l1) >= atoms.size() ||
        size_t(l2) >= atoms.size() || size_t(l3) >= atoms.size()) return 0.0;
    const Vec3d& r3 = atoms[size_t(l3)].pos;
    Vec3d d0 = atoms[size_t(l0)].pos - r3;
    Vec3d d1 = atoms[size_t(l1)].pos - r3;
    Vec3d d2 = atoms[size_t(l2)].pos - r3;
    return d0.dot(d1.cross(d2));
}

bool Mol3DDocument::verifyStereoConstraints(std::string* outFailureReport) const {
    std::ostringstream err;
    bool ok = true;
    for (const auto& tc : tetrahedralConstraints) {
        if (tc.targetSign == 0) continue;
        double v6 = signedTetrahedralVolume6(tc.ligands[0], tc.ligands[1], tc.ligands[2], tc.ligands[3]);
        if (double(tc.targetSign) * v6 <= 0.08) {
            ok = false;
            err << "Tetrahedral stereocenter atom #" << (tc.centerAtom + 1)
                << " violated signed volume (V6=" << v6 << ", expected sign=" << tc.targetSign << "); ";
        }
    }
    for (const auto& ac : alkeneConstraints) {
        if (ac.targetSign == 0) continue;
        if (ac.atomB < 0 || ac.atomC < 0 || ac.refA < 0 || ac.refD < 0) continue;
        Vec3d u = (atoms[size_t(ac.atomC)].pos - atoms[size_t(ac.atomB)].pos).normalized();
        Vec3d vA = atoms[size_t(ac.refA)].pos - atoms[size_t(ac.atomB)].pos;
        Vec3d vD = atoms[size_t(ac.refD)].pos - atoms[size_t(ac.atomC)].pos;
        Vec3d pA = vA - u * vA.dot(u);
        Vec3d pD = vD - u * vD.dot(u);
        double align = pA.normalized().dot(pD.normalized());
        if (double(ac.targetSign) * align <= 0.25) {
            ok = false;
            err << "Alkene E/Z constraint on bond (" << (ac.atomB + 1) << "=" << (ac.atomC + 1)
                << ") violated (cos=" << align << ", expected sign=" << ac.targetSign << "); ";
        }
    }
    if (outFailureReport) *outFailureReport = err.str();
    return ok;
}

int Mol3DDocument::totalElectrons() const {
    int zSum = 0;
    for (const auto& a : atoms) {
        if (a.atomicNumber > 0 && !a.isGhost) zSum += a.atomicNumber;
    }
    return zSum - netCharge;
}

SpinValidationResult Mol3DDocument::validateChargeAndSpin() const {
    SpinValidationResult r;
    r.totalElectrons = totalElectrons();
    if (r.totalElectrons < 0) {
        r.valid = false;
        r.diagnostic = "Total electron count cannot be negative.";
        return r;
    }
    if (spinMultiplicity < 1) {
        r.valid = false;
        r.diagnostic = "Spin multiplicity (2S+1) must be >= 1.";
        return r;
    }
    int unpaired = spinMultiplicity - 1;
    if ((r.totalElectrons + unpaired) % 2 != 0) {
        r.valid = false;
        r.diagnostic = "Charge and spin multiplicity parity mismatch for total electron count.";
        return r;
    }
    r.alphaElectrons = (r.totalElectrons + unpaired) / 2;
    r.betaElectrons = (r.totalElectrons - unpaired) / 2;
    if (r.alphaElectrons < 0 || r.betaElectrons < 0) {
        r.valid = false;
        r.diagnostic = "Spin multiplicity exceeds total available electrons (negative beta electron count).";
        return r;
    }
    r.valid = true;
    return r;
}

std::string Mol3DDocument::molecularFormula() const {
    std::map<std::string, int> counts;
    for (const auto& a : atoms) {
        if (a.atomicNumber <= 0 || a.isGhost) continue;
        counts[elementInfo3D(a.atomicNumber).symbol]++;
    }
    if (counts.empty()) return {};
    std::ostringstream oss;
    auto emitSym = [&](const std::string& s) {
        auto it = counts.find(s);
        if (it != counts.end()) {
            oss << it->first;
            if (it->second > 1) oss << it->second;
            counts.erase(it);
        }
    };
    if (counts.count("C")) {
        emitSym("C");
        emitSym("H");
    }
    for (const auto& kv : counts) {
        oss << kv.first;
        if (kv.second > 1) oss << kv.second;
    }
    if (netCharge != 0) {
        oss << (netCharge > 0 ? "+" : "-");
        if (std::abs(netCharge) > 1) oss << std::abs(netCharge);
    }
    return oss.str();
}

double Mol3DDocument::molecularWeight() const {
    double mw = 0.0;
    for (const auto& a : atoms) {
        if (a.atomicNumber > 0 && !a.isGhost) mw += a.effectiveMassAmu();
    }
    return mw;
}

std::vector<Vec3d> Mol3DDocument::snapshotPositions() const {
    std::vector<Vec3d> out;
    out.reserve(atoms.size());
    for (const auto& a : atoms) out.push_back(a.pos);
    return out;
}

void Mol3DDocument::applyPositions(const std::vector<Vec3d>& pos) {
    const size_t n = std::min(atoms.size(), pos.size());
    for (size_t i = 0; i < n; ++i) atoms[i].pos = pos[i];
    ++geometryRevision;
}

} // namespace xdc::mol3d
