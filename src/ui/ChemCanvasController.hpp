// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "I18n.hpp"

#include "../core/ChemGraph.hpp"
#include "../core/PageGrid.hpp"
#include "../core/SpatialIndex.hpp"
#include "../core/StyleSheet.hpp"
#include "../core/UndoStack.hpp"
#include "../gpu/GpuTypes.hpp"
#include "../gpu/SceneBatchBuilder.hpp"
#include "../gpu/SdfGlyphAtlas.hpp"

#include <QByteArray>
#include <QCursor>
#include <QImage>
#include <QObject>
#include <QPoint>
#include <QPointF>
#include <QSize>
#include <QString>
#include <Qt>
#include <optional>
#include <vector>

namespace xdc {

enum class ActiveTool : uint8_t {
    PanCanvas = 0,         // Dedicated 1-finger / left-drag Hand Pan tool (double-click still selects molecule!)
    SelectLasso = 1,       // Select with a freehand lasso or a bond click, or rotate a fragment about its attachment.
    SelectMarquee = 2,     // Rectangular marquee selection (selects atoms, arrows, text boxes, brackets, curves!)
    HighlightMarker = 3,   // Fluorescent highlighter marker (click or brush-sweep over bonds & atom names!)
    PenFreehand = 4,       // Freehand smooth spline curve pen (respects Top-Left Start/End Arrowheads, Width, Dash, Color!)
    PenControlSpline = 5,  // Click-by-click multi-node smooth spline curve (double-click or Enter/Esc finishes)
    DrawBond = 6,          // IUPAC Optimize-Zone sprouting & stereo/TS bond tool
    DrawAcyclicChain = 7,  // #33 Acyclic zig-zag carbon chain drag tool with live C1..C32 badge
    DrawRing = 8,          // Benzene, 3..8 rings, Chair 1/2, Newman Staggered/Eclipsed, Sawhorse, Norbornane, Indole
    ColorRing = 9,         // Ring pastel shading
    DrawArrow = 10,        // Straight / Curved 2e- / 1e- Fishhook / Retrosynthetic / Equilibrium
    DrawFrameBox = 11,     // Dashed / Solid rounded framing box
    DrawBracket = 12,      // Paired square brackets [ ]‡ (transition state) or [ ]n (polymer)
    PlaceSymbol = 13,      // Chemical Symbols: ⊕, ⊖, • (radical), •• (lone pair), ‡ (double dagger)
    DrawOrbital = 14,      // #34 Atomic & hybrid orbitals: p, sp3, d_xy, s
    DrawTlcPlate = 15,     // #37 Interactive TLC silica plate with automatic Rf calculation
    MassFragmentation = 16,// #41 Mass Spec bond cleavage slash + fragment exact m/z
    AtomOrCaptionText = 17,// Click atom/caption or empty space for PPT-style direct in-place text input!
    Eraser = 18,           // Precision click/sweep eraser for atoms, bonds, captions, stereo labels & individual TLC spots
    Perspective3D = 19,    // Rotate the structure freely in 3D or hold Shift to constrain rotation to one axis.
    StampCustomTemplate = 20, // Interactive attachment-atom sprout / outward bond-fusion template stamping!
    RetrosynDisconnect = 21,  // Corey retrosynthetic bond disconnection slash (✂⇒ generating severed precursors!)
    AtomMapping = 22,         // Reaction [1]->[1] atom-to-atom mapping drag tool!
    BondFormingPusher = 23,   // Concerted dual radical fishhook bond-forming electron pusher!
    ReactionStoichiometry = 24 // Marquee-select a reaction scheme to generate an interactive GPU-accelerated stoichiometry table
};

enum class CounterStyle : uint8_t {
    None = 0,
    Arabic123 = 1,      // 1, 2, 3, ...
    RomanIII = 2,       // I, II, III, IV, ...
    AlphaAbc = 3,       // a, b, c, ...
    GreekAlphaBeta = 4  // α, β, γ, δ, ...
};

enum class RingTemplateKind : uint8_t {
    RegularPolygon = 0,
    Chair1 = 1,
    Chair2 = 2,
    NewmanStaggered = 3,
    NewmanEclipsed = 4,
    Sawhorse = 5,
    Norbornane3D = 6, // Showcases automatic 3D crossing bond gap!
    Indole = 7
};

enum class ClipboardCopyFormat : uint8_t {
    SmartTransparentHdAndVector = 0, // Default Ctrl+C: 1200 DPI Transparent PNG + Vector SVG + CDXML
    SvgVectorOnly = 1,               // Pure image/svg+xml for native vector paste in slide and vector editors
    PngTransparent1200Dpi = 2,       // Ultra-HD 1200 DPI transparent-background PNG for dark/colored slides
    PngWhite600Dpi = 3,              // Opaque white-background 600 DPI PNG
    JpgWhite600Dpi = 4,              // Opaque white-background 600 DPI JPEG
    SvgSourceText = 5,               // Raw <svg>...</svg> XML text
    Smiles = 6,                      // Canonical Isomeric SMILES
    InChI = 7,                       // IUPAC InChI
    InChIKey = 8,                    // InChIKey hash for literature search
    MolfileV2000 = 9,                // MDL V2000 .mol connection table text
    XyzCoords = 10,                  // Cartesian XYZ coordinates
    CdxmlSource = 11,                // CDXML document text
    FormulaExactMassEA = 12,         // Formula + MW + HRMS Exact Mass + Elemental Analysis text!
    IupacName = 13                   // Systematic IUPAC Nomenclature string!
};

class ChemCanvasController : public QObject {
    Q_OBJECT
public:
    explicit ChemCanvasController(QObject* parent = nullptr);

    ChemGraph& graph() { return graph_; }
    const ChemGraph& graph() const { return graph_; }
    StyleSheet& style() { return style_; }
    const StyleSheet& style() const { return style_; }
    PageGrid& pages() { return pages_; }
    const PageGrid& pages() const { return pages_; }
    UndoStack& undoStack() { return undo_; }
    const CanvasOverlayState& overlay() const { return overlay_; }
    bool hasUncommittedDrawing() const {
        return buildingMultiNodeSpline_ || overlay_.imageCropActive || dragAction_ != DragAction::None;
    }
    bool hasSaveablePendingSpline() const {
        // Pending spline always keeps one trailing live hover anchor after the clicked points.
        return buildingMultiNodeSpline_ && overlay_.hasPreviewCurve && overlay_.previewCurve.anchors.size() >= 3;
    }
    void commitPendingSplineCurve();

    ActiveTool activeTool() const { return tool_; }
    void setActiveTool(ActiveTool t);
    void setTemporarySpacePan(bool held);

    // Top-Left Stroke, Arrowhead & Fluorescent Highlighter Studio Parameters
    void setActiveStartArrowTip(ArrowTipStyle tip);
    ArrowTipStyle activeStartArrowTip() const { return activeStartTip_; }

    void setActiveEndArrowTip(ArrowTipStyle tip);
    ArrowTipStyle activeEndArrowTip() const { return activeEndTip_; }

    void setActiveStrokePattern(StrokePattern pat);
    StrokePattern activeStrokePattern() const { return activeStrokePattern_; }

    void setSelectionOrGlobalLineWidth(float widthPt);
    float activeStrokeWidthPt() const { return activeStrokeWidthPt_; }

    void setActiveInkColor(ColorRGBA c);
    ColorRGBA activeInkColor() const { return activeInkColor_; }

    void setActiveRingFillColor(ColorRGBA c);
    ColorRGBA activeRingFillColor() const { return activeRingColor_; }
    // Flat / Shaded ("ring shadow") / Faded style used by the ring color tool; also restyles selected filled rings
    void setActiveRingFillStyle(FillStyle st);
    FillStyle activeRingFillStyle() const { return activeRingStyle_; }

    void setActiveHighlightColor(ColorRGBA c, bool applyToSelection = true);
    ColorRGBA activeHighlightColor() const { return activeHighlightColor_; }
    void clearHighlightOnSelection();

    // Local Per-Object Typography, Subscript/Superscript & Symbol/Orbital Sizing (NO forced global override!)
    void setSelectionFontFamily(const std::string& family);
    std::string activeOrSelectedFontFamily() const;

    void setSelectionFontSizeOrScale(float sizePt);
    float activeOrSelectedFontSizePt() const;

    void toggleSelectionBold();
    bool isSelectionBold() const;

    void toggleSelectionItalic();
    bool isSelectionItalic() const;

    void setSelectionScriptMode(TextScriptMode mode);
    TextScriptMode selectionScriptMode() const;

    void setAutoFormulaSubscript(bool enabled);
    bool autoFormulaSubscript() const { return overlay_.autoFormulaSubscript; }

    // Sub-tool setters
    void setBondSubMode(BondOrder order, BondStereo stereo);
    BondOrder bondSubOrder() const { return bondSubOrder_; }
    BondStereo bondSubStereo() const { return bondSubStereo_; }

    void setRingSubMode(int ringSize, bool aromatic, RingTemplateKind tpl = RingTemplateKind::RegularPolygon);
    int ringSubSize() const { return ringSubSize_; }
    bool ringSubAromatic() const { return ringSubAromatic_; }
    RingTemplateKind ringTemplateKind() const { return ringTplKind_; }

    void setArrowSubKind(ArrowKind k);
    void setArrowArcSubMode(float sweepRad,
                            bool withArrowHead = true,
                            StrokePattern linePat = StrokePattern::Solid,
                            bool defaultFlip = false);
    void setArrowPusherSubMode(ArrowKind k, uint8_t pusherDots, bool counterClockwise = false);
    ArrowKind arrowSubKind() const { return arrowSubKind_; }
    float arrowArcSweepRad() const { return arrowArcSweepRad_; }
    bool arrowArcHasHead() const { return arrowArcHasHead_; }
    bool arrowArcFlipDefault() const { return arrowArcFlipDefault_; }
    bool arrowCurveCounterClockwise() const { return arrowCurveCounterClockwise_; }

    void setSelectionOrGlobalArrowHeadScale(float scale);
    float activeOrSelectedArrowHeadScale() const;

    void setBoxDashedMode(bool dashed);
    void setBoxVariant(BoxShapeKind shape, BoxVisualStyle visStyle);
    bool boxDashedMode() const { return boxSubDashed_; }
    BoxShapeKind boxShapeKind() const { return boxSubShape_; }
    BoxVisualStyle boxVisualStyle() const { return boxSubVisStyle_; }

    void setBracketSuperscriptMode(const std::string& sup, const std::string& sub = "", BracketStyle style = BracketStyle::Square);
    void setSymbolSubKind(ChemSymbolKind k);
    void setCounterSubMode(CounterStyle cs, bool resetCounter = false);
    CounterStyle counterSubMode() const { return counterStyle_; }
    void resetAutoCounters() { nextCounterIndex_ = 1; nextAtomMapNumber_ = 1; }

    void setOrbitalSubKind(OrbitalKind k);
    void setOrbitalVariant(OrbitalKind k, bool shaded, uint8_t phaseMask);
    bool orbitalSubShaded() const { return orbitalSubShaded_; }
    uint8_t orbitalSubPhaseMask() const { return orbitalSubPhaseMask_; }

    void activateCustomTemplateTool(const ChemGraph& tplGraph, uint32_t attachAtomId, uint32_t attachBondId, const QString& displayName);

    void setMagneticSnapEnabled(bool en) { magneticSnapEnabled_ = en; }
    bool magneticSnapEnabled() const { return magneticSnapEnabled_; }

    void setShowValenceWarnings(bool show) { overlay_.showValenceWarnings = show; emit sceneChanged(); }
    bool showValenceWarnings() const { return overlay_.showValenceWarnings; }

    // Operations
    void applyJournalPreset(JournalPreset preset, bool rescaleExistingMolecules = true);
    void setSelectionOrGlobalBondLength(float lengthPt);
    bool selectedBondAngleDeg(float& outDeg) const;
    bool setSelectedBondAngleDeg(float targetDeg);
    void applyBondStyleToSelection(BondOrder order, BondStereo stereo);
    void flipSelectionHorizontal();
    void flipSelectionVertical();
    void tiltSelectionPerspective();
    void cleanUpStructure3D();
    void togglePerspectiveDepthShading();
    void flattenSelection3D();
    void alignSelectionLeft();
    void alignSelectionRight();
    void alignSelectionTop();
    void alignSelectionBottom();
    void alignSelectionVerticalMiddle();
    void alignSelectionHorizontalCenter();
    void distributeSelectionHorizontally();
    void distributeSelectionVertically();
    void toggleAromaticDisplay();
    void cleanUpStructure2D();

    // #39 Single-Stereocenter CIP Perception & Toggle (Right-click on a specific stereocenter!)
    std::string perceiveHitCIP(const HitResult& hit, bool* outCurrentlyShown = nullptr) const;
    void toggleOrApplyHitCIP(const HitResult& hit);
    void annotateAllStereocenters();
    void clearAllStereoLabels();
    void expandSelectedOrHoveredNicknames();
    bool contractSelectionToNickname(const std::string& nickname);
    void bringBondToFront(uint32_t bondId);
    void bringHoveredOrSelectedBondsToFront();
    void sendHoveredOrSelectedBondsToBack();
    bool addMultiCenterOrVariableAttachmentOnSelection(bool variableMode);
    void commitInlineTlcLaneCaption(uint32_t tlcId, int fieldCode, const QString& text);
    bool triggerInlineEditAtScreenPos(QPointF localPx);
    uint64_t docGeneration() const { return docGeneration_; }
    void bumpDocGeneration() { ++docGeneration_; }

    bool performUndo();
    bool performRedo();
    void pushPageGridUndoState();
    bool addPageColumnRight();
    bool removePageColumnRight();
    bool addPageRowBottom();
    bool removePageRowBottom();
    uint32_t insertImageFromBytes(const QByteArray& rawBytes,
                                  std::optional<Vec2> docCenterPt = std::nullopt,
                                  QString* outError = nullptr);
    uint32_t insertImageFromQImage(const QImage& image,
                                   std::optional<Vec2> docCenterPt = std::nullopt,
                                   QString* outError = nullptr);
    uint32_t insertImageFromBlob(std::shared_ptr<const CanvasImageBlob> blob,
                                 std::optional<Vec2> docCenterPt = std::nullopt);
    bool unpackEmbeddedCdxmlFromImage(uint32_t imageId);
    bool beginImageCrop(uint32_t imageId);
    bool commitImageCrop();
    void cancelImageCrop();
    bool isImageCropActive() const { return overlay_.imageCropActive; }
    bool cropImageNormalized(uint32_t imageId, Rect2D uvRect);
    bool rotateImageByDeg(uint32_t imageId, float deltaDeg);
    bool setImageRotationDeg(uint32_t imageId, float deg);
    bool resetImageAspectRatio(uint32_t imageId);
    bool setImageLockAspectRatio(uint32_t imageId, bool locked);
    bool setImageZOrder(uint32_t imageId, int16_t zOrder);
    void selectAll();
    void clearSelection();
    void selectSingleImage(uint32_t imageId);
    void selectStoichiometryTable(uint32_t tableId);
    void deleteSelectionOrHovered();
    bool cutSelectionToClipboard();
    bool copySelectionToClipboard();
    bool copySelectionAs(ClipboardCopyFormat fmt);
    std::vector<uint32_t> generateIupacCaptionsBelowSelection(std::string* outPlainSummary = nullptr,
                                                              bool allowFallbackAllMolecules = false);
    bool pasteFromClipboard();

    float zoom() const { return zoom_; }
    float pixelsPerPt() const { return 1.65f * zoom_; }
    Vec2 camTopLeftPt() const { return camTopLeftPt_; }
    void setCameraTopLeftPt(Vec2 topLeftPt);
    Rect2D scrollableBoundsPt() const;
    Vec2 screenToDocPt(QPointF localPx) const;
    QPointF docToScreenPx(Vec2 docPt) const;
    void setZoom(float z, QPointF anchorPx = QPointF(400, 300));
    bool isPageFitted() const { return fitToPage_; }
    void fitPageInView(QSize viewportLogicalPx);

    void commitInlineAtomLabel(uint32_t atomId,
                               const QString& rawLabel,
                               const std::string& fontFamily = {},
                               float fontSizePt = 0.0f,
                               std::optional<ColorRGBA> customColor = std::nullopt);
    void commitInlineCaption(Vec2 posPt,
                             uint32_t existingId,
                             const QString& rawText,
                             const std::string& fontFamily = {},
                             float fontSizePt = 0.0f,
                             std::optional<ColorRGBA> customColor = std::nullopt,
                             CaptionOwnerKind newOwnerKind = CaptionOwnerKind::None,
                             uint32_t newOwnerId = 0,
                             std::optional<float> wrapWidthPt = std::nullopt,
                             std::optional<float> boxHeightPt = std::nullopt);

    void newEmptyDocument();
    void generateMultiPageStressBenchmark(uint32_t pageRows = 4, uint32_t pageCols = 5);

    void buildGpuFrame(QSize logicalViewportPx,
                       float dpr,
                       uint64_t vramCapBytes,
                       const SdfGlyphAtlas& atlas,
                       CameraUBO& outUbo,
                       std::vector<SdfInstance>& outInstances,
                       size_t& outBgCount,
                       size_t& outOverlayStart,
                       std::vector<GpuImageDrawItem>& outImages,
                       uint32_t& outCulledCount,
                       uint32_t& outCpuThreads);

public slots:
    void onMousePressed(QPointF localPx, Qt::MouseButton button, Qt::KeyboardModifiers mods);
    void onMouseMoved(QPointF localPx, Qt::MouseButtons buttons, Qt::KeyboardModifiers mods);
    void onMouseReleased(QPointF localPx, Qt::MouseButton button, Qt::KeyboardModifiers mods);
    void onMouseDoubleClicked(QPointF localPx, Qt::MouseButton button, Qt::KeyboardModifiers mods);
    void onWheelScrolled(QPointF localPx, QPoint pixelDelta, QPoint angleDelta, Qt::KeyboardModifiers mods);
    void onPinchZoomed(QPointF localPx, float scaleDelta);
    void onKeyPressed(int key, QString text, Qt::KeyboardModifiers mods);

signals:
    void sceneChanged();
    void viewTransformChanged();
    void pageGridChanged();
    void toolStateChanged();
    void strokeStateChanged();
    void selectionTypographyChanged();
    void cursorShapeRequested(Qt::CursorShape shape);
    void statusMessageRequested(const QString& msg);
    // PPT-style in-place canvas text overlay signals (NO modal popup dialogs!)
    void requestInlineAtomEditor(uint32_t atomId, QPointF anchorLocalPx, QString currentLabel);
    void requestInlineCaptionEditor(Vec2 posPt,
                                    QPointF anchorLocalPx,
                                    uint32_t existingCaptionId,
                                    QString currentText,
                                    CaptionOwnerKind newOwnerKind,
                                    uint32_t newOwnerId);
    void requestInlineTlcLaneEditor(uint32_t tlcId, int fieldCode, QPointF anchorLocalPx, QString currentText);
    void requestEditTlcPlateDialog(uint32_t tlcId);
    void requestGenerateStoichiometryFromRect(Rect2D rectPt);
    void requestEditStoichiometryTableDialog(uint32_t tableId);
    void requestFitPageInView();

private:
    enum class DragAction : uint8_t {
        None = 0,
        PanCanvas,
        PendingClickOrMoveHit,
        PendingBlankInsideFrame,
        PendingTextClick,
        PendingTlcClick,
        MoveSelection,
        ScaleSelectionCorner,
        RotateSelection,
        Rotate3DPerspective,
        ResizeArrowHead,
        MoveRotationPivotAnchor,
        MoveArrowControlPoint,
        MoveCurveAnchorPoint,
        MoveTlcSpot,
        ShapeTlcSpot,
        MoveTlcBaseline,
        MoveTlcSolventFront,
        DrawFreehandPen,
        BrushHighlighter,
        BrushEraser,
        DrawAcyclicChainDrag,
        DrawOrbitalDrag,
        DrawTlcDrag,
        DrawMassSlash,
        DrawRetrosynSlash,
        DrawAtomMapDrag,
        DrawBondFormingPusher,
        ResizeBoxCorner,
        ResizeImageCorner,
        StretchImageEdge,
        RotateImage,
        ResizeCaptionCorner,
        StretchCaptionEdge,
        RotateCaption,
        CropImageHandle,
        MoveImageCropRect,
        SproutOrDrawBond,
        CreateArrow,
        CreateFrameBox,
        CreateBracket,
        MarqueeSelect,
        MarqueeStoichiometry,
        LassoSelect
    };

    bool isSelectionOrPanTool() const {
        return tool_ == ActiveTool::SelectLasso || tool_ == ActiveTool::SelectMarquee || tool_ == ActiveTool::PanCanvas;
    }
    bool isSelectionTool() const {
        return tool_ == ActiveTool::SelectLasso || tool_ == ActiveTool::SelectMarquee;
    }
    struct ClipboardFallbackPayloads {
        std::vector<QByteArray> mdlctPayloads;
        std::vector<QByteArray> molPayloads;
        QString plainText;
        bool hasPlainText = false;
        std::vector<QByteArray> rawImages;
        QImage qtImage;
    };
    bool pasteFromFallbackPayloads(const ClipboardFallbackPayloads& fb, Vec2 pasteCenterPt);
    void updateHoverState(Vec2 docPt);
    void recomputeSelectionFrame(bool preserveCustomPivot = false);
    void sproutReactionInDirection(Vec2 dirUnit);
    void applyHighlighterAtPoint(Vec2 docPt, bool eraseMode);
    void applyEraserAtPoint(Vec2 docPt);
    void clearSnapGuides();

    ChemGraph graph_;
    SpatialIndex spatial_;
    StyleSheet style_;
    PageGrid pages_;
    UndoStack undo_;
    CanvasOverlayState overlay_;

    ActiveTool tool_ = ActiveTool::SelectLasso;
    ActiveTool lastSelectionTool_ = ActiveTool::SelectLasso; // restored after one-shot tools (TLC plate)
    bool spacePanHeld_ = false;

    ArrowTipStyle activeStartTip_ = ArrowTipStyle::None;
    ArrowTipStyle activeEndTip_ = ArrowTipStyle::None;
    StrokePattern activeStrokePattern_ = StrokePattern::Solid;
    float activeStrokeWidthPt_ = 0.60f;
    std::string activeTextFontFamily_;
    float activeTextFontSizePt_ = 9.5f;
    ColorRGBA activeInkColor_ = ColorRGBA::fromHex(0x111111);
    ColorRGBA activeRingColor_ = ColorRGBA::fromHex(0x38BDF8, 0.34f);
    FillStyle activeRingStyle_ = FillStyle::Solid;
    ColorRGBA activeHighlightColor_ = ColorRGBA::fromHex(0xFDE047, 0.55f); // Luminous fluorescent yellow!

    BondOrder bondSubOrder_ = BondOrder::Single;
    BondStereo bondSubStereo_ = BondStereo::Plain;
    int ringSubSize_ = 6;
    bool ringSubAromatic_ = true;
    RingTemplateKind ringTplKind_ = RingTemplateKind::RegularPolygon;
    ArrowKind arrowSubKind_ = ArrowKind::BezierFull;
    float arrowArcSweepRad_ = 0.0f;
    bool arrowArcHasHead_ = true;
    bool arrowArcFlipDefault_ = false;
    bool arrowCurveCounterClockwise_ = false;
    uint8_t arrowPusherDots_ = 0;
    float activeArrowHeadScale_ = 1.0f;
    bool boxSubDashed_ = true;
    BoxShapeKind boxSubShape_ = BoxShapeKind::RoundedRect;
    BoxVisualStyle boxSubVisStyle_ = BoxVisualStyle::Dashed;
    BracketStyle bracketStyle_ = BracketStyle::Square;
    std::string bracketSup_ = "‡";
    std::string bracketSub_{};
    ChemSymbolKind symbolSubKind_ = ChemSymbolKind::PlusCircle;
    CounterStyle counterStyle_ = CounterStyle::None;
    int nextCounterIndex_ = 1;
    uint16_t nextAtomMapNumber_ = 1;
    OrbitalKind orbitalSubKind_ = OrbitalKind::PLobeDumbbell;
    bool orbitalSubShaded_ = true;
    uint8_t orbitalSubPhaseMask_ = 0x01;

    ChemGraph activeCustomTemplate_;
    uint32_t customTplAttachAtomId_ = 0;
    uint32_t customTplAttachBondId_ = 0;
    QString customTplName_;

    bool magneticSnapEnabled_ = true;
    int tabCycleIndex_ = -1;

    Vec2 camTopLeftPt_{-28.0f, -24.0f};
    const i18n::Language language_ = i18n::current();
    bool fitToPage_ = true;
    float zoom_ = 1.0f;
    Vec2 lastCursorDocPt_{120.0f, 120.0f};
    QPointF pressMousePx_{};
    QPointF lastMousePx_{};
    float maxDragDistPx_ = 0.0f;

    DragAction dragAction_ = DragAction::None;
    HitResult pressHit_{};
    Qt::KeyboardModifiers pressMods_ = Qt::NoModifier;
    Vec2 dragStartDocPt_{};
    Vec2 dragPrevDocPt_{};
    uint32_t dragSourceAtomId_ = 0;
    uint32_t dragTargetId_ = 0;
    int dragSubIndex_ = -1;
    Rect2D dragImageOrigRect_{};
    float dragImageOrigRotDeg_ = 0.0f;
    float dragImageStartAngleRad_ = 0.0f;
    Rect2D dragCaptionOrigBox_{};
    float dragCaptionOrigAngleRad_ = 0.0f;
    float dragCaptionStartAngleRad_ = 0.0f;
    float dragCaptionOrigWrapW_ = 0.0f;
    float dragCaptionOrigBoxH_ = 0.0f;
    Vec2 dragCaptionOrigPos_{};
    Vec2 dragArrowMidGrabOffset_{};
    Rect2D dragCropOrigUv_{0.0f, 0.0f, 1.0f, 1.0f};
    Vec2 dragBarbBaseV0_{};
    Vec2 dragBarbTipPt_{};
    Vec2 dragBarbClickOffset_{};
    Vec3 drag3DPivot_{};
    Vec3 drag3DHingeAxis_{};
    bool drag3DHasHingeAxis_ = false;
    std::vector<uint32_t> dragAtomList_;
    std::vector<Vec2> rawFreehandPts_;
    Vec2 dragRotationPivot_{};
    float dragScaleStartDist_ = 10.0f;
    float cumulativeRotRad_ = 0.0f;
    float dragInitialSpotTailing_ = 0.0f;
    float dragInitialSpotRadius_ = 3.0f;
    GraphSelectionSet dragInitialSel_;
    bool pendingFrameCtrlClone_ = false;
    bool buildingMultiNodeSpline_ = false;
    bool undoPushedForDrag_ = false;
    bool mutatedOnCurrentPress_ = false;
    bool doubleClickHoldActive_ = false;
    HitResult curPressPreMutHit_{};
    size_t curPressPreMutUndoDepth_ = 0;
    Vec2 curPressDocPt_{};
    bool prevClickValid_ = false;
    HitResult prevClickPreMutHit_{};
    size_t prevClickUndoDepth_ = 0;
    Vec2 prevClickDocPt_{};
    bool hadSelectionOnPress_ = false;
    bool suppressUntilMouseRelease_ = false; // Guarantees touchpad/mouse double-click selection NEVER vanishes on release!
    bool cropExitedOnCurrentPress_ = false;  // Consumes a rapid double-click that began by dismissing crop mode!
    uint64_t docGeneration_ = 1;
    mutable uint64_t cachedBoundsRev_ = ~uint64_t(0);
    mutable bool cachedHasContentBounds_ = false;
    mutable Rect2D cachedContentBounds_{};
};

} // namespace xdc
