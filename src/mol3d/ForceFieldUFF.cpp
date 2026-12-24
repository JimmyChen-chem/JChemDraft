// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ForceFieldUFF.hpp"
#include <algorithm>
#include <cmath>
#include <deque>
#include <queue>
#include <tuple>
#include <unordered_map>

namespace xdc::mol3d {

std::vector<double> ForceFieldUFF::computeGasteigerCharges(const Mol3DDocument& doc) {
    const size_t n = doc.atoms.size();
    std::vector<double> q(n, 0.0);
    if (n == 0) return q;

    // Gasteiger-Marsili orbital electronegativity parabola chi(q) = a + b*q + c*q^2
    struct GmParam { double a; double b; double c; };
    auto gmForAtom = [&](size_t idx) -> GmParam {
        if (doc.atoms[idx].atomicNumber <= 0 || doc.atoms[idx].isGhost) {
            return {0.0, 0.0, 0.0};
        }
        int z = doc.atoms[idx].atomicNumber;
        double maxOrder = 1.0;
        for (const auto& bd : doc.bonds) {
            if (bd.atomA == int(idx) || bd.atomB == int(idx)) {
                maxOrder = std::max(maxOrder, bd.isAromatic ? 1.5 : bd.order);
            }
        }
        switch (z) {
            case 1:  return {7.17,  6.24, -0.56};
            case 6:  return (maxOrder > 2.4) ? GmParam{10.39, 9.45, 0.73}
                          : (maxOrder > 1.3) ? GmParam{ 8.79, 9.32, 1.51}
                                             : GmParam{ 7.98, 9.18, 1.88};
            case 7:  return (maxOrder > 2.4) ? GmParam{15.68, 11.70, -0.27}
                          : (maxOrder > 1.3) ? GmParam{12.87, 11.15,  0.85}
                                             : GmParam{11.54, 10.82,  1.36};
            case 8:  return (maxOrder > 1.3) ? GmParam{17.07, 13.79,  0.47}
                                             : GmParam{14.18, 12.92,  1.39};
            case 9:  return {14.66, 13.85, 2.31};
            case 15: return { 8.90,  8.24, 0.96};
            case 16: return {10.14,  9.13, 1.38};
            case 17: return {11.00,  9.69, 1.35};
            case 35: return {10.08,  8.47, 1.16};
            case 53: return { 9.90,  7.96, 0.96};
            default: {
                double en = std::max(0.8, elementInfo3D(z).paulingEN);
                return {3.1 * en, 3.6 * en, 0.5};
            }
        }
    };

    std::vector<GmParam> params(n);
    double formalSum = 0.0;
    size_t realAtomCount = 0;
    for (size_t i = 0; i < n; ++i) {
        params[i] = gmForAtom(i);
        if (doc.atoms[i].atomicNumber <= 0 || doc.atoms[i].isGhost) {
            q[i] = 0.0;
            continue;
        }
        ++realAtomCount;
        q[i] = static_cast<double>(doc.atoms[i].formalCharge);
        formalSum += q[i];
    }
    if (std::abs(formalSum - double(doc.netCharge)) > 1e-6 && realAtomCount > 0) {
        double delta = (double(doc.netCharge) - formalSum) / double(realAtomCount);
        for (size_t i = 0; i < n; ++i) {
            if (doc.atoms[i].atomicNumber > 0 && !doc.atoms[i].isGhost) q[i] += delta;
        }
    }

    double damp = 1.0;
    for (int iter = 0; iter < 6; ++iter) {
        damp *= 0.5;
        std::vector<double> dq(n, 0.0);
        for (const auto& bd : doc.bonds) {
            if (bd.isCoordination || bd.order <= 0.25) continue;
            size_t i = size_t(bd.atomA), j = size_t(bd.atomB);
            if (doc.atoms[i].atomicNumber <= 0 || doc.atoms[i].isGhost ||
                doc.atoms[j].atomicNumber <= 0 || doc.atoms[j].isGhost) {
                continue;
            }
            double chiI = params[i].a + params[i].b * q[i] + params[i].c * q[i] * q[i];
            double chiJ = params[j].a + params[j].b * q[j] + params[j].c * q[j] * q[j];
            double denom = (chiI < chiJ)
                ? std::max(6.0, params[i].a + params[i].b + params[i].c)
                : std::max(6.0, params[j].a + params[j].b + params[j].c);
            double shift = damp * (chiJ - chiI) / denom;
            dq[i] += shift;
            dq[j] -= shift;
        }
        for (size_t i = 0; i < n; ++i) q[i] += dq[i];
    }
    return q;
}

ForceFieldUFF::ForceFieldUFF(const Mol3DDocument& doc,
                             const UffOptions& opts,
                             const std::vector<InternalCoordTarget3D>& extraTargets)
    : opts_(opts),
      tetConstraints_(doc.tetrahedralConstraints),
      alkeneConstraints_(doc.alkeneConstraints),
      targets_(extraTargets) {
    const int n = static_cast<int>(doc.atoms.size());
    coverage_.totalAtoms = n;
    frozen_.resize(size_t(n), false);
    activeNonbonded_.resize(size_t(n), false);
    atomParams_.resize(size_t(n));
    topoDist1To3_.resize(size_t(n));
    gasteigerCharges_ = computeGasteigerCharges(doc);

    std::vector<std::vector<std::pair<int, int>>> adj(static_cast<size_t>(n)); // (neighbor, bondIdx)
    for (size_t bi = 0; bi < doc.bonds.size(); ++bi) {
        const auto& b = doc.bonds[bi];
        if (b.atomA >= 0 && b.atomB >= 0 && b.atomA < n && b.atomB < n) {
            adj[size_t(b.atomA)].push_back({b.atomB, int(bi)});
            adj[size_t(b.atomB)].push_back({b.atomA, int(bi)});
        }
    }

    // 1. Atom typing (hybridization, UFF natural bond radii, natural angles, torsional barriers)
    for (int i = 0; i < n; ++i) {
        frozen_[size_t(i)] = doc.atoms[size_t(i)].frozen;
        int z = doc.atoms[size_t(i)].atomicNumber;
        const auto& ei = elementInfo3D(z);
        AtomTypeParam p;
        p.r0 = ei.uffRadiusAng;
        p.theta0Rad = ei.uffTheta0Deg * kDegToRadD;
        p.x1 = ei.uffVdwX1Ang;
        p.D1 = ei.uffVdwD1Kcal;
        p.Zstar = ei.uffEffectiveZ;
        p.hybridization = 3;
        p.vTorsionKcal = 1.2;

        int deg = int(adj[size_t(i)].size());
        double maxBo = 1.0;
        bool hasArom = false;
        bool neighborSp2Carbonyl = false;
        for (auto [nb, bi] : adj[size_t(i)]) {
            const auto& b = doc.bonds[size_t(bi)];
            maxBo = std::max(maxBo, b.order);
            if (b.isAromatic || std::abs(b.order - 1.5) < 0.12) hasArom = true;
            for (auto [nb2, bi2] : adj[size_t(nb)]) {
                if (nb2 != i && doc.bonds[size_t(bi2)].order >= 1.75 && doc.atoms[size_t(nb)].atomicNumber == 6) {
                    neighborSp2Carbonyl = true;
                }
            }
        }

        if (z <= 0) {
            p.r0 = 0.70;
            p.D1 = 0.0;
            p.Zstar = 0.35;
            if (adj[size_t(i)].empty()) frozen_[size_t(i)] = true;
        } else if (z == 6) {
            if (hasArom) { p.hybridization = 4; p.r0 = 0.729; p.theta0Rad = 120.0 * kDegToRadD; }
            else if (maxBo >= 2.5 || (deg == 2 && maxBo >= 1.8)) { p.hybridization = 1; p.r0 = 0.706; p.theta0Rad = 180.0 * kDegToRadD; }
            else if (maxBo >= 1.7) { p.hybridization = 2; p.r0 = 0.732; p.theta0Rad = 120.0 * kDegToRadD; }
            else { p.hybridization = 3; p.r0 = 0.757; p.theta0Rad = 109.47 * kDegToRadD; p.vTorsionKcal = 2.119; }
            ++coverage_.fullyParameterizedAtoms;
        } else if (z == 7) {
            if (hasArom) { p.hybridization = 4; p.r0 = 0.699; p.theta0Rad = 120.0 * kDegToRadD; }
            else if (maxBo >= 2.5) { p.hybridization = 1; p.r0 = 0.656; p.theta0Rad = 180.0 * kDegToRadD; }
            else if (maxBo >= 1.7 || neighborSp2Carbonyl) { p.hybridization = 2; p.r0 = 0.685; p.theta0Rad = 120.0 * kDegToRadD; }
            else { p.hybridization = 3; p.r0 = 0.700; p.theta0Rad = 106.7 * kDegToRadD; p.vTorsionKcal = 0.450; }
            ++coverage_.fullyParameterizedAtoms;
        } else if (z == 8) {
            if (hasArom) { p.hybridization = 4; p.r0 = 0.680; p.theta0Rad = 110.0 * kDegToRadD; }
            else if (maxBo >= 1.7) { p.hybridization = 2; p.r0 = 0.634; p.theta0Rad = 120.0 * kDegToRadD; }
            else { p.hybridization = 3; p.r0 = 0.658; p.theta0Rad = (neighborSp2Carbonyl ? 114.0 : 104.51) * kDegToRadD; p.vTorsionKcal = 0.018; }
            ++coverage_.fullyParameterizedAtoms;
        } else if (z == 16) {
            p.hybridization = (deg >= 4) ? 3 : 3;
            p.theta0Rad = ((deg >= 4) ? 109.47 : 92.1) * kDegToRadD;
            p.r0 = (maxBo >= 1.7) ? 0.854 : 1.064;
            p.vTorsionKcal = 0.484;
            ++coverage_.fullyParameterizedAtoms;
        } else if (z == 15) {
            p.theta0Rad = ((deg >= 4) ? 109.47 : 93.8) * kDegToRadD;
            ++coverage_.fullyParameterizedAtoms;
        } else if (z <= 36 || z == 53) {
            if (deg >= 5) { p.hybridization = 6; p.theta0Rad = 90.0 * kDegToRadD; }
            ++coverage_.fullyParameterizedAtoms;
        } else {
            if (deg >= 5) { p.hybridization = 6; p.theta0Rad = 90.0 * kDegToRadD; }
            ++coverage_.approximatedAtoms;
        }
        atomParams_[size_t(i)] = p;
    }

    // 2. Bond stretch terms: Rappe UFF r_ij = r_i + r_j + r_BO - r_EN
    for (const auto& b : doc.bonds) {
        if (b.order <= 0.15) continue;
        int i = b.atomA, j = b.atomB;
        const auto& pi = atomParams_[size_t(i)];
        const auto& pj = atomParams_[size_t(j)];
        double effBo = b.isAromatic ? 1.5 : std::max(0.5, b.order);
        if (opts_.includeConjugationTorsions && effBo == 1.0 &&
            (pi.hybridization == 2 || pi.hybridization == 4) &&
            (pj.hybridization == 2 || pj.hybridization == 4)) {
            effBo = 1.33; // Amide / conjugated single bond shortening (Rappe Table II)
        }
        double rBO = -0.1332 * (pi.r0 + pj.r0) * std::log(effBo);
        double chiI = std::max(0.5, elementInfo3D(doc.atoms[size_t(i)].atomicNumber).paulingEN);
        double chiJ = std::max(0.5, elementInfo3D(doc.atoms[size_t(j)].atomicNumber).paulingEN);
        double sChiI = std::sqrt(chiI), sChiJ = std::sqrt(chiJ);
        double rEN = (pi.r0 * pj.r0 * (sChiI - sChiJ) * (sChiI - sChiJ)) /
                     std::max(0.2, chiI * pi.r0 + chiJ * pj.r0);
        double rEq = std::clamp(pi.r0 + pj.r0 + rBO - rEN, 0.55, 3.60);
        // k_ij = 664.12 * Z*_i * Z*_j / r_ij^3; E = 0.5 * k_ij * (r - r_ij)^2
        double kij = std::clamp(664.12 * pi.Zstar * pj.Zstar / (rEq * rEq * rEq), 60.0, 1400.0);
        if (b.isCoordination) kij *= 0.45;
        stretches_.push_back({i, j, rEq, 0.5 * kij});
    }

    // Build lookup of equilibrium bond lengths
    auto getReq = [&](int a, int b) -> double {
        for (const auto& s : stretches_) {
            if ((s.i == a && s.j == b) || (s.i == b && s.j == a)) return s.rEq;
        }
        return atomParams_[size_t(a)].r0 + atomParams_[size_t(b)].r0;
    };

    // 3. Angle bend terms (smooth cosine polynomial forms: ZERO acos() singularities at 0/180 deg!)
    for (int j = 0; j < n; ++j) {
        const auto& nbs = adj[size_t(j)];
        if (nbs.size() < 2) continue;
        const auto& pj = atomParams_[size_t(j)];
        for (size_t a = 0; a < nbs.size(); ++a) {
            for (size_t b = a + 1; b < nbs.size(); ++b) {
                int i = nbs[a].first;
                int k = nbs[b].first;
                AngleTerm at;
                at.i = i; at.j = j; at.k = k;

                double rij = getReq(i, j);
                double rjk = getReq(j, k);
                double th0 = pj.theta0Rad;
                double cos0 = std::cos(th0);
                double sin0 = std::sin(th0);
                double rik = std::sqrt(std::max(0.25, rij * rij + rjk * rjk - 2.0 * rij * rjk * cos0));
                double kBase = 664.12 * atomParams_[size_t(i)].Zstar * atomParams_[size_t(k)].Zstar /
                               std::pow(rik, 5.0) * rij * rjk * (3.0 * rij * rjk * (1.0 - cos0 * cos0) - rik * rik * cos0);
                at.kForce = std::clamp(std::abs(kBase), 25.0, 240.0);

                if (pj.hybridization == 1 || th0 > 170.0 * kDegToRadD) {
                    at.form = AngleForm::LinearSp; // E = k * (1 + cos(theta)), min at 180 deg
                } else if (pj.hybridization == 2 || pj.hybridization == 4) {
                    at.form = AngleForm::TrigonalSp2; // E = (k / 4.5) * (1 - cos(3*theta)), min at 120 deg
                } else if (pj.hybridization == 6) {
                    at.form = AngleForm::Octahedral; // E = (k / 8.0) * (1 - cos(4*theta)), mins at 90 and 180 deg
                } else {
                    at.form = AngleForm::GeneralFourier;
                    double sin2 = std::max(0.04, sin0 * sin0);
                    at.c2 = 1.0 / (4.0 * sin2);
                    at.c1 = -4.0 * at.c2 * cos0;
                    at.c0 = at.c2 * (2.0 * cos0 * cos0 + 1.0);
                    at.kForce *= 0.5;
                }
                angles_.push_back(at);
            }
        }

        // Out-of-plane planarity term for trigonal sp2 / aromatic 3-coordinate centers
        if ((pj.hybridization == 2 || pj.hybridization == 4) && nbs.size() == 3) {
            double koop = (doc.atoms[size_t(j)].atomicNumber == 7) ? 10.0 : 28.0;
            outOfPlanes_.push_back({j, nbs[0].first, nbs[1].first, nbs[2].first, koop});
        }
    }

    // 4. Proper Torsions a - b - c - d
    for (const auto& b : doc.bonds) {
        if (b.isCoordination || b.order <= 0.25) continue;
        int ib = b.atomA, ic = b.atomB;
        const auto& pb = atomParams_[size_t(ib)];
        const auto& pc = atomParams_[size_t(ic)];
        const auto& nbB = adj[size_t(ib)];
        const auto& nbC = adj[size_t(ic)];
        if (nbB.size() < 2 || nbC.size() < 2) continue;
        if (pb.hybridization == 1 || pc.hybridization == 1) continue; // sp linear bond has 0 torsion barrier

        int period = 3;
        double cosNPhi0 = -1.0; // cos(3 * 180 deg) = -1 -> staggered minimum at 60, 180, 300!
        double vTotal = std::sqrt(std::max(0.01, pb.vTorsionKcal * pc.vTorsionKcal));

        bool bSp2 = (pb.hybridization == 2 || pb.hybridization == 4);
        bool cSp2 = (pc.hybridization == 2 || pc.hybridization == 4);
        if (bSp2 && cSp2) {
            period = 2;
            cosNPhi0 = +1.0; // cos(2 * 0) = cos(2 * 180) = +1 -> planar minimum at 0 and 180 deg!
            double bo = b.isAromatic ? 1.5 : b.order;
            if (bo >= 1.75) vTotal = 45.0;          // Double bond C=C / C=N strong planar barrier
            else if (b.isAromatic) vTotal = 25.0;   // Aromatic ring bond
            else vTotal = opts_.includeConjugationTorsions ? 8.5 : 5.0; // Conjugated / amide single bond
        } else if (bSp2 || cSp2) {
            period = 3;
            cosNPhi0 = +1.0;
            vTotal = 1.0;
        }

        double pairCount = double((nbB.size() - 1) * (nbC.size() - 1));
        double halfV = 0.5 * vTotal / std::max(1.0, pairCount);

        for (auto [ia, biA] : nbB) {
            if (ia == ic) continue;
            for (auto [id, biD] : nbC) {
                if (id == ib || id == ia) continue;
                torsions_.push_back({ia, ib, ic, id, period, cosNPhi0, halfV});
            }
        }
    }

    // 5. Sparse local depth-3 BFS for 1-2 / 1-3 exclusions and 1-4 scaling (O(N * deg^3), zero N^2 allocation!)
    std::vector<int> markDist(static_cast<size_t>(n), 999);
    std::vector<int> touched;
    touched.reserve(64);
    for (int i = 0; i < n; ++i) {
        activeNonbonded_[static_cast<size_t>(i)] =
            (doc.atoms[static_cast<size_t>(i)].atomicNumber > 0 && !doc.atoms[static_cast<size_t>(i)].isGhost);
        if (!activeNonbonded_[static_cast<size_t>(i)]) continue;
        touched.clear();
        markDist[static_cast<size_t>(i)] = 0;
        touched.push_back(i);
        std::queue<int> q;
        q.push(i);
        while (!q.empty()) {
            int u = q.front();
            q.pop();
            int du = markDist[static_cast<size_t>(u)];
            if (du >= 3) continue;
            for (auto [v, _] : adj[static_cast<size_t>(u)]) {
                if (markDist[static_cast<size_t>(v)] > du + 1) {
                    markDist[static_cast<size_t>(v)] = du + 1;
                    touched.push_back(v);
                    q.push(v);
                }
            }
        }

        auto& td = topoDist1To3_[static_cast<size_t>(i)];
        for (int tIdx : touched) {
            int d = markDist[static_cast<size_t>(tIdx)];
            if (tIdx > i && d >= 1 && d <= 3) {
                td.push_back({tIdx, static_cast<uint8_t>(d)});
            }
            markDist[static_cast<size_t>(tIdx)] = 999;
        }
        std::sort(td.begin(), td.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    }

    rebuildNonbondedList(doc.snapshotPositions());
}

void ForceFieldUFF::rebuildNonbondedList(const std::vector<Vec3d>& pos) const {
    const int n = static_cast<int>(pos.size());
    nonbonded_.clear();
    nonbondedBuildPos_ = pos;
    if (n <= 1 || pos.size() != atomParams_.size()) return;

    // 12.0 A force-field cutoff + 4.0 A Verlet skin buffer = 16.0 A cell size -> rebuild when any atom moves > 2.0 A!
    constexpr double kCellSize = 16.0;
    constexpr double kListCutoffSq = kCellSize * kCellSize;
    struct CellCoord {
        int ix, iy, iz;
        bool operator==(const CellCoord& o) const { return ix == o.ix && iy == o.iy && iz == o.iz; }
    };
    struct CellHash {
        size_t operator()(const CellCoord& c) const noexcept {
            uint64_t hx = static_cast<uint64_t>(static_cast<uint32_t>(c.ix)) * 73856093ULL;
            uint64_t hy = static_cast<uint64_t>(static_cast<uint32_t>(c.iy)) * 19349663ULL;
            uint64_t hz = static_cast<uint64_t>(static_cast<uint32_t>(c.iz)) * 83492791ULL;
            return static_cast<size_t>(hx ^ hy ^ hz);
        }
    };

    std::unordered_map<CellCoord, std::vector<int>, CellHash> cells;
    cells.reserve(static_cast<size_t>(n));
    auto cellOf = [&](const Vec3d& r) -> CellCoord {
        return {
            static_cast<int>(std::floor(r.x / kCellSize)),
            static_cast<int>(std::floor(r.y / kCellSize)),
            static_cast<int>(std::floor(r.z / kCellSize))
        };
    };

    for (int i = 0; i < n; ++i) {
        if (!activeNonbonded_[static_cast<size_t>(i)]) continue;
        const Vec3d& ri = pos[static_cast<size_t>(i)];
        if (!std::isfinite(ri.x) || !std::isfinite(ri.y) || !std::isfinite(ri.z)) continue;
        cells[cellOf(ri)].push_back(i);
    }

    for (int i = 0; i < n; ++i) {
        if (!activeNonbonded_[static_cast<size_t>(i)]) continue;
        const Vec3d& ri = pos[static_cast<size_t>(i)];
        if (!std::isfinite(ri.x) || !std::isfinite(ri.y) || !std::isfinite(ri.z)) continue;
        const CellCoord ci = cellOf(ri);
        const auto& pi = atomParams_[static_cast<size_t>(i)];
        const auto& td = topoDist1To3_[static_cast<size_t>(i)];

        for (int dx = -1; dx <= 1; ++dx) {
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dz = -1; dz <= 1; ++dz) {
                    auto it = cells.find({ci.ix + dx, ci.iy + dy, ci.iz + dz});
                    if (it == cells.end()) continue;
                    for (int j : it->second) {
                        if (j <= i) continue;
                        if ((pos[static_cast<size_t>(j)] - ri).normSq() > kListCutoffSq) continue;

                        int topD = 999;
                        auto tIt = std::lower_bound(
                            td.begin(), td.end(), j,
                            [](const std::pair<int, uint8_t>& p, int val) { return p.first < val; });
                        if (tIt != td.end() && tIt->first == j) topD = tIt->second;
                        if (topD <= 2) continue; // 1-2 and 1-3 excluded in UFF

                        const double scale = (topD == 3) ? 0.5 : 1.0;
                        const auto& pj = atomParams_[static_cast<size_t>(j)];
                        NonbondedTerm nb;
                        nb.i = i;
                        nb.j = j;
                        nb.xij = std::sqrt(pi.x1 * pj.x1);
                        nb.Dij = std::sqrt(pi.D1 * pj.D1) * scale;
                        if (opts_.includeElectrostatics) {
                            nb.qProdKcalAng = 332.0637 * gasteigerCharges_[static_cast<size_t>(i)] *
                                              gasteigerCharges_[static_cast<size_t>(j)] * scale * 0.5;
                        }
                        nonbonded_.push_back(nb);
                    }
                }
            }
        }
    }
}

double ForceFieldUFF::evaluateEnergyAndGradient(const std::vector<Vec3d>& pos,
                                                std::vector<Vec3d>* outGrad) const {
    const size_t n = pos.size();
    if (outGrad) outGrad->assign(n, Vec3d{});
    if (nonbondedBuildPos_.size() != n) {
        rebuildNonbondedList(pos);
    } else {
        double maxMoveSq = 0.0;
        for (size_t i = 0; i < n; ++i) {
            if (activeNonbonded_[i]) {
                maxMoveSq = std::max(maxMoveSq, (pos[i] - nonbondedBuildPos_[i]).normSq());
            }
        }
        if (maxMoveSq > 4.0) { // > 2.0 Angstrom skin half-buffer
            rebuildNonbondedList(pos);
        }
    }
    double totalE = 0.0;

    auto addG = [&](int idx, const Vec3d& g) {
        if (outGrad && idx >= 0 && size_t(idx) < n && !frozen_[size_t(idx)]) {
            (*outGrad)[size_t(idx)] += g;
        }
    };

    // 1. Bond Stretches: E = kHalf * (r - rEq)^2
    for (const auto& s : stretches_) {
        Vec3d d = pos[size_t(s.i)] - pos[size_t(s.j)];
        double r2 = d.normSq();
        double r = std::sqrt(std::max(1e-12, r2));
        double diff = r - s.rEq;
        totalE += s.kHalf * diff * diff;
        if (outGrad) {
            Vec3d g = d * (2.0 * s.kHalf * diff / r);
            addG(s.i, g);
            addG(s.j, -g);
        }
    }

    // 2. Angle Bends: smooth polynomials in c = cos(theta) = (u . v) / (|u| |v|)
    for (const auto& a : angles_) {
        Vec3d u = pos[size_t(a.i)] - pos[size_t(a.j)];
        Vec3d v = pos[size_t(a.k)] - pos[size_t(a.j)];
        double lu = std::sqrt(std::max(1e-12, u.normSq()));
        double lv = std::sqrt(std::max(1e-12, v.normSq()));
        Vec3d uh = u / lu;
        Vec3d vh = v / lv;
        double c = std::clamp(uh.dot(vh), -1.0, 1.0);

        double dEdc = 0.0;
        if (a.form == AngleForm::LinearSp) {
            totalE += a.kForce * (1.0 + c);
            dEdc = a.kForce;
        } else if (a.form == AngleForm::TrigonalSp2) {
            // cos(3t) = 4c^3 - 3c; E = (k / 4.5) * (1 - 4c^3 + 3c)
            double scale = a.kForce / 4.5;
            totalE += scale * (1.0 - (4.0 * c * c * c - 3.0 * c));
            dEdc = scale * (-12.0 * c * c + 3.0);
        } else if (a.form == AngleForm::Octahedral) {
            // cos(4t) = 8c^4 - 8c^2 + 1; E = (k / 8.0) * (1 - (8c^4 - 8c^2 + 1)) = k * (c^2 - c^4)
            totalE += a.kForce * (c * c - c * c * c * c);
            dEdc = a.kForce * (2.0 * c - 4.0 * c * c * c);
        } else {
            // E = k * (c0 + c1*c + c2*(2c^2 - 1))
            totalE += a.kForce * (a.c0 + a.c1 * c + a.c2 * (2.0 * c * c - 1.0));
            dEdc = a.kForce * (a.c1 + 4.0 * a.c2 * c);
        }

        if (outGrad) {
            // dc/du = (vh - c * uh) / lu; dc/dv = (uh - c * vh) / lv
            Vec3d gi = (vh - uh * c) * (dEdc / lu);
            Vec3d gk = (uh - vh * c) * (dEdc / lv);
            addG(a.i, gi);
            addG(a.k, gk);
            addG(a.j, -(gi + gk));
        }
    }

    // 3. Out-of-plane sp2 planarity: V = d0 . (d1 x d2), E = kVol * V^2
    for (const auto& oop : outOfPlanes_) {
        const Vec3d& rc = pos[size_t(oop.center)];
        Vec3d d0 = pos[size_t(oop.n0)] - rc;
        Vec3d d1 = pos[size_t(oop.n1)] - rc;
        Vec3d d2 = pos[size_t(oop.n2)] - rc;
        Vec3d c12 = d1.cross(d2);
        double V = d0.dot(c12);
        totalE += oop.kVol * V * V;
        if (outGrad) {
            double coef = 2.0 * oop.kVol * V;
            Vec3d g0 = c12 * coef;
            Vec3d g1 = d2.cross(d0) * coef;
            Vec3d g2 = d0.cross(d1) * coef;
            addG(oop.n0, g0);
            addG(oop.n1, g1);
            addG(oop.n2, g2);
            addG(oop.center, -(g0 + g1 + g2));
        }
    }

    // 4. Proper Torsions: E = halfV * (1 - cosNPhi0 * cos(n * phi))
    // Expressing cos(n*phi) as a smooth polynomial in c = (m . n) / (|m| |n|), where m = b0 x b1, n = b2 x b1
    // Note: with b0 = r_a - r_b, b1 = r_c - r_b, b2 = r_d - r_c:
    // v = b0_perp, w = b2_perp -> m = b0 x b1 = v x b1, n = b2 x b1 = w x b1 -> m . n = |b1|^2 (v . w),
    // so (m . n) / (|m| |n|) == cos(phi) (where phi = 0 is cis and phi = pi is trans)!
    for (const auto& t : torsions_) {
        Vec3d b0 = pos[size_t(t.a)] - pos[size_t(t.b)];
        Vec3d b1 = pos[size_t(t.c)] - pos[size_t(t.b)];
        Vec3d b2 = pos[size_t(t.d)] - pos[size_t(t.c)];
        Vec3d mVec = b0.cross(b1);
        Vec3d nVec = b2.cross(b1);
        double lm2 = mVec.normSq();
        double ln2 = nVec.normSq();
        if (lm2 < 1e-10 || ln2 < 1e-10) continue;
        double lm = std::sqrt(lm2);
        double ln = std::sqrt(ln2);
        Vec3d mh = mVec / lm;
        Vec3d nh = nVec / ln;
        double c = std::clamp(mh.dot(nh), -1.0, 1.0);

        double cosN = c;
        double dCosNdc = 1.0;
        if (t.periodicity == 2) {
            cosN = 2.0 * c * c - 1.0;
            dCosNdc = 4.0 * c;
        } else if (t.periodicity == 3) {
            cosN = 4.0 * c * c * c - 3.0 * c;
            dCosNdc = 12.0 * c * c - 3.0;
        }
        totalE += t.halfV * (1.0 - t.cosNPhi0 * cosN);

        if (outGrad) {
            double dEdc = -t.halfV * t.cosNPhi0 * dCosNdc;
            Vec3d dcdm = (nh - mh * c) / lm;
            Vec3d dcdn = (mh - nh * c) / ln;
            // m = b0 x b1 => dE/db0 = dEdc * (b1 x dcdm), dE/db1_from_m = dEdc * (dcdm x b0)
            // n = b2 x b1 => dE/db2 = dEdc * (b1 x dcdn), dE/db1_from_n = dEdc * (dcdn x b2)
            Vec3d g_b0 = b1.cross(dcdm) * dEdc;
            Vec3d g_b2 = b1.cross(dcdn) * dEdc;
            Vec3d g_b1 = (dcdm.cross(b0) + dcdn.cross(b2)) * dEdc;
            // b0 = r_a - r_b, b1 = r_c - r_b, b2 = r_d - r_c
            addG(t.a, g_b0);
            addG(t.b, -g_b0 - g_b1);
            addG(t.c, g_b1 - g_b2);
            addG(t.d, g_b2);
        }
    }

    // 5. Nonbonded Buffered Lennard-Jones 12-6 + Optional Gasteiger Electrostatics
    for (const auto& nb : nonbonded_) {
        Vec3d d = pos[size_t(nb.i)] - pos[size_t(nb.j)];
        double r2 = d.normSq();
        if (r2 > 144.0) continue; // 12 Angstrom cutoff
        // Smooth short-range buffer r_eff = sqrt(r^2 + 0.04) prevents 1/r^12 numerical explosion if atoms overlap
        double rEff2 = r2 + 0.04;
        double u2 = (nb.xij * nb.xij) / rEff2;
        double u6 = u2 * u2 * u2;
        double u12 = u6 * u6;
        totalE += nb.Dij * (u12 - 2.0 * u6);
        double dEdrEff_over_rEff = nb.Dij * (-12.0 * u12 + 12.0 * u6) / rEff2;

        if (std::abs(nb.qProdKcalAng) > 1e-9) {
            double rCoul = std::sqrt(r2 + 0.25);
            totalE += nb.qProdKcalAng / rCoul;
            if (outGrad) {
                Vec3d gCoul = d * (-nb.qProdKcalAng / (rCoul * rCoul * rCoul));
                addG(nb.i, gCoul);
                addG(nb.j, -gCoul);
            }
        }
        if (outGrad) {
            Vec3d gVdw = d * dEdrEff_over_rEff;
            addG(nb.i, gVdw);
            addG(nb.j, -gVdw);
        }
    }

    // 6. Stereochemical Chiral-Volume & Alkene E/Z Restraints
    if (opts_.includeStereoRestraints) {
        constexpr double kVmin = 0.85; // Minimum required signed 4-ligand volume V6 (Angstrom^3)
        constexpr double kChiralForce = 120.0;
        for (const auto& tc : tetConstraints_) {
            if (tc.targetSign == 0) continue;
            const Vec3d& r3 = pos[size_t(tc.ligands[3])];
            Vec3d d0 = pos[size_t(tc.ligands[0])] - r3;
            Vec3d d1 = pos[size_t(tc.ligands[1])] - r3;
            Vec3d d2 = pos[size_t(tc.ligands[2])] - r3;
            Vec3d c12 = d1.cross(d2);
            double v6 = d0.dot(c12);
            double sv = double(tc.targetSign) * v6;
            if (sv < kVmin) {
                double viol = kVmin - sv;
                totalE += kChiralForce * viol * viol;
                if (outGrad) {
                    double dEdv6 = -2.0 * kChiralForce * viol * double(tc.targetSign);
                    Vec3d g0 = c12 * dEdv6;
                    Vec3d g1 = d2.cross(d0) * dEdv6;
                    Vec3d g2 = d0.cross(d1) * dEdv6;
                    addG(tc.ligands[0], g0);
                    addG(tc.ligands[1], g1);
                    addG(tc.ligands[2], g2);
                    addG(tc.ligands[3], -(g0 + g1 + g2));
                }
            }
        }

        // Alkene E/Z dihedral restraint (target phi = 0 for Z/+1, pi for E/-1)
        for (const auto& ac : alkeneConstraints_) {
            if (ac.targetSign == 0) continue;
            Vec3d b0 = pos[size_t(ac.refA)] - pos[size_t(ac.atomB)];
            Vec3d b1 = pos[size_t(ac.atomC)] - pos[size_t(ac.atomB)];
            Vec3d b2 = pos[size_t(ac.refD)] - pos[size_t(ac.atomC)];
            Vec3d mVec = b0.cross(b1);
            Vec3d nVec = b2.cross(b1);
            double lm = mVec.norm(), ln = nVec.norm();
            if (lm < 1e-6 || ln < 1e-6) continue;
            Vec3d mh = mVec / lm, nh = nVec / ln;
            double c = std::clamp(mh.dot(nh), -1.0, 1.0);
            // Z (+1) wants c = +1 => E = k * (1 - c); E (-1) wants c = -1 => E = k * (1 + c)
            double kEz = 65.0;
            totalE += kEz * (1.0 - double(ac.targetSign) * c);
            if (outGrad) {
                double dEdc = -kEz * double(ac.targetSign);
                Vec3d dcdm = (nh - mh * c) / lm;
                Vec3d dcdn = (mh - nh * c) / ln;
                Vec3d g_b0 = b1.cross(dcdm) * dEdc;
                Vec3d g_b2 = b1.cross(dcdn) * dEdc;
                Vec3d g_b1 = (dcdm.cross(b0) + dcdn.cross(b2)) * dEdc;
                addG(ac.refA, g_b0);
                addG(ac.atomB, -g_b0 - g_b1);
                addG(ac.atomC, g_b1 - g_b2);
                addG(ac.refD, g_b2);
            }
        }
    }

    // 7. Harmonic Target Restraints (for ring-safe 3D Modify Bond / Angle / Dihedral)
    for (const auto& tr : targets_) {
        if (tr.kind == InternalCoordKind::BondLength) {
            Vec3d d = pos[size_t(tr.atoms[0])] - pos[size_t(tr.atoms[1])];
            double r = std::sqrt(std::max(1e-12, d.normSq()));
            double diff = r - tr.targetValue;
            totalE += 0.5 * tr.forceConstantKcal * diff * diff;
            if (outGrad) {
                Vec3d g = d * (tr.forceConstantKcal * diff / r);
                addG(tr.atoms[0], g);
                addG(tr.atoms[1], -g);
            }
        } else if (tr.kind == InternalCoordKind::BondAngle) {
            Vec3d u = pos[size_t(tr.atoms[0])] - pos[size_t(tr.atoms[1])];
            Vec3d v = pos[size_t(tr.atoms[2])] - pos[size_t(tr.atoms[1])];
            double lu = std::sqrt(std::max(1e-12, u.normSq()));
            double lv = std::sqrt(std::max(1e-12, v.normSq()));
            Vec3d uh = u / lu, vh = v / lv;
            double c = std::clamp(uh.dot(vh), -1.0, 1.0);
            double cTarget = std::cos(tr.targetValue);
            double diff = c - cTarget;
            totalE += 0.5 * tr.forceConstantKcal * diff * diff;
            if (outGrad) {
                double dEdc = tr.forceConstantKcal * diff;
                Vec3d gi = (vh - uh * c) * (dEdc / lu);
                Vec3d gk = (uh - vh * c) * (dEdc / lv);
                addG(tr.atoms[0], gi);
                addG(tr.atoms[2], gk);
                addG(tr.atoms[1], -(gi + gk));
            }
        } else if (tr.kind == InternalCoordKind::Dihedral) {
            // Smooth periodic potential E = k * (1 - cos(phi - phi_target)) = k * (1 - cos(phi)cos(t) - sin(phi)sin(t))
            Vec3d b0 = pos[size_t(tr.atoms[0])] - pos[size_t(tr.atoms[1])];
            Vec3d b1 = pos[size_t(tr.atoms[2])] - pos[size_t(tr.atoms[1])];
            Vec3d b2 = pos[size_t(tr.atoms[3])] - pos[size_t(tr.atoms[2])];
            double lb1 = std::sqrt(std::max(1e-12, b1.normSq()));
            Vec3d b1u = b1 / lb1;
            Vec3d mVec = b0.cross(b1); // = (v x b1)
            Vec3d nVec = b2.cross(b1); // = (w x b1)
            double lm = mVec.norm(), ln = nVec.norm();
            if (lm < 1e-6 || ln < 1e-6) continue;
            Vec3d mh = mVec / lm, nh = nVec / ln;
            double cosPhi = mh.dot(nh);
            // Matches Mol3DDocument::dihedralAngleRad:
            //   m = v x b1, n = w x b1 => mh x nh = (v_hat x b1u) x (w_hat x b1u) = ((b1u x v_hat) . w_hat) * b1u = +sin(phi) * b1u
            double sinPhi = b1u.dot(mh.cross(nh));
            double ct = std::cos(tr.targetValue), st = std::sin(tr.targetValue);
            totalE += tr.forceConstantKcal * (1.0 - cosPhi * ct - sinPhi * st);
            if (outGrad) {
                // Exact derivatives w.r.t. mh, nh, and b1u for E = k * (1 - cosPhi * ct - sinPhi * st)
                Vec3d dEdmh = (nh * (-ct) - nh.cross(b1u) * st) * tr.forceConstantKcal;
                Vec3d dEdnh = (mh * (-ct) - b1u.cross(mh) * st) * tr.forceConstantKcal;
                Vec3d dEdb1u = mh.cross(nh) * (-st * tr.forceConstantKcal);

                Vec3d dEdm = (dEdmh - mh * mh.dot(dEdmh)) / lm;
                Vec3d dEdn = (dEdnh - nh * nh.dot(dEdnh)) / ln;
                Vec3d dEdb1_unit = (dEdb1u - b1u * b1u.dot(dEdb1u)) / lb1;

                Vec3d g_b0 = b1.cross(dEdm);
                Vec3d g_b2 = b1.cross(dEdn);
                Vec3d g_b1 = dEdm.cross(b0) + dEdn.cross(b2) + dEdb1_unit;
                addG(tr.atoms[0], g_b0);
                addG(tr.atoms[1], -g_b0 - g_b1);
                addG(tr.atoms[2], g_b1 - g_b2);
                addG(tr.atoms[3], g_b2);
            }
        }
    }

    return totalE;
}

GradientVerificationResult ForceFieldUFF::verifyAnalyticGradients(const std::vector<Vec3d>& positions,
                                                                  double stepAng) const {
    GradientVerificationResult res;
    std::vector<Vec3d> analytic;
    evaluateEnergyAndGradient(positions, &analytic);

    std::vector<Vec3d> probe = positions;
    for (size_t i = 0; i < positions.size(); ++i) {
        if (frozen_[i]) continue;
        for (int axis = 0; axis < 3; ++axis) {
            double orig = probe[i][axis];
            probe[i][axis] = orig + stepAng;
            double ePlus = evaluateEnergyAndGradient(probe, nullptr);
            probe[i][axis] = orig - stepAng;
            double eMinus = evaluateEnergyAndGradient(probe, nullptr);
            probe[i][axis] = orig;

            double fd = (ePlus - eMinus) / (2.0 * stepAng);
            double an = analytic[i][axis];
            double absErr = std::abs(an - fd);
            double relErr = absErr / std::max(1.0, std::max(std::abs(an), std::abs(fd)));
            res.maxAbsError = std::max(res.maxAbsError, absErr);
            res.maxRelError = std::max(res.maxRelError, relErr);
        }
    }
    res.passed = (res.maxRelError < 1e-4 && res.maxAbsError < 5e-3);
    return res;
}

UffOptimizationResult ForceFieldUFF::optimize(
    Mol3DDocument& doc,
    std::function<bool(int step, double energyKcal, const std::vector<Vec3d>& pos)> progressCb) const {
    UffOptimizationResult out;
    out.coverage = coverage_;
    const size_t n = doc.atoms.size();
    if (n <= 1) {
        out.converged = true;
        return out;
    }

    std::vector<Vec3d> x = doc.snapshotPositions();
    std::vector<Vec3d> g(n);
    double energy = evaluateEnergyAndGradient(x, &g);
    out.initialEnergyKcal = energy;
    out.finalEnergyKcal = energy;

    auto flatDot = [&](const std::vector<Vec3d>& a, const std::vector<Vec3d>& b) -> double {
        double s = 0.0;
        for (size_t i = 0; i < n; ++i) s += a[i].dot(b[i]);
        return s;
    };
    auto rmsGrad = [&](const std::vector<Vec3d>& gv) -> double {
        return std::sqrt(flatDot(gv, gv) / double(3 * n));
    };

    struct LbfgsPair {
        std::vector<Vec3d> s;
        std::vector<Vec3d> y;
        double rho = 0.0;
    };
    constexpr size_t kHistory = 8;
    std::deque<LbfgsPair> hist;

    for (int step = 0; step < opts_.maxSteps; ++step) {
        double rg = rmsGrad(g);
        out.finalRmsGradientKcalAng = rg;
        out.finalEnergyKcal = energy;
        out.stepsTaken = step;
        if (rg <= opts_.rmsGradToleranceKcalAng) {
            out.converged = true;
            break;
        }

        // Two-loop L-BFGS search direction d = -H_k * g
        std::vector<Vec3d> q = g;
        std::vector<double> alpha(hist.size(), 0.0);
        for (int hi = int(hist.size()) - 1; hi >= 0; --hi) {
            const auto& hp = hist[size_t(hi)];
            alpha[size_t(hi)] = hp.rho * flatDot(hp.s, q);
            for (size_t i = 0; i < n; ++i) q[i] -= hp.y[i] * alpha[size_t(hi)];
        }
        double gamma = 1.0;
        if (!hist.empty()) {
            const auto& last = hist.back();
            double yy = flatDot(last.y, last.y);
            if (yy > 1e-12) gamma = std::clamp(flatDot(last.s, last.y) / yy, 1e-4, 10.0);
        } else {
            gamma = std::min(0.05, 1.0 / std::max(1.0, rg));
        }
        std::vector<Vec3d> r(n);
        for (size_t i = 0; i < n; ++i) r[i] = q[i] * gamma;
        for (size_t hi = 0; hi < hist.size(); ++hi) {
            const auto& hp = hist[hi];
            double beta = hp.rho * flatDot(hp.y, r);
            double diff = alpha[hi] - beta;
            for (size_t i = 0; i < n; ++i) r[i] += hp.s[i] * diff;
        }

        std::vector<Vec3d> dir(n);
        for (size_t i = 0; i < n; ++i) dir[i] = frozen_[i] ? Vec3d{} : -r[i];
        double dg = flatDot(dir, g);
        if (dg >= -1e-12) {
            hist.clear();
            double invScale = std::min(0.05, 1.0 / std::max(1.0, rg));
            for (size_t i = 0; i < n; ++i) dir[i] = frozen_[i] ? Vec3d{} : (-g[i] * invScale);
            dg = flatDot(dir, g);
        }

        // Clamp max single-atom displacement to maxStepDisplacementAng
        double maxDisp = 0.0;
        for (const auto& d : dir) maxDisp = std::max(maxDisp, d.norm());
        if (maxDisp > opts_.maxStepDisplacementAng) {
            double sc = opts_.maxStepDisplacementAng / maxDisp;
            for (auto& d : dir) d *= sc;
            dg *= sc;
        }

        // Backtracking Armijo line search
        double stepLen = 1.0;
        std::vector<Vec3d> xNext(n), gNext(n);
        double eNext = energy;
        bool accepted = false;
        for (int ls = 0; ls < 14; ++ls) {
            for (size_t i = 0; i < n; ++i) xNext[i] = x[i] + dir[i] * stepLen;
            eNext = evaluateEnergyAndGradient(xNext, &gNext);
            if (std::isfinite(eNext) && eNext <= energy + 1e-4 * stepLen * dg) {
                accepted = true;
                break;
            }
            stepLen *= 0.5;
        }
        if (!accepted) {
            hist.clear();
            for (size_t i = 0; i < n; ++i) {
                Vec3d sd = frozen_[i] ? Vec3d{} : (-g[i].normalized({0.0, 0.0, 0.0}) * 0.01);
                xNext[i] = x[i] + sd;
            }
            eNext = evaluateEnergyAndGradient(xNext, &gNext);
            if (eNext >= energy) break;
        }

        LbfgsPair pair;
        pair.s.resize(n);
        pair.y.resize(n);
        for (size_t i = 0; i < n; ++i) {
            pair.s[i] = xNext[i] - x[i];
            pair.y[i] = gNext[i] - g[i];
        }
        double sy = flatDot(pair.s, pair.y);
        if (sy > 1e-10) {
            pair.rho = 1.0 / sy;
            if (hist.size() >= kHistory) hist.pop_front();
            hist.push_back(std::move(pair));
        }

        x = std::move(xNext);
        g = std::move(gNext);
        energy = eNext;

        if (progressCb && !progressCb(step + 1, energy, x)) {
            break;
        }
    }

    out.finalEnergyKcal = energy;
    out.finalRmsGradientKcalAng = rmsGrad(g);
    if (out.finalRmsGradientKcalAng <= opts_.rmsGradToleranceKcalAng) out.converged = true;
    doc.applyPositions(x);
    return out;
}

} // namespace xdc::mol3d
