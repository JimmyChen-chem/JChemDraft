// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "QmIo.hpp"
#include "../core/ChemGraph.hpp"
#include "../core/IoOpenBabel.hpp"
#include "Builder2DTo3D.hpp"
#include "SpectroscopyAndHessian.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>

namespace xdc::mol3d {

namespace {

std::string sanitizeSingleLine(std::string s) {
    for (char& ch : s) {
        if (ch == '\r' || ch == '\n') ch = ' ';
    }
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

std::string trimLine(std::string_view sv) {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1);
    return std::string(sv);
}

std::string toUpperAscii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

std::string toLowerAscii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// Parenthesis-preserving tokenizer: splits on whitespace (and top-level commas outside `(...)`),
// keeping tokens like `C(Iso=13,Fragment=2)` intact!
std::vector<std::string> splitTokens(std::string_view line) {
    std::vector<std::string> out;
    size_t i = 0;
    auto isTopDelim = [](char ch, int depth) {
        return std::isspace(static_cast<unsigned char>(ch)) || (depth == 0 && ch == ',');
    };
    while (i < line.size()) {
        while (i < line.size() && (std::isspace(static_cast<unsigned char>(line[i])) || line[i] == ',')) ++i;
        if (i >= line.size()) break;
        size_t j = i;
        int depth = 0;
        while (j < line.size()) {
            char ch = line[j];
            if (ch == '(') ++depth;
            else if (ch == ')' && depth > 0) --depth;
            else if (isTopDelim(ch, depth)) break;
            ++j;
        }
        out.emplace_back(line.substr(i, j - i));
        i = j;
    }
    return out;
}

bool parseDoubleSafe(const std::string& tok, double& outVal) {
    return parseDoubleC(tok, outVal);
}

bool parseIntSafe(const std::string& tok, int& outVal) {
    std::string clean = trimLine(tok);
    if (clean.empty()) return false;
    char* endPtr = nullptr;
    errno = 0;
    long long v = std::strtoll(clean.c_str(), &endPtr, 10);
    if (endPtr == clean.c_str() || endPtr == nullptr || *endPtr != '\0' || errno == ERANGE ||
        v < std::numeric_limits<int>::min() || v > std::numeric_limits<int>::max()) {
        return false;
    }
    outVal = static_cast<int>(v);
    return true;
}

// Parses element/atom specifications across Gaussian, ORCA, and XYZ:
//   - "C", "Fe", "6"
//   - "D" -> Z=1, isotope=2; "T" -> Z=1, isotope=3
//   - "C(Iso=13)", "C(Fragment=2)", "C(Iso=13,Fragment=2)", "C-Bq(Fragment=1)"
//   - ORCA "O(2)" -> Z=8, fragmentId=2
bool parseAtomTokenSpec(const std::string& rawTok,
                        int& outZ,
                        int& outIsotope,
                        int& outFragmentId,
                        bool* outIsGhost = nullptr,
                        double* outCustomMass = nullptr) {
    outZ = 0;
    outIsotope = 0;
    outFragmentId = 1;
    if (outIsGhost) *outIsGhost = false;
    if (outCustomMass) *outCustomMass = 0.0;
    std::string base = trimLine(rawTok);
    if (base.empty()) return false;

    // ORCA ghost atom marker `:` (e.g., `C:` or `C(1):`)
    if (!base.empty() && base.back() == ':') {
        if (outIsGhost) *outIsGhost = true;
        base.pop_back();
    }

    auto lp = base.find('(');
    auto rp = base.rfind(')');
    if (lp != std::string::npos && rp != std::string::npos && rp > lp) {
        std::string inside = base.substr(lp + 1, rp - lp - 1);
        std::string suffixAfterParen = trimLine(base.substr(rp + 1));
        base = base.substr(0, lp);
        if (suffixAfterParen == ":" || toUpperAscii(suffixAfterParen) == "-BQ") {
            if (outIsGhost) *outIsGhost = true;
        }

        // Parse comma-separated attributes inside (...)
        size_t p = 0;
        while (p < inside.size()) {
            size_t q = inside.find(',', p);
            std::string item = trimLine(inside.substr(p, (q == std::string::npos) ? std::string::npos : (q - p)));
            if (!item.empty()) {
                auto eq = item.find('=');
                if (eq != std::string::npos) {
                    std::string k = toUpperAscii(trimLine(item.substr(0, eq)));
                    std::string v = trimLine(item.substr(eq + 1));
                    int iv = 0;
                    double dv = 0.0;
                    if (k == "ISO" || k == "ISOTOPE") {
                        if (parseIntSafe(v, iv) && iv > 0) {
                            outIsotope = iv;
                        } else if (parseDoubleSafe(v, dv) && dv > 0.05 && outCustomMass) {
                            *outCustomMass = dv;
                        }
                    } else if ((k == "FRAGMENT" || k == "FRAG") && parseIntSafe(v, iv) && iv > 0) {
                        outFragmentId = iv;
                    }
                } else {
                    int bareInt = 0;
                    if (parseIntSafe(item, bareInt) && bareInt > 0) {
                        outFragmentId = bareInt;
                    }
                }
            }
            if (q == std::string::npos) break;
            p = q + 1;
        }
    }

    if (!base.empty() && base.back() == ':') {
        if (outIsGhost) *outIsGhost = true;
        base.pop_back();
    }

    // Detect Gaussian `-Bq` / `Bq-C` ghost basis center vs MM atom-type suffix `C-CA`
    auto dash = base.find('-');
    if (dash != std::string::npos && dash > 0) {
        std::string lhs = base.substr(0, dash);
        std::string rhs = base.substr(dash + 1);
        if (toUpperAscii(rhs) == "BQ") {
            if (outIsGhost) *outIsGhost = true;
            base = lhs;
        } else if (toUpperAscii(lhs) == "BQ") {
            if (outIsGhost) *outIsGhost = true;
            base = rhs;
        } else {
            base = lhs;
        }
    }

    if (base == "D" || base == "d") {
        outZ = 1;
        if (outIsotope == 0) outIsotope = 2;
        return true;
    }
    if (base == "T" || base == "t") {
        outZ = 1;
        if (outIsotope == 0) outIsotope = 3;
        return true;
    }

    std::string upBase = toUpperAscii(base);
    if (upBase == "BQ" || upBase == "DA") {
        outZ = 0;
        if (outIsGhost) *outIsGhost = true;
        return true;
    }
    if (upBase == "X" || upBase == "XX") {
        outZ = 0;
        return true;
    }

    int numericZ = 0;
    if (parseIntSafe(base, numericZ)) {
        if (numericZ == 0) {
            outZ = 0;
            if (outIsGhost) *outIsGhost = true;
            return true;
        }
        if (numericZ == -1) {
            outZ = 0;
            return true;
        }
        if (numericZ >= 1 && numericZ <= 118) {
            outZ = numericZ;
            return true;
        }
        return false;
    }

    outZ = atomicNumberFromSymbol3D(base);
    return outZ > 0;
}

void assignMassOrIsotopeToAtom(Atom3D& atom, double massAmu, bool explicitAuthoring = false) {
    if (massAmu <= 0.05) return;
    const double stdM = elementInfo3D(atom.atomicNumber).atomicMass;
    int roundedA = static_cast<int>(std::lround(massAmu));
    if (explicitAuthoring) {
        // Explicit `M = <mass>` or `Iso=<mass>` authored in input: ALWAYS preserve exact mass (including 12.001, 12C, 16O)!
        // Only snap `isotope` to an integer mass number when `massAmu` matches the exact IUPAC nuclide mass within 1e-4 u.
        atom.customMassAmu = massAmu;
        if (roundedA > 0 && std::abs(massAmu - exactIsotopeMass3D(atom.atomicNumber, roundedA)) < 1.0e-4) {
            atom.isotope = roundedA;
        } else {
            atom.isotope = 0;
        }
        return;
    }
    // Producer output mass (e.g. Gaussian `Atom k has atomic number Z and mass ...`): always retain exact producer mass
    // in `customMassAmu` for Hessian/IRC consistency, and tag `isotope` only when matching a non-standard nuclide within 1e-4 u.
    atom.customMassAmu = massAmu;
    if (roundedA > 0 && std::abs(massAmu - exactIsotopeMass3D(atom.atomicNumber, roundedA)) < 1.0e-4) {
        if (std::abs(massAmu - stdM) > 0.08 || (atom.atomicNumber == 1 && roundedA >= 2)) {
            atom.isotope = roundedA;
        }
    }
}

// Builds clean export atom table excluding any Z<=0 pseudoatoms and produces `docIdx -> exportedIdx (0-based)`
// plus a dense 1..K fragment numbering map so non-contiguous fragment IDs (e.g. {2, 3} after deleting fragment 1)
// export and re-import with 100% consistent per-fragment charge/multiplicity pairs and atom tags!
struct ExportedAtomsMap {
    std::vector<int> exportedDocIndices;
    std::vector<int> docToExport0Based;
    std::vector<int> docToNonDummy0Based; // Excludes Z==0 && !isGhost geometric dummies (`X`) for Gaussian ModRedundant!
    bool hasHeavyEcpElements = false;
    bool hasMultipleFragments = false;
    std::set<int> distinctFragmentIds;
    std::map<int, int> fragIdToDense1Based;
    std::set<std::string> lightElements;
    std::set<std::string> heavyElements;
};

ExportedAtomsMap buildExportAtomMap(const Mol3DDocument& doc, bool includeGeometricDummies = false) {
    ExportedAtomsMap m;
    m.docToExport0Based.assign(doc.atoms.size(), -1);
    m.docToNonDummy0Based.assign(doc.atoms.size(), -1);
    int nonDummyCounter = 0;
    for (size_t i = 0; i < doc.atoms.size(); ++i) {
        int z = doc.atoms[i].atomicNumber;
        if (z < 0) continue;
        const bool isGeomDummy = (z == 0 && !doc.atoms[i].isGhost);
        if (isGeomDummy && !includeGeometricDummies) continue;
        int expIdx = static_cast<int>(m.exportedDocIndices.size());
        m.exportedDocIndices.push_back(int(i));
        m.docToExport0Based[i] = expIdx;
        if (!isGeomDummy) {
            m.docToNonDummy0Based[i] = nonDummyCounter++;
        }
        if (doc.atoms[i].fragmentId > 0) m.distinctFragmentIds.insert(doc.atoms[i].fragmentId);
        if (z > 0) {
            std::string sym = elementInfo3D(z).symbol;
            if (z > 36) {
                m.hasHeavyEcpElements = true;
                m.heavyElements.insert(sym);
            } else {
                m.lightElements.insert(sym);
            }
        }
    }
    int denseFrag = 1;
    for (int fid : m.distinctFragmentIds) {
        m.fragIdToDense1Based[fid] = denseFrag++;
    }
    m.hasMultipleFragments = (m.distinctFragmentIds.size() > 1);
    return m;
}

bool isValidMappedConstraint(const QmConstraintSpec& c,
                             const ExportedAtomsMap& em,
                             bool excludeGeometricDummies = false) {
    const int nA = (c.kind == InternalCoordKind::BondLength) ? 2
                 : (c.kind == InternalCoordKind::BondAngle)  ? 3 : 4;
    const auto& mapVec = excludeGeometricDummies ? em.docToNonDummy0Based : em.docToExport0Based;
    std::array<int, 4> mapped{-1, -1, -1, -1};
    for (int k = 0; k < nA; ++k) {
        int di = c.atomIndices0Based[size_t(k)];
        if (di < 0 || size_t(di) >= mapVec.size() || mapVec[size_t(di)] < 0) {
            return false;
        }
        mapped[size_t(k)] = mapVec[size_t(di)];
        for (int prev = 0; prev < k; ++prev) {
            if (mapped[size_t(prev)] == mapped[size_t(k)]) return false;
        }
    }
    if (c.isScan) {
        if (c.scanSteps < 1 || !std::isfinite(c.scanEndValue)) return false;
        if (c.kind == InternalCoordKind::BondLength &&
            (c.scanEndValue <= 0.05 || c.scanEndValue > 100.0)) {
            return false;
        }
        if (c.kind == InternalCoordKind::BondAngle &&
            (c.scanEndValue <= 0.5 || c.scanEndValue >= 179.9)) {
            return false;
        }
        if (c.kind == InternalCoordKind::Dihedral &&
            (c.scanEndValue < -720.0 || c.scanEndValue > 720.0)) {
            return false;
        }
    }
    return true;
}

bool jobKindSupportsGeometryConstraints(QmJobKind jk) {
    return (jk == QmJobKind::Optimization || jk == QmJobKind::OptPlusFreq ||
            jk == QmJobKind::TransitionState || jk == QmJobKind::RelaxedScan);
}

double computeMassWeightedStepBohrAmu(const Mol3DDocument& doc,
                                      const std::vector<Vec3d>& posA_Ang,
                                      const std::vector<Vec3d>& posB_Ang) {
    if (posA_Ang.size() != posB_Ang.size() || posA_Ang.empty()) return 0.0;
    double acc = 0.0;
    for (size_t i = 0; i < posA_Ang.size(); ++i) {
        double m = (i < doc.atoms.size()) ? doc.atoms[i].effectiveMassAmu() : 12.0;
        Vec3d dBohr = (posB_Ang[i] - posA_Ang[i]) * kAngstromToBohr;
        acc += m * dBohr.normSq();
    }
    return std::sqrt(std::max(0.0, acc));
}

} // namespace

std::string QmIo::normalizeRawGaussianText(const std::string& rawText) {
    std::string out;
    out.reserve(rawText.size() + 4);
    for (size_t i = 0; i < rawText.size(); ++i) {
        if (rawText[i] == '\r') {
            if (i + 1 < rawText.size() && rawText[i + 1] == '\n') continue;
            out.push_back('\n');
        } else {
            out.push_back(rawText[i]);
        }
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '\t')) out.pop_back();
    if (out.empty() || out.back() != '\n') out.push_back('\n');
    if (out.size() < 2 || out[out.size() - 2] != '\n') out.push_back('\n');
    return out;
}

bool QmIo::validateJobSpecForGeneration(const Mol3DDocument& doc,
                                        const QmJobSpec& spec,
                                        std::string* outBlockingError,
                                        std::string* outWarning) {
    if (outBlockingError) outBlockingError->clear();
    if (outWarning) outWarning->clear();

    const ExportedAtomsMap em = buildExportAtomMap(doc, spec.useInternalZMatrix);
    if (em.exportedDocIndices.empty()) {
        if (outBlockingError) *outBlockingError = "当前文档中没有可导出的有效三维原子。";
        return false;
    }

    const int nProcs = std::max(1, spec.cpuCores);
    if (spec.engine == QmEngineTarget::Orca6) {
        const int rawPerCoreMB = static_cast<int>(std::floor(0.75 * double(spec.totalMemoryMB) / double(nProcs)));
        if (spec.totalMemoryMB <= 0 || rawPerCoreMB < 64) {
            if (outBlockingError) {
                *outBlockingError = "单核可用内存不足 (75% × 总内存 / 核数 < 64 MB)，请增加总内存或减少 CPU 核数。";
            }
            return false;
        }
        if (rawPerCoreMB < 256 && outWarning) {
            *outWarning = "ORCA 单核可用内存 (%maxcore " + std::to_string(rawPerCoreMB) +
                          " MB) 低于推荐值 256 MB，建议增加总内存或减少并行核数。";
        }
    } else {
        if (spec.totalMemoryMB < 64 || (spec.totalMemoryMB / nProcs) < 64) {
            if (outBlockingError) {
                *outBlockingError = "单核可用内存不足 (总内存 / 核数 < 64 MB)，请增加总内存或减少 CPU 核数。";
            }
            return false;
        }
    }

    const bool supportsConstraints = jobKindSupportsGeometryConstraints(spec.jobKind);
    if (supportsConstraints) {
        int validScanCount = 0;
        const bool isGauss = (spec.engine == QmEngineTarget::Gaussian16);
        for (const auto& c : spec.constraints) {
            if (!isValidMappedConstraint(c, em, isGauss)) {
                if (outBlockingError) {
                    *outBlockingError = "存在无效或超出原子范围的内坐标约束/扫描项，请移除后重新添加。";
                }
                return false;
            }
            if (c.isScan) ++validScanCount;
        }
        if (spec.jobKind == QmJobKind::RelaxedScan && validScanCount == 0) {
            if (outBlockingError) {
                *outBlockingError = "柔性势能面扫描 (Relaxed PES Scan) 必须至少包含一条有效的扫描内坐标 (Scan)。";
            }
            return false;
        }
    } else if (!spec.constraints.empty() && outWarning && outWarning->empty()) {
        *outWarning = "当前任务类型非几何优化/扫描，已忽略内坐标约束以保持所选任务类型不变。";
    }

    Mol3DDocument checkDoc = doc;
    checkDoc.netCharge = spec.charge;
    checkDoc.spinMultiplicity = spec.multiplicity;
    auto sv = checkDoc.validateChargeAndSpin();
    if (!sv.valid && outWarning && outWarning->empty()) {
        *outWarning = sv.diagnostic;
    }
    return true;
}

std::string QmIo::generateGaussianInput(const Mol3DDocument& doc,
                                        const QmJobSpec& spec,
                                        std::string* outWarning) {
    QmJobSpec gSpec = spec;
    gSpec.engine = QmEngineTarget::Gaussian16;
    std::string blockErr, nonBlockWarn;
    if (!validateJobSpecForGeneration(doc, gSpec, &blockErr, &nonBlockWarn)) {
        if (outWarning) *outWarning = blockErr;
        return {};
    }
    if (outWarning) *outWarning = nonBlockWarn;

    const ExportedAtomsMap em = buildExportAtomMap(doc, gSpec.useInternalZMatrix);
    const bool useGenEcp = spec.autoAssignHeavyAtomEcp && em.hasHeavyEcpElements && !em.lightElements.empty();
    const bool jobSupportsGeometryConstraints = jobKindSupportsGeometryConstraints(spec.jobKind);
    bool hasZMatrixFrozenAtoms = false;
    if (spec.useInternalZMatrix && spec.freezeFlaggedDocumentAtoms) {
        for (int docIdx : em.exportedDocIndices) {
            if (doc.atoms[size_t(docIdx)].frozen && em.docToNonDummy0Based[size_t(docIdx)] >= 0) {
                hasZMatrixFrozenAtoms = true;
                break;
            }
        }
    }
    const bool hasModRedundant = jobSupportsGeometryConstraints &&
                                 (!spec.constraints.empty() || hasZMatrixFrozenAtoms ||
                                  (spec.jobKind == QmJobKind::RelaxedScan));

    std::ostringstream oss;
    oss.imbue(std::locale::classic());

    // 1. Link0 Section (%chk, %mem, %nprocshared)
    std::string chk = sanitizeSingleLine(spec.checkpointName);
    if (!chk.empty()) {
        if (chk.find('.') == std::string::npos) chk += ".chk";
        oss << "%chk=" << chk << "\n";
    }
    if (spec.totalMemoryMB >= 1024 && (spec.totalMemoryMB % 1024 == 0)) {
        oss << "%mem=" << (spec.totalMemoryMB / 1024) << "GB\n";
    } else {
        oss << "%mem=" << std::max(64, spec.totalMemoryMB) << "MB\n";
    }
    oss << "%nprocshared=" << std::max(1, spec.cpuCores) << "\n";

    // 2. Route Section (#p Method/Basis ...)
    std::string meth = sanitizeSingleLine(spec.method.empty() ? "B3LYP" : spec.method);
    std::string basis = useGenEcp ? "GenECP" : sanitizeSingleLine(spec.basisSet.empty() ? "6-31G(d)" : spec.basisSet);
    std::string methUp = toUpperAscii(meth);
    bool isSemiEmpirical = (methUp == "PM7" || methUp == "PM6" || methUp == "AM1" || methUp == "PM3");

    oss << "#p " << meth;
    if (!isSemiEmpirical && !basis.empty()) {
        oss << "/" << basis;
    }

    switch (spec.jobKind) {
        case QmJobKind::SinglePoint:
            // Preserve SinglePoint strictly (never silently mutate into Opt=ModRedundant!)
            break;
        case QmJobKind::Optimization:
            oss << (hasModRedundant ? " Opt=ModRedundant" : " Opt");
            break;
        case QmJobKind::Frequency:
            oss << " Freq";
            break;
        case QmJobKind::OptPlusFreq:
            oss << (hasModRedundant ? " Opt=ModRedundant Freq" : " Opt Freq");
            break;
        case QmJobKind::TransitionState:
            oss << (hasModRedundant ? " Opt=(TS,CalcFC,NoEigenTest,ModRedundant) Freq"
                                    : " Opt=(TS,CalcFC,NoEigenTest) Freq");
            break;
        case QmJobKind::IntrinsicReactionCoord:
            oss << " IRC=CalcFC";
            break;
        case QmJobKind::RelaxedScan:
            oss << " Opt=ModRedundant";
            break;
        case QmJobKind::TdDftExcitedStates:
            oss << " TD(NStates=" << std::max(1, spec.tdNStates) << ")";
            break;
        case QmJobKind::NmrShielding:
            oss << " NMR=GIAO";
            break;
    }

    std::string dispUp = toUpperAscii(sanitizeSingleLine(spec.dispersion));
    if (!isSemiEmpirical && !dispUp.empty() && dispUp != "NONE") {
        if (dispUp == "GD3BJ" || dispUp == "D3BJ") oss << " EmpiricalDispersion=GD3BJ";
        else if (dispUp == "GD3" || dispUp == "D3" || dispUp == "D3ZERO") oss << " EmpiricalDispersion=GD3";
        else oss << " " << sanitizeSingleLine(spec.dispersion);
    }

    std::string solvM = sanitizeSingleLine(spec.solvationModel);
    std::string solvName = sanitizeSingleLine(spec.solventName);
    if (!solvM.empty() && toUpperAscii(solvM) != "NONE" && !solvName.empty()) {
        oss << " SCRF=(" << solvM << ",Solvent=" << solvName << ")";
    }

    if (spec.emitWavefunctionExportKeyword) {
        oss << " GFInput Pop=Full";
    }

    std::string extraKw = sanitizeSingleLine(spec.extraKeywords);
    if (!extraKw.empty()) {
        oss << " " << extraKw;
    }
    oss << "\n\n";

    // 3. Title Card + Blank Line
    std::string ttl = sanitizeSingleLine(spec.title);
    oss << (ttl.empty() ? "JChemDraft 2.0 Calculation" : ttl) << "\n\n";

    // 4. Charge & Multiplicity (+ optional per-fragment charge/multiplicity pairs, preserving signed beta-excess fm != 0!)
    const bool writeFrags = spec.emitFragmentTags && em.hasMultipleFragments;
    oss << spec.charge << " " << std::max(1, spec.multiplicity);
    if (writeFrags && !doc.fragmentChargeMult.empty() && !em.distinctFragmentIds.empty()) {
        bool allCovered = true;
        for (int fid : em.distinctFragmentIds) {
            auto it = doc.fragmentChargeMult.find(fid);
            if (it == doc.fragmentChargeMult.end() || it->second.second == 0) { allCovered = false; break; }
        }
        if (allCovered) {
            for (int fid : em.distinctFragmentIds) {
                auto [fc, fm] = doc.fragmentChargeMult.at(fid);
                oss << " " << fc << " " << fm;
            }
        }
    }
    oss << "\n";
    auto formatGaussianAtomSpec = [&](const Atom3D& a) -> std::string {
        std::string atomSpec;
        if (a.atomicNumber <= 0) {
            atomSpec = a.isGhost ? "Bq" : "X";
        } else {
            atomSpec = elementInfo3D(a.atomicNumber).symbol;
            if (a.isGhost) atomSpec += "-Bq";
        }
        std::vector<std::string> attrs;
        if (a.atomicNumber > 0) {
            if (a.isotope > 0) {
                attrs.push_back("Iso=" + std::to_string(a.isotope));
            } else if (a.customMassAmu > 0.05) {
                std::ostringstream ms;
                ms.imbue(std::locale::classic());
                ms << std::fixed << std::setprecision(6) << a.customMassAmu;
                attrs.push_back("Iso=" + ms.str());
            }
        }
        if (writeFrags && a.fragmentId > 0) {
            auto itDense = em.fragIdToDense1Based.find(a.fragmentId);
            const int denseFragId = (itDense != em.fragIdToDense1Based.end()) ? itDense->second : 1;
            attrs.push_back("Fragment=" + std::to_string(denseFragId));
        }
        if (!attrs.empty()) {
            atomSpec += "(";
            for (size_t k = 0; k < attrs.size(); ++k) {
                if (k > 0) atomSpec += ",";
                atomSpec += attrs[k];
            }
            atomSpec += ")";
        }
        return atomSpec;
    };

    if (spec.useInternalZMatrix) {
        Mol3DDocument subDoc;
        for (int docIdx : em.exportedDocIndices) {
            subDoc.atoms.push_back(doc.atoms[size_t(docIdx)]);
        }
        for (const auto& b : doc.bonds) {
            int ea = (b.atomA >= 0 && size_t(b.atomA) < em.docToExport0Based.size()) ? em.docToExport0Based[size_t(b.atomA)] : -1;
            int eb = (b.atomB >= 0 && size_t(b.atomB) < em.docToExport0Based.size()) ? em.docToExport0Based[size_t(b.atomB)] : -1;
            if (ea >= 0 && eb >= 0) subDoc.addBond(ea, eb, b.order, b.isAromatic, b.isCoordination);
        }
        const auto zrows = buildZMatrixFromDocument(subDoc);
        for (size_t r = 0; r < zrows.size(); ++r) {
            std::string atomSpec = formatGaussianAtomSpec(subDoc.atoms[r]);
            oss << " " << std::left << std::setw(atomSpec.size() >= 6 ? int(atomSpec.size() + 2) : 6) << atomSpec;
            if (spec.freezeFlaggedDocumentAtoms && subDoc.atoms[r].frozen) {
                oss << std::right << std::setw(4) << -1;
            }
            if (r >= 1) {
                oss << std::right << std::setw(5) << (zrows[r].bondAtom0Based + 1)
                    << "   " << std::left << std::setw(8) << ("B" + std::to_string(r));
            }
            if (r >= 2) {
                oss << std::right << std::setw(5) << (zrows[r].angleAtom0Based + 1)
                    << "   " << std::left << std::setw(8) << ("A" + std::to_string(r - 1));
            }
            if (r >= 3) {
                oss << std::right << std::setw(5) << (zrows[r].dihedralAtom0Based + 1)
                    << "   " << std::left << std::setw(8) << ("D" + std::to_string(r - 2));
            }
            oss << "\n";
        }
        if (zrows.size() >= 2) {
            oss << "\n" << std::fixed << std::setprecision(8);
            for (size_t r = 1; r < zrows.size(); ++r) {
                oss << "   " << std::left << std::setw(8) << ("B" + std::to_string(r))
                    << std::right << std::setw(15) << zrows[r].bondLengthAng << "\n";
            }
            for (size_t r = 2; r < zrows.size(); ++r) {
                oss << "   " << std::left << std::setw(8) << ("A" + std::to_string(r - 1))
                    << std::right << std::setw(15) << zrows[r].angleDeg << "\n";
            }
            for (size_t r = 3; r < zrows.size(); ++r) {
                oss << "   " << std::left << std::setw(8) << ("D" + std::to_string(r - 2))
                    << std::right << std::setw(15) << zrows[r].dihedralDeg << "\n";
            }
        }
        oss << "\n";
    } else {
        oss << std::fixed << std::setprecision(8);
        for (int docIdx : em.exportedDocIndices) {
            const auto& a = doc.atoms[size_t(docIdx)];
            std::string atomSpec = formatGaussianAtomSpec(a);
            oss << std::left << std::setw(atomSpec.size() >= 4 ? int(atomSpec.size() + 2) : 4) << atomSpec;
            if (spec.freezeFlaggedDocumentAtoms && a.frozen) {
                oss << std::right << std::setw(4) << -1;
            }
            oss << std::right
                << std::setw(15) << a.pos.x
                << std::setw(15) << a.pos.y
                << std::setw(15) << a.pos.z << "\n";
        }
        oss << "\n";
    }

    // 5. Optional ModRedundant Section (ONE-BASED Gaussian non-dummy atom indices!)
    if (hasModRedundant && (!spec.constraints.empty() || hasZMatrixFrozenAtoms)) {
        if (hasZMatrixFrozenAtoms) {
            for (int docIdx : em.exportedDocIndices) {
                if (doc.atoms[size_t(docIdx)].frozen && em.docToNonDummy0Based[size_t(docIdx)] >= 0) {
                    oss << "X " << (em.docToNonDummy0Based[size_t(docIdx)] + 1) << " F\n";
                }
            }
        }
        for (const auto& c : spec.constraints) {
            auto map1 = [&](int k) -> int {
                int di = c.atomIndices0Based[size_t(k)];
                return (di >= 0 && size_t(di) < em.docToNonDummy0Based.size() && em.docToNonDummy0Based[size_t(di)] >= 0)
                    ? (em.docToNonDummy0Based[size_t(di)] + 1)
                    : -1;
            };
            if (c.kind == InternalCoordKind::BondLength) {
                int i1 = map1(0), i2 = map1(1);
                if (i1 > 0 && i2 > 0) {
                    if (c.isScan) {
                        double cur = doc.bondLength(c.atomIndices0Based[0], c.atomIndices0Based[1]);
                        int steps = std::max(1, c.scanSteps);
                        double stepVal = (c.scanEndValue - cur) / double(steps);
                        oss << "B " << i1 << " " << i2 << " S " << steps << " " << std::setprecision(5) << stepVal << "\n";
                    } else {
                        oss << "B " << i1 << " " << i2 << " F\n";
                    }
                }
            } else if (c.kind == InternalCoordKind::BondAngle) {
                int i1 = map1(0), i2 = map1(1), i3 = map1(2);
                if (i1 > 0 && i2 > 0 && i3 > 0) {
                    if (c.isScan) {
                        double cur = doc.bondAngleDeg(c.atomIndices0Based[0], c.atomIndices0Based[1], c.atomIndices0Based[2]);
                        int steps = std::max(1, c.scanSteps);
                        double stepVal = (c.scanEndValue - cur) / double(steps);
                        oss << "A " << i1 << " " << i2 << " " << i3 << " S " << steps << " " << std::setprecision(4) << stepVal << "\n";
                    } else {
                        oss << "A " << i1 << " " << i2 << " " << i3 << " F\n";
                    }
                }
            } else if (c.kind == InternalCoordKind::Dihedral) {
                int i1 = map1(0), i2 = map1(1), i3 = map1(2), i4 = map1(3);
                if (i1 > 0 && i2 > 0 && i3 > 0 && i4 > 0) {
                    if (c.isScan) {
                        double cur = doc.dihedralAngleDeg(c.atomIndices0Based[0], c.atomIndices0Based[1],
                                                          c.atomIndices0Based[2], c.atomIndices0Based[3]);
                        int steps = std::max(1, c.scanSteps);
                        double stepVal = (c.scanEndValue - cur) / double(steps);
                        oss << "D " << i1 << " " << i2 << " " << i3 << " " << i4 << " S " << steps << " "
                            << std::setprecision(4) << stepVal << "\n";
                    } else {
                        oss << "D " << i1 << " " << i2 << " " << i3 << " " << i4 << " F\n";
                    }
                }
            }
        }
        oss << "\n";
    }

    // 6. Optional Mixed Basis + ECP Section (GenECP)
    if (useGenEcp) {
        for (const auto& s : em.lightElements) oss << s << " ";
        oss << "0\n" << sanitizeSingleLine(spec.basisSet.empty() ? "6-31G(d)" : spec.basisSet) << "\n****\n";
        std::string ecpB = sanitizeSingleLine(spec.heavyAtomEcpBasis.empty() ? "SDD" : spec.heavyAtomEcpBasis);
        for (const auto& s : em.heavyElements) oss << s << " ";
        oss << "0\n" << ecpB << "\n****\n\n";
        for (const auto& s : em.heavyElements) oss << s << " ";
        oss << "0\n" << ecpB << "\n\n";
    }

    // 7. User Custom Extra Post-Coordinate Script / Blocks
    std::string extraBlk = trimLine(spec.customExtraBlocks);
    if (!extraBlk.empty()) {
        oss << extraBlk << "\n\n";
    }

    return normalizeRawGaussianText(oss.str());
}

std::string QmIo::generateOrcaInput(const Mol3DDocument& doc,
                                    const QmJobSpec& spec,
                                    std::string* outWarning) {
    QmJobSpec oSpec = spec;
    oSpec.engine = QmEngineTarget::Orca6;
    std::string blockErr, nonBlockWarn;
    if (!validateJobSpecForGeneration(doc, oSpec, &blockErr, &nonBlockWarn)) {
        if (outWarning) *outWarning = blockErr;
        return {};
    }
    if (outWarning) *outWarning = nonBlockWarn;

    const ExportedAtomsMap em = buildExportAtomMap(doc, oSpec.useInternalZMatrix);
    std::ostringstream oss;
    oss.imbue(std::locale::classic());

    std::string titleClean = sanitizeSingleLine(spec.title);
    if (!titleClean.empty()) {
        oss << "# " << titleClean << "\n";
    }

    // 1. Simple Keyword `!` Line
    std::string meth = sanitizeSingleLine(spec.method.empty() ? "B3LYP/G" : spec.method);
    std::string basis = sanitizeSingleLine(spec.basisSet.empty() ? "def2-SVP" : spec.basisSet);
    std::string aux = sanitizeSingleLine(spec.auxiliaryBasis);
    std::string methUp = toUpperAscii(meth);
    bool isComposite3c = (methUp.find("-3C") != std::string::npos);

    oss << "! " << meth;
    if (!isComposite3c && !basis.empty()) {
        oss << " " << basis;
        if (!aux.empty() && toUpperAscii(aux) != "NONE") {
            oss << " " << aux;
            if (methUp.find("CCSD") == std::string::npos && methUp.find("MP2") == std::string::npos &&
                toUpperAscii(spec.extraKeywords).find("RI") == std::string::npos) {
                oss << " RIJCOSX";
            }
        }
    }
    oss << " TightSCF";

    switch (spec.jobKind) {
        case QmJobKind::SinglePoint: break;
        case QmJobKind::Optimization:
        case QmJobKind::RelaxedScan: oss << " Opt"; break;
        case QmJobKind::Frequency: oss << " Freq"; break;
        case QmJobKind::OptPlusFreq: oss << " Opt Freq"; break;
        case QmJobKind::TransitionState: oss << " OptTS Freq"; break;
        case QmJobKind::IntrinsicReactionCoord: oss << " IRC"; break;
        case QmJobKind::TdDftExcitedStates: break;
        case QmJobKind::NmrShielding: oss << " NMR"; break;
    }

    std::string dispUp = toUpperAscii(sanitizeSingleLine(spec.dispersion));
    if (!isComposite3c && !dispUp.empty() && dispUp != "NONE") {
        if (dispUp == "GD3BJ" || dispUp == "D3BJ") oss << " D3BJ";
        else if (dispUp == "GD3" || dispUp == "D3" || dispUp == "D3ZERO") oss << " D3ZERO";
        else if (dispUp == "D4") oss << " D4";
        else oss << " " << sanitizeSingleLine(spec.dispersion);
    }

    std::string solvM = toUpperAscii(sanitizeSingleLine(spec.solvationModel));
    std::string solvName = sanitizeSingleLine(spec.solventName);
    if (!solvM.empty() && solvM != "NONE" && !solvName.empty()) {
        if (solvM == "SMD") oss << " CPCM";
        else oss << " CPCM(" << solvName << ")";
    }

    std::string extraKw = sanitizeSingleLine(spec.extraKeywords);
    if (!extraKw.empty()) oss << " " << extraKw;
    oss << "\n\n";

    // 2. Parallel & Per-Process Memory Directives (%maxcore has NO `end` in ORCA!)
    int nProcs = std::max(1, spec.cpuCores);
    if (nProcs > 1) {
        oss << "%pal\n  nprocs " << nProcs << "\nend\n\n";
    }
    int perCoreMaxCoreMB = static_cast<int>(std::floor(0.75 * double(spec.totalMemoryMB) / double(nProcs)));
    oss << "%maxcore " << perCoreMaxCoreMB << "\n\n";

    if (solvM == "SMD" && !solvName.empty()) {
        oss << "%cpcm\n  smd true\n  SMDsolvent \"" << solvName << "\"\nend\n\n";
    }
    if (spec.jobKind == QmJobKind::TdDftExcitedStates) {
        oss << "%tddft\n  nroots " << std::max(1, spec.tdNStates) << "\nend\n\n";
    }
    if (spec.emitWavefunctionExportKeyword) {
        oss << "%output\n  Print[P_Basis] 2\n  Print[P_MOs] 1\nend\n\n";
    }

    // 3. Optional %geom Constraints / Scan (ZERO-BASED ORCA atom indices, only for geometry-optimizing jobs!)
    const bool orcaSupportsGeomConstraints = jobKindSupportsGeometryConstraints(spec.jobKind);
    bool anyFrozenAtoms = false;
    if (orcaSupportsGeomConstraints && spec.freezeFlaggedDocumentAtoms) {
        for (int docIdx : em.exportedDocIndices) {
            if (doc.atoms[size_t(docIdx)].frozen) { anyFrozenAtoms = true; break; }
        }
    }
    if (orcaSupportsGeomConstraints && (!spec.constraints.empty() || anyFrozenAtoms)) {
        bool hasFixed = anyFrozenAtoms;
        bool hasScans = false;
        for (const auto& c : spec.constraints) {
            if (c.isScan) hasScans = true;
            else hasFixed = true;
        }
        oss << "%geom\n";
        if (hasFixed) {
            oss << "  Constraints\n";
            if (anyFrozenAtoms) {
                for (int docIdx : em.exportedDocIndices) {
                    if (doc.atoms[size_t(docIdx)].frozen) {
                        oss << "    { C " << em.docToExport0Based[size_t(docIdx)] << " C }\n";
                    }
                }
            }
            for (const auto& c : spec.constraints) {
                if (c.isScan) continue;
                auto map0 = [&](int k) -> int {
                    int di = c.atomIndices0Based[size_t(k)];
                    return (di >= 0 && size_t(di) < em.docToExport0Based.size()) ? em.docToExport0Based[size_t(di)] : -1;
                };
                if (c.kind == InternalCoordKind::BondLength) {
                    int i0 = map0(0), i1 = map0(1);
                    if (i0 >= 0 && i1 >= 0) oss << "    { B " << i0 << " " << i1 << " C }\n";
                } else if (c.kind == InternalCoordKind::BondAngle) {
                    int i0 = map0(0), i1 = map0(1), i2 = map0(2);
                    if (i0 >= 0 && i1 >= 0 && i2 >= 0) oss << "    { A " << i0 << " " << i1 << " " << i2 << " C }\n";
                } else if (c.kind == InternalCoordKind::Dihedral) {
                    int i0 = map0(0), i1 = map0(1), i2 = map0(2), i3 = map0(3);
                    if (i0 >= 0 && i1 >= 0 && i2 >= 0 && i3 >= 0) oss << "    { D " << i0 << " " << i1 << " " << i2 << " " << i3 << " C }\n";
                }
            }
            oss << "  end\n";
        }
        if (hasScans) {
            oss << "  Scan\n";
            oss << std::fixed << std::setprecision(4);
            for (const auto& c : spec.constraints) {
                if (!c.isScan) continue;
                auto map0 = [&](int k) -> int {
                    int di = c.atomIndices0Based[size_t(k)];
                    return (di >= 0 && size_t(di) < em.docToExport0Based.size()) ? em.docToExport0Based[size_t(di)] : -1;
                };
                int nPts = std::max(2, c.scanSteps + 1); // ORCA Scan specifies total point count (intervals + 1)!
                if (c.kind == InternalCoordKind::BondLength) {
                    int i0 = map0(0), i1 = map0(1);
                    double cur = doc.bondLength(c.atomIndices0Based[0], c.atomIndices0Based[1]);
                    if (i0 >= 0 && i1 >= 0) oss << "    B " << i0 << " " << i1 << " = " << cur << ", " << c.scanEndValue << ", " << nPts << "\n";
                } else if (c.kind == InternalCoordKind::BondAngle) {
                    int i0 = map0(0), i1 = map0(1), i2 = map0(2);
                    double cur = doc.bondAngleDeg(c.atomIndices0Based[0], c.atomIndices0Based[1], c.atomIndices0Based[2]);
                    if (i0 >= 0 && i1 >= 0 && i2 >= 0) oss << "    A " << i0 << " " << i1 << " " << i2 << " = " << cur << ", " << c.scanEndValue << ", " << nPts << "\n";
                } else if (c.kind == InternalCoordKind::Dihedral) {
                    int i0 = map0(0), i1 = map0(1), i2 = map0(2), i3 = map0(3);
                    double cur = doc.dihedralAngleDeg(c.atomIndices0Based[0], c.atomIndices0Based[1],
                                                      c.atomIndices0Based[2], c.atomIndices0Based[3]);
                    if (i0 >= 0 && i1 >= 0 && i2 >= 0 && i3 >= 0) {
                        oss << "    D " << i0 << " " << i1 << " " << i2 << " " << i3 << " = "
                            << cur << ", " << c.scanEndValue << ", " << nPts << "\n";
                    }
                }
            }
            oss << "  end\n";
        }
        oss << "end\n\n";
    }

    // 4. User Custom Extra Blocks
    std::string extraBlk = trimLine(spec.customExtraBlocks);
    if (!extraBlk.empty()) {
        oss << extraBlk << "\n\n";
    }

    // 5. Coordinate Block `* xyz` or `* gzmt` (with ORCA Fragment `Sym(frag)`, Ghost `Sym:` / `DA`, & `M = <mass>` support!)
    const bool writeFrags = spec.emitFragmentTags && em.hasMultipleFragments;
    auto formatOrcaAtomSpec = [&](const Atom3D& a) -> std::string {
        std::string atomSpec;
        if (a.atomicNumber <= 0) {
            atomSpec = "DA";
        } else {
            atomSpec = elementInfo3D(a.atomicNumber).symbol;
            if (a.isGhost) atomSpec += ":";
        }
        if (writeFrags && a.fragmentId > 0) {
            auto itDense = em.fragIdToDense1Based.find(a.fragmentId);
            const int denseFragId = (itDense != em.fragIdToDense1Based.end()) ? itDense->second : 1;
            atomSpec += "(" + std::to_string(denseFragId) + ")";
        }
        return atomSpec;
    };

    if (spec.useInternalZMatrix) {
        oss << "* gzmt " << spec.charge << " " << std::max(1, spec.multiplicity) << "\n";
        Mol3DDocument subDoc;
        for (int docIdx : em.exportedDocIndices) subDoc.atoms.push_back(doc.atoms[size_t(docIdx)]);
        for (const auto& b : doc.bonds) {
            int ea = (b.atomA >= 0 && size_t(b.atomA) < em.docToExport0Based.size()) ? em.docToExport0Based[size_t(b.atomA)] : -1;
            int eb = (b.atomB >= 0 && size_t(b.atomB) < em.docToExport0Based.size()) ? em.docToExport0Based[size_t(b.atomB)] : -1;
            if (ea >= 0 && eb >= 0) subDoc.addBond(ea, eb, b.order, b.isAromatic, b.isCoordination);
        }
        const auto zrows = buildZMatrixFromDocument(subDoc);
        oss << std::fixed;
        for (size_t r = 0; r < zrows.size(); ++r) {
            std::string atomSpec = formatOrcaAtomSpec(subDoc.atoms[r]);
            oss << "  " << std::left << std::setw(atomSpec.size() >= 6 ? int(atomSpec.size() + 2) : 6) << atomSpec;
            if (r >= 1) {
                oss << std::right << std::setw(5) << (zrows[r].bondAtom0Based + 1)
                    << std::setw(14) << std::setprecision(8) << zrows[r].bondLengthAng;
            }
            if (r >= 2) {
                oss << std::right << std::setw(5) << (zrows[r].angleAtom0Based + 1)
                    << std::setw(13) << std::setprecision(6) << zrows[r].angleDeg;
            }
            if (r >= 3) {
                oss << std::right << std::setw(5) << (zrows[r].dihedralAtom0Based + 1)
                    << std::setw(13) << std::setprecision(6) << zrows[r].dihedralDeg;
            }
            const auto& sa = subDoc.atoms[r];
            if (sa.atomicNumber > 0 && (sa.isotope > 0 || sa.customMassAmu > 0.05)) {
                oss << "   M = " << std::setprecision(9) << sa.effectiveMassAmu();
            }
            if (sa.atomicNumber <= 0 && !sa.isGhost) {
                oss << "   # X-dummy";
            }
            oss << "\n";
        }
        oss << "*\n";
    } else {
        oss << "* xyz " << spec.charge << " " << std::max(1, spec.multiplicity) << "\n";
        for (int docIdx : em.exportedDocIndices) {
            const auto& a = doc.atoms[size_t(docIdx)];
            std::string atomSpec = formatOrcaAtomSpec(a);
            oss << "  " << std::left << std::setw(atomSpec.size() >= 6 ? int(atomSpec.size() + 2) : 6) << atomSpec
                << std::right << std::fixed << std::setprecision(8)
                << std::setw(15) << a.pos.x
                << std::setw(15) << a.pos.y
                << std::setw(15) << a.pos.z;
            if (a.atomicNumber > 0 && (a.isotope > 0 || a.customMassAmu > 0.05)) {
                oss << "   M = " << std::setprecision(9) << a.effectiveMassAmu();
            }
            if (a.atomicNumber <= 0 && !a.isGhost) {
                oss << "   # X-dummy";
            }
            oss << "\n";
        }
        oss << "*\n";
    }
    return oss.str();
}

std::string QmIo::writeXyzString(const Mol3DDocument& doc, bool includeGhostAtoms) {
    int count = 0;
    for (const auto& a : doc.atoms) {
        if (includeGhostAtoms ? (a.atomicNumber > 0 || a.isGhost) : (a.atomicNumber > 0 && !a.isGhost)) ++count;
    }
    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss << count << "\n";
    oss << sanitizeSingleLine(doc.title.empty() ? "JChemDraft 3D" : doc.title);
    if (doc.hasEnergy) {
        oss << "  E=" << std::fixed << std::setprecision(10) << doc.energyHartree << " Eh";
    }
    oss << "\n" << std::fixed << std::setprecision(8);
    for (const auto& a : doc.atoms) {
        if (includeGhostAtoms) {
            if (a.atomicNumber <= 0 && !a.isGhost) continue;
        } else {
            if (a.atomicNumber <= 0 || a.isGhost) continue;
        }
        std::string sym = (a.atomicNumber <= 0) ? "Bq" : std::string(elementInfo3D(a.atomicNumber).symbol);
        if (a.atomicNumber > 0 && a.isGhost) sym += "-Bq";
        oss << std::left << std::setw(sym.size() >= 4 ? int(sym.size() + 2) : 4) << sym
            << std::right
            << std::setw(15) << a.pos.x
            << std::setw(15) << a.pos.y
            << std::setw(15) << a.pos.z << "\n";
    }
    return oss.str();
}

bool QmIo::saveXyzFile(const Mol3DDocument& doc, const std::string& filePath, bool includeGhostAtoms) {
    QSaveFile f(QString::fromStdString(filePath));
    if (!f.open(QIODevice::WriteOnly)) return false;
    std::string txt = writeXyzString(doc, includeGhostAtoms);
    f.write(txt.data(), static_cast<qint64>(txt.size()));
    return f.commit();
}

bool QmIo::parseXyzText(const std::string& text, Mol3DDocument& outDoc, std::string* outError) {
    std::istringstream iss(text);
    std::vector<TrajectoryFrame3D> frames;
    std::vector<int> firstAtomsZ;
    std::vector<bool> firstGhosts;
    std::vector<int> firstIsotopes;
    std::string firstTitle;

    std::string line;
    while (std::getline(iss, line)) {
        std::string tr = trimLine(line);
        if (tr.empty()) continue;
        int nAtoms = 0;
        if (!parseIntSafe(tr, nAtoms) || nAtoms <= 0 || nAtoms > 500000) break;

        std::string commentLine;
        if (!std::getline(iss, commentLine)) break;
        commentLine = trimLine(commentLine);

        TrajectoryFrame3D frame;
        frame.stepNumber = static_cast<int>(frames.size()) + 1;
        frame.comment = commentLine;
        {
            auto toks = splitTokens(commentLine);
            for (size_t ti = 0; ti < toks.size(); ++ti) {
                double ev = 0.0;
                if ((toks[ti] == "energy:" || toks[ti] == "E" || toks[ti] == "E=" || toks[ti] == "Energy:") &&
                    ti + 1 < toks.size() && parseDoubleSafe(toks[ti + 1], ev)) {
                    frame.energyHartree = ev;
                    frame.hasEnergy = true;
                    break;
                }
                if (toks[ti].rfind("E=", 0) == 0 && parseDoubleSafe(toks[ti].substr(2), ev)) {
                    frame.energyHartree = ev;
                    frame.hasEnergy = true;
                    break;
                }
                if (ti == 0 && toks.size() <= 3 && parseDoubleSafe(toks[0], ev) && ev < -0.1) {
                    frame.energyHartree = ev;
                    frame.hasEnergy = true;
                    break;
                }
            }
        }

        std::vector<int> zFrame;
        std::vector<int> isoFrame;
        std::vector<bool> ghostFrame;
        zFrame.reserve(size_t(nAtoms));
        isoFrame.reserve(size_t(nAtoms));
        ghostFrame.reserve(size_t(nAtoms));
        frame.positions.reserve(size_t(nAtoms));
        bool frameOk = true;
        for (int a = 0; a < nAtoms; ++a) {
            if (!std::getline(iss, line)) { frameOk = false; break; }
            auto toks = splitTokens(line);
            if (toks.size() < 4) { frameOk = false; break; }
            int z = 0, iso = 0, frag = 1;
            bool isGhost = false;
            double x = 0.0, y = 0.0, zc = 0.0;
            if (!parseAtomTokenSpec(toks[0], z, iso, frag, &isGhost) ||
                !parseDoubleSafe(toks[1], x) || !parseDoubleSafe(toks[2], y) || !parseDoubleSafe(toks[3], zc)) {
                frameOk = false;
                break;
            }
            zFrame.push_back(z);
            isoFrame.push_back(iso);
            ghostFrame.push_back(isGhost);
            frame.positions.push_back({x, y, zc});
        }
        if (!frameOk) break;

        if (frames.empty()) {
            firstAtomsZ = std::move(zFrame);
            firstIsotopes = std::move(isoFrame);
            firstGhosts = std::move(ghostFrame);
            firstTitle = commentLine;
        } else if (zFrame.size() != firstAtomsZ.size()) {
            break;
        }
        frames.push_back(std::move(frame));
    }

    if (frames.empty()) {
        if (outError) *outError = "无法从 XYZ 文本解析出有效三维原子坐标。";
        return false;
    }

    for (size_t fi = 1; fi < frames.size(); ++fi) {
        if (frames[fi].hasEnergy && frames[fi - 1].hasEnergy) {
            frames[fi].energyChangeHartree = frames[fi].energyHartree - frames[fi - 1].energyHartree;
            frames[fi].hasEnergyChange = true;
        }
    }

    outDoc.clear();
    outDoc.title = firstTitle.empty() ? "XYZ Molecule" : firstTitle;
    const auto& lastF = frames.back();
    for (size_t i = 0; i < firstAtomsZ.size(); ++i) {
        int ai = outDoc.addAtom(firstAtomsZ[i], lastF.positions[i], 0, firstIsotopes[i]);
        if (i < firstGhosts.size()) outDoc.atoms[size_t(ai)].isGhost = firstGhosts[i];
    }
    if (lastF.hasEnergy) {
        outDoc.energyHartree = lastF.energyHartree;
        outDoc.hasEnergy = true;
    }
    if (frames.size() > 1) {
        outDoc.trajectory = std::move(frames);
    }
    outDoc.perceiveBondsFromDistances(1.24);
    return true;
}

std::vector<ZMatrixRow3D> QmIo::buildZMatrixFromDocument(const Mol3DDocument& doc) {
    const int n = static_cast<int>(doc.atoms.size());
    std::vector<ZMatrixRow3D> rows(static_cast<size_t>(n));
    if (n == 0) return rows;

    auto isBonded = [&](int a, int b) -> bool {
        return doc.findBondIndex(a, b) >= 0;
    };
    auto sinAngleAt = [&](int a, int center, int c) -> double {
        Vec3d u = (doc.atoms[size_t(a)].pos - doc.atoms[size_t(center)].pos).normalized();
        Vec3d v = (doc.atoms[size_t(c)].pos - doc.atoms[size_t(center)].pos).normalized();
        double cs = std::clamp(u.dot(v), -1.0, 1.0);
        return std::sqrt(std::max(0.0, 1.0 - cs * cs));
    };

    for (int i = 0; i < n; ++i) {
        const auto& at = doc.atoms[size_t(i)];
        auto& r = rows[size_t(i)];
        r.atomIndex0Based = i;
        r.atomicNumber = at.atomicNumber;
        r.isGhost = at.isGhost;
        r.isotope = at.isotope;
        r.fragmentId = at.fragmentId;
        r.frozen = at.frozen;

        if (i == 0) continue;

        // 1. Pick bond reference atom i1 < i (prefer bonded neighbor, otherwise nearest prior atom)
        int bestI1 = 0;
        double bestScore1 = -1e30;
        for (int j = 0; j < i; ++j) {
            double d = std::max(0.1, doc.bondLength(i, j));
            double sc = (isBonded(i, j) ? 1000.0 : 0.0) - d;
            if (sc > bestScore1) {
                bestScore1 = sc;
                bestI1 = j;
            }
        }
        r.bondAtom0Based = bestI1;
        r.bondLengthAng = doc.bondLength(i, bestI1);
        if (i == 1) continue;

        // 2. Pick angle reference atom i2 < i (i2 != i1), avoiding collinear 0/180 deg singularities
        int bestI2 = (bestI1 == 0) ? 1 : 0;
        double bestScore2 = -1e30;
        for (int j = 0; j < i; ++j) {
            if (j == bestI1) continue;
            double sTh = sinAngleAt(i, bestI1, j);
            double d = std::max(0.1, doc.bondLength(bestI1, j));
            double bondedBonus = isBonded(bestI1, j) ? 10.0 : (isBonded(i, j) ? 3.0 : 1.0);
            // Strongly penalize near-collinear angle references (sin < 0.08 ~ < 4.6 deg or > 175.4 deg)
            double collinFactor = (sTh > 0.08) ? (1.0 + 0.5 * sTh) : (0.01 * sTh);
            double sc = collinFactor * (bondedBonus / (1.0 + 0.15 * d));
            if (sc > bestScore2) {
                bestScore2 = sc;
                bestI2 = j;
            }
        }
        r.angleAtom0Based = bestI2;
        r.angleDeg = doc.bondAngleDeg(i, bestI1, bestI2);
        if (i == 2) continue;

        // 3. Pick dihedral reference atom i3 < i (i3 != i1, i2), avoiding collinear i1-i2-i3 axis
        int bestI3 = -1;
        double bestScore3 = -1e30;
        for (int j = 0; j < i; ++j) {
            if (j == bestI1 || j == bestI2) continue;
            double sRef = sinAngleAt(bestI1, bestI2, j);
            double d = std::max(0.1, std::min(doc.bondLength(bestI2, j), doc.bondLength(bestI1, j)));
            double bondedBonus = isBonded(bestI2, j) ? 12.0 : (isBonded(bestI1, j) ? 6.0 : 1.0);
            double collinFactor = (sRef > 0.08) ? (1.0 + 0.5 * sRef) : (0.01 * sRef);
            double sc = collinFactor * (bondedBonus / (1.0 + 0.15 * d));
            if (sc > bestScore3) {
                bestScore3 = sc;
                bestI3 = j;
            }
        }
        if (bestI3 < 0) {
            for (int j = 0; j < i; ++j) {
                if (j != bestI1 && j != bestI2) { bestI3 = j; break; }
            }
        }
        r.dihedralAtom0Based = bestI3;
        r.dihedralDeg = doc.dihedralAngleDeg(i, bestI1, bestI2, bestI3);
    }
    return rows;
}

bool QmIo::reconstructPositionsFromZMatrix(const std::vector<ZMatrixRow3D>& rows,
                                           std::vector<Vec3d>& outPositions,
                                           const Mol3DDocument* preserveAnchorFrameDoc,
                                           std::string* outError) {
    const int n = static_cast<int>(rows.size());
    outPositions.assign(size_t(n), Vec3d{});
    if (n == 0) return true;

    // Optional anchor frame from existing 3D document so editing one internal coordinate keeps the molecule stationary
    Vec3d origin0{0.0, 0.0, 0.0};
    Vec3d axisU{0.0, 0.0, 1.0};
    Vec3d planePerp{1.0, 0.0, 0.0};
    if (preserveAnchorFrameDoc && !preserveAnchorFrameDoc->atoms.empty()) {
        origin0 = preserveAnchorFrameDoc->atoms[0].pos;
        if (preserveAnchorFrameDoc->atoms.size() >= 2) {
            Vec3d d01 = preserveAnchorFrameDoc->atoms[1].pos - origin0;
            if (d01.normSq() > 1e-10) axisU = d01.normalized();
        }
        Vec3d helper = (std::abs(axisU.x) < 0.85) ? Vec3d{1.0, 0.0, 0.0} : Vec3d{0.0, 1.0, 0.0};
        planePerp = (helper - axisU * axisU.dot(helper)).normalized({1.0, 0.0, 0.0});
        if (preserveAnchorFrameDoc->atoms.size() >= 3 && rows.size() >= 3) {
            int r2i1 = std::clamp(rows[2].bondAtom0Based, 0, 1);
            Vec3d base2 = (r2i1 == 0) ? origin0 : preserveAnchorFrameDoc->atoms[1].pos;
            int r2i2 = (r2i1 == 0) ? 1 : 0;
            Vec3d u12 = (preserveAnchorFrameDoc->atoms[size_t(r2i2)].pos - base2).normalized(axisU);
            Vec3d d2 = preserveAnchorFrameDoc->atoms[2].pos - base2;
            Vec3d perp2 = d2 - u12 * u12.dot(d2);
            if (perp2.normSq() > 1e-10) {
                planePerp = perp2.normalized();
            } else {
                for (size_t k = 3; k < preserveAnchorFrameDoc->atoms.size(); ++k) {
                    Vec3d dk = preserveAnchorFrameDoc->atoms[k].pos - origin0;
                    Vec3d pk = dk - axisU * axisU.dot(dk);
                    if (pk.normSq() > 1e-10) {
                        planePerp = pk.normalized();
                        break;
                    }
                }
            }
        }
    }

    outPositions[0] = origin0;
    if (n == 1) return true;

    for (int i = 1; i < n; ++i) {
        const auto& r = rows[size_t(i)];
        const double R = r.bondLengthAng;
        if (!std::isfinite(R) || R < 0.02 || R > 500.0) {
            if (outError) *outError = "Z-Matrix 第 " + std::to_string(i + 1) + " 行键长数值非法。";
            return false;
        }
        if (r.bondAtom0Based < 0 || r.bondAtom0Based >= i) {
            if (outError) *outError = "Z-Matrix 第 " + std::to_string(i + 1) + " 行键长参考原子序号越界。";
            return false;
        }
        const Vec3d& pB = outPositions[size_t(r.bondAtom0Based)];

        if (i == 1) {
            outPositions[1] = pB + axisU * R;
            continue;
        }

        if (r.angleAtom0Based < 0 || r.angleAtom0Based >= i || r.angleAtom0Based == r.bondAtom0Based ||
            !std::isfinite(r.angleDeg)) {
            if (outError) *outError = "Z-Matrix 第 " + std::to_string(i + 1) + " 行键角参考原子或角度非法。";
            return false;
        }
        const Vec3d& pC = outPositions[size_t(r.angleAtom0Based)];
        const Vec3d u1 = (pC - pB).normalized(axisU);
        const double th = r.angleDeg * kDegToRadD;

        if (i == 2) {
            Vec3d ex = planePerp - u1 * u1.dot(planePerp);
            if (ex.normSq() < 1e-10) {
                Vec3d ref = (std::abs(u1.x) < 0.85) ? Vec3d{1.0, 0.0, 0.0} : Vec3d{0.0, 1.0, 0.0};
                ex = (ref - u1 * u1.dot(ref)).normalized();
            } else {
                ex = ex.normalized();
            }
            outPositions[2] = pB + (u1 * std::cos(th) + ex * std::sin(th)) * R;
            continue;
        }

        if (r.dihedralAtom0Based < 0 || r.dihedralAtom0Based >= i ||
            r.dihedralAtom0Based == r.bondAtom0Based || r.dihedralAtom0Based == r.angleAtom0Based ||
            !std::isfinite(r.dihedralDeg)) {
            if (outError) *outError = "Z-Matrix 第 " + std::to_string(i + 1) + " 行二面角参考原子或角度非法。";
            return false;
        }
        const Vec3d& pD = outPositions[size_t(r.dihedralAtom0Based)];
        const Vec3d b2 = pD - pC;
        Vec3d w = b2 - u1 * u1.dot(b2);
        Vec3d ex;
        if (w.normSq() < 1e-12) {
            Vec3d ref = (std::abs(u1.x) < 0.85) ? Vec3d{1.0, 0.0, 0.0} : Vec3d{0.0, 1.0, 0.0};
            ex = (ref - u1 * u1.dot(ref)).normalized();
        } else {
            ex = w.normalized();
        }
        // Right-handed frame `(u1, ex, ey = u1 x ex)` reproduces `Mol3DDocument::dihedralAngleDeg(i, i1, i2, i3) == phi`!
        const Vec3d ey = u1.cross(ex).normalized();
        const double phi = r.dihedralDeg * kDegToRadD;
        outPositions[size_t(i)] = pB + (u1 * std::cos(th) + (ex * std::cos(phi) - ey * std::sin(phi)) * std::sin(th)) * R;
    }
    return true;
}

std::string QmIo::formatZMatrixString(const Mol3DDocument& doc, bool symbolicVariables) {
    const auto zrows = buildZMatrixFromDocument(doc);
    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss << std::fixed;
    for (size_t r = 0; r < zrows.size(); ++r) {
        std::string sym = doc.atoms[r].displaySymbol();
        oss << std::left << std::setw(6) << sym;
        if (r >= 1) {
            oss << std::right << std::setw(5) << (zrows[r].bondAtom0Based + 1);
            if (symbolicVariables) oss << "   " << std::left << std::setw(8) << ("B" + std::to_string(r));
            else oss << std::right << std::setw(14) << std::setprecision(8) << zrows[r].bondLengthAng;
        }
        if (r >= 2) {
            oss << std::right << std::setw(5) << (zrows[r].angleAtom0Based + 1);
            if (symbolicVariables) oss << "   " << std::left << std::setw(8) << ("A" + std::to_string(r - 1));
            else oss << std::right << std::setw(13) << std::setprecision(6) << zrows[r].angleDeg;
        }
        if (r >= 3) {
            oss << std::right << std::setw(5) << (zrows[r].dihedralAtom0Based + 1);
            if (symbolicVariables) oss << "   " << std::left << std::setw(8) << ("D" + std::to_string(r - 2));
            else oss << std::right << std::setw(13) << std::setprecision(6) << zrows[r].dihedralDeg;
        }
        oss << "\n";
    }
    if (symbolicVariables && zrows.size() >= 2) {
        oss << "\n" << std::setprecision(8);
        for (size_t r = 1; r < zrows.size(); ++r) {
            oss << "   " << std::left << std::setw(8) << ("B" + std::to_string(r))
                << std::right << std::setw(15) << zrows[r].bondLengthAng << "\n";
        }
        for (size_t r = 2; r < zrows.size(); ++r) {
            oss << "   " << std::left << std::setw(8) << ("A" + std::to_string(r - 1))
                << std::right << std::setw(15) << zrows[r].angleDeg << "\n";
        }
        for (size_t r = 3; r < zrows.size(); ++r) {
            oss << "   " << std::left << std::setw(8) << ("D" + std::to_string(r - 2))
                << std::right << std::setw(15) << zrows[r].dihedralDeg << "\n";
        }
    }
    return oss.str();
}

bool QmIo::parseGaussianInputText(const std::string& text, Mol3DDocument& outDoc, std::string* outError) {
    std::istringstream iss(text);
    std::vector<std::string> lines;
    std::string ln;
    while (std::getline(iss, ln)) {
        if (!ln.empty() && ln.back() == '\r') ln.pop_back();
        lines.push_back(ln);
    }

    // Locate first Route section `#...`
    size_t idx = 0;
    while (idx < lines.size()) {
        std::string tr = trimLine(lines[idx]);
        if (!tr.empty() && tr[0] == '#') break;
        ++idx;
    }
    if (idx >= lines.size()) {
        if (outError) *outError = "Gaussian 输入文件中未找到 '#' 路由行。";
        return false;
    }
    std::string routeUpper;
    while (idx < lines.size() && !trimLine(lines[idx]).empty()) {
        routeUpper += " " + toUpperAscii(trimLine(lines[idx]));
        ++idx;
    }
    const bool hasGeomConnectivity = (routeUpper.find("CONNECTIVITY") != std::string::npos);
    const int expectedStructures = (routeUpper.find("QST3") != std::string::npos) ? 3
                                 : ((routeUpper.find("QST2") != std::string::npos) ? 2 : 1);

    auto parseOneGaussianMoleculeSpec = [&](size_t& curIdx, Mol3DDocument& specDoc, std::string* specErr) -> bool {
        while (curIdx < lines.size() && trimLine(lines[curIdx]).empty()) ++curIdx;
        if (curIdx >= lines.size()) return false;

        std::string title;
        while (curIdx < lines.size() && !trimLine(lines[curIdx]).empty()) {
            if (!title.empty()) title += " ";
            title += trimLine(lines[curIdx]);
            ++curIdx;
        }
        while (curIdx < lines.size() && trimLine(lines[curIdx]).empty()) ++curIdx;
        if (curIdx >= lines.size()) {
            if (specErr) *specErr = "Gaussian 输入文件中未找到电荷与自旋多重度段落。";
            return false;
        }

        auto cmToks = splitTokens(lines[curIdx]);
        int chg = 0, mult = 1;
        if (cmToks.size() < 2 || (cmToks.size() % 2 != 0) ||
            !parseIntSafe(cmToks[0], chg) || !parseIntSafe(cmToks[1], mult) ||
            std::abs(chg) > 1000 || mult < 1 || mult > 1000) {
            if (specErr) *specErr = "Gaussian 电荷与自旋多重度格式错误。";
            return false;
        }
        ++curIdx;

        specDoc.clear();
        specDoc.title = title.empty() ? "Gaussian Input" : title;
        specDoc.netCharge = chg;
        specDoc.spinMultiplicity = mult;
        if (cmToks.size() >= 4) {
            int fragIdx = 1;
            for (size_t p = 2; p + 1 < cmToks.size(); p += 2, ++fragIdx) {
                int fc = 0, fm = 1;
                if (!parseIntSafe(cmToks[p], fc) || !parseIntSafe(cmToks[p + 1], fm) || fm == 0) {
                    if (specErr) *specErr = "Gaussian 分片电荷或自旋多重度格式错误（多重度不可为 0）。";
                    return false;
                }
                specDoc.fragmentChargeMult[fragIdx] = {fc, fm};
            }
        }

        struct RawCoordRow {
            int z = 0;
            int iso = 0;
            int fragId = 1;
            bool isGhost = false;
            bool frozen = false;
            double customMass = 0.0;
            bool isCartesian = false;
            bool hasSymbolicCartesian = false;
            Vec3d cartPos{};
            std::string xExpr, yExpr, zExpr;
            int i1 = -1, i2 = -1, i3 = -1;
            std::string rExpr, aExpr, dExpr;
            int altFormatFlag = 0; // 0 = dihedral, +-1 = two bond angles
        };
        std::vector<RawCoordRow> rawRows;
        bool hasAnyZMatrixRow = false;
        bool hasAnySymbolicCartesian = false;

        auto isNumericOrSymbolExpr = [](const std::string& tok) -> bool {
            double v = 0.0;
            if (parseDoubleSafe(tok, v)) return true;
            std::string s = trimLine(tok);
            if (!s.empty() && (s[0] == '+' || s[0] == '-')) s = trimLine(s.substr(1));
            if (s.empty() || !std::isalpha(static_cast<unsigned char>(s[0]))) return false;
            for (char c : s) {
                if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_') return false;
            }
            return true;
        };

        while (curIdx < lines.size()) {
            std::string tr = trimLine(lines[curIdx]);
            ++curIdx;
            if (tr.empty()) break;
            // Allow `Variables:` / `Constants:` directly terminating a Z-matrix without blank line
            std::string trUp = toUpperAscii(tr);
            if (trUp == "VARIABLES:" || trUp == "CONSTANTS:") break;

            auto toks = splitTokens(tr);
            if (toks.empty()) break;

            RawCoordRow row;
            if (!parseAtomTokenSpec(toks[0], row.z, row.iso, row.fragId, &row.isGhost, &row.customMass)) {
                if (specErr) *specErr = "Gaussian 分子坐标行包含无法识别的原子符号: " + toks[0];
                return false;
            }

            const int rowIdx = static_cast<int>(rawRows.size());
            int flagOrRef1 = 999999;
            const bool tok1IsInt = (toks.size() >= 2 && parseIntSafe(toks[1], flagOrRef1));

            // Check Cartesian formats first (including symbolic Cartesian scan variables like `N -0.557 0. z`):
            //  a) `Sym  x  y  z` (4 tokens, NOT rowIdx==1 Z-matrix which has 3 tokens)
            //  b) `Sym  0/-1  x  y  z` (5 tokens where second token is 0 or -1 freeze flag)
            double cx = 0.0, cy = 0.0, cz = 0.0;
            int secondIntCheck = 0;
            const bool isFrozenZMatRow1 =
                hasAnyZMatrixRow && rowIdx == 1 && toks.size() == 4 &&
                tok1IsInt && (flagOrRef1 == 0 || flagOrRef1 == -1) &&
                parseIntSafe(toks[2], secondIntCheck) && secondIntCheck == 1;
            if (!isFrozenZMatRow1 && toks.size() == 4 && isNumericOrSymbolExpr(toks[1]) &&
                isNumericOrSymbolExpr(toks[2]) && isNumericOrSymbolExpr(toks[3])) {
                row.isCartesian = true;
                if (parseDoubleSafe(toks[1], cx) && parseDoubleSafe(toks[2], cy) && parseDoubleSafe(toks[3], cz)) {
                    row.cartPos = {cx, cy, cz};
                } else {
                    row.hasSymbolicCartesian = true;
                    row.xExpr = toks[1]; row.yExpr = toks[2]; row.zExpr = toks[3];
                    hasAnySymbolicCartesian = true;
                }
                rawRows.push_back(std::move(row));
                continue;
            }
            if (toks.size() == 5 && tok1IsInt && (flagOrRef1 == 0 || flagOrRef1 == -1) &&
                isNumericOrSymbolExpr(toks[2]) && isNumericOrSymbolExpr(toks[3]) && isNumericOrSymbolExpr(toks[4])) {
                row.isCartesian = true;
                row.frozen = (flagOrRef1 == -1);
                if (parseDoubleSafe(toks[2], cx) && parseDoubleSafe(toks[3], cy) && parseDoubleSafe(toks[4], cz)) {
                    row.cartPos = {cx, cy, cz};
                } else {
                    row.hasSymbolicCartesian = true;
                    row.xExpr = toks[2]; row.yExpr = toks[3]; row.zExpr = toks[4];
                    hasAnySymbolicCartesian = true;
                }
                rawRows.push_back(std::move(row));
                continue;
            }

            // Otherwise parse Gaussian Z-Matrix row (supporting optional `0` / `-1` freeze token after atom spec)!
            hasAnyZMatrixRow = true;
            std::vector<std::string> zToks = toks;
            if (zToks.size() >= 2 && tok1IsInt && (flagOrRef1 == 0 || flagOrRef1 == -1)) {
                row.frozen = (flagOrRef1 == -1);
                zToks.erase(zToks.begin() + 1);
            }
            int zRef1 = -1;
            const bool zTok1IsInt = (zToks.size() >= 2 && parseIntSafe(zToks[1], zRef1));
            if (rowIdx == 0 && zToks.size() == 1) {
                rawRows.push_back(std::move(row));
                continue;
            }
            if (rowIdx >= 1 && zToks.size() == 3 && zTok1IsInt && zRef1 >= 1 && zRef1 <= rowIdx) {
                if (rowIdx != 1) {
                    if (specErr) *specErr = "Z-Matrix 第 " + std::to_string(rowIdx + 1) + " 行缺少键角/二面角定义。";
                    return false;
                }
                row.i1 = zRef1 - 1;
                row.rExpr = zToks[2];
                rawRows.push_back(std::move(row));
                continue;
            }
            int ref2 = -1;
            if (rowIdx >= 2 && zToks.size() == 5 && zTok1IsInt && zRef1 >= 1 && zRef1 <= rowIdx &&
                parseIntSafe(zToks[3], ref2) && ref2 >= 1 && ref2 <= rowIdx && ref2 != zRef1) {
                if (rowIdx != 2) {
                    if (specErr) *specErr = "Z-Matrix 第 " + std::to_string(rowIdx + 1) + " 行缺少二面角定义。";
                    return false;
                }
                row.i1 = zRef1 - 1;
                row.rExpr = zToks[2];
                row.i2 = ref2 - 1;
                row.aExpr = zToks[4];
                rawRows.push_back(std::move(row));
                continue;
            }
            int ref3 = -1;
            if (rowIdx >= 3 && (zToks.size() == 7 || zToks.size() == 8) &&
                zTok1IsInt && zRef1 >= 1 && zRef1 <= rowIdx &&
                parseIntSafe(zToks[3], ref2) && ref2 >= 1 && ref2 <= rowIdx && ref2 != zRef1 &&
                parseIntSafe(zToks[5], ref3) && ref3 >= 1 && ref3 <= rowIdx &&
                ref3 != zRef1 && ref3 != ref2) {
                int fmtFlag = 0;
                if (zToks.size() == 8 && (!parseIntSafe(zToks[7], fmtFlag) || std::abs(fmtFlag) > 1)) {
                    if (specErr) *specErr = "Z-Matrix 第 " + std::to_string(rowIdx + 1) + " 行末尾格式标志非法。";
                    return false;
                }
                row.i1 = zRef1 - 1;
                row.rExpr = zToks[2];
                row.i2 = ref2 - 1;
                row.aExpr = zToks[4];
                row.i3 = ref3 - 1;
                row.dExpr = zToks[6];
                row.altFormatFlag = fmtFlag;
                rawRows.push_back(std::move(row));
                continue;
            }

            if (specErr) *specErr = "无法解析 Gaussian 坐标行: " + tr;
            return false;
        }

        if (rawRows.empty()) {
            if (specErr) *specErr = "Gaussian 输入文件中未包含有效分子坐标（可能使用了 Geom=Check）。";
            return false;
        }

        // If Z-Matrix or symbolic Cartesian rows exist, parse optional Variables / Constants blocks right below
        std::map<std::string, double> zVars;
        if (hasAnyZMatrixRow || hasAnySymbolicCartesian) {
            int blankBlocksSeen = 0;
            while (curIdx < lines.size() && blankBlocksSeen < 2) {
                std::string tr = trimLine(lines[curIdx]);
                if (tr.empty()) {
                    ++curIdx;
                    if (!zVars.empty()) ++blankBlocksSeen;
                    continue;
                }
                std::string trUp = toUpperAscii(tr);
                if (trUp == "VARIABLES:" || trUp == "CONSTANTS:") {
                    ++curIdx;
                    blankBlocksSeen = 0;
                    continue;
                }
                // Check if this line is already a `geom=connectivity` line (`1 2 1.0 ...` starting with integer 1)
                std::string normEq = tr;
                for (char& ch : normEq) if (ch == '=') ch = ' ';
                auto vToks = splitTokens(normEq);
                int dummyInt = 0;
                if (vToks.empty() || parseIntSafe(vToks[0], dummyInt)) {
                    break;
                }
                double vVal = 0.0;
                if (vToks.size() >= 2 && parseDoubleSafe(vToks[1], vVal)) {
                    zVars[toUpperAscii(vToks[0])] = vVal;
                    ++curIdx;
                } else {
                    break;
                }
            }
        }

        auto evalZExpr = [&](const std::string& expr, double& outVal) -> bool {
            if (parseDoubleSafe(expr, outVal)) return true;
            std::string clean = trimLine(expr);
            if (clean.empty()) return false;
            double sign = 1.0;
            if (clean[0] == '-') { sign = -1.0; clean = trimLine(clean.substr(1)); }
            else if (clean[0] == '+') { clean = trimLine(clean.substr(1)); }
            auto it = zVars.find(toUpperAscii(clean));
            if (it == zVars.end()) return false;
            outVal = sign * it->second;
            return true;
        };

        auto resolveCartRow = [&](const RawCoordRow& r, Vec3d& outP) -> bool {
            if (!r.hasSymbolicCartesian) {
                outP = r.cartPos;
                return true;
            }
            if (!evalZExpr(r.xExpr, outP.x) || !evalZExpr(r.yExpr, outP.y) || !evalZExpr(r.zExpr, outP.z)) {
                if (specErr) *specErr = "Gaussian 笛卡尔坐标符号变量未定义: " + r.xExpr + " " + r.yExpr + " " + r.zExpr;
                return false;
            }
            return true;
        };

        std::vector<Vec3d> positions(rawRows.size(), Vec3d{});
        if (!hasAnyZMatrixRow) {
            for (size_t i = 0; i < rawRows.size(); ++i) {
                if (!resolveCartRow(rawRows[i], positions[i])) return false;
            }
        } else {
            // Reconstruct row-by-row supporting pure Z-Matrix, mixed Cartesian + Z-Matrix, and +-1 two-angle rows!
            for (size_t i = 0; i < rawRows.size(); ++i) {
                const auto& r = rawRows[i];
                if (r.isCartesian) {
                    if (!resolveCartRow(r, positions[i])) return false;
                    continue;
                }
                if (i == 0) {
                    positions[0] = {0.0, 0.0, 0.0};
                    continue;
                }
                double R = 0.0;
                if (!evalZExpr(r.rExpr, R) || R < 0.02 || R > 500.0) {
                    if (specErr) *specErr = "Z-Matrix 变量或键长未定义/非法: " + r.rExpr;
                    return false;
                }
                const Vec3d& pB = positions[size_t(r.i1)];
                if (i == 1) {
                    positions[1] = pB + Vec3d{0.0, 0.0, R};
                    continue;
                }
                double ang1Deg = 0.0;
                if (!evalZExpr(r.aExpr, ang1Deg)) {
                    if (specErr) *specErr = "Z-Matrix 变量或键角未定义: " + r.aExpr;
                    return false;
                }
                const Vec3d& pC = positions[size_t(r.i2)];
                const Vec3d u1 = (pC - pB).normalized({0.0, 0.0, 1.0});
                const double th = ang1Deg * kDegToRadD;
                if (i == 2) {
                    Vec3d ref = (std::abs(u1.x) < 0.85) ? Vec3d{1.0, 0.0, 0.0} : Vec3d{0.0, 1.0, 0.0};
                    Vec3d ex = (ref - u1 * u1.dot(ref)).normalized();
                    positions[2] = pB + (u1 * std::cos(th) + ex * std::sin(th)) * R;
                    continue;
                }
                double ang2OrDihDeg = 0.0;
                if (!evalZExpr(r.dExpr, ang2OrDihDeg)) {
                    if (specErr) *specErr = "Z-Matrix 变量或二面角未定义: " + r.dExpr;
                    return false;
                }
                const Vec3d& pD = positions[size_t(r.i3)];
                if (r.altFormatFlag == 0) {
                    const Vec3d b2 = pD - pC;
                    Vec3d w = b2 - u1 * u1.dot(b2);
                    Vec3d ex;
                    if (w.normSq() < 1e-12) {
                        Vec3d ref = (std::abs(u1.x) < 0.85) ? Vec3d{1.0, 0.0, 0.0} : Vec3d{0.0, 1.0, 0.0};
                        ex = (ref - u1 * u1.dot(ref)).normalized();
                    } else {
                        ex = w.normalized();
                    }
                    const Vec3d ey = u1.cross(ex).normalized();
                    const double phi = ang2OrDihDeg * kDegToRadD;
                    positions[i] = pB + (u1 * std::cos(th) + (ex * std::cos(phi) - ey * std::sin(phi)) * std::sin(th)) * R;
                } else {
                    // Gaussian alternate format `+-1`: two bond angles `th1 = <(i, i1, i2)` and `th2 = <(i, i1, i3)`
                    const Vec3d u2 = (pD - pB).normalized({1.0, 0.0, 0.0});
                    const double c1 = std::cos(th);
                    const double c2 = std::cos(ang2OrDihDeg * kDegToRadD);
                    const double c12 = std::clamp(u1.dot(u2), -0.999999, 0.999999);
                    const double denom = std::max(1e-10, 1.0 - c12 * c12);
                    const double alpha = (c1 - c2 * c12) / denom;
                    const double beta = (c2 - c1 * c12) / denom;
                    Vec3d inPlane = u1 * alpha + u2 * beta;
                    Vec3d nrm = u1.cross(u2).normalized({0.0, 1.0, 0.0});
                    double remSq = std::max(0.0, 1.0 - inPlane.normSq());
                    Vec3d dir = (inPlane + nrm * (double(r.altFormatFlag) * std::sqrt(remSq))).normalized();
                    positions[i] = pB + dir * R;
                }
            }
        }

        for (size_t i = 0; i < rawRows.size(); ++i) {
            const auto& r = rawRows[i];
            int ai = specDoc.addAtom(r.z, positions[i], 0, r.iso);
            specDoc.atoms[size_t(ai)].frozen = r.frozen;
            specDoc.atoms[size_t(ai)].fragmentId = r.fragId;
            specDoc.atoms[size_t(ai)].isGhost = r.isGhost;
            if (r.customMass > 0.05 && r.z > 0) {
                assignMassOrIsotopeToAtom(specDoc.atoms[size_t(ai)], r.customMass, true);
            }
        }
        // Optional `geom=connectivity` explicit bond table (`1  2 1.5  6 1.5 ...` up to `N_nonDummy`).
        // Note: Gaussian excludes geometric dummy atoms (`X`, `Z==0 && !isGhost`) from 1-based connectivity numbering!
        bool parsedExplicitConnectivity = false;
        if (hasGeomConnectivity) {
            std::vector<int> nonDummyDocIndices;
            nonDummyDocIndices.reserve(specDoc.atoms.size());
            for (size_t ai = 0; ai < specDoc.atoms.size(); ++ai) {
                if (!(specDoc.atoms[ai].atomicNumber <= 0 && !specDoc.atoms[ai].isGhost)) {
                    nonDummyDocIndices.push_back(int(ai));
                }
            }
            const int nConnAtoms = static_cast<int>(nonDummyDocIndices.size());
            while (curIdx < lines.size() && trimLine(lines[curIdx]).empty()) ++curIdx;
            size_t peek = curIdx;
            int firstAtom1 = 0;
            if (peek < lines.size() && nConnAtoms > 0) {
                auto firstToks = splitTokens(lines[peek]);
                if (!firstToks.empty() && parseIntSafe(firstToks[0], firstAtom1) && firstAtom1 == 1) {
                    parsedExplicitConnectivity = true;
                    while (curIdx < lines.size()) {
                        std::string ctr = trimLine(lines[curIdx]);
                        if (ctr.empty()) { ++curIdx; break; }
                        auto cToks = splitTokens(ctr);
                        int src1 = 0;
                        if (cToks.empty() || ((cToks.size() - 1) % 2 != 0) ||
                            !parseIntSafe(cToks[0], src1) || src1 < 1 || src1 > nConnAtoms) {
                            break;
                        }
                        for (size_t p = 1; p + 1 < cToks.size(); p += 2) {
                            int dst1 = 0;
                            double bo = 1.0;
                            if (parseIntSafe(cToks[p], dst1) && parseDoubleSafe(cToks[p + 1], bo) &&
                                dst1 >= 1 && dst1 <= nConnAtoms && dst1 != src1 && bo > 0.05) {
                                int a0 = nonDummyDocIndices[size_t(src1 - 1)];
                                int b0 = nonDummyDocIndices[size_t(dst1 - 1)];
                                if (specDoc.atoms[size_t(a0)].atomicNumber > 0 &&
                                    specDoc.atoms[size_t(b0)].atomicNumber > 0) {
                                    bool arom = (std::abs(bo - 1.5) < 0.12);
                                    bool coord = (bo <= 0.6) ||
                                                 isTransitionOrInnerMetal3D(specDoc.atoms[size_t(a0)].atomicNumber) ||
                                                 isTransitionOrInnerMetal3D(specDoc.atoms[size_t(b0)].atomicNumber);
                                    specDoc.addBond(a0, b0, bo, arom, coord);
                                }
                            }
                        }
                        ++curIdx;
                    }
                }
            }
        }
        if (!parsedExplicitConnectivity) {
            specDoc.perceiveBondsFromDistances(1.24);
        }
        return true;
    };

    if (!parseOneGaussianMoleculeSpec(idx, outDoc, outError)) {
        return false;
    }

    // For QST2 / QST3 multi-structure inputs, parse Reactant / Product (/ TS Guess) into `outDoc.trajectory`
    // while strictly validating structure count, atom correspondence, and per-frame connectivity!
    if (expectedStructures >= 2) {
        TrajectoryFrame3D f1;
        f1.stepNumber = 1;
        f1.comment = "QST Reactant: " + outDoc.title;
        f1.positions = outDoc.snapshotPositions();
        f1.bonds = outDoc.bonds;
        f1.hasExplicitBonds = true;
        std::vector<TrajectoryFrame3D> qstFrames = {f1};

        for (int s = 2; s <= expectedStructures; ++s) {
            Mol3DDocument nextSpec;
            std::string qstErr;
            if (!parseOneGaussianMoleculeSpec(idx, nextSpec, &qstErr)) {
                if (outError) {
                    *outError = "QST" + std::to_string(expectedStructures) + " 输入文件缺少第 " +
                                std::to_string(s) + " 组分子结构定义。";
                }
                return false;
            }
            if (nextSpec.atoms.size() != outDoc.atoms.size()) {
                if (outError) {
                    *outError = "QST" + std::to_string(expectedStructures) + " 各组分子结构的原子数量不一致。";
                }
                return false;
            }
            for (size_t ai = 0; ai < outDoc.atoms.size(); ++ai) {
                if (nextSpec.atoms[ai].atomicNumber != outDoc.atoms[ai].atomicNumber) {
                    if (outError) {
                        *outError = "QST" + std::to_string(expectedStructures) + " 第 " + std::to_string(s) +
                                    " 组结构的第 " + std::to_string(ai + 1) + " 个原子元素与反应物不一致。";
                    }
                    return false;
                }
            }
            TrajectoryFrame3D fs;
            fs.stepNumber = s;
            fs.comment = ((s == 2) ? "QST Product: " : "QST TS Guess: ") + nextSpec.title;
            fs.positions = nextSpec.snapshotPositions();
            fs.bonds = std::move(nextSpec.bonds);
            fs.hasExplicitBonds = true;
            qstFrames.push_back(std::move(fs));
        }
        outDoc.trajectory = std::move(qstFrames);
    }
    return true;
}

bool QmIo::parseOrcaInputText(const std::string& text, Mol3DDocument& outDoc, std::string* outError) {
    std::istringstream iss(text);
    std::string ln;
    outDoc.clear();
    outDoc.title = "ORCA Input";

    bool inXyz = false;
    bool inGzmt = false;
    std::vector<ZMatrixRow3D> gzmtRows;
    std::vector<double> gzmtCustomMasses;
    while (std::getline(iss, ln)) {
        std::string tr = trimLine(ln);
        if (tr.empty()) continue;
        if (tr[0] == '#') {
            if (outDoc.title == "ORCA Input" && tr.size() > 1) outDoc.title = trimLine(tr.substr(1));
            continue;
        }
        if (!inXyz && !inGzmt) {
            if (tr[0] == '*') {
                auto toks = splitTokens(tr.substr(1));
                if (!toks.empty()) {
                    std::string kind = toUpperAscii(toks[0]);
                    if (kind == "XYZFILE" || kind == "GZMTFILE") {
                        if (outError) *outError = "该 ORCA 输入引用外部坐标文件，请直接打开对应的外部坐标文件。";
                        return false;
                    }
                    if (kind == "INT") {
                        if (outError) *outError = "该 ORCA 输入采用 * int 内坐标块，请使用 * xyz 或 * gzmt 块。";
                        return false;
                    }
                    if (kind == "XYZ" || kind == "GZMT") {
                        int chg = 0, mult = 1;
                        if (toks.size() < 3 || !parseIntSafe(toks[1], chg) || !parseIntSafe(toks[2], mult) ||
                            std::abs(chg) > 1000 || mult < 1 || mult > 1000) {
                            if (outError) *outError = "ORCA 坐标块的电荷或自旋多重度格式非法。";
                            return false;
                        }
                        outDoc.netCharge = chg;
                        outDoc.spinMultiplicity = mult;
                        if (kind == "GZMT") inGzmt = true;
                        else inXyz = true;
                    }
                }
            }
        } else if (inGzmt) {
            if (tr[0] == '*') break;
            const bool explicitDummyComment = (tr.find("# X-dummy") != std::string::npos);
            auto hashPos = tr.find('#');
            if (hashPos != std::string::npos) tr = trimLine(tr.substr(0, hashPos));
            auto bangPos = tr.find('!');
            if (bangPos != std::string::npos) tr = trimLine(tr.substr(0, bangPos));
            if (tr.empty()) continue;
            auto toks = splitTokens(tr);
            if (toks.empty()) continue;
            int z = 0, iso = 0, fragId = 1;
            bool isGhost = false;
            size_t col = 1;
            if (toks.size() >= 2 && toks[1] == ":") {
                isGhost = true;
                col = 2;
            }
            bool specGhost = false;
            double specMass = 0.0;
            if (!parseAtomTokenSpec(toks[0], z, iso, fragId, &specGhost, &specMass)) {
                if (outError) *outError = "ORCA * gzmt 块中包含无法识别的原子符号: " + toks[0];
                return false;
            }
            if (specGhost) isGhost = true;
            if (explicitDummyComment && z == 0) isGhost = false;
            // Extract optional trailing `M = <mass>` / `M <mass>` / `M=<mass>` before counting Z-Matrix columns
            double explicitMass = specMass;
            size_t effectiveEnd = toks.size();
            for (size_t ti = col; ti < toks.size(); ++ti) {
                std::string tu = toUpperAscii(toks[ti]);
                double mv = 0.0;
                if (tu == "M" && ti + 1 < toks.size()) {
                    if (toks[ti + 1] == "=" && ti + 2 < toks.size() && parseDoubleSafe(toks[ti + 2], mv)) {
                        explicitMass = mv;
                        effectiveEnd = ti;
                        break;
                    } else if (parseDoubleSafe(toks[ti + 1], mv)) {
                        explicitMass = mv;
                        effectiveEnd = ti;
                        break;
                    }
                } else if (tu.rfind("M=", 0) == 0 && parseDoubleSafe(toks[ti].substr(2), mv)) {
                    explicitMass = mv;
                    effectiveEnd = ti;
                    break;
                }
            }
            const int rowIdx = static_cast<int>(gzmtRows.size());
            ZMatrixRow3D zr;
            zr.atomIndex0Based = rowIdx;
            zr.atomicNumber = z;
            zr.isGhost = isGhost;
            zr.isotope = iso;
            zr.fragmentId = fragId;
            const size_t rem = (effectiveEnd >= col) ? (effectiveEnd - col) : 0;
            int i1 = 0, i2 = 0, i3 = 0;
            if (rowIdx == 0 && rem == 0) {
                gzmtRows.push_back(zr);
                gzmtCustomMasses.push_back(explicitMass);
            } else if (rowIdx == 1 && rem >= 2 && parseIntSafe(toks[col], i1) &&
                       parseDoubleSafe(toks[col + 1], zr.bondLengthAng)) {
                zr.bondAtom0Based = i1 - 1;
                gzmtRows.push_back(zr);
                gzmtCustomMasses.push_back(explicitMass);
            } else if (rowIdx == 2 && rem >= 4 && parseIntSafe(toks[col], i1) &&
                       parseDoubleSafe(toks[col + 1], zr.bondLengthAng) &&
                       parseIntSafe(toks[col + 2], i2) && parseDoubleSafe(toks[col + 3], zr.angleDeg)) {
                zr.bondAtom0Based = i1 - 1;
                zr.angleAtom0Based = i2 - 1;
                gzmtRows.push_back(zr);
                gzmtCustomMasses.push_back(explicitMass);
            } else if (rowIdx >= 3 && rem >= 6 && parseIntSafe(toks[col], i1) &&
                       parseDoubleSafe(toks[col + 1], zr.bondLengthAng) &&
                       parseIntSafe(toks[col + 2], i2) && parseDoubleSafe(toks[col + 3], zr.angleDeg) &&
                       parseIntSafe(toks[col + 4], i3) && parseDoubleSafe(toks[col + 5], zr.dihedralDeg)) {
                zr.bondAtom0Based = i1 - 1;
                zr.angleAtom0Based = i2 - 1;
                zr.dihedralAtom0Based = i3 - 1;
                gzmtRows.push_back(zr);
                gzmtCustomMasses.push_back(explicitMass);
            } else {
                if (outError) *outError = "ORCA * gzmt 块中包含格式错误的 Z-Matrix 行: " + tr;
                return false;
            }
        } else {
            if (tr[0] == '*') break;
            const bool explicitDummyComment = (tr.find("# X-dummy") != std::string::npos);
            // Strip inline `#` or `!` comments on coordinate line
            auto hashPos = tr.find('#');
            if (hashPos != std::string::npos) tr = trimLine(tr.substr(0, hashPos));
            auto bangPos = tr.find('!');
            if (bangPos != std::string::npos) tr = trimLine(tr.substr(0, bangPos));
            if (tr.empty()) continue;
            auto toks = splitTokens(tr);
            if (toks.size() < 4) {
                if (outError) *outError = "ORCA * xyz 块中包含字段不足的坐标行: " + tr;
                return false;
            }
            int z = 0, iso = 0, fragId = 1;
            bool isGhost = false;
            double x = 0.0, y = 0.0, zc = 0.0;
            size_t coordStart = 1;
            if (toks.size() >= 5 && toks[1] == ":") {
                // Two-token ORCA ghost syntax: `Ne : x y z` or `Ne(1) : x y z`
                isGhost = true;
                coordStart = 2;
            }
            bool parsedSpecGhost = false;
            if (toks.size() >= coordStart + 3 &&
                parseAtomTokenSpec(toks[0], z, iso, fragId, &parsedSpecGhost) &&
                parseDoubleSafe(toks[coordStart], x) &&
                parseDoubleSafe(toks[coordStart + 1], y) &&
                parseDoubleSafe(toks[coordStart + 2], zc)) {
                if (parsedSpecGhost) isGhost = true;
                if (explicitDummyComment && z == 0) isGhost = false;
                int ai = outDoc.addAtom(z, {x, y, zc}, 0, iso);
                outDoc.atoms[size_t(ai)].fragmentId = fragId;
                outDoc.atoms[size_t(ai)].isGhost = isGhost;
                // Check optional trailing `M = <mass>` or `M <mass>`
                for (size_t ti = coordStart + 3; ti < toks.size(); ++ti) {
                    std::string tu = toUpperAscii(toks[ti]);
                    double mv = 0.0;
                    if (tu == "M" && ti + 1 < toks.size()) {
                        if (toks[ti + 1] == "=" && ti + 2 < toks.size() && parseDoubleSafe(toks[ti + 2], mv)) {
                            assignMassOrIsotopeToAtom(outDoc.atoms[size_t(ai)], mv, true);
                            break;
                        } else if (parseDoubleSafe(toks[ti + 1], mv)) {
                            assignMassOrIsotopeToAtom(outDoc.atoms[size_t(ai)], mv, true);
                            break;
                        }
                    } else if (tu.rfind("M=", 0) == 0 && parseDoubleSafe(toks[ti].substr(2), mv)) {
                        assignMassOrIsotopeToAtom(outDoc.atoms[size_t(ai)], mv, true);
                        break;
                    }
                }
            } else {
                if (outError) *outError = "ORCA * xyz 块中包含无法解析的原子坐标行: " + tr;
                return false;
            }
        }
    }

    if (inGzmt && !gzmtRows.empty()) {
        std::vector<Vec3d> gPos;
        if (!reconstructPositionsFromZMatrix(gzmtRows, gPos, nullptr, outError)) {
            return false;
        }
        for (size_t i = 0; i < gzmtRows.size(); ++i) {
            int ai = outDoc.addAtom(gzmtRows[i].atomicNumber, gPos[i], 0, gzmtRows[i].isotope);
            outDoc.atoms[size_t(ai)].isGhost = gzmtRows[i].isGhost;
            outDoc.atoms[size_t(ai)].fragmentId = gzmtRows[i].fragmentId;
            if (i < gzmtCustomMasses.size() && gzmtCustomMasses[i] > 0.05 && gzmtRows[i].atomicNumber > 0) {
                assignMassOrIsotopeToAtom(outDoc.atoms[size_t(ai)], gzmtCustomMasses[i], true);
            }
        }
    }

    if (outDoc.atoms.empty()) {
        if (outError) *outError = "ORCA 输入文件中未找到有效的 * xyz 或 * gzmt 坐标块。";
        return false;
    }
    outDoc.perceiveBondsFromDistances(1.24);
    return true;
}

bool QmIo::parseGaussianOutputText(const std::string& text, Mol3DDocument& outDoc, std::string* outError) {
    std::istringstream iss(text);
    std::vector<std::string> lines;
    std::string ln;
    while (std::getline(iss, ln)) {
        if (!ln.empty() && ln.back() == '\r') ln.pop_back();
        lines.push_back(ln);
    }

    outDoc.clear();
    outDoc.title = "Gaussian Output";

    struct RawIrcGeom {
        int pathNum = 1; // 1 = Forward, 2 = Reverse (unless route says Reverse)
        int pointNum = 0;
        double rxCoord = 0.0;
        bool hasRxCoord = false;
        double energy = 0.0;
        bool hasEnergy = false;
        std::vector<Vec3d> positions;
    };

    struct GaussianJobRecord {
        std::vector<int> atomicNumbers;
        std::vector<double> isotopeMasses;
        std::vector<TrajectoryFrame3D> traj;
        double latestScfEnergy = 0.0;
        bool hasScf = false;
        int charge = 0;
        int mult = 1;
        std::vector<double> mulliken;
        Vec3d dipole{};
        bool hasDip = false;
        std::vector<NormalMode3D> modes;
        std::vector<ElectronicTransition3D> transitions;
        std::map<int, double> pendingRotVelCgs;
        std::map<int, double> pendingRotLenCgs;

        std::vector<RawIrcGeom> ircPointGeoms;
        std::vector<Vec3d> initialTsPositions;
        double tsEnergy = 0.0;
        bool hasTsEnergy = false;
        bool sawIrcKeyword = false;
        int ircPath1Sign = +1;

        int lastIrcPtSeen = -1;
        std::vector<TrajectoryFrame3D> scanOptimizedFrames;
        std::vector<double> summaryScanEnergies;
        std::vector<double> summaryScanCoords;
        std::string summaryScanCoordName;
        std::string explicitScannedCoordName;
        std::vector<ReactionPathPoint3D> summaryIrcPoints;
    };

    GaussianJobRecord cur;
    std::vector<GaussianJobRecord> completedJobs;

    auto finalizeAndCommitJob = [&]() {
        if (cur.traj.empty() || cur.atomicNumbers.empty() ||
            cur.traj.back().positions.size() != cur.atomicNumbers.size()) {
            cur = GaussianJobRecord{};
            return;
        }
        // Join buffered ECD rotatory strengths strictly within this job step!
        for (auto& ex : cur.transitions) {
            if (!ex.hasRotatoryVelocity && cur.pendingRotVelCgs.count(ex.stateNumber)) {
                ex.rotatoryStrengthVelocityCgs = cur.pendingRotVelCgs[ex.stateNumber];
                ex.hasRotatoryVelocity = true;
            }
            if (!ex.hasRotatoryLength && cur.pendingRotLenCgs.count(ex.stateNumber)) {
                ex.rotatoryStrengthLengthCgs = cur.pendingRotLenCgs[ex.stateNumber];
                ex.hasRotatoryLength = true;
            }
        }
        // Deduplicate if Freq=HPModes + normal 3-col block both printed in the same job step
        if (cur.atomicNumbers.size() >= 2) {
            size_t maxExpected = 3 * cur.atomicNumbers.size() - 5;
            if (cur.modes.size() >= 2 * (3 * cur.atomicNumbers.size() - 6) && cur.modes.size() > maxExpected) {
                cur.modes.resize(cur.modes.size() / 2);
            }
        }
        completedJobs.push_back(std::move(cur));
        cur = GaussianJobRecord{};
    };

    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string& L = lines[i];

        // Segment multi-step Link1 compound jobs atomically on EVERY recognized job boundary (even when a preceding
        // step printed no orientation table!) so NO state/charge/mass/dipole/transition ever leaks across jobs!
        if (L.find("Entering Link 1") != std::string::npos ||
            L.find("Proceeding to internal job step") != std::string::npos) {
            finalizeAndCommitJob();
        }

        // Detect IRC direction from route line if present
        if (L.find("#") != std::string::npos && toUpperAscii(L).find("IRC") != std::string::npos) {
            cur.sawIrcKeyword = true;
            std::string up = toUpperAscii(L);
            if (up.find("REVERSE") != std::string::npos && up.find("FORWARD") == std::string::npos) {
                cur.ircPath1Sign = -1;
            }
        }

        if (L.find("Charge =") != std::string::npos && L.find("Multiplicity =") != std::string::npos) {
            auto toks = splitTokens(L);
            for (size_t t = 0; t + 2 < toks.size(); ++t) {
                if (toks[t] == "Charge" && toks[t + 1] == "=") parseIntSafe(toks[t + 2], cur.charge);
                if (toks[t] == "Multiplicity" && toks[t + 1] == "=") {
                    int mv = 1;
                    if (parseIntSafe(toks[t + 2], mv)) cur.mult = std::max(1, mv);
                }
            }
        }

        // Parse explicit atomic masses from `Atom  1 has atomic number  1 and mass   2.01410`
        if (L.find("has atomic number") != std::string::npos && L.find("and mass") != std::string::npos) {
            auto toks = splitTokens(L);
            int atom1 = 0;
            double mVal = 0.0;
            if (toks.size() >= 9 && toks[0] == "Atom" && parseIntSafe(toks[1], atom1) &&
                parseDoubleSafe(toks.back(), mVal) && atom1 >= 1) {
                if (cur.isotopeMasses.size() < size_t(atom1)) cur.isotopeMasses.resize(size_t(atom1), 0.0);
                cur.isotopeMasses[size_t(atom1 - 1)] = mVal;
            }
        }

        if (L.find("SCF Done:") != std::string::npos) {
            auto eqPos = L.find('=');
            if (eqPos != std::string::npos) {
                auto toks = splitTokens(L.substr(eqPos + 1));
                double eVal = 0.0;
                if (!toks.empty() && parseDoubleSafe(toks[0], eVal)) {
                    cur.latestScfEnergy = eVal;
                    cur.hasScf = true;
                    if (!cur.traj.empty()) {
                        cur.traj.back().energyHartree = eVal;
                        cur.traj.back().hasEnergy = true;
                        if (cur.traj.size() >= 2 && cur.traj[cur.traj.size() - 2].hasEnergy) {
                            cur.traj.back().energyChangeHartree =
                                eVal - cur.traj[cur.traj.size() - 2].energyHartree;
                            cur.traj.back().hasEnergyChange = true;
                        }
                    }
                }
            }
        }

        // Cartesian Forces:  Max     0.012345678 RMS     0.004567890
        if (L.find("Cartesian Forces:") != std::string::npos && !cur.traj.empty()) {
            auto toks = splitTokens(L);
            for (size_t t = 0; t + 1 < toks.size(); ++t) {
                if (toks[t] == "Max") parseDoubleSafe(toks[t + 1], cur.traj.back().cartesianMaxForceEhBohr);
                else if (toks[t] == "RMS") {
                    if (parseDoubleSafe(toks[t + 1], cur.traj.back().cartesianRmsForceEhBohr)) {
                        cur.traj.back().hasCartesianForces = true;
                    }
                }
            }
        }

        // Berny Opt 4-criterion convergence table
        if (L.find("Item") != std::string::npos && L.find("Value") != std::string::npos &&
            L.find("Threshold") != std::string::npos && L.find("Converged?") != std::string::npos &&
            !cur.traj.empty()) {
            auto& fr = cur.traj.back();
            for (size_t k = i + 1; k < std::min(lines.size(), i + 7); ++k) {
                auto toks = splitTokens(lines[k]);
                if (toks.size() < 5) continue;
                double val = 0.0, thr = 0.0;
                if (toks[0] == "Maximum" && toks[1] == "Force" &&
                    parseDoubleSafe(toks[2], val) && parseDoubleSafe(toks[3], thr)) {
                    fr.maxForceAu = val; fr.maxForceThreshold = thr; fr.hasMaxForce = true;
                } else if (toks[0] == "RMS" && toks[1] == "Force" &&
                           parseDoubleSafe(toks[2], val) && parseDoubleSafe(toks[3], thr)) {
                    fr.rmsForceAu = val; fr.rmsForceThreshold = thr; fr.hasRmsForce = true;
                } else if (toks[0] == "Maximum" && toks[1] == "Displacement" &&
                           parseDoubleSafe(toks[2], val) && parseDoubleSafe(toks[3], thr)) {
                    fr.maxDisplacementAu = val; fr.maxDispThreshold = thr; fr.hasMaxDisplacement = true;
                } else if (toks[0] == "RMS" && toks[1] == "Displacement" &&
                           parseDoubleSafe(toks[2], val) && parseDoubleSafe(toks[3], thr)) {
                    fr.rmsDisplacementAu = val; fr.rmsDispThreshold = thr; fr.hasRmsDisplacement = true;
                }
            }
        }

        // Relaxed Scan stationary point marker (`!   Optimized Parameters   !`)
        if (L.find("!   Optimized Parameters   !") != std::string::npos && !cur.traj.empty()) {
            TrajectoryFrame3D optSnap = cur.traj.back();
            if (!optSnap.hasEnergy && cur.hasScf) {
                optSnap.energyHartree = cur.latestScfEnergy;
                optSnap.hasEnergy = true;
            }
            cur.scanOptimizedFrames.push_back(std::move(optSnap));
        }

        // Detect explicit scanned coordinate name from ModRedundant Initial Parameters (`! D9  D(7,1,2,11)  0.0  Scan !`)
        if (L.find('!') != std::string::npos && L.find("Scan") != std::string::npos) {
            auto toks = splitTokens(L);
            if (toks.size() >= 5 && toks.front() == "!" && toks.back() == "!") {
                for (size_t ti = 2; ti + 1 < toks.size(); ++ti) {
                    if (toks[ti] == "Scan") {
                        cur.explicitScannedCoordName = toks[1];
                        break;
                    }
                }
            }
        }

        // Gaussian IRC point completion marker
        if (L.find("Point Number:") != std::string::npos && L.find("Path Number:") != std::string::npos &&
            !cur.traj.empty()) {
            cur.sawIrcKeyword = true;
            auto toks = splitTokens(L);
            int ptN = 0, pathN = 1;
            for (size_t t = 0; t + 2 < toks.size(); ++t) {
                if (toks[t] == "Point" && toks[t + 1] == "Number:") parseIntSafe(toks[t + 2], ptN);
                if (toks[t] == "Path" && toks[t + 1] == "Number:") parseIntSafe(toks[t + 2], pathN);
            }
            cur.lastIrcPtSeen = ptN;
            if (ptN == 0) {
                cur.initialTsPositions = cur.traj.back().positions;
                if (cur.traj.back().hasEnergy) {
                    cur.tsEnergy = cur.traj.back().energyHartree;
                    cur.hasTsEnergy = true;
                } else if (cur.hasScf) {
                    cur.tsEnergy = cur.latestScfEnergy;
                    cur.hasTsEnergy = true;
                }
            } else {
                if (!cur.hasTsEnergy && cur.traj.front().hasEnergy) {
                    cur.tsEnergy = cur.traj.front().energyHartree;
                    cur.hasTsEnergy = true;
                }
                RawIrcGeom rg;
                rg.pointNum = ptN;
                rg.pathNum = pathN;
                rg.positions = cur.traj.back().positions;
                rg.energy = cur.traj.back().hasEnergy ? cur.traj.back().energyHartree : cur.latestScfEnergy;
                rg.hasEnergy = cur.traj.back().hasEnergy || cur.hasScf;
                cur.ircPointGeoms.push_back(std::move(rg));
            }
        }
        // HPC IRC corrector-converged `CURRENT STRUCTURE` -> `Cartesian Coordinates (Ang):` 5-column table
        if (cur.sawIrcKeyword && L.find("Cartesian Coordinates (Ang):") != std::string::npos &&
            i + 5 < lines.size() && lines[i + 4].find("-----") != std::string::npos) {
            size_t k = i + 5;
            std::vector<Vec3d> corrPos;
            while (k < lines.size() && lines[k].find("-----") == std::string::npos) {
                auto toks = splitTokens(lines[k]);
                int zDummy = 0;
                double x = 0.0, y = 0.0, zc = 0.0;
                if (toks.size() == 5 && parseIntSafe(toks[1], zDummy) &&
                    parseDoubleSafe(toks[2], x) && parseDoubleSafe(toks[3], y) && parseDoubleSafe(toks[4], zc)) {
                    corrPos.push_back({x, y, zc});
                } else if (toks.size() >= 6 && parseIntSafe(toks[1], zDummy) &&
                           parseDoubleSafe(toks[3], x) && parseDoubleSafe(toks[4], y) && parseDoubleSafe(toks[5], zc)) {
                    corrPos.push_back({x, y, zc});
                }
                ++k;
            }
            if (!corrPos.empty() && corrPos.size() == cur.atomicNumbers.size()) {
                if (cur.lastIrcPtSeen == 0) {
                    cur.initialTsPositions = std::move(corrPos);
                } else if (!cur.ircPointGeoms.empty()) {
                    cur.ircPointGeoms.back().positions = std::move(corrPos);
                }
            }
            i = k;
            continue;
        }

        if (L.find("NET REACTION COORDINATE UP TO THIS POINT =") != std::string::npos && !cur.ircPointGeoms.empty()) {
            auto eq = L.find('=');
            double rc = 0.0;
            if (eq != std::string::npos && parseDoubleSafe(L.substr(eq + 1), rc)) {
                cur.ircPointGeoms.back().rxCoord = rc;
                cur.ircPointGeoms.back().hasRxCoord = true;
            }
        }

        // Gaussian `Energies reported relative to the TS energy of   -93.347393`
        if (L.find("Energies reported relative to the TS energy of") != std::string::npos) {
            auto toks = splitTokens(L);
            double tsRef = 0.0;
            if (!toks.empty() && parseDoubleSafe(toks.back(), tsRef)) {
                cur.tsEnergy = tsRef;
                cur.hasTsEnergy = true;
            }
        }

        // Gaussian `Summary of reaction path following` table
        if (L.find("Summary of reaction path following") != std::string::npos) {
            cur.sawIrcKeyword = true;
            cur.summaryIrcPoints.clear();
            size_t k = i + 1;
            while (k < lines.size() && lines[k].find("Energy") == std::string::npos) ++k;
            if (k < lines.size()) ++k; // skip header `Energy   RxCoord ...`
            while (k < lines.size()) {
                std::string tr = trimLine(lines[k]);
                if (tr.empty() || tr.rfind("---", 0) == 0) {
                    if (!cur.summaryIrcPoints.empty() && tr.rfind("---", 0) == 0) break;
                    ++k;
                    continue;
                }
                auto toks = splitTokens(tr);
                int idxVal = 0;
                double eRelOrAbs = 0.0, rx = 0.0;
                if (toks.size() >= 3 && parseIntSafe(toks[0], idxVal) &&
                    parseDoubleSafe(toks[1], eRelOrAbs) && parseDoubleSafe(toks[2], rx)) {
                    ReactionPathPoint3D pt;
                    pt.pointIndex = idxVal;
                    pt.reactionCoord = rx;
                    pt.energyHartree = eRelOrAbs;
                    pt.hasEnergy = true;
                    pt.isTransitionState = (std::abs(rx) < 1e-6);
                    cur.summaryIrcPoints.push_back(std::move(pt));
                    ++k;
                } else {
                    break;
                }
            }
        }

        // Gaussian `Summary of Optimized Potential Surface Scan`
        if (L.find("Summary of Optimized Potential Surface Scan") != std::string::npos) {
            cur.summaryScanEnergies.clear();
            cur.summaryScanCoords.clear();
            if (!cur.explicitScannedCoordName.empty()) {
                cur.summaryScanCoordName = cur.explicitScannedCoordName;
            }
            auto unpackPackedMinus = [](const std::string& rawStr) {
                std::string spaced;
                spaced.reserve(rawStr.size() + 8);
                for (size_t ci = 0; ci < rawStr.size(); ++ci) {
                    if (rawStr[ci] == '-' && ci > 0 && std::isdigit(static_cast<unsigned char>(rawStr[ci - 1]))) {
                        spaced.push_back(' ');
                    }
                    spaced.push_back(rawStr[ci]);
                }
                return spaced;
            };
            size_t k = i + 1;
            while (k < lines.size() && lines[k].find("-----") == std::string::npos) {
                std::string tr = trimLine(lines[k]);
                if (tr.rfind("Eigenvalues --", 0) == 0) {
                    std::string spaced = unpackPackedMinus(tr.substr(14));
                    size_t blockCount = 0;
                    for (const auto& t : splitTokens(spaced)) {
                        double ev = 0.0;
                        if (parseDoubleSafe(t, ev)) {
                            cur.summaryScanEnergies.push_back(ev);
                            ++blockCount;
                        }
                    }
                    // Scan all coordinate rows in this 5-column block to match the actual `Scan` coordinate (e.g. D9, R5, D8, R125)!
                    for (size_t m = k + 1; m < lines.size(); ++m) {
                        std::string mtr = trimLine(lines[m]);
                        if (mtr.empty() || mtr.rfind("Eigenvalues --", 0) == 0 || lines[m].find("-----") != std::string::npos) {
                            break;
                        }
                        auto cToks = splitTokens(unpackPackedMinus(mtr));
                        if (cToks.size() >= 1 + blockCount) {
                            double firstNum = 0.0;
                            if (!parseDoubleSafe(cToks[1], firstNum)) continue; // header row `1  2  3  4  5` has no symbol prefix
                            if (cur.summaryScanCoordName.empty()) {
                                cur.summaryScanCoordName = cToks[0];
                            }
                            if (cToks[0] == cur.summaryScanCoordName) {
                                for (size_t bi = 0; bi < blockCount; ++bi) {
                                    double cv = 0.0;
                                    if (parseDoubleSafe(cToks[1 + bi], cv)) cur.summaryScanCoords.push_back(cv);
                                }
                                break;
                            }
                        }
                    }
                }
                ++k;
            }
        }

        // Gaussian Rigid PES Scan (`Summary of the potential surface scan:` or `..., energies are +1054 a.u.:`)
        if (L.find("Summary of the potential surface scan") != std::string::npos && i + 3 < lines.size()) {
            cur.summaryScanEnergies.clear();
            cur.summaryScanCoords.clear();
            double addedHeaderOffset = 0.0;
            auto arePos = L.find("energies are");
            if (arePos != std::string::npos) {
                auto offToks = splitTokens(L.substr(arePos + 12));
                if (!offToks.empty()) {
                    std::string numStr = offToks[0];
                    while (!numStr.empty() && (numStr.back() == ':' || numStr.back() == ',')) numStr.pop_back();
                    parseDoubleSafe(numStr, addedHeaderOffset);
                }
            }
            auto hdrToks = splitTokens(lines[i + 1]);
            if (hdrToks.size() >= 3) {
                cur.summaryScanCoordName = hdrToks[1];
            }
            size_t k = i + 2;
            while (k < lines.size() && trimLine(lines[k]).rfind("---", 0) == 0) ++k;
            while (k < lines.size()) {
                std::string tr = trimLine(lines[k]);
                if (tr.empty() || tr.rfind("---", 0) == 0) break;
                auto toks = splitTokens(tr);
                int ptNo = 0;
                double cv = 0.0, ev = 0.0;
                if (toks.size() >= 3 && parseIntSafe(toks[0], ptNo) &&
                    parseDoubleSafe(toks[1], cv) && parseDoubleSafe(toks.back(), ev)) {
                    cur.summaryScanCoords.push_back(cv);
                    cur.summaryScanEnergies.push_back(ev - addedHeaderOffset);
                    ++k;
                } else {
                    break;
                }
            }
        }

        // Standard orientation: or Input orientation: table
        if (L.find("Standard orientation:") != std::string::npos ||
            L.find("Input orientation:") != std::string::npos ||
            L.find("Z-Matrix orientation:") != std::string::npos) {
            if (i + 5 < lines.size() && lines[i + 4].find("-----") != std::string::npos) {
                size_t k = i + 5;
                std::vector<int> zVec;
                std::vector<Vec3d> pVec;
                while (k < lines.size() && lines[k].find("-----") == std::string::npos) {
                    auto toks = splitTokens(lines[k]);
                    if (toks.size() >= 6) {
                        int z = 0;
                        double x = 0, y = 0, zc = 0;
                        if (parseIntSafe(toks[1], z) && z >= -1 &&
                            parseDoubleSafe(toks[3], x) && parseDoubleSafe(toks[4], y) && parseDoubleSafe(toks[5], zc)) {
                            zVec.push_back(z);
                            pVec.push_back({x, y, zc});
                        }
                    }
                    ++k;
                }
                if (!zVec.empty()) {
                    const bool isStd = (L.find("Standard orientation:") != std::string::npos);
                    // Prefer Standard orientation if it immediately follows Input orientation at the exact same step
                    bool replacePrevInput = (!cur.traj.empty() && isStd &&
                                             !cur.traj.back().hasEnergy &&
                                             !cur.traj.back().hasMaxForce &&
                                             zVec.size() == cur.atomicNumbers.size());
                    cur.atomicNumbers = std::move(zVec);
                    if (cur.initialTsPositions.empty()) cur.initialTsPositions = pVec;
                    if (replacePrevInput) {
                        cur.traj.back().positions = std::move(pVec);
                    } else {
                        TrajectoryFrame3D fr;
                        fr.stepNumber = int(cur.traj.size()) + 1;
                        fr.positions = std::move(pVec);
                        cur.traj.push_back(std::move(fr));
                    }
                }
                i = k;
                continue;
            }
        }

        // Mulliken charges: / Mulliken atomic charges:
        if (L.find("Mulliken charges:") != std::string::npos || L.find("Mulliken atomic charges:") != std::string::npos) {
            size_t k = i + 2;
            std::vector<double> qs;
            while (k < lines.size()) {
                auto toks = splitTokens(lines[k]);
                if (toks.size() < 3 || toks[0] == "Sum") break;
                int idxDummy = 0;
                double qv = 0.0;
                if (parseIntSafe(toks[0], idxDummy) && parseDoubleSafe(toks[2], qv)) {
                    qs.push_back(qv);
                    ++k;
                } else {
                    break;
                }
            }
            if (!qs.empty() && qs.size() == cur.atomicNumbers.size()) cur.mulliken = std::move(qs);
        }

        // Dipole moment (field-independent basis, Debye):
        if (L.find("Dipole moment (") != std::string::npos && i + 1 < lines.size()) {
            auto toks = splitTokens(lines[i + 1]);
            double dx = 0, dy = 0, dz = 0;
            for (size_t t = 0; t + 1 < toks.size(); ++t) {
                if (toks[t] == "X=") parseDoubleSafe(toks[t + 1], dx);
                else if (toks[t] == "Y=") parseDoubleSafe(toks[t + 1], dy);
                else if (toks[t] == "Z=") parseDoubleSafe(toks[t + 1], dz);
            }
            cur.dipole = {dx, dy, dz};
            cur.hasDip = true;
        }

        // Gaussian TD-DFT / CIS Excited States (`Excited State   1:   Singlet-A   4.1234 eV  300.68 nm  f=0.1234`)
        if (L.find("Excited State") != std::string::npos && L.find("eV") != std::string::npos &&
            L.find("nm") != std::string::npos && L.find("f=") != std::string::npos) {
            auto colon = L.find(':');
            if (colon != std::string::npos) {
                auto headT = splitTokens(L.substr(0, colon));
                int stNum = 0;
                if (!headT.empty() && parseIntSafe(headT.back(), stNum) && stNum >= 1) {
                    auto bodyT = splitTokens(L.substr(colon + 1));
                    if (bodyT.size() >= 5) {
                        ElectronicTransition3D tr;
                        tr.stateNumber = stNum;
                        tr.label = bodyT[0];
                        for (size_t bi = 1; bi < bodyT.size(); ++bi) {
                            if (bodyT[bi] == "eV" && bi >= 1) parseDoubleSafe(bodyT[bi - 1], tr.excitationEnergyEv);
                            else if (bodyT[bi] == "nm" && bi >= 1) parseDoubleSafe(bodyT[bi - 1], tr.wavelengthNm);
                            else if (bodyT[bi].rfind("f=", 0) == 0) parseDoubleSafe(bodyT[bi].substr(2), tr.oscillatorStrength);
                        }
                        tr.spinForbidden = (toUpperAscii(tr.label).rfind("TRIPLET", 0) == 0 && cur.mult == 1 && tr.oscillatorStrength == 0.0);
                        // Replace if re-printed at final TD geometry within the SAME job step, otherwise append
                        bool updated = false;
                        for (auto& ex : cur.transitions) {
                            if (ex.stateNumber == stNum) {
                                tr.rotatoryStrengthVelocityCgs = ex.rotatoryStrengthVelocityCgs;
                                tr.rotatoryStrengthLengthCgs = ex.rotatoryStrengthLengthCgs;
                                tr.hasRotatoryVelocity = ex.hasRotatoryVelocity;
                                tr.hasRotatoryLength = ex.hasRotatoryLength;
                                ex = std::move(tr);
                                updated = true;
                                break;
                            }
                        }
                        if (!updated) cur.transitions.push_back(std::move(tr));
                    }
                }
            }
        }

        // Gaussian ECD Rotatory Strengths (`R(velocity)` and `R(length)` in 10^-40 cgs)
        // Buffered per job step so rotatory tables printed BEFORE `Excited State k:` join cleanly without crossing Link1!
        if ((L.find("R(velocity)") != std::string::npos || L.find("R(length)") != std::string::npos) &&
            L.find("state") != std::string::npos) {
            const bool isVel = (L.find("R(velocity)") != std::string::npos);
            size_t k = i + 1;
            while (k < lines.size()) {
                auto toks = splitTokens(lines[k]);
                int stNum = 0;
                double rVal = 0.0;
                if (toks.size() >= 5 && parseIntSafe(toks[0], stNum) && stNum >= 1 && parseDoubleSafe(toks[4], rVal)) {
                    if (isVel) cur.pendingRotVelCgs[stNum] = rVal;
                    else       cur.pendingRotLenCgs[stNum] = rVal;
                    for (auto& ex : cur.transitions) {
                        if (ex.stateNumber == stNum) {
                            if (isVel) { ex.rotatoryStrengthVelocityCgs = rVal; ex.hasRotatoryVelocity = true; }
                            else { ex.rotatoryStrengthLengthCgs = rVal; ex.hasRotatoryLength = true; }
                            break;
                        }
                    }
                    ++k;
                } else {
                    break;
                }
            }
        }

        // Harmonic vibrational frequencies block: BOTH 3-col `Frequencies --` AND 5-col HPModes `Frequencies ---`!
        if ((L.find("Frequencies --") != std::string::npos || L.find("Frequencies ---") != std::string::npos) &&
            !cur.atomicNumbers.empty()) {
            const bool isHp3Dash = (L.find("Frequencies ---") != std::string::npos);
            auto posDash = L.find(isHp3Dash ? "---" : "--");
            auto fToks = splitTokens(L.substr(posDash + (isHp3Dash ? 3 : 2)));
            const size_t nCols = fToks.size();
            if (nCols >= 1 && nCols <= 6) {
                std::vector<NormalMode3D> blockModes(nCols);
                for (size_t c = 0; c < nCols; ++c) {
                    parseDoubleSafe(fToks[c], blockModes[c].frequencyCm1);
                    blockModes[c].displacements.assign(cur.atomicNumbers.size(), Vec3d{});
                }
                if (i >= 1) {
                    auto symToks = splitTokens(lines[i - 1]);
                    if (symToks.size() == nCols) {
                        for (size_t c = 0; c < nCols; ++c) blockModes[c].symmetry = symToks[c];
                    }
                }
                auto extractHeaderVals = [](const std::string& row) -> std::vector<double> {
                    std::vector<double> vals;
                    auto p3 = row.find("---");
                    auto p2 = (p3 != std::string::npos) ? (p3 + 3) : row.find("--");
                    if (p2 == std::string::npos) return vals;
                    if (p3 == std::string::npos) p2 += 2;
                    for (const auto& t : splitTokens(row.substr(p2))) {
                        double v = 0.0;
                        if (parseDoubleSafe(t, v)) vals.push_back(v);
                    }
                    return vals;
                };

                size_t k = i + 1;
                while (k < lines.size() &&
                       lines[k].find("Atom  AN") == std::string::npos &&
                       lines[k].find("Coord Atom Element") == std::string::npos &&
                       lines[k].find("Frequencies --") == std::string::npos) {
                    if (lines[k].find("Red. masses") != std::string::npos ||
                        lines[k].find("Reduced masses") != std::string::npos) {
                        auto v = extractHeaderVals(lines[k]);
                        for (size_t c = 0; c < std::min(nCols, v.size()); ++c) blockModes[c].reducedMassAmu = v[c];
                    } else if (lines[k].find("Frc consts") != std::string::npos ||
                               lines[k].find("Force constants") != std::string::npos) {
                        auto v = extractHeaderVals(lines[k]);
                        for (size_t c = 0; c < std::min(nCols, v.size()); ++c) blockModes[c].forceConstantMdyneAng = v[c];
                    } else if (lines[k].find("IR Inten") != std::string::npos ||
                               lines[k].find("IR Intensities") != std::string::npos) {
                        auto v = extractHeaderVals(lines[k]);
                        for (size_t c = 0; c < std::min(nCols, v.size()); ++c) {
                            blockModes[c].irIntensity = v[c];
                            blockModes[c].hasIrIntensity = true;
                        }
                    } else if (lines[k].find("Raman Activ") != std::string::npos) {
                        auto v = extractHeaderVals(lines[k]);
                        for (size_t c = 0; c < std::min(nCols, v.size()); ++c) {
                            blockModes[c].ramanActivity = v[c];
                            blockModes[c].hasRamanActivity = true;
                        }
                    }
                    ++k;
                }

                if (k < lines.size() && lines[k].find("Coord Atom Element") != std::string::npos) {
                    // 5-column HPModes format: 3 * N_atoms rows (`Coord  Atom  Element  v_m1  v_m2 ...`)
                    ++k;
                    const size_t nCoordRows = 3 * cur.atomicNumbers.size();
                    for (size_t r = 0; r < nCoordRows && k < lines.size(); ++r, ++k) {
                        auto dt = splitTokens(lines[k]);
                        int coord1 = 0, atom1 = 0;
                        if (dt.size() >= 3 + nCols && parseIntSafe(dt[0], coord1) && parseIntSafe(dt[1], atom1) &&
                            atom1 >= 1 && size_t(atom1) <= cur.atomicNumbers.size()) {
                            int comp = (coord1 - 1) % 3;
                            for (size_t c = 0; c < nCols; ++c) {
                                double val = 0.0;
                                parseDoubleSafe(dt[3 + c], val);
                                blockModes[c].displacements[size_t(atom1 - 1)][comp] = val;
                            }
                        } else {
                            break;
                        }
                    }
                    for (auto& bm : blockModes) cur.modes.push_back(std::move(bm));
                    i = k - 1;
                } else if (k < lines.size() && lines[k].find("Atom  AN") != std::string::npos) {
                    // Standard 3-column format: N_atoms rows (`Atom  AN  X1 Y1 Z1  X2 Y2 Z2 ...`)
                    ++k;
                    for (size_t a = 0; a < cur.atomicNumbers.size() && k < lines.size(); ++a, ++k) {
                        auto dt = splitTokens(lines[k]);
                        if (dt.size() >= 2 + 3 * nCols) {
                            for (size_t c = 0; c < nCols; ++c) {
                                double vx = 0, vy = 0, vz = 0;
                                parseDoubleSafe(dt[2 + 3 * c + 0], vx);
                                parseDoubleSafe(dt[2 + 3 * c + 1], vy);
                                parseDoubleSafe(dt[2 + 3 * c + 2], vz);
                                blockModes[c].displacements[a] = {vx, vy, vz};
                            }
                        } else {
                            break;
                        }
                    }
                    for (auto& bm : blockModes) cur.modes.push_back(std::move(bm));
                    i = k - 1;
                }
            }
        }
    }

    finalizeAndCommitJob();
    if (completedJobs.empty()) {
        if (outError) *outError = "Gaussian 输出文件中未找到有效的分子坐标块。";
        return false;
    }

    // Select the final valid job record atomically so charge, multiplicity, masses, dipole, Mulliken charges,
    // vibrations, and excited states are 100% consistent with the selected geometry!
    GaussianJobRecord& chosen = completedJobs.back();
    const TrajectoryFrame3D& finalFrame = chosen.traj.back();
    const std::vector<int>& finalZ = chosen.atomicNumbers;

    outDoc.netCharge = chosen.charge;
    outDoc.spinMultiplicity = chosen.mult;
    for (size_t i = 0; i < finalZ.size(); ++i) {
        int rawZ = finalZ[i];
        int ai = outDoc.addAtom(std::max(0, rawZ), finalFrame.positions[i]);
        if (rawZ == 0) {
            outDoc.atoms[size_t(ai)].isGhost = true; // Gaussian AN == 0 -> Bq ghost probe
        }
        if (rawZ > 0 && i < chosen.mulliken.size() && chosen.mulliken.size() == finalZ.size()) {
            outDoc.atoms[size_t(ai)].partialCharge = chosen.mulliken[i];
            outDoc.atoms[size_t(ai)].hasPartialCharge = true;
        }
        if (rawZ > 0 && i < chosen.isotopeMasses.size() && chosen.isotopeMasses[i] > 0.05) {
            assignMassOrIsotopeToAtom(outDoc.atoms[size_t(ai)], chosen.isotopeMasses[i], false);
        }
    }
    if (!chosen.mulliken.empty() && chosen.mulliken.size() == finalZ.size()) {
        outDoc.partialChargeScheme = "Mulliken";
    }
    if (chosen.hasScf || finalFrame.hasEnergy) {
        outDoc.energyHartree = finalFrame.hasEnergy ? finalFrame.energyHartree : chosen.latestScfEnergy;
        outDoc.hasEnergy = true;
        outDoc.energyMethodLabel = "Gaussian SCF";
    }
    if (chosen.hasDip) {
        outDoc.dipoleDebye = chosen.dipole;
        if (!outDoc.atoms.empty()) outDoc.dipoleFrameRefPos0 = outDoc.atoms[0].pos;
        outDoc.hasDipole = true;
    }

    const bool firstChosenFrameHasEnergy = !chosen.traj.empty() && chosen.traj.front().hasEnergy;
    const double firstChosenFrameEnergy = firstChosenFrameHasEnergy ? chosen.traj.front().energyHartree : 0.0;

    if (chosen.traj.size() > 1) {
        outDoc.trajectory = std::move(chosen.traj);
    } else if (completedJobs.size() >= 2) {
        // Only attach a preceding Link1 Opt trajectory if it belongs to the EXACT same molecule, electronic state
        // (charge & multiplicity), and converged endpoint geometry (RMSD <= 0.01 A)!
        for (int ji = int(completedJobs.size()) - 2; ji >= 0; --ji) {
            const auto& prev = completedJobs[size_t(ji)];
            if (prev.traj.size() > 1 && prev.atomicNumbers == finalZ &&
                prev.charge == chosen.charge && prev.mult == chosen.mult) {
                auto kab = solveProperKabschSO3(prev.traj.back().positions, finalFrame.positions);
                if (kab.valid && kab.rmsd <= 0.01) {
                    outDoc.trajectory = prev.traj;
                    break;
                }
            }
        }
    }
    outDoc.normalModes = std::move(chosen.modes);
    outDoc.electronicTransitions = std::move(chosen.transitions);

    // Populate Gaussian IRC or Relaxed PES Scan reactionPath strictly from `chosen`
    if (chosen.sawIrcKeyword && (!chosen.ircPointGeoms.empty() || !chosen.summaryIrcPoints.empty())) {
        outDoc.reactionPathKind = ReactionPathKind::IntrinsicReactionCoord;
        outDoc.reactionCoordUnitLabel = "amu¹/²·Bohr";
        const double tsE = chosen.hasTsEnergy ? chosen.tsEnergy : firstChosenFrameEnergy;
        const bool knownTsE = chosen.hasTsEnergy || firstChosenFrameHasEnergy;

        if (!chosen.ircPointGeoms.empty()) {
            std::vector<ReactionPathPoint3D> pts;
            ReactionPathPoint3D tsPt;
            tsPt.pointIndex = 0;
            tsPt.reactionCoord = 0.0;
            tsPt.energyHartree = tsE;
            tsPt.hasEnergy = knownTsE;
            tsPt.isTransitionState = true;
            tsPt.positions = chosen.initialTsPositions;
            pts.push_back(std::move(tsPt));

            for (auto& rg : chosen.ircPointGeoms) {
                int sign = (rg.pathNum == 1) ? chosen.ircPath1Sign : (-chosen.ircPath1Sign);
                ReactionPathPoint3D p;
                p.pointIndex = sign * rg.pointNum;
                p.reactionCoord = double(sign) * (rg.hasRxCoord ? rg.rxCoord : double(rg.pointNum));
                p.energyHartree = rg.energy;
                p.hasEnergy = rg.hasEnergy;
                p.positions = std::move(rg.positions);
                pts.push_back(std::move(p));
            }
            std::sort(pts.begin(), pts.end(), [](const ReactionPathPoint3D& a, const ReactionPathPoint3D& b) {
                return a.reactionCoord < b.reactionCoord;
            });
            // Join exact corrector-converged summary table energies when available
            if (!chosen.summaryIrcPoints.empty()) {
                bool needShift = false;
                for (const auto& sp : chosen.summaryIrcPoints) {
                    if (sp.isTransitionState && std::abs(sp.energyHartree) < 1e-5 && knownTsE && std::abs(tsE) > 0.5) {
                        needShift = true;
                        break;
                    }
                }
                for (auto& pt : pts) {
                    for (const auto& sp : chosen.summaryIrcPoints) {
                        if (std::abs(pt.reactionCoord - sp.reactionCoord) < 1.5e-3 && sp.hasEnergy) {
                            pt.energyHartree = needShift ? (tsE + sp.energyHartree) : sp.energyHartree;
                            pt.hasEnergy = true;
                            break;
                        }
                    }
                }
            }
            for (size_t pi = 0; pi < pts.size(); ++pi) pts[pi].pointIndex = int(pi) + 1;
            outDoc.reactionPath = std::move(pts);
        } else {
            bool needShift = false;
            for (const auto& sp : chosen.summaryIrcPoints) {
                if (sp.isTransitionState && std::abs(sp.energyHartree) < 1e-5 && knownTsE && std::abs(tsE) > 0.5) {
                    needShift = true;
                    break;
                }
            }
            if (needShift) {
                for (auto& sp : chosen.summaryIrcPoints) sp.energyHartree += tsE;
            }
            std::sort(chosen.summaryIrcPoints.begin(), chosen.summaryIrcPoints.end(),
                      [](const ReactionPathPoint3D& a, const ReactionPathPoint3D& b) {
                          return a.reactionCoord < b.reactionCoord;
                      });
            outDoc.reactionPath = std::move(chosen.summaryIrcPoints);
        }
    } else if (!chosen.summaryScanEnergies.empty() || chosen.scanOptimizedFrames.size() > 1) {
        outDoc.reactionPathKind = ReactionPathKind::RelaxedPesScan;
        outDoc.reactionCoordUnitLabel = chosen.summaryScanCoordName.empty() ? "Scan Step" : chosen.summaryScanCoordName;
        const size_t nPts = std::max(chosen.summaryScanEnergies.size(), chosen.scanOptimizedFrames.size());
        double eOffset = 0.0;
        bool hasEOffset = false;
        for (size_t k = 0; k < std::min(chosen.scanOptimizedFrames.size(), chosen.summaryScanEnergies.size()); ++k) {
            if (chosen.scanOptimizedFrames[k].hasEnergy && std::abs(chosen.summaryScanEnergies[k]) < 2.0 &&
                std::abs(chosen.scanOptimizedFrames[k].energyHartree) > 2.0) {
                eOffset = std::round(chosen.scanOptimizedFrames[k].energyHartree - chosen.summaryScanEnergies[k]);
                hasEOffset = true;
                break;
            }
        }
        if (!hasEOffset && chosen.hasScf && !chosen.summaryScanEnergies.empty() &&
            std::abs(chosen.summaryScanEnergies.back()) < 2.0 && std::abs(chosen.latestScfEnergy) > 2.0) {
            eOffset = std::round(chosen.latestScfEnergy - chosen.summaryScanEnergies.back());
            hasEOffset = true;
        }
        const auto& scanFallbackTraj = !outDoc.trajectory.empty() ? outDoc.trajectory : chosen.traj;
        for (size_t pi = 0; pi < nPts; ++pi) {
            ReactionPathPoint3D rp;
            rp.pointIndex = int(pi) + 1;
            rp.reactionCoord = (pi < chosen.summaryScanCoords.size()) ? chosen.summaryScanCoords[pi] : double(pi + 1);
            if (pi < chosen.scanOptimizedFrames.size()) {
                rp.positions = chosen.scanOptimizedFrames[pi].positions;
                if (chosen.scanOptimizedFrames[pi].hasEnergy) {
                    rp.energyHartree = chosen.scanOptimizedFrames[pi].energyHartree;
                    rp.hasEnergy = true;
                }
            } else if (chosen.scanOptimizedFrames.empty() && pi < scanFallbackTraj.size() &&
                       scanFallbackTraj.size() >= nPts) {
                // Rigid PES scan (`# scan`): 1-to-1 geometry correspondence with orientation trajectory
                rp.positions = scanFallbackTraj[pi].positions;
            }
            if (!rp.hasEnergy && pi < chosen.summaryScanEnergies.size()) {
                double ev = chosen.summaryScanEnergies[pi];
                if (hasEOffset && std::abs(ev) < 2.0) ev += eOffset;
                rp.energyHartree = ev;
                rp.hasEnergy = true;
            }
            outDoc.reactionPath.push_back(std::move(rp));
        }
    }

    outDoc.perceiveBondsFromDistances(1.24);
    return true;
}

bool QmIo::parseOrcaOutputText(const std::string& text, Mol3DDocument& outDoc, std::string* outError) {
    std::istringstream iss(text);
    std::vector<std::string> lines;
    std::string ln;
    while (std::getline(iss, ln)) {
        if (!ln.empty() && ln.back() == '\r') ln.pop_back();
        lines.push_back(ln);
    }

    outDoc.clear();
    outDoc.title = "ORCA Output";

    std::vector<int> lastZ;
    std::vector<TrajectoryFrame3D> traj;
    double latestEnergy = 0.0;
    bool hasE = false;
    int charge = 0, mult = 1;
    std::vector<double> mullikenQ;
    Vec3d dipole{};
    bool hasDip = false;
    std::vector<double> vibFreqs;
    std::vector<double> vibIr;
    std::vector<bool> vibHasIr;
    std::vector<double> vibRaman;
    std::vector<bool> vibHasRaman;
    std::vector<std::vector<Vec3d>> vibDisp;

    std::vector<ElectronicTransition3D> transitions;
    bool hadElectricAbsorptionTable = false;
    std::vector<ReactionPathPoint3D> ircSummaryPoints;
    std::vector<ReactionPathPoint3D> scanSummaryPoints;
    std::vector<std::vector<Vec3d>> stationaryGeoms;

    auto resetOrcaJobLocalState = [&]() {
        lastZ.clear();
        traj.clear();
        latestEnergy = 0.0;
        hasE = false;
        charge = 0;
        mult = 1;
        mullikenQ.clear();
        dipole = {};
        hasDip = false;
        vibFreqs.clear();
        vibIr.clear();
        vibHasIr.clear();
        vibRaman.clear();
        vibHasRaman.clear();
        vibDisp.clear();
        transitions.clear();
        hadElectricAbsorptionTable = false;
        ircSummaryPoints.clear();
        scanSummaryPoints.clear();
        stationaryGeoms.clear();
    };

    auto isPureModeColumnHeader = [](const std::vector<std::string>& toks, size_t maxModes, std::vector<int>& outCols) {
        outCols.clear();
        if (toks.empty()) return false;
        for (const auto& t : toks) {
            int mv = -1;
            if (!parseIntSafe(t, mv) || mv < 0 || size_t(mv) >= maxModes) return false;
            outCols.push_back(mv);
        }
        return !outCols.empty();
    };

    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string& L = lines[i];

        if (!traj.empty() &&
            (L.find("$new_job") != std::string::npos || L.find("$NEW_JOB") != std::string::npos ||
             L.find("COMPOUND JOB") != std::string::npos)) {
            resetOrcaJobLocalState();
            continue;
        }

        if (L.find("Total Charge           Charge") != std::string::npos) {
            auto posDots = L.rfind("....");
            if (posDots != std::string::npos) parseIntSafe(trimLine(L.substr(posDots + 4)), charge);
        } else if (L.find("Multiplicity           Mult") != std::string::npos) {
            auto posDots = L.rfind("....");
            int mv = 1;
            if (posDots != std::string::npos && parseIntSafe(trimLine(L.substr(posDots + 4)), mv)) {
                mult = std::max(1, mv);
            }
        } else if (L.find("FINAL SINGLE POINT ENERGY") != std::string::npos) {
            auto toks = splitTokens(L);
            double ev = 0.0;
            if (!toks.empty() && parseDoubleSafe(toks.back(), ev)) {
                latestEnergy = ev;
                hasE = true;
                if (!traj.empty()) {
                    traj.back().energyHartree = ev;
                    traj.back().hasEnergy = true;
                    if (traj.size() >= 2 && traj[traj.size() - 2].hasEnergy && !traj.back().hasEnergyChange) {
                        traj.back().energyChangeHartree = ev - traj[traj.size() - 2].energyHartree;
                        traj.back().hasEnergyChange = true;
                    }
                }
            }
        } else if (L.find("THE OPTIMIZATION HAS CONVERGED") != std::string::npos && !traj.empty()) {
            stationaryGeoms.push_back(traj.back().positions);
        } else if (L.find("Geometry convergence") != std::string::npos && !traj.empty()) {
            // ORCA Opt 5-metric convergence table (`Energy change`, `RMS gradient`, `MAX gradient`, `RMS step`, `MAX step`)
            auto& fr = traj.back();
            for (size_t k = i + 1; k < std::min(lines.size(), i + 10); ++k) {
                auto toks = splitTokens(lines[k]);
                if (toks.size() < 4) continue;
                double val = 0.0, thr = 0.0;
                if (toks[0] == "Energy" && toks[1] == "change" &&
                    parseDoubleSafe(toks[2], val) && parseDoubleSafe(toks[3], thr)) {
                    fr.energyChangeHartree = val; fr.energyChangeThreshold = thr; fr.hasEnergyChange = true;
                } else if (toks[0] == "RMS" && toks[1] == "gradient" &&
                           parseDoubleSafe(toks[2], val) && parseDoubleSafe(toks[3], thr)) {
                    fr.rmsForceAu = val; fr.rmsForceThreshold = thr; fr.hasRmsForce = true;
                } else if (toks[0] == "MAX" && toks[1] == "gradient" &&
                           parseDoubleSafe(toks[2], val) && parseDoubleSafe(toks[3], thr)) {
                    fr.maxForceAu = val; fr.maxForceThreshold = thr; fr.hasMaxForce = true;
                } else if (toks[0] == "RMS" && toks[1] == "step" &&
                           parseDoubleSafe(toks[2], val) && parseDoubleSafe(toks[3], thr)) {
                    fr.rmsDisplacementAu = val; fr.rmsDispThreshold = thr; fr.hasRmsDisplacement = true;
                } else if (toks[0] == "MAX" && toks[1] == "step" &&
                           parseDoubleSafe(toks[2], val) && parseDoubleSafe(toks[3], thr)) {
                    fr.maxDisplacementAu = val; fr.maxDispThreshold = thr; fr.hasMaxDisplacement = true;
                }
            }
        } else if (L.find("CARTESIAN COORDINATES (ANGSTROEM)") != std::string::npos && i + 2 < lines.size()) {
            size_t k = i + 2;
            std::vector<int> zVec;
            std::vector<Vec3d> pVec;
            while (k < lines.size()) {
                std::string tr = trimLine(lines[k]);
                if (tr.empty() || tr[0] == '-') break;
                auto toks = splitTokens(tr);
                if (toks.size() >= 4) {
                    int z = 0, iso = 0, frag = 1;
                    double x = 0, y = 0, zc = 0;
                    if (parseAtomTokenSpec(toks[0], z, iso, frag) &&
                        parseDoubleSafe(toks[1], x) && parseDoubleSafe(toks[2], y) && parseDoubleSafe(toks[3], zc)) {
                        zVec.push_back(z);
                        pVec.push_back({x, y, zc});
                    }
                }
                ++k;
            }
            if (!zVec.empty()) {
                lastZ = std::move(zVec);
                // Avoid duplicate consecutive identical frames printed right after `FINAL ENERGY EVALUATION AT THE STATIONARY POINT`
                bool duplicateSameStep = (!traj.empty() && traj.back().positions.size() == pVec.size() &&
                                          !traj.back().hasMaxForce);
                if (duplicateSameStep) {
                    double maxDiff = 0.0;
                    for (size_t a = 0; a < pVec.size(); ++a) {
                        maxDiff = std::max(maxDiff, (traj.back().positions[a] - pVec[a]).norm());
                    }
                    if (maxDiff > 1e-6) duplicateSameStep = false;
                }
                if (!duplicateSameStep) {
                    TrajectoryFrame3D fr;
                    fr.stepNumber = int(traj.size()) + 1;
                    fr.positions = std::move(pVec);
                    fr.energyHartree = latestEnergy;
                    fr.hasEnergy = hasE;
                    traj.push_back(std::move(fr));
                }
            }
            i = k;
        } else if (L.find("MULLIKEN ATOMIC CHARGES") != std::string::npos && i + 2 < lines.size()) {
            size_t k = i + 2;
            std::vector<double> qs;
            while (k < lines.size()) {
                std::string tr = trimLine(lines[k]);
                if (tr.empty() || tr.rfind("Sum of", 0) == 0) break;
                auto colon = tr.find(':');
                if (colon == std::string::npos) break;
                auto toks = splitTokens(tr.substr(colon + 1));
                double qv = 0.0;
                if (!toks.empty() && parseDoubleSafe(toks[0], qv)) qs.push_back(qv);
                ++k;
            }
            if (!qs.empty() && qs.size() == lastZ.size()) mullikenQ = std::move(qs);
        } else if (L.find("Total Dipole Moment") != std::string::npos && L.find(':') != std::string::npos) {
            auto toks = splitTokens(L.substr(L.find(':') + 1));
            double dx = 0, dy = 0, dz = 0;
            if (toks.size() >= 3 && parseDoubleSafe(toks[0], dx) && parseDoubleSafe(toks[1], dy) && parseDoubleSafe(toks[2], dz)) {
                // ORCA prints Total Dipole Moment in a.u. (1 a.u. = 2.541746473 Debye)
                dipole = Vec3d{dx, dy, dz} * 2.541746473;
                hasDip = true;
            }
        } else if (L.find("IRC PATH SUMMARY") != std::string::npos) {
            // ORCA `IRC PATH SUMMARY` (`Step   E(Eh)   dE(kcal/mol)  max(|G|)   RMS(G)` with optional `<= TS`)
            ircSummaryPoints.clear();
            size_t k = i + 1;
            while (k < lines.size() && lines[k].find("E(Eh)") == std::string::npos) ++k;
            if (k < lines.size()) ++k;
            while (k < lines.size()) {
                std::string tr = trimLine(lines[k]);
                if (tr.empty() || tr[0] == '-') {
                    if (tr.empty() && !ircSummaryPoints.empty()) break;
                    ++k;
                    continue;
                }
                const bool isTs = (tr.find("<= TS") != std::string::npos);
                auto toks = splitTokens(tr);
                int stepNo = 0;
                double eEh = 0.0, dEKcal = 0.0, maxG = 0.0, rmsG = 0.0;
                if (toks.size() >= 5 && parseIntSafe(toks[0], stepNo) &&
                    parseDoubleSafe(toks[1], eEh) && parseDoubleSafe(toks[2], dEKcal) &&
                    parseDoubleSafe(toks[3], maxG) && parseDoubleSafe(toks[4], rmsG)) {
                    ReactionPathPoint3D pt;
                    pt.pointIndex = stepNo;
                    pt.energyHartree = eEh;
                    pt.hasEnergy = true;
                    pt.maxGradientAu = maxG;
                    pt.rmsGradientAu = rmsG;
                    pt.hasGradient = true;
                    pt.isTransitionState = isTs;
                    ircSummaryPoints.push_back(std::move(pt));
                    ++k;
                } else {
                    break;
                }
            }
            // Assign centered signed coordinates around `<= TS` row (`s = 0` at TS)!
            int tsRow = -1;
            for (size_t p = 0; p < ircSummaryPoints.size(); ++p) {
                if (ircSummaryPoints[p].isTransitionState) { tsRow = int(p); break; }
            }
            if (tsRow < 0 && !ircSummaryPoints.empty()) {
                auto itMax = std::max_element(ircSummaryPoints.begin(), ircSummaryPoints.end(),
                    [](const ReactionPathPoint3D& a, const ReactionPathPoint3D& b) { return a.energyHartree < b.energyHartree; });
                tsRow = int(std::distance(ircSummaryPoints.begin(), itMax));
                ircSummaryPoints[size_t(tsRow)].isTransitionState = true;
            }
            for (size_t p = 0; p < ircSummaryPoints.size(); ++p) {
                ircSummaryPoints[p].reactionCoord = double(int(p) - std::max(0, tsRow));
            }
        } else if (L.find("The Calculated Surface using the 'Actual Energy'") != std::string::npos) {
            scanSummaryPoints.clear();
            size_t k = i + 1;
            while (k < lines.size()) {
                std::string tr = trimLine(lines[k]);
                if (tr.empty()) {
                    if (!scanSummaryPoints.empty()) break;
                    ++k;
                    continue;
                }
                auto toks = splitTokens(tr);
                double coordV = 0.0, eneV = 0.0;
                if (toks.size() >= 2 && parseDoubleSafe(toks[0], coordV) && parseDoubleSafe(toks[1], eneV)) {
                    ReactionPathPoint3D pt;
                    pt.pointIndex = int(scanSummaryPoints.size()) + 1;
                    pt.reactionCoord = coordV;
                    pt.energyHartree = eneV;
                    pt.hasEnergy = true;
                    if (scanSummaryPoints.size() < stationaryGeoms.size()) {
                        pt.positions = stationaryGeoms[scanSummaryPoints.size()];
                    }
                    scanSummaryPoints.push_back(std::move(pt));
                    ++k;
                } else {
                    break;
                }
            }
        } else if (L.find("VIBRATIONAL FREQUENCIES") != std::string::npos && i + 3 < lines.size()) {
            vibFreqs.clear();
            size_t k = i + 2;
            while (k < lines.size()) {
                std::string tr = trimLine(lines[k]);
                if (tr.empty() && !vibFreqs.empty()) break;
                auto colon = tr.find(':');
                if (colon != std::string::npos && tr.find("cm**-1") != std::string::npos) {
                    auto toks = splitTokens(tr.substr(colon + 1));
                    double fv = 0.0;
                    if (!toks.empty() && parseDoubleSafe(toks[0], fv)) vibFreqs.push_back(fv);
                } else if (!vibFreqs.empty() && colon == std::string::npos && tr[0] != '-') {
                    break;
                }
                ++k;
            }
        } else if (L.find("IR SPECTRUM") != std::string::npos && i + 4 < lines.size()) {
            vibIr.assign(vibFreqs.size(), 0.0);
            vibHasIr.assign(vibFreqs.size(), false);
            bool hasEpsColumn = true;
            size_t k = i + 1;
            while (k < std::min(lines.size(), i + 8)) {
                if (lines[k].find("Mode") != std::string::npos && lines[k].find("Int") != std::string::npos) {
                    hasEpsColumn = (lines[k].find("eps") != std::string::npos);
                    ++k;
                    break;
                }
                ++k;
            }
            while (k < lines.size()) {
                std::string tr = trimLine(lines[k]);
                if (tr.empty()) {
                    bool anyRead = false;
                    for (bool b : vibHasIr) if (b) { anyRead = true; break; }
                    if (anyRead) break;
                    ++k;
                    continue;
                }
                if (tr[0] == '-' || tr.rfind("km/mol", 0) == 0 || tr.find("cm**-1") != std::string::npos) {
                    ++k;
                    continue;
                }
                auto colon = tr.find(':');
                if (colon == std::string::npos) break;
                int modeIdx = -1;
                if (!parseIntSafe(tr.substr(0, colon), modeIdx)) break;
                auto toks = splitTokens(tr.substr(colon + 1));
                size_t intCol = hasEpsColumn ? 2 : 1;
                double inten = 0.0;
                if (modeIdx >= 0 && size_t(modeIdx) < vibIr.size() && toks.size() > intCol &&
                    parseDoubleSafe(toks[intCol], inten)) {
                    vibIr[size_t(modeIdx)] = inten;
                    vibHasIr[size_t(modeIdx)] = true;
                }
                ++k;
            }
        } else if (L.find("RAMAN SPECTRUM") != std::string::npos && i + 4 < lines.size()) {
            vibRaman.assign(vibFreqs.size(), 0.0);
            vibHasRaman.assign(vibFreqs.size(), false);
            size_t k = i + 3;
            while (k < lines.size()) {
                std::string tr = trimLine(lines[k]);
                if (tr.empty()) {
                    bool anyR = false;
                    for (bool b : vibHasRaman) if (b) { anyR = true; break; }
                    if (anyR) break;
                    ++k;
                    continue;
                }
                if (tr[0] == '-' || tr.find("Activity") != std::string::npos) { ++k; continue; }
                auto colon = tr.find(':');
                if (colon == std::string::npos) break;
                int modeIdx = -1;
                if (!parseIntSafe(tr.substr(0, colon), modeIdx)) break;
                auto toks = splitTokens(tr.substr(colon + 1));
                double act = 0.0;
                if (modeIdx >= 0 && size_t(modeIdx) < vibRaman.size() && toks.size() >= 2 &&
                    parseDoubleSafe(toks[1], act)) {
                    vibRaman[size_t(modeIdx)] = act;
                    vibHasRaman[size_t(modeIdx)] = true;
                }
                ++k;
            }
        } else if (L.find("NORMAL MODES") != std::string::npos && !vibFreqs.empty() && !lastZ.empty()) {
            const size_t nAtoms = lastZ.size();
            const size_t nModes = vibFreqs.size();
            vibDisp.assign(nModes, std::vector<Vec3d>(nAtoms, Vec3d{}));

            // Advance past ALL prose, `Point group:`, blank lines, and dashes until the first pure integer mode column header!
            size_t k = i + 1;
            std::vector<int> modeCols;
            while (k < std::min(lines.size(), i + 25)) {
                auto cand = splitTokens(lines[k]);
                if (isPureModeColumnHeader(cand, nModes, modeCols)) break;
                ++k;
            }

            while (k < lines.size()) {
                auto colHdr = splitTokens(lines[k]);
                if (!isPureModeColumnHeader(colHdr, nModes, modeCols)) break;
                ++k;
                // Optional symmetry row right under integer column indices (e.g. `A1  B2  A1 ...`)
                if (k < lines.size()) {
                    auto nextT = splitTokens(lines[k]);
                    int dummyRowIdx = -1;
                    if (!nextT.empty() && !parseIntSafe(nextT[0], dummyRowIdx) && nextT.size() == modeCols.size()) {
                        ++k;
                    }
                }
                for (size_t coordRow = 0; coordRow < 3 * nAtoms && k < lines.size(); ++coordRow, ++k) {
                    auto rowT = splitTokens(lines[k]);
                    int rIdx = -1;
                    if (rowT.size() < 1 + modeCols.size() || !parseIntSafe(rowT[0], rIdx)) break;
                    size_t atomIdx = size_t(rIdx) / 3;
                    int xyzComp = rIdx % 3;
                    if (atomIdx < nAtoms) {
                        for (size_t c = 0; c < modeCols.size(); ++c) {
                            double val = 0.0;
                            parseDoubleSafe(rowT[1 + c], val);
                            vibDisp[size_t(modeCols[c])][atomIdx][xyzComp] = val;
                        }
                    }
                }
                while (k < lines.size() && trimLine(lines[k]).empty()) ++k;
            }
            i = (k > 0) ? (k - 1) : i;
        } else if (L.find("ABSORPTION SPECTRUM VIA TRANSITION ELECTRIC DIPOLE MOMENTS") != std::string::npos ||
                   L.find("CD SPECTRUM") != std::string::npos) {
            const bool isCd = (L.find("CD SPECTRUM") != std::string::npos);
            if (!isCd && L.find("VELOCITY") != std::string::npos) continue; // Keep electric dipole fosc for UV-Vis
            const bool isCdVel = isCd && (L.find("VELOCITY") != std::string::npos);
            if (!isCd) {
                transitions.clear();
                hadElectricAbsorptionTable = true;
            }

            // Inspect table header within next 6 lines to detect ORCA 6 (`Energy (eV)` column present before `cm-1`) vs ORCA 5!
            bool hasEvColumn = false;
            size_t k = i + 1;
            for (; k < std::min(lines.size(), i + 8); ++k) {
                std::string lo = toLowerAscii(lines[k]);
                if (lo.find("(ev)") != std::string::npos) hasEvColumn = true;
                if (lines[k].find("------") != std::string::npos && k > i + 2) { ++k; break; }
            }

            int seqState = 0;
            while (k < lines.size()) {
                std::string tr = trimLine(lines[k]);
                if (tr.empty() || tr[0] == '-') {
                    if (tr.empty() && seqState > 0) break;
                    ++k;
                    continue;
                }
                // Detect ORCA 6 `0-1A -> 1-1A ...` vs ORCA 5 `  1   32000.0   312.5   0.1234 ...`
                std::string stateLabel;
                std::vector<std::string> numToks;
                int stNum = 0;
                auto arrowPos = tr.find("->");
                if (arrowPos != std::string::npos) {
                    std::string lhs = trimLine(tr.substr(0, arrowPos));
                    auto rhsToks = splitTokens(tr.substr(arrowPos + 2));
                    if (rhsToks.size() < 3) break;
                    // ORCA 6 can write `0-1A -> 1-1A` or `0-1 A -> 1-1 A` (symmetry split across token)!
                    size_t numStart = 1;
                    std::string rhsLabel = rhsToks[0];
                    double probeNum = 0.0;
                    if (rhsToks.size() >= 4 && !parseDoubleSafe(rhsToks[1], probeNum)) {
                        rhsLabel += " " + rhsToks[1];
                        numStart = 2;
                    }
                    stateLabel = lhs + " -> " + rhsLabel;
                    ++seqState;
                    stNum = seqState;
                    numToks.assign(rhsToks.begin() + static_cast<std::ptrdiff_t>(numStart), rhsToks.end());
                } else {
                    auto allT = splitTokens(tr);
                    if (allT.size() < 4 || !parseIntSafe(allT[0], stNum) || stNum < 1) break;
                    ++seqState;
                    stateLabel = "State " + std::to_string(stNum);
                    numToks.assign(allT.begin() + 1, allT.end());
                }

                // Parse energy/wavelength + strength (handling `spin forbidden` rows cleanly!)
                const bool spinForb = (toLowerAscii(tr).find("spin forbidden") != std::string::npos);
                double eEv = 0.0, eCm1 = 0.0, wlNm = 0.0, strength = 0.0;
                bool okRow = false;
                if (hasEvColumn && numToks.size() >= 3) {
                    okRow = parseDoubleSafe(numToks[0], eEv) &&
                            parseDoubleSafe(numToks[1], eCm1) &&
                            parseDoubleSafe(numToks[2], wlNm);
                    if (okRow && !spinForb && numToks.size() >= 4) parseDoubleSafe(numToks[3], strength);
                } else if (!hasEvColumn && numToks.size() >= 2) {
                    okRow = parseDoubleSafe(numToks[0], eCm1) &&
                            parseDoubleSafe(numToks[1], wlNm);
                    if (okRow) eEv = eCm1 / 8065.543937;
                    if (okRow && !spinForb && numToks.size() >= 3) parseDoubleSafe(numToks[2], strength);
                }
                if (!okRow) break;

                ElectronicTransition3D* target = nullptr;
                // Require unique, label-consistent job-local match (never cross-join conflicting state labels!)
                std::vector<ElectronicTransition3D*> matches;
                if (arrowPos != std::string::npos) {
                    for (auto& ex : transitions) {
                        if (ex.label == stateLabel && std::abs(ex.excitationEnergyEv - eEv) <= 0.015) {
                            matches.push_back(&ex);
                        }
                    }
                } else {
                    for (auto& ex : transitions) {
                        if (ex.stateNumber == stNum && ex.label == stateLabel &&
                            std::abs(ex.excitationEnergyEv - eEv) <= 0.015) {
                            matches.push_back(&ex);
                        }
                    }
                }

                if (matches.size() == 1) {
                    target = matches.front();
                } else if (!isCd || !hadElectricAbsorptionTable) {
                    ElectronicTransition3D nt;
                    nt.stateNumber = (arrowPos != std::string::npos) ? int(transitions.size() + 1) : stNum;
                    nt.label = stateLabel;
                    nt.excitationEnergyEv = eEv;
                    nt.wavelengthNm = wlNm;
                    nt.spinForbidden = spinForb;
                    transitions.push_back(std::move(nt));
                    target = &transitions.back();
                } else {
                    // Ambiguous or non-matching CD row when an absorption table is already present: do not corrupt other states!
                    ++k;
                    continue;
                }

                if (!isCd) {
                    target->excitationEnergyEv = eEv;
                    target->wavelengthNm = wlNm;
                    target->oscillatorStrength = spinForb ? 0.0 : strength;
                    target->spinForbidden = spinForb;
                } else if (isCdVel) {
                    target->rotatoryStrengthVelocityCgs = strength;
                    target->hasRotatoryVelocity = true;
                } else {
                    target->rotatoryStrengthLengthCgs = strength;
                    target->hasRotatoryLength = true;
                }
                ++k;
            }
        }
    }

    if (traj.empty() || lastZ.empty()) {
        if (outError) *outError = "ORCA 输出文件中未找到 CARTESIAN COORDINATES 原子坐标块。";
        return false;
    }

    outDoc.netCharge = charge;
    outDoc.spinMultiplicity = mult;
    const auto& finalF = traj.back();
    for (size_t i = 0; i < lastZ.size(); ++i) {
        int ai = outDoc.addAtom(lastZ[i], finalF.positions[i]);
        if (i < mullikenQ.size()) {
            outDoc.atoms[size_t(ai)].partialCharge = mullikenQ[i];
            outDoc.atoms[size_t(ai)].hasPartialCharge = true;
        }
    }
    if (!mullikenQ.empty()) outDoc.partialChargeScheme = "Mulliken";
    if (hasE) {
        outDoc.energyHartree = finalF.hasEnergy ? finalF.energyHartree : latestEnergy;
        outDoc.hasEnergy = true;
        outDoc.energyMethodLabel = "ORCA Total Energy";
    }
    if (hasDip) {
        outDoc.dipoleDebye = dipole;
        if (!outDoc.atoms.empty()) outDoc.dipoleFrameRefPos0 = outDoc.atoms[0].pos;
        outDoc.hasDipole = true;
    }
    if (traj.size() > 1) outDoc.trajectory = std::move(traj);

    // Populate non-zero vibrational normal modes (skipping the 5 or 6 zero translation/rotation modes == 0.00 cm^-1)
    for (size_t m = 0; m < vibFreqs.size(); ++m) {
        if (std::abs(vibFreqs[m]) < 0.05) continue;
        NormalMode3D nm;
        nm.frequencyCm1 = vibFreqs[m];
        if (m < vibIr.size() && m < vibHasIr.size() && vibHasIr[m]) {
            nm.irIntensity = vibIr[m];
            nm.hasIrIntensity = true;
        } else {
            nm.hasIrIntensity = false;
        }
        if (m < vibRaman.size() && m < vibHasRaman.size() && vibHasRaman[m]) {
            nm.ramanActivity = vibRaman[m];
            nm.hasRamanActivity = true;
        }
        if (m < vibDisp.size()) nm.displacements = std::move(vibDisp[m]);
        else nm.displacements.assign(lastZ.size(), Vec3d{});
        outDoc.normalModes.push_back(std::move(nm));
    }

    outDoc.electronicTransitions = std::move(transitions);
    if (!ircSummaryPoints.empty()) {
        outDoc.reactionPathKind = ReactionPathKind::IntrinsicReactionCoord;
        outDoc.reactionCoordUnitLabel = "IRC Step";
        outDoc.reactionPath = std::move(ircSummaryPoints);
    } else if (!scanSummaryPoints.empty()) {
        outDoc.reactionPathKind = ReactionPathKind::RelaxedPesScan;
        outDoc.reactionCoordUnitLabel = "Scan Coordinate";
        outDoc.reactionPath = std::move(scanSummaryPoints);
    }

    outDoc.perceiveBondsFromDistances(1.24);
    return true;
}

bool QmIo::parsePdbText(const std::string& text, Mol3DDocument& outDoc, std::string* outError) {
    std::istringstream iss(text);
    std::string ln;
    outDoc.clear();
    outDoc.title = "PDB Structure";
    std::map<int, int> serialToIdx;

    while (std::getline(iss, ln)) {
        if (ln.rfind("TITLE ", 0) == 0 && ln.size() > 10) {
            outDoc.title = trimLine(ln.substr(10));
        } else if (ln.rfind("ATOM  ", 0) == 0 || ln.rfind("HETATM", 0) == 0) {
            if (ln.size() < 54) continue;
            int serial = std::atoi(trimLine(ln.substr(6, 5)).c_str());
            std::string atomName = trimLine(ln.substr(12, 4));
            double x = 0, y = 0, zc = 0;
            if (!parseDoubleSafe(trimLine(ln.substr(30, 8)), x) ||
                !parseDoubleSafe(trimLine(ln.substr(38, 8)), y) ||
                !parseDoubleSafe(trimLine(ln.substr(46, 8)), zc)) {
                continue;
            }
            std::string elemSym = (ln.size() >= 78) ? trimLine(ln.substr(76, 2)) : "";
            int z = atomicNumberFromSymbol3D(elemSym);
            if (z <= 0 && !atomName.empty()) z = atomicNumberFromSymbol3D(atomName.substr(0, 1));
            if (z <= 0) continue;
            int idx = outDoc.addAtom(z, {x, y, zc});
            outDoc.atoms[size_t(idx)].customLabel = atomName;
            if (serial > 0) serialToIdx[serial] = idx;
        } else if (ln.rfind("CONECT", 0) == 0 && ln.size() >= 16) {
            int s0 = std::atoi(trimLine(ln.substr(6, 5)).c_str());
            if (!serialToIdx.count(s0)) continue;
            for (size_t pos = 11; pos + 5 <= ln.size() && pos <= 26; pos += 5) {
                int sNb = std::atoi(trimLine(ln.substr(pos, 5)).c_str());
                if (sNb > 0 && serialToIdx.count(sNb)) {
                    outDoc.addBond(serialToIdx[s0], serialToIdx[sNb], 1.0);
                }
            }
        } else if (ln.rfind("ENDMDL", 0) == 0 && !outDoc.atoms.empty()) {
            break;
        }
    }

    if (outDoc.atoms.empty()) {
        if (outError) *outError = "PDB 文件中未解析到任何 ATOM/HETATM 记录。";
        return false;
    }
    if (outDoc.bonds.empty()) outDoc.perceiveBondsFromDistances(1.24);
    return true;
}

bool QmIo::loadStructureFile(const std::string& filePath,
                             Mol3DDocument& outDoc,
                             std::string* outError) {
    QFile f(QString::fromStdString(filePath));
    if (!f.open(QIODevice::ReadOnly)) {
        if (outError) *outError = "无法读取文件: " + filePath;
        return false;
    }
    const QByteArray bytes = f.readAll();
    const std::string text(bytes.constData(), static_cast<size_t>(bytes.size()));
    const QFileInfo fi(QString::fromStdString(filePath));
    const QString ext = fi.suffix().toLower();

    auto attachOrcaCompanionTrajectories = [&](Mol3DDocument& doc) {
        if (doc.reactionPathKind != ReactionPathKind::IntrinsicReactionCoord || doc.reactionPath.empty()) return;
        const QDir dir = fi.absoluteDir();
        const QString stem = fi.completeBaseName();

        std::vector<TrajectoryFrame3D> fullFrames;
        QFile fullTrj(dir.filePath(stem + QStringLiteral("_IRC_Full_trj.xyz")));
        if (fullTrj.open(QIODevice::ReadOnly)) {
            Mol3DDocument trjDoc;
            QByteArray tb = fullTrj.readAll();
            if (parseXyzText(std::string(tb.constData(), size_t(tb.size())), trjDoc, nullptr)) {
                if (!trjDoc.trajectory.empty()) {
                    fullFrames = trjDoc.trajectory;
                } else {
                    TrajectoryFrame3D singleFr;
                    singleFr.stepNumber = 1;
                    singleFr.energyHartree = trjDoc.energyHartree;
                    singleFr.hasEnergy = trjDoc.hasEnergy;
                    singleFr.positions = trjDoc.snapshotPositions();
                    fullFrames = {std::move(singleFr)};
                }
            }
        } else {
            // Merge Backward (`_IRC_B_trj.xyz`, reversed) + TS + Forward (`_IRC_F_trj.xyz`)
            QFile bTrj(dir.filePath(stem + QStringLiteral("_IRC_B_trj.xyz")));
            QFile fTrj(dir.filePath(stem + QStringLiteral("_IRC_F_trj.xyz")));
            Mol3DDocument bDoc, fDoc;
            if (bTrj.open(QIODevice::ReadOnly)) {
                QByteArray bb = bTrj.readAll();
                parseXyzText(std::string(bb.constData(), size_t(bb.size())), bDoc, nullptr);
            }
            if (fTrj.open(QIODevice::ReadOnly)) {
                QByteArray fb = fTrj.readAll();
                parseXyzText(std::string(fb.constData(), size_t(fb.size())), fDoc, nullptr);
            }
            if (!bDoc.trajectory.empty() || !fDoc.trajectory.empty()) {
                for (auto it = bDoc.trajectory.rbegin(); it != bDoc.trajectory.rend(); ++it) {
                    fullFrames.push_back(*it);
                }
                for (size_t k = 0; k < fDoc.trajectory.size(); ++k) {
                    // Skip duplicate TS frame if both B and F start at TS
                    if (k == 0 && !fullFrames.empty() && fullFrames.back().positions.size() == fDoc.trajectory[0].positions.size()) {
                        double md = 0.0;
                        for (size_t a = 0; a < fullFrames.back().positions.size(); ++a) {
                            md = std::max(md, (fullFrames.back().positions[a] - fDoc.trajectory[0].positions[a]).norm());
                        }
                        if (md < 1e-4) continue;
                    }
                    fullFrames.push_back(fDoc.trajectory[k]);
                }
            }
        }

        if (fullFrames.size() == doc.reactionPath.size()) {
            int tsIdx = 0;
            for (size_t p = 0; p < doc.reactionPath.size(); ++p) {
                doc.reactionPath[p].positions = fullFrames[p].positions;
                if (doc.reactionPath[p].isTransitionState) tsIdx = int(p);
            }
            // Compute true mass-weighted Cartesian arc-length s (amu^(1/2) * Bohr) anchored at TS = 0.0!
            doc.reactionPath[size_t(tsIdx)].reactionCoord = 0.0;
            for (int p = tsIdx - 1; p >= 0; --p) {
                double ds = computeMassWeightedStepBohrAmu(doc,
                    doc.reactionPath[size_t(p + 1)].positions, doc.reactionPath[size_t(p)].positions);
                doc.reactionPath[size_t(p)].reactionCoord = doc.reactionPath[size_t(p + 1)].reactionCoord - ds;
            }
            for (size_t p = size_t(tsIdx) + 1; p < doc.reactionPath.size(); ++p) {
                double ds = computeMassWeightedStepBohrAmu(doc,
                    doc.reactionPath[p - 1].positions, doc.reactionPath[p].positions);
                doc.reactionPath[p].reactionCoord = doc.reactionPath[p - 1].reactionCoord + ds;
            }
            doc.reactionCoordUnitLabel = "amu¹/²·Bohr";
        }
    };

    if (ext == QLatin1String("xyz") || ext == QLatin1String("trj") || ext == QLatin1String("allxyz") ||
        fi.fileName() == QLatin1String("xtbopt.log")) {
        return parseXyzText(text, outDoc, outError);
    }
    if (ext == QLatin1String("gjf") || ext == QLatin1String("com")) {
        return parseGaussianInputText(text, outDoc, outError);
    }
    if (ext == QLatin1String("inp")) {
        return parseOrcaInputText(text, outDoc, outError);
    }
    if (ext == QLatin1String("pdb")) {
        return parsePdbText(text, outDoc, outError);
    }
    if (ext == QLatin1String("mol") || ext == QLatin1String("sdf") || ext == QLatin1String("cdxml")) {
        if (ext == QLatin1String("mol") || ext == QLatin1String("sdf")) {
            std::istringstream iss(text);
            std::string l0, l1, l2, counts;
            if (std::getline(iss, l0) && std::getline(iss, l1) && std::getline(iss, l2) && std::getline(iss, counts) &&
                counts.find("V2000") != std::string::npos && counts.size() >= 6) {
                int nA = std::atoi(counts.substr(0, 3).c_str());
                int nB = std::atoi(counts.substr(3, 3).c_str());
                if (nA > 0 && nA <= 999) {
                    Mol3DDocument mDoc;
                    mDoc.title = trimLine(l0).empty() ? "MOL Structure" : trimLine(l0);
                    double maxAbsZ = 0.0;
                    bool ok3 = true;
                    for (int i = 0; i < nA; ++i) {
                        std::string al;
                        if (!std::getline(iss, al) || al.size() < 34) { ok3 = false; break; }
                        double x = 0, y = 0, zc = 0;
                        if (!parseDoubleSafe(trimLine(al.substr(0, 10)), x) ||
                            !parseDoubleSafe(trimLine(al.substr(10, 10)), y) ||
                            !parseDoubleSafe(trimLine(al.substr(20, 10)), zc)) { ok3 = false; break; }
                        int z = atomicNumberFromSymbol3D(trimLine(al.substr(31, 3)));
                        if (z <= 0) { ok3 = false; break; }
                        maxAbsZ = std::max(maxAbsZ, std::abs(zc));
                        mDoc.addAtom(z, {x, y, zc});
                    }
                    for (int i = 0; i < nB && ok3; ++i) {
                        std::string bl;
                        if (!std::getline(iss, bl) || bl.size() < 9) break;
                        int a1 = std::atoi(bl.substr(0, 3).c_str()) - 1;
                        int a2 = std::atoi(bl.substr(3, 3).c_str()) - 1;
                        int bt = std::atoi(bl.substr(6, 3).c_str());
                        double bo = (bt == 4) ? 1.5 : double(std::clamp(bt, 1, 3));
                        mDoc.addBond(a1, a2, bo, bt == 4);
                    }
                    std::string ml;
                    while (ok3 && std::getline(iss, ml)) {
                        if (ml.rfind("M  END", 0) == 0) break;
                        if (ml.rfind("M  CHG", 0) == 0 && ml.size() >= 9) {
                            int nc = std::atoi(ml.substr(6, 3).c_str());
                            for (int k = 0; k < nc && 9 + k * 8 + 8 <= int(ml.size()); ++k) {
                                int ai = std::atoi(ml.substr(size_t(9 + k * 8), 4).c_str()) - 1;
                                int cv = std::atoi(ml.substr(size_t(13 + k * 8), 4).c_str());
                                if (ai >= 0 && size_t(ai) < mDoc.atoms.size()) {
                                    mDoc.atoms[size_t(ai)].formalCharge = cv;
                                    mDoc.netCharge += cv;
                                }
                            }
                        } else if (ml.rfind("M  ISO", 0) == 0 && ml.size() >= 9) {
                            int ni = std::atoi(ml.substr(6, 3).c_str());
                            for (int k = 0; k < ni && 9 + k * 8 + 8 <= int(ml.size()); ++k) {
                                int ai = std::atoi(ml.substr(size_t(9 + k * 8), 4).c_str()) - 1;
                                int isoV = std::atoi(ml.substr(size_t(13 + k * 8), 4).c_str());
                                if (ai >= 0 && size_t(ai) < mDoc.atoms.size() && isoV > 0) {
                                    mDoc.atoms[size_t(ai)].isotope = isoV;
                                }
                            }
                        }
                    }
                    if (ok3 && maxAbsZ > 0.02) {
                        outDoc = std::move(mDoc);
                        return true;
                    }
                }
            }
        }
        // 2D MOL/CDXML -> convert via Builder2DTo3D!
        ChemGraph g2;
        bool loaded2 = (ext == QLatin1String("cdxml"))
            ? IoChemBridge::loadCdxml(filePath, g2)
            : IoChemBridge::loadMolfile(g2, filePath, {0.0f, 0.0f}, 14.4f);
        if (!loaded2) {
            if (outError) *outError = "无法解析结构文件: " + filePath;
            return false;
        }
        auto bRes = Builder2DTo3D::convertFrom2D(g2);
        if (!bRes.success) {
            if (outError) *outError = bRes.errorMessage;
            return false;
        }
        outDoc = std::move(bRes.document);
        return true;
    }

    // Auto-detect Gaussian .out/.log vs ORCA .out vs XYZ by content header!
    if (text.find("* O   R   C   A *") != std::string::npos ||
        text.find("CARTESIAN COORDINATES (ANGSTROEM)") != std::string::npos) {
        bool ok = parseOrcaOutputText(text, outDoc, outError);
        if (ok) {
            attachOrcaCompanionTrajectories(outDoc);
            // Auto-attach sibling `<stem>.hess` through the validated congruent loader (checks atom sequence & Kabsch <= 0.15 A)!
            QString hessPath = fi.absoluteDir().filePath(fi.completeBaseName() + QStringLiteral(".hess"));
            if (QFileInfo::exists(hessPath) && !outDoc.cartesianHessian.valid) {
                Mol3DDocument docWithHess = outDoc;
                if (SpectroscopyAndHessian::loadOrcaHessianFile(hessPath.toStdString(), docWithHess, nullptr)) {
                    // Verify frequency consistency when `.out` already printed vibrational modes so an unrelated
                    // isotopologue `.hess` in the same folder never creates mismatched masses vs modes in one document!
                    bool modesCompatible = outDoc.normalModes.empty();
                    if (!modesCompatible && docWithHess.normalModes.size() == outDoc.normalModes.size()) {
                        modesCompatible = true;
                        for (size_t m = 0; m < outDoc.normalModes.size(); ++m) {
                            if (std::abs(docWithHess.normalModes[m].frequencyCm1 - outDoc.normalModes[m].frequencyCm1) > 15.0) {
                                modesCompatible = false;
                                break;
                            }
                        }
                    }
                    if (modesCompatible) {
                        for (size_t a = 0; a < std::min(outDoc.atoms.size(), docWithHess.atoms.size()); ++a) {
                            if (docWithHess.atoms[a].customMassAmu > 0.05 &&
                                outDoc.atoms[a].isotope == 0 &&
                                outDoc.atoms[a].customMassAmu <= 0.05) {
                                outDoc.atoms[a].customMassAmu = docWithHess.atoms[a].customMassAmu;
                            }
                        }
                        outDoc.cartesianHessian = std::move(docWithHess.cartesianHessian);
                        if (outDoc.normalModes.empty()) {
                            outDoc.normalModes = std::move(docWithHess.normalModes);
                        }
                    }
                }
            }
        }
        return ok;
    }
    if (text.find("Entering Gaussian System") != std::string::npos ||
        text.find("Entering Link 1") != std::string::npos ||
        text.find("Standard orientation:") != std::string::npos ||
        text.find("Input orientation:") != std::string::npos ||
        text.find("Z-Matrix orientation:") != std::string::npos ||
        text.find("Frequencies --") != std::string::npos) {
        return parseGaussianOutputText(text, outDoc, outError);
    }
    if (text.find("* xyz ") != std::string::npos || text.find("* gzmt ") != std::string::npos) {
        return parseOrcaInputText(text, outDoc, outError);
    }
    if (text.find("#p ") != std::string::npos || text.find("#P ") != std::string::npos || text.find("%chk=") != std::string::npos) {
        return parseGaussianInputText(text, outDoc, outError);
    }
    return parseXyzText(text, outDoc, outError);
}

} // namespace xdc::mol3d
