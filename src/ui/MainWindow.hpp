// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "ChemCanvasController.hpp"
#include "ModernWidgets.hpp"
#include "../core/UpdateChecker.hpp"
#include "../gpu/VulkanChemWindow.hpp"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFontComboBox>
#include <QLabel>
#include <QMainWindow>
#include <QMenu>
#include <QPointer>
#include <QPushButton>
#include <QScrollBar>
#include <QStackedWidget>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVulkanInstance>
#include <optional>

class QMessageBox;

namespace xdc::ui3d {
class Mol3DWorkbenchWindow;
}

namespace xdc {

struct ReactionDetectionResult;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(QVulkanInstance* vkInstance, QWidget* parent = nullptr);
    ~MainWindow() override = default;

    // Opens a .cdxml / .mol / .sdf document into THIS window (command line, file-manager association, macOS Finder)
    bool openDocumentPath(const QString& path);

    // Each document has its own window.
    static void setSharedVulkanInstance(QVulkanInstance* inst);
    static MainWindow* createDocumentWindow(MainWindow* cascadeFrom = nullptr);
    // Loads `path` into `preferred` when that window still holds an untouched blank document, otherwise into a
    // new window. A document that is already open just brings its window to the front.
    static MainWindow* openDocumentInBestWindow(const QString& path, MainWindow* preferred);
    static bool is3DOrQuantumDocumentPath(const QString& path);
    static ui3d::Mol3DWorkbenchWindow* open3DOrQuantumFileInWorkbench(const QString& path, MainWindow* ownerWindow = nullptr);
    static MainWindow* activeDocumentWindow();
    static QList<MainWindow*> documentWindows();
    bool isPristineDocument() const;
    bool hasUnsavedChanges() const;
    bool saveDocumentToPath(const QString& path);
    QByteArray currentDocumentDigest() const { return documentDigest(); }
    ChemCanvasController* controller() const { return controller_; }
    QString currentFilePath() const { return currentFilePath_; }
    void scheduleStartupUpdateCheck();

protected:
    void resizeEvent(QResizeEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void closeEvent(QCloseEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dropEvent(QDropEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private slots:
    void onOpenDocument();
    void onOpen3DOrQuantumFileDialog();
    void onOpenSelectionIn3DWorkbench();
    void onSaveCdxmlDocument();
    void onInsertImageFromFile();
    void onExportCustomFormat();
    void onAddPageRight();
    void onRemovePageRight();
    void onAddPageBelow();
    void onRemovePageBelow();
    void onCheckForUpdatesManual();
    void onImportSmilesPrompt();
    void onGenerateIupacCaptionBelowSelection();
    void onOpenChemDoodleTemplatesDialog();
    void onImportChemDoodleCdsStyle();
    void onOpenStoichiometryGrid();
    void onOpenPeriodicTableDialog();
    void onOpenPeptideBuilderDialog();
    void onBalanceReactionEquation();
    void onOpenProtonNmrDialog();
    void onEditTlcPlateDialog(uint32_t tlcId);
    void onGenerateStoichiometryFromRect(Rect2D rectPt);
    void onEditStoichiometryTableDialog(uint32_t tableId);
    void onInlineAtomEditorRequested(uint32_t atomId, QPointF anchorLocalPx, QString currentLabel);
    void onInlineCaptionEditorRequested(Vec2 posPt,
                                        QPointF anchorLocalPx,
                                        uint32_t existingId,
                                        QString currentText,
                                        CaptionOwnerKind newOwnerKind,
                                        uint32_t newOwnerId);
    void onInlineTlcLaneEditorRequested(uint32_t tlcId, int fieldCode, QPointF anchorLocalPx, QString currentText);
    void onCanvasContextMenu(QPointF localPx, QPoint globalPos);
    void updateRulers(QPointF cursorPx = QPointF(-1, -1));
    void updateFormulaAndPageStatus();
    void syncToolButtonsFromController();
    void syncStrokeControlsFromController();
    void syncTypographyControlsFromController();

private:
    void applyModernStylesheet();
    void showSettings();
    void showLanguageNotice(bool canRestart);
    static bool canRestartWithSavedDocuments();
    QByteArray documentDigest() const;
    void clampToScreen(QScreen* screen);
    void updateRightDrawer();
    void buildMenus();
    void populateCopyAsMenu(QMenu* menu);
    QWidget* buildTopStudioBars();
    QWidget* buildLeftToolPalette();
    QWidget* buildRightQuickDrawer();
    void buildBottomStatusBar();
    void syncUiFromStyle();
    void updateWindowTitleFromPath();
    void updateUndoRedoButtons();
    void updatePageControlsState();
    void syncCanvasScrollBars();
    void handleDroppedUrls(const QList<QUrl>& urls, std::optional<QPointF> canvasLocalPx = std::nullopt);
    void handleDroppedImageData(const QByteArray& rawBytes, const QImage& img, std::optional<QPointF> canvasLocalPx = std::nullopt);
    void presentUpdateCheckResult(const UpdateCheckResult& result);
    void rebuildWindowMenu();
    void commitActiveInlineEditor();
    void restoreCanvasKeyboardFocus();
    bool runAbbreviationConfirmationDialog(ReactionDetectionResult& det);
    void openStoichiometryTableEditorDialog(StoichiometryTableAnnotation& table, uint32_t existingTableId);
    void copyStoichiometryTableToClipboard(const StoichiometryTableAnnotation& table, bool includeElnTemplate);
    ui3d::Mol3DWorkbenchWindow* spawnConnected3DWorkbench();

    static QVulkanInstance* sharedVkInstance_;
    QVulkanInstance* vkInstance_ = nullptr;
    const i18n::Language language_ = i18n::current();
    QString currentFilePath_;
    QByteArray savedDigest_;
    std::optional<QPoint> initialFramePosition_;
    QWidget* rightDrawer_ = nullptr;
    QAction* drawerAction_ = nullptr;
    std::optional<bool> drawerPreference_;
    QPointer<QMessageBox> languageNotice_;
    QMenu* windowMenu_ = nullptr;
    QToolButton* btnUndo_ = nullptr;
    QToolButton* btnRedo_ = nullptr;
    ChemCanvasController* controller_ = nullptr;
    VulkanChemWindow* vulkanWin_ = nullptr;
    QWidget* vulkanContainer_ = nullptr;
    QStackedWidget* canvasStack_ = nullptr;
    CanvasEditBackdropWidget* editBackdrop_ = nullptr;
    InlineCanvasTextEditor* inlineEditor_ = nullptr;

    CanvasRulerWidget* topRuler_ = nullptr;
    CanvasRulerWidget* leftRuler_ = nullptr;
    QScrollBar* hScrollBar_ = nullptr;
    QScrollBar* vScrollBar_ = nullptr;
    Rect2D lastScrollBounds_{};
    float lastScrollScale_ = 10.0f;
    Rect2D frozenScrollBounds_{};
    float frozenScrollScale_ = 10.0f;
    bool scrollDragFrozen_ = false;

    QAction* actAddPageRight_ = nullptr;
    QAction* actRemovePageRight_ = nullptr;
    QAction* actAddPageBelow_ = nullptr;
    QAction* actRemovePageBelow_ = nullptr;
    QPushButton* btnAddPageRight_ = nullptr;
    QPushButton* btnRemovePageRight_ = nullptr;
    QPushButton* btnAddPageBelow_ = nullptr;
    QPushButton* btnRemovePageBelow_ = nullptr;
    UpdateChecker* updateChecker_ = nullptr;
    uint64_t settingsUpdateReqId_ = 0;

    // Row 1 Top: Stroke, Start/End Arrowhead, Arrowhead Scale, Thickness, Ink Color & Fluorescent Marker
    QComboBox* startArrowCombo_ = nullptr;
    QComboBox* strokePatternCombo_ = nullptr;
    QComboBox* endArrowCombo_ = nullptr;
    QComboBox* popupStartArrowCombo_ = nullptr;
    QComboBox* popupShaftPatternCombo_ = nullptr;
    QComboBox* popupEndArrowCombo_ = nullptr;
    QDoubleSpinBox* arrowHeadScaleSpin_ = nullptr;
    QDoubleSpinBox* lineWidthSpin_ = nullptr;
    QPushButton* inkColorBtn_ = nullptr;
    QPushButton* customGlowBtn_ = nullptr;

    // Row 2 Top: Local Typography + Style + Bond Length + Bond Angle + Copy/Export
    QFontComboBox* fontCombo_ = nullptr;
    QDoubleSpinBox* fontSizeSpin_ = nullptr;
    QToolButton* btnBold_ = nullptr;
    QToolButton* btnItalic_ = nullptr;
    QToolButton* btnSubscript_ = nullptr;
    QToolButton* btnSuperscript_ = nullptr;
    QCheckBox* autoSubCheck_ = nullptr;
    QComboBox* presetCombo_ = nullptr;
    QDoubleSpinBox* bondLenSpin_ = nullptr;
    QDoubleSpinBox* bondAngleSpin_ = nullptr;
    QCheckBox* snapCheck_ = nullptr;

    // Left Palette Buttons
    QButtonGroup* leftToolGroup_ = nullptr;
    ExpandableToolButton* btnPan_ = nullptr;
    ExpandableToolButton* btnLasso_ = nullptr;
    ExpandableToolButton* btnMarquee_ = nullptr;
    QToolButton* btnLaunch3DWorkbench_ = nullptr;
    ExpandableToolButton* btnPerspective3D_ = nullptr;
    ExpandableToolButton* btnEraser_ = nullptr;
    ExpandableToolButton* btnHighlight_ = nullptr;
    ExpandableToolButton* btnPen_ = nullptr;
    ExpandableToolButton* btnAtomText_ = nullptr;
    ExpandableToolButton* btnBond_ = nullptr;
    ExpandableToolButton* btnChain_ = nullptr;
    ExpandableToolButton* btnRing_ = nullptr;
    ExpandableToolButton* btnRingFill_ = nullptr;
    ExpandableToolButton* btnArrow2e_ = nullptr;
    std::function<void()> lastArrowPaletteAction_;
    ExpandableToolButton* btnShapesAndArcs_ = nullptr;
    ExpandableToolButton* btnBracket_ = nullptr;
    BracketStyle lastBracketStyle_ = BracketStyle::Square;
    std::string lastBracketSup_ = "‡";
    std::string lastBracketSub_{};
    ExpandableToolButton* btnSymbols_ = nullptr;
    ExpandableToolButton* btnOrbitals_ = nullptr;
    ExpandableToolButton* btnLabTools_ = nullptr; // TLC Plate + Mass Spec Cleavage + Retrosynthesis + Stoichiometry Table!
    ActiveTool lastLabTool_ = ActiveTool::DrawTlcPlate;

    // Right Drawer Live HRMS & Elemental Analysis Card
    WrappingCardLabel* hrmsCardLabel_ = nullptr;

    // Bottom Status Bar
    QComboBox* zoomCombo_ = nullptr;
    QLabel* pageBadgeLabel_ = nullptr;
    QLabel* hintLabel_ = nullptr;
    QLabel* formulaMwLabel_ = nullptr;
    uint64_t cachedFormulaRev_ = 0;
    size_t cachedFormulaSelCount_ = ~size_t(0);
    uint32_t cachedPageRows_ = 0;
    uint32_t cachedPageCols_ = 0;
    bool updatingStyleUi_ = false;
    bool updatingStrokeUi_ = false;
};

} // namespace xdc
