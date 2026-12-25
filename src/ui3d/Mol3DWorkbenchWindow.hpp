// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "../core/ChemGraph.hpp"
#include "../gpu/VulkanDeviceSelector.hpp"
#include "../gpu3d/VulkanMol3DTypes.hpp"
#include "../gpu3d/VulkanMol3DWindow.hpp"
#include "../mol3d/Builder3DOps.hpp"
#include "../mol3d/Mol3DTypes.hpp"
#include "../mol3d/QmIo.hpp"
#include "../mol3d/WavefunctionCore.hpp"

#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QLabel>
#include <QListWidget>
#include <QMainWindow>
#include <QPointer>
#include <QPolygonF>
#include <QPushButton>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTableWidget>
#include <QTimer>
#include <QToolButton>
#include <QVulkanInstance>
#include <atomic>
#include <deque>
#include <memory>
#include <thread>
#include <vector>

namespace xdc::ui3d {

class AnalysisPlotsDialog;

enum class Mol3DToolMode : uint8_t {
    ViewAndInquire = 0, // Inquire / Select 1..4 atoms + 3D Orbit/Roll/Zoom/Pan
    BuildSplice = 1,    // Fragment / Element / Ghost Link-Point Splicing (Unrestricted Valence)
    DeleteAtomBond = 2, // Click atom or bond to delete
    LassoSelect = 3,    // Freehand lasso bulk atom selection
    LassoDeselect = 4   // Freehand lasso bulk atom deselection
};

enum class VolumetricDisplayMode : uint8_t {
    None = 0,
    MolecularOrbital = 1,
    TotalElectronDensity = 2,
    MultiShellElectronCloud = 3,
    SpinDensity = 4,
    WavefunctionCoulombEsp = 5,
    ImportedEspCube = 6,
    ApproxChargePotential = 7
};

enum class TrajectoryTrackKind : uint8_t {
    OptimizationSteps = 0,
    ReactionPath = 1,
    VibrationalMode = 2
};

class Mol3DWorkbenchWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit Mol3DWorkbenchWindow(QVulkanInstance* sharedVkInst = nullptr,
                                  bool forceSoftwareViewport = false,
                                  GpuPowerPreference powerPref = GpuPowerPreference::AutoAdaptive,
                                  QWidget* parent = nullptr);
    ~Mol3DWorkbenchWindow() override;

    void setDocument(mol3d::Mol3DDocument doc, bool fitCamera = true);
    const mol3d::Mol3DDocument& document() const { return doc_; }

    // Universal file opener supporting structures (.xyz, .gjf, .inp, .out, .log, .mol, .sdf, .pdb, .hess)
    // AND wavefunctions/checkpoints (.fchk, .fch, .chk, .gbw, .molden, .json, .wfn, .wfx, .cube)
    bool openAny3DOrQuantumFile(const QString& filePath,
                                bool preferAttachIfStructureLoaded = false,
                                bool closeWindowOnAsyncFailure = false);

    // Attaches a wavefunction / binary checkpoint onto the ALREADY loaded 3D structure via Kabsch SO(3) alignment
    bool attachWavefunctionFile(const QString& filePath);

    uint32_t mainRenderedInstances() const { return mainVkWin_ ? mainVkWin_->telemetry().visibleInstances : 0; }
    uint32_t fragRenderedInstances() const { return fragVkWin_ ? fragVkWin_->telemetry().visibleInstances : 0; }
    uint64_t mainCompletedFrames() const { return mainVkWin_ ? mainVkWin_->completedFrameCount() : 0; }
    uint64_t fragCompletedFrames() const { return fragVkWin_ ? fragVkWin_->completedFrameCount() : 0; }

    Mol3DToolMode activeToolMode() const { return toolMode_; }
    const std::vector<int>& selectedAtoms() const { return viewOpts_.selectedAtoms; }
    bool atomElementLabelsVisible() const { return viewOpts_.showAtomElementLabels; }
    bool atomIndexLabelsVisible() const { return viewOpts_.showAtomIndexLabels; }
    void setAtomElementLabelsVisible(bool on);
    void setAtomIndexLabelsVisible(bool on);

    // Floating tool window accessors & rendering controls
    QDialog* builderToolboxWindow() const { return builderFloatingDialog_.data(); }
    QDialog* renderMaterialWindow() const { return renderMaterialDialog_.data(); }
    QDialog* coordinateEditorWindow() const { return coordEditorDialog_.data(); }
    QDialog* orbitalPaletteWindow() const { return orbitalFloatingDialog_.data(); }
    std::vector<QDialog*> floatingToolWindows() const;

    const gpu3d::Mol3DBuildOptions& viewOptions() const { return viewOpts_; }
    void setRepresentation(gpu3d::Mol3DRepresentation rep);
    void setSurfaceMaterial(gpu3d::Mol3DSurfaceMaterial mat);
    void setColoringMethod(gpu3d::Mol3DColoringMethod method);
    void setSphereAndBondScale(float sphereScale, float bondRadiusScale);
    bool isToolboxPinned() const;
    void setToolboxPinned(bool pinned);
    void setToolMode(Mol3DToolMode mode) { setActiveToolMode(mode); }
    QWidget* topHeaderScrollWidget() const { return topHeaderScrollWrap_; }

    // Applies a freehand lasso polygon (in logical viewport coordinates) to select or deselect enclosed atoms
    int applyLassoSelectionPolygon(const QPolygonF& logicalPoly, QSize logicalViewport, bool deselectMode);

protected:
    void closeEvent(QCloseEvent* event) override;
    void changeEvent(QEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;

signals:
    void projectTo2DCanvasRequested(const xdc::ChemGraph& graph2D);
    void insert3DRenderInto2DCanvasRequested(const QImage& imagePng);

public slots:
    // Floating tool window launchers & bulk selection actions
    void onShowBuilderPalette();
    void onToggleRenderMaterialDialog();
    void onToggleSmartSlidePalette();
    void onToggleCoordinateEditor();
    void onToggleOrbitalPalette();
    void onToggleTrajectoryPlayer();
    void onComputeBuiltinEhtPreview();
    void onSelectAllAtoms();
    void onInvertAtomSelection();
    void onClearAtomSelection();
    void onOpenColorPreferencesDialog();

private slots:
    // File & Export actions
    void onOpenFileDialog();
    void onAttachWavefunctionDialog();
    void onSaveXyzDialog();
    void onExportHighResPngDialog();
    void onInsertRenderInto2DCanvas();
    void onProjectBackTo2DCanvas();
    void onOpenGaussianInputGenerator();
    void onOpenOrcaInputGenerator();
    void onOpenAnalysisAndSpectraWindow(int initialTab = -1);

    // Edit, Hydrogen, Ghost Atom & Auxiliary Modeling actions
    void onUndo();
    void onRedo();
    void onDeleteSelection();
    void onAddHydrogensValenceFill();
    void onAppendSingleHydrogenUnrestricted();
    void onCleanHydrogensOnly();
    void onRemoveSelectedHydrogens();
    void onRemoveAllHydrogens();
    void onActivateGhostBqBuildMode();
    void onPlaceGhostBqAtCentroid();
    void onPlaceGhostBqNormal1A();
    void onPlaceGhostBqCustomNormal();
    void onPlaceDummyXAtCentroid();
    void onToggleBasisGhostOnSelection();
    void onClean3DUff();
    void onSymmetrizeStructure();
    void onOpenClusterBuilderDialog();
    void onRunExternalXtbDialog();

    // Coordinate Frame & Cartesian / Z-Matrix Live Editor actions
    void onCenterCoordinatesAtOrigin();
    void onAlignCoordinatesToPrincipalAxes();
    void onBakeCameraViewIntoCartesianCoordinates();
    void onCartesianTableCellEdited(int row, int col);
    void onZMatrixTableCellEdited(int row, int col);

    // Floating Builder Palette & Link-Point Preview slots
    void onSelectElementForBuilder(int atomicNumber, bool isGhostCenter = false);
    void onBuilderCoordGeomChanged(int idx);
    void onBuilderLibraryItemClicked(int row);

    // Internal Coordinate SmartSlide (Modify Bond / Angle / Dihedral + Unrestricted Bond Order)
    void onSmartSliderPressed();
    void onSmartSliderValueChanged(int sliderVal);
    void onSmartSpinValueChanged(double val);
    void onSmartBondOrderChanged(int idx);

    // Wavefunction & Volumetric Surface slots
    void onOrbitalTableSelectionChanged();
    void onSurfaceModeChanged(int idx);
    void onRecomputeVolumetricSurface();

    // Trajectory & Vibration Playback Bar slots
    void onTrajectoryTrackChanged(int idx);
    void onToggleTrajectoryPlay(bool playing);
    void onTrajectoryStepPrev();
    void onTrajectoryStepNext();
    void onTrajectorySliderChanged(int frameIdx);
    void onAdoptCurrentTrajectoryFrame();
    void onTrajectoryTimerTick();
    void onNormalModeAnimTick();

    // Main 3D Viewport interaction slots
    void onMainMousePressed(QPointF logicalPos, Qt::MouseButton button, Qt::KeyboardModifiers mods);
    void onMainMouseMoved(QPointF logicalPos, Qt::MouseButtons buttons, Qt::KeyboardModifiers mods);
    void onMainMouseReleased(QPointF logicalPos, Qt::MouseButton button, Qt::KeyboardModifiers mods);
    void onMainMouseDoubleClicked(QPointF logicalPos, Qt::MouseButton button, Qt::KeyboardModifiers mods);
    void onMainWheelScrolled(QPointF logicalPos, QPoint pixelDelta, QPoint angleDelta, Qt::KeyboardModifiers mods);
    void onMainPinchZoomed(QPointF logicalPos, float scaleDelta);
    void onMainTwoFingerRotated(QPointF logicalPos, float angleDegDelta);
    void onMainContextMenu(QPointF logicalPos, QPoint globalPos);
    void onMainKeyPressed(int key, QString text, Qt::KeyboardModifiers mods);
    void onMainKeyReleased(int key, Qt::KeyboardModifiers mods);
    void onMainUrlsDropped(const QList<QUrl>& urls);

    // Fragment Preview Viewport interaction slots (Floating Link-Point Picker)
    void onFragMousePressed(QPointF logicalPos, Qt::MouseButton button, Qt::KeyboardModifiers mods);
    void onFragMouseMoved(QPointF logicalPos, Qt::MouseButtons buttons, Qt::KeyboardModifiers mods);
    void onFragMouseReleased(QPointF logicalPos, Qt::MouseButton button, Qt::KeyboardModifiers mods);
    void onFragWheelScrolled(QPointF logicalPos, QPoint pixelDelta, QPoint angleDelta, Qt::KeyboardModifiers mods);

private:
    void buildMenusAndToolbars();
    void buildFloatingPalettesAndPlayerBar();
    void buildRenderMaterialStudioDialog();
    QWidget* makeFloatingWindowPinHeader(QDialog* dlg, const QString& subtitle, QToolButton** outPinBtn = nullptr);
    void setFloatingWindowPinned(QDialog* dlg, bool pinned);
    uint64_t pushPeerModalLock(QWidget* exceptWindow = nullptr);
    void popPeerModalLock(uint64_t lockId);
    void syncPeerModalLockStates();
    void openColorPreferencesForOwner(QWidget* owner);
    void positionFloatingWindowSmart(QDialog* dlg, const QPoint& preferredOffset);
    QWidget* createViewportContainer(bool isMainViewport, QWidget* hostParent);
    mol3d::Mol3DDocument displayedDocumentForInteraction() const;
    void advanceMetadataMutationEpoch();
    void requestMainViewportUpdate();
    void requestFragViewportUpdate();

    void pushUndoState(const QString& actionLabel);
    void clearTransientGeometryPreview(bool updateViewport = false);
    void stopAllPlaybackAndAnimation(bool restorePreview = true);
    void setActiveToolMode(Mol3DToolMode mode);
    void switchBuilderDeck(int deckIndex);
    void syncBuilderGridHighlights();
    void refreshPeriodicTableTileColors();
    void rebuildElementGeometryStrip();
    void syncElementGeometryStripHighlight();
    void syncRenderMaterialControlsFromOptions();
    void applyCustomMaterialFromSliders();
    void syncDipoleActionChecks();
    void syncAtomLabelActionChecks();
    void updateElementToolbarButtonSummary();
    void updateIdleGpuComputeBadge();
    void refreshCoordinateEditorTables();
    void refreshTrajectoryPlayerControls(bool autoSelectAvailableTrack = true);
    void applyTrajectoryFramePreview(int frameIdx);
    int currentTrajectoryFrameCount() const;

    bool startAsyncBinaryCheckpointLoad(const QString& filePath,
                                        bool attachToCurrentDoc,
                                        bool closeWindowOnFailure = false);
    bool applyOpenedWavefunctionData(mol3d::WavefunctionData&& wfn);
    bool applyAttachedWavefunctionData(mol3d::WavefunctionData&& wfn);
    bool stageAlignedExternalEspCubeData(const mol3d::WavefunctionData& espWfn,
                                         mol3d::VolumetricGrid3D& outCube,
                                         mol3d::KabschResult3D& outAlignment);
    bool tryLoadAndAlignExternalEspCube(const QString& espPath,
                                        mol3d::VolumetricGrid3D& outCube,
                                        mol3d::KabschResult3D& outAlignment);
    bool recomputeVolumetricSurface(const mol3d::VolumetricGrid3D* stagedEspCube = nullptr,
                                    const mol3d::KabschResult3D* stagedEspAlignment = nullptr);
    void checkWavefunctionGeometryStaleness(bool clearDocQuantumProperties = true);
    void updateSelectionAndSmartSlidePanel();
    void updateInquireAndStatusReadout();
    void rebuildActiveElementBuilderFragment();
    void updateFragmentLinkPointLabel();
    void populateOrbitalTable();

    QImage renderOffscreenImage(QSize pixelSize, bool transparentBg);

    // Core data
    QVulkanInstance* vkInst_ = nullptr;
    bool forceSoftware_ = false;
    GpuPowerPreference powerPref_ = GpuPowerPreference::AutoAdaptive;

    mol3d::Mol3DDocument doc_;
    uint64_t docMutationEpoch_ = 1;
    std::optional<std::vector<mol3d::Vec3d>> previewOverridePositions_;
    std::deque<mol3d::Mol3DDocument> undoStack_;
    std::deque<mol3d::Mol3DDocument> redoStack_;

    std::optional<mol3d::WavefunctionData> activeWfn_;
    std::optional<mol3d::VolumetricGrid3D> importedEspCube_;
    mol3d::KabschResult3D importedEspAlignment_{};
    mol3d::IsosurfaceMesh3D activeSurfaceMesh_;
    std::vector<mol3d::IsosurfaceMesh3D> multiShellExtraMeshes_;

    // Main 3D Viewport state (100% central workspace)
    gpu3d::VulkanMol3DWindow* mainVkWin_ = nullptr;
    gpu3d::SoftwareMol3DWidget* mainSwWidget_ = nullptr;
    QWidget* mainViewportContainer_ = nullptr;
    gpu3d::Mol3DCameraState mainCamera_;
    gpu3d::Mol3DBuildOptions viewOpts_;
    Mol3DToolMode toolMode_ = Mol3DToolMode::ViewAndInquire;

    // Gesture state machine
    QPointF dragStartPos_{};
    QPointF lastMousePos_{};
    Qt::MouseButton activeDragButton_ = Qt::NoButton;
    Qt::KeyboardModifiers pressModifiers_ = Qt::NoModifier;
    bool isDragging_ = false;
    bool tabKeyHeld_ = false;
    int pressedAtomIndex_ = -1;
    bool fragmentEditUndoPushed_ = false;

    // Floating Tool Windows (independent peer windows that auto-sink unless pinned!)
    QWidget* topHeaderBar_ = nullptr;
    QWidget* topHeaderScrollWrap_ = nullptr;
    QPointer<QDialog> builderFloatingDialog_;
    QPointer<QDialog> renderMaterialDialog_;
    QPointer<QDialog> coordEditorDialog_;
    QPointer<QDialog> orbitalFloatingDialog_;
    std::vector<QPointer<QDialog>> hiddenOnMinimizePeers_;
    struct PeerModalLockEntry {
        uint64_t id = 0;
        QPointer<QWidget> exceptWindow;
    };
    struct PeerSavedVisualState {
        bool wasEnabled = true;
        bool wasPinned = false;
    };
    uint64_t nextPeerModalLockId_ = 1;
    std::vector<PeerModalLockEntry> activePeerModalLocks_;
    std::vector<std::pair<QPointer<QDialog>, PeerSavedVisualState>> savedPeerPreLockStates_;
    QToolButton* builderPinBtn_ = nullptr;
    int colorPrefListenerId_ = 0;

    // Unified 4x4 Rounded-Square Icon Grid & Contextual Decks inside `builderFloatingDialog_`
    std::vector<QToolButton*> builderGridButtons_;
    QStackedWidget* builderDeckStack_ = nullptr;
    QWidget* previewGroupWidget_ = nullptr;
    QLabel* selectionCountBadge_ = nullptr;
    QPushButton* deleteSelectedBtn_ = nullptr;
    std::vector<std::pair<int, QPushButton*>> periodicTableElemButtons_;
    QPushButton* periodicBqBtn_ = nullptr;
    QPushButton* periodicDummyXBtn_ = nullptr;
    QLabel* elemGeomStripTitleLabel_ = nullptr;
    QWidget* elemGeomStripContainer_ = nullptr;
    std::vector<std::pair<mol3d::ElementCoordGeometry, QToolButton*>> elemGeomStripButtons_;

    // Fragment Preview Small Viewport inside `builderFloatingDialog_`
    gpu3d::VulkanMol3DWindow* fragVkWin_ = nullptr;
    gpu3d::SoftwareMol3DWidget* fragSwWidget_ = nullptr;
    QWidget* fragViewportContainer_ = nullptr;
    gpu3d::Mol3DCameraState fragCamera_;
    mol3d::BuilderFragment3D activeFragment_;
    std::vector<mol3d::BuilderFragment3D> fragmentLibrary_;
    int builderAtomicNumber_ = 6;
    bool builderIsGhostCenter_ = false;
    bool builderUsingLibraryFragment_ = false;
    QPointF fragDragStart_{};
    QPointF fragLastMouse_{};
    bool fragIsDragging_ = false;

    // UI Controls — Top Header Bar & Floating Builder Toolbox
    QAction* actShowDipole_ = nullptr;
    QAction* actShowAtomElemLabels_ = nullptr;
    QAction* actShowAtomIndexLabels_ = nullptr;
    QAction* actShowHydrogenBonds_ = nullptr;
    QAction* actColorByPartialCharge_ = nullptr;
    QPushButton* dipoleHeaderBtn_ = nullptr;
    QPushButton* elemToolbarBtn_ = nullptr;
    QPushButton* headerInquireBtn_ = nullptr;
    QPushButton* headerBuildBtn_ = nullptr;
    QPushButton* headerLassoBtn_ = nullptr;
    QPushButton* headerDeleteBtn_ = nullptr;
    QComboBox* repCombo_ = nullptr;
    QComboBox* surfaceMatCombo_ = nullptr;
    QComboBox* coloringMethodCombo_ = nullptr;
    QComboBox* themeCombo_ = nullptr;
    QLabel* elemSelectedTitleLabel_ = nullptr;
    QLabel* elemValenceHintLabel_ = nullptr;
    QCheckBox* builderBasisGhostCheck_ = nullptr;
    QComboBox* coordGeomCombo_ = nullptr;
    QComboBox* builderBondOrderCombo_ = nullptr;
    QComboBox* builderSplicePolicyCombo_ = nullptr;
    QListWidget* fragmentListWidget_ = nullptr;
    QLabel* linkPointBadgeLabel_ = nullptr;

    // UI Controls — Floating VMD-Style Representation, CPK & GPU Material Studio
    bool updatingRenderUi_ = false;
    QComboBox* rmRepCombo_ = nullptr;
    QComboBox* rmColorCombo_ = nullptr;
    QComboBox* rmMaterialCombo_ = nullptr;
    QComboBox* rmThemeCombo_ = nullptr;
    QComboBox* rmShadingModeCombo_ = nullptr;
    QSlider* rmSphereScaleSlider_ = nullptr;
    QDoubleSpinBox* rmSphereScaleSpin_ = nullptr;
    QSlider* rmBondRadiusSlider_ = nullptr;
    QDoubleSpinBox* rmBondRadiusSpin_ = nullptr;
    QCheckBox* rmMultiBondCheck_ = nullptr;
    QCheckBox* rmShowHCheck_ = nullptr;
    QCheckBox* rmShowHBondCheck_ = nullptr;
    QSlider* rmAmbientSlider_ = nullptr;
    QLabel* rmAmbientVal_ = nullptr;
    QSlider* rmDiffuseSlider_ = nullptr;
    QLabel* rmDiffuseVal_ = nullptr;
    QSlider* rmSpecularSlider_ = nullptr;
    QLabel* rmSpecularVal_ = nullptr;
    QSlider* rmShininessSlider_ = nullptr;
    QLabel* rmShininessVal_ = nullptr;
    QSlider* rmMetallicSlider_ = nullptr;
    QLabel* rmMetallicVal_ = nullptr;
    QSlider* rmAoSlider_ = nullptr;
    QLabel* rmAoVal_ = nullptr;
    QSlider* rmOutlineSlider_ = nullptr;
    QLabel* rmOutlineVal_ = nullptr;
    QSlider* rmOutlineWidthSlider_ = nullptr;
    QLabel* rmOutlineWidthVal_ = nullptr;
    QSlider* rmOpacitySlider_ = nullptr;
    QLabel* rmOpacityVal_ = nullptr;
    QCheckBox* rmFresnelGlassCheck_ = nullptr;
    QSlider* rmFogSlider_ = nullptr;
    QLabel* rmFogVal_ = nullptr;
    QSlider* rmLightAzimuthSlider_ = nullptr;
    QLabel* rmLightAzimuthVal_ = nullptr;
    QSlider* rmLightElevSlider_ = nullptr;
    QLabel* rmLightElevVal_ = nullptr;

    // UI Controls — Floating Internal Coordinate SmartSlide Palette
    QLabel* smartSlideTitleLabel_ = nullptr;
    QSlider* smartSlider_ = nullptr;
    QDoubleSpinBox* smartSpin_ = nullptr;
    QComboBox* policyACombo_ = nullptr;
    QComboBox* policyBCombo_ = nullptr;
    QComboBox* smartBondOrderCombo_ = nullptr;
    std::vector<mol3d::Vec3d> smartSlideAnchorSnapshot_;
    std::vector<int> smartSlideAnchorSelection_;
    uint64_t smartSlideAnchorEpoch_ = 0;
    bool smartSliderUndoPushed_ = false;
    bool updatingSmartUi_ = false;

    // UI Controls — Floating Cartesian XYZ & Internal Z-Matrix Coordinate Editor
    QTableWidget* cartesianTable_ = nullptr;
    QTableWidget* zMatrixTable_ = nullptr;
    std::vector<mol3d::ZMatrixRow3D> cachedZMatrixRows_;
    bool updatingCoordTables_ = false;

    // UI Controls — Floating Wavefunction, Orbitals & ESP Window
    QLabel* wfnSummaryLabel_ = nullptr;
    QLabel* gpuComputeBadgeLabel_ = nullptr;
    QComboBox* surfaceModeCombo_ = nullptr;
    QDoubleSpinBox* isovalueSpin_ = nullptr;
    QComboBox* gridQualityCombo_ = nullptr;
    QSlider* opacitySlider_ = nullptr;
    QTableWidget* orbitalTable_ = nullptr;
    QLabel* homoLumoLabel_ = nullptr;

    // UI Controls — Bottom Collapsible Trajectory & Vibration Playback Bar
    QWidget* trajPlayerBar_ = nullptr;
    QComboBox* trajTrackCombo_ = nullptr;
    QComboBox* trajModeCombo_ = nullptr;
    QPushButton* trajPlayBtn_ = nullptr;
    QComboBox* trajDirCombo_ = nullptr; // 0=Forward, 1=Reverse, 2=PingPong
    QCheckBox* trajLoopCheck_ = nullptr;
    QSpinBox* trajFpsSpin_ = nullptr;
    QSpinBox* trajStrideSpin_ = nullptr;
    QSlider* trajScrubber_ = nullptr;
    QSpinBox* trajFrameSpin_ = nullptr;
    QLabel* trajInfoLabel_ = nullptr;
    QPushButton* trajAdoptBtn_ = nullptr;
    QTimer* trajTimer_ = nullptr;
    int activeTrajFrame_ = 0;
    int trajPingPongSign_ = +1;
    bool updatingTrajUi_ = false;

    // Normal mode harmonic animation timer & customizable speed
    QTimer* modeAnimTimer_ = nullptr;
    int modeAnimFps_ = 60;
    double modeAnimCyclesHz_ = 1.35;
    QPointer<AnalysisPlotsDialog> analysisDialog_;

    // Owned background worker thread for external xtb / checkpoint conversions (joined cleanly on shutdown)
    std::thread bgWorkerThread_;
    std::atomic<bool> bgTaskRunning_{false};
};

} // namespace xdc::ui3d
