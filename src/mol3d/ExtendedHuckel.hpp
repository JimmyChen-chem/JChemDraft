// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "Mol3DTypes.hpp"
#include "WavefunctionCore.hpp"
#include <string>
#include <vector>

namespace xdc::mol3d {

struct EhtPreviewResult {
    bool success = false;
    WavefunctionData wavefunction;
    std::vector<double> mullikenCharges;
    std::vector<double> mayerBondOrders; // Parallel to Mol3DDocument::bonds
    double totalValenceEnergyEv = 0.0;
    std::string diagnostic;
};

// Built-in Extended Huckel Preview (EHT): zero-dependency C++20 STO-3G valence s/p electronic solver
// producing an exact generalized-eigenvalue orthonormal wavefunction (`C^T * S * C = I`) for instant
// GPU HOMO/LUMO frontier orbital visualization, Mulliken populations, and Mayer bond indices.
// (Distinctly labeled as an approximate qualitative EHT preview, separate from GFN-xTB / DFT.)
class ExtendedHuckelSolver {
public:
    static EhtPreviewResult computePreview(Mol3DDocument& inoutDoc);
};

enum class XtbRunLevel : uint8_t {
    GFN2_xTB = 0,
    GFN1_xTB = 1,
    GFN0_xTB = 2,
    GFN_FF = 3
};

struct XtbJobOptions {
    XtbRunLevel level = XtbRunLevel::GFN2_xTB;
    bool optimizeGeometry = true;
    bool computeHessianFrequencies = false;
    bool exportMoldenWavefunction = true; // Automatically disabled for GFN-FF force field
    std::string alpbSolvent;              // e.g. "", "water", "thf", "ch2cl2", "acetonitrile", "dmso"
    int timeoutMs = 120000;
};

struct XtbJobResult {
    bool success = false;
    bool converged = false;
    bool hasWavefunction = false;
    Mol3DDocument optimizedDoc;
    WavefunctionData moldenWavefunction;
    std::string rawStdout;
    std::string diagnostic;
};

// Process-isolated external `xtb` runner (runs in an isolated QTemporaryDir with explicit --chrg and --uhf).
class XtbProcessRunner {
public:
    static std::string locateXtbExecutable();
    static XtbJobResult runXtb(const Mol3DDocument& inputDoc, const XtbJobOptions& opts = {});
};

} // namespace xdc::mol3d
