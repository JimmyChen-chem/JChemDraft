// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "WavefunctionPlugins.hpp"
#include "SpectroscopyAndHessian.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPluginLoader>
#include <QProcess>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <sstream>
#include <unordered_map>

namespace xdc::mol3d {

namespace {

std::string trimStr(std::string_view sv) {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1);
    return std::string(sv);
}

std::string toLowerStr(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string toUpperStr(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

std::vector<std::string> splitWs(std::string_view sv) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < sv.size()) {
        while (i < sv.size() && std::isspace(static_cast<unsigned char>(sv[i]))) ++i;
        if (i >= sv.size()) break;
        size_t j = i;
        while (j < sv.size() && !std::isspace(static_cast<unsigned char>(sv[j]))) ++j;
        out.emplace_back(sv.substr(i, j - i));
        i = j;
    }
    return out;
}

bool parseNum(const std::string& tok, double& out) {
    return parseDoubleC(tok, out);
}

bool readAllUtf8(const std::string& path, std::string& out, std::string* err) {
    QFile f(QString::fromStdString(path));
    if (!f.open(QIODevice::ReadOnly)) {
        if (err) *err = "无法打开文件: " + path;
        return false;
    }
    QByteArray b = f.readAll();
    out.assign(b.constData(), static_cast<size_t>(b.size()));
    return true;
}

void applyOrcaHighMSignCorrection(const WavefunctionData& wfn, std::vector<double>& moCoeffs) {
    for (const auto& sh : wfn.shells) {
        if (!sh.isPureSpherical) continue;
        int b = sh.firstBasisIndex;
        if (sh.angularMomentum == 3 && b + 6 < int(moCoeffs.size())) {
            // Pure 7F (0, +1, -1, +2, -2, +3, -3): flip m = +3 (idx 5) and m = -3 (idx 6)
            moCoeffs[size_t(b + 5)] = -moCoeffs[size_t(b + 5)];
            moCoeffs[size_t(b + 6)] = -moCoeffs[size_t(b + 6)];
        } else if (sh.angularMomentum == 4 && b + 8 < int(moCoeffs.size())) {
            // Pure 9G (0, +1, -1, +2, -2, +3, -3, +4, -4): flip m = +/-3, +/-4 (indices 5..8)
            for (int k = 5; k <= 8; ++k) {
                moCoeffs[size_t(b + k)] = -moCoeffs[size_t(b + k)];
            }
        }
    }
}

} // namespace

// ============================================================================
// 1. Gaussian Formatted Checkpoint (.fchk / .fch) Native C++20 Parser
// ============================================================================
bool WavefunctionPluginRegistry::parseGaussianFchkText(const std::string& text,
                                                       WavefunctionData& outWfn,
                                                       std::string* outError) {
    std::istringstream iss(text);
    std::string titleLine, jobLine;
    if (!std::getline(iss, titleLine) || !std::getline(iss, jobLine)) {
        if (outError) *outError = "FCHK 文件头不完整。";
        return false;
    }

    outWfn = {};
    outWfn.formatId = "fchk";
    outWfn.producerProgram = "Gaussian";
    outWfn.methodAndBasis = trimStr(jobLine);

    std::unordered_map<std::string, int64_t> intScalars;
    std::unordered_map<std::string, double> realScalars;
    std::unordered_map<std::string, std::vector<int64_t>> intArrays;
    std::unordered_map<std::string, std::vector<double>> realArrays;

    std::string line;
    while (std::getline(iss, line)) {
        if (line.size() < 45) continue;
        std::string key = trimStr(std::string_view(line).substr(0, 40));
        // Normalize historical Gaussian typo (`Number of independant functions` -> `Number of independent functions`)
        if (key == "Number of independant functions") key = "Number of independent functions";

        char dtype = line[43];
        std::string rest = trimStr(std::string_view(line).substr(44));
        if (rest.rfind("N=", 0) == 0) {
            int64_t count = std::strtoll(trimStr(rest.substr(2)).c_str(), nullptr, 10);
            if (count < 0 || count > 100000000LL) {
                if (outError) *outError = "FCHK 数组长度越界: " + key;
                return false;
            }
            if (dtype == 'I') {
                std::vector<int64_t> arr;
                arr.reserve(size_t(count));
                while (int64_t(arr.size()) < count && std::getline(iss, line)) {
                    for (const auto& t : splitWs(line)) arr.push_back(std::strtoll(t.c_str(), nullptr, 10));
                }
                intArrays[key] = std::move(arr);
            } else if (dtype == 'R') {
                std::vector<double> arr;
                arr.reserve(size_t(count));
                while (int64_t(arr.size()) < count && std::getline(iss, line)) {
                    for (const auto& t : splitWs(line)) {
                        double v = 0.0;
                        if (!parseNum(t, v)) {
                            if (outError) *outError = "FCHK 实数数组包含无法解析的数值: " + t;
                            return false;
                        }
                        arr.push_back(v);
                    }
                }
                if (int64_t(arr.size()) != count) {
                    if (outError) *outError = "FCHK 实数数组长度与头部声明不一致: " + key;
                    return false;
                }
                realArrays[key] = std::move(arr);
            } else if (dtype == 'C') {
                // FCHK Character array uses fixed 5A12 records (5 elements per line)
                int64_t nLines = (count + 4) / 5;
                for (int64_t lnIdx = 0; lnIdx < nLines && std::getline(iss, line); ++lnIdx) {}
            } else if (dtype == 'L') {
                // FCHK Logical array uses fixed 72L1 records (72 elements per line)
                int64_t nLines = (count + 71) / 72;
                for (int64_t lnIdx = 0; lnIdx < nLines && std::getline(iss, line); ++lnIdx) {}
            } else {
                int64_t seen = 0;
                while (seen < count && std::getline(iss, line)) {
                    seen += std::max<int64_t>(1, int64_t(splitWs(line).size()));
                }
            }
        } else {
            if (dtype == 'I') {
                intScalars[key] = std::strtoll(rest.c_str(), nullptr, 10);
            } else if (dtype == 'R') {
                double v = 0.0;
                if (parseNum(rest, v)) realScalars[key] = v;
            }
        }
    }

    const auto& zArr = intArrays["Atomic numbers"];
    const auto& coordsArr = realArrays["Current cartesian coordinates"];
    if (zArr.empty() || coordsArr.size() < zArr.size() * 3) {
        if (outError) *outError = "FCHK 缺少 Atomic numbers 或 Current cartesian coordinates。";
        return false;
    }

    outWfn.charge = int(intScalars["Charge"]);
    outWfn.multiplicity = std::max(1, int(intScalars["Multiplicity"]));
    if (realScalars.count("Total Energy")) {
        outWfn.totalEnergyHartree = realScalars["Total Energy"];
        outWfn.hasTotalEnergy = true;
    }

    const auto& nucChg = realArrays["Nuclear charges"];
    const auto& realWeights = realArrays["Real atomic weights"];
    for (size_t i = 0; i < zArr.size(); ++i) {
        outWfn.atomicNumbers.push_back(int(zArr[i]));
        double ze = (i < nucChg.size()) ? nucChg[i] : double(zArr[i]);
        outWfn.effectiveNuclearCharges.push_back(ze);
        if (!realWeights.empty()) {
            outWfn.atomicMassesAmu.push_back((i < realWeights.size() && realWeights[i] > 0.05) ? realWeights[i] : 0.0);
        }
        outWfn.nuclearCoordsBohr.push_back({coordsArr[i * 3 + 0], coordsArr[i * 3 + 1], coordsArr[i * 3 + 2]});
    }

    if (realArrays.count("Dipole Moment") && realArrays["Dipole Moment"].size() >= 3) {
        const auto& dm = realArrays["Dipole Moment"];
        // FCHK Dipole Moment is in atomic units (e * Bohr); 1 a.u. = 2.541746473 Debye
        outWfn.dipoleDebye = Vec3d{dm[0], dm[1], dm[2]} * 2.541746473;
        outWfn.hasDipole = true;
    }

    // Extract analytical Cartesian Force Constants (lower-triangular 3N*(3N+1)/2 in Eh/Bohr^2) & Dipole Derivatives
    {
        const size_t dim = 3 * outWfn.atomicNumbers.size();
        const size_t packedLen = dim * (dim + 1) / 2;
        if (dim > 0 && realArrays.count("Cartesian Force Constants") &&
            realArrays["Cartesian Force Constants"].size() >= packedLen) {
            const auto& fc = realArrays["Cartesian Force Constants"];
            outWfn.cartesianHessian.valid = true;
            outWfn.cartesianHessian.equilibriumCoordsBohr = outWfn.nuclearCoordsBohr;
            outWfn.cartesianHessian.hessianMatrixEhBohr2.assign(dim * dim, 0.0);
            size_t idx = 0;
            for (size_t r = 0; r < dim; ++r) {
                for (size_t c = 0; c <= r; ++c, ++idx) {
                    double v = fc[idx];
                    outWfn.cartesianHessian.hessianMatrixEhBohr2[r * dim + c] = v;
                    outWfn.cartesianHessian.hessianMatrixEhBohr2[c * dim + r] = v;
                }
            }
            if (realArrays.count("Dipole Derivatives") && realArrays["Dipole Derivatives"].size() >= 3 * dim) {
                const auto& dd = realArrays["Dipole Derivatives"];
                outWfn.cartesianHessian.dipoleDerivativesAu.assign(3 * dim, 0.0);
                // FCHK stores Fortran DDip(3, 3*NAtoms) column-major: dd[r * 3 + alpha] = d(mu_alpha) / dX_r
                for (size_t r = 0; r < dim; ++r) {
                    for (size_t alpha = 0; alpha < 3; ++alpha) {
                        outWfn.cartesianHessian.dipoleDerivativesAu[alpha * dim + r] = dd[r * 3 + alpha];
                    }
                }
            }
        }
    }

    const auto& shTypes = intArrays["Shell types"];
    const auto& shPrims = intArrays["Number of primitives per shell"];
    const auto& shAtomMap = intArrays["Shell to atom map"];
    const auto& primExps = realArrays["Primitive exponents"];
    const auto& contrCoeffs = realArrays["Contraction coefficients"];
    const auto& spCoeffs = realArrays["P(S=P) Contraction coefficients"];
    const auto& shCoords = realArrays["Coordinates of each shell"];

    if (shTypes.empty() || shPrims.size() != shTypes.size() || shAtomMap.size() != shTypes.size()) {
        if (outError) *outError = "FCHK 缺少基组壳层定义 (Shell types / primitives / atom map)。";
        return false;
    }

    // Track 15G shells so we permute Gaussian's reversed 15G AO order into canonical 15G order
    std::vector<int> gaussian15GShellStarts;
    size_t primCursor = 0;
    int basisCursor = 0;

    for (size_t s = 0; s < shTypes.size(); ++s) {
        int st = int(shTypes[s]);
        int nP = int(shPrims[s]);
        int atomIdx = std::clamp(int(shAtomMap[s]) - 1, 0, int(outWfn.nuclearCoordsBohr.size()) - 1);
        if (primCursor + size_t(nP) > primExps.size() || primCursor + size_t(nP) > contrCoeffs.size()) {
            if (outError) *outError = "FCHK 原函数数组长度不足。";
            return false;
        }
        Vec3d center = (shCoords.size() >= (s + 1) * 3)
            ? Vec3d{shCoords[s * 3 + 0], shCoords[s * 3 + 1], shCoords[s * 3 + 2]}
            : outWfn.nuclearCoordsBohr[size_t(atomIdx)];

        if (st == -1) {
            // Combined SP shell (4 AOs: s, px, py, pz) -> split cleanly into L=0 (1 AO) + L=1 (3 AOs)!
            if (spCoeffs.size() < primCursor + size_t(nP)) {
                if (outError) *outError = "FCHK 包含 SP (-1) 壳层但缺少 P(S=P) Contraction coefficients。";
                return false;
            }
            CanonicalShell sSh, pSh;
            sSh.atomIndex = pSh.atomIndex = atomIdx;
            sSh.centerBohr = pSh.centerBohr = center;
            sSh.angularMomentum = 0; sSh.isPureSpherical = false; sSh.firstBasisIndex = basisCursor; sSh.basisCount = 1;
            pSh.angularMomentum = 1; pSh.isPureSpherical = false; pSh.firstBasisIndex = basisCursor + 1; pSh.basisCount = 3;
            for (int k = 0; k < nP; ++k) {
                double alpha = primExps[primCursor + size_t(k)];
                double cs = contrCoeffs[primCursor + size_t(k)];
                double cp = spCoeffs[primCursor + size_t(k)];
                sSh.exponents.push_back(alpha);
                sSh.radialCoeffs.push_back(cs * BasisConventions::radialNormalizerKL(0, alpha));
                pSh.exponents.push_back(alpha);
                pSh.radialCoeffs.push_back(cp * BasisConventions::radialNormalizerKL(1, alpha));
            }
            outWfn.shells.push_back(std::move(sSh));
            outWfn.shells.push_back(std::move(pSh));
            basisCursor += 4;
        } else {
            int L = std::abs(st);
            if (L > 4) {
                if (outError) *outError = "暂不支持角动量超过 G (L>4) 的壳层。";
                return false;
            }
            bool pure = (st <= -2);
            int nAo = pure ? BasisConventions::pureComponentCount(L) : BasisConventions::cartesianComponentCount(L);
            if (st == 4) gaussian15GShellStarts.push_back(basisCursor);

            CanonicalShell sh;
            sh.atomIndex = atomIdx;
            sh.angularMomentum = L;
            sh.isPureSpherical = pure;
            sh.centerBohr = center;
            sh.firstBasisIndex = basisCursor;
            sh.basisCount = nAo;
            for (int k = 0; k < nP; ++k) {
                double alpha = primExps[primCursor + size_t(k)];
                double ck = contrCoeffs[primCursor + size_t(k)];
                sh.exponents.push_back(alpha);
                sh.radialCoeffs.push_back(ck * BasisConventions::radialNormalizerKL(L, alpha));
            }
            outWfn.shells.push_back(std::move(sh));
            basisCursor += nAo;
        }
        primCursor += size_t(nP);
    }
    outWfn.totalBasisFunctions = basisCursor;

    const int nBasis = basisCursor;
    const int nIndep = intScalars.count("Number of independent functions")
        ? int(intScalars["Number of independent functions"])
        : nBasis;
    const int nAlpha = int(intScalars["Number of alpha electrons"]);
    const int nBeta = int(intScalars["Number of beta electrons"]);

    const auto& alphaE = realArrays["Alpha Orbital Energies"];
    const auto& alphaC = realArrays["Alpha MO coefficients"];
    const auto& betaE = realArrays["Beta Orbital Energies"];
    const auto& betaC = realArrays["Beta MO coefficients"];

    if (nBasis <= 0 || nIndep <= 0 || nIndep > nBasis) {
        if (outError) *outError = "FCHK 基函数或独立分子轨道维度非法。";
        return false;
    }
    const size_t expectedMoCoeffCount = static_cast<size_t>(nBasis) * static_cast<size_t>(nIndep);
    if (alphaC.size() != expectedMoCoeffCount) {
        if (outError) *outError = "FCHK Alpha MO coefficients 条目数与 nBasis * nIndep 不一致。";
        return false;
    }
    if (!alphaE.empty() && alphaE.size() != static_cast<size_t>(nIndep)) {
        if (outError) *outError = "FCHK Alpha Orbital Energies 条目数与 nIndep 不一致。";
        return false;
    }
    if (!betaC.empty() || !betaE.empty()) {
        if (betaC.size() != expectedMoCoeffCount || (!betaE.empty() && betaE.size() != static_cast<size_t>(nIndep))) {
            if (outError) *outError = "FCHK Beta MO coefficients / Energies 维度不完整或不一致。";
            return false;
        }
    }

    outWfn.isUnrestricted = !betaC.empty();
    const auto& gMap = BasisConventions::gaussian15GToCanonicalMap();

    auto decodeMoSet = [&](const std::vector<double>& energies,
                           const std::vector<double>& rawCoeffs,
                           SpinChannel spin) {
        for (int m = 0; m < nIndep; ++m) {
            MolecularOrbital mo;
            mo.index1Based = m + 1;
            mo.spin = spin;
            mo.energyHartree = (size_t(m) < energies.size()) ? energies[size_t(m)] : 0.0;
            if (outWfn.isUnrestricted) {
                int occTarget = (spin == SpinChannel::Alpha) ? nAlpha : nBeta;
                mo.occupancy = (m < occTarget) ? 1.0 : 0.0;
            } else {
                // Restricted closed-shell or ROHF!
                int nDoubly = std::min(nAlpha, nBeta);
                int nMax = std::max(nAlpha, nBeta);
                mo.occupancy = (m < nDoubly) ? 2.0 : ((m < nMax) ? 1.0 : 0.0);
            }
            mo.coefficients.assign(rawCoeffs.begin() + m * nBasis, rawCoeffs.begin() + (m + 1) * nBasis);
            for (int gStart : gaussian15GShellStarts) {
                double orig[15];
                for (int k = 0; k < 15; ++k) orig[k] = mo.coefficients[size_t(gStart + k)];
                for (int k = 0; k < 15; ++k) mo.coefficients[size_t(gStart + k)] = orig[gMap[size_t(k)]];
            }
            outWfn.orbitals.push_back(std::move(mo));
        }
    };

    decodeMoSet(alphaE, alphaC, SpinChannel::Alpha);
    if (outWfn.isUnrestricted) decodeMoSet(betaE, betaC, SpinChannel::Beta);

    auto permutePacked15G = [&](std::vector<double>& packed) {
        if (gaussian15GShellStarts.empty() || int(packed.size()) != (nBasis * (nBasis + 1)) / 2) return;
        std::vector<int> srcIdxForCan(static_cast<size_t>(nBasis));
        for (int i = 0; i < nBasis; ++i) srcIdxForCan[size_t(i)] = i;
        for (int gStart : gaussian15GShellStarts) {
            for (int k = 0; k < 15; ++k) srcIdxForCan[size_t(gStart + k)] = gStart + gMap[size_t(k)];
        }
        std::vector<double> outP(packed.size(), 0.0);
        auto pkIdx = [](int r, int c) -> size_t {
            if (r < c) std::swap(r, c);
            return size_t((r * (r + 1)) / 2 + c);
        };
        for (int i = 0; i < nBasis; ++i) {
            for (int j = 0; j <= i; ++j) {
                outP[pkIdx(i, j)] = packed[pkIdx(srcIdxForCan[size_t(i)], srcIdxForCan[size_t(j)])];
            }
        }
        packed = std::move(outP);
    };

    if (realArrays.count("Total SCF Density")) {
        outWfn.packedTotalDensity = realArrays["Total SCF Density"];
        permutePacked15G(outWfn.packedTotalDensity);
    }
    if (realArrays.count("Spin SCF Density")) {
        outWfn.packedSpinDensity = realArrays["Spin SCF Density"];
        permutePacked15G(outWfn.packedSpinDensity);
    }

    outWfn.quality = GaussianIntegrals::verifyWavefunctionOrthonormality(outWfn);
    return !outWfn.orbitals.empty();
}

// ============================================================================
// 2. Molden (.molden / .molden.input) Parser with ORCA `orca_2mkl` Normalization
// ============================================================================
bool WavefunctionPluginRegistry::parseMoldenText(const std::string& text,
                                                 WavefunctionData& outWfn,
                                                 std::string* outError,
                                                 bool forceOrcaDialect,
                                                 bool forceXtbValenceModel) {
    std::istringstream iss(text);
    std::vector<std::string> lines;
    std::string ln;
    while (std::getline(iss, ln)) {
        if (!ln.empty() && ln.back() == '\r') ln.pop_back();
        lines.push_back(ln);
    }

    // First pass: detect global representation flags anywhere in file + explicit [Title] producer metadata!
    bool pureD = false, pureF = false, pureG = false;
    bool detectedOrcaTitle = forceOrcaDialect;
    bool detectedXtb = forceXtbValenceModel;
    bool inTitleSection = false;
    for (const auto& l : lines) {
        std::string tr = trimStr(l);
        std::string lo = toLowerStr(tr);
        if (!lo.empty() && lo[0] == '[') {
            inTitleSection = (lo.rfind("[title]", 0) == 0);
        } else if (inTitleSection) {
            if (lo.find("orca_2mkl") != std::string::npos || lo.find("created by orca") != std::string::npos) {
                detectedOrcaTitle = true;
            }
            if (lo == "xtb" ||
                lo == "created by xtb" ||
                lo == "generated by xtb" ||
                lo == "molden file created by xtb" ||
                lo == "molden file generated by xtb") {
                detectedXtb = true;
            }
        }
        if (lo.find("orca_2mkl") != std::string::npos) {
            detectedOrcaTitle = true;
        }
        if (lo.rfind("[5d]", 0) == 0 || lo.rfind("[5d7f]", 0) == 0) { pureD = true; pureF = true; }
        else if (lo.rfind("[5d10f]", 0) == 0) { pureD = true; pureF = false; }
        else if (lo.rfind("[7f]", 0) == 0) { pureF = true; }
        else if (lo.rfind("[9g]", 0) == 0) { pureG = true; }
    }

    struct RawMoldenShell {
        int atomIndex0 = 0;
        std::string type; // "s", "p", "sp", "d", "f", "g"
        std::vector<double> exps;
        std::vector<double> c1;
        std::vector<double> c2;
    };
    struct RawMoldenMo {
        std::string sym = "A";
        double ene = 0.0;
        SpinChannel spin = SpinChannel::Alpha;
        double occup = 0.0;
        std::vector<std::pair<int, double>> pairs; // 1-based AO index -> coeff
    };

    std::vector<int> atomZ;
    std::vector<double> atomZeff;
    std::vector<Vec3d> atomCoordsBohr;
    std::vector<RawMoldenShell> rawShells;
    std::vector<RawMoldenMo> rawMos;

    size_t i = 0;
    while (i < lines.size()) {
        std::string tr = trimStr(lines[i]);
        std::string lo = toLowerStr(tr);
        if (lo.rfind("[atoms]", 0) == 0) {
            bool isAu = (lo.find("au") != std::string::npos);
            double unitScale = isAu ? 1.0 : kAngstromToBohr;
            ++i;
            while (i < lines.size()) {
                std::string al = trimStr(lines[i]);
                if (al.empty()) { ++i; continue; }
                if (al[0] == '[') break;
                auto toks = splitWs(al);
                if (toks.size() >= 6) {
                    int z = std::atoi(toks[2].c_str());
                    if (z <= 0) z = atomicNumberFromSymbol3D(toks[0]);
                    double x = 0, y = 0, zc = 0;
                    if (z > 0 && parseNum(toks[3], x) && parseNum(toks[4], y) && parseNum(toks[5], zc)) {
                        atomZ.push_back(z);
                        atomZeff.push_back(double(z));
                        atomCoordsBohr.push_back({x * unitScale, y * unitScale, zc * unitScale});
                    }
                }
                ++i;
            }
            continue;
        }
        if (lo.rfind("[gto]", 0) == 0) {
            ++i;
            while (i < lines.size()) {
                std::string gl = trimStr(lines[i]);
                if (gl.empty()) { ++i; continue; }
                if (gl[0] == '[') break;
                auto hdr = splitWs(gl);
                int atom1 = std::atoi(hdr[0].c_str());
                if (atom1 <= 0 || size_t(atom1) > atomCoordsBohr.size()) { ++i; continue; }
                ++i;
                while (i < lines.size()) {
                    std::string sl = trimStr(lines[i]);
                    if (sl.empty()) { ++i; break; }
                    if (sl[0] == '[') break;
                    auto stoks = splitWs(sl);
                    if (stoks.size() < 2) { ++i; break; }
                    std::string shType = toLowerStr(stoks[0]);
                    if (shType != "s" && shType != "p" && shType != "sp" &&
                        shType != "d" && shType != "f" && shType != "g") {
                        // Check if this line is actually the next atom header `<atomIdx> 0` in Molden files without blank separators
                        bool firstDigits = !stoks[0].empty() && std::all_of(stoks[0].begin(), stoks[0].end(),
                                                                            [](unsigned char ch) { return std::isdigit(ch); });
                        if (firstDigits) break;
                        if (outError) *outError = "Molden 包含当前不支持的高角动量壳层类型: " + stoks[0];
                        return false;
                    }
                    int nPrims = std::atoi(stoks[1].c_str());
                    if (nPrims <= 0) {
                        if (outError) *outError = "Molden [GTO] 壳层原函数数量非法。";
                        return false;
                    }
                    ++i;
                    RawMoldenShell rsh;
                    rsh.atomIndex0 = atom1 - 1;
                    rsh.type = shType;
                    for (int p = 0; p < nPrims && i < lines.size(); ++p, ++i) {
                        auto ptoks = splitWs(lines[i]);
                        double e = 0, c1 = 0, c2 = 0;
                        if (ptoks.size() >= 2 && parseNum(ptoks[0], e) && e > 0.0 && parseNum(ptoks[1], c1)) {
                            if (shType == "sp") {
                                if (ptoks.size() < 3 || !parseNum(ptoks[2], c2)) {
                                    if (outError) *outError = "Molden sp 壳层缺少第二收缩系数列。";
                                    return false;
                                }
                            }
                            rsh.exps.push_back(e);
                            rsh.c1.push_back(c1);
                            rsh.c2.push_back(c2);
                        } else {
                            if (outError) *outError = "Molden [GTO] 原函数指数或收缩系数解析失败。";
                            return false;
                        }
                    }
                    if (int(rsh.exps.size()) != nPrims) {
                        if (outError) *outError = "Molden [GTO] 原函数行数不足。";
                        return false;
                    }
                    rawShells.push_back(std::move(rsh));
                }
            }
            continue;
        }
        if (lo.rfind("[mo]", 0) == 0) {
            ++i;
            RawMoldenMo curMo;
            bool hasCur = false;
            auto flushMo = [&]() {
                if (hasCur && !curMo.pairs.empty()) rawMos.push_back(std::move(curMo));
                curMo = RawMoldenMo{};
                hasCur = false;
            };
            while (i < lines.size()) {
                std::string ml = trimStr(lines[i]);
                if (ml.empty()) { ++i; continue; }
                if (ml[0] == '[') break;
                auto eq = ml.find('=');
                if (eq != std::string::npos) {
                    std::string k = toLowerStr(trimStr(ml.substr(0, eq)));
                    std::string v = trimStr(ml.substr(eq + 1));
                    if (k == "sym") {
                        if (hasCur && !curMo.pairs.empty()) flushMo();
                        hasCur = true;
                        curMo.sym = v;
                    } else if (k == "ene") {
                        if (hasCur && !curMo.pairs.empty()) flushMo();
                        hasCur = true;
                        parseNum(v, curMo.ene);
                    } else if (k == "spin") {
                        hasCur = true;
                        curMo.spin = (toLowerStr(v).find("beta") != std::string::npos) ? SpinChannel::Beta : SpinChannel::Alpha;
                    } else if (k == "occup") {
                        hasCur = true;
                        parseNum(v, curMo.occup);
                    }
                } else {
                    auto ptoks = splitWs(ml);
                    char* endPtr = nullptr;
                    errno = 0;
                    long aoLong = (ptoks.size() >= 2 && !ptoks[0].empty())
                        ? std::strtol(ptoks[0].c_str(), &endPtr, 10)
                        : 0;
                    const bool aoOk = (ptoks.size() >= 2 && endPtr == ptoks[0].c_str() + ptoks[0].size() &&
                                       errno != ERANGE && aoLong >= 1 && aoLong <= std::numeric_limits<int>::max());
                    double cv = 0.0;
                    if (aoOk && parseNum(ptoks[1], cv)) {
                        hasCur = true;
                        curMo.pairs.push_back({static_cast<int>(aoLong), cv});
                    } else {
                        if (outError) *outError = "Molden [MO] 包含格式非法的轨道系数行: " + ml;
                        return false;
                    }
                }
                ++i;
            }
            flushMo();
            continue;
        }
        ++i;
    }

    if (atomZ.empty() || rawShells.empty() || rawMos.empty()) {
        if (outError) *outError = "Molden 文件缺少 [Atoms]、[GTO] 或 [MO] 核心波函数段落。";
        return false;
    }

    int expectedMoldenBasis = 0;
    for (const auto& rs : rawShells) {
        if (rs.type == "sp") expectedMoldenBasis += 4;
        else {
            int L = (rs.type == "s") ? 0 : (rs.type == "p") ? 1 : (rs.type == "d") ? 2 : (rs.type == "f") ? 3 : 4;
            bool pure = (L == 2 && pureD) || (L == 3 && pureF) || (L == 4 && pureG);
            expectedMoldenBasis += pure ? BasisConventions::pureComponentCount(L) : BasisConventions::cartesianComponentCount(L);
        }
    }
    for (const auto& rm : rawMos) {
        if (int(rm.pairs.size()) != expectedMoldenBasis) {
            if (outError) *outError = "Molden [MO] 轨道系数条目数与基函数总数不一致。";
            return false;
        }
        std::vector<uint8_t> seenAo(static_cast<size_t>(expectedMoldenBasis) + 1, 0);
        for (auto [ao1, cv] : rm.pairs) {
            (void)cv;
            if (ao1 < 1 || ao1 > expectedMoldenBasis) {
                if (outError) *outError = "Molden [MO] 基函数索引越界。";
                return false;
            }
            if (seenAo[static_cast<size_t>(ao1)] != 0) {
                if (outError) *outError = "Molden [MO] 存在重复的基函数索引条目: " + std::to_string(ao1);
                return false;
            }
            seenAo[static_cast<size_t>(ao1)] = 1;
        }
    }

    // Builder helper constructing WavefunctionData under either Standard Molden or ORCA `orca_2mkl` Molden convention!
    auto buildCandidate = [&](bool orcaMode) -> WavefunctionData {
        WavefunctionData w;
        w.formatId = orcaMode ? "orca_molden" : "molden";
        w.producerProgram = orcaMode ? "ORCA (orca_2mkl)" : (detectedXtb ? "xTB" : "Molden");
        w.atomicNumbers = atomZ;
        w.effectiveNuclearCharges = atomZeff;
        w.nuclearCoordsBohr = atomCoordsBohr;

        int basisIdx = 0;
        for (const auto& rs : rawShells) {
            if (rs.type == "sp") {
                CanonicalShell sSh, pSh;
                sSh.atomIndex = pSh.atomIndex = rs.atomIndex0;
                sSh.centerBohr = pSh.centerBohr = atomCoordsBohr[size_t(rs.atomIndex0)];
                sSh.angularMomentum = 0; sSh.isPureSpherical = false; sSh.firstBasisIndex = basisIdx; sSh.basisCount = 1;
                pSh.angularMomentum = 1; pSh.isPureSpherical = false; pSh.firstBasisIndex = basisIdx + 1; pSh.basisCount = 3;
                for (size_t k = 0; k < rs.exps.size(); ++k) {
                    sSh.exponents.push_back(rs.exps[k]);
                    pSh.exponents.push_back(rs.exps[k]);
                    sSh.radialCoeffs.push_back(orcaMode ? rs.c1[k] : (rs.c1[k] * BasisConventions::radialNormalizerKL(0, rs.exps[k])));
                    pSh.radialCoeffs.push_back(orcaMode ? rs.c2[k] : (rs.c2[k] * BasisConventions::radialNormalizerKL(1, rs.exps[k])));
                }
                w.shells.push_back(std::move(sSh));
                w.shells.push_back(std::move(pSh));
                basisIdx += 4;
            } else {
                int L = (rs.type == "s") ? 0 : (rs.type == "p") ? 1 : (rs.type == "d") ? 2 : (rs.type == "f") ? 3 : 4;
                bool pure = (L == 2 && pureD) || (L == 3 && pureF) || (L == 4 && pureG);
                int nAo = pure ? BasisConventions::pureComponentCount(L) : BasisConventions::cartesianComponentCount(L);

                CanonicalShell sh;
                sh.atomIndex = rs.atomIndex0;
                sh.angularMomentum = L;
                sh.isPureSpherical = pure;
                sh.centerBohr = atomCoordsBohr[size_t(rs.atomIndex0)];
                sh.firstBasisIndex = basisIdx;
                sh.basisCount = nAo;
                for (size_t k = 0; k < rs.exps.size(); ++k) {
                    sh.exponents.push_back(rs.exps[k]);
                    if (orcaMode) {
                        // Exact ORCA `orca_2mkl` radial conversion: divide by N_{000}, N_{100}, N_{110}, N_{111}, N_{211}
                        // and multiply by K_L(alpha) -> factor is 1.0 for S,P,D,F and sqrt(3) for G!
                        double scale = (L == 4) ? std::sqrt(3.0) : 1.0;
                        sh.radialCoeffs.push_back(rs.c1[k] * scale);
                    } else {
                        sh.radialCoeffs.push_back(rs.c1[k] * BasisConventions::radialNormalizerKL(L, rs.exps[k]));
                    }
                }
                w.shells.push_back(std::move(sh));
                basisIdx += nAo;
            }
        }
        w.totalBasisFunctions = basisIdx;

        bool anyBeta = false;
        double totalOcc = 0.0;
        for (size_t m = 0; m < rawMos.size(); ++m) {
            const auto& rm = rawMos[m];
            if (rm.spin == SpinChannel::Beta) anyBeta = true;
            totalOcc += rm.occup;
            MolecularOrbital mo;
            mo.index1Based = int(m) + 1;
            mo.spin = rm.spin;
            mo.energyHartree = rm.ene;
            mo.occupancy = rm.occup;
            mo.symmetry = rm.sym;
            mo.coefficients.assign(size_t(basisIdx), 0.0);
            for (auto [ao1, cv] : rm.pairs) {
                if (ao1 >= 1 && ao1 <= basisIdx) mo.coefficients[size_t(ao1 - 1)] = cv;
            }
            if (orcaMode) {
                applyOrcaHighMSignCorrection(w, mo.coefficients);
            }
            w.orbitals.push_back(std::move(mo));
        }
        w.isUnrestricted = anyBeta;
        int zSum = 0;
        for (int z : atomZ) zSum += z;
        // Detect valence-only effective core charges (e.g. GFN1/GFN2-xTB Molden where [Atoms] writes full Z
        // while [GTO]/[MO] represent only valence electrons, e.g. O = 6 valence e- instead of 8!)
        auto gfnValenceZ = [](int z) -> int {
            if (z <= 2) return z;
            if (z <= 10) return z - 2;
            if (z <= 18) return z - 10;
            if (z >= 21 && z <= 30) return z - 18;
            if (z >= 31 && z <= 36) return z - 28;
            if (z >= 39 && z <= 48) return z - 36;
            if (z >= 49 && z <= 54) return z - 46;
            return elementInfo3D(z).valenceElectrons;
        };
        int valZSum = 0;
        for (int z : atomZ) valZSum += gfnValenceZ(z);
        int occInt = int(std::round(totalOcc));
        // Only apply xTB valence-only core-charge replacement when explicit xTB producer metadata or explicit xTB invocation
        // is present — NEVER guess from Gaussian exponent thresholds, which misclassifies diffuse all-electron cations (e.g. Be2+)!
        if (detectedXtb && valZSum < zSum) {
            w.effectiveNuclearCharges.resize(atomZ.size());
            for (size_t ai = 0; ai < atomZ.size(); ++ai) {
                w.effectiveNuclearCharges[ai] = double(gfnValenceZ(atomZ[ai]));
            }
            w.charge = valZSum - occInt;
        } else {
            w.charge = zSum - occInt;
        }
        w.quality = GaussianIntegrals::verifyWavefunctionOrthonormality(w);
        return w;
    };

    if (detectedOrcaTitle) {
        outWfn = buildCandidate(true);
    } else {
        WavefunctionData stdWfn = buildCandidate(false);
        if (stdWfn.quality.verified && stdWfn.quality.maxOrthonormalityError < 1e-2) {
            outWfn = std::move(stdWfn);
        } else {
            // Check if this is an untitled ORCA `orca_2mkl` Molden file or a Molden file needing shell self-overlap normalization!
            WavefunctionData orcaWfn = buildCandidate(true);
            if (orcaWfn.quality.verified &&
                orcaWfn.quality.maxOrthonormalityError < stdWfn.quality.maxOrthonormalityError * 0.01 &&
                orcaWfn.quality.maxOrthonormalityError < 1e-2) {
                outWfn = std::move(orcaWfn);
            } else {
                // Some Molden producers store unnormalized contracted shells (S_ii != 1): test normalizing each shell to S_ii = 1
                WavefunctionData renormWfn = stdWfn;
                for (auto& sh : renormWfn.shells) {
                    double sii = GaussianIntegrals::computeShellFirstAoSelfOverlap(sh);
                    if (sii > 1e-12 && std::abs(sii - 1.0) > 1e-6) {
                        double invS = 1.0 / std::sqrt(sii);
                        for (double& rc : sh.radialCoeffs) rc *= invS;
                    }
                }
                renormWfn.quality = GaussianIntegrals::verifyWavefunctionOrthonormality(renormWfn);
                if (orcaWfn.quality.maxOrthonormalityError < renormWfn.quality.maxOrthonormalityError &&
                    orcaWfn.quality.maxOrthonormalityError < stdWfn.quality.maxOrthonormalityError &&
                    orcaWfn.quality.maxOrthonormalityError < 1e-2) {
                    outWfn = std::move(orcaWfn);
                } else if (renormWfn.quality.maxOrthonormalityError < stdWfn.quality.maxOrthonormalityError) {
                    outWfn = std::move(renormWfn);
                } else {
                    outWfn = std::move(stdWfn);
                }
            }
        }
    }
    return true;
}

// ============================================================================
// 3. ORCA 6+ Native JSON (`orca_2json` / `JSONGBWFile`) Wavefunction Parser
// ============================================================================
bool WavefunctionPluginRegistry::parseOrcaJsonBytes(const std::string& jsonBytes,
                                                    WavefunctionData& outWfn,
                                                    std::string* outError) {
    QJsonParseError jErr{};
    QJsonDocument doc = QJsonDocument::fromJson(
        QByteArray::fromRawData(jsonBytes.data(), static_cast<qsizetype>(jsonBytes.size())), &jErr);
    if (doc.isNull() || !doc.isObject()) {
        if (outError) *outError = "ORCA JSON 语法解析失败: " + jErr.errorString().toStdString();
        return false;
    }

    QJsonObject root = doc.object();
    QJsonObject molObj = root.contains(QStringLiteral("Molecule")) ? root.value(QStringLiteral("Molecule")).toObject() : root;
    if (!molObj.contains(QStringLiteral("Atoms")) || !molObj.contains(QStringLiteral("MolecularOrbitals"))) {
        if (outError) *outError = "该 JSON 文件不包含 ORCA Molecule.Atoms 与 MolecularOrbitals 波函数数据（可能是属性摘要 JSON）。";
        return false;
    }

    outWfn = {};
    outWfn.formatId = "orca_json";
    outWfn.producerProgram = "ORCA (orca_2json)";
    outWfn.charge = molObj.value(QStringLiteral("Charge")).toInt(0);
    outWfn.multiplicity = std::max(1, molObj.value(QStringLiteral("Multiplicity")).toInt(1));
    QString hfTyp = molObj.value(QStringLiteral("HFTyp")).toVariant().toString().toUpper();
    outWfn.isUnrestricted = (hfTyp == QLatin1String("UHF") || hfTyp == QLatin1String("UKS") || hfTyp == QLatin1String("1"));

    QString coordUnits = molObj.value(QStringLiteral("CoordinateUnits")).toString(QStringLiteral("Bohr")).toLower();
    double coordToBohr = (coordUnits.startsWith(QLatin1String("ang"))) ? kAngstromToBohr : 1.0;

    QJsonArray atomsArr = molObj.value(QStringLiteral("Atoms")).toArray();
    int basisIdx = 0;
    std::vector<int> orcaPShellStarts;

    for (int ai = 0; ai < atomsArr.size(); ++ai) {
        QJsonObject aObj = atomsArr[ai].toObject();
        int z = aObj.value(QStringLiteral("ElementNumber")).toInt(0);
        if (z <= 0) z = atomicNumberFromSymbol3D(aObj.value(QStringLiteral("ElementLabel")).toString().toStdString());
        double zEff = aObj.value(QStringLiteral("NuclearCharge")).toDouble(double(z));
        QJsonArray cArr = aObj.value(QStringLiteral("Coords")).toArray();
        if (z <= 0 || cArr.size() < 3) continue;

        Vec3d posBohr{cArr[0].toDouble() * coordToBohr,
                      cArr[1].toDouble() * coordToBohr,
                      cArr[2].toDouble() * coordToBohr};
        int wfnAtomIdx = static_cast<int>(outWfn.atomicNumbers.size());
        outWfn.atomicNumbers.push_back(z);
        outWfn.effectiveNuclearCharges.push_back(zEff);
        outWfn.nuclearCoordsBohr.push_back(posBohr);

        QJsonArray basisArr = aObj.value(QStringLiteral("Basis")).toArray();
        for (int bi = 0; bi < basisArr.size(); ++bi) {
            QJsonObject bObj = basisArr[bi].toObject();
            int L = -1;
            if (bObj.contains(QStringLiteral("Shell"))) {
                QString shStr = bObj.value(QStringLiteral("Shell")).toString().trimmed().toLower();
                if (shStr == QLatin1String("s")) L = 0;
                else if (shStr == QLatin1String("p")) L = 1;
                else if (shStr == QLatin1String("d")) L = 2;
                else if (shStr == QLatin1String("f")) L = 3;
                else if (shStr == QLatin1String("g")) L = 4;
            }
            if (L < 0 && bObj.contains(QStringLiteral("AngularMomentum"))) {
                L = bObj.value(QStringLiteral("AngularMomentum")).toInt(-1);
            }
            if (L < 0 || L > 4) continue;

            QJsonArray expArr = bObj.value(QStringLiteral("Exponents")).toArray();
            QJsonArray coefArr = bObj.value(QStringLiteral("Coefficients")).toArray();
            if (expArr.isEmpty() || expArr.size() != coefArr.size()) continue;

            // ORCA uses pure spherical harmonics for D, F, G by default
            bool pure = (L >= 2);
            int nAo = pure ? BasisConventions::pureComponentCount(L) : BasisConventions::cartesianComponentCount(L);
            if (L == 1) orcaPShellStarts.push_back(basisIdx);

            CanonicalShell sh;
            sh.atomIndex = wfnAtomIdx;
            sh.angularMomentum = L;
            sh.isPureSpherical = pure;
            sh.centerBohr = posBohr;
            sh.firstBasisIndex = basisIdx;
            sh.basisCount = nAo;
            for (int k = 0; k < expArr.size(); ++k) {
                double alpha = expArr[k].toDouble();
                double dk = coefArr[k].toDouble();
                sh.exponents.push_back(alpha);
                // ORCA JSON MO coefficients multiply normalized primitive Gaussians
                sh.radialCoeffs.push_back(dk * BasisConventions::radialNormalizerKL(L, alpha));
            }
            outWfn.shells.push_back(std::move(sh));
            basisIdx += nAo;
        }
    }

    outWfn.totalBasisFunctions = basisIdx;
    if (basisIdx <= 0) {
        if (outError) *outError = "ORCA JSON 中未包含有效的基组壳层 (Basis)。";
        return false;
    }

    // Check if contracted AOs need contraction self-overlap normalization (safe check: H2/STO-3G in ORCA manual
    // already has S_00 = 1.0000000000, so invSqrt == 1.0 and leaves normalized contractions untouched!)
    for (auto& sh : outWfn.shells) {
        double sii = GaussianIntegrals::computeShellFirstAoSelfOverlap(sh);
        if (sii > 1e-12 && std::abs(sii - 1.0) > 1e-5) {
            double invS = 1.0 / std::sqrt(sii);
            for (double& rc : sh.radialCoeffs) rc *= invS;
        }
    }

    QJsonObject moBlock = molObj.value(QStringLiteral("MolecularOrbitals")).toObject();
    QString eUnit = moBlock.value(QStringLiteral("EnergyUnit")).toString(QStringLiteral("Eh")).toLower();
    double eToEh = (eUnit == QLatin1String("ev")) ? (1.0 / kHartreeToEv) : 1.0;

    auto decodeJsonMos = [&](const QJsonArray& moArr, SpinChannel defaultSpin, bool allowCombinedUnrestrictedSplit) -> bool {
        int explicitSpinCount = 0;
        for (int mi = 0; mi < moArr.size(); ++mi) {
            if (moArr[mi].toObject().contains(QStringLiteral("Spin"))) ++explicitSpinCount;
        }
        // Reject partially tagged MO arrays where some orbitals carry `Spin` and others omit it!
        if (explicitSpinCount > 0 && explicitSpinCount != moArr.size()) {
            return false;
        }
        const bool anyExplicitSpin = (explicitSpinCount == moArr.size() && !moArr.empty());
        if (allowCombinedUnrestrictedSplit && outWfn.isUnrestricted && !anyExplicitSpin && moArr.size() != basisIdx * 2) {
            return false; // Ambiguous untagged unrestricted MO count!
        }
        const bool splitHalfAsBeta = allowCombinedUnrestrictedSplit && outWfn.isUnrestricted &&
                                     !anyExplicitSpin && (moArr.size() == basisIdx * 2);
        for (int mi = 0; mi < moArr.size(); ++mi) {
            QJsonObject mObj = moArr[mi].toObject();
            QJsonArray cArr = mObj.value(QStringLiteral("MOCoefficients")).toArray();
            if (cArr.size() != basisIdx) return false;

            SpinChannel spin = defaultSpin;
            if (mObj.contains(QStringLiteral("Spin"))) {
                QString spStr = mObj.value(QStringLiteral("Spin")).toVariant().toString().trimmed().toLower();
                if (spStr == QLatin1String("alpha") || spStr == QLatin1String("a") || spStr == QLatin1String("0")) {
                    spin = SpinChannel::Alpha;
                } else if (spStr == QLatin1String("beta") || spStr == QLatin1String("b") ||
                           spStr == QLatin1String("1") || spStr == QLatin1String("-1")) {
                    spin = SpinChannel::Beta;
                    outWfn.isUnrestricted = true;
                } else {
                    return false; // Unrecognized spin tag!
                }
            } else if (splitHalfAsBeta && mi >= basisIdx) {
                spin = SpinChannel::Beta;
            }

            MolecularOrbital mo;
            mo.index1Based = (splitHalfAsBeta && mi >= basisIdx) ? (mi - basisIdx + 1) : (mi + 1);
            mo.spin = spin;
            mo.energyHartree = mObj.value(QStringLiteral("OrbitalEnergy")).toDouble(0.0) * eToEh;
            mo.occupancy = mObj.value(QStringLiteral("Occupancy")).toDouble(0.0);
            mo.symmetry = mObj.value(QStringLiteral("OrbitalSymmetry")).toString(QStringLiteral("A")).toStdString();
            mo.coefficients.resize(size_t(basisIdx), 0.0);
            for (int mu = 0; mu < basisIdx; ++mu) {
                mo.coefficients[size_t(mu)] = cArr[mu].toDouble();
            }

            // Native ORCA JSON P shell AO ordering is [Pz, Px, Py] -> permute to canonical [Px, Py, Pz]
            for (int pStart : orcaPShellStarts) {
                double pz = mo.coefficients[size_t(pStart + 0)];
                double px = mo.coefficients[size_t(pStart + 1)];
                double py = mo.coefficients[size_t(pStart + 2)];
                mo.coefficients[size_t(pStart + 0)] = px;
                mo.coefficients[size_t(pStart + 1)] = py;
                mo.coefficients[size_t(pStart + 2)] = pz;
            }
            applyOrcaHighMSignCorrection(outWfn, mo.coefficients);
            outWfn.orbitals.push_back(std::move(mo));
        }
        return true;
    };

    const bool hasSeparateBeta = moBlock.contains(QStringLiteral("BetaMOs"));
    if (moBlock.contains(QStringLiteral("MOs"))) {
        if (!decodeJsonMos(moBlock.value(QStringLiteral("MOs")).toArray(), SpinChannel::Alpha, !hasSeparateBeta)) {
            if (outError) *outError = "ORCA JSON MOCoefficients 维度与基函数总数不一致。";
            return false;
        }
    }
    if (hasSeparateBeta) {
        outWfn.isUnrestricted = true;
        if (!decodeJsonMos(moBlock.value(QStringLiteral("BetaMOs")).toArray(), SpinChannel::Beta, false)) {
            if (outError) *outError = "ORCA JSON BetaMOs 维度与基函数总数不一致。";
            return false;
        }
    }

    if (outWfn.orbitals.empty()) {
        if (outError) *outError = "ORCA JSON 中未解析到有效的 MOCoefficients 分子轨道系数。";
        return false;
    }

    outWfn.quality = GaussianIntegrals::verifyWavefunctionOrthonormality(outWfn);
    return true;
}

// ============================================================================
// 4. AIM Traditional Wavefunction (.wfn & .wfx) Native C++20 Parsers
// ============================================================================
namespace {

// Official AIM WFN/WFX TYPE code (1..35) -> exact Cartesian monomial exponents (ax, ay, az)!
// Includes WFN's unique Types 11..20 F-shell order (XXX, YYY, ZZZ, XXY, XXZ, YYZ, XYY, XZZ, YZZ, XYZ)!
CartesianMonomial wfnTypeToMonomial(int typeCode) {
    static constexpr CartesianMonomial kTable[36] = {
        {0, 0, 0}, // unused 0
        {0, 0, 0}, // 1: S
        {1, 0, 0}, {0, 1, 0}, {0, 0, 1}, // 2..4: PX, PY, PZ
        {2, 0, 0}, {0, 2, 0}, {0, 0, 2}, {1, 1, 0}, {1, 0, 1}, {0, 1, 1}, // 5..10: D
        // 11..20: WFN/WFX F order: XXX, YYY, ZZZ, XXY, XXZ, YYZ, XYY, XZZ, YZZ, XYZ
        {3, 0, 0}, {0, 3, 0}, {0, 0, 3},
        {2, 1, 0}, {2, 0, 1}, {0, 2, 1},
        {1, 2, 0}, {1, 0, 2}, {0, 1, 2},
        {1, 1, 1},
        // 21..35: G order: XXXX, YYYY, ZZZZ, XXXY, XXXZ, XYYY, YYYZ, XZZZ, YZZZ, XXYY, XXZZ, YYZZ, XXYZ, XYYZ, XYZZ
        {4, 0, 0}, {0, 4, 0}, {0, 0, 4},
        {3, 1, 0}, {3, 0, 1}, {1, 3, 0}, {0, 3, 1}, {1, 0, 3}, {0, 1, 3},
        {2, 2, 0}, {2, 0, 2}, {0, 2, 2},
        {2, 1, 1}, {1, 2, 1}, {1, 1, 2}
    };
    if (typeCode >= 1 && typeCode <= 35) return kTable[typeCode];
    return {0, 0, 0};
}

bool buildWfnFromPrimitives(const std::vector<int>& atomZ,
                            const std::vector<double>& atomZeff,
                            const std::vector<Vec3d>& coordsBohr,
                            const std::vector<int>& centres1Based,
                            const std::vector<int>& types1Based,
                            const std::vector<double>& exponents,
                            std::vector<MolecularOrbital>&& rawPrimMos,
                            const std::string& fmtId,
                            WavefunctionData& outWfn,
                            std::string* outError) {
    const size_t nPrims = exponents.size();
    if (atomZ.empty() || nPrims == 0 || centres1Based.size() != nPrims || types1Based.size() != nPrims || rawPrimMos.empty()) {
        if (outError) *outError = "WFN/WFX 原函数或分子轨道定义不完整。";
        return false;
    }

    outWfn = {};
    outWfn.formatId = fmtId;
    outWfn.producerProgram = toUpperStr(fmtId);
    outWfn.atomicNumbers = atomZ;
    outWfn.effectiveNuclearCharges = atomZeff;
    outWfn.nuclearCoordsBohr = coordsBohr;

    // Represent each WFN primitive cleanly as a 1-primitive CanonicalShell of angular momentum L = ax+ay+az
    // placing its coefficient exclusively into the matching canonical Cartesian monomial slot!
    // Since WFN coefficients already fold primitive normalization, radialCoeff = 1.0 / cartesianAngularFactor(ax,ay,az)
    // so expandShellAoToCartesianWeights multiplies by cartesianAngularFactor and yields exact 1.0 * C_file * x^a y^b z^c!
    std::vector<int> primToAoIndex(nPrims, 0);
    int basisCursor = 0;
    for (size_t p = 0; p < nPrims; ++p) {
        if (types1Based[p] < 1 || types1Based[p] > 35) {
            if (outError) *outError = "WFN/WFX 包含未知或不支持的原函数类型编号: " + std::to_string(types1Based[p]);
            return false;
        }
        if (centres1Based[p] < 1 || centres1Based[p] > int(coordsBohr.size())) {
            if (outError) *outError = "WFN/WFX 原函数中心编号越界: " + std::to_string(centres1Based[p]);
            return false;
        }
        if (!(exponents[p] > 0.0) || !std::isfinite(exponents[p])) {
            if (outError) *outError = "WFN/WFX 原函数指数非法。";
            return false;
        }
        CartesianMonomial mon = wfnTypeToMonomial(types1Based[p]);
        int L = mon.ax + mon.ay + mon.az;
        const auto& canMons = BasisConventions::canonicalCartesianMonomials(L);
        int compSlot = 0;
        for (size_t c = 0; c < canMons.size(); ++c) {
            if (canMons[c].ax == mon.ax && canMons[c].ay == mon.ay && canMons[c].az == mon.az) {
                compSlot = int(c);
                break;
            }
        }
        int atomIdx = centres1Based[p] - 1;
        int nCart = BasisConventions::cartesianComponentCount(L);

        CanonicalShell sh;
        sh.atomIndex = atomIdx;
        sh.angularMomentum = L;
        sh.isPureSpherical = false;
        sh.centerBohr = coordsBohr[size_t(atomIdx)];
        sh.firstBasisIndex = basisCursor;
        sh.basisCount = nCart;
        sh.exponents = {exponents[p]};
        sh.radialCoeffs = {1.0 / BasisConventions::cartesianAngularFactor(mon.ax, mon.ay, mon.az)};
        outWfn.shells.push_back(std::move(sh));

        primToAoIndex[p] = basisCursor + compSlot;
        basisCursor += nCart;
    }
    outWfn.totalBasisFunctions = basisCursor;

    bool anyVirtual = false;
    bool anyBeta = false;
    double occSum = 0.0;
    for (auto& pm : rawPrimMos) {
        if (pm.coefficients.size() != nPrims) {
            if (outError) *outError = "WFN/WFX 分子轨道原函数系数数量与原函数总数不一致。";
            return false;
        }
        if (pm.spin == SpinChannel::Beta) anyBeta = true;
        if (pm.occupancy <= 0.05) anyVirtual = true;
        occSum += pm.occupancy;
        std::vector<double> expanded(size_t(basisCursor), 0.0);
        for (size_t p = 0; p < nPrims; ++p) {
            expanded[size_t(primToAoIndex[p])] = pm.coefficients[p];
        }
        pm.coefficients = std::move(expanded);
        outWfn.orbitals.push_back(std::move(pm));
    }
    outWfn.isUnrestricted = anyBeta;
    outWfn.hasVirtualOrbitals = anyVirtual;
    double zSum = 0.0;
    for (double ze : atomZeff) zSum += ze;
    outWfn.charge = int(std::round(zSum - occSum));
    return true;
}

} // namespace

bool WavefunctionPluginRegistry::parseWfnText(const std::string& text,
                                              WavefunctionData& outWfn,
                                              std::string* outError) {
    std::istringstream iss(text);
    std::string title, countsLine;
    if (!std::getline(iss, title) || !std::getline(iss, countsLine)) {
        if (outError) *outError = "WFN 文件为空。";
        return false;
    }
    // Line 2: GAUSSIAN  nn MOL ORBITALS  pp PRIMITIVES  aa NUCLEI
    auto cToks = splitWs(countsLine);
    int nMo = 0, nPrims = 0, nAtoms = 0;
    for (size_t i = 0; i + 1 < cToks.size(); ++i) {
        if (toUpperStr(cToks[i + 1]).rfind("MOL", 0) == 0) nMo = std::atoi(cToks[i].c_str());
        if (toUpperStr(cToks[i + 1]).rfind("PRIM", 0) == 0) nPrims = std::atoi(cToks[i].c_str());
        if (toUpperStr(cToks[i + 1]).rfind("NUC", 0) == 0) nAtoms = std::atoi(cToks[i].c_str());
    }
    if (nMo <= 0 || nPrims <= 0 || nAtoms <= 0) {
        if (outError) *outError = "WFN 头部轨道/原函数/原子计数解析失败。";
        return false;
    }

    std::vector<int> atomZ;
    std::vector<double> atomZeff;
    std::vector<Vec3d> coordsBohr;
    std::string ln;
    for (int a = 0; a < nAtoms && std::getline(iss, ln); ++a) {
        auto lp = ln.find('(');
        auto rp = ln.find(')');
        std::string head = (lp != std::string::npos) ? ln.substr(0, lp) : ln;
        std::string tail = (rp != std::string::npos) ? ln.substr(rp + 1) : ln;
        auto hToks = splitWs(head);
        auto tToks = splitWs(tail);
        int z = hToks.empty() ? 6 : atomicNumberFromSymbol3D(hToks[0]);
        double x = 0, y = 0, zc = 0, chg = double(z);
        if (tToks.size() >= 3) {
            parseNum(tToks[0], x);
            parseNum(tToks[1], y);
            parseNum(tToks[2], zc);
            if (tToks.size() >= 6) parseNum(tToks.back(), chg);
        }
        if (z <= 0) z = std::max(1, int(std::round(chg)));
        atomZ.push_back(z);
        atomZeff.push_back(chg);
        coordsBohr.push_back({x, y, zc});
    }

    std::vector<int> centres, types;
    std::vector<double> exps;
    while (std::getline(iss, ln)) {
        std::string up = toUpperStr(trimStr(ln));
        if (up.rfind("CENTRE ASSIGNMENTS", 0) == 0) {
            for (const auto& t : splitWs(ln.substr(18))) centres.push_back(std::atoi(t.c_str()));
        } else if (up.rfind("TYPE ASSIGNMENTS", 0) == 0) {
            for (const auto& t : splitWs(ln.substr(16))) types.push_back(std::atoi(t.c_str()));
        } else if (up.rfind("EXPONENTS", 0) == 0) {
            for (const auto& t : splitWs(ln.substr(9))) { double v = 0; if (parseNum(t, v)) exps.push_back(v); }
        } else if (up.rfind("MO ", 0) == 0 || up.rfind("MO\t", 0) == 0) {
            break;
        }
    }

    std::vector<MolecularOrbital> mos;
    for (int m = 0; m < nMo; ++m) {
        if (m > 0 && !std::getline(iss, ln)) break;
        MolecularOrbital mo;
        mo.index1Based = m + 1;
        auto occPos = ln.find("OCC NO =");
        auto enePos = ln.find("ORB. ENERGY =");
        if (occPos != std::string::npos) {
            auto t = splitWs(ln.substr(occPos + 8));
            if (!t.empty()) parseNum(t[0], mo.occupancy);
        }
        if (enePos != std::string::npos) {
            auto t = splitWs(ln.substr(enePos + 13));
            if (!t.empty()) parseNum(t[0], mo.energyHartree);
        }
        while (int(mo.coefficients.size()) < nPrims && std::getline(iss, ln)) {
            for (const auto& t : splitWs(ln)) {
                double cv = 0.0;
                if (parseNum(t, cv)) mo.coefficients.push_back(cv);
            }
        }
        mos.push_back(std::move(mo));
    }

    return buildWfnFromPrimitives(atomZ, atomZeff, coordsBohr, centres, types, exps, std::move(mos), "wfn", outWfn, outError);
}

bool WavefunctionPluginRegistry::parseWfxText(const std::string& text,
                                              WavefunctionData& outWfn,
                                              std::string* outError) {
    auto extractTag = [&](const std::string& tag) -> std::string {
        std::string open = "<" + tag + ">";
        std::string close = "</" + tag + ">";
        auto p0 = text.find(open);
        auto p1 = text.find(close);
        if (p0 == std::string::npos || p1 == std::string::npos || p1 <= p0 + open.size()) return {};
        return text.substr(p0 + open.size(), p1 - (p0 + open.size()));
    };

    std::vector<int> atomZ;
    for (const auto& t : splitWs(extractTag("Atomic Numbers"))) atomZ.push_back(std::atoi(t.c_str()));
    std::vector<double> zEff;
    for (const auto& t : splitWs(extractTag("Nuclear Charges"))) { double v = 0; if (parseNum(t, v)) zEff.push_back(v); }
    std::vector<double> cRaw;
    for (const auto& t : splitWs(extractTag("Nuclear Cartesian Coordinates"))) { double v = 0; if (parseNum(t, v)) cRaw.push_back(v); }
    if (atomZ.empty() || cRaw.size() < atomZ.size() * 3) {
        if (outError) *outError = "WFX 缺少原子序数或笛卡尔坐标块。";
        return false;
    }
    if (zEff.size() != atomZ.size()) {
        zEff.clear();
        for (int z : atomZ) zEff.push_back(double(z));
    }
    std::vector<Vec3d> coordsBohr;
    for (size_t i = 0; i < atomZ.size(); ++i) coordsBohr.push_back({cRaw[i * 3], cRaw[i * 3 + 1], cRaw[i * 3 + 2]});

    std::vector<int> centres, types;
    std::vector<double> exps;
    for (const auto& t : splitWs(extractTag("Primitive Centers"))) centres.push_back(std::atoi(t.c_str()));
    for (const auto& t : splitWs(extractTag("Primitive Types"))) types.push_back(std::atoi(t.c_str()));
    for (const auto& t : splitWs(extractTag("Primitive Exponents"))) { double v = 0; if (parseNum(t, v)) exps.push_back(v); }

    std::vector<double> occs, enes;
    for (const auto& t : splitWs(extractTag("Molecular Orbital Occupation Numbers"))) { double v = 0; if (parseNum(t, v)) occs.push_back(v); }
    for (const auto& t : splitWs(extractTag("Molecular Orbital Energies"))) { double v = 0; if (parseNum(t, v)) enes.push_back(v); }
    // CRITICAL: WFX <Molecular Orbital Spin Types> contains multi-word lines like "Alpha and Beta", "Alpha", "Beta"!
    // Parse strictly line-by-line so "Alpha and Beta" is never split into 3 tokens!
    std::vector<std::string> spinLines;
    {
        std::istringstream spIss(extractTag("Molecular Orbital Spin Types"));
        std::string spLn;
        while (std::getline(spIss, spLn)) {
            std::string tr = trimStr(spLn);
            if (!tr.empty()) spinLines.push_back(tr);
        }
    }

    std::string moBlock = extractTag("Molecular Orbital Primitive Coefficients");
    std::vector<MolecularOrbital> mos;
    size_t pos = 0;
    int mIdx = 0;
    while (true) {
        auto endMo = moBlock.find("</MO Number>", pos);
        if (endMo == std::string::npos) break;
        size_t coeffStart = endMo + 12;
        auto nextMo = moBlock.find("<MO Number>", coeffStart);
        std::string chunk = (nextMo == std::string::npos) ? moBlock.substr(coeffStart) : moBlock.substr(coeffStart, nextMo - coeffStart);
        MolecularOrbital mo;
        mo.index1Based = mIdx + 1;
        if (size_t(mIdx) < occs.size()) mo.occupancy = occs[size_t(mIdx)];
        if (size_t(mIdx) < enes.size()) mo.energyHartree = enes[size_t(mIdx)];
        if (size_t(mIdx) < spinLines.size()) {
            std::string sl = toLowerStr(spinLines[size_t(mIdx)]);
            // Official AIMAll WFX Spin Types: "Alpha", "Beta", or "Alpha and Beta" (closed-shell doubly occupied)
            if (sl == "beta") {
                mo.spin = SpinChannel::Beta;
            } else if (sl == "alpha" || sl == "alpha and beta") {
                mo.spin = SpinChannel::Alpha;
            } else {
                if (outError) *outError = "WFX <Molecular Orbital Spin Types> 包含未知的自旋类型: " + spinLines[size_t(mIdx)];
                return false;
            }
        }
        for (const auto& t : splitWs(chunk)) {
            double cv = 0;
            if (parseNum(t, cv)) mo.coefficients.push_back(cv);
        }
        mos.push_back(std::move(mo));
        ++mIdx;
        if (nextMo == std::string::npos) break;
        pos = nextMo;
    }

    if (mos.empty() || spinLines.size() != mos.size()) {
        if (outError) *outError = "WFX 缺少完整的 <Molecular Orbital Spin Types> 自旋记录或行数与轨道总数不一致。";
        return false;
    }
    return buildWfnFromPrimitives(atomZ, zEff, coordsBohr, centres, types, exps, std::move(mos), "wfx", outWfn, outError);
}

// ============================================================================
// 5. Gaussian Cube (.cube / .cub) Volumetric Reader (Affine + Multi-Channel!)
// ============================================================================
bool WavefunctionPluginRegistry::parseGaussianCubeText(const std::string& text,
                                                       WavefunctionData& outWfn,
                                                       std::string* outError) {
    std::istringstream iss(text);
    std::string c1, c2, originLine, xLine, yLine, zLine;
    if (!std::getline(iss, c1) || !std::getline(iss, c2) ||
        !std::getline(iss, originLine) || !std::getline(iss, xLine) ||
        !std::getline(iss, yLine) || !std::getline(iss, zLine)) {
        if (outError) *outError = "Cube 文件头部不足 6 行。";
        return false;
    }

    auto parseStrictInt = [](const std::string& s, int& outI) -> bool {
        if (s.empty()) return false;
        char* endPtr = nullptr;
        errno = 0;
        long v = std::strtol(s.c_str(), &endPtr, 10);
        if (endPtr != s.c_str() + s.size() || errno == ERANGE ||
            v < std::numeric_limits<int>::min() || v > std::numeric_limits<int>::max()) {
            return false;
        }
        outI = static_cast<int>(v);
        return true;
    };

    auto oT = splitWs(originLine);
    auto xT = splitWs(xLine);
    auto yT = splitWs(yLine);
    auto zT = splitWs(zLine);
    if (oT.size() < 4 || xT.size() < 4 || yT.size() < 4 || zT.size() < 4) {
        if (outError) *outError = "Cube 网格原点或晶格步长轴格式错误。";
        return false;
    }

    int rawAtoms = 0;
    if (!parseStrictInt(oT[0], rawAtoms) || rawAtoms == std::numeric_limits<int>::min()) {
        if (outError) *outError = "Cube 原子总数头部整数非法。";
        return false;
    }
    const bool hasOrbitalDatasetHeader = (rawAtoms < 0);
    const int nAtoms = std::abs(rawAtoms);
    int channels = 1;
    if (oT.size() >= 5 && (!parseStrictInt(oT[4], channels) || channels <= 0)) {
        if (outError) *outError = "Cube 通道数头部整数非法。";
        return false;
    }

    int rawNx = 0, rawNy = 0, rawNz = 0;
    if (!parseStrictInt(xT[0], rawNx) || !parseStrictInt(yT[0], rawNy) || !parseStrictInt(zT[0], rawNz) ||
        rawNx == 0 || rawNy == 0 || rawNz == 0) {
        if (outError) *outError = "Cube 体素维度整数非法或为 0。";
        return false;
    }

    auto scaleAxis = [](int rawN) -> double { return (rawN < 0) ? kAngstromToBohr : 1.0; };
    double ox = 0, oy = 0, oz = 0;
    if (!parseNum(oT[1], ox) || !parseNum(oT[2], oy) || !parseNum(oT[3], oz)) {
        if (outError) *outError = "Cube 原点浮点坐标解析失败。";
        return false;
    }
    double origScale = (rawNx < 0 && rawNy < 0 && rawNz < 0) ? kAngstromToBohr : 1.0;

    double ax0 = 0, ax1 = 0, ax2 = 0;
    double ay0 = 0, ay1 = 0, ay2 = 0;
    double az0 = 0, az1 = 0, az2 = 0;
    if (!parseNum(xT[1], ax0) || !parseNum(xT[2], ax1) || !parseNum(xT[3], ax2) ||
        !parseNum(yT[1], ay0) || !parseNum(yT[2], ay1) || !parseNum(yT[3], ay2) ||
        !parseNum(zT[1], az0) || !parseNum(zT[2], az1) || !parseNum(zT[3], az2)) {
        if (outError) *outError = "Cube 晶格步长轴向量解析失败。";
        return false;
    }

    outWfn = {};
    outWfn.formatId = "cube";
    outWfn.producerProgram = "Gaussian Cube";
    outWfn.methodAndBasis = trimStr(c1);
    outWfn.hasKnownCharge = false; // Standard .cube headers do not specify molecular net charge or field semantics!

    std::string ln;
    for (int a = 0; a < nAtoms; ++a) {
        if (!std::getline(iss, ln)) {
            if (outError) *outError = "Cube 原子列表行数不足。";
            return false;
        }
        auto at = splitWs(ln);
        if (at.size() < 5) {
            if (outError) *outError = "Cube 原子记录字段不足 5 列。";
            return false;
        }
        int z = 0;
        double zEff = 0, x = 0, y = 0, zc = 0;
        if (!parseStrictInt(at[0], z) || z <= 0 || z > 118 || !parseNum(at[1], zEff) ||
            !parseNum(at[2], x) || !parseNum(at[3], y) || !parseNum(at[4], zc)) {
            if (outError) *outError = "Cube 原子坐标或核电荷解析失败。";
            return false;
        }
        outWfn.atomicNumbers.push_back(z);
        outWfn.effectiveNuclearCharges.push_back(zEff > 0.0 ? zEff : double(z));
        outWfn.nuclearCoordsBohr.push_back({x * origScale, y * origScale, zc * origScale});
    }

    std::vector<int> datasetIds;
    if (hasOrbitalDatasetHeader) {
        int mSets = 0;
        std::string tok;
        if (!(iss >> tok) || !parseStrictInt(tok, mSets)) {
            if (outError) *outError = "Cube 多轨道数据集头部整数格式非法。";
            return false;
        }
        if (mSets <= 0 || mSets > 256) {
            if (outError) *outError = "Cube 多轨道数据集数量越界。";
            return false;
        }
        channels = mSets;
        for (int s = 0; s < mSets; ++s) {
            int dsId = 0;
            if (!(iss >> tok) || !parseStrictInt(tok, dsId)) {
                if (outError) *outError = "Cube 多轨道编号列表不完整或包含非法整数。";
                return false;
            }
            datasetIds.push_back(dsId);
        }
    }

    const int64_t nx = std::llabs(int64_t(rawNx));
    const int64_t ny = std::llabs(int64_t(rawNy));
    const int64_t nz = std::llabs(int64_t(rawNz));
    if (channels <= 0 || channels > 256 || nx <= 0 || ny <= 0 || nz <= 0 ||
        nx > 2048 || ny > 2048 || nz > 2048) {
        if (outError) *outError = "Cube 维度或通道数超出安全上限。";
        return false;
    }
    const uint64_t nVox64 = uint64_t(nx) * uint64_t(ny) * uint64_t(nz);
    const uint64_t totalFloats64 = nVox64 * uint64_t(channels);
    if (nVox64 == 0 || totalFloats64 > 64000000ULL) { // <= 256 MiB aggregate float budget
        if (outError) *outError = "Cube 总体素×通道内存超出 256 MiB 安全上限。";
        return false;
    }
    const size_t nVox = static_cast<size_t>(nVox64);

    outWfn.preloadedGrids.resize(size_t(channels));
    for (int ch = 0; ch < channels; ++ch) {
        auto& g = outWfn.preloadedGrids[size_t(ch)];
        g.originBohr = {ox * origScale, oy * origScale, oz * origScale};
        g.axisXBohr = Vec3d{ax0, ax1, ax2} * scaleAxis(rawNx);
        g.axisYBohr = Vec3d{ay0, ay1, ay2} * scaleAxis(rawNy);
        g.axisZBohr = Vec3d{az0, az1, az2} * scaleAxis(rawNz);
        g.nx = int(nx); g.ny = int(ny); g.nz = int(nz);
        if (g.voxelVolumeBohr3() <= 1e-12) {
            if (outError) *outError = "Cube 晶格步长轴共面或奇异（体素体积为 0）。";
            return false;
        }
        g.kind = VolumetricFieldKind::ImportedCubeField;
        g.label = (ch < int(datasetIds.size()))
            ? ("Cube MO #" + std::to_string(datasetIds[size_t(ch)]))
            : trimStr(c1.empty() ? "Imported Cube" : c1);
        g.values.assign(nVox, 0.0f);
    }

    std::string valTok;
    for (size_t v = 0; v < nVox; ++v) {
        for (int ch = 0; ch < channels; ++ch) {
            if (!(iss >> valTok)) {
                if (outError) *outError = "Cube 体素数据被截断（未读满 nx*ny*nz*channels 个数值）。";
                return false;
            }
            double fv = 0.0;
            if (!parseNum(valTok, fv) || std::abs(fv) > double(std::numeric_limits<float>::max())) {
                if (outError) *outError = "Cube 包含非法或溢出的浮点体素值: " + valTok;
                return false;
            }
            outWfn.preloadedGrids[size_t(ch)].values[v] = static_cast<float>(fv);
        }
    }
    std::string trailingTok;
    if (iss >> trailingTok) {
        if (outError) *outError = "Cube 体素数据条目数超出 nx*ny*nz*channels 声明维度（存在多余尾部数值）。";
        return false;
    }
    return !outWfn.preloadedGrids.empty();
}

// ============================================================================
// 6. ORCA `.out` Inline Basis + MO Parser (`Print[P_Basis] 2` + `Print[P_MOs] 1`)
// ============================================================================
bool WavefunctionPluginRegistry::parseOrcaOutWavefunctionText(const std::string& text,
                                                              WavefunctionData& outWfn,
                                                              std::string* outError) {
    if (text.find("BASIS SET IN INPUT FORMAT") == std::string::npos ||
        text.find("MOLECULAR ORBITALS") == std::string::npos) {
        if (outError) *outError = "该 ORCA .out 未开启基组与轨道系数输出（请在输入中加入 %output Print[P_Basis] 2 Print[P_MOs] 1 end，或导入 .gbw / .orca.json / .molden.input）。";
        return false;
    }

    std::istringstream iss(text);
    std::vector<std::string> lines;
    std::string ln;
    while (std::getline(iss, ln)) {
        if (!ln.empty() && ln.back() == '\r') ln.pop_back();
        lines.push_back(ln);
    }

    // 1. Extract final geometry + element basis definitions + final MOLECULAR ORBITALS table
    std::vector<int> atomZ;
    std::vector<double> atomZeff;
    std::vector<std::string> atomSym;
    std::vector<Vec3d> atomBohr;

    struct ElemShellDef {
        int L = 0;
        std::vector<double> exps;
        std::vector<double> coeffs;
    };
    std::unordered_map<std::string, std::vector<ElemShellDef>> basisBySym;
    size_t lastMoSectionLine = std::string::npos;

    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string& L = lines[i];
        if (L.find("CARTESIAN COORDINATES (A.U.)") != std::string::npos && i + 3 < lines.size()) {
            size_t k = i + 3;
            std::vector<int> zV;
            std::vector<double> zEffV;
            std::vector<std::string> sV;
            std::vector<Vec3d> pV;
            while (k < lines.size()) {
                std::string tr = trimStr(lines[k]);
                if (tr.empty() || tr[0] == '-' || tr[0] == '*') break;
                auto t = splitWs(tr);
                // NO LB ZA FRAG MASS X Y Z
                if (t.size() >= 8) {
                    double zaD = 0.0;
                    if (!parseNum(t[2], zaD) || !std::isfinite(zaD) || zaD < 0.0 || zaD > 118.5 ||
                        std::abs(zaD - std::round(zaD)) > 0.05) {
                        if (outError) *outError = "ORCA .out 原子坐标块包含非法的核电荷 (ZA) 字段: " + t[2];
                        return false;
                    }
                    int z = static_cast<int>(std::lround(zaD));
                    if (z == 0) {
                        // Ghost basis center in ORCA has ZA == 0.0
                        std::string cleanSym = t[1];
                        if (!cleanSym.empty() && cleanSym.back() == ':') cleanSym.pop_back();
                        z = atomicNumberFromSymbol3D(cleanSym);
                    }
                    double x = 0, y = 0, zc = 0;
                    if (z <= 0 || z > 118 || !parseNum(t[5], x) || !parseNum(t[6], y) || !parseNum(t[7], zc)) {
                        if (outError) *outError = "ORCA .out 原子坐标行解析失败。";
                        return false;
                    }
                    zV.push_back(z);
                    zEffV.push_back(zaD);
                    sV.push_back(t[1]);
                    pV.push_back({x, y, zc});
                }
                ++k;
            }
            if (!zV.empty()) {
                atomZ = std::move(zV);
                atomZeff = std::move(zEffV);
                atomSym = std::move(sV);
                atomBohr = std::move(pV);
            }
        } else if (L.find("BASIS SET IN INPUT FORMAT") != std::string::npos) {
            size_t k = i + 2;
            while (k < lines.size() && lines[k].find("----") == std::string::npos) {
                std::string tr = trimStr(lines[k]);
                if (tr.rfind("# Basis set for element", 0) == 0 && k + 1 < lines.size()) {
                    ++k;
                    auto ng = splitWs(lines[k]); // `NewGTO C`
                    if (ng.size() >= 2) {
                        std::string sym = ng[1];
                        std::vector<ElemShellDef> defs;
                        ++k;
                        while (k < lines.size()) {
                            std::string sl = trimStr(lines[k]);
                            if (toLowerStr(sl) == "end" || toLowerStr(sl) == "end;") { ++k; break; }
                            auto st = splitWs(sl);
                            if (st.size() >= 2) {
                                std::string shS = toUpperStr(st[0]);
                                int nP = std::atoi(st[1].c_str());
                                int angL = (shS == "S") ? 0 : (shS == "P") ? 1 : (shS == "D") ? 2 : (shS == "F") ? 3 : 4;
                                ElemShellDef ed;
                                ed.L = angL;
                                ++k;
                                for (int p = 0; p < nP && k < lines.size(); ++p, ++k) {
                                    auto pt = splitWs(lines[k]);
                                    // `1   13.010000   0.019685`
                                    double ex = 0, cf = 0;
                                    if (pt.size() >= 3 && parseNum(pt[1], ex) && parseNum(pt[2], cf)) {
                                        ed.exps.push_back(ex);
                                        ed.coeffs.push_back(cf);
                                    }
                                }
                                if (!ed.exps.empty()) defs.push_back(std::move(ed));
                                continue;
                            }
                            ++k;
                        }
                        basisBySym[sym] = std::move(defs);
                        continue;
                    }
                }
                ++k;
            }
        } else if (trimStr(L) == "MOLECULAR ORBITALS" && i + 1 < lines.size() && lines[i + 1].find("----") != std::string::npos) {
            lastMoSectionLine = i;
        }
    }

    if (atomZ.empty() || basisBySym.empty() || lastMoSectionLine == std::string::npos) {
        if (outError) *outError = "ORCA .out 基组或最后一步轨道块不完整。";
        return false;
    }

    outWfn = {};
    outWfn.formatId = "orca_out";
    outWfn.producerProgram = "ORCA (.out)";
    outWfn.atomicNumbers = atomZ;
    outWfn.effectiveNuclearCharges = (atomZeff.size() == atomZ.size()) ? atomZeff : std::vector<double>{};
    if (outWfn.effectiveNuclearCharges.empty()) {
        for (int z : atomZ) outWfn.effectiveNuclearCharges.push_back(double(z));
    }
    outWfn.nuclearCoordsBohr = atomBohr;

    int basisIdx = 0;
    std::vector<int> orcaPShellStarts;
    for (size_t a = 0; a < atomZ.size(); ++a) {
        std::string key = atomSym[a];
        if (!basisBySym.count(key) && !key.empty() && key.back() == ':') {
            key.pop_back();
        }
        if (!basisBySym.count(key)) key = elementInfo3D(atomZ[a]).symbol;
        if (!basisBySym.count(key)) {
            if (outError) *outError = "ORCA .out 中缺少元素 " + key + " 的 NewGTO 基组块。";
            return false;
        }
        for (const auto& ed : basisBySym[key]) {
            if (ed.L > 4) continue;
            bool pure = (ed.L >= 2);
            int nAo = pure ? BasisConventions::pureComponentCount(ed.L) : BasisConventions::cartesianComponentCount(ed.L);
            if (ed.L == 1) orcaPShellStarts.push_back(basisIdx);
            CanonicalShell sh;
            sh.atomIndex = int(a);
            sh.angularMomentum = ed.L;
            sh.isPureSpherical = pure;
            sh.centerBohr = atomBohr[a];
            sh.firstBasisIndex = basisIdx;
            sh.basisCount = nAo;
            for (size_t p = 0; p < ed.exps.size(); ++p) {
                sh.exponents.push_back(ed.exps[p]);
                sh.radialCoeffs.push_back(ed.coeffs[p] * BasisConventions::radialNormalizerKL(ed.L, ed.exps[p]));
            }
            outWfn.shells.push_back(std::move(sh));
            basisIdx += nAo;
        }
    }
    outWfn.totalBasisFunctions = basisIdx;

    // Normalize contracted AOs to S_ii = 1 without allocating a global N_b x N_b matrix
    for (auto& sh : outWfn.shells) {
        double sii = GaussianIntegrals::computeShellFirstAoSelfOverlap(sh);
        if (sii > 1e-12 && std::abs(sii - 1.0) > 1e-5) {
            double invS = 1.0 / std::sqrt(sii);
            for (double& rc : sh.radialCoeffs) rc *= invS;
        }
    }

    // Parse ORCA MOLECULAR ORBITALS 6-column blocks!
    size_t k = lastMoSectionLine + 2;
    SpinChannel curSpin = SpinChannel::Alpha;
    while (k + 4 < lines.size()) {
        std::string tr = trimStr(lines[k]);
        if (tr.empty()) { ++k; continue; }
        if (tr[0] == '-' || tr[0] == '*') break;
        auto idxToks = splitWs(tr);
        bool allInts = !idxToks.empty();
        for (const auto& t : idxToks) {
            for (char c : t) if (!std::isdigit(static_cast<unsigned char>(c))) allInts = false;
        }
        if (!allInts) break;
        const size_t nCols = idxToks.size();
        int firstMoIdx = std::atoi(idxToks[0].c_str());
        if (firstMoIdx == 0 && !outWfn.orbitals.empty()) {
            curSpin = SpinChannel::Beta;
            outWfn.isUnrestricted = true;
        }

        auto eneToks = splitWs(lines[k + 1]);
        auto occToks = splitWs(lines[k + 2]);
        k += 4; // skip `--------` separator line

        std::vector<MolecularOrbital> blkMos(nCols);
        for (size_t c = 0; c < nCols; ++c) {
            blkMos[c].index1Based = std::atoi(idxToks[c].c_str()) + 1;
            blkMos[c].spin = curSpin;
            if (c < eneToks.size()) parseNum(eneToks[c], blkMos[c].energyHartree);
            if (c < occToks.size()) parseNum(occToks[c], blkMos[c].occupancy);
            blkMos[c].coefficients.assign(size_t(basisIdx), 0.0);
        }
        for (int mu = 0; mu < basisIdx && k < lines.size(); ++mu, ++k) {
            auto rToks = splitWs(lines[k]);
            // Format: `0C   1s   0.123456  -0.234567 ...` -> last nCols tokens are coefficients!
            if (rToks.size() >= 2 + nCols) {
                size_t startCol = rToks.size() - nCols;
                for (size_t c = 0; c < nCols; ++c) {
                    parseNum(rToks[startCol + c], blkMos[c].coefficients[size_t(mu)]);
                }
            }
        }
        for (auto& bm : blkMos) {
            for (int pStart : orcaPShellStarts) {
                double pz = bm.coefficients[size_t(pStart + 0)];
                double px = bm.coefficients[size_t(pStart + 1)];
                double py = bm.coefficients[size_t(pStart + 2)];
                bm.coefficients[size_t(pStart + 0)] = px;
                bm.coefficients[size_t(pStart + 1)] = py;
                bm.coefficients[size_t(pStart + 2)] = pz;
            }
            applyOrcaHighMSignCorrection(outWfn, bm.coefficients);
            outWfn.orbitals.push_back(std::move(bm));
        }
    }

    outWfn.quality = GaussianIntegrals::verifyWavefunctionOrthonormality(outWfn);
    return !outWfn.orbitals.empty();
}

Mol3DDocument WavefunctionPluginRegistry::documentFromWavefunction(const WavefunctionData& wfn) {
    Mol3DDocument doc;
    doc.title = wfn.methodAndBasis.empty() ? wfn.producerProgram : wfn.methodAndBasis;
    doc.netCharge = wfn.charge;
    doc.spinMultiplicity = std::max(1, wfn.multiplicity);
    if (wfn.hasTotalEnergy) {
        doc.energyHartree = wfn.totalEnergyHartree;
        doc.hasEnergy = true;
        doc.energyMethodLabel = wfn.producerProgram;
    }
    for (size_t i = 0; i < wfn.atomicNumbers.size() && i < wfn.nuclearCoordsBohr.size(); ++i) {
        int ai = doc.addAtom(wfn.atomicNumbers[i], wfn.nuclearCoordsBohr[i] * kBohrToAngstrom);
        const bool isCounterpoiseOrBqGhost =
            (wfn.atomicNumbers[i] <= 0) ||
            (i < wfn.effectiveNuclearCharges.size() && wfn.effectiveNuclearCharges[i] <= 1.0e-6);
        doc.atoms[size_t(ai)].isGhost = isCounterpoiseOrBqGhost;
        if (!isCounterpoiseOrBqGhost && i < wfn.atomicMassesAmu.size() && wfn.atomicMassesAmu[i] > 0.05) {
            double m = wfn.atomicMassesAmu[i];
            int roundedA = static_cast<int>(std::lround(m));
            // Always preserve explicit producer mass in customMassAmu so exact decimal masses (e.g. 12.001) round-trip verbatim!
            doc.atoms[size_t(ai)].customMassAmu = m;
            double stdM = elementInfo3D(wfn.atomicNumbers[i]).atomicMass;
            if (roundedA > 0 && std::abs(m - exactIsotopeMass3D(wfn.atomicNumbers[i], roundedA)) < 1.0e-4 &&
                (std::abs(m - stdM) > 0.08 || (wfn.atomicNumbers[i] == 1 && roundedA >= 2))) {
                doc.atoms[size_t(ai)].isotope = roundedA;
            }
        }
    }
    // Compute Mulliken atomic partial charges q_A = Z_eff,A - sum_{mu in A} (P S)_{mu,mu} via shell-row-blocked accumulation!
    if (!wfn.shells.empty() && wfn.totalBasisFunctions > 0 && !doc.atoms.empty()) {
        std::vector<double> grossPop;
        if (GaussianIntegrals::computeMullikenGrossAtomPopulations(wfn, doc.atoms.size(), grossPop)) {
            for (size_t a = 0; a < doc.atoms.size(); ++a) {
                double zEff = (a < wfn.effectiveNuclearCharges.size() && wfn.effectiveNuclearCharges[a] >= 0.0)
                    ? wfn.effectiveNuclearCharges[a]
                    : double(doc.atoms[a].atomicNumber);
                doc.atoms[a].partialCharge = zEff - grossPop[a];
                doc.atoms[a].hasPartialCharge = true;
            }
            doc.partialChargeScheme = "Mulliken";
        }
    }
    if (wfn.hasDipole) {
        doc.dipoleDebye = wfn.dipoleDebye;
        if (!doc.atoms.empty()) doc.dipoleFrameRefPos0 = doc.atoms[0].pos;
        doc.hasDipole = true;
    }
    if (wfn.cartesianHessian.valid) {
        doc.cartesianHessian = wfn.cartesianHessian;
        SpectroscopyAndHessian::recomputeVibrationsFromHessian(doc);
    }
    doc.perceiveBondsFromDistances(1.24);
    return doc;
}

// ============================================================================
// External Converter Discovery (`formchk`, `orca_2json`, `orca_2mkl`)
// ============================================================================
namespace {

std::string findExternalTool(const char* envVar, const char* settingsKey, const QString& binName, const QStringList& extraDirs) {
    QByteArray ev = qgetenv(envVar);
    if (!ev.isEmpty() && QFileInfo(QString::fromUtf8(ev)).isExecutable()) {
        return QString::fromUtf8(ev).toStdString();
    }
    QSettings settings(QSettings::defaultFormat(), QSettings::UserScope, QStringLiteral("Jimmy"), QStringLiteral("JChemDraft"));
    QString cfg = settings.value(QString::fromLatin1(settingsKey)).toString().trimmed();
    if (!cfg.isEmpty() && QFileInfo(cfg).isExecutable()) return cfg.toStdString();

    QString p = QStandardPaths::findExecutable(binName);
    if (!p.isEmpty()) return p.toStdString();

    for (const QString& d : extraDirs) {
        if (d.isEmpty()) continue;
        QString cand = QDir(d).filePath(binName);
        if (QFileInfo(cand).isExecutable()) return cand.toStdString();
    }
    return {};
}

} // namespace

std::string WavefunctionPluginRegistry::locateFormchkExecutable() {
    QString gaussDir = QString::fromUtf8(qgetenv("GAUSS_EXEDIR"));
    return findExternalTool("JCHEMDRAFT_FORMCHK_BIN", "qm/formchkPath", QStringLiteral("formchk"),
                            {gaussDir, QStringLiteral("/Applications/g16"), QStringLiteral("/opt/g16")});
}

std::string WavefunctionPluginRegistry::locateOrca2JsonExecutable() {
    QString orcaDir = QString::fromUtf8(qgetenv("ORCA_DIR"));
    return findExternalTool("JCHEMDRAFT_ORCA_2JSON_BIN", "qm/orca2jsonPath", QStringLiteral("orca_2json"),
                            {orcaDir, QStringLiteral("/opt/orca"), QDir::homePath() + QStringLiteral("/orca")});
}

std::string WavefunctionPluginRegistry::locateOrca2MklExecutable() {
    QString orcaDir = QString::fromUtf8(qgetenv("ORCA_DIR"));
    return findExternalTool("JCHEMDRAFT_ORCA_2MKL_BIN", "qm/orca2mklPath", QStringLiteral("orca_2mkl"),
                            {orcaDir, QStringLiteral("/opt/orca"), QDir::homePath() + QStringLiteral("/orca")});
}

// ============================================================================
// Built-in Concrete Plugin Wrappers
// ============================================================================
namespace {

class BuiltinFchkPlugin final : public IWavefunctionFormatPlugin {
public:
    std::string pluginId() const override { return "builtin.gaussian_fchk"; }
    std::string displayName() const override { return "Gaussian Formatted Checkpoint (.fchk/.fch)"; }
    std::vector<std::string> supportedExtensions() const override { return {"fchk", "fch"}; }
    bool canParseFile(const std::string& path, const std::string& hdr) const override {
        QString ext = QFileInfo(QString::fromStdString(path)).suffix().toLower();
        return ext == QLatin1String("fchk") || ext == QLatin1String("fch") ||
               hdr.find("Atomic numbers                             I   N=") != std::string::npos;
    }
    bool parseWavefunction(const std::string& path, WavefunctionData& out, std::string* err) const override {
        std::string txt;
        if (!readAllUtf8(path, txt, err)) return false;
        if (!WavefunctionPluginRegistry::parseGaussianFchkText(txt, out, err)) return false;
        out.sourcePath = path;
        return true;
    }
};

class BuiltinMoldenPlugin final : public IWavefunctionFormatPlugin {
public:
    std::string pluginId() const override { return "builtin.molden"; }
    std::string displayName() const override { return "Molden / ORCA Molden Wavefunction (.molden/.molden.input)"; }
    std::vector<std::string> supportedExtensions() const override { return {"molden", "input"}; }
    bool canParseFile(const std::string& path, const std::string& hdr) const override {
        QString fn = QFileInfo(QString::fromStdString(path)).fileName().toLower();
        return fn.endsWith(QLatin1String(".molden")) || fn.endsWith(QLatin1String(".molden.input")) ||
               toLowerStr(hdr).find("[molden format]") != std::string::npos;
    }
    bool parseWavefunction(const std::string& path, WavefunctionData& out, std::string* err) const override {
        std::string txt;
        if (!readAllUtf8(path, txt, err)) return false;
        if (!WavefunctionPluginRegistry::parseMoldenText(txt, out, err)) return false;
        out.sourcePath = path;
        return true;
    }
};

class BuiltinOrcaJsonPlugin final : public IWavefunctionFormatPlugin {
public:
    std::string pluginId() const override { return "builtin.orca_json"; }
    std::string displayName() const override { return "ORCA 6+ Wavefunction JSON (.json/.orca.json)"; }
    std::vector<std::string> supportedExtensions() const override { return {"json"}; }
    bool canParseFile(const std::string& path, const std::string& hdr) const override {
        QString ext = QFileInfo(QString::fromStdString(path)).suffix().toLower();
        return ext == QLatin1String("json") &&
               (hdr.find("\"Molecule\"") != std::string::npos || hdr.find("\"MolecularOrbitals\"") != std::string::npos);
    }
    bool parseWavefunction(const std::string& path, WavefunctionData& out, std::string* err) const override {
        std::string txt;
        if (!readAllUtf8(path, txt, err)) return false;
        if (!WavefunctionPluginRegistry::parseOrcaJsonBytes(txt, out, err)) return false;
        out.sourcePath = path;
        return true;
    }
};

class BuiltinWfnWfxPlugin final : public IWavefunctionFormatPlugin {
public:
    std::string pluginId() const override { return "builtin.wfn_wfx"; }
    std::string displayName() const override { return "AIM Wavefunction (.wfn/.wfx)"; }
    std::vector<std::string> supportedExtensions() const override { return {"wfn", "wfx"}; }
    bool canParseFile(const std::string& path, const std::string& hdr) const override {
        QString ext = QFileInfo(QString::fromStdString(path)).suffix().toLower();
        return ext == QLatin1String("wfn") || ext == QLatin1String("wfx") ||
               hdr.find("<Nuclear Cartesian Coordinates>") != std::string::npos;
    }
    bool parseWavefunction(const std::string& path, WavefunctionData& out, std::string* err) const override {
        std::string txt;
        if (!readAllUtf8(path, txt, err)) return false;
        QString ext = QFileInfo(QString::fromStdString(path)).suffix().toLower();
        bool ok = (ext == QLatin1String("wfx") || txt.find("<Atomic Numbers>") != std::string::npos)
            ? WavefunctionPluginRegistry::parseWfxText(txt, out, err)
            : WavefunctionPluginRegistry::parseWfnText(txt, out, err);
        if (ok) out.sourcePath = path;
        return ok;
    }
};

class BuiltinCubePlugin final : public IWavefunctionFormatPlugin {
public:
    std::string pluginId() const override { return "builtin.gaussian_cube"; }
    std::string displayName() const override { return "Gaussian Volumetric Cube (.cube/.cub)"; }
    std::vector<std::string> supportedExtensions() const override { return {"cube", "cub"}; }
    bool canParseFile(const std::string& path, const std::string&) const override {
        QString ext = QFileInfo(QString::fromStdString(path)).suffix().toLower();
        return ext == QLatin1String("cube") || ext == QLatin1String("cub");
    }
    bool parseWavefunction(const std::string& path, WavefunctionData& out, std::string* err) const override {
        std::string txt;
        if (!readAllUtf8(path, txt, err)) return false;
        if (!WavefunctionPluginRegistry::parseGaussianCubeText(txt, out, err)) return false;
        out.sourcePath = path;
        return true;
    }
};

class BuiltinOrcaOutPlugin final : public IWavefunctionFormatPlugin {
public:
    std::string pluginId() const override { return "builtin.orca_out_wfn"; }
    std::string displayName() const override { return "ORCA Output Embedded Wavefunction (.out)"; }
    std::vector<std::string> supportedExtensions() const override { return {"out", "log"}; }
    bool canParseFile(const std::string& path, const std::string& hdr) const override {
        QString ext = QFileInfo(QString::fromStdString(path)).suffix().toLower();
        return (ext == QLatin1String("out") || ext == QLatin1String("log")) &&
               hdr.find("O   R   C   A") != std::string::npos;
    }
    bool parseWavefunction(const std::string& path, WavefunctionData& out, std::string* err) const override {
        std::string txt;
        if (!readAllUtf8(path, txt, err)) return false;
        if (!WavefunctionPluginRegistry::parseOrcaOutWavefunctionText(txt, out, err)) return false;
        out.sourcePath = path;
        return true;
    }
};

// Multiwfn-Style Transparent Binary `.chk` & `.gbw` Bridge Plugin
class BuiltinBinaryCheckpointBridgePlugin final : public IWavefunctionFormatPlugin {
public:
    std::string pluginId() const override { return "builtin.binary_chk_gbw_bridge"; }
    std::string displayName() const override { return "Gaussian .chk / ORCA .gbw Binary Checkpoint Bridge"; }
    std::vector<std::string> supportedExtensions() const override { return {"chk", "gbw"}; }
    bool canParseFile(const std::string& path, const std::string&) const override {
        QString ext = QFileInfo(QString::fromStdString(path)).suffix().toLower();
        return ext == QLatin1String("chk") || ext == QLatin1String("gbw");
    }

    bool parseWavefunction(const std::string& path, WavefunctionData& out, std::string* err) const override {
        QFileInfo fi(QString::fromStdString(path));
        const QString ext = fi.suffix().toLower();
        const QDir dir = fi.absoluteDir();
        const QString stem = fi.completeBaseName();

        // Guard against a text .fchk or .molden renamed with .chk/.gbw
        {
            QFile probe(fi.absoluteFilePath());
            if (probe.open(QIODevice::ReadOnly)) {
                QByteArray head = probe.read(4096);
                std::string hs(head.constData(), size_t(head.size()));
                if (hs.find("Atomic numbers") != std::string::npos) {
                    std::string full;
                    if (readAllUtf8(path, full, err) && WavefunctionPluginRegistry::parseGaussianFchkText(full, out, err)) {
                        out.sourcePath = path;
                        return true;
                    }
                }
                if (toLowerStr(hs).find("[molden format]") != std::string::npos) {
                    std::string full;
                    if (readAllUtf8(path, full, err) && WavefunctionPluginRegistry::parseMoldenText(full, out, err)) {
                        out.sourcePath = path;
                        return true;
                    }
                }
            }
        }

        if (ext == QLatin1String("chk")) {
            // 1. Prefer running local `formchk -3` in an isolated QTemporaryDir when installed so exact binary identity is guaranteed!
            std::string formchkExe = WavefunctionPluginRegistry::locateFormchkExecutable();
            if (!formchkExe.empty()) {
                QTemporaryDir tmp;
                if (tmp.isValid()) {
                    QString tmpChk = tmp.filePath(QStringLiteral("input.chk"));
                    QString tmpFchk = tmp.filePath(QStringLiteral("output.fchk"));
                    if (QFile::copy(fi.absoluteFilePath(), tmpChk)) {
                        QProcess proc;
                        proc.setWorkingDirectory(tmp.path());
                        proc.start(QString::fromStdString(formchkExe), {QStringLiteral("-3"), tmpChk, tmpFchk});
                        if (proc.waitForFinished(45000) &&
                            proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0 &&
                            QFileInfo::exists(tmpFchk)) {
                            std::string txt;
                            if (readAllUtf8(tmpFchk.toStdString(), txt, err) &&
                                WavefunctionPluginRegistry::parseGaussianFchkText(txt, out, err)) {
                                out.sourcePath = path;
                                out.producerProgram = "Gaussian (.chk via formchk)";
                                return true;
                            }
                        }
                    }
                }
            }

            // 2. Check validated sibling formatted checkpoint `<stem>.fchk` / `<stem>.fch` (same directory & mtime >= .chk - 60s)
            for (const QString& candName : {stem + QStringLiteral(".fchk"), stem + QStringLiteral(".fch")}) {
                QFileInfo cfi(dir.filePath(candName));
                if (cfi.isFile() && cfi.lastModified().addSecs(60) >= fi.lastModified()) {
                    std::string txt;
                    if (readAllUtf8(cfi.absoluteFilePath().toStdString(), txt, nullptr) &&
                        WavefunctionPluginRegistry::parseGaussianFchkText(txt, out, nullptr)) {
                        out.sourcePath = cfi.absoluteFilePath().toStdString();
                        out.producerProgram = "Gaussian (Companion " + candName.toStdString() + ")";
                        return true;
                    }
                }
            }

            if (err) {
                *err = "Gaussian .chk 为专有未公开 Fortran 二进制文件。本机未检测到 `formchk` 工具且同目录下无匹配的 `" +
                       stem.toStdString() + ".fchk`。\n"
                       "解决方案：\n"
                       "  1) 在计算服务器上运行 `formchk " + fi.fileName().toStdString() + "` 生成 `.fchk`；或\n"
                       "  2) 在 JChemDraft 设置面板中指定本机 Gaussian `formchk` 路径以实现后台自动直读。";
            }
            return false;
        }

        // ORCA `.gbw` Binary Checkpoint Bridge
        // 1. Prefer local `orca_2json` (ORCA 6+) or `orca_2mkl -molden` in an isolated QTemporaryDir
        std::string orca2jsonExe = WavefunctionPluginRegistry::locateOrca2JsonExecutable();
        if (!orca2jsonExe.empty()) {
            QTemporaryDir tmp;
            if (tmp.isValid()) {
                QString tmpGbw = tmp.filePath(QStringLiteral("job.gbw"));
                QString tmpJson = tmp.filePath(QStringLiteral("job.json"));
                if (QFile::copy(fi.absoluteFilePath(), tmpGbw)) {
                    QProcess proc;
                    proc.setWorkingDirectory(tmp.path());
                    proc.start(QString::fromStdString(orca2jsonExe), {QStringLiteral("job.gbw"), QStringLiteral("-json")});
                    if (proc.waitForFinished(45000) &&
                        proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0 &&
                        QFileInfo::exists(tmpJson)) {
                        std::string txt;
                        if (readAllUtf8(tmpJson.toStdString(), txt, err) &&
                            WavefunctionPluginRegistry::parseOrcaJsonBytes(txt, out, err)) {
                            out.sourcePath = path;
                            out.producerProgram = "ORCA (.gbw via orca_2json)";
                            return true;
                        }
                    }
                }
            }
        }

        std::string orca2mklExe = WavefunctionPluginRegistry::locateOrca2MklExecutable();
        if (!orca2mklExe.empty()) {
            QTemporaryDir tmp;
            if (tmp.isValid()) {
                QString tmpGbw = tmp.filePath(QStringLiteral("job.gbw"));
                if (QFile::copy(fi.absoluteFilePath(), tmpGbw)) {
                    QProcess proc;
                    proc.setWorkingDirectory(tmp.path());
                    proc.start(QString::fromStdString(orca2mklExe), {QStringLiteral("job"), QStringLiteral("-molden")});
                    if (proc.waitForFinished(45000) &&
                        proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0) {
                        for (const QString& outName : {QStringLiteral("job.molden.input"), QStringLiteral("job.molden")}) {
                            QString mp = tmp.filePath(outName);
                            if (QFileInfo::exists(mp)) {
                                std::string txt;
                                if (readAllUtf8(mp.toStdString(), txt, err) &&
                                    WavefunctionPluginRegistry::parseMoldenText(txt, out, err, true)) {
                                    out.sourcePath = path;
                                    out.producerProgram = "ORCA (.gbw via orca_2mkl)";
                                    return true;
                                }
                            }
                        }
                    }
                }
            }
        }

        // 2. Check validated companion files (`<stem>.json`, `<stem>.orca.json`, `<stem>.molden.input`, `<stem>.molden`, or `<stem>.out` with P_MOs)
        for (const QString& candName : {stem + QStringLiteral(".orca.json"), stem + QStringLiteral(".json")}) {
            QFileInfo cfi(dir.filePath(candName));
            if (cfi.isFile() && cfi.lastModified().addSecs(60) >= fi.lastModified()) {
                std::string txt;
                if (readAllUtf8(cfi.absoluteFilePath().toStdString(), txt, nullptr) &&
                    WavefunctionPluginRegistry::parseOrcaJsonBytes(txt, out, nullptr)) {
                    out.sourcePath = cfi.absoluteFilePath().toStdString();
                    out.producerProgram = "ORCA (Companion " + candName.toStdString() + ")";
                    return true;
                }
            }
        }
        for (const QString& candName : {stem + QStringLiteral(".molden.input"), stem + QStringLiteral(".molden")}) {
            QFileInfo cfi(dir.filePath(candName));
            if (cfi.isFile() && cfi.lastModified().addSecs(60) >= fi.lastModified()) {
                std::string txt;
                if (readAllUtf8(cfi.absoluteFilePath().toStdString(), txt, nullptr) &&
                    WavefunctionPluginRegistry::parseMoldenText(txt, out, nullptr, true)) {
                    out.sourcePath = cfi.absoluteFilePath().toStdString();
                    out.producerProgram = "ORCA (Companion " + candName.toStdString() + ")";
                    return true;
                }
            }
        }
        {
            QFileInfo cfi(dir.filePath(stem + QStringLiteral(".out")));
            if (cfi.isFile() && cfi.lastModified().addSecs(60) >= fi.lastModified()) {
                std::string txt;
                if (readAllUtf8(cfi.absoluteFilePath().toStdString(), txt, nullptr) &&
                    WavefunctionPluginRegistry::parseOrcaOutWavefunctionText(txt, out, nullptr)) {
                    out.sourcePath = cfi.absoluteFilePath().toStdString();
                    return true;
                }
            }
        }

        if (err) {
            *err = "ORCA .gbw 为版本相关的专有二进制文件。本机未检测到 `orca_2json` / `orca_2mkl` 且同目录无匹配的 `.molden.input` 或 `.json`。\n"
                   "解决方案：\n"
                   "  1) 运行 `orca_2mkl " + stem.toStdString() + " -molden` 或 `orca_2json " + fi.fileName().toStdString() + " -json`；或\n"
                   "  2) 在 JChemDraft 设置面板指定本机 `orca_2mkl` / `orca_2json` 路径以实现后台自动直读。";
        }
        return false;
    }
};

} // namespace

WavefunctionPluginRegistry& WavefunctionPluginRegistry::instance() {
    static WavefunctionPluginRegistry reg;
    return reg;
}

WavefunctionPluginRegistry::WavefunctionPluginRegistry() {
    registerStaticPlugin(std::make_unique<BuiltinFchkPlugin>());
    registerStaticPlugin(std::make_unique<BuiltinMoldenPlugin>());
    registerStaticPlugin(std::make_unique<BuiltinOrcaJsonPlugin>());
    registerStaticPlugin(std::make_unique<BuiltinWfnWfxPlugin>());
    registerStaticPlugin(std::make_unique<BuiltinCubePlugin>());
    registerStaticPlugin(std::make_unique<BuiltinOrcaOutPlugin>());
    registerStaticPlugin(std::make_unique<BuiltinBinaryCheckpointBridgePlugin>());
}

void WavefunctionPluginRegistry::registerStaticPlugin(std::unique_ptr<IWavefunctionFormatPlugin> plugin) {
    if (plugin) staticPlugins_.push_back(std::move(plugin));
}

int WavefunctionPluginRegistry::scanTrustedDynamicPluginDirectories() {
    if (scannedDynamic_) return static_cast<int>(dynamicPlugins_.size());
    scannedDynamic_ = true;

    const QString appDir = QCoreApplication::applicationDirPath();
    if (appDir.isEmpty()) return 0;

    // Scan ONLY trusted application bundle plugin directories (NEVER untrusted working directories!)
    const QStringList dirs = {
        QDir::cleanPath(appDir + QStringLiteral("/../PlugIns/jchemdraft/wavefunction")),
        QDir::cleanPath(appDir + QStringLiteral("/plugins/wavefunction")),
        QDir::cleanPath(appDir + QStringLiteral("/../lib/jchemdraft/plugins/wavefunction")),
    };

    for (const QString& dPath : dirs) {
        QDir d(dPath);
        if (!d.exists()) continue;
        for (const QFileInfo& fi : d.entryInfoList(QDir::Files)) {
            if (!QLibrary::isLibrary(fi.fileName())) continue;
            auto* loader = new QPluginLoader(fi.absoluteFilePath());
            if (QObject* obj = loader->instance()) {
                if (auto* wfPlug = qobject_cast<IWavefunctionFormatPlugin*>(obj)) {
                    if (wfPlug->apiVersion() == kWavefunctionPluginApiVersion) {
                        dynamicPlugins_.push_back(wfPlug);
                        continue;
                    }
                }
            }
            loader->unload();
            delete loader;
        }
    }
    return static_cast<int>(dynamicPlugins_.size());
}

std::vector<const IWavefunctionFormatPlugin*> WavefunctionPluginRegistry::plugins() const {
    const_cast<WavefunctionPluginRegistry*>(this)->scanTrustedDynamicPluginDirectories();
    std::vector<const IWavefunctionFormatPlugin*> all;
    for (const auto* dp : dynamicPlugins_) all.push_back(dp);
    for (const auto& sp : staticPlugins_) all.push_back(sp.get());
    return all;
}

bool WavefunctionPluginRegistry::loadWavefunctionFile(const std::string& filePath,
                                                      WavefunctionData& outWavefunction,
                                                      std::string* outError) const {
    QFile f(QString::fromStdString(filePath));
    if (!f.open(QIODevice::ReadOnly)) {
        if (outError) *outError = "无法读取波函数文件: " + filePath;
        return false;
    }
    QByteArray hdrBytes = f.read(8192);
    f.close();
    std::string hdr(hdrBytes.constData(), static_cast<size_t>(hdrBytes.size()));

    for (const auto* plug : plugins()) {
        if (plug->canParseFile(filePath, hdr)) {
            return plug->parseWavefunction(filePath, outWavefunction, outError);
        }
    }
    if (outError) {
        *outError = "未找到支持该波函数/检查点格式的解析插件: " + filePath;
    }
    return false;
}

} // namespace xdc::mol3d
