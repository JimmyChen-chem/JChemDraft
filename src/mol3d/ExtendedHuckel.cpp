// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ExtendedHuckel.hpp"
#include "QmIo.hpp"
#include "WavefunctionPlugins.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QProcessEnvironment>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <algorithm>
#include <cmath>
#include <sstream>

namespace xdc::mol3d {

namespace {

// General dense symmetric NxN Jacobi eigensolver: A = V * diag(evals) * V^T (sorted ascending!)
void solveDenseSymmetricEigen(int n, const std::vector<double>& symA,
                              std::vector<double>& outEvals,
                              std::vector<double>& outEvecsColMajor) {
    std::vector<double> A = symA;
    std::vector<double> V(size_t(n * n), 0.0);
    for (int i = 0; i < n; ++i) V[size_t(i * n + i)] = 1.0; // V[row * n + col]

    const int maxSweeps = 70;
    for (int sweep = 0; sweep < maxSweeps; ++sweep) {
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

    std::vector<int> idx(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) idx[size_t(i)] = i;
    std::sort(idx.begin(), idx.end(), [&](int a, int b) {
        return A[size_t(a * n + a)] < A[size_t(b * n + b)];
    });

    outEvals.resize(size_t(n));
    outEvecsColMajor.assign(size_t(n * n), 0.0);
    for (int col = 0; col < n; ++col) {
        int srcCol = idx[size_t(col)];
        outEvals[size_t(col)] = A[size_t(srcCol * n + srcCol)];
        for (int row = 0; row < n; ++row) {
            outEvecsColMajor[size_t(col * n + row)] = V[size_t(row * n + srcCol)];
        }
    }
}

struct ValenceElementSto3G {
    int valenceElectrons = 4;
    int principalN = 2;
    bool hasP = true;
    bool hasD = false;
    double zetaS = 1.625;
    double zetaP = 1.625;
    double zetaD = 2.000;
    double vsipSEv = -21.4; // Hoffmann Extended Huckel VSIPs (eV)
    double vsipPEv = -11.4;
    double vsipDEv = -12.6;
};

ValenceElementSto3G ehtParamsForZ(int z) {
    switch (z) {
        case 1:  return {1, 1, false, false, 1.240, 1.240, 1.0, -13.60, -13.60, -13.60};
        case 2:  return {2, 1, false, false, 1.688, 1.688, 1.0, -24.60, -24.60, -24.60};
        case 3:  return {1, 2, true,  false, 0.650, 0.650, 1.0,  -5.40,  -3.50,  -3.50};
        case 4:  return {2, 2, true,  false, 0.975, 0.975, 1.0,  -9.30,  -6.00,  -6.00};
        case 5:  return {3, 2, true,  false, 1.300, 1.300, 1.0, -15.20,  -8.50,  -8.50};
        case 6:  return {4, 2, true,  false, 1.625, 1.625, 1.0, -21.40, -11.40, -11.40};
        case 7:  return {5, 2, true,  false, 1.950, 1.950, 1.0, -26.00, -13.40, -13.40};
        case 8:  return {6, 2, true,  false, 2.275, 2.275, 1.0, -32.30, -14.80, -14.80};
        case 9:  return {7, 2, true,  false, 2.600, 2.600, 1.0, -40.00, -18.10, -18.10};
        case 14: return {4, 3, true,  false, 1.383, 1.383, 1.0, -17.30,  -9.20,  -9.20};
        case 15: return {5, 3, true,  false, 1.600, 1.600, 1.0, -18.60, -14.00, -14.00};
        case 16: return {6, 3, true,  false, 1.817, 1.817, 1.0, -20.00, -11.00, -11.00};
        case 17: return {7, 3, true,  false, 2.033, 2.033, 1.0, -26.30, -14.20, -14.20};
        case 35: return {7, 4, true,  false, 2.200, 2.200, 1.0, -23.80, -13.10, -13.10};
        case 53: return {7, 5, true,  false, 2.100, 2.100, 1.0, -20.60, -10.50, -10.50};
        default: {
            const auto& ei = elementInfo3D(z);
            double en = std::max(0.9, ei.paulingEN);
            bool isTM = isTransitionOrInnerMetal3D(z);
            int valE = isTM ? std::clamp(ei.valenceElectrons, 1, 12) : std::clamp(ei.valenceElectrons, 1, 8);
            int nPrinc = (z <= 10) ? 2 : ((z <= 18) ? 3 : 4);
            return {valE, nPrinc, (z > 2), isTM,
                    std::clamp(0.75 * en, 0.75, 2.60), std::clamp(0.75 * en, 0.75, 2.60), 2.35,
                    -7.5 * en - 2.0, -4.4 * en - 0.5, -11.2 - 0.8 * en};
        }
    }
}

// Hehre, Stewart, Pople (J. Chem. Phys. 1969, 51, 2657) STO-3G primitive tables for zeta = 1.0
// Scaled by zeta^2 for arbitrary Slater exponent zeta!
void buildSto3GShell(int atomIdx, const Vec3d& centerBohr, int principalN, int L, double zeta,
                     int firstBasis, CanonicalShell& outShell) {
    outShell = {};
    outShell.atomIndex = atomIdx;
    outShell.angularMomentum = L;
    outShell.isPureSpherical = false;
    outShell.centerBohr = centerBohr;
    outShell.firstBasisIndex = firstBasis;
    outShell.basisCount = BasisConventions::cartesianComponentCount(L);

    double z2 = zeta * zeta;
    std::array<double, 3> alpha1{};
    std::array<double, 3> coeff{};
    if (principalN == 1) {
        alpha1 = {0.109818, 0.405771, 2.227660};
        coeff  = {0.444635, 0.535328, 0.154329};
    } else if (principalN == 2) {
        alpha1 = {0.0751386, 0.231031, 0.994203};
        if (L == 0) coeff = {0.700115, 0.399513, -0.0999672};
        else        coeff = {0.391957, 0.607684,  0.155916};
    } else {
        alpha1 = {0.0528188, 0.134715, 0.482854};
        if (L == 0) coeff = {0.794189, 0.273842, -0.145020};
        else        coeff = {0.462001, 0.595167,  0.105876};
    }

    for (int k = 0; k < 3; ++k) {
        double ak = alpha1[size_t(k)] * z2;
        outShell.exponents.push_back(ak);
        outShell.radialCoeffs.push_back(coeff[size_t(k)] * BasisConventions::radialNormalizerKL(L, ak));
    }
    outShell.baseCutoffBohr = BasisConventions::computeShellCutoffBohr(L, outShell.exponents, outShell.radialCoeffs, 1.0, 1e-8);
}

} // namespace

EhtPreviewResult ExtendedHuckelSolver::computePreview(Mol3DDocument& doc) {
    EhtPreviewResult res;
    if (doc.atoms.empty()) {
        res.diagnostic = "Empty 3D structure.";
        return res;
    }

    WavefunctionData wfn;
    wfn.formatId = "eht_preview";
    wfn.producerProgram = "Built-in Extended Huckel Preview (EHT)";
    wfn.methodAndBasis = "EHT / STO-3G Valence Preview";
    wfn.isApproximatePreview = true;
    wfn.charge = doc.netCharge;
    wfn.multiplicity = std::max(1, doc.spinMultiplicity);

    std::vector<double> aoDiagH_eV;
    std::vector<int> aoToAtom;
    int totalValenceElectrons = -doc.netCharge;

    for (size_t i = 0; i < doc.atoms.size(); ++i) {
        int z = doc.atoms[i].atomicNumber;
        if (z <= 0 || doc.atoms[i].isGhost) continue;
        if ((z >= 58 && z <= 71) || z >= 89) {
            res.diagnostic = "内置扩展休克尔 (EHT) 定性预览暂不支持 f 区镧系/锕系元素 (Z=" + std::to_string(z) +
                             ")，请使用外部 GFN-xTB 或量化程序加载波函数。";
            return res;
        }
        Vec3d posBohr = doc.atoms[i].pos * kAngstromToBohr;
        int wfnAtomIdx = static_cast<int>(wfn.atomicNumbers.size());
        wfn.atomicNumbers.push_back(z);
        auto ep = ehtParamsForZ(z);
        wfn.effectiveNuclearCharges.push_back(double(ep.valenceElectrons));
        wfn.nuclearCoordsBohr.push_back(posBohr);
        totalValenceElectrons += ep.valenceElectrons;

        // Valence S shell
        CanonicalShell sShell;
        buildSto3GShell(wfnAtomIdx, posBohr, ep.principalN, 0, ep.zetaS, wfn.totalBasisFunctions, sShell);
        wfn.shells.push_back(sShell);
        wfn.totalBasisFunctions += 1;
        aoDiagH_eV.push_back(ep.vsipSEv);
        aoToAtom.push_back(int(i));

        // Valence P shell (if Z > 2)
        if (ep.hasP) {
            CanonicalShell pShell;
            buildSto3GShell(wfnAtomIdx, posBohr, ep.principalN, 1, ep.zetaP, wfn.totalBasisFunctions, pShell);
            wfn.shells.push_back(pShell);
            wfn.totalBasisFunctions += 3;
            for (int c = 0; c < 3; ++c) {
                aoDiagH_eV.push_back(ep.vsipPEv);
                aoToAtom.push_back(int(i));
            }
        }

        // Valence (n-1)D shell for transition metals (5 pure spherical d orbitals -> 9 total valence AOs!)
        if (ep.hasD) {
            CanonicalShell dShell;
            buildSto3GShell(wfnAtomIdx, posBohr, 3, 2, ep.zetaD, wfn.totalBasisFunctions, dShell);
            dShell.isPureSpherical = true;
            dShell.basisCount = 5;
            wfn.shells.push_back(dShell);
            wfn.totalBasisFunctions += 5;
            for (int c = 0; c < 5; ++c) {
                aoDiagH_eV.push_back(ep.vsipDEv);
                aoToAtom.push_back(int(i));
            }
        }
    }

    const int nB = wfn.totalBasisFunctions;
    if (nB <= 0 || totalValenceElectrons < 0) {
        res.diagnostic = "Invalid valence basis or electron count for EHT preview.";
        return res;
    }

    // 1. Exact STO-3G overlap matrix S (and normalize each contracted AO so S_ii == 1.000000000000!)
    std::vector<double> S = GaussianIntegrals::computeOverlapMatrix(wfn);
    for (auto& sh : wfn.shells) {
        double sii = S[size_t(sh.firstBasisIndex * nB + sh.firstBasisIndex)];
        if (sii > 1e-12 && std::abs(sii - 1.0) > 1e-10) {
            double invSqrt = 1.0 / std::sqrt(sii);
            for (double& rc : sh.radialCoeffs) rc *= invSqrt;
        }
    }
    S = GaussianIntegrals::computeOverlapMatrix(wfn);

    // 2. Generalized Wolfsberg-Helmholz Hamiltonian H_ij = 0.5 * K_WH * S_ij * (H_ii + H_jj) (K_WH = 1.75)
    constexpr double kWhFactor = 1.75;
    std::vector<double> H(size_t(nB * nB), 0.0);
    for (int i = 0; i < nB; ++i) {
        H[size_t(i * nB + i)] = aoDiagH_eV[size_t(i)];
        for (int j = i + 1; j < nB; ++j) {
            double hij = 0.5 * kWhFactor * S[size_t(i * nB + j)] * (aoDiagH_eV[size_t(i)] + aoDiagH_eV[size_t(j)]);
            H[size_t(i * nB + j)] = H[size_t(j * nB + i)] = hij;
        }
    }

    // 3. Thresholded Canonical Orthogonalization X = U_r * Lambda_r^(-1/2) (avoids near-linear-dependence blowup)
    std::vector<double> sEvals, sEvecsCol;
    solveDenseSymmetricEigen(nB, S, sEvals, sEvecsCol);
    double maxSEig = 0.0;
    for (double v : sEvals) maxSEig = std::max(maxSEig, v);
    const double linDepCutoff = std::max(1e-8, maxSEig * 1e-7);

    std::vector<double> Xcols; // Retained columns of X (each length nB)
    int nRetained = 0;
    for (int col = 0; col < nB; ++col) {
        if (sEvals[size_t(col)] <= linDepCutoff) continue;
        double invSqrt = 1.0 / std::sqrt(sEvals[size_t(col)]);
        for (int row = 0; row < nB; ++row) {
            Xcols.push_back(sEvecsCol[size_t(col * nB + row)] * invSqrt);
        }
        ++nRetained;
    }
    if (nRetained == 0) {
        res.diagnostic = "Overlap matrix S is singular.";
        return res;
    }

    // H_ortho = X^T * H * X (nRetained x nRetained)
    std::vector<double> HX(size_t(nB * nRetained), 0.0);
    for (int c = 0; c < nRetained; ++c) {
        for (int r = 0; r < nB; ++r) {
            double acc = 0.0;
            for (int k = 0; k < nB; ++k) acc += H[size_t(r * nB + k)] * Xcols[size_t(c * nB + k)];
            HX[size_t(c * nB + r)] = acc;
        }
    }
    std::vector<double> Hortho(size_t(nRetained * nRetained), 0.0);
    for (int r = 0; r < nRetained; ++r) {
        for (int c = r; c < nRetained; ++c) {
            double acc = 0.0;
            for (int k = 0; k < nB; ++k) acc += Xcols[size_t(r * nB + k)] * HX[size_t(c * nB + k)];
            Hortho[size_t(r * nRetained + c)] = Hortho[size_t(c * nRetained + r)] = acc;
        }
    }

    std::vector<double> moEnergiesEv, cPrimeCols;
    solveDenseSymmetricEigen(nRetained, Hortho, moEnergiesEv, cPrimeCols);

    // Back-transform C = X * C' and enforce exact electron conservation 0 <= nBeta <= nAlpha <= rank(S)!
    int unpaired = std::max(0, wfn.multiplicity - 1);
    if ((totalValenceElectrons + unpaired) % 2 != 0) {
        res.diagnostic = "Charge and spin multiplicity parity mismatch for EHT valence electron count.";
        return res;
    }
    int nAlpha = (totalValenceElectrons + unpaired) / 2;
    int nBeta  = (totalValenceElectrons - unpaired) / 2;
    if (nBeta < 0 || nAlpha < 0 || nAlpha > nRetained) {
        res.diagnostic = "Requested spin/electron population exceeds available EHT valence basis rank.";
        return res;
    }
    int doublyOcc = nBeta;
    int remSingly = nAlpha - nBeta;

    double eTotalEv = 0.0;
    std::vector<double> P(size_t(nB * nB), 0.0);

    for (int m = 0; m < nRetained; ++m) {
        MolecularOrbital mo;
        mo.index1Based = m + 1;
        mo.spin = SpinChannel::Alpha;
        mo.energyHartree = moEnergiesEv[size_t(m)] / kHartreeToEv;
        if (m < doublyOcc) mo.occupancy = 2.0;
        else if (m < doublyOcc + remSingly) mo.occupancy = 1.0;
        else mo.occupancy = 0.0;

        mo.coefficients.assign(size_t(nB), 0.0);
        for (int k = 0; k < nRetained; ++k) {
            double cpk = cPrimeCols[size_t(m * nRetained + k)];
            for (int mu = 0; mu < nB; ++mu) {
                mo.coefficients[size_t(mu)] += Xcols[size_t(k * nB + mu)] * cpk;
            }
        }
        if (mo.occupancy > 0.0) {
            eTotalEv += mo.occupancy * moEnergiesEv[size_t(m)];
            for (int mu = 0; mu < nB; ++mu)
                for (int nu = 0; nu < nB; ++nu)
                    P[size_t(mu * nB + nu)] += mo.occupancy * mo.coefficients[size_t(mu)] * mo.coefficients[size_t(nu)];
        }
        wfn.orbitals.push_back(std::move(mo));
    }

    // 4. Mulliken net atomic charges q_A = Z_val,A - sum_{mu in A} (P*S)_{mu,mu}
    //    and Mayer bond orders B_{AB} = sum_{mu in A} sum_{nu in B} (PS)_{mu,nu} (PS)_{nu,mu}
    std::vector<double> PS(size_t(nB * nB), 0.0);
    for (int i = 0; i < nB; ++i) {
        for (int j = 0; j < nB; ++j) {
            double acc = 0.0;
            for (int k = 0; k < nB; ++k) acc += P[size_t(i * nB + k)] * S[size_t(k * nB + j)];
            PS[size_t(i * nB + j)] = acc;
        }
    }

    res.mullikenCharges.assign(doc.atoms.size(), 0.0);
    for (size_t a = 0; a < doc.atoms.size(); ++a) {
        if (doc.atoms[a].atomicNumber > 0 && !doc.atoms[a].isGhost) {
            res.mullikenCharges[a] = double(ehtParamsForZ(doc.atoms[a].atomicNumber).valenceElectrons);
        }
    }
    for (int mu = 0; mu < nB; ++mu) {
        int aIdx = aoToAtom[size_t(mu)];
        res.mullikenCharges[size_t(aIdx)] -= PS[size_t(mu * nB + mu)];
    }
    wfn.totalEnergyHartree = eTotalEv / kHartreeToEv;
    wfn.hasTotalEnergy = true;
    wfn.quality = GaussianIntegrals::verifyWavefunctionOrthonormality(wfn);
    if (!wfn.quality.verified) {
        res.diagnostic = "EHT wavefunction failed electron conservation or orthonormality verification.";
        return res;
    }
    auto attachRep = WavefunctionAlignment::analyzeAttachment(doc, wfn);
    if (!WavefunctionAlignment::commitAttachment(doc, wfn, attachRep, false)) {
        res.diagnostic = "Failed to attach EHT wavefunction to document.";
        return res;
    }

    for (size_t a = 0; a < doc.atoms.size(); ++a) {
        doc.atoms[a].partialCharge = res.mullikenCharges[a];
        doc.atoms[a].hasPartialCharge = true;
    }
    doc.partialChargeScheme = "EHT Mulliken (Preview)";

    res.totalValenceEnergyEv = eTotalEv;
    res.wavefunction = std::move(wfn);
    res.success = true;
    return res;
}

std::string XtbProcessRunner::locateXtbExecutable() {
    QByteArray envPath = qgetenv("JCHEMDRAFT_XTB_BIN");
    if (!envPath.isEmpty() && QFileInfo(QString::fromUtf8(envPath)).isExecutable()) {
        return QString::fromUtf8(envPath).toStdString();
    }
    QSettings settings(QSettings::defaultFormat(), QSettings::UserScope, QStringLiteral("Jimmy"), QStringLiteral("JChemDraft"));
    QString cfg = settings.value(QStringLiteral("qm/xtbPath")).toString().trimmed();
    if (!cfg.isEmpty() && QFileInfo(cfg).isExecutable()) return cfg.toStdString();

    QString inPath = QStandardPaths::findExecutable(QStringLiteral("xtb"));
    if (!inPath.isEmpty()) return inPath.toStdString();

    const QString home = QDir::homePath();
    const QStringList candidates = {
        QStringLiteral("/opt/homebrew/bin/xtb"),
        QStringLiteral("/usr/local/bin/xtb"),
        home + QStringLiteral("/micromamba/bin/xtb"),
        home + QStringLiteral("/micromamba/envs/jchemdraft-mac/bin/xtb"),
        home + QStringLiteral("/miniforge3/bin/xtb"),
        home + QStringLiteral("/miniconda3/bin/xtb"),
    };
    for (const QString& c : candidates) {
        if (QFileInfo(c).isExecutable()) return c.toStdString();
    }
    return {};
}

XtbJobResult XtbProcessRunner::runXtb(const Mol3DDocument& inputDoc, const XtbJobOptions& opts) {
    XtbJobResult res;
    std::string xtbExe = locateXtbExecutable();
    if (xtbExe.empty()) {
        res.diagnostic = "未检测到本机 xtb 可执行程序（可在设置中指定 xtb 路径，或使用内置 UFF-Conj3D 力场与 EHT 轨道预览）。";
        return res;
    }

    auto spinCheck = inputDoc.validateChargeAndSpin();
    if (!spinCheck.valid) {
        res.diagnostic = spinCheck.diagnostic;
        return res;
    }

    for (const auto& a : inputDoc.atoms) {
        if (a.isGhost) {
            res.diagnostic = "外部 xtb 半经验计算不支持含幽灵基组原子 (-Bq / :) 的体系。";
            return res;
        }
    }

    QTemporaryDir tmpDir;
    if (!tmpDir.isValid()) {
        res.diagnostic = "无法创建 xtb 隔离临时工作目录。";
        return res;
    }

    const QString inXyzPath = tmpDir.filePath(QStringLiteral("input.xyz"));
    if (!QmIo::saveXyzFile(inputDoc, inXyzPath.toStdString())) {
        res.diagnostic = "无法写入 xtb 输入坐标文件。";
        return res;
    }

    QStringList args;
    args << QStringLiteral("input.xyz");
    if (opts.level == XtbRunLevel::GFN_FF) {
        args << QStringLiteral("--gfnff");
    } else if (opts.level == XtbRunLevel::GFN0_xTB) {
        args << QStringLiteral("--gfn") << QStringLiteral("0");
    } else if (opts.level == XtbRunLevel::GFN1_xTB) {
        args << QStringLiteral("--gfn") << QStringLiteral("1");
    } else {
        args << QStringLiteral("--gfn") << QStringLiteral("2");
    }
    args << QStringLiteral("--chrg") << QString::number(inputDoc.netCharge);
    args << QStringLiteral("--uhf") << QString::number(std::max(0, inputDoc.spinMultiplicity - 1));

    if (opts.optimizeGeometry && opts.computeHessianFrequencies) {
        args << QStringLiteral("--ohess");
    } else if (opts.optimizeGeometry) {
        args << QStringLiteral("--opt") << QStringLiteral("tight");
    } else if (opts.computeHessianFrequencies) {
        args << QStringLiteral("--hess");
    }

    if (!opts.alpbSolvent.empty()) {
        args << QStringLiteral("--alpb") << QString::fromStdString(opts.alpbSolvent);
    }
    // --gfnff is a classical force field without MOs; only request --molden for electronic GFN0/1/2
    const bool wantMolden = opts.exportMoldenWavefunction && (opts.level != XtbRunLevel::GFN_FF);
    if (wantMolden) {
        args << QStringLiteral("--molden");
    }

    QProcess proc;
    proc.setWorkingDirectory(tmpDir.path());
    proc.start(QString::fromStdString(xtbExe), args);
    if (!proc.waitForFinished(opts.timeoutMs)) {
        proc.kill();
        proc.waitForFinished(2000);
        res.diagnostic = "xtb 计算超时。";
        return res;
    }

    res.rawStdout = QString::fromUtf8(proc.readAllStandardOutput() + proc.readAllStandardError()).toStdString();
    if (QFileInfo::exists(tmpDir.filePath(QStringLiteral("NOT_CONVERGED")))) {
        res.diagnostic = "xtb 报告未收敛 (NOT_CONVERGED)。";
        return res;
    }
    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        res.diagnostic = "xtb 进程返回非零退出码 (" + std::to_string(proc.exitCode()) + ")。";
        return res;
    }

    res.optimizedDoc = inputDoc;
    // Clear stale pre-run electronic/trajectory properties before populating fresh xtb results
    res.optimizedDoc.hasEnergy = false;
    res.optimizedDoc.energyHartree = 0.0;
    res.optimizedDoc.energyMethodLabel.clear();
    res.optimizedDoc.hasDipole = false;
    res.optimizedDoc.dipoleDebye = {};
    res.optimizedDoc.normalModes.clear();
    res.optimizedDoc.trajectory.clear();
    res.optimizedDoc.reactionPath.clear();
    res.optimizedDoc.reactionPathKind = ReactionPathKind::None;
    res.optimizedDoc.electronicTransitions.clear();
    res.optimizedDoc.cartesianHessian = {};
    res.optimizedDoc.partialChargeScheme.clear();
    for (auto& a : res.optimizedDoc.atoms) {
        a.hasPartialCharge = false;
        a.partialCharge = 0.0;
    }

    const QString optXyz = tmpDir.filePath(QStringLiteral("xtbopt.xyz"));
    if (opts.optimizeGeometry) {
        if (!QFileInfo::exists(optXyz)) {
            res.diagnostic = "xtb 未生成优化后坐标文件 xtbopt.xyz。";
            return res;
        }
        Mol3DDocument loaded;
        if (!QmIo::loadStructureFile(optXyz.toStdString(), loaded) || loaded.atoms.size() != inputDoc.atoms.size()) {
            res.diagnostic = "无法解析 xtbopt.xyz 优化几何坐标。";
            return res;
        }
        for (size_t i = 0; i < loaded.atoms.size(); ++i) {
            if (loaded.atoms[i].atomicNumber != inputDoc.atoms[i].atomicNumber) {
                res.diagnostic = "xtbopt.xyz 返回的元素序列与输入结构不一致，已拒绝覆盖。";
                return res;
            }
            res.optimizedDoc.atoms[i].pos = loaded.atoms[i].pos;
        }
        if (loaded.hasEnergy) {
            res.optimizedDoc.energyHartree = loaded.energyHartree;
            res.optimizedDoc.hasEnergy = true;
            res.optimizedDoc.energyMethodLabel = (opts.level == XtbRunLevel::GFN_FF) ? "GFN-FF" : "GFN-xTB";
        }
        res.optimizedDoc.bumpGeometryRevision();
    }
    const QString optLog = tmpDir.filePath(QStringLiteral("xtbopt.log"));
    if (QFileInfo::exists(optLog)) {
        Mol3DDocument trajDoc;
        if (QmIo::loadStructureFile(optLog.toStdString(), trajDoc) && !trajDoc.trajectory.empty()) {
            res.optimizedDoc.trajectory = std::move(trajDoc.trajectory);
        }
    }
    // Parse g98.out vibrational normal modes when --hess / --ohess was run
    const QString g98Out = tmpDir.filePath(QStringLiteral("g98.out"));
    if (QFileInfo::exists(g98Out)) {
        Mol3DDocument freqDoc;
        if (QmIo::loadStructureFile(g98Out.toStdString(), freqDoc) && !freqDoc.normalModes.empty()) {
            res.optimizedDoc.normalModes = std::move(freqDoc.normalModes);
        }
    }

    const QString moldenPath = tmpDir.filePath(QStringLiteral("molden.input"));
    if (wantMolden && QFileInfo::exists(moldenPath)) {
        QFile mf(moldenPath);
        if (mf.open(QIODevice::ReadOnly)) {
            QByteArray mb = mf.readAll();
            std::string moldenTxt(mb.constData(), static_cast<size_t>(mb.size()));
            std::string wErr;
            if (WavefunctionPluginRegistry::parseMoldenText(
                    moldenTxt, res.moldenWavefunction, &wErr,
                    /*forceOrcaDialect=*/false, /*forceXtbValenceModel=*/true)) {
                res.moldenWavefunction.sourcePath = moldenPath.toStdString();
                res.moldenWavefunction.producerProgram = "xTB";
                auto att = WavefunctionAlignment::analyzeAttachment(res.optimizedDoc, res.moldenWavefunction);
                if (WavefunctionAlignment::commitAttachment(res.optimizedDoc, res.moldenWavefunction, att, false)) {
                    res.hasWavefunction = true;
                }
            }
        }
    }

    res.converged = true;
    res.success = true;
    return res;
}

} // namespace xdc::mol3d
