// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "Mol3DColorPrefsWidget.hpp"
#include "../ui/I18n.hpp"
#include "../ui/ModernWidgets.hpp"

#include <QColorDialog>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QScreen>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <algorithm>

namespace xdc::ui3d {

namespace {

inline QString trUi(const char* zh) { return xdc::i18n::tr(zh); }

QColor toQColor(const ColorRGBA& c) {
    return QColor::fromRgbF(std::clamp(c.r, 0.0f, 1.0f),
                            std::clamp(c.g, 0.0f, 1.0f),
                            std::clamp(c.b, 0.0f, 1.0f),
                            1.0f);
}

ColorRGBA fromQColor(const QColor& qc) {
    return ColorRGBA{float(qc.redF()), float(qc.greenF()), float(qc.blueF()), 1.0f};
}

QString swatchStyleForColor(const QColor& bg, bool isCustomized) {
    const int luma = (bg.red() * 299 + bg.green() * 587 + bg.blue() * 114) / 1000;
    const QString fg = (luma < 128) ? QStringLiteral("#FFFFFF") : QStringLiteral("#0F172A");
    const QString border = isCustomized ? QStringLiteral("2px solid #0284C7") : QStringLiteral("1px solid #94A3B8");
    return QStringLiteral(
               "QPushButton { background-color: %1; color: %2; border: %3; "
               "border-radius: 7px; font-weight: 700; font-size: 11px; padding: 3px 6px; }"
               "QPushButton:hover { border: 2px solid #0EA5E9; }")
        .arg(bg.name(QColor::HexRgb), fg, border);
}

struct QuickElementSpec {
    int z;
    bool isGhost;
    const char* label;
};

constexpr QuickElementSpec kQuickElements[] = {
    {1, false, "H"},   {5, false, "B"},   {6, false, "C"},   {7, false, "N"},   {8, false, "O"},   {9, false, "F"},   {11, false, "Na"},
    {12, false, "Mg"}, {13, false, "Al"}, {14, false, "Si"}, {15, false, "P"},  {16, false, "S"},  {17, false, "Cl"}, {19, false, "K"},
    {20, false, "Ca"}, {22, false, "Ti"}, {24, false, "Cr"}, {25, false, "Mn"}, {26, false, "Fe"}, {27, false, "Co"}, {28, false, "Ni"},
    {29, false, "Cu"}, {30, false, "Zn"}, {35, false, "Br"}, {44, false, "Ru"}, {45, false, "Rh"}, {46, false, "Pd"}, {47, false, "Ag"},
    {50, false, "Sn"}, {53, false, "I"},  {77, false, "Ir"}, {78, false, "Pt"}, {79, false, "Au"}, {0, true, "Bq"},   {0, false, "X"}
};

} // namespace

Mol3DColorPrefsWidget::Mol3DColorPrefsWidget(gpu3d::Mol3DMaterialPreset referencePreset,
                                             bool persistImmediately,
                                             QWidget* parent)
    : QWidget(parent),
      refPreset_(referencePreset),
      persistImmediately_(persistImmediately) {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(6, 6, 6, 6);
    root->setSpacing(10);

    // 1. 3D Atom Label & Serial Index Text Color Group
    auto* lblGroup = new QGroupBox(trUi("3D 原子标签与文件序号文字外观 (如 C、(7,C))"), this);
    auto* lblLay = new QVBoxLayout(lblGroup);
    lblLay->setSpacing(7);

    auto* lblColorWrap = new QWidget(lblGroup);
    auto* lblColorRow = new FlowLayout();
    lblColorRow->setSpacing(6);
    auto* lblTitle = new QLabel(trUi("标签文字颜色:"), lblColorWrap);
    labelColorBtn_ = new QPushButton(lblColorWrap);
    labelColorBtn_->setMinimumWidth(96);
    labelColorBtn_->setFixedHeight(28);
    connect(labelColorBtn_, &QPushButton::clicked, this, &Mol3DColorPrefsWidget::pickLabelColor);
    auto* gMainCol = lblColorRow->addGroup();
    gMainCol->addWidget(lblTitle);
    gMainCol->addWidget(labelColorBtn_);

    // Quick high-contrast label color presets
    struct LabelPreset { const char* name; const char* hex; };
    const LabelPreset kLabelPresets[] = {
        {"#FACC15", "#FACC15"},
        {"#FFFFFF", "#FFFFFF"},
        {"#0F172A", "#0F172A"},
        {"#38BDF8", "#38BDF8"},
        {"#34D399", "#34D399"},
        {"#FB7185", "#FB7185"}
    };
    auto* gSwatches = lblColorRow->addGroup();
    for (const auto& pr : kLabelPresets) {
        QColor qc(QString::fromLatin1(pr.hex));
        auto* pBtn = new QPushButton(lblColorWrap);
        pBtn->setFixedSize(24, 24);
        pBtn->setToolTip(QString::fromLatin1(pr.name));
        pBtn->setStyleSheet(QStringLiteral(
            "QPushButton { background-color: %1; border: 1px solid #64748B; border-radius: 6px; }"
            "QPushButton:hover { border: 2px solid #0284C7; }").arg(qc.name(QColor::HexRgb)));
        connect(pBtn, &QPushButton::clicked, this, [this, qc]() {
            gpu3d::Mol3DColorPreferences::instance().setLabelColor(fromQColor(qc), persistImmediately_);
            refreshSwatches();
        });
        gSwatches->addWidget(pBtn);
    }
    lblColorWrap->setLayout(lblColorRow);
    lblLay->addWidget(lblColorWrap);

    auto* lblOptWrap = new QWidget(lblGroup);
    auto* lblOptRow = new FlowLayout();
    lblOptRow->setSpacing(8);
    haloCheck_ = new QCheckBox(trUi("启用高对比文字描边轮廓 (深浅背景与任意球体上均清晰醒目)"), lblOptWrap);
    fontSizeSpin_ = new QSpinBox(lblOptWrap);
    fontSizeSpin_->setRange(7, 28);
    fontSizeSpin_->setSuffix(QStringLiteral(" pt"));
    auto* fsLbl = new QLabel(trUi("标签字号:"), lblOptWrap);
    lblOptRow->addWidget(haloCheck_);
    auto* gFs = lblOptRow->addGroup();
    gFs->addWidget(fsLbl);
    gFs->addWidget(fontSizeSpin_);
    lblOptWrap->setLayout(lblOptRow);
    lblLay->addWidget(lblOptWrap);

    connect(haloCheck_, &QCheckBox::toggled, this, [this](bool on) {
        gpu3d::Mol3DColorPreferences::instance().setLabelHaloEnabled(on, persistImmediately_);
    });
    connect(fontSizeSpin_, &QSpinBox::valueChanged, this, [this](int pt) {
        gpu3d::Mol3DColorPreferences::instance().setLabelFontSizePt(pt, persistImmediately_);
    });

    root->addWidget(lblGroup);

    // 2. Per-Element 3D Atom Rendering Color Customization Group
    auto* elemGroup = new QGroupBox(trUi("原子渲染风格元素颜色自定义 (点击元素色块即可调色，蓝框代表已自定义)"), this);
    auto* elemLay = new QVBoxLayout(elemGroup);
    elemLay->setSpacing(8);

    auto* grid = new QGridLayout();
    grid->setSpacing(5);
    constexpr int kCols = 7;
    for (int c = 0; c < kCols; ++c) grid->setColumnStretch(c, 1);
    const int nQuick = int(sizeof(kQuickElements) / sizeof(kQuickElements[0]));
    quickTiles_.reserve(size_t(nQuick));
    for (int i = 0; i < nQuick; ++i) {
        const auto& sp = kQuickElements[i];
        auto* btn = new QPushButton(QString::fromLatin1(sp.label), elemGroup);
        btn->setMinimumSize(36, 26);
        btn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        connect(btn, &QPushButton::clicked, this, [this, z = sp.z, gh = sp.isGhost]() {
            pickElementColor(z, gh);
        });
        grid->addWidget(btn, i / kCols, i % kCols);
        quickTiles_.push_back({sp.z, sp.isGhost, btn});
    }
    elemLay->addLayout(grid);

    // Full Z=1..118 + Bq + X selector row (adaptive FlowLayout)
    auto* anyWrap = new QWidget(elemGroup);
    auto* anyRow = new FlowLayout();
    anyRow->setSpacing(6);
    auto* anyLbl = new QLabel(trUi("全部元素 (Z=1..118):"), anyWrap);
    anyElemCombo_ = new QComboBox(anyWrap);
    anyElemCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    anyElemCombo_->setMinimumContentsLength(10);
    for (int z = 1; z <= 118; ++z) {
        const auto& ei = mol3d::elementInfo3D(z);
        anyElemCombo_->addItem(QStringLiteral("Z=%1  %2").arg(z).arg(QLatin1String(ei.symbol)), z);
    }
    anyElemCombo_->addItem(trUi("Bq (鬼原子探针)"), gpu3d::Mol3DColorPreferences::kSlotGhostBq);
    anyElemCombo_->addItem(trUi("X (几何虚原子)"), gpu3d::Mol3DColorPreferences::kSlotDummyX);
    anyElemCombo_->setCurrentIndex(5); // Carbon (Z=6)

    anyElemColorBtn_ = new QPushButton(trUi("修改颜色…"), anyWrap);
    anyElemColorBtn_->setFixedHeight(28);
    resetOneElemBtn_ = new QPushButton(trUi("恢复该元素默认"), anyWrap);
    auto* resetAllElemBtn = new QPushButton(trUi("全部恢复默认配色"), anyWrap);

    auto* gAny = anyRow->addGroup();
    gAny->addWidget(anyLbl);
    gAny->addWidget(anyElemCombo_);
    anyRow->addWidget(anyElemColorBtn_);
    anyRow->addWidget(resetOneElemBtn_);
    anyRow->addWidget(resetAllElemBtn);
    anyWrap->setLayout(anyRow);
    elemLay->addWidget(anyWrap);

    connect(anyElemCombo_, &QComboBox::currentIndexChanged, this, [this]() {
        updateComboSelectedSwatch();
    });
    connect(anyElemColorBtn_, &QPushButton::clicked, this, [this]() {
        int code = anyElemCombo_->currentData().toInt();
        if (code == gpu3d::Mol3DColorPreferences::kSlotGhostBq) pickElementColor(0, true);
        else if (code == gpu3d::Mol3DColorPreferences::kSlotDummyX) pickElementColor(0, false);
        else pickElementColor(code, false);
    });
    connect(resetOneElemBtn_, &QPushButton::clicked, this, [this]() {
        int code = anyElemCombo_->currentData().toInt();
        auto& prefs = gpu3d::Mol3DColorPreferences::instance();
        if (code == gpu3d::Mol3DColorPreferences::kSlotGhostBq) prefs.clearCustomElementColor(0, true, persistImmediately_);
        else if (code == gpu3d::Mol3DColorPreferences::kSlotDummyX) prefs.clearCustomElementColor(0, false, persistImmediately_);
        else prefs.clearCustomElementColor(code, false, persistImmediately_);
        refreshSwatches();
    });
    connect(resetAllElemBtn, &QPushButton::clicked, this, [this]() {
        gpu3d::Mol3DColorPreferences::instance().resetAll(persistImmediately_);
        refreshSwatches();
    });

    root->addWidget(elemGroup);
    root->addStretch(1);

    refreshSwatches();
}

void Mol3DColorPrefsWidget::refreshSwatches() {
    const auto& prefs = gpu3d::Mol3DColorPreferences::instance();

    const QColor lc = prefs.labelQColor();
    labelColorBtn_->setText(lc.name(QColor::HexRgb).toUpper());
    labelColorBtn_->setStyleSheet(swatchStyleForColor(lc, true));

    {
        QSignalBlocker b1(haloCheck_), b2(fontSizeSpin_);
        haloCheck_->setChecked(prefs.labelHaloEnabled());
        fontSizeSpin_->setValue(prefs.labelFontSizePt());
    }

    for (auto& tile : quickTiles_) {
        const bool custom = prefs.hasCustomElementColor(tile.atomicNumber, tile.isGhost);
        const QColor ec = toQColor(prefs.effectiveElementColor(tile.atomicNumber, tile.isGhost, refPreset_));
        tile.button->setStyleSheet(swatchStyleForColor(ec, custom));
        tile.button->setToolTip(
            custom
                ? trUi("自定义颜色: %1 (点击修改)").arg(ec.name(QColor::HexRgb).toUpper())
                : trUi("默认元素颜色: %1 (点击自定义)").arg(ec.name(QColor::HexRgb).toUpper()));
    }

    updateComboSelectedSwatch();
}

void Mol3DColorPrefsWidget::updateComboSelectedSwatch() {
    if (!anyElemCombo_ || !anyElemColorBtn_ || !resetOneElemBtn_) return;
    const auto& prefs = gpu3d::Mol3DColorPreferences::instance();
    const int code = anyElemCombo_->currentData().toInt();
    int z = code;
    bool gh = false;
    if (code == gpu3d::Mol3DColorPreferences::kSlotGhostBq) { z = 0; gh = true; }
    else if (code == gpu3d::Mol3DColorPreferences::kSlotDummyX) { z = 0; gh = false; }

    const bool custom = prefs.hasCustomElementColor(z, gh);
    const QColor ec = toQColor(prefs.effectiveElementColor(z, gh, refPreset_));
    anyElemColorBtn_->setText(trUi("调色 (%1)…").arg(ec.name(QColor::HexRgb).toUpper()));
    anyElemColorBtn_->setStyleSheet(swatchStyleForColor(ec, custom));
    resetOneElemBtn_->setEnabled(custom);
}

void Mol3DColorPrefsWidget::pickLabelColor() {
    auto& prefs = gpu3d::Mol3DColorPreferences::instance();
    QColor chosen = QColorDialog::getColor(prefs.labelQColor(), this, trUi("选择 3D 原子标签与序号文字颜色"));
    if (!chosen.isValid()) return;
    prefs.setLabelColor(fromQColor(chosen), persistImmediately_);
    refreshSwatches();
}

void Mol3DColorPrefsWidget::pickElementColor(int atomicNumber, bool isGhost) {
    auto& prefs = gpu3d::Mol3DColorPreferences::instance();
    QColor cur = toQColor(prefs.effectiveElementColor(atomicNumber, isGhost, refPreset_));
    QString sym = (atomicNumber <= 0)
        ? (isGhost ? QStringLiteral("Bq") : QStringLiteral("X"))
        : QString::fromLatin1(mol3d::elementInfo3D(atomicNumber).symbol);
    QColor chosen = QColorDialog::getColor(cur, this, trUi("自定义元素 %1 的 3D 渲染颜色").arg(sym));
    if (!chosen.isValid()) return;
    prefs.setCustomElementColor(atomicNumber, isGhost, fromQColor(chosen), persistImmediately_);
    if (anyElemCombo_) {
        int wantData = (atomicNumber <= 0)
            ? (isGhost ? gpu3d::Mol3DColorPreferences::kSlotGhostBq : gpu3d::Mol3DColorPreferences::kSlotDummyX)
            : atomicNumber;
        int idx = anyElemCombo_->findData(wantData);
        if (idx >= 0) {
            QSignalBlocker b(anyElemCombo_);
            anyElemCombo_->setCurrentIndex(idx);
        }
    }
    refreshSwatches();
}

bool Mol3DColorPrefsWidget::execDialog(QWidget* parent, gpu3d::Mol3DMaterialPreset referencePreset) {
    auto& prefs = gpu3d::Mol3DColorPreferences::instance();
    const auto savedSnap = prefs.snapshot();

    QDialog dlg(parent);
    dlg.setWindowTitle(trUi("颜色偏好设置 (Color Preferences — 标签文字与元素配色)"));
    if (QScreen* scr = QGuiApplication::primaryScreen()) {
        const QSize avail = scr->availableGeometry().size();
        dlg.setMinimumSize(QSize(380, 340).boundedTo(avail));
        dlg.resize(QSize(600, 520).boundedTo(QSize(int(avail.width() * 0.90), int(avail.height() * 0.88))));
    } else {
        dlg.setMinimumSize(380, 340);
        dlg.resize(600, 520);
    }
    auto* lay = new QVBoxLayout(&dlg);
    auto* scroll = new QScrollArea(&dlg);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    auto* widget = new Mol3DColorPrefsWidget(referencePreset, /*persistImmediately=*/false, scroll);
    scroll->setWidget(widget);
    lay->addWidget(scroll, 1);

    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    lay->addWidget(bb);

    if (dlg.exec() == QDialog::Accepted) {
        prefs.saveToSettings();
        return true;
    }
    prefs.restoreSnapshot(savedSnap, /*persist=*/false);
    return false;
}

} // namespace xdc::ui3d
