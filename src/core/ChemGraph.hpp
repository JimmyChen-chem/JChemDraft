// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "ChemTypes.hpp"
#include "StoichiometryTypes.hpp"
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace xdc {

enum class TextScriptMode : int8_t {
    Normal = 0,
    Subscript = -1,
    Superscript = +1
};

struct ChemTextRun {
    std::string utf8Text;
    bool bold = false;
    bool italic = false;
    TextScriptMode script = TextScriptMode::Normal;
};

// Strips inline markup tags (`<b>`, `<i>`, `<sub>`, `<sup>`, `<nosub>`) to plain UTF-8 text.
std::string stripChemMarkup(std::string_view text);

// Parses a single line of chemical rich text (supporting `<b>`, `<i>`, `<sub>`, `<sup>`, `<nosub>`
// PLUS optional smart chemical-formula digit auto-subscripting like `Pd(PPh3)4`, `K2CO3`, `CH2Cl2`
// without subscripting standalone numbers like `80 °C`, `5 mol%`, `12 h`, `1.2 eq.`).
std::vector<ChemTextRun> parseChemRichTextLine(std::string_view line,
                                               bool baseBold = false,
                                               bool baseItalic = false,
                                               TextScriptMode baseScript = TextScriptMode::Normal,
                                               bool autoFormulaSubscript = true);

enum class AtomLabelAlign : uint8_t {
    Center = 0,
    FirstAtomAnchor = 1, // Bond enters from left -> anchor first base atom glyph at Atom::pos!
    LastAtomAnchor = 2   // Bond enters from right -> anchor last base atom glyph at Atom::pos!
};

enum class CaptionOwnerKind : uint8_t {
    None = 0,
    StereoAtom = 1,
    StereoBond = 2,
    ArrowAbove = 3,
    ArrowBelow = 4
};

enum class SpecialNodeKind : uint8_t {
    StandardAtom = 0,
    MultiAttachment = 1,    // CDXML MultiAttachment centroid (e.g. η⁵ coordination). Contributes no mass or hydrogens.
    VariableAttachment = 2  // CDXML VariableAttachment point for an unspecified ring position (atomic number zero).
};

struct Atom {
    uint32_t id = 0;
    Vec2 pos{};
    float posZ = 0.0f; // 3D paper-perspective Z coordinate in pt (+Z = towards viewer; persisted in CDXML `xyz`)
    uint8_t atomicNumber = 6;
    uint8_t isotope = 0; // 0 = natural; Z=1,isotope=2 -> D; Z=1,isotope=3 -> T
    int8_t charge = 0;
    uint8_t radicalSpinCode = 0; // 0 = none/from symbols, 1 = V2000 singlet 2e- deficit, 3 = V2000 triplet 2e-
    std::optional<int8_t> explicitHydrogens; // std::nullopt = automatic valence-based H; 0..8 = explicit H count override
    SpecialNodeKind nodeKind = SpecialNodeKind::StandardAtom;
    std::vector<uint32_t> attachmentAtomIds; // Host ring/π atoms for MultiAttachment / VariableAttachment
    std::string customLabel;
    std::string stereoLabel; // Legacy fallback; active stereo descriptors live as linked TextCaptions!
    std::string customFontFamily;               // Empty -> inherit StyleSheet::fontFamily
    float customFontSizePt = 0.0f;              // <=0 -> inherit StyleSheet::fontSizePt
    bool bold = false;
    bool italic = false;
    TextScriptMode scriptMode = TextScriptMode::Normal;
    std::optional<bool> autoSubscriptOverride;  // Per-atom override for auto-subscripting digits
    std::optional<ColorRGBA> customColor;
    std::optional<ColorRGBA> highlightColor;    // Fluorescent marker halo behind atom/label!
    float newmanRingRadiusPt = 0.0f;            // >0 when this atom is the back carbon of a Newman projection!
    uint16_t atomMapNumber = 0;                 // >0 displays [1], [2], ... reaction atom-mapping badge!
    bool depthShade3D = false;                  // Fade atoms and bonds by depth in the perspective view (Alt+D).
    bool ignoreValenceWarning = false;
    bool hideAutoStereo = false;
};

struct Bond {
    uint32_t id = 0;
    uint32_t atomA = 0;
    uint32_t atomB = 0;
    BondOrder order = BondOrder::Single;
    BondStereo stereo = BondStereo::Plain;
    DoubleBondAlign doubleAlign = DoubleBondAlign::Auto;
    std::string stereoLabel; // Legacy fallback; active alkene (E)/(Z) descriptors live as linked TextCaptions!
    std::optional<float> customLineWidthPt;
    std::optional<ColorRGBA> customColor;
    std::optional<ColorRGBA> highlightColor; // Fluorescent marker ribbon behind bond skeleton!
    int zLayer = 0; // Higher zLayer stays continuous in front when two single bonds cross in 3D!
    bool hideAutoStereo = false;

    bool hasSolidWideStroke() const {
        return stereo == BondStereo::Bold || stereo == BondStereo::BoldAndThinDouble ||
               (order == BondOrder::Single &&
                (stereo == BondStereo::SolidWedge || stereo == BondStereo::SolidWedgeRev));
    }
};

struct StyleSheet;

struct SolidBondGeometry {
    struct Strip {
        Vec2 a, b;
        float halfA, halfB;
    };
    std::vector<Strip> strips;
    std::vector<std::vector<Vec2>> joins;
    std::vector<std::pair<Vec2, Vec2>> companion;
};

struct ReactionArrow {
    uint32_t id = 0;
    Vec2 p0{};
    Vec2 p1{};
    Vec2 p2{};
    Vec2 p3{};
    ArrowKind kind = ArrowKind::Straight;
    StrokePattern pattern = StrokePattern::Solid;
    ArrowTipStyle startTip = ArrowTipStyle::None;
    ArrowTipStyle endTip = ArrowTipStyle::Full;
    float headScale = 1.0f;    // Scalable arrowhead multiplier (0.35 .. 4.50; adjusted via Top Bar or dragging barb wing!)
    float arcAngleRad = 0.0f;  // Central sweep angle (π/2, 2π/3, π, 3π/2) when kind == ArrowKind::CircularArc
    bool arcFlip = false;      // Flips circular arc to opposite side of chord (Shift during drag)
    uint8_t pusherDots = 0;    // 0 = none, 1 = single radical dot (•), 2 = electron-pair dots (••) at p0
    std::optional<float> customLineWidthPt;
    std::optional<ColorRGBA> customColor;

    static void syncTipsFromKind(ReactionArrow& a) {
        a.startTip = ArrowTipStyle::None;
        a.endTip = ArrowTipStyle::Full;
        if (a.kind == ArrowKind::SmoothCurve) a.endTip = ArrowTipStyle::None;
        else if (a.kind == ArrowKind::Resonance) { a.startTip = ArrowTipStyle::Full; a.endTip = ArrowTipStyle::Full; }
        else if (a.kind == ArrowKind::BezierFishhookLeft) a.endTip = ArrowTipStyle::FishhookLeft;
        else if (a.kind == ArrowKind::BezierFishhookRight) a.endTip = ArrowTipStyle::FishhookRight;
        else if (a.kind == ArrowKind::Retrosynthetic || a.kind == ArrowKind::HollowBlock) a.endTip = ArrowTipStyle::HollowOpen;
    }

    static ReactionArrow makeStraight(uint32_t id, Vec2 start, Vec2 end, ArrowKind kind = ArrowKind::Straight) {
        ReactionArrow a;
        a.id = id;
        a.p0 = start;
        a.p1 = start + (end - start) * (1.0f / 3.0f);
        a.p2 = start + (end - start) * (2.0f / 3.0f);
        a.p3 = end;
        a.kind = kind;
        syncTipsFromKind(a);
        return a;
    }

    static ReactionArrow makeCurved(uint32_t id, Vec2 start, Vec2 end, float archHeightPt, ArrowKind kind = ArrowKind::BezierFull) {
        ReactionArrow a;
        a.id = id;
        Vec2 d = end - start;
        Vec2 n = d.normalized().perp() * archHeightPt;
        a.p0 = start;
        a.p1 = start + d * 0.28f + n;
        a.p2 = start + d * 0.72f + n;
        a.p3 = end;
        a.kind = kind;
        syncTipsFromKind(a);
        return a;
    }

    static ReactionArrow makeCircularArc(uint32_t id, Vec2 start, Vec2 end, float sweepRad,
                                         bool withArrowHead = true, bool flipSide = false) {
        ReactionArrow a;
        a.id = id;
        a.p0 = start;
        a.p3 = end;
        a.kind = ArrowKind::CircularArc;
        a.arcAngleRad = sweepRad;
        a.arcFlip = flipSide;
        a.startTip = ArrowTipStyle::None;
        a.endTip = withArrowHead ? ArrowTipStyle::Full : ArrowTipStyle::None;
        CircularArcGeom cg = computeChordCircularArc(start, end, sweepRad, flipSide);
        if (cg.valid) {
            float midAng = cg.startAngleRad + cg.signedSweepRad * 0.5f;
            Vec2 apex = cg.center + Vec2{std::cos(midAng), std::sin(midAng)} * cg.radius;
            a.p1 = start * 0.5f + apex * 0.5f;
            a.p2 = end * 0.5f + apex * 0.5f;
        } else {
            a.p1 = start + (end - start) * (1.0f / 3.0f);
            a.p2 = start + (end - start) * (2.0f / 3.0f);
        }
        return a;
    }

    static void syncCircularArcControls(ReactionArrow& a) {
        if (a.kind != ArrowKind::CircularArc) return;
        CircularArcGeom cg = computeChordCircularArc(a.p0, a.p3, a.arcAngleRad, a.arcFlip);
        if (cg.valid) {
            float midAng = cg.startAngleRad + cg.signedSweepRad * 0.5f;
            Vec2 apex = cg.center + Vec2{std::cos(midAng), std::sin(midAng)} * cg.radius;
            a.p1 = a.p0 * 0.5f + apex * 0.5f;
            a.p2 = a.p3 * 0.5f + apex * 0.5f;
        } else {
            a.p1 = a.p0 + (a.p3 - a.p0) * (1.0f / 3.0f);
            a.p2 = a.p0 + (a.p3 - a.p0) * (2.0f / 3.0f);
        }
    }

    bool isLinear() const {
        if (kind == ArrowKind::CircularArc) return false;
        return distPointToSegment(p1, p0, p3) < 0.25f && distPointToSegment(p2, p0, p3) < 0.25f;
    }
};

// Fill styles for closed pen curves and rings (CDXML FillType and ColoredMolecularArea).
//   None   - no fill (pen curves only)
//   Solid  - uniform fill color.
//   Shaded - upper-left highlight blending into the rim color.
//   Faded  - white center blending into the rim color.
enum class FillStyle : uint8_t { None = 0, Solid = 1, Shaded = 2, Faded = 3 };

// Arbitrary Freehand / Multi-Point Catmull-Rom Spline or Polyline Curve
// Supports independent Start Arrowhead, End Arrowhead (or Both!), Solid/Dashed/Dotted/Wavy stroke, Width & Color!
struct PenCurve {
    uint32_t id = 0;
    std::vector<Vec2> anchors;
    bool smoothSpline = true;
    bool closed = false;
    StrokePattern pattern = StrokePattern::Solid;
    ArrowTipStyle startTip = ArrowTipStyle::None;
    ArrowTipStyle endTip = ArrowTipStyle::None;
    float headScale = 1.0f; // Scalable arrowhead multiplier (0.35 .. 4.50)
    float lineWidthPt = 0.65f;
    ColorRGBA color = ColorRGBA::fromHex(0x111111);
    // Closed-shape fill (0.6.0). A filled curve is always rendered as a closed outline.
    FillStyle fill = FillStyle::None;
    std::optional<ColorRGBA> fillColor; // nullopt -> use the stroke color
    bool hideOutline = false;           // Suppress the outline when the fill alone defines the visible shape.
};

struct FrameBox {
    uint32_t id = 0;
    Rect2D rect{};
    BoxShapeKind shapeKind = BoxShapeKind::RoundedRect;
    BoxVisualStyle visualStyle = BoxVisualStyle::Dashed;
    float cornerRadiusPt = 3.0f;
    float lineWidthPt = 0.65f;
    StrokePattern pattern = StrokePattern::Dashed;
    bool dashed = true;
    ColorRGBA borderColor = ColorRGBA::fromHex(0x334155, 1.0f);
    std::optional<ColorRGBA> fillColor;
};

struct BracketAnnotation {
    uint32_t id = 0;
    Rect2D rect{};
    BracketStyle style = BracketStyle::Square;
    std::string topRightSuperscript;  // e.g. "‡" (transition state), "+", "2-"
    std::string bottomRightSubscript; // e.g. "n" (polymer repeat unit)
    float lineWidthPt = 0.65f;
    ColorRGBA color = ColorRGBA::fromHex(0x111111);
};

struct ChemSymbolAnnotation {
    uint32_t id = 0;
    Vec2 pos{};
    ChemSymbolKind kind = ChemSymbolKind::PlusCircle;
    uint32_t attachedAtomId = 0;
    Vec2 offsetFromAtom{0.0f, -9.0f};
    int16_t attachedElementOccurrence = -1; // -1 = whole atom; >= 0 = occurrence index of attachedElementSymbol
    std::string attachedElementSymbol;      // Element symbol (e.g., "I", "H", "N") for stable element re-targeting
    Vec2 attachedElementRelOffsetPt{};      // Offset relative to the targeted element's center
    bool attachedLabelWasReversed = false;  // Tracks bidirectional condensed-group reversal (e.g., COOH <-> HOOC)
    float angleRad = 0.0f;
    float sizePt = 9.5f;       // Scalable symbol size (adjust via Font Size spinbox or corner resize handles!)
    float lineWidthPt = 0.65f; // Scalable stroke thickness
    ColorRGBA color = ColorRGBA::fromHex(0x111111);
};

struct TextCaption {
    uint32_t id = 0;
    Vec2 pos{};
    std::string text;
    std::string fontFamily; // Empty -> inherit StyleSheet::fontFamily
    float fontSizePt = 9.5f;
    float angleRad = 0.0f; // Arbitrary 2D text-box rotation in radians (top rotation handle + Shift 15° snap!)
    float wrapWidthPt = 0.0f; // <= 0: auto width (no soft wrap); > 0: word-wrap box width in pt
    float boxHeightPt = 0.0f; // <= 0: auto height; > 0: minimum editable box height in pt
    bool bold = false;
    bool italic = false;
    TextScriptMode scriptMode = TextScriptMode::Normal;
    bool autoFormulaSubscript = true;
    ColorRGBA color = ColorRGBA::fromHex(0x111111);
    CaptionOwnerKind ownerKind = CaptionOwnerKind::None;
    uint32_t ownerId = 0;
    Vec2 localOffsetPt{0.0f, 0.0f};
    bool isAutoText = false;
    bool hasCustomOffset = false;
};

struct RingFill {
    uint32_t id = 0;
    std::vector<uint32_t> atomIds;
    ColorRGBA color = ColorRGBA::fromHex(0xBAE6FD, 0.55f);
    FillStyle style = FillStyle::Solid; // Solid flat tint, or Shaded / Faded ring "shadow" (0.6.0)
};

// One opaque layer of a gradient fill approximation (outer layers first).
struct ShadeLayer {
    std::vector<Vec2> poly;
    ColorRGBA color{};
};
// Builds the shared layered approximation of a Shaded / Faded fill used identically by the GPU scene, the
// QPainter export path and SVG / PDF output: the outline is scaled towards a focal point in `layers` steps and
// each step is an opaque color between white (focal point) and `base` (rim).
// Solid / None return an empty vector (callers draw flat fills themselves).
std::vector<ShadeLayer> buildShadedFillLayers(const std::vector<Vec2>& outline, ColorRGBA base, FillStyle style, int layers = 28);
// Closed outline of a pen curve used for its fill (sampled spline / polyline, without the duplicate end point)
std::vector<Vec2> penCurveFillOutline(const PenCurve& curve);
bool pointInPolygon(const std::vector<Vec2>& poly, Vec2 p);

// #34 Atomic, Hybrid & Bonding Molecular Orbitals (10 orbital families, 34 Open / Shaded / Filled variants!)
struct OrbitalAnnotation {
    uint32_t id = 0;
    Vec2 center{};
    OrbitalKind kind = OrbitalKind::PLobeDumbbell;
    float angleRad = -kPi * 0.5f; // Default vertical orbital axis
    float lengthPt = 22.0f;       // Lobe length from nodal nucleus
    bool shaded = true;           // true = 3D smooth specular/shadow gradient on active phase lobes!
    uint8_t phaseMask = 0x01;     // Bitmask of active-phase lobes/collars (0x00 = all open/unshaded)
    ColorRGBA posColor = ColorRGBA::fromHex(0x1E293B, 0.88f); // Active phase ink/shade color
    ColorRGBA negColor = ColorRGBA::fromHex(0xFFFFFF, 0.98f); // Open / opposite phase color
    ColorRGBA outlineColor = ColorRGBA::fromHex(0x1E293B, 1.0f);
};

// #37 Interactive TLC (Thin-Layer Chromatography) Silica Plate Widget
struct TlcSpot {
    int laneIndex = 0;       // 0 .. numLanes-1
    float rf = 0.45f;        // Retention factor Rf in [0.00, 1.00]
    float radiusPt = 3.2f;
    float tailing = 0.0f;    // >0 elongates spot downward for realistic silica tailing
    bool hollowUv = false;   // UV-254 outline vs stained solid spot
    bool showRf = true;      // Per-spot Rf label toggle
    ColorRGBA color = ColorRGBA::fromHex(0x1E3A8A, 0.88f);
    uint32_t id = 0;
    int rfDecimals = 2;
};

struct TlcPlateAnnotation {
    uint32_t id = 0;
    Rect2D rect{};
    int numLanes = 3;
    float baselineRatio = 0.86f;     // Fraction from top (near bottom)
    float solventFrontRatio = 0.12f; // Fraction from top (near top)
    bool showRfLabels = true;
    std::string eluentText;          // Optional eluent header e.g. "PE / EtOAc = 4:1"
    std::vector<std::string> laneCaptions = {"SM", "Co", "Rxn"};
    std::vector<TlcSpot> spots;
};

// Immutable shared raster payload for embedded canvas images (zero-copy across Undo snapshots).
struct CanvasImageBlob {
    std::string format;                 // Primary encoded format: "PNG" or "JPEG" (empty if opaque external-only blob)
    std::vector<uint8_t> encodedBytes;  // Complete encoded file bytes
    uint32_t pixelWidth = 0;
    uint32_t pixelHeight = 0;
    uint64_t contentHash = 0;           // 64-bit FNV-1a fast key
    std::string sha256Hex;              // Collision-free strong digest of primary image bytes
    std::string metadataDigestHex;      // Cached SHA-256 over format + sha256Hex + preserved raw attrs + preserved tags
    std::vector<std::pair<std::string, std::string>> preservedCdxmlNamespaces; // (prefix, uri) needed by prefixed attrs
    std::vector<std::pair<std::string, std::string>> preservedCdxmlRawAttrs; // Alternate binary attrs (GIF/TIFF/BMP/EMF/PICT/OLE)
    std::vector<std::string> preservedObjectTagsXml;
};

struct CanvasImageAnnotation {
    uint32_t id = 0;
    Rect2D rect{};                      // BoundingBox in document pt (left, top, right, bottom)
    float rotationDeg = 0.0f;           // Clockwise degrees (CDXML RotationAngle / 65536.0)
    float opacity = 1.0f;               // 0..1
    int16_t zOrder = -1;                // <= 0 renders behind chemistry (above page sheets); > 0 renders above chemistry
    bool lockAspectRatio = true;
    std::shared_ptr<const CanvasImageBlob> blob;
    std::optional<ColorRGBA> customColor;
    std::optional<ColorRGBA> customBgColor;

    // Shared visibility predicate used by QPainter, Vulkan batching, and SpatialIndex hit-testing.
    bool isVisuallyDrawable() const {
        return blob && !blob->encodedBytes.empty() && rect.isValid() &&
               std::clamp(opacity, 0.0f, 1.0f) > 1e-4f;
    }

    Rect2D rotatedWorldBounds() const {
        if (!rect.isValid()) return rect;
        if (std::abs(rotationDeg) < 1e-3f) return rect;
        const Vec2 c = rect.center();
        const float rad = rotationDeg * 3.1415926535f / 180.0f;
        const float cs = std::cos(rad);
        const float sn = std::sin(rad);
        const Vec2 corners[4] = {
            {rect.minX, rect.minY}, {rect.maxX, rect.minY},
            {rect.maxX, rect.maxY}, {rect.minX, rect.maxY}
        };
        Rect2D out{1e9f, 1e9f, -1e9f, -1e9f};
        for (const Vec2& p : corners) {
            Vec2 d = p - c;
            out.include({c.x + d.x * cs - d.y * sn, c.y + d.x * sn + d.y * cs});
        }
        return out;
    }

    bool containsWorldPoint(Vec2 pt, float marginPt = 0.0f) const {
        if (!rect.isValid()) return false;
        Vec2 local = pt;
        if (std::abs(rotationDeg) >= 1e-3f) {
            const Vec2 c = rect.center();
            const float rad = -rotationDeg * 3.1415926535f / 180.0f;
            const float cs = std::cos(rad);
            const float sn = std::sin(rad);
            Vec2 d = pt - c;
            local = {c.x + d.x * cs - d.y * sn, c.y + d.x * sn + d.y * cs};
        }
        return rect.expanded(marginPt).contains(local);
    }
};

// Unified Multi-Object Selection Set (Atoms, Bonds, Arrows, Curves, Boxes, Brackets, Captions, Symbols, Orbitals, TLC, Images)
struct GraphSelectionSet {
    std::unordered_set<uint32_t> atoms;
    std::unordered_set<uint32_t> bonds;
    std::unordered_set<uint32_t> arrows;
    std::unordered_set<uint32_t> curves;
    std::unordered_set<uint32_t> boxes;
    std::unordered_set<uint32_t> brackets;
    std::unordered_set<uint32_t> captions;
    std::unordered_set<uint32_t> symbols;
    std::unordered_set<uint32_t> orbitals;
    std::unordered_set<uint32_t> tlcPlates;
    std::unordered_set<uint32_t> stoichiometryTables;
    std::unordered_set<uint32_t> images;

    bool empty() const {
        return atoms.empty() && bonds.empty() && arrows.empty() && curves.empty() &&
               boxes.empty() && brackets.empty() && captions.empty() && symbols.empty() &&
               orbitals.empty() && tlcPlates.empty() && stoichiometryTables.empty() &&
               images.empty();
    }

    void clear() {
        atoms.clear(); bonds.clear(); arrows.clear(); curves.clear();
        boxes.clear(); brackets.clear(); captions.clear(); symbols.clear();
        orbitals.clear(); tlcPlates.clear(); stoichiometryTables.clear();
        images.clear();
    }
};

struct MoleculeComponent {
    std::vector<uint32_t> atomIds;
    std::vector<uint32_t> bondIds;
    Vec2 centroid{};
};

struct ChemicalRotationPlan {
    Vec2 pivotPt{};
    uint32_t hingeAtomId = 0;           // Non-zero when rotating around a chemical hinge atom!
    std::vector<uint32_t> movingAtoms;  // Excludes stationary hinge atom so adjacent rings NEVER deform!
};

struct FormulaStats {
    std::string hillFormula;
    double molecularWeight = 0.0;
    double exactMass = 0.0;          // Monoisotopic HRMS exact mass!
    std::string elementalAnalysis;   // e.g. "C, 79.97; H, 6.71; O, 13.32"
    size_t atomCount = 0;
};

struct DashedCurvePieces {
    std::vector<std::vector<Vec2>> dashes; // Exact cumulative arc-length sub-polylines for Dashed
    std::vector<Vec2> dots;                // Exact cumulative arc-length centers for Dotted
};

struct BracketMetrics {
    float x0 = 0.0f;
    float y0 = 0.0f;
    float x1 = 0.0f;
    float y1 = 0.0f;
    float ym = 0.0f;
    float squareLipPt = 4.0f;
    float roundBowPt = 4.0f;
    float curlHalfDepthPt = 3.0f;
    float curlCornerRadiusPt = 3.5f;
};

struct BracketContours {
    std::vector<Vec2> leftPoly;
    std::vector<Vec2> rightPoly;
};

bool isPointInsidePolygon(Vec2 pt, const std::vector<Vec2>& poly);
std::vector<Vec2> simplifyPolylineRDP(const std::vector<Vec2>& rawPts, float epsilonPt);
std::vector<Vec2> samplePenCurvePolyline(const PenCurve& curve, int subdivisionsPerSpan = 32);
std::vector<Vec2> trimPolylineForArrowTips(const std::vector<Vec2>& poly,
                                           float trimStartLenPt,
                                           float trimEndLenPt,
                                           Vec2* outStartOutwardDir = nullptr,
                                           Vec2* outEndOutwardDir = nullptr);
DashedCurvePieces computeArcLengthPatternPieces(const std::vector<Vec2>& poly,
                                                bool closedLoop,
                                                StrokePattern pattern,
                                                float lineWidthPt);
BracketMetrics computeBracketMetrics(const BracketAnnotation& br);
BracketContours buildBracketContours(const BracketAnnotation& br, int curveSegments = 14);

class ChemGraph {
public:
    ChemGraph() = default;

    void clear();
    void reserve(size_t numAtoms, size_t numBonds);

    const std::vector<Atom>& atoms() const { return atoms_; }
    const std::vector<Bond>& bonds() const { return bonds_; }
    const std::vector<ReactionArrow>& arrows() const { return arrows_; }
    const std::vector<PenCurve>& curves() const { return curves_; }
    const std::vector<FrameBox>& boxes() const { return boxes_; }
    const std::vector<BracketAnnotation>& brackets() const { return brackets_; }
    const std::vector<ChemSymbolAnnotation>& symbols() const { return symbols_; }
    const std::vector<TextCaption>& captions() const { return captions_; }
    const std::vector<RingFill>& ringFills() const { return ringFills_; }
    const std::vector<OrbitalAnnotation>& orbitals() const { return orbitals_; }
    const std::vector<TlcPlateAnnotation>& tlcPlates() const { return tlcPlates_; }
    const std::vector<StoichiometryTableAnnotation>& stoichiometryTables() const { return stoichiometryTables_; }
    const std::vector<CanvasImageAnnotation>& images() const { return images_; }

    const Atom* findAtom(uint32_t id) const;
    Atom* findAtomMutable(uint32_t id);
    const Bond* findBond(uint32_t id) const;
    Bond* findBondMutable(uint32_t id);
    const ReactionArrow* findArrow(uint32_t id) const;
    ReactionArrow* findArrowMutable(uint32_t id);
    const PenCurve* findCurve(uint32_t id) const;
    PenCurve* findCurveMutable(uint32_t id);
    const FrameBox* findBox(uint32_t id) const;
    FrameBox* findBoxMutable(uint32_t id);
    const BracketAnnotation* findBracket(uint32_t id) const;
    BracketAnnotation* findBracketMutable(uint32_t id);
    const ChemSymbolAnnotation* findSymbol(uint32_t id) const;
    ChemSymbolAnnotation* findSymbolMutable(uint32_t id);
    const TextCaption* findCaption(uint32_t id) const;
    TextCaption* findCaptionMutable(uint32_t id);
    const RingFill* findRingFill(uint32_t id) const;
    RingFill* findRingFillMutable(uint32_t id);
    const OrbitalAnnotation* findOrbital(uint32_t id) const;
    OrbitalAnnotation* findOrbitalMutable(uint32_t id);
    const TlcPlateAnnotation* findTlcPlate(uint32_t id) const;
    TlcPlateAnnotation* findTlcPlateMutable(uint32_t id);
    const StoichiometryTableAnnotation* findStoichiometryTable(uint32_t id) const;
    StoichiometryTableAnnotation* findStoichiometryTableMutable(uint32_t id);
    const CanvasImageAnnotation* findImage(uint32_t id) const;
    CanvasImageAnnotation* findImageMutable(uint32_t id);

    const Bond* findBondBetween(uint32_t atomA, uint32_t atomB) const;
    Bond* findBondBetweenMutable(uint32_t atomA, uint32_t atomB);

    uint32_t addAtom(Vec2 pos, uint8_t atomicNumber = 6);
    uint32_t addOrMergeAtom(Vec2 pos, float mergeRadiusPt, uint8_t atomicNumber = 6);
    uint32_t addBond(uint32_t atomA, uint32_t atomB,
                     BondOrder order = BondOrder::Single,
                     BondStereo stereo = BondStereo::Plain);
    uint32_t addArrow(const ReactionArrow& arrowTemplate);
    uint32_t addCurve(const PenCurve& curveTemplate);
    uint32_t addBox(const FrameBox& boxTemplate);
    uint32_t addBracket(const BracketAnnotation& bracketTemplate);
    uint32_t addSymbol(const ChemSymbolAnnotation& symTemplate);
    uint32_t addCaption(const TextCaption& capTemplate);
    // `style`: nullopt keeps the style of an existing fill (new fills start Solid)
    uint32_t setOrUpdateRingFill(const std::vector<uint32_t>& ringAtoms, ColorRGBA color, std::optional<FillStyle> style = std::nullopt);
    uint32_t addOrbital(const OrbitalAnnotation& orbTemplate);
    uint32_t addTlcPlate(const TlcPlateAnnotation& tlcTemplate);
    uint32_t addStoichiometryTable(const StoichiometryTableAnnotation& tableTemplate);
    uint32_t addImage(const CanvasImageAnnotation& imageTemplate);

    bool removeAtom(uint32_t atomId);
    bool removeBond(uint32_t bondId);
    bool removeArrow(uint32_t arrowId);
    bool removeCurve(uint32_t curveId);
    bool removeBox(uint32_t boxId);
    bool removeBracket(uint32_t bracketId);
    bool removeSymbol(uint32_t symId);
    bool removeCaption(uint32_t capId);
    bool removeRingFill(uint32_t ringFillId);
    bool removeOrbital(uint32_t orbId);
    bool removeTlcPlate(uint32_t tlcId);
    bool removeStoichiometryTable(uint32_t tableId);
    bool removeImage(uint32_t imageId);

    std::vector<uint32_t> neighborAtoms(uint32_t atomId) const;
    std::vector<uint32_t> incidentBonds(uint32_t atomId) const;
    int bondOrderSum(uint32_t atomId) const;
    uint32_t resolveSymbolHostAtomId(const ChemSymbolAnnotation& sym) const;
    int effectiveAtomCharge(uint32_t atomId) const;
    int effectiveAtomRadicalElectrons(uint32_t atomId) const;
    void ensureSymbolBindingCache() const;
    int implicitHydrogens(uint32_t atomId) const;
    bool hasValenceWarning(uint32_t atomId) const;

    struct AtomAnchorLayout {
        AtomLabelAlign align = AtomLabelAlign::Center;
        int anchorPlainStart = -1; // >= 0: 0-based Unicode codepoint index in stripChemMarkup(outText)
        int anchorPlainLen = 1;    // Codepoint length of covalently bonded element token (1 for B/C/N/O, 2 for Si/Mg/Sn)
        int8_t stackedHydrogenSide = 0; // -1 above the element, +1 below, 0 inline
        std::string stackedHydrogenMarkup;
        bool reversedBidirectional = false; // True when a bidirectional group (e.g. COOH -> HOOC) was reversed for display

        Vec2 stackedHydrogenCenter(Vec2 atomPos, float fontSizePt) const {
            return {atomPos.x, atomPos.y + stackedHydrogenSide * fontSizePt};
        }
    };

    bool formatAtomLabel(uint32_t atomId,
                         std::string& outText,
                         AtomLabelAlign* outAlign = nullptr,
                         AtomAnchorLayout* outAnchor = nullptr) const;
    std::string editableAtomInitialMarkup(uint32_t atomId) const;
    FormulaStats computeFormulaAndWeight(const std::unordered_set<uint32_t>& subsetAtoms = {}) const;
    uint32_t allocateTlcSpotId() { bumpRevision(); return nextTlcSpotId_++; }
    static Vec2 arrowAnchorMidpoint(const ReactionArrow& ar) {
        if (ar.kind == ArrowKind::CircularArc && ar.arcAngleRad > 0.05f) {
            CircularArcGeom cg = computeChordCircularArc(ar.p0, ar.p3, ar.arcAngleRad, ar.arcFlip);
            if (cg.valid) {
                float midAng = cg.startAngleRad + cg.signedSweepRad * 0.5f;
                return cg.center + Vec2{std::cos(midAng), std::sin(midAng)} * cg.radius;
            }
        }
        return ar.isLinear() ? ((ar.p0 + ar.p3) * 0.5f) : evalCubicBezier(ar.p0, ar.p1, ar.p2, ar.p3, 0.5f);
    }

    static std::string formatCipRichMarkup(const std::string& plainCip);
    const TextCaption* findStereoCaptionForAtom(uint32_t atomId) const;
    TextCaption* findStereoCaptionForAtomMutable(uint32_t atomId);
    const TextCaption* findStereoCaptionForBond(uint32_t bondId) const;
    TextCaption* findStereoCaptionForBondMutable(uint32_t bondId);
    Vec2 defaultStereoAtomCaptionPos(uint32_t atomId, float fontSizePt, std::string_view markupText) const;
    Vec2 defaultStereoBondCaptionPos(uint32_t bondId, float fontSizePt, std::string_view markupText) const;
    uint32_t setAtomStereoCaption(uint32_t atomId, const std::string& plainCip, float fontSizePt,
                                  ColorRGBA defaultColor = ColorRGBA::fromHex(0x0369A1));
    uint32_t setBondStereoCaption(uint32_t bondId, const std::string& plainCip, float fontSizePt,
                                  ColorRGBA defaultColor = ColorRGBA::fromHex(0x0369A1));
    void syncOwnedCaptions(const std::unordered_set<uint32_t>& movedAtomIds = {},
                           const std::unordered_set<uint32_t>& movedArrowIds = {},
                           const std::unordered_set<uint32_t>& alreadyMovedCaptionIds = {});

    MoleculeComponent connectedComponent(uint32_t seedAtomId) const;
    std::vector<MoleculeComponent> allConnectedComponents() const;

    // Select a pivot for fragment rotation while protecting bonds at the selection boundary.
    ChemicalRotationPlan computeChemicalRotationPlan(const std::unordered_set<uint32_t>& selectedAtoms) const;

    void translateAtoms(const std::vector<uint32_t>& atomIds, Vec2 delta);
    void translateSelection(const GraphSelectionSet& sel, Vec2 delta);
    void scaleSelection(const GraphSelectionSet& sel, Vec2 pivot, float scaleFactor);
    void transformAllObjects(Vec2 srcCenter, float scaleX, float scaleY, float rotRad, Vec2 dstCenter);
    void rotateAtoms(const std::vector<uint32_t>& atomIds, Vec2 pivot, float radians,
                     const std::unordered_set<uint32_t>* excludeSymbolIds = nullptr);
    void scaleAtoms(const std::vector<uint32_t>& atomIds, Vec2 pivot, float scaleFactor,
                    const std::unordered_set<uint32_t>* excludeSymbolIds = nullptr);
    void tiltPerspectiveY(const std::vector<uint32_t>& atomIds, float yScaleFactor,
                          const std::unordered_set<uint32_t>* excludeSymbolIds = nullptr);
    void flipAtomsHorizontal(const std::vector<uint32_t>& atomIds, float mirrorX,
                             const std::unordered_set<uint32_t>* excludeSymbolIds = nullptr);
    void flipAtomsVertical(const std::vector<uint32_t>& atomIds, float mirrorY,
                           const std::unordered_set<uint32_t>* excludeSymbolIds = nullptr);

    ChemGraph extractSubgraph(const GraphSelectionSet& sel) const;
    ChemGraph extractSubgraph(const std::vector<uint32_t>& selectedAtoms,
                              uint32_t selectedArrowId = 0,
                              uint32_t selectedBoxId = 0,
                              uint32_t selectedCurveId = 0) const;
    GraphSelectionSet mergeSubgraphWithSelection(const ChemGraph& sub, Vec2 offsetPt);
    std::vector<uint32_t> mergeSubgraph(const ChemGraph& sub, Vec2 offsetPt);
    Rect2D computeBounds(const StyleSheet* style = nullptr, bool globalAutoSubscript = true) const;
    bool hasAnyDrawableContent() const;
    bool hasContentInRect(const Rect2D& rect, const StyleSheet* style = nullptr) const;

    std::vector<uint32_t> findSmallestRingContainingPoint(Vec2 posPt) const;
    std::vector<uint32_t> findSmallestRingForBond(uint32_t bondId) const;
    std::vector<std::vector<uint32_t>> findAromaticSixRings() const;
    bool toggleAromaticCircleForRing(const std::vector<uint32_t>& ringAtoms);

    std::vector<Vec2> preferredSproutDirections(uint32_t fromAtomId, BondOrder newOrder = BondOrder::Single) const;
    Vec2 computeSproutDirection(uint32_t fromAtomId,
                                std::optional<Vec2> cursorHintPt = std::nullopt,
                                BondOrder newOrder = BondOrder::Single) const;
    uint32_t sproutBond(uint32_t fromAtomId,
                        BondOrder order,
                        float bondLengthPt,
                        BondStereo stereo = BondStereo::Plain,
                        std::optional<Vec2> cursorHintPt = std::nullopt);

    std::vector<uint32_t> sproutRingFromAtom(uint32_t fromAtomId, int ringSize, bool aromatic, float bondLengthPt);
    std::vector<uint32_t> fuseRingOnBond(uint32_t bondId, int ringSize, bool aromatic);
    std::vector<uint32_t> addStandaloneRing(Vec2 center, int ringSize, bool aromatic, float bondLengthPt);
    std::vector<uint32_t> addChairCyclohexane(Vec2 center, bool flipOrientation, float bondLengthPt);

    // #33 Acyclic Zig-Zag Carbon Chain Generator (returns chain vertices [0..N-1])
    static std::vector<Vec2> previewAcyclicChainPoints(Vec2 startPt, Vec2 endPt, float bondLengthPt);
    std::vector<uint32_t> addAcyclicChain(uint32_t startAtomId, Vec2 startPt, Vec2 endPt, float bondLengthPt);

    // #35 Newman (Staggered / Eclipsed with back-disc occlusion) & Sawhorse & Bridged Norbornane / Indole Templates!
    std::vector<uint32_t> addNewmanProjection(Vec2 center, bool eclipsed, float bondLengthPt);
    std::vector<uint32_t> addSawhorseProjection(Vec2 center, float bondLengthPt);
    std::vector<uint32_t> addNorbornaneTemplate(Vec2 center, float bondLengthPt);
    std::vector<uint32_t> addIndoleTemplate(Vec2 center, float bondLengthPt);

    // #36 3D Bond Crossing Gap Segments (returns 1 or more non-overlapping sub-segments for `bondId`)
    void ensureBondSpatialGrid() const;
    std::vector<std::pair<Vec2, Vec2>> computeBondVisibleSegmentsWithCrossingGaps(
        uint32_t bondId, Vec2 clippedStart, Vec2 clippedEnd, float gapRadiusPt = 3.2f) const;

    // #41 Mass Spec Fragmentation Slash across a Bond (adds cleavage curve + m/z fragment captions!)
    bool applyMassFragmentationSlash(Vec2 slashStart, Vec2 slashEnd, std::string* outSummary = nullptr);

    // #42 Bidirectional Functional-Group Nickname Expansion & Contraction!
    bool expandNicknameAtom(uint32_t atomId, float bondLengthPt);
    size_t expandAllNicknames(float bondLengthPt = 14.4f);
    bool contractSelectionToNickname(const std::unordered_set<uint32_t>& selectedAtoms, const std::string& nickname);

    float computeDoubleBondSide(uint32_t bondId) const;
    SolidBondGeometry solidBondGeometry(const Bond& bond, const StyleSheet& style,
                                        float clipA, float clipB, float lineWidth) const;

    // Miter the end of a single bond where it meets a centered double bond.
    Vec2 adjustSingleBondEndpointForCenteredDouble(uint32_t singleBondId,
                                                   uint32_t atAtomId,
                                                   Vec2 basePos,
                                                   float doubleBondSpacingPt) const;
    void computeCenteredDoubleBondEndpoints(uint32_t bondId,
                                            Vec2 pA, Vec2 pB,
                                            float clipA, float clipB,
                                            float doubleBondSpacingPt,
                                            Vec2& outPlusA, Vec2& outPlusB,
                                            Vec2& outMinusA, Vec2& outMinusB) const;

    void rescaleBondLengths(const std::vector<uint32_t>& selectedAtoms, float targetBondLengthPt);
    bool setSingleBondLength(uint32_t bondId, float targetLengthPt);

    // 3-Atom Bond Angle (`∠ABC`) Perception & Scaffold-Preserving Adjustment
    bool findSelectedBondAngleTriplet(const std::unordered_set<uint32_t>& selectedAtoms,
                                      uint32_t& outVertexB,
                                      uint32_t& outArmA,
                                      uint32_t& outArmC,
                                      float* outAngleDeg = nullptr) const;
    bool setBondAngleDeg(uint32_t vertexB, uint32_t armA, uint32_t armC, float targetAngleDeg);

    // Front / Back Bond Layering (`置于前层 F2` / `置于后层 F3`) for Complex Natural Products
    void bringBondsToFront(const std::vector<uint32_t>& bondIds);
    void sendBondsToBack(const std::vector<uint32_t>& bondIds);

    // Rotate a structure in 3D, rotate around a bond, or flatten its coordinates to the page.
    void rotate3DPerspective(const std::vector<uint32_t>& movingAtoms,
                             Vec3 pivot3D,
                             float rxRad,
                             float ryRad,
                             float rzRad = 0.0f,
                             bool syncCrossingZLayers = true);
    void rotate3DAroundAxis(const std::vector<uint32_t>& movingAtoms,
                            Vec3 pivot3D,
                            Vec3 axisUnit,
                            float angleRad,
                            bool syncCrossingZLayers = true);
    void syncBondZLayersFrom3D(const std::unordered_set<uint32_t>& scopeAtoms = {});
    void flatten3DPerspective(const std::unordered_set<uint32_t>& scopeAtoms = {});

    // Multi-Center (η^5-Ferrocene / π-Allyl) & Variable (ortho/meta/para) Attachments
    void syncMultiAttachmentNodes();
    uint32_t addMultiCenterAttachment(const std::vector<uint32_t>& hostAtomIds, bool variablePositional = false);

    // Template Attachment-Point Sprouting & Outward Bond-Fusion (`模板接点与并环交互`)
    GraphSelectionSet stampOrFuseTemplate(const ChemGraph& tpl,
                                          uint32_t tplAttachAtomId,
                                          uint32_t tplAttachBondId,
                                          Vec2 targetCanvasPt,
                                          uint32_t targetCanvasAtomId,
                                          uint32_t targetCanvasBondId,
                                          float targetBondLengthPt);
    static ChemGraph previewStampedTemplate(const ChemGraph& canvas,
                                            const ChemGraph& tpl,
                                            uint32_t tplAttachAtomId,
                                            uint32_t tplAttachBondId,
                                            Vec2 targetCanvasPt,
                                            uint32_t targetCanvasAtomId,
                                            uint32_t targetCanvasBondId,
                                            float targetBondLengthPt);

    // Retrosynthetic Disconnection (`✂⇒`) & Stereodefined L/D Peptide Sequence Builder
    bool applyRetrosyntheticDisconnection(Vec2 slashStart, Vec2 slashEnd, std::string* outSummary = nullptr);
    GraphSelectionSet addPeptideSequence(const std::string& sequenceText,
                                         Vec2 startCenter,
                                         float bondLengthPt,
                                         std::string* outError = nullptr);

    void syncAttachedSymbols(const std::string& defaultFontFamily = "Arial",
                             float defaultFontSizePt = 10.0f,
                             bool globalAutoSubscript = true,
                             bool reanchorElements = true,
                             const std::unordered_set<uint32_t>* reanchorOnlyAtoms = nullptr);

    uint64_t revision() const { return revision_; }
    void bumpRevision();
    static uint64_t nextMonotonicRevision();

private:
    void addRingBonds(const std::vector<uint32_t>& ring, bool aromatic);
    void rebuildLookupTables();

    uint32_t nextId_ = 1;
    uint64_t revision_ = 1;

    std::vector<Atom> atoms_;
    std::vector<Bond> bonds_;
    std::vector<ReactionArrow> arrows_;
    std::vector<PenCurve> curves_;
    std::vector<FrameBox> boxes_;
    std::vector<BracketAnnotation> brackets_;
    std::vector<ChemSymbolAnnotation> symbols_;
    std::vector<TextCaption> captions_;
    std::vector<RingFill> ringFills_;
    std::vector<OrbitalAnnotation> orbitals_;
    std::vector<TlcPlateAnnotation> tlcPlates_;
    std::vector<StoichiometryTableAnnotation> stoichiometryTables_;
    std::vector<CanvasImageAnnotation> images_;

    std::unordered_map<uint32_t, size_t> atomIndexById_;
    std::unordered_map<uint32_t, size_t> bondIndexById_;
    std::unordered_map<uint32_t, size_t> arrowIndexById_;
    std::unordered_map<uint32_t, size_t> curveIndexById_;
    std::unordered_map<uint32_t, size_t> boxIndexById_;
    std::unordered_map<uint32_t, size_t> bracketIndexById_;
    std::unordered_map<uint32_t, size_t> symbolIndexById_;
    std::unordered_map<uint32_t, size_t> captionIndexById_;
    std::unordered_map<uint32_t, size_t> ringFillIndexById_;
    std::unordered_map<uint32_t, size_t> orbitalIndexById_;
    std::unordered_map<uint32_t, size_t> tlcPlateIndexById_;
    std::unordered_map<uint32_t, size_t> stoichiometryTableIndexById_;
    std::unordered_map<uint32_t, size_t> imageIndexById_;
    std::unordered_map<uint32_t, std::vector<uint32_t>> adjBonds_;
    uint32_t nextTlcSpotId_ = 1;

    struct LazyBondSpatialGrid {
        static constexpr float kCellSizePt = 48.0f;
        struct CellCoord {
            int32_t cx = 0;
            int32_t cy = 0;
            bool operator==(const CellCoord& o) const noexcept { return cx == o.cx && cy == o.cy; }
        };
        struct CellHash {
            size_t operator()(const CellCoord& c) const noexcept {
                uint64_t ux = static_cast<uint32_t>(c.cx);
                uint64_t uy = static_cast<uint32_t>(c.cy);
                return static_cast<size_t>((ux * 73856093ULL) ^ (uy * 19349663ULL));
            }
        };
        mutable std::mutex mtx;
        mutable std::atomic<uint64_t> readyRev{UINT64_MAX};
        mutable std::unordered_map<CellCoord, std::vector<size_t>, CellHash> cells;

        LazyBondSpatialGrid() = default;
        LazyBondSpatialGrid(const LazyBondSpatialGrid&) noexcept {}
        LazyBondSpatialGrid(LazyBondSpatialGrid&&) noexcept {}
        LazyBondSpatialGrid& operator=(const LazyBondSpatialGrid&) noexcept {
            std::lock_guard<std::mutex> lk(mtx);
            readyRev.store(UINT64_MAX, std::memory_order_release);
            cells.clear();
            return *this;
        }
        LazyBondSpatialGrid& operator=(LazyBondSpatialGrid&&) noexcept {
            std::lock_guard<std::mutex> lk(mtx);
            readyRev.store(UINT64_MAX, std::memory_order_release);
            cells.clear();
            return *this;
        }
    };
    LazyBondSpatialGrid bondGrid_;

    struct LazySymbolBindingCache {
        struct AtomElectronicDelta {
            int chargeSum = 0;
            int radicalElectrons = 0;
        };
        struct Snapshot {
            std::unordered_map<uint32_t, AtomElectronicDelta> byAtom;
            std::unordered_map<uint32_t, uint32_t> hostBySymbol;
        };
        mutable std::mutex mtx;
        mutable std::atomic<uint64_t> readyRev{UINT64_MAX};
        mutable std::shared_ptr<const Snapshot> snapshot;

        LazySymbolBindingCache() = default;
        LazySymbolBindingCache(const LazySymbolBindingCache&) noexcept {}
        LazySymbolBindingCache(LazySymbolBindingCache&&) noexcept {}
        LazySymbolBindingCache& operator=(const LazySymbolBindingCache&) noexcept {
            std::lock_guard<std::mutex> lk(mtx);
            readyRev.store(UINT64_MAX, std::memory_order_release);
            snapshot.reset();
            return *this;
        }
        LazySymbolBindingCache& operator=(LazySymbolBindingCache&&) noexcept {
            std::lock_guard<std::mutex> lk(mtx);
            readyRev.store(UINT64_MAX, std::memory_order_release);
            snapshot.reset();
            return *this;
        }
    };
    LazySymbolBindingCache symbolBindingCache_;

    float medianStandardBondLengthPt() const;
    uint32_t resolveFloatingSymbolHostUncached(
        const ChemSymbolAnnotation& sym,
        float refBondPt,
        const std::unordered_map<uint32_t, LazySymbolBindingCache::AtomElectronicDelta>* accumByAtom,
        float* outBestScore = nullptr,
        float* outSecondBestScore = nullptr) const;
    std::vector<std::pair<uint32_t, uint32_t>> collectResolvedFloatingSymbolsForAtoms(
        const std::unordered_set<uint32_t>& atomSet,
        const std::unordered_set<uint32_t>* excludeSymbolIds = nullptr) const;
};

} // namespace xdc
