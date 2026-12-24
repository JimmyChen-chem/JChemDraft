// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "Mol3DTypes.hpp"
#include <functional>
#include <string>
#include <vector>

namespace xdc::mol3d {

struct UffOptions {
    bool includeElectrostatics = true;
    bool includeStereoRestraints = true;
    bool includeConjugationTorsions = true;
    int maxSteps = 250;
    double rmsGradToleranceKcalAng = 0.05;
    double maxStepDisplacementAng = 0.25;
};

struct UffCoverageReport {
    int totalAtoms = 0;
    int fullyParameterizedAtoms = 0;
    int approximatedAtoms = 0;
    std::vector<std::string> notes;
};

struct UffOptimizationResult {
    bool converged = false;
    int stepsTaken = 0;
    double initialEnergyKcal = 0.0;
    double finalEnergyKcal = 0.0;
    double finalRmsGradientKcalAng = 0.0;
    UffCoverageReport coverage;
};

struct GradientVerificationResult {
    bool passed = false;
    double maxAbsError = 0.0;
    double maxRelError = 0.0;
};

class ForceFieldUFF {
public:
    explicit ForceFieldUFF(const Mol3DDocument& doc,
                           const UffOptions& opts = {},
                           const std::vector<InternalCoordTarget3D>& extraTargets = {});

    const UffCoverageReport& coverage() const { return coverage_; }
    const std::vector<double>& gasteigerCharges() const { return gasteigerCharges_; }

    // Evaluates total potential energy (kcal/mol) and exact analytic gradients dE/dr_i (kcal/(mol*Ang))
    double evaluateEnergyAndGradient(const std::vector<Vec3d>& positions,
                                     std::vector<Vec3d>* outGradients = nullptr) const;

    // Verifies analytic gradients against central finite differences (step h ~ 1e-5 Ang)
    GradientVerificationResult verifyAnalyticGradients(const std::vector<Vec3d>& positions,
                                                       double stepAng = 1e-5) const;

    // L-BFGS + Armijo backtracking geometry relaxation
    UffOptimizationResult optimize(Mol3DDocument& doc,
                                   std::function<bool(int step, double energyKcal, const std::vector<Vec3d>& pos)> progressCb = nullptr) const;

    // Fast 6-iteration Gasteiger-Marsili partial electronegativity equilibration charges
    static std::vector<double> computeGasteigerCharges(const Mol3DDocument& doc);

private:
    struct AtomTypeParam {
        int hybridization = 3; // 1=sp, 2=sp2, 3=sp3, 4=aromatic/res, 6=octahedral
        double r0 = 0.757;
        double theta0Rad = 109.47 * kDegToRadD;
        double x1 = 3.851;
        double D1 = 0.105;
        double Zstar = 1.912;
        double vTorsionKcal = 2.0;
    };

    struct StretchTerm {
        int i = 0, j = 0;
        double rEq = 1.50;
        double kHalf = 350.0; // E = kHalf * (r - rEq)^2
    };

    enum class AngleForm : uint8_t { GeneralFourier = 0, LinearSp = 1, TrigonalSp2 = 2, Octahedral = 3 };
    struct AngleTerm {
        int i = 0, j = 0, k = 0; // j is vertex
        AngleForm form = AngleForm::GeneralFourier;
        double kForce = 100.0;
        double c0 = 0.0, c1 = 0.0, c2 = 0.0;
    };

    struct TorsionTerm {
        int a = 0, b = 0, c = 0, d = 0;
        int periodicity = 3;     // n = 2 or 3
        double cosNPhi0 = -1.0;  // +1 or -1 so E = 0.5 * V * (1 - cosNPhi0 * cos(n * phi))
        double halfV = 0.5;
    };

    struct OutOfPlaneTerm {
        int center = 0;
        int n0 = 0, n1 = 0, n2 = 0;
        double kVol = 18.0;
    };

    struct NonbondedTerm {
        int i = 0, j = 0;
        double xij = 3.5;
        double Dij = 0.08;
        double qProdKcalAng = 0.0; // 332.0637 * q_i * q_j * scale
    };

    void rebuildNonbondedList(const std::vector<Vec3d>& pos) const;

    UffOptions opts_;
    UffCoverageReport coverage_;
    std::vector<bool> frozen_;
    std::vector<bool> activeNonbonded_;
    std::vector<double> gasteigerCharges_;
    std::vector<AtomTypeParam> atomParams_;
    std::vector<std::vector<std::pair<int, uint8_t>>> topoDist1To3_;
    std::vector<StretchTerm> stretches_;
    std::vector<AngleTerm> angles_;
    std::vector<TorsionTerm> torsions_;
    std::vector<OutOfPlaneTerm> outOfPlanes_;
    mutable std::vector<NonbondedTerm> nonbonded_;
    mutable std::vector<Vec3d> nonbondedBuildPos_;
    std::vector<TetrahedralStereoConstraint3D> tetConstraints_;
    std::vector<AlkeneStereoConstraint3D> alkeneConstraints_;
    std::vector<InternalCoordTarget3D> targets_;
};

} // namespace xdc::mol3d
