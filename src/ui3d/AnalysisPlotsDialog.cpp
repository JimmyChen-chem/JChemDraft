// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "AnalysisPlotsDialog.hpp"
#include "../ui/I18n.hpp"
#include "../ui/ModernWidgets.hpp"

#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainterPath>
#include <QSaveFile>
#include <QScreen>
#include <QSignalBlocker>
#include <QSplitter>
#include <QSvgGenerator>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWindow>
#include <algorithm>
#include <cmath>

namespace xdc::ui3d {

namespace {
inline QString trUi(const char* zh) { return xdc::i18n::tr(zh); }
} // namespace

// ============================================================================
// ScientificPlotCanvas
// ============================================================================
ScientificPlotCanvas::ScientificPlotCanvas(QWidget* parent) : QWidget(parent) {
    setMinimumSize(260, 180);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setMouseTracking(true);
    setAutoFillBackground(true);
}

void ScientificPlotCanvas::setSeriesData(const QString& title,
                                         const QString& xLabel,
                                         const QString& yLabel,
                                         const std::vector<double>& xVals,
                                         const std::vector<double>& yVals,
                                         bool reverseX,
                                         bool signedAroundZero,
                                         bool discreteMarkers,
                                         int highlightedPointIndex,
                                         int transitionStatePointIndex) {
    title_ = title;
    xLabel_ = xLabel;
    yLabel_ = yLabel;
    xVals_ = xVals;
    yVals_ = yVals;
    reverseX_ = reverseX;
    signedAroundZero_ = signedAroundZero;
    discreteMarkers_ = discreteMarkers;
    highlightedIndex_ = highlightedPointIndex;
    tsIndex_ = transitionStatePointIndex;
    update();
}

void ScientificPlotCanvas::setSticks(const std::vector<mol3d::SpectrumStick>& sticks, const QString& stickAxisLabel) {
    sticks_ = sticks;
    stickLabel_ = stickAxisLabel;
    update();
}

void ScientificPlotCanvas::setThresholds(const std::vector<ThresholdLine>& thresholds) {
    thresholds_ = thresholds;
    update();
}

QRectF ScientificPlotCanvas::plotAreaForBounds(const QRectF& b) const {
    const double rightMargin = sticks_.empty() ? 28.0 : 68.0;
    return QRectF(b.left() + 74.0, b.top() + 38.0,
                  std::max(80.0, b.width() - 74.0 - rightMargin),
                  std::max(80.0, b.height() - 84.0));
}

void ScientificPlotCanvas::computeAxisRanges(double& xMin, double& xMax, double& yMin, double& yMax) const {
    if (xVals_.empty() || yVals_.empty()) {
        xMin = 0.0; xMax = 1.0; yMin = 0.0; yMax = 1.0;
        return;
    }
    xMin = *std::min_element(xVals_.begin(), xVals_.end());
    xMax = *std::max_element(xVals_.begin(), xVals_.end());
    if (std::abs(xMax - xMin) < 1e-9) { xMin -= 0.5; xMax += 0.5; }

    yMin = *std::min_element(yVals_.begin(), yVals_.end());
    yMax = *std::max_element(yVals_.begin(), yVals_.end());
    for (const auto& th : thresholds_) {
        yMin = std::min(yMin, th.yValue);
        yMax = std::max(yMax, th.yValue);
    }
    if (signedAroundZero_) {
        double m = std::max({std::abs(yMin), std::abs(yMax), 1e-6}) * 1.12;
        yMin = -m;
        yMax = +m;
    } else {
        double span = yMax - yMin;
        if (span < 1e-9) span = std::max(1.0, std::abs(yMax) * 0.1);
        yMin -= 0.06 * span;
        yMax += 0.10 * span;
    }
}

void ScientificPlotCanvas::paintPlot(QPainter& p, const QRectF& bounds) const {
    p.setRenderHint(QPainter::Antialiasing, true);
    p.fillRect(bounds, QColor(252, 253, 255));

    const QRectF pa = plotAreaForBounds(bounds);
    p.fillRect(pa, Qt::white);

    // Title
    QFont titleFont = p.font();
    titleFont.setPointSize(11);
    titleFont.setBold(true);
    p.setFont(titleFont);
    p.setPen(QColor(15, 23, 42));
    p.drawText(QRectF(bounds.left() + 12, bounds.top() + 6, bounds.width() - 24, 26), Qt::AlignCenter, title_);

    if (xVals_.empty() || yVals_.size() != xVals_.size()) {
        QFont emptyFont = p.font();
        emptyFont.setPointSize(10);
        emptyFont.setBold(false);
        p.setFont(emptyFont);
        p.setPen(QColor(100, 116, 139));
        p.drawRect(pa);
        p.drawText(pa, Qt::AlignCenter, trUi("当前文件中暂无此类别的计算数据"));
        return;
    }

    double xMin = 0, xMax = 1, yMin = 0, yMax = 1;
    computeAxisRanges(xMin, xMax, yMin, yMax);

    auto mapX = [&](double x) -> double {
        double t = (x - xMin) / (xMax - xMin);
        if (reverseX_) t = 1.0 - t;
        return pa.left() + t * pa.width();
    };
    auto mapY = [&](double y) -> double {
        double t = (y - yMin) / (yMax - yMin);
        return pa.bottom() - t * pa.height();
    };

    // Grid lines & ticks
    QFont tickFont = p.font();
    tickFont.setPointSize(9);
    tickFont.setBold(false);
    p.setFont(tickFont);

    const int nXTicks = 6;
    const int nYTicks = 5;
    for (int i = 0; i <= nXTicks; ++i) {
        double frac = double(i) / double(nXTicks);
        double xv = reverseX_ ? (xMax - frac * (xMax - xMin)) : (xMin + frac * (xMax - xMin));
        double px = pa.left() + frac * pa.width();
        p.setPen(QPen(QColor(226, 232, 240), 1.0, Qt::DotLine));
        p.drawLine(QPointF(px, pa.top()), QPointF(px, pa.bottom()));
        p.setPen(QColor(51, 65, 85));
        QString lbl = (std::abs(xMax - xMin) >= 40.0) ? QString::number(xv, 'f', 0) : QString::number(xv, 'f', 2);
        p.drawText(QRectF(px - 36, pa.bottom() + 4, 72, 18), Qt::AlignCenter, lbl);
    }

    for (int i = 0; i <= nYTicks; ++i) {
        double frac = double(i) / double(nYTicks);
        double yv = yMin + frac * (yMax - yMin);
        double py = pa.bottom() - frac * pa.height();
        p.setPen(QPen(QColor(226, 232, 240), 1.0, Qt::DotLine));
        p.drawLine(QPointF(pa.left(), py), QPointF(pa.right(), py));
        p.setPen(QColor(51, 65, 85));
        QString lbl = (std::abs(yMax - yMin) < 0.02) ? QString::number(yv, 'e', 2)
                    : (std::abs(yMax - yMin) >= 100.0) ? QString::number(yv, 'f', 0)
                                                       : QString::number(yv, 'f', 2);
        p.drawText(QRectF(bounds.left() + 4, py - 9, 66, 18), Qt::AlignRight | Qt::AlignVCenter, lbl);
    }

    // Zero baseline for ECD signed signals
    if (signedAroundZero_ && yMin < 0.0 && yMax > 0.0) {
        double y0 = mapY(0.0);
        p.setPen(QPen(QColor(148, 163, 184), 1.2, Qt::DashLine));
        p.drawLine(QPointF(pa.left(), y0), QPointF(pa.right(), y0));
    }

    // Convergence Threshold horizontal lines
    for (const auto& th : thresholds_) {
        if (th.yValue >= yMin && th.yValue <= yMax) {
            double py = mapY(th.yValue);
            p.setPen(QPen(QColor(22, 163, 74), 1.4, Qt::DashLine));
            p.drawLine(QPointF(pa.left(), py), QPointF(pa.right(), py));
            p.drawText(QRectF(pa.right() - 160, py - 16, 155, 15), Qt::AlignRight, th.label);
        }
    }

    // Impulse Sticks (IR/Raman/UV-Vis/ECD discrete transitions)
    if (!sticks_.empty()) {
        double maxAbsS = 1e-12;
        for (const auto& st : sticks_) maxAbsS = std::max(maxAbsS, std::abs(st.rawStrength));
        const double basePy = signedAroundZero_ ? mapY(0.0)
                            : ((yVals_.front() > 95.0 && yMax <= 115.0) ? mapY(100.0) : pa.bottom());
        p.setPen(QPen(QColor(220, 38, 38, 165), 1.5));
        for (const auto& st : sticks_) {
            if (st.positionX < xMin || st.positionX > xMax) continue;
            double sx = mapX(st.positionX);
            double normH = (st.rawStrength / maxAbsS);
            double sy = 0.0;
            if (signedAroundZero_) {
                sy = basePy - normH * (0.42 * pa.height());
            } else if (basePy < pa.center().y()) {
                // Peak-down %Transmittance
                sy = basePy + std::abs(normH) * (0.78 * pa.height());
            } else {
                sy = basePy - std::abs(normH) * (0.78 * pa.height());
            }
            p.drawLine(QPointF(sx, basePy), QPointF(sx, sy));
        }
    }

    // Main curve path
    QPainterPath path;
    for (size_t i = 0; i < xVals_.size(); ++i) {
        QPointF pt(mapX(xVals_[i]), mapY(yVals_[i]));
        if (i == 0) path.moveTo(pt);
        else path.lineTo(pt);
    }
    p.setPen(QPen(QColor(2, 132, 199), 2.1));
    p.setBrush(Qt::NoBrush);
    p.drawPath(path);

    // Discrete step markers (Opt / IRC / Scan)
    if (discreteMarkers_) {
        for (size_t i = 0; i < xVals_.size(); ++i) {
            QPointF pt(mapX(xVals_[i]), mapY(yVals_[i]));
            if (int(i) == tsIndex_) {
                // Golden diamond marker for Transition State!
                QPolygonF dia;
                dia << QPointF(pt.x(), pt.y() - 7.0) << QPointF(pt.x() + 7.0, pt.y())
                    << QPointF(pt.x(), pt.y() + 7.0) << QPointF(pt.x() - 7.0, pt.y());
                p.setPen(QPen(QColor(180, 83, 9), 1.6));
                p.setBrush(QColor(251, 191, 36));
                p.drawPolygon(dia);
            } else if (int(i) == highlightedIndex_) {
                p.setPen(QPen(QColor(185, 28, 28), 1.8));
                p.setBrush(QColor(239, 68, 68));
                p.drawEllipse(pt, 5.5, 5.5);
            } else {
                p.setPen(QPen(QColor(3, 105, 161), 1.3));
                p.setBrush(Qt::white);
                p.drawEllipse(pt, 3.6, 3.6);
            }
        }
    }

    // Hover crosshair readout
    if (pa.contains(hoverPos_)) {
        double tx = (hoverPos_.x() - pa.left()) / pa.width();
        if (reverseX_) tx = 1.0 - tx;
        double hx = xMin + tx * (xMax - xMin);
        double hy = yMin + ((pa.bottom() - hoverPos_.y()) / pa.height()) * (yMax - yMin);
        p.setPen(QPen(QColor(100, 116, 139, 130), 1.0, Qt::DashLine));
        p.drawLine(QPointF(hoverPos_.x(), pa.top()), QPointF(hoverPos_.x(), pa.bottom()));
        QString ro = QStringLiteral("X=%1, Y=%2").arg(hx, 0, 'f', 2).arg(hy, 0, 'g', 5);
        p.setPen(QColor(15, 23, 42));
        p.drawText(QRectF(pa.left() + 8, pa.top() + 4, 240, 18), Qt::AlignLeft, ro);
    }

    // Plot border & axis labels
    p.setPen(QPen(QColor(71, 85, 105), 1.2));
    p.setBrush(Qt::NoBrush);
    p.drawRect(pa);

    QFont axisFont = tickFont;
    axisFont.setBold(true);
    p.setFont(axisFont);
    p.setPen(QColor(15, 23, 42));
    p.drawText(QRectF(pa.left(), bounds.bottom() - 22, pa.width(), 20), Qt::AlignCenter, xLabel_);

    p.save();
    p.translate(bounds.left() + 16, pa.center().y());
    p.rotate(-90.0);
    p.drawText(QRectF(-pa.height() * 0.5, -10, pa.height(), 20), Qt::AlignCenter, yLabel_);
    p.restore();

    if (!sticks_.empty() && !stickLabel_.isEmpty()) {
        p.save();
        p.translate(bounds.right() - 14, pa.center().y());
        p.rotate(90.0);
        p.setPen(QColor(185, 28, 28));
        p.drawText(QRectF(-pa.height() * 0.5, -10, pa.height(), 20), Qt::AlignCenter, stickLabel_);
        p.restore();
    }
}

void ScientificPlotCanvas::paintEvent(QPaintEvent*) {
    QPainter p(this);
    paintPlot(p, rect());
}

void ScientificPlotCanvas::mousePressEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton || xVals_.empty()) return;
    const QRectF pa = plotAreaForBounds(rect());
    if (!pa.contains(e->position())) return;

    double xMin = 0, xMax = 1, yMin = 0, yMax = 1;
    computeAxisRanges(xMin, xMax, yMin, yMax);
    auto mapX = [&](double x) -> double {
        double t = (x - xMin) / (xMax - xMin);
        if (reverseX_) t = 1.0 - t;
        return pa.left() + t * pa.width();
    };
    auto mapY = [&](double y) -> double {
        double t = (y - yMin) / (yMax - yMin);
        return pa.bottom() - t * pa.height();
    };

    if (discreteMarkers_) {
        int bestIdx = -1;
        double bestDistSq = 24.0 * 24.0;
        for (size_t i = 0; i < xVals_.size(); ++i) {
            QPointF pt(mapX(xVals_[i]), mapY(yVals_[i]));
            double d2 = QPointF::dotProduct(pt - e->position(), pt - e->position());
            if (d2 < bestDistSq) { bestDistSq = d2; bestIdx = int(i); }
        }
        if (bestIdx >= 0) {
            highlightedIndex_ = bestIdx;
            update();
            emit dataPointClicked(bestIdx);
            return;
        }
    }

    if (!sticks_.empty()) {
        int bestStick = -1;
        double bestDx = 14.0;
        for (const auto& st : sticks_) {
            double dx = std::abs(mapX(st.positionX) - e->position().x());
            if (dx < bestDx) { bestDx = dx; bestStick = st.index; }
        }
        if (bestStick >= 0) emit spectrumStickClicked(bestStick);
    }
}

void ScientificPlotCanvas::mouseMoveEvent(QMouseEvent* e) {
    hoverPos_ = e->position();
    update();
}

void ScientificPlotCanvas::leaveEvent(QEvent*) {
    hoverPos_ = QPointF(-1.0, -1.0);
    update();
}

bool ScientificPlotCanvas::exportSvg(const QString& filePath) const {
    QSvgGenerator gen;
    gen.setFileName(filePath);
    gen.setSize(QSize(960, 560));
    gen.setViewBox(QRect(0, 0, 960, 560));
    gen.setTitle(title_);
    QPainter p;
    if (!p.begin(&gen)) return false;
    paintPlot(p, QRectF(0, 0, 960, 560));
    p.end();
    return true;
}

bool ScientificPlotCanvas::exportPng(const QString& filePath, int widthPx, int heightPx) const {
    QImage img(widthPx, heightPx, QImage::Format_ARGB32_Premultiplied);
    img.setDevicePixelRatio(2.0);
    img.fill(Qt::white);
    QPainter p(&img);
    paintPlot(p, QRectF(0, 0, widthPx / 2.0, heightPx / 2.0));
    p.end();
    return img.save(filePath, "PNG");
}

// ============================================================================
// AnalysisPlotsDialog
// ============================================================================
AnalysisPlotsDialog::AnalysisPlotsDialog(mol3d::Mol3DDocument* docPtr, QWidget* parent)
    : QDialog(parent, Qt::Window), doc_(docPtr) {
    setWindowTitle(trUi("量化观察、振动虚频消除与展宽光谱分析工作台 — JChemDraft 2.0"));
    if (QScreen* scr = QGuiApplication::primaryScreen()) {
        const QSize avail = scr->availableGeometry().size();
        setMinimumSize(QSize(500, 380).boundedTo(avail));
        resize(QSize(1060, 700).boundedTo(QSize(int(avail.width() * 0.92), int(avail.height() * 0.90))));
    } else {
        setMinimumSize(500, 380);
        resize(1060, 700);
    }

    auto* root = new QVBoxLayout(this);
    tabs_ = new QTabWidget(this);
    root->addWidget(tabs_, 1);

    // ------------------------------------------------------------------------
    // Tab 1: Opt Convergence / IRC / Relaxed PES Scan Curves
    // ------------------------------------------------------------------------
    auto* tab1 = new QWidget(tabs_);
    auto* t1Lay = new QVBoxLayout(tab1);
    auto* t1BarWrap = new QWidget(tab1);
    auto* t1Bar = new FlowLayout();
    t1Bar->setSpacing(6);

    curveSourceCombo_ = new QComboBox(tab1);
    curveSourceCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    curveSourceCombo_->setMinimumContentsLength(12);
    curveSourceCombo_->addItem(trUi("几何优化轨迹 (Opt Convergence)"), 0);
    curveSourceCombo_->addItem(trUi("IRC / 柔性势能面扫描 (Reaction Path)"), 1);

    curveMetricCombo_ = new QComboBox(tab1);
    curveMetricCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    curveMetricCombo_->setMinimumContentsLength(12);
    curveMetricCombo_->addItem(trUi("能量变化曲线 (Energy)"), 0);
    curveMetricCombo_->addItem(trUi("最大受力 / 梯度 (Max Force / Gradient)"), 1);
    curveMetricCombo_->addItem(trUi("均方根受力 / 梯度 (RMS Force / Gradient)"), 2);
    curveMetricCombo_->addItem(trUi("最大步长位移 (Max Displacement / Step)"), 3);
    curveMetricCombo_->addItem(trUi("均方根步长位移 (RMS Displacement / Step)"), 4);
    curveMetricCombo_->addItem(trUi("笛卡尔均方根力 (Cartesian RMS Force)"), 5);
    curveMetricCombo_->addItem(trUi("单步能量变化 |ΔE| (Stepwise |ΔE|)"), 6);

    energyUnitCombo_ = new QComboBox(tab1);
    energyUnitCombo_->addItem(QStringLiteral("ΔE (kcal/mol)"), 0);
    energyUnitCombo_->addItem(QStringLiteral("ΔE (kJ/mol)"), 1);
    energyUnitCombo_->addItem(QStringLiteral("ΔE (eV)"), 2);
    energyUnitCombo_->addItem(QStringLiteral("Total E (Hartree)"), 3);

    auto* prevBtn = new QPushButton(trUi("◀ 上一步"), tab1);
    auto* nextBtn = new QPushButton(trUi("下一步 ▶"), tab1);
    reversePathBtn_ = new QPushButton(trUi("⇄ 翻转 IRC 反应物/产物方向"), tab1);

    auto* gSrc = t1Bar->addGroup();
    gSrc->addWidget(new QLabel(trUi("数据源:"), tab1));
    gSrc->addWidget(curveSourceCombo_);
    auto* gMet = t1Bar->addGroup();
    gMet->addWidget(new QLabel(trUi("物理量:"), tab1));
    gMet->addWidget(curveMetricCombo_);
    gMet->addWidget(energyUnitCombo_);
    t1Bar->addWidget(reversePathBtn_);
    t1BarWrap->setLayout(t1Bar);
    t1Lay->addWidget(t1BarWrap);

    // Trajectory Playback Control Bar (Adaptive FlowLayout groups)
    auto* playBarWrap = new QWidget(tab1);
    auto* playBar = new FlowLayout();
    playBar->setSpacing(6);
    auto* firstBtn = new QPushButton(QStringLiteral("⏮"), tab1);
    firstBtn->setFixedWidth(32);
    firstBtn->setToolTip(trUi("跳至首帧"));
    prevBtn->setText(QStringLiteral("⏪"));
    prevBtn->setFixedWidth(34);
    prevBtn->setToolTip(trUi("按跳帧间隔退后"));
    curvePlayBtn_ = new QPushButton(trUi("▶ 播放轨迹"), tab1);
    curvePlayBtn_->setCheckable(true);
    nextBtn->setText(QStringLiteral("⏩"));
    nextBtn->setFixedWidth(34);
    nextBtn->setToolTip(trUi("按跳帧间隔前进"));
    auto* lastBtn = new QPushButton(QStringLiteral("⏭"), tab1);
    lastBtn->setFixedWidth(32);
    lastBtn->setToolTip(trUi("跳至末帧"));

    curvePlayDirCombo_ = new QComboBox(tab1);
    curvePlayDirCombo_->addItem(trUi("正放 (1→N)"), 0);
    curvePlayDirCombo_->addItem(trUi("倒放 (N→1)"), 1);
    curvePlayDirCombo_->addItem(trUi("往返 (1↔N)"), 2);

    curveLoopCheck_ = new QCheckBox(trUi("循环"), tab1);
    curveLoopCheck_->setChecked(true);

    curveFpsSpin_ = new QSpinBox(tab1);
    curveFpsSpin_->setRange(1, 120);
    curveFpsSpin_->setValue(10);
    curveFpsSpin_->setSuffix(QStringLiteral(" FPS"));

    curveStrideSpin_ = new QSpinBox(tab1);
    curveStrideSpin_->setRange(1, 50);
    curveStrideSpin_->setValue(1);
    curveStrideSpin_->setPrefix(trUi("间隔 "));
    curveStrideSpin_->setSuffix(trUi(" 帧"));

    curveFrameSlider_ = new QSlider(Qt::Horizontal, tab1);
    curveFrameSlider_->setRange(0, 0);
    curveFrameSlider_->setMinimumWidth(120);

    adoptCurveFrameBtn_ = new QPushButton(trUi("采纳此帧为当前构型"), tab1);
    adoptCurveFrameBtn_->setToolTip(trUi("将当前正在查看的轨迹帧永久应用为 3D 工作台的活动分子结构（支持 ⌘Z 撤销）"));

    auto* gTrans = playBar->addGroup();
    gTrans->addWidget(firstBtn);
    gTrans->addWidget(prevBtn);
    gTrans->addWidget(curvePlayBtn_);
    gTrans->addWidget(nextBtn);
    gTrans->addWidget(lastBtn);
    auto* gPlayOpt = playBar->addGroup();
    gPlayOpt->addWidget(curvePlayDirCombo_);
    gPlayOpt->addWidget(curveLoopCheck_);
    gPlayOpt->addWidget(new QLabel(trUi("速度:"), tab1));
    gPlayOpt->addWidget(curveFpsSpin_);
    gPlayOpt->addWidget(curveStrideSpin_);
    auto* gScrub = playBar->addGroup();
    gScrub->addWidget(curveFrameSlider_, 1);
    gScrub->addWidget(adoptCurveFrameBtn_);
    playBarWrap->setLayout(playBar);
    t1Lay->addWidget(playBarWrap);

    curvePlayTimer_ = new QTimer(this);
    curvePlayTimer_->setInterval(100);
    connect(curvePlayTimer_, &QTimer::timeout, this, &AnalysisPlotsDialog::onCurvePlayTick);
    connect(curvePlayBtn_, &QPushButton::toggled, this, &AnalysisPlotsDialog::onToggleCurvePlayback);
    connect(curveFpsSpin_, &QSpinBox::valueChanged, this, [this](int fps) {
        curvePlayTimer_->setInterval(std::max(8, int(std::lround(1000.0 / double(std::max(1, fps))))));
    });
    connect(firstBtn, &QPushButton::clicked, this, [this]() {
        if (!plottedSourceIndices_.empty()) onCurvePointClicked(0);
    });
    connect(lastBtn, &QPushButton::clicked, this, [this]() {
        if (!plottedSourceIndices_.empty()) onCurvePointClicked(int(plottedSourceIndices_.size()) - 1);
    });
    connect(curveFrameSlider_, &QSlider::valueChanged, this, [this](int idx) {
        if (updatingUi_) return;
        if (idx >= 0 && size_t(idx) < plottedSourceIndices_.size()) onCurvePointClicked(idx);
    });
    connect(adoptCurveFrameBtn_, &QPushButton::clicked, this, &AnalysisPlotsDialog::onAdoptActiveCurveFrame);

    curveCanvas_ = new ScientificPlotCanvas(tab1);
    t1Lay->addWidget(curveCanvas_, 1);

    curveStepInfoLabel_ = new QLabel(trUi("提示：点击曲线上任意数据点即可在 3D 主视口实时跳转查看该步分子构型。"), tab1);
    t1Lay->addWidget(curveStepInfoLabel_);
    tabs_->addTab(tab1, trUi("Opt 收敛 / IRC / 扫描曲线"));

    // ------------------------------------------------------------------------
    // Tab 2: Vibrations, Imaginary-Frequency Manual Displacer & Isotopes
    // ------------------------------------------------------------------------
    auto* tab2 = new QWidget(tabs_);
    auto* t2Split = new QSplitter(Qt::Horizontal, tab2);
    auto* t2Lay = new QVBoxLayout(tab2);
    t2Lay->addWidget(t2Split, 1);

    // Left: Vibrational Modes Table + Animation + Manual Imaginary-Mode Displacer
    auto* vibPanel = new QWidget(t2Split);
    auto* vibLay = new QVBoxLayout(vibPanel);
    vibLay->setContentsMargins(2, 2, 6, 2);

    modesTable_ = new QTableWidget(0, 7, vibPanel);
    modesTable_->setHorizontalHeaderLabels({trUi("模式"), trUi("对称性"), trUi("频率 (cm⁻¹)"),
                                            trUi("折合质量"), trUi("力常数"), trUi("红外强度 (km/mol)"), trUi("拉曼活性")});
    modesTable_->horizontalHeader()->setStretchLastSection(true);
    modesTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    modesTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    vibLay->addWidget(modesTable_, 1);

    auto* animRowWrap = new QWidget(vibPanel);
    auto* animRow = new FlowLayout();
    animRow->setSpacing(6);
    animateModeBtn_ = new QPushButton(trUi("▶ 播放振动动画"), animRowWrap);
    animateModeBtn_->setCheckable(true);
    showModeVectorsCheck_ = new QCheckBox(trUi("显示 3D 绿色位移矢量"), animRowWrap);
    showModeVectorsCheck_->setChecked(true);
    animAmpSpin_ = new QDoubleSpinBox(animRowWrap);
    animAmpSpin_->setRange(0.05, 1.80);
    animAmpSpin_->setSingleStep(0.05);
    animAmpSpin_->setValue(0.35);
    animAmpSpin_->setSuffix(QStringLiteral(" Å"));

    vibFpsSpin_ = new QSpinBox(animRowWrap);
    vibFpsSpin_->setRange(5, 120);
    vibFpsSpin_->setValue(60);
    vibFpsSpin_->setSuffix(QStringLiteral(" FPS"));

    vibSpeedHzSpin_ = new QDoubleSpinBox(animRowWrap);
    vibSpeedHzSpin_->setRange(0.20, 6.00);
    vibSpeedHzSpin_->setSingleStep(0.20);
    vibSpeedHzSpin_->setValue(1.35);
    vibSpeedHzSpin_->setSuffix(QStringLiteral(" Hz"));

    animRow->addWidget(animateModeBtn_);
    animRow->addWidget(showModeVectorsCheck_);
    auto* gAmp = animRow->addGroup();
    gAmp->addWidget(new QLabel(trUi("振幅:"), animRowWrap));
    gAmp->addWidget(animAmpSpin_);
    auto* gFps = animRow->addGroup();
    gFps->addWidget(new QLabel(trUi("帧率:"), animRowWrap));
    gFps->addWidget(vibFpsSpin_);
    auto* gHz = animRow->addGroup();
    gHz->addWidget(new QLabel(trUi("往复频率:"), animRowWrap));
    gHz->addWidget(vibSpeedHzSpin_);
    animRowWrap->setLayout(animRow);
    vibLay->addWidget(animRowWrap);

    auto* dispBox = new QGroupBox(trUi("虚频消除 / 沿选定简正模式手动微调构型 (Manual Displacement)"), vibPanel);
    auto* dispLay = new QVBoxLayout(dispBox);
    auto* dispRowWrap = new QWidget(dispBox);
    auto* dispRow1 = new FlowLayout();
    dispRow1->setSpacing(6);
    manualDispSlider_ = new QSlider(Qt::Horizontal, dispRowWrap);
    manualDispSlider_->setRange(-150, 150);
    manualDispSlider_->setValue(0);
    manualDispSlider_->setMinimumWidth(110);
    manualDispSpin_ = new QDoubleSpinBox(dispRowWrap);
    manualDispSpin_->setRange(-1.50, 1.50);
    manualDispSpin_->setDecimals(3);
    manualDispSpin_->setSingleStep(0.05);
    manualDispSpin_->setSuffix(QStringLiteral(" Å"));

    auto* minus03Btn = new QPushButton(QStringLiteral("-0.30 Å"), dispRowWrap);
    auto* zeroBtn = new QPushButton(trUi("归零复位"), dispRowWrap);
    auto* plus03Btn = new QPushButton(QStringLiteral("+0.30 Å"), dispRowWrap);
    applyDispBtn_ = new QPushButton(trUi("应用位移至当前 3D 结构 (可撤销)"), dispBox);

    auto* gAlpha = dispRow1->addGroup();
    gAlpha->addWidget(new QLabel(trUi("最大原子位移 α:"), dispRowWrap));
    gAlpha->addWidget(manualDispSlider_, 1);
    gAlpha->addWidget(manualDispSpin_);
    auto* gQuickD = dispRow1->addGroup();
    gQuickD->addWidget(minus03Btn);
    gQuickD->addWidget(zeroBtn);
    gQuickD->addWidget(plus03Btn);
    dispRowWrap->setLayout(dispRow1);
    dispLay->addWidget(dispRowWrap);
    dispLay->addWidget(applyDispBtn_);
    vibLay->addWidget(dispBox);

    // Right: Isotope Specification & Real-Time Hessian Re-Diagonalization
    auto* isoPanel = new QWidget(t2Split);
    auto* isoLay = new QVBoxLayout(isoPanel);
    isoLay->setContentsMargins(6, 2, 2, 2);

    hessianStatusLabel_ = new QLabel(isoPanel);
    hessianStatusLabel_->setWordWrap(true);
    isoLay->addWidget(hessianStatusLabel_);

    isotopesTable_ = new QTableWidget(0, 3, isoPanel);
    isotopesTable_->setHorizontalHeaderLabels({trUi("原子"), trUi("同位素设定"), trUi("精确质量 (amu)")});
    isotopesTable_->horizontalHeader()->setStretchLastSection(true);
    isoLay->addWidget(isotopesTable_, 1);

    auto* isoBtnsWrap = new QWidget(isoPanel);
    auto* isoBtns = new FlowLayout();
    isoBtns->setSpacing(5);
    auto* deutBtn = new QPushButton(trUi("一键全氘代 (H → D)"), isoBtnsWrap);
    auto* resetIsoBtn = new QPushButton(trUi("恢复天然丰度质量"), isoBtnsWrap);
    auto* loadHessBtn = new QPushButton(trUi("载入 ORCA .hess 力常数…"), isoBtnsWrap);
    isoBtns->addWidget(deutBtn);
    isoBtns->addWidget(resetIsoBtn);
    isoBtns->addWidget(loadHessBtn);
    isoBtnsWrap->setLayout(isoBtns);
    isoLay->addWidget(isoBtnsWrap);

    t2Split->addWidget(vibPanel);
    t2Split->addWidget(isoPanel);
    t2Split->setStretchFactor(0, 6);
    t2Split->setStretchFactor(1, 4);
    tabs_->addTab(tab2, trUi("振动分析 / 虚频调整 / 同位素"));

    // ------------------------------------------------------------------------
    // Tab 3: FWHM Broadened Spectra (IR / Raman / UV-Vis / ECD)
    // ------------------------------------------------------------------------
    auto* tab3 = new QWidget(tabs_);
    auto* t3Lay = new QVBoxLayout(tab3);

    auto* sRow1Wrap = new QWidget(tab3);
    auto* sRow1 = new FlowLayout();
    sRow1->setSpacing(6);
    specKindCombo_ = new QComboBox(sRow1Wrap);
    specKindCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    specKindCombo_->setMinimumContentsLength(10);
    specKindCombo_->addItem(trUi("红外光谱 (IR Spectrum)"), 0);
    specKindCombo_->addItem(trUi("拉曼光谱 (Raman Spectrum)"), 1);
    specKindCombo_->addItem(trUi("紫外-可见吸收光谱 (UV-Vis)"), 2);
    specKindCombo_->addItem(trUi("电子圆二色谱 (ECD)"), 3);

    lineshapeCombo_ = new QComboBox(sRow1Wrap);
    lineshapeCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    lineshapeCombo_->setMinimumContentsLength(10);
    lineshapeCombo_->addItem(trUi("Lorentzian 洛伦兹展宽"), int(mol3d::BroadeningLineshape::Lorentzian));
    lineshapeCombo_->addItem(trUi("Gaussian 高斯展宽"), int(mol3d::BroadeningLineshape::Gaussian));
    lineshapeCombo_->addItem(trUi("Pseudo-Voigt 混合展宽"), int(mol3d::BroadeningLineshape::PseudoVoigt));

    fwhmSpin_ = new QDoubleSpinBox(sRow1Wrap);
    fwhmSpin_->setRange(0.02, 200.0);
    fwhmSpin_->setDecimals(3);
    fwhmSpin_->setValue(12.0);
    fwhmSlider_ = new QSlider(Qt::Horizontal, sRow1Wrap);
    fwhmSlider_->setRange(10, 1200);
    fwhmSlider_->setValue(120);
    fwhmSlider_->setMinimumWidth(90);

    voigtWeightSpin_ = new QDoubleSpinBox(sRow1Wrap);
    voigtWeightSpin_->setRange(0.0, 1.0);
    voigtWeightSpin_->setSingleStep(0.1);
    voigtWeightSpin_->setValue(0.5);

    auto* gSk = sRow1->addGroup();
    gSk->addWidget(new QLabel(trUi("谱图类型:"), sRow1Wrap));
    gSk->addWidget(specKindCombo_);
    auto* gLs = sRow1->addGroup();
    gLs->addWidget(new QLabel(trUi("展宽线型:"), sRow1Wrap));
    gLs->addWidget(lineshapeCombo_);
    auto* gFw = sRow1->addGroup();
    gFw->addWidget(new QLabel(trUi("半高全宽 (FWHM):"), sRow1Wrap));
    gFw->addWidget(fwhmSpin_);
    gFw->addWidget(fwhmSlider_);
    auto* gVw = sRow1->addGroup();
    gVw->addWidget(new QLabel(trUi("Voigt 高斯权重:"), sRow1Wrap));
    gVw->addWidget(voigtWeightSpin_);
    sRow1Wrap->setLayout(sRow1);
    t3Lay->addWidget(sRow1Wrap);

    auto* sRow2Wrap = new QWidget(tab3);
    auto* sRow2 = new FlowLayout();
    sRow2->setSpacing(6);
    freqScaleSpin_ = new QDoubleSpinBox(sRow2Wrap);
    freqScaleSpin_->setRange(0.8000, 1.1500);
    freqScaleSpin_->setDecimals(4);
    freqScaleSpin_->setSingleStep(0.0050);
    freqScaleSpin_->setValue(1.0000);

    irPercentTCheck_ = new QCheckBox(trUi("透射率模式 (%T 峰朝下)"), sRow2Wrap);
    irPercentTCheck_->setChecked(true);
    reverseCm1Check_ = new QCheckBox(trUi("波数轴 4000 → 400 cm⁻¹"), sRow2Wrap);
    reverseCm1Check_->setChecked(true);

    elecDomainCombo_ = new QComboBox(sRow2Wrap);
    elecDomainCombo_->addItem(trUi("波长 λ (nm)"), int(mol3d::SpectrumDomainUnit::WavelengthNm));
    elecDomainCombo_->addItem(trUi("激发能 E (eV)"), int(mol3d::SpectrumDomainUnit::EnergyEv));

    rangeMinSpin_ = new QDoubleSpinBox(sRow2Wrap);
    rangeMinSpin_->setRange(0.1, 10000.0);
    rangeMinSpin_->setValue(400.0);
    rangeMaxSpin_ = new QDoubleSpinBox(sRow2Wrap);
    rangeMaxSpin_->setRange(0.5, 10000.0);
    rangeMaxSpin_->setValue(4000.0);

    velocityGaugeCheck_ = new QCheckBox(trUi("ECD 速度规范 R(vel)"), sRow2Wrap);
    velocityGaugeCheck_->setChecked(true);
    invertEnantiomerCheck_ = new QCheckBox(trUi("镜像对映体翻转 (-Δε)"), sRow2Wrap);

    auto* gFs = sRow2->addGroup();
    gFs->addWidget(new QLabel(trUi("频率校正因子:"), sRow2Wrap));
    gFs->addWidget(freqScaleSpin_);
    sRow2->addWidget(irPercentTCheck_);
    sRow2->addWidget(reverseCm1Check_);
    sRow2->addWidget(elecDomainCombo_);
    auto* gRng = sRow2->addGroup();
    gRng->addWidget(new QLabel(trUi("范围:"), sRow2Wrap));
    gRng->addWidget(rangeMinSpin_);
    gRng->addWidget(new QLabel(QStringLiteral("–"), sRow2Wrap));
    gRng->addWidget(rangeMaxSpin_);
    sRow2->addWidget(velocityGaugeCheck_);
    sRow2->addWidget(invertEnantiomerCheck_);
    sRow2Wrap->setLayout(sRow2);
    t3Lay->addWidget(sRow2Wrap);

    spectrumCanvas_ = new ScientificPlotCanvas(tab3);
    t3Lay->addWidget(spectrumCanvas_, 1);

    tabs_->addTab(tab3, trUi("IR / Raman / UV-Vis / ECD 光谱 (FWHM)"));

    // Bottom export, pin & close toolbar
    auto* botBarWrap = new QWidget(this);
    auto* botBar = new FlowLayout();
    botBar->setSpacing(6);
    auto* pinBtn = new QToolButton(botBarWrap);
    pinBtn->setCheckable(true);
    pinBtn->setChecked(false);
    pinBtn->setText(trUi("置顶窗口"));
    pinBtn->setToolTip(trUi("切换浮窗是否始终置顶：默认关闭，点击 3D 主窗口时本浮窗将自动智能下沉，不遮挡画布"));
    connect(pinBtn, &QToolButton::toggled, this, [this, pinBtn](bool pinned) {
        pinBtn->setText(pinned ? trUi("已置顶") : trUi("置顶窗口"));
        const QRect savedGeo = geometry();
        const bool wasVis = isVisible();
        setWindowFlag(Qt::WindowStaysOnTopHint, pinned);
        winId();
        if (QWindow* wh = windowHandle()) {
            // Setting transientParent on Pin makes Pin work reliably on Qt 6.2 Wayland xdg-shell as well as X11/macOS/Windows!
            wh->setTransientParent(pinned ? ownerWindow_.data() : nullptr);
        }
        if (wasVis) {
            show();
            if (savedGeo.isValid() && savedGeo.width() > 60 && savedGeo.height() > 60) {
                setGeometry(savedGeo);
            }
            raise();
        }
    });
    expCsvBtn_ = new QPushButton(trUi("导出光谱数据 (.csv)…"), botBarWrap);
    expSvgBtn_ = new QPushButton(trUi("导出当前图表 (.svg)…"), botBarWrap);
    expPngBtn_ = new QPushButton(trUi("导出高清图表 (.png)…"), botBarWrap);
    auto* closeBtn = new QPushButton(trUi("关闭窗口"), botBarWrap);
    botBar->addWidget(pinBtn);
    botBar->addWidget(expCsvBtn_);
    botBar->addWidget(expSvgBtn_);
    botBar->addWidget(expPngBtn_);
    botBar->addWidget(closeBtn);
    botBarWrap->setLayout(botBar);
    root->addWidget(botBarWrap);

    // Wire signals
    connect(curveSourceCombo_, &QComboBox::currentIndexChanged, this, &AnalysisPlotsDialog::rebuildCurvePlot);
    connect(curveMetricCombo_, &QComboBox::currentIndexChanged, this, &AnalysisPlotsDialog::rebuildCurvePlot);
    connect(energyUnitCombo_, &QComboBox::currentIndexChanged, this, &AnalysisPlotsDialog::rebuildCurvePlot);
    connect(curveCanvas_, &ScientificPlotCanvas::dataPointClicked, this, &AnalysisPlotsDialog::onCurvePointClicked);
    connect(reversePathBtn_, &QPushButton::clicked, this, &AnalysisPlotsDialog::onReverseReactionPath);
    connect(prevBtn, &QPushButton::clicked, this, &AnalysisPlotsDialog::onStepPrev);
    connect(nextBtn, &QPushButton::clicked, this, &AnalysisPlotsDialog::onStepNext);

    connect(modesTable_, &QTableWidget::currentCellChanged, this, [this](int, int, int, int) { onSelectedModeRowChanged(); });
    connect(animateModeBtn_, &QPushButton::toggled, this, &AnalysisPlotsDialog::onToggleModeAnimation);
    connect(showModeVectorsCheck_, &QCheckBox::toggled, this, [this]() { onSelectedModeRowChanged(); });
    connect(animAmpSpin_, &QDoubleSpinBox::valueChanged, this, [this]() { onSelectedModeRowChanged(); });
    connect(vibFpsSpin_, &QSpinBox::valueChanged, this, [this]() { onSelectedModeRowChanged(); });
    connect(vibSpeedHzSpin_, &QDoubleSpinBox::valueChanged, this, [this]() { onSelectedModeRowChanged(); });

    connect(manualDispSlider_, &QSlider::valueChanged, this, &AnalysisPlotsDialog::onManualDispSliderMoved);
    connect(manualDispSpin_, &QDoubleSpinBox::valueChanged, this, &AnalysisPlotsDialog::onManualDispSpinChanged);
    connect(minus03Btn, &QPushButton::clicked, this, [this]() { manualDispSpin_->setValue(-0.30); });
    connect(zeroBtn, &QPushButton::clicked, this, [this]() { manualDispSpin_->setValue(0.0); });
    connect(plus03Btn, &QPushButton::clicked, this, [this]() { manualDispSpin_->setValue(+0.30); });
    connect(applyDispBtn_, &QPushButton::clicked, this, &AnalysisPlotsDialog::onApplyDisplacedGeometry);

    connect(deutBtn, &QPushButton::clicked, this, &AnalysisPlotsDialog::onDeuterateAllHydrogens);
    connect(resetIsoBtn, &QPushButton::clicked, this, &AnalysisPlotsDialog::onResetNaturalIsotopes);
    connect(loadHessBtn, &QPushButton::clicked, this, &AnalysisPlotsDialog::onLoadOrcaHessianFile);

    connect(specKindCombo_, &QComboBox::currentIndexChanged, this, &AnalysisPlotsDialog::onSpectrumKindChanged);
    connect(lineshapeCombo_, &QComboBox::currentIndexChanged, this, &AnalysisPlotsDialog::rebuildSpectrumPlot);
    connect(fwhmSpin_, &QDoubleSpinBox::valueChanged, this, [this](double v) {
        if (updatingUi_) return;
        QSignalBlocker b(fwhmSlider_);
        int kind = specKindCombo_->currentIndex();
        fwhmSlider_->setValue(int(std::round(v * (kind >= 2 ? 500.0 : 10.0))));
        rebuildSpectrumPlot();
    });
    connect(fwhmSlider_, &QSlider::valueChanged, this, [this](int sv) {
        if (updatingUi_) return;
        QSignalBlocker b(fwhmSpin_);
        int kind = specKindCombo_->currentIndex();
        fwhmSpin_->setValue(double(sv) / (kind >= 2 ? 500.0 : 10.0));
        rebuildSpectrumPlot();
    });
    connect(voigtWeightSpin_, &QDoubleSpinBox::valueChanged, this, &AnalysisPlotsDialog::rebuildSpectrumPlot);
    connect(freqScaleSpin_, &QDoubleSpinBox::valueChanged, this, &AnalysisPlotsDialog::rebuildSpectrumPlot);
    connect(irPercentTCheck_, &QCheckBox::toggled, this, &AnalysisPlotsDialog::rebuildSpectrumPlot);
    connect(reverseCm1Check_, &QCheckBox::toggled, this, &AnalysisPlotsDialog::rebuildSpectrumPlot);
    connect(elecDomainCombo_, &QComboBox::currentIndexChanged, this, [this](int idx) {
        QSignalBlocker b1(rangeMinSpin_), b2(rangeMaxSpin_);
        if (idx == 0) { rangeMinSpin_->setValue(180.0); rangeMaxSpin_->setValue(550.0); }
        else { rangeMinSpin_->setValue(1.8); rangeMaxSpin_->setValue(7.5); }
        rebuildSpectrumPlot();
    });
    connect(rangeMinSpin_, &QDoubleSpinBox::valueChanged, this, &AnalysisPlotsDialog::rebuildSpectrumPlot);
    connect(rangeMaxSpin_, &QDoubleSpinBox::valueChanged, this, &AnalysisPlotsDialog::rebuildSpectrumPlot);
    connect(velocityGaugeCheck_, &QCheckBox::toggled, this, &AnalysisPlotsDialog::rebuildSpectrumPlot);
    connect(invertEnantiomerCheck_, &QCheckBox::toggled, this, &AnalysisPlotsDialog::rebuildSpectrumPlot);
    connect(spectrumCanvas_, &ScientificPlotCanvas::spectrumStickClicked, this, &AnalysisPlotsDialog::onSpectrumStickClicked);

    connect(tabs_, &QTabWidget::currentChanged, this, &AnalysisPlotsDialog::updateExportButtonsForTab);
    connect(expCsvBtn_, &QPushButton::clicked, this, &AnalysisPlotsDialog::onExportSpectrumCsv);
    connect(expSvgBtn_, &QPushButton::clicked, this, &AnalysisPlotsDialog::onExportActivePlotSvg);
    connect(expPngBtn_, &QPushButton::clicked, this, &AnalysisPlotsDialog::onExportActivePlotPng);
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::close);

    syncFromDocument();
}

void AnalysisPlotsDialog::updateExportButtonsForTab(int tabIdx) {
    // Tab 0 = Opt/IRC/Scan plot, Tab 1 = Vibrations/Isotopes table (no plot!), Tab 2 = FWHM Spectra plot
    if (expCsvBtn_) expCsvBtn_->setEnabled(tabIdx == 2 && !latestSpectrum_.xValues.empty());
    if (expSvgBtn_) expSvgBtn_->setEnabled(tabIdx == 0 || tabIdx == 2);
    if (expPngBtn_) expPngBtn_->setEnabled(tabIdx == 0 || tabIdx == 2);
}

void AnalysisPlotsDialog::stopPreviewAndAnimation() {
    if (curvePlayTimer_ && curvePlayTimer_->isActive()) {
        curvePlayTimer_->stop();
    }
    if (curvePlayBtn_ && curvePlayBtn_->isChecked()) {
        QSignalBlocker b(curvePlayBtn_);
        curvePlayBtn_->setChecked(false);
        curvePlayBtn_->setText(trUi("▶ 播放轨迹"));
    }
    if (animateModeBtn_ && animateModeBtn_->isChecked()) {
        QSignalBlocker b(animateModeBtn_);
        animateModeBtn_->setChecked(false);
        animateModeBtn_->setText(trUi("▶ 播放振动动画"));
    }
    if (manualDispSpin_ && manualDispSlider_ && std::abs(manualDispSpin_->value()) > 1e-6) {
        QSignalBlocker b1(manualDispSpin_), b2(manualDispSlider_);
        manualDispSpin_->setValue(0.0);
        manualDispSlider_->setValue(0);
    }
    emit normalModeVisualizationChanged(-1, false, false,
                                        animAmpSpin_ ? animAmpSpin_->value() : 0.35,
                                        vibFpsSpin_ ? vibFpsSpin_->value() : 60,
                                        vibSpeedHzSpin_ ? vibSpeedHzSpin_->value() : 1.35);
    emit previewClearRequested();
}

void AnalysisPlotsDialog::closeEvent(QCloseEvent* event) {
    stopPreviewAndAnimation();
    QDialog::closeEvent(event);
}

void AnalysisPlotsDialog::reject() {
    stopPreviewAndAnimation();
    QDialog::reject();
}

void AnalysisPlotsDialog::notifyDocumentEpochChanged(uint64_t docEpoch) {
    currentDocEpoch_ = docEpoch;
    if (!doc_) return;
    dispAnchorPositions_ = doc_->snapshotPositions();
    dispAnchorEpoch_ = currentDocEpoch_;
    if (manualDispSpin_ && manualDispSlider_ && std::abs(manualDispSpin_->value()) > 1e-6) {
        QSignalBlocker b1(manualDispSpin_), b2(manualDispSlider_);
        manualDispSpin_->setValue(0.0);
        manualDispSlider_->setValue(0);
    }
    if (doc_->normalModes.empty() && modesTable_ && modesTable_->rowCount() > 0) {
        populateModesTable();
    }
    if (isotopesTable_ && size_t(isotopesTable_->rowCount()) != doc_->atoms.size()) {
        populateIsotopesTable();
    }
}

void AnalysisPlotsDialog::syncFromDocument(int preferredTab, uint64_t docEpoch) {
    if (!doc_) return;
    if (docEpoch != 0) currentDocEpoch_ = docEpoch;
    dispAnchorPositions_ = doc_->snapshotPositions();
    dispAnchorEpoch_ = currentDocEpoch_;
    if (manualDispSpin_ && manualDispSlider_ && std::abs(manualDispSpin_->value()) > 1e-6) {
        QSignalBlocker b1(manualDispSpin_), b2(manualDispSlider_);
        manualDispSpin_->setValue(0.0);
        manualDispSlider_->setValue(0);
    }

    // Auto-select Reaction Path if IRC/Scan is present, or UV-Vis if TD-DFT transitions are present without modes
    if (!doc_->reactionPath.empty() && doc_->trajectory.size() <= 1) {
        QSignalBlocker b(curveSourceCombo_);
        curveSourceCombo_->setCurrentIndex(1);
    }
    if (doc_->normalModes.empty() && !doc_->electronicTransitions.empty()) {
        QSignalBlocker b(specKindCombo_);
        specKindCombo_->setCurrentIndex(2);
        onSpectrumKindChanged(2);
    }

    populateModesTable();
    populateIsotopesTable();
    rebuildCurvePlot();
    rebuildSpectrumPlot();

    if (preferredTab >= 0 && preferredTab < tabs_->count()) {
        tabs_->setCurrentIndex(preferredTab);
    }
    updateExportButtonsForTab(tabs_->currentIndex());
}

void AnalysisPlotsDialog::rebuildCurvePlot() {
    if (!doc_) return;
    const int src = curveSourceCombo_->currentIndex();
    const int metric = curveMetricCombo_->currentIndex();
    const int eUnit = energyUnitCombo_->currentIndex();

    reversePathBtn_->setVisible(src == 1);
    if (src == 1) {
        reversePathBtn_->setText(doc_->reactionPathKind == mol3d::ReactionPathKind::IntrinsicReactionCoord
                                     ? trUi("⇄ 翻转 IRC 反应物/产物方向")
                                     : trUi("⇄ 反转扫描路径顺序"));
    }
    energyUnitCombo_->setEnabled(metric == 0);

    plottedSourceIndices_.clear();
    std::vector<double> xs, ys;
    std::vector<ScientificPlotCanvas::ThresholdLine> ths;
    QString title, xLbl, yLbl;
    int tsIdx = -1;

    auto scaleRelEnergy = [&](double eEh, double refEh) -> double {
        if (eUnit == 3) return eEh;
        double dEh = eEh - refEh;
        if (eUnit == 0) return dEh * mol3d::kHartreeToKcalMol;
        if (eUnit == 1) return dEh * mol3d::kHartreeToKcalMol * 4.184;
        return dEh * mol3d::kHartreeToEv;
    };
    QString eUnitStr = (eUnit == 0) ? QStringLiteral("ΔE (kcal/mol)")
                     : (eUnit == 1) ? QStringLiteral("ΔE (kJ/mol)")
                     : (eUnit == 2) ? QStringLiteral("ΔE (eV)")
                                    : QStringLiteral("Energy (Eh)");

    if (src == 0) {
        // Optimization trajectory
        xLbl = trUi("优化步数 (Step)");
        double refE = 0.0;
        for (const auto& fr : doc_->trajectory) {
            if (fr.hasEnergy) { refE = fr.energyHartree; break; }
        }
        double thrVal = 0.0;
        bool hasThr = false;

        for (size_t i = 0; i < doc_->trajectory.size(); ++i) {
            const auto& fr = doc_->trajectory[i];
            if (metric == 0 && fr.hasEnergy) {
                xs.push_back(double(fr.stepNumber));
                ys.push_back(scaleRelEnergy(fr.energyHartree, refE));
                plottedSourceIndices_.push_back(int(i));
            } else if (metric == 1 && fr.hasMaxForce) {
                xs.push_back(double(fr.stepNumber));
                ys.push_back(fr.maxForceAu);
                plottedSourceIndices_.push_back(int(i));
                thrVal = fr.maxForceThreshold; hasThr = (thrVal > 0.0);
            } else if (metric == 2 && fr.hasRmsForce) {
                xs.push_back(double(fr.stepNumber));
                ys.push_back(fr.rmsForceAu);
                plottedSourceIndices_.push_back(int(i));
                thrVal = fr.rmsForceThreshold; hasThr = (thrVal > 0.0);
            } else if (metric == 3 && fr.hasMaxDisplacement) {
                xs.push_back(double(fr.stepNumber));
                ys.push_back(fr.maxDisplacementAu);
                plottedSourceIndices_.push_back(int(i));
                thrVal = fr.maxDispThreshold; hasThr = (thrVal > 0.0);
            } else if (metric == 4 && fr.hasRmsDisplacement) {
                xs.push_back(double(fr.stepNumber));
                ys.push_back(fr.rmsDisplacementAu);
                plottedSourceIndices_.push_back(int(i));
                thrVal = fr.rmsDispThreshold; hasThr = (thrVal > 0.0);
            } else if (metric == 5 && fr.hasCartesianForces) {
                xs.push_back(double(fr.stepNumber));
                ys.push_back(fr.cartesianRmsForceEhBohr);
                plottedSourceIndices_.push_back(int(i));
            } else if (metric == 6) {
                double dE = 0.0;
                bool okDe = false;
                if (fr.hasEnergyChange) {
                    dE = std::abs(fr.energyChangeHartree);
                    okDe = true;
                } else if (i > 0 && fr.hasEnergy && doc_->trajectory[i - 1].hasEnergy) {
                    dE = std::abs(fr.energyHartree - doc_->trajectory[i - 1].energyHartree);
                    okDe = true;
                }
                if (okDe) {
                    xs.push_back(double(fr.stepNumber));
                    ys.push_back(dE);
                    plottedSourceIndices_.push_back(int(i));
                    if (fr.energyChangeThreshold > 0.0) {
                        thrVal = fr.energyChangeThreshold;
                        hasThr = true;
                    }
                }
            }
        }
        title = trUi("几何优化收敛曲线 — %1").arg(curveMetricCombo_->currentText());
        yLbl = (metric == 0) ? eUnitStr : (metric == 6 ? QStringLiteral("|ΔE| (Eh)") : QStringLiteral("Value (a.u.)"));
        if (hasThr) {
            ths.push_back({thrVal, trUi("收敛阈值 %1").arg(thrVal, 0, 'f', 6)});
        }
        if (activeCurvePointIdx_ < 0 || size_t(activeCurvePointIdx_) >= xs.size()) {
            activeCurvePointIdx_ = xs.empty() ? -1 : int(xs.size()) - 1;
        }
    } else {
        // IRC / Relaxed PES Scan
        xLbl = QString::fromStdString(doc_->reactionCoordUnitLabel.empty() ? "Reaction Coordinate" : doc_->reactionCoordUnitLabel);
        double refE = 0.0;
        for (const auto& rp : doc_->reactionPath) {
            if (rp.hasEnergy) { refE = rp.energyHartree; break; }
        }
        for (size_t i = 0; i < doc_->reactionPath.size(); ++i) {
            const auto& rp = doc_->reactionPath[i];
            bool emitPt = false;
            double yVal = 0.0;
            if (metric == 0 && rp.hasEnergy) {
                yVal = scaleRelEnergy(rp.energyHartree, refE);
                emitPt = true;
            } else if (metric == 1 && rp.hasGradient) {
                yVal = rp.maxGradientAu;
                emitPt = true;
            } else if (metric == 2 && rp.hasGradient) {
                yVal = rp.rmsGradientAu;
                emitPt = true;
            } else if (metric == 6 && i > 0 && rp.hasEnergy && doc_->reactionPath[i - 1].hasEnergy) {
                yVal = std::abs(rp.energyHartree - doc_->reactionPath[i - 1].energyHartree);
                emitPt = true;
            }
            if (emitPt) {
                if (rp.isTransitionState) tsIdx = int(xs.size());
                xs.push_back(rp.reactionCoord);
                ys.push_back(yVal);
                plottedSourceIndices_.push_back(int(i));
            }
        }
        title = (doc_->reactionPathKind == mol3d::ReactionPathKind::IntrinsicReactionCoord)
            ? trUi("IRC 内禀反应坐标能量剖面 (菱形标记 = TS 过渡态)")
            : trUi("柔性势能面扫描曲线 (Relaxed PES Scan)");
        yLbl = (metric == 0) ? eUnitStr : (metric == 6 ? QStringLiteral("|ΔE| (Eh)") : QStringLiteral("Gradient (a.u.)"));
        if (activeCurvePointIdx_ < 0 || size_t(activeCurvePointIdx_) >= xs.size()) {
            activeCurvePointIdx_ = (tsIdx >= 0) ? tsIdx : (xs.empty() ? -1 : 0);
        }
    }

    curveCanvas_->setSticks({}, QString());
    curveCanvas_->setThresholds(ths);
    curveCanvas_->setSeriesData(title, xLbl, yLbl, xs, ys, false, false, true, activeCurvePointIdx_, tsIdx);

    if (curveFrameSlider_) {
        QSignalBlocker bs(curveFrameSlider_);
        curveFrameSlider_->setRange(0, std::max(0, int(plottedSourceIndices_.size()) - 1));
        curveFrameSlider_->setValue(std::max(0, activeCurvePointIdx_));
        curveFrameSlider_->setEnabled(plottedSourceIndices_.size() > 1);
    }
}

void AnalysisPlotsDialog::highlightExternalFrame(bool isReactionPath, int sourceFrameIdx) {
    if (!doc_) return;
    int targetSrc = isReactionPath ? 1 : 0;
    if (curveSourceCombo_->currentIndex() != targetSrc) {
        QSignalBlocker b(curveSourceCombo_);
        curveSourceCombo_->setCurrentIndex(targetSrc);
        rebuildCurvePlot();
    }
    for (size_t k = 0; k < plottedSourceIndices_.size(); ++k) {
        if (plottedSourceIndices_[k] == sourceFrameIdx) {
            activeCurvePointIdx_ = int(k);
            rebuildCurvePlot();
            break;
        }
    }
}

void AnalysisPlotsDialog::onCurvePointClicked(int ptIdx) {
    if (!doc_ || ptIdx < 0 || size_t(ptIdx) >= plottedSourceIndices_.size()) return;
    activeCurvePointIdx_ = ptIdx;
    const int srcIdx = plottedSourceIndices_[size_t(ptIdx)];
    const int src = curveSourceCombo_->currentIndex();
    if (src == 0 && srcIdx >= 0 && size_t(srcIdx) < doc_->trajectory.size()) {
        const auto& fr = doc_->trajectory[size_t(srcIdx)];
        QString desc = trUi("优化步 #%1/%2  E = %3 Eh")
                           .arg(fr.stepNumber)
                           .arg(doc_->trajectory.size())
                           .arg(fr.energyHartree, 0, 'f', 8);
        curveStepInfoLabel_->setText(desc);
        emit activeTrajectorySelectionSynced(false, srcIdx);
        if (fr.positions.size() == doc_->atoms.size()) {
            emit previewPositionsRequested(fr.positions, desc);
        } else {
            emit previewClearRequested();
        }
    } else if (src == 1 && srcIdx >= 0 && size_t(srcIdx) < doc_->reactionPath.size()) {
        const auto& rp = doc_->reactionPath[size_t(srcIdx)];
        QString desc = trUi("路径点 #%1  s = %2  E = %3 Eh %4")
                           .arg(srcIdx + 1)
                           .arg(rp.reactionCoord, 0, 'f', 4)
                           .arg(rp.energyHartree, 0, 'f', 8)
                           .arg(rp.isTransitionState ? QStringLiteral("[TS]") : QString());
        curveStepInfoLabel_->setText(desc);
        emit activeTrajectorySelectionSynced(true, srcIdx);
        if (rp.positions.size() == doc_->atoms.size()) {
            emit previewPositionsRequested(rp.positions, desc);
        } else {
            emit previewClearRequested();
        }
    }
    rebuildCurvePlot();
}

void AnalysisPlotsDialog::onReverseReactionPath() {
    if (!doc_ || doc_->reactionPath.empty()) return;
    std::reverse(doc_->reactionPath.begin(), doc_->reactionPath.end());
    if (doc_->reactionPathKind == mol3d::ReactionPathKind::IntrinsicReactionCoord) {
        for (auto& p : doc_->reactionPath) p.reactionCoord = -p.reactionCoord;
    }
    activeCurvePointIdx_ = -1;
    rebuildCurvePlot();
}

void AnalysisPlotsDialog::onStepPrev() {
    int stride = curveStrideSpin_ ? std::max(1, curveStrideSpin_->value()) : 1;
    if (activeCurvePointIdx_ > 0) {
        onCurvePointClicked(std::max(0, activeCurvePointIdx_ - stride));
    }
}

void AnalysisPlotsDialog::onStepNext() {
    int maxN = int(plottedSourceIndices_.size());
    int stride = curveStrideSpin_ ? std::max(1, curveStrideSpin_->value()) : 1;
    if (activeCurvePointIdx_ + 1 < maxN) {
        onCurvePointClicked(std::min(maxN - 1, activeCurvePointIdx_ + stride));
    }
}

void AnalysisPlotsDialog::onToggleCurvePlayback(bool playing) {
    if (!curvePlayBtn_ || !curvePlayTimer_) return;
    if (playing && plottedSourceIndices_.size() <= 1) {
        QSignalBlocker b(curvePlayBtn_);
        curvePlayBtn_->setChecked(false);
        return;
    }
    curvePlayBtn_->setText(playing ? trUi("⏸ 暂停播放") : trUi("▶ 播放轨迹"));
    if (playing) {
        if (animateModeBtn_ && animateModeBtn_->isChecked()) {
            animateModeBtn_->setChecked(false);
        }
        const int dirMode = curvePlayDirCombo_ ? curvePlayDirCombo_->currentData().toInt() : 0;
        const int maxN = int(plottedSourceIndices_.size());
        if (dirMode == 0 && activeCurvePointIdx_ >= maxN - 1) activeCurvePointIdx_ = 0;
        else if (dirMode == 1 && activeCurvePointIdx_ <= 0) activeCurvePointIdx_ = maxN - 1;
        pingPongDir_ = (dirMode == 1) ? -1 : +1;
        int fps = curveFpsSpin_ ? std::max(1, curveFpsSpin_->value()) : 10;
        curvePlayTimer_->setInterval(std::max(8, int(std::lround(1000.0 / double(fps)))));
        onCurvePointClicked(std::clamp(activeCurvePointIdx_, 0, maxN - 1));
        curvePlayTimer_->start();
    } else {
        curvePlayTimer_->stop();
    }
}

void AnalysisPlotsDialog::onCurvePlayTick() {
    const int n = int(plottedSourceIndices_.size());
    if (n <= 1) {
        onToggleCurvePlayback(false);
        return;
    }
    const int dirMode = curvePlayDirCombo_ ? curvePlayDirCombo_->currentData().toInt() : 0;
    const int stride = curveStrideSpin_ ? std::max(1, curveStrideSpin_->value()) : 1;
    const bool loop = !curveLoopCheck_ || curveLoopCheck_->isChecked();
    int cur = std::clamp(activeCurvePointIdx_, 0, n - 1);
    int next = cur;

    if (dirMode == 0) { // Forward (1 -> N)
        next = cur + stride;
        if (next >= n) {
            if (cur < n - 1) {
                next = n - 1;
            } else if (loop) {
                next = 0;
            } else {
                QSignalBlocker b(curvePlayBtn_);
                curvePlayBtn_->setChecked(false);
                onToggleCurvePlayback(false);
                return;
            }
        }
    } else if (dirMode == 1) { // Reverse (N -> 1)
        next = cur - stride;
        if (next < 0) {
            if (cur > 0) {
                next = 0;
            } else if (loop) {
                next = n - 1;
            } else {
                QSignalBlocker b(curvePlayBtn_);
                curvePlayBtn_->setChecked(false);
                onToggleCurvePlayback(false);
                return;
            }
        }
    } else { // Ping-Pong (1 <-> N)
        next = cur + pingPongDir_ * stride;
        if (next >= n) {
            if (cur < n - 1) {
                next = n - 1;
            } else {
                pingPongDir_ = -1;
                next = std::max(0, n - 1 - stride);
            }
        } else if (next < 0) {
            if (cur > 0) {
                next = 0;
            } else if (loop) {
                pingPongDir_ = +1;
                next = std::min(n - 1, stride);
            } else {
                QSignalBlocker b(curvePlayBtn_);
                curvePlayBtn_->setChecked(false);
                onToggleCurvePlayback(false);
                return;
            }
        }
    }
    onCurvePointClicked(next);
}

void AnalysisPlotsDialog::onAdoptActiveCurveFrame() {
    if (!doc_ || activeCurvePointIdx_ < 0 || size_t(activeCurvePointIdx_) >= plottedSourceIndices_.size()) return;
    if (curvePlayBtn_ && curvePlayBtn_->isChecked()) {
        curvePlayBtn_->setChecked(false);
    }
    const int srcIdx = plottedSourceIndices_[size_t(activeCurvePointIdx_)];
    const int src = curveSourceCombo_->currentIndex();
    const std::vector<mol3d::Vec3d>* posPtr = nullptr;
    QString label;
    if (src == 0 && srcIdx >= 0 && size_t(srcIdx) < doc_->trajectory.size()) {
        posPtr = &doc_->trajectory[size_t(srcIdx)].positions;
        label = trUi("采纳优化轨迹第 %1 帧为当前工作构型").arg(doc_->trajectory[size_t(srcIdx)].stepNumber);
    } else if (src == 1 && srcIdx >= 0 && size_t(srcIdx) < doc_->reactionPath.size()) {
        posPtr = &doc_->reactionPath[size_t(srcIdx)].positions;
        label = trUi("采纳反应路径点 #%1 (s=%2) 为当前工作构型")
                    .arg(srcIdx + 1)
                    .arg(doc_->reactionPath[size_t(srcIdx)].reactionCoord, 0, 'f', 4);
    }
    if (posPtr && posPtr->size() == doc_->atoms.size()) {
        emit commitDisplacedGeometryRequested(*posPtr, currentDocEpoch_, label);
    }
}

void AnalysisPlotsDialog::populateModesTable() {
    if (!doc_) return;
    QSignalBlocker b(modesTable_);
    modesTable_->setRowCount(int(doc_->normalModes.size()));
    int firstImagRow = -1;

    for (size_t i = 0; i < doc_->normalModes.size(); ++i) {
        const auto& m = doc_->normalModes[i];
        const bool isImag = (m.frequencyCm1 < 0.0);
        if (isImag && firstImagRow < 0) firstImagRow = int(i);

        auto makeItem = [&](const QString& txt) {
            auto* it = new QTableWidgetItem(txt);
            it->setFlags(it->flags() & ~Qt::ItemIsEditable);
            if (isImag) {
                it->setForeground(QColor(185, 28, 28));
                QFont f = it->font();
                f.setBold(true);
                it->setFont(f);
            }
            return it;
        };

        QString freqTxt = QString::number(m.frequencyCm1, 'f', 2) + (isImag ? trUi("  [虚频]") : QString());
        modesTable_->setItem(int(i), 0, makeItem(QString::number(i + 1)));
        modesTable_->setItem(int(i), 1, makeItem(QString::fromStdString(m.symmetry.empty() ? "A" : m.symmetry)));
        modesTable_->setItem(int(i), 2, makeItem(freqTxt));
        modesTable_->setItem(int(i), 3, makeItem(m.reducedMassAmu > 0 ? QString::number(m.reducedMassAmu, 'f', 3) : QStringLiteral("—")));
        modesTable_->setItem(int(i), 4, makeItem(std::abs(m.forceConstantMdyneAng) > 1e-6 ? QString::number(m.forceConstantMdyneAng, 'f', 3) : QStringLiteral("—")));
        modesTable_->setItem(int(i), 5, makeItem(m.hasIrIntensity ? QString::number(m.irIntensity, 'f', 2) : QStringLiteral("N/A")));
        modesTable_->setItem(int(i), 6, makeItem(m.hasRamanActivity ? QString::number(m.ramanActivity, 'f', 2) : QStringLiteral("—")));
    }

    if (!doc_->normalModes.empty()) {
        modesTable_->selectRow(firstImagRow >= 0 ? firstImagRow : 0);
    }
}

void AnalysisPlotsDialog::populateIsotopesTable() {
    if (!doc_) return;
    if (doc_->cartesianHessian.valid) {
        hessianStatusLabel_->setText(trUi("✓ 已载入解析笛卡尔力常数矩阵 (Hessian)：切换任意原子同位素将实时重对角化更新全部振动频率！"));
        hessianStatusLabel_->setStyleSheet(QStringLiteral("color: #15803D; font-weight: 600;"));
    } else {
        hessianStatusLabel_->setText(trUi("同位素设定将自动写入 Gaussian (Iso=A) 与 ORCA (M = mass) 输入文件。若载入含力常数的 .fchk 或 ORCA .hess 文件，即可在此实时重算同位素位移振动光谱。"));
        hessianStatusLabel_->setStyleSheet(QStringLiteral("color: #475569;"));
    }

    isotopesTable_->setRowCount(int(doc_->atoms.size()));
    for (size_t i = 0; i < doc_->atoms.size(); ++i) {
        const auto& a = doc_->atoms[i];
        const auto& el = mol3d::elementInfo3D(a.atomicNumber);
        auto* lblItem = new QTableWidgetItem(QStringLiteral("#%1 %2").arg(i + 1).arg(QLatin1String(el.symbol)));
        lblItem->setFlags(lblItem->flags() & ~Qt::ItemIsEditable);
        isotopesTable_->setItem(int(i), 0, lblItem);

        auto* combo = new QComboBox(isotopesTable_);
        combo->addItem(trUi("天然丰度 (%1)").arg(el.atomicMass, 0, 'f', 3), 0);
        const auto isoOpts = mol3d::commonIsotopesForElement3D(a.atomicNumber);
        int selIdx = 0;
        for (size_t k = 0; k < isoOpts.size(); ++k) {
            combo->addItem(QStringLiteral("%1 (%2 u)").arg(QLatin1String(isoOpts[k].label)).arg(isoOpts[k].exactMassAmu, 0, 'f', 5),
                           isoOpts[k].massNumber);
            if (a.isotope == isoOpts[k].massNumber) selIdx = int(k) + 1;
        }
        combo->setCurrentIndex(selIdx);

        auto* massItem = new QTableWidgetItem(QString::number(a.effectiveMassAmu(), 'f', 6));
        massItem->setFlags(massItem->flags() & ~Qt::ItemIsEditable);
        isotopesTable_->setItem(int(i), 2, massItem);

        connect(combo, &QComboBox::currentIndexChanged, this, [this, atomIdx = int(i), combo]() {
            if (!doc_ || atomIdx < 0 || size_t(atomIdx) >= doc_->atoms.size()) return;
            const int newIso = combo->currentData().toInt();
            auto& atom = doc_->atoms[size_t(atomIdx)];
            if (atom.isotope == newIso && std::abs(atom.customMassAmu) < 1e-12) return;
            emit aboutToModifyIsotopesInDocument();
            atom.isotope = newIso;
            atom.customMassAmu = 0.0;
            if (auto* mi = isotopesTable_->item(atomIdx, 2)) {
                mi->setText(QString::number(atom.effectiveMassAmu(), 'f', 6));
            }
            recomputeHessianIfAvailable();
            emit isotopesModifiedInDocument();
        });
        isotopesTable_->setCellWidget(int(i), 1, combo);
    }
}

void AnalysisPlotsDialog::onSelectedModeRowChanged() {
    int row = modesTable_->currentRow();
    // Reset temporary unapplied manual slider displacement before switching modes
    if (std::abs(manualDispSpin_->value()) > 1e-6) {
        QSignalBlocker b1(manualDispSpin_), b2(manualDispSlider_);
        manualDispSpin_->setValue(0.0);
        manualDispSlider_->setValue(0);
        emit previewClearRequested();
    }
    emit normalModeVisualizationChanged(row, animateModeBtn_->isChecked(),
                                        showModeVectorsCheck_->isChecked(), animAmpSpin_->value(),
                                        vibFpsSpin_ ? vibFpsSpin_->value() : 60,
                                        vibSpeedHzSpin_ ? vibSpeedHzSpin_->value() : 1.35);
}

void AnalysisPlotsDialog::onToggleModeAnimation(bool checked) {
    if (checked && curvePlayBtn_ && curvePlayBtn_->isChecked()) {
        curvePlayBtn_->setChecked(false);
    }
    animateModeBtn_->setText(checked ? trUi("⏹ 停止振动动画") : trUi("▶ 播放振动动画"));
    emit normalModeVisualizationChanged(modesTable_->currentRow(), checked,
                                        showModeVectorsCheck_->isChecked(), animAmpSpin_->value(),
                                        vibFpsSpin_ ? vibFpsSpin_->value() : 60,
                                        vibSpeedHzSpin_ ? vibSpeedHzSpin_->value() : 1.35);
}

void AnalysisPlotsDialog::onManualDispSliderMoved(int sliderVal) {
    if (updatingUi_) return;
    updatingUi_ = true;
    double alpha = double(sliderVal) / 100.0;
    manualDispSpin_->setValue(alpha);
    updatingUi_ = false;
    applyLiveManualDisplacement(alpha);
}

void AnalysisPlotsDialog::onManualDispSpinChanged(double alphaAng) {
    if (updatingUi_) return;
    updatingUi_ = true;
    manualDispSlider_->setValue(int(std::round(alphaAng * 100.0)));
    updatingUi_ = false;
    applyLiveManualDisplacement(alphaAng);
}

void AnalysisPlotsDialog::applyLiveManualDisplacement(double alphaAng) {
    if (!doc_ || doc_->normalModes.empty()) return;
    int modeIdx = modesTable_->currentRow();
    if (modeIdx < 0 || size_t(modeIdx) >= doc_->normalModes.size()) return;
    if (dispAnchorPositions_.size() != doc_->atoms.size() || dispAnchorEpoch_ != currentDocEpoch_) {
        dispAnchorPositions_ = doc_->snapshotPositions();
        dispAnchorEpoch_ = currentDocEpoch_;
    }
    if (animateModeBtn_->isChecked()) {
        animateModeBtn_->setChecked(false);
    }
    if (std::abs(alphaAng) < 1e-6) {
        emit previewClearRequested();
        return;
    }
    mol3d::Mol3DDocument tmp = *doc_;
    if (mol3d::SpectroscopyAndHessian::applyNormalModeDisplacement(tmp, dispAnchorPositions_, modeIdx, alphaAng)) {
        emit previewPositionsRequested(
            tmp.snapshotPositions(),
            trUi("沿模式 #%1 (%2 cm⁻¹) 位移 α = %3 Å")
                .arg(modeIdx + 1)
                .arg(doc_->normalModes[size_t(modeIdx)].frequencyCm1, 0, 'f', 1)
                .arg(alphaAng, 0, 'f', 3));
    }
}

void AnalysisPlotsDialog::onApplyDisplacedGeometry() {
    if (!doc_ || doc_->normalModes.empty()) return;
    int modeIdx = modesTable_->currentRow();
    double alpha = manualDispSpin_->value();
    if (modeIdx < 0 || size_t(modeIdx) >= doc_->normalModes.size() || std::abs(alpha) < 1e-6) return;
    if (dispAnchorEpoch_ != currentDocEpoch_ || dispAnchorPositions_.size() != doc_->atoms.size()) {
        QSignalBlocker b1(manualDispSpin_), b2(manualDispSlider_);
        manualDispSpin_->setValue(0.0);
        manualDispSlider_->setValue(0);
        dispAnchorPositions_ = doc_->snapshotPositions();
        dispAnchorEpoch_ = currentDocEpoch_;
        emit previewClearRequested();
        QMessageBox::warning(this, trUi("分子几何已被更新"),
                             trUi("检测到主窗口中的分子几何已被修改，原位移基准已失效并自动同步到最新构型。"));
        return;
    }

    mol3d::Mol3DDocument tmp = *doc_;
    if (mol3d::SpectroscopyAndHessian::applyNormalModeDisplacement(tmp, dispAnchorPositions_, modeIdx, alpha)) {
        const uint64_t commitAnchorEpoch = dispAnchorEpoch_;
        std::vector<mol3d::Vec3d> committedPos = tmp.snapshotPositions();
        QSignalBlocker b1(manualDispSpin_), b2(manualDispSlider_);
        manualDispSpin_->setValue(0.0);
        manualDispSlider_->setValue(0);
        emit commitDisplacedGeometryRequested(
            committedPos,
            commitAnchorEpoch,
            trUi("沿模式 #%1 手动微调消除虚频 (α = %2 Å)").arg(modeIdx + 1).arg(alpha, 0, 'f', 3));
    }
}

void AnalysisPlotsDialog::onDeuterateAllHydrogens() {
    if (!doc_) return;
    bool anyChange = false;
    for (const auto& a : doc_->atoms) {
        if (a.atomicNumber == 1 && (a.isotope != 2 || std::abs(a.customMassAmu) > 1e-12)) {
            anyChange = true;
            break;
        }
    }
    if (!anyChange) return;
    emit aboutToModifyIsotopesInDocument();
    for (auto& a : doc_->atoms) {
        if (a.atomicNumber == 1) {
            a.isotope = 2;
            a.customMassAmu = 0.0;
        }
    }
    populateIsotopesTable();
    recomputeHessianIfAvailable();
    emit isotopesModifiedInDocument();
}

void AnalysisPlotsDialog::onResetNaturalIsotopes() {
    if (!doc_) return;
    bool anyChange = false;
    for (const auto& a : doc_->atoms) {
        if (a.isotope != 0 || std::abs(a.customMassAmu) > 1e-12) {
            anyChange = true;
            break;
        }
    }
    if (!anyChange) return;
    emit aboutToModifyIsotopesInDocument();
    for (auto& a : doc_->atoms) {
        a.isotope = 0;
        a.customMassAmu = 0.0;
    }
    populateIsotopesTable();
    recomputeHessianIfAvailable();
    emit isotopesModifiedInDocument();
}

void AnalysisPlotsDialog::onLoadOrcaHessianFile() {
    if (!doc_) return;
    QString path = QFileDialog::getOpenFileName(this, trUi("载入 ORCA .hess 笛卡尔力常数文件"), QString(),
                                                trUi("ORCA Hessian 文件 (*.hess);;所有文件 (*)"));
    if (path.isEmpty()) return;
    std::string err;
    mol3d::Mol3DDocument txnDoc = *doc_;
    if (!mol3d::SpectroscopyAndHessian::loadOrcaHessianFile(path.toStdString(), txnDoc, &err)) {
        QMessageBox::warning(this, trUi("载入 .hess 失败"), xdc::i18n::coreMessage(xdc::i18n::current(), err));
        return;
    }
    emit aboutToModifyIsotopesInDocument();
    *doc_ = std::move(txnDoc);
    dispAnchorPositions_ = doc_->snapshotPositions();
    populateIsotopesTable();
    populateModesTable();
    rebuildSpectrumPlot();
    emit isotopesModifiedInDocument();
}

void AnalysisPlotsDialog::recomputeHessianIfAvailable() {
    if (!doc_ || !doc_->cartesianHessian.valid) return;
    if (mol3d::SpectroscopyAndHessian::recomputeVibrationsFromHessian(*doc_)) {
        populateModesTable();
        rebuildSpectrumPlot();
    }
}

void AnalysisPlotsDialog::onSpectrumKindChanged(int idx) {
    updatingUi_ = true;
    const bool isElec = (idx >= 2);
    freqScaleSpin_->setVisible(!isElec);
    irPercentTCheck_->setVisible(idx == 0);
    reverseCm1Check_->setVisible(!isElec);
    elecDomainCombo_->setVisible(isElec);
    velocityGaugeCheck_->setVisible(idx == 3);
    invertEnantiomerCheck_->setVisible(idx == 3);

    if (!isElec) {
        lineshapeCombo_->setCurrentIndex(0); // Lorentzian default for IR & Raman
        fwhmSpin_->setSuffix(QStringLiteral(" cm⁻¹"));
        fwhmSpin_->setSingleStep(1.0);
        fwhmSpin_->setValue(12.0);
        fwhmSlider_->setRange(10, 1200);
        fwhmSlider_->setValue(120);
        rangeMinSpin_->setValue(400.0);
        rangeMaxSpin_->setValue(4000.0);
    } else {
        lineshapeCombo_->setCurrentIndex(1); // Gaussian default for UV-Vis & ECD
        fwhmSpin_->setSuffix(QStringLiteral(" eV"));
        fwhmSpin_->setSingleStep(0.02);
        fwhmSpin_->setValue(0.40);
        fwhmSlider_->setRange(10, 900);
        fwhmSlider_->setValue(200);
        if (elecDomainCombo_->currentIndex() == 0) {
            rangeMinSpin_->setValue(180.0);
            rangeMaxSpin_->setValue(550.0);
        } else {
            rangeMinSpin_->setValue(1.8);
            rangeMaxSpin_->setValue(7.5);
        }
    }
    updatingUi_ = false;
    rebuildSpectrumPlot();
}

void AnalysisPlotsDialog::rebuildSpectrumPlot() {
    if (!doc_) return;
    const int kind = specKindCombo_->currentIndex();
    const auto shape = static_cast<mol3d::BroadeningLineshape>(lineshapeCombo_->currentData().toInt());

    if (kind == 0 || kind == 1) {
        mol3d::VibrationalSpectrumOptions opts;
        opts.ramanMode = (kind == 1);
        opts.lineshape = shape;
        opts.fwhmCm1 = fwhmSpin_->value();
        opts.pseudoVoigtGaussWeight = voigtWeightSpin_->value();
        opts.frequencyScaleFactor = freqScaleSpin_->value();
        opts.plotIrAsPercentTransmittance = irPercentTCheck_->isChecked();
        opts.reverseWavenumberAxis = reverseCm1Check_->isChecked();
        opts.minCm1 = rangeMinSpin_->value();
        opts.maxCm1 = rangeMaxSpin_->value();
        latestSpectrum_ = mol3d::SpectroscopyAndHessian::simulateVibrationalSpectrum(doc_->normalModes, opts);
    } else {
        mol3d::ElectronicSpectrumOptions opts;
        opts.ecdMode = (kind == 3);
        opts.lineshape = shape;
        opts.fwhmEv = fwhmSpin_->value();
        opts.pseudoVoigtGaussWeight = voigtWeightSpin_->value();
        opts.xUnit = static_cast<mol3d::SpectrumDomainUnit>(elecDomainCombo_->currentData().toInt());
        if (opts.xUnit == mol3d::SpectrumDomainUnit::WavelengthNm) {
            opts.minNm = rangeMinSpin_->value();
            opts.maxNm = rangeMaxSpin_->value();
        } else {
            opts.minEv = rangeMinSpin_->value();
            opts.maxEv = rangeMaxSpin_->value();
        }
        opts.preferVelocityGauge = velocityGaugeCheck_->isChecked();
        opts.invertEnantiomerEcd = invertEnantiomerCheck_->isChecked();
        latestSpectrum_ = mol3d::SpectroscopyAndHessian::simulateElectronicSpectrum(doc_->electronicTransitions, opts);
    }

    spectrumCanvas_->setThresholds({});
    spectrumCanvas_->setSticks(latestSpectrum_.sticks, QString::fromStdString(latestSpectrum_.stickAxisLabel));
    spectrumCanvas_->setSeriesData(QString::fromStdString(latestSpectrum_.title),
                                   QString::fromStdString(latestSpectrum_.xAxisLabel),
                                   QString::fromStdString(latestSpectrum_.yAxisLabel),
                                   latestSpectrum_.xValues,
                                   latestSpectrum_.yValues,
                                   latestSpectrum_.reversedXAxis,
                                   latestSpectrum_.isSignedSignal,
                                   false);
    if (tabs_) updateExportButtonsForTab(tabs_->currentIndex());
}

void AnalysisPlotsDialog::onSpectrumStickClicked(int stickIdx) {
    if (specKindCombo_->currentIndex() <= 1 && stickIdx >= 0 && stickIdx < modesTable_->rowCount()) {
        modesTable_->selectRow(stickIdx);
        if (!animateModeBtn_->isChecked()) animateModeBtn_->setChecked(true);
        else onSelectedModeRowChanged();
    }
}

void AnalysisPlotsDialog::onExportSpectrumCsv() {
    if (latestSpectrum_.xValues.empty()) return;
    QString path = QFileDialog::getSaveFileName(this, trUi("导出光谱 CSV 数据"), QStringLiteral("spectrum.csv"),
                                                trUi("CSV 表格 (*.csv)"));
    if (path.isEmpty()) return;
    QSaveFile f(path);
    std::string csv = mol3d::SpectroscopyAndHessian::exportSpectrumCsv(latestSpectrum_);
    if (!f.open(QIODevice::WriteOnly) ||
        f.write(csv.data(), qint64(csv.size())) != qint64(csv.size()) ||
        !f.commit()) {
        QMessageBox::warning(this, trUi("导出失败"), trUi("无法写入光谱 CSV 文件: %1").arg(path));
    }
}

void AnalysisPlotsDialog::onExportActivePlotSvg() {
    if (!tabs_ || tabs_->currentIndex() == 1) return;
    ScientificPlotCanvas* target = (tabs_->currentIndex() == 0) ? curveCanvas_ : spectrumCanvas_;
    QString path = QFileDialog::getSaveFileName(this, trUi("导出矢量图表 (.svg)"), QStringLiteral("plot.svg"),
                                                trUi("SVG 矢量图 (*.svg)"));
    if (!path.isEmpty() && !target->exportSvg(path)) {
        QMessageBox::warning(this, trUi("导出失败"), trUi("无法保存 SVG 图表: %1").arg(path));
    }
}

void AnalysisPlotsDialog::onExportActivePlotPng() {
    if (!tabs_ || tabs_->currentIndex() == 1) return;
    ScientificPlotCanvas* target = (tabs_->currentIndex() == 0) ? curveCanvas_ : spectrumCanvas_;
    QString path = QFileDialog::getSaveFileName(this, trUi("导出高清位图 (.png)"), QStringLiteral("plot.png"),
                                                trUi("PNG 图像 (*.png)"));
    if (!path.isEmpty() && !target->exportPng(path)) {
        QMessageBox::warning(this, trUi("导出失败"), trUi("无法保存 PNG 图表: %1").arg(path));
    }
}

} // namespace xdc::ui3d
