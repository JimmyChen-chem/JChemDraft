// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "../mol3d/Mol3DTypes.hpp"
#include "../mol3d/SpectroscopyAndHessian.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QLabel>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QSlider>
#include <QSpinBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QTimer>
#include <QWidget>
#include <QWindow>
#include <vector>

namespace xdc::ui3d {

// High-DPI vector scientific plot canvas for Opt/IRC/Scan curves and FWHM-broadened IR/Raman/UV-Vis/ECD spectra
class ScientificPlotCanvas : public QWidget {
    Q_OBJECT
public:
    struct ThresholdLine {
        double yValue = 0.0;
        QString label;
    };

    explicit ScientificPlotCanvas(QWidget* parent = nullptr);

    void setSeriesData(const QString& title,
                       const QString& xLabel,
                       const QString& yLabel,
                       const std::vector<double>& xVals,
                       const std::vector<double>& yVals,
                       bool reverseX = false,
                       bool signedAroundZero = false,
                       bool discreteMarkers = false,
                       int highlightedPointIndex = -1,
                       int transitionStatePointIndex = -1);

    void setSticks(const std::vector<mol3d::SpectrumStick>& sticks, const QString& stickAxisLabel);
    void setThresholds(const std::vector<ThresholdLine>& thresholds);

    void paintPlot(QPainter& p, const QRectF& bounds) const;
    bool exportSvg(const QString& filePath) const;
    bool exportPng(const QString& filePath, int widthPx = 1800, int heightPx = 1080) const;

signals:
    void dataPointClicked(int index);
    void spectrumStickClicked(int stickIndex);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    QRectF plotAreaForBounds(const QRectF& bounds) const;
    void computeAxisRanges(double& xMin, double& xMax, double& yMin, double& yMax) const;

    QString title_;
    QString xLabel_;
    QString yLabel_;
    QString stickLabel_;
    std::vector<double> xVals_;
    std::vector<double> yVals_;
    std::vector<mol3d::SpectrumStick> sticks_;
    std::vector<ThresholdLine> thresholds_;
    bool reverseX_ = false;
    bool signedAroundZero_ = false;
    bool discreteMarkers_ = false;
    int highlightedIndex_ = -1;
    int tsIndex_ = -1;
    QPointF hoverPos_{-1.0, -1.0};
};

class AnalysisPlotsDialog : public QDialog {
    Q_OBJECT
public:
    explicit AnalysisPlotsDialog(mol3d::Mol3DDocument* docPtr, QWidget* parent = nullptr);

    void syncFromDocument(int preferredTab = -1, uint64_t docEpoch = 0);
    void notifyDocumentEpochChanged(uint64_t docEpoch);
    void highlightExternalFrame(bool isReactionPath, int sourceFrameIdx);
    void setOwnerWindow(QWindow* ownerWindow) { ownerWindow_ = ownerWindow; }

signals:
    // Updates 3D viewport transiently when user scrubs Opt / IRC / Scan steps or live manual-displacement slider
    void previewPositionsRequested(const std::vector<mol3d::Vec3d>& positions, const QString& stepDescription);
    // Synchronizes main-window trajectory track & active frame index when user clicks/plays curve points
    void activeTrajectorySelectionSynced(bool isReactionPath, int sourceFrameIndex);
    // Restores true committed document positions when dialog closes or transient preview is cancelled
    void previewClearRequested();
    // Controls harmonic normal mode animation (including customizable FPS & frequency speed Hz) & 3D green displacement arrows
    void normalModeVisualizationChanged(int modeIndex, bool animate, bool showVectors, double amplitudeAng,
                                        int fps, double cyclesPerSecHz);
    // Commits an undoable permanent 3D structural change (e.g. Manual Imaginary-Mode Displacement or Adopt Trajectory Frame)
    void commitDisplacedGeometryRequested(const std::vector<mol3d::Vec3d>& newPositions,
                                          uint64_t anchorEpoch,
                                          const QString& undoDescription);
    void aboutToModifyIsotopesInDocument();
    void isotopesModifiedInDocument();

protected:
    void closeEvent(QCloseEvent* event) override;
    void reject() override;

private slots:
    // Tab 1: Opt / IRC / Scan + Full Trajectory Playback
    void rebuildCurvePlot();
    void onCurvePointClicked(int ptIdx);
    void onReverseReactionPath();
    void onStepPrev();
    void onStepNext();
    void onToggleCurvePlayback(bool playing);
    void onCurvePlayTick();
    void onAdoptActiveCurveFrame();

    // Tab 2: Vibrations, Imaginary-Mode Manual Displacer & Isotopes
    void populateModesTable();
    void populateIsotopesTable();
    void onSelectedModeRowChanged();
    void onToggleModeAnimation(bool checked);
    void onManualDispSliderMoved(int sliderVal);
    void onManualDispSpinChanged(double alphaAng);
    void onApplyDisplacedGeometry();
    void onDeuterateAllHydrogens();
    void onResetNaturalIsotopes();
    void onLoadOrcaHessianFile();

    // Tab 3: FWHM Broadened Spectra (IR / Raman / UV-Vis / ECD)
    void onSpectrumKindChanged(int idx);
    void rebuildSpectrumPlot();
    void onSpectrumStickClicked(int stickIdx);
    void onExportSpectrumCsv();
    void onExportActivePlotSvg();
    void onExportActivePlotPng();

private:
    void stopPreviewAndAnimation();
    void applyLiveManualDisplacement(double alphaAng);
    void recomputeHessianIfAvailable();
    void updateExportButtonsForTab(int tabIdx);

    mol3d::Mol3DDocument* doc_ = nullptr;
    QPointer<QWindow> ownerWindow_;
    uint64_t currentDocEpoch_ = 0;
    uint64_t dispAnchorEpoch_ = 0;
    QTabWidget* tabs_ = nullptr;
    QPushButton* expCsvBtn_ = nullptr;
    QPushButton* expSvgBtn_ = nullptr;
    QPushButton* expPngBtn_ = nullptr;

    // --- Tab 1 widgets ---
    QComboBox* curveSourceCombo_ = nullptr;
    QComboBox* curveMetricCombo_ = nullptr;
    QComboBox* energyUnitCombo_ = nullptr;
    QPushButton* reversePathBtn_ = nullptr;
    QPushButton* curvePlayBtn_ = nullptr;
    QComboBox* curvePlayDirCombo_ = nullptr; // 0=Forward, 1=Reverse, 2=PingPong
    QCheckBox* curveLoopCheck_ = nullptr;
    QSpinBox* curveFpsSpin_ = nullptr;
    QSpinBox* curveStrideSpin_ = nullptr;
    QSlider* curveFrameSlider_ = nullptr;
    QPushButton* adoptCurveFrameBtn_ = nullptr;
    QTimer* curvePlayTimer_ = nullptr;
    int pingPongDir_ = +1;
    QLabel* curveStepInfoLabel_ = nullptr;
    ScientificPlotCanvas* curveCanvas_ = nullptr;
    std::vector<int> plottedSourceIndices_;
    int activeCurvePointIdx_ = -1;
    bool updatingUi_ = false;

    // --- Tab 2 widgets ---
    QTableWidget* modesTable_ = nullptr;
    QPushButton* animateModeBtn_ = nullptr;
    QCheckBox* showModeVectorsCheck_ = nullptr;
    QDoubleSpinBox* animAmpSpin_ = nullptr;
    QSpinBox* vibFpsSpin_ = nullptr;
    QDoubleSpinBox* vibSpeedHzSpin_ = nullptr;

    QSlider* manualDispSlider_ = nullptr;
    QDoubleSpinBox* manualDispSpin_ = nullptr;
    QPushButton* applyDispBtn_ = nullptr;
    std::vector<mol3d::Vec3d> dispAnchorPositions_;

    QLabel* hessianStatusLabel_ = nullptr;
    QTableWidget* isotopesTable_ = nullptr;

    // --- Tab 3 widgets ---
    QComboBox* specKindCombo_ = nullptr;       // 0=IR, 1=Raman, 2=UV-Vis, 3=ECD
    QComboBox* lineshapeCombo_ = nullptr;      // Gaussian, Lorentzian, Pseudo-Voigt
    QDoubleSpinBox* fwhmSpin_ = nullptr;
    QSlider* fwhmSlider_ = nullptr;
    QDoubleSpinBox* voigtWeightSpin_ = nullptr;
    QDoubleSpinBox* freqScaleSpin_ = nullptr;
    QCheckBox* irPercentTCheck_ = nullptr;
    QCheckBox* reverseCm1Check_ = nullptr;
    QComboBox* elecDomainCombo_ = nullptr;     // nm vs eV
    QDoubleSpinBox* rangeMinSpin_ = nullptr;
    QDoubleSpinBox* rangeMaxSpin_ = nullptr;
    QCheckBox* velocityGaugeCheck_ = nullptr;
    QCheckBox* invertEnantiomerCheck_ = nullptr;
    ScientificPlotCanvas* spectrumCanvas_ = nullptr;
    mol3d::SimulatedSpectrumCurve latestSpectrum_;
};

} // namespace xdc::ui3d
