// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "ChemGraph.hpp"
#include "PageGrid.hpp"
#include "StyleSheet.hpp"
#include <QByteArray>
#include <QImage>
#include <string>
#include <vector>

class QPainter;

namespace xdc {

struct ChemDoodleTemplateEntry {
    std::string category;
    std::string displayName;
    ChemGraph graph;
};

struct BuiltinStylePreset {
    std::string id;
    std::string displayName;
    StyleSheet style;
};

struct BuiltinTemplateCategory {
    std::string id;
    std::string displayName;
    std::vector<ChemDoodleTemplateEntry> templates;
};

struct BalancedReactionResult {
    bool success = false;
    std::string formattedEquation;
    std::vector<int64_t> reactantCoeffs;
    std::vector<int64_t> productCoeffs;
    std::string errorMessage;
};

struct NmrPeakLine {
    double ppm = 0.0;
    double intensity = 0.0;
};

struct NmrMultipletGroup {
    std::string label;
    double centerPpm = 7.26;
    int numProtons = 1;
    std::string patternCode;
    std::vector<double> jHz;
    std::vector<NmrPeakLine> lines;
};

struct VectorSceneSkipFilter {
    uint32_t skipAtomLabelId = 0;
    uint32_t skipCaptionId = 0;
    uint32_t skipTlcId = 0;
    int skipTlcSub = -999; // -4 = eluent, 10000+i = lane caption, 20000+si = spot Rf
};

class IoChemBridge {
public:
    // Process-isolated external Open Babel CLI (`obabel`) bridge (no in-process libopenbabel linkage)
    static std::string locateObabelExecutable();
    static bool runObabelCli(const std::vector<std::string>& args,
                             const std::string& stdinData,
                             std::string& outStdout,
                             std::string* outError = nullptr,
                             int timeoutMs = 15000);

    // SMILES & Molfile I/O bridge
    static bool importSmiles(ChemGraph& graph,
                             const std::string& smiles,
                             Vec2 targetCenterPt,
                             float targetBondLengthPt,
                             std::string* outError = nullptr);

    static std::string exportSmiles(const ChemGraph& graph);
    // Flexible multi-format chemical text export: "can" (SMILES), "inchi", "inchikey", "mol" (V2000), "xyz"
    static std::string exportChemTextFormat(const ChemGraph& graph, const std::string& formatId, float bondLengthPt = 14.4f);
    static bool saveMolfile(const ChemGraph& graph, const std::string& path, float bondLengthPt);
    static bool loadMolfile(ChemGraph& graph, const std::string& path, Vec2 targetCenterPt, float targetBondLengthPt);
    static bool importMolString(ChemGraph& graph, const std::string& molText, Vec2 targetCenterPt, float targetBondLengthPt);
    static bool importCdxBytes(const QByteArray& cdxBytes, ChemGraph& outGraph,
                               StyleSheet* inoutStyle = nullptr, PageGrid* inoutPages = nullptr,
                               std::string* outError = nullptr, int timeoutMs = 6000);

    // #39 Cahn-Ingold-Prelog (CIP) Stereochemistry Perception: "(R)", "(S)", "(E)", "(Z)"
    static std::string perceiveAtomCIP(const ChemGraph& graph, uint32_t atomId);
    static std::string perceiveBondCIP(const ChemGraph& graph, uint32_t bondId);
    static size_t annotateAllCIP(ChemGraph& graph, float defaultFontSizePt = 10.0f);
    static void refreshAutoCIP(ChemGraph& graph, float defaultFontSizePt = 10.0f);

    // 2D Structure Beautification / Clean Up (Ctrl+Shift+K):
    //  - Whole-molecule mode: Kabsch SO(2) orientation lock (ZERO 180° flips!) + E/Z & (R)/(S) stereo retention + clean_master.txt cage templates!
    //  - Partial-selection mode: keeps unselected scaffold atoms 100% stationary (0.000 pt) while regularizing selected substituents (e.g. -CMe3)!
    static bool cleanUpStructure2D(ChemGraph& graph, const std::unordered_set<uint32_t>& selectedAtoms, float targetBondLengthPt);

    // Generate 3D coordinates for perspective rotation and depth shading (Ctrl+Shift+D).
    static bool cleanUpStructure3D(ChemGraph& graph,
                                   const std::unordered_set<uint32_t>& selectedAtoms,
                                   float targetBondLengthPt,
                                   bool enableDepthShading = true);

    // Exact Rational Gaussian-Elimination Reaction Balancer (conserves every element + ionic net charge!)
    static BalancedReactionResult balanceReactionEquation(const std::vector<std::string>& reactantFormulas,
                                                          const std::vector<int>& reactantCharges,
                                                          const std::vector<std::string>& productFormulas,
                                                          const std::vector<int>& productCharges);
    static BalancedReactionResult balanceCanvasReaction(ChemGraph& graph, bool annotateCanvasCoefficients = true);

    // First-Order 1H NMR Multiplet Splitting Simulator (recursive J-tree + empirical δH estimation)
    static std::vector<NmrMultipletGroup> simulateFirstOrderProtonNmr(const ChemGraph& graph, double spectrometerMHz = 400.0);

    // Read and write CDXML structure documents.
    // Preserves coordinates, style sheet, colors, stereo wedges/hashes/waves, custom labels, arrows, and dashed boxes!
    static std::string writeCdxmlString(const ChemGraph& graph, const StyleSheet& style, const PageGrid& pages,
                                        bool omitImages = false, bool* outOk = nullptr);
    static bool saveCdxml(const ChemGraph& graph, const StyleSheet& style, const PageGrid& pages, const std::string& filePath);
    static bool readCdxmlString(const std::string& xmlContent, ChemGraph& outGraph, StyleSheet* inoutStyle = nullptr, PageGrid* inoutPages = nullptr);
    static bool loadCdxml(const std::string& filePath, ChemGraph& outGraph, StyleSheet* inoutStyle = nullptr, PageGrid* inoutPages = nullptr);

    // Custom Pure-W3C SVG 1.1 Vector & Ultra-4K High-DPI Raster Export (SVG, Multi-Page PDF, PNG, JPG)
    static void paintSceneToPainter(QPainter& painter, const ChemGraph& graph, const StyleSheet& style,
                                    Vec2 originOffsetPt, bool transparentBackground = true,
                                    bool outlineTextAsPaths = false, bool globalAutoSubscript = true,
                                    const VectorSceneSkipFilter& skip = {},
                                    int maxImageDecodeDimPx = 0);
    static QByteArray renderToSvgBytes(const ChemGraph& graph, const StyleSheet& style, const Rect2D& boundsPt,
                                       bool autoFormulaSubscript = true, float physicalScale = 1.0f,
                                       const std::string& embeddedCdxml = {}, int maxImageDecodeDimPx = 0);
    static QSize computeHiDpiImageSize(const Rect2D& boundsPt, int dpi = 300,
                                       int minLongEdgePx = 0, int maxLongEdgePx = 6000);
    static QImage renderToHiDpiImage(const ChemGraph& graph, const StyleSheet& style, const Rect2D& boundsPt,
                                     int dpi = 300, bool transparentBackground = true,
                                     bool autoFormulaSubscript = true, int minLongEdgePx = 0,
                                     int maxLongEdgePx = 6000, Rect2D* outRenderBoundsPt = nullptr,
                                     int maxImageDecodeDimPx = 0);

    static bool exportSvg(const ChemGraph& graph, const StyleSheet& style, const PageGrid& pages,
                          const std::string& filePath, bool cropToContent = true,
                          bool autoFormulaSubscript = true, bool* outMetadataOmitted = nullptr);
    static bool exportMultiPagePdf(const ChemGraph& graph, const StyleSheet& style, const PageGrid& pages,
                                   const std::string& filePath, bool autoFormulaSubscript = true);
    static bool exportRasterImage(const ChemGraph& graph, const StyleSheet& style, const std::string& filePath,
                                  const std::string& format /* "PNG" or "JPG" */, int dpi = 300,
                                  bool transparentPng = false, bool autoFormulaSubscript = true,
                                  const PageGrid* pages = nullptr);

    // Built-in 14 Journal Styles, 25-Category / 372-Structure Template Library & Bidirectional IUPAC Nomenclature
    static std::vector<BuiltinStylePreset> loadBuiltinJournalStyles();
    static std::vector<BuiltinTemplateCategory> loadBuiltinTemplateCategories(float targetBondLengthPt = 14.4f);
    static bool parseChemDoodleCds(const std::string& cdsContent, StyleSheet& outStyle);
    static std::vector<ChemDoodleTemplateEntry> parseChemDoodleCdtXml(const std::string& cdtContent,
                                                                      const std::string& categoryName,
                                                                      float targetBondLengthPt = 14.4f);
    static bool resolveIupacNameViaOpsin(const std::string& iupacName,
                                         std::string& outIsomericSmiles,
                                         std::string* outError = nullptr,
                                         const std::string& opsinJarPath = {});
    static bool importSmilesOrIupacName(ChemGraph& graph,
                                        const std::string& smilesOrName,
                                        Vec2 targetCenterPt,
                                        float targetBondLengthPt,
                                        std::string* outError = nullptr);
    static std::string generateIupacName(const ChemGraph& graph,
                                         const std::unordered_set<uint32_t>& subset = {},
                                         bool richItalicMarkup = true);
};

} // namespace xdc
