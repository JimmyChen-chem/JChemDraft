// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "Mol3DTypes.hpp"
#include <array>
#include <string>
#include <vector>

namespace xdc::mol3d {

enum class QmEngineTarget : uint8_t {
    Gaussian16 = 0,
    Orca6 = 1
};

enum class QmJobKind : uint8_t {
    SinglePoint = 0,
    Optimization = 1,
    Frequency = 2,
    OptPlusFreq = 3,
    TransitionState = 4,
    IntrinsicReactionCoord = 5,
    RelaxedScan = 6,
    TdDftExcitedStates = 7,
    NmrShielding = 8
};

struct ZMatrixRow3D {
    int atomIndex0Based = 0;
    int atomicNumber = 6;
    bool isGhost = false;
    int isotope = 0;
    int fragmentId = 1;
    bool frozen = false;
    int bondAtom0Based = -1;     // -1 for row 0
    double bondLengthAng = 0.0;
    int angleAtom0Based = -1;    // -1 for rows 0..1
    double angleDeg = 0.0;
    int dihedralAtom0Based = -1; // -1 for rows 0..2
    double dihedralDeg = 0.0;
};

struct QmConstraintSpec {
    InternalCoordKind kind = InternalCoordKind::BondLength;
    std::array<int, 4> atomIndices0Based{-1, -1, -1, -1}; // Mapped strictly to exported coordinate rows (1-based G16, 0-based ORCA!)
    bool isScan = false;
    double scanEndValue = 0.0;   // Angstrom or degrees
    int scanSteps = 10;          // Number of intervals
};

struct QmJobSpec {
    QmEngineTarget engine = QmEngineTarget::Gaussian16;
    QmJobKind jobKind = QmJobKind::OptPlusFreq;

    std::string title = "JChemDraft 2.0 Quantum Calculation";
    int charge = 0;
    int multiplicity = 1;

    // Editable free-form method, basis, dispersion, solvation, and user custom keywords/scripts!
    std::string method = "B3LYP";
    std::string basisSet = "def2-SVP";
    std::string auxiliaryBasis = "def2/J";       // Used by ORCA RIJCOSX / RIJK
    std::string heavyAtomEcpBasis = "SDD";       // Used automatically when GenECP / heavy elements Z > 36 are enabled
    bool autoAssignHeavyAtomEcp = false;
    std::string dispersion = "GD3BJ";            // "", "GD3BJ" / "D3BJ", "GD3" / "D3ZERO", "D4"
    std::string solvationModel;                  // "", "SMD", "IEFPCM", "CPCM"
    std::string solventName;                     // e.g. "water", "acetonitrile", "thf", "dichloromethane"

    int cpuCores = 8;
    int totalMemoryMB = 16000;                   // Converted cleanly to %mem=16GB (G16) and %maxcore 1500 (75% per-core MB for ORCA!)
    std::string checkpointName = "job.chk";
    bool emitWavefunctionExportKeyword = false;  // Optional FormCheck / GFInput Pop=Full (G16) or %output JSONGBWFile true end (ORCA)
    int tdNStates = 6;

    // User custom additional route / `!` line keywords and custom trailing/block scripts!
    std::string extraKeywords;
    std::string customExtraBlocks;

    std::vector<QmConstraintSpec> constraints;
    bool freezeFlaggedDocumentAtoms = true;
    bool emitFragmentTags = true;
    bool useInternalZMatrix = false;             // True = export Internal Z-Matrix (`B1/A1/D1` in G16 or `* gzmt` in ORCA)
};

class QmIo {
public:
    // Validates whether `spec` can produce a scientifically & syntactically valid input script for `doc`.
    // Returns false and populates `outBlockingError` when generation/copy/save must be blocked
    // (e.g., RelaxedScan without a valid mapped scan coordinate, invalid constraint indices, or <64 MB per process).
    static bool validateJobSpecForGeneration(const Mol3DDocument& doc,
                                             const QmJobSpec& spec,
                                             std::string* outBlockingError = nullptr,
                                             std::string* outWarning = nullptr);

    // Generates structurally valid Gaussian 16 (.gjf/.com) input text (1-based ModRedundant, guaranteed trailing blank line!)
    static std::string generateGaussianInput(const Mol3DDocument& doc,
                                             const QmJobSpec& spec,
                                             std::string* outWarning = nullptr);

    // Generates structurally valid ORCA 5/6 (.inp) input text (0-based %geom Constraints/Scan, safe per-core %maxcore!)
    static std::string generateOrcaInput(const Mol3DDocument& doc,
                                         const QmJobSpec& spec,
                                         std::string* outWarning = nullptr);

    // Ensures user-edited raw Gaussian .gjf text terminates with the mandatory blank line so Gaussian never hits EOF error
    static std::string normalizeRawGaussianText(const std::string& rawText);

    // Unified loader for 3D molecular structures & calculation outputs:
    //   - Gaussian input (.gjf, .com) & output (.out, .log)
    //   - ORCA input (.inp) & output (.out)
    //   - Cartesian XYZ single & multi-frame trajectories (.xyz, xtbopt.log)
    //   - MDL V2000/V3000 (.mol, .sdf) & Protein Data Bank (.pdb)
    static bool loadStructureFile(const std::string& filePath,
                                  Mol3DDocument& outDoc,
                                  std::string* outError = nullptr);

    static bool parseGaussianInputText(const std::string& text, Mol3DDocument& outDoc, std::string* outError = nullptr);
    static bool parseOrcaInputText(const std::string& text, Mol3DDocument& outDoc, std::string* outError = nullptr);
    static bool parseGaussianOutputText(const std::string& text, Mol3DDocument& outDoc, std::string* outError = nullptr);
    static bool parseOrcaOutputText(const std::string& text, Mol3DDocument& outDoc, std::string* outError = nullptr);
    static bool parseXyzText(const std::string& text, Mol3DDocument& outDoc, std::string* outError = nullptr);
    static bool parsePdbText(const std::string& text, Mol3DDocument& outDoc, std::string* outError = nullptr);

    static std::string writeXyzString(const Mol3DDocument& doc, bool includeGhostAtoms = false);
    static bool saveXyzFile(const Mol3DDocument& doc, const std::string& filePath, bool includeGhostAtoms = false);

    // Internal Coordinate (Z-Matrix) automatic perception, exact NeRF 3D reconstruction, and formatted export
    static std::vector<ZMatrixRow3D> buildZMatrixFromDocument(const Mol3DDocument& doc);
    static bool reconstructPositionsFromZMatrix(const std::vector<ZMatrixRow3D>& rows,
                                                std::vector<Vec3d>& outPositions,
                                                const Mol3DDocument* preserveAnchorFrameDoc = nullptr,
                                                std::string* outError = nullptr);
    static std::string formatZMatrixString(const Mol3DDocument& doc, bool symbolicVariables = true);
};

} // namespace xdc::mol3d
