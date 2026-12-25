// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "QmInputDialog.hpp"
#include "../ui/I18n.hpp"
#include "../ui/ModernWidgets.hpp"

#include <QApplication>
#include <QClipboard>
#include <QFileDialog>
#include <QFontDatabase>
#include <QFormLayout>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QMessageBox>
#include <QSaveFile>
#include <QScreen>
#include <QScrollArea>
#include <QSplitter>
#include <QVBoxLayout>

namespace xdc::ui3d {

namespace {
inline QString trUi(const char* zh) { return xdc::i18n::tr(zh); }
} // namespace

QmInputDialog::QmInputDialog(const mol3d::Mol3DDocument& doc,
                             const std::vector<int>& selectedAtoms0Based,
                             mol3d::QmEngineTarget initialEngine,
                             QWidget* parent)
    : QDialog(parent), doc_(doc), selectedAtoms_(selectedAtoms0Based) {
    setWindowTitle(trUi("量化计算输入文件生成器 (Gaussian / ORCA) — JChemDraft 2.0"));
    if (QScreen* scr = QGuiApplication::primaryScreen()) {
        const QSize avail = scr->availableGeometry().size();
        setMinimumSize(QSize(540, 420).boundedTo(avail));
        resize(QSize(1120, 760).boundedTo(QSize(int(avail.width() * 0.92), int(avail.height() * 0.90))));
    } else {
        setMinimumSize(540, 420);
        resize(1120, 760);
    }

    auto* rootLayout = new QVBoxLayout(this);
    auto* splitter = new QSplitter(Qt::Horizontal, this);
    splitter->setChildrenCollapsible(false);
    rootLayout->addWidget(splitter, 1);

    // Left panel wrapped in a scrollable area so the dialog resizes cleanly on compact screens!
    auto* leftScroll = new QScrollArea(splitter);
    leftScroll->setFrameShape(QFrame::NoFrame);
    leftScroll->setWidgetResizable(true);
    auto* leftWidget = new QWidget(leftScroll);
    auto* leftLayout = new QVBoxLayout(leftWidget);
    leftLayout->setContentsMargins(4, 4, 8, 4);

    auto* coreGroup = new QGroupBox(trUi("程序、任务类型与方法基组（均可自由输入自定义内容）"), leftWidget);
    auto* form = new QFormLayout(coreGroup);
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

    engineCombo_ = new QComboBox(coreGroup);
    engineCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    engineCombo_->setMinimumContentsLength(12);
    engineCombo_->addItem(QStringLiteral("Gaussian 16 (.gjf / .com)"), int(mol3d::QmEngineTarget::Gaussian16));
    engineCombo_->addItem(QStringLiteral("ORCA 5 / 6 (.inp)"), int(mol3d::QmEngineTarget::Orca6));
    engineCombo_->setCurrentIndex(initialEngine == mol3d::QmEngineTarget::Orca6 ? 1 : 0);
    form->addRow(trUi("量化程序:"), engineCombo_);

    jobKindCombo_ = new QComboBox(coreGroup);
    jobKindCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    jobKindCombo_->setMinimumContentsLength(12);
    jobKindCombo_->addItem(trUi("几何优化 + 振动频率 (Opt + Freq)"), int(mol3d::QmJobKind::OptPlusFreq));
    jobKindCombo_->addItem(trUi("单点能计算 (Single Point)"), int(mol3d::QmJobKind::SinglePoint));
    jobKindCombo_->addItem(trUi("几何构型优化 (Opt)"), int(mol3d::QmJobKind::Optimization));
    jobKindCombo_->addItem(trUi("谐振频率与热力学分析 (Freq)"), int(mol3d::QmJobKind::Frequency));
    jobKindCombo_->addItem(trUi("过渡态搜寻 + 频率确认 (OptTS + Freq)"), int(mol3d::QmJobKind::TransitionState));
    jobKindCombo_->addItem(trUi("内禀反应坐标路径追踪 (IRC)"), int(mol3d::QmJobKind::IntrinsicReactionCoord));
    jobKindCombo_->addItem(trUi("柔性势能面扫描 (Relaxed PES Scan)"), int(mol3d::QmJobKind::RelaxedScan));
    jobKindCombo_->addItem(trUi("激发态吸收与圆二色谱 (TD-DFT UV-Vis / ECD)"), int(mol3d::QmJobKind::TdDftExcitedStates));
    jobKindCombo_->addItem(trUi("核磁共振化学位移屏蔽张量 (NMR)"), int(mol3d::QmJobKind::NmrShielding));
    form->addRow(trUi("计算任务:"), jobKindCombo_);

    coordFormatCombo_ = new QComboBox(coreGroup);
    coordFormatCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    coordFormatCombo_->setMinimumContentsLength(12);
    coordFormatCombo_->addItem(trUi("笛卡尔坐标 (Cartesian XYZ)"), 0);
    coordFormatCombo_->addItem(trUi("内坐标矩阵 (Internal Z-Matrix: B1/A1/D1 | * gzmt)"), 1);
    form->addRow(trUi("坐标格式:"), coordFormatCombo_);

    titleEdit_ = new QLineEdit(QString::fromStdString(doc_.title.empty() ? "JChemDraft 2.0 Quantum Job" : doc_.title), coreGroup);
    form->addRow(trUi("任务标题:"), titleEdit_);

    auto* cmRow = new QWidget(coreGroup);
    auto* cmLay = new QHBoxLayout(cmRow);
    cmLay->setContentsMargins(0, 0, 0, 0);
    chargeSpin_ = new QSpinBox(cmRow);
    chargeSpin_->setRange(std::min(-250, doc_.netCharge - 20), std::max(250, doc_.netCharge + 20));
    chargeSpin_->setValue(doc_.netCharge);
    multSpin_ = new QSpinBox(cmRow);
    multSpin_->setRange(1, std::max(256, doc_.spinMultiplicity + 32));
    multSpin_->setValue(std::max(1, doc_.spinMultiplicity));
    spinStatusLabel_ = new QLabel(cmRow);
    cmLay->addWidget(new QLabel(trUi("电荷:"), cmRow));
    cmLay->addWidget(chargeSpin_);
    cmLay->addSpacing(8);
    cmLay->addWidget(new QLabel(trUi("自旋多重度 (2S+1):"), cmRow));
    cmLay->addWidget(multSpin_);
    cmLay->addWidget(spinStatusLabel_, 1);
    form->addRow(trUi("电子态:"), cmRow);

    methodCombo_ = new QComboBox(coreGroup);
    methodCombo_->setEditable(true);
    basisCombo_ = new QComboBox(coreGroup);
    basisCombo_->setEditable(true);
    auxBasisCombo_ = new QComboBox(coreGroup);
    auxBasisCombo_->setEditable(true);
    dispersionCombo_ = new QComboBox(coreGroup);
    dispersionCombo_->setEditable(true);

    form->addRow(trUi("泛函 / 方法:"), methodCombo_);
    form->addRow(trUi("基组 (Basis Set):"), basisCombo_);
    form->addRow(trUi("ORCA 辅助基组:"), auxBasisCombo_);
    form->addRow(trUi("色散校正:"), dispersionCombo_);

    auto* solvRow = new QWidget(coreGroup);
    auto* solvLay = new QHBoxLayout(solvRow);
    solvLay->setContentsMargins(0, 0, 0, 0);
    solvationModelCombo_ = new QComboBox(solvRow);
    solvationModelCombo_->setEditable(true);
    solvationModelCombo_->addItems({QStringLiteral("None"), QStringLiteral("SMD"), QStringLiteral("IEFPCM"), QStringLiteral("CPCM")});
    solventNameCombo_ = new QComboBox(solvRow);
    solventNameCombo_->setEditable(true);
    solventNameCombo_->addItems({QStringLiteral("water"), QStringLiteral("acetonitrile"), QStringLiteral("thf"),
                                 QStringLiteral("dichloromethane"), QStringLiteral("dmso"), QStringLiteral("methanol"),
                                 QStringLiteral("ethanol"), QStringLiteral("chloroform"), QStringLiteral("toluene")});
    solvLay->addWidget(solvationModelCombo_, 1);
    solvLay->addWidget(solventNameCombo_, 2);
    form->addRow(trUi("隐式溶剂模型:"), solvRow);

    auto* resRow = new QWidget(coreGroup);
    auto* resLay = new QHBoxLayout(resRow);
    resLay->setContentsMargins(0, 0, 0, 0);
    coresSpin_ = new QSpinBox(resRow);
    coresSpin_->setRange(1, 256);
    coresSpin_->setValue(8);
    memoryGbSpin_ = new QSpinBox(resRow);
    memoryGbSpin_->setRange(1, 1024);
    memoryGbSpin_->setValue(16);
    memoryGbSpin_->setSuffix(QStringLiteral(" GB"));
    tdStatesSpin_ = new QSpinBox(resRow);
    tdStatesSpin_->setRange(1, 200);
    tdStatesSpin_->setValue(10);
    resLay->addWidget(new QLabel(trUi("CPU 核数:"), resRow));
    resLay->addWidget(coresSpin_);
    resLay->addSpacing(8);
    resLay->addWidget(new QLabel(trUi("总内存:"), resRow));
    resLay->addWidget(memoryGbSpin_);
    resLay->addSpacing(8);
    resLay->addWidget(new QLabel(trUi("激发态数:"), resRow));
    resLay->addWidget(tdStatesSpin_);
    form->addRow(trUi("计算资源:"), resRow);

    chkNameEdit_ = new QLineEdit(QStringLiteral("job.chk"), coreGroup);
    form->addRow(trUi("检查点文件名 (%chk):"), chkNameEdit_);

    auto* ecpRow = new QWidget(coreGroup);
    auto* ecpLay = new QHBoxLayout(ecpRow);
    ecpLay->setContentsMargins(0, 0, 0, 0);
    autoGenEcpCheck_ = new QCheckBox(trUi("含重元素 (Z>36) 自动启用混合基组 GenECP:"), ecpRow);
    autoGenEcpCheck_->setChecked(true);
    heavyEcpCombo_ = new QComboBox(ecpRow);
    heavyEcpCombo_->setEditable(true);
    heavyEcpCombo_->addItems({QStringLiteral("SDD"), QStringLiteral("LANL2DZ"), QStringLiteral("def2-TZVP")});
    ecpLay->addWidget(autoGenEcpCheck_);
    ecpLay->addWidget(heavyEcpCombo_, 1);
    form->addRow(ecpRow);

    auto* flagsRow = new QWidget(coreGroup);
    auto* flagsLay = new FlowLayout();
    flagsLay->setSpacing(8);
    emitWfnCheck_ = new QCheckBox(trUi("附带波函数打印关键词"), flagsRow);
    freezeAtomsCheck_ = new QCheckBox(trUi("保留冻结原子标记"), flagsRow);
    freezeAtomsCheck_->setChecked(true);
    emitFragmentsCheck_ = new QCheckBox(trUi("导出簇/片段编号 (Fragment=k)"), flagsRow);
    emitFragmentsCheck_->setChecked(true);
    flagsLay->addWidget(emitWfnCheck_);
    flagsLay->addWidget(freezeAtomsCheck_);
    flagsLay->addWidget(emitFragmentsCheck_);
    flagsRow->setLayout(flagsLay);
    form->addRow(flagsRow);

    extraKeywordsEdit_ = new QLineEdit(coreGroup);
    extraKeywordsEdit_->setPlaceholderText(trUi("自由附加路由行关键词，例如: Int=UltraFine SCF=XQC NoSymm ..."));
    form->addRow(trUi("自定义附加关键词:"), extraKeywordsEdit_);

    extraBlocksEdit_ = new QPlainTextEdit(coreGroup);
    extraBlocksEdit_->setPlaceholderText(trUi("可选：追加自定义脚本段落（如 %irc / %neb 块、Link1 第二步任务、NBO 块等）"));
    extraBlocksEdit_->setMaximumHeight(68);
    form->addRow(trUi("自定义脚本块:"), extraBlocksEdit_);

    leftLayout->addWidget(coreGroup);

    // Constraints & Scan group (from 2/3/4 selected atoms in 3D canvas)
    auto* cstGroup = new QGroupBox(trUi("内坐标冻结约束与柔性扫描 (Gaussian 1-based / ORCA 0-based 自动映射)"), leftWidget);
    auto* cstLay = new QVBoxLayout(cstGroup);
    constraintsTable_ = new QTableWidget(0, 4, cstGroup);
    constraintsTable_->setHorizontalHeaderLabels({trUi("类型"), trUi("原子序号 (1-based)"), trUi("模式"), trUi("扫描终点 / 步数")});
    constraintsTable_->horizontalHeader()->setStretchLastSection(true);
    constraintsTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    constraintsTable_->setMaximumHeight(110);
    cstLay->addWidget(constraintsTable_);

    auto* cstCtrlWrap = new QWidget(cstGroup);
    auto* cstCtrl = new FlowLayout();
    cstCtrl->setSpacing(6);
    constraintIsScanCheck_ = new QCheckBox(trUi("设为柔性扫描 (Scan)"), cstCtrlWrap);
    scanEndSpin_ = new QDoubleSpinBox(cstCtrlWrap);
    scanEndSpin_->setRange(-360.0, 500.0);
    scanEndSpin_->setDecimals(3);
    scanEndSpin_->setValue(2.500);
    scanStepsSpin_ = new QSpinBox(cstCtrlWrap);
    scanStepsSpin_->setRange(1, 360);
    scanStepsSpin_->setValue(12);
    addConstraintBtn_ = new QPushButton(trUi("添加当前 3D 选中原子约束"), cstCtrlWrap);
    removeConstraintBtn_ = new QPushButton(trUi("移除选中行"), cstCtrlWrap);

    cstCtrl->addWidget(constraintIsScanCheck_);
    auto* gEnd = cstCtrl->addGroup();
    gEnd->addWidget(new QLabel(trUi("终点值:"), cstCtrlWrap));
    gEnd->addWidget(scanEndSpin_);
    auto* gStp = cstCtrl->addGroup();
    gStp->addWidget(new QLabel(trUi("步数:"), cstCtrlWrap));
    gStp->addWidget(scanStepsSpin_);
    cstCtrl->addWidget(addConstraintBtn_);
    cstCtrl->addWidget(removeConstraintBtn_);
    cstCtrlWrap->setLayout(cstCtrl);
    cstLay->addWidget(cstCtrlWrap);

    if (selectedAtoms_.size() < 2 || selectedAtoms_.size() > 4) {
        addConstraintBtn_->setEnabled(false);
        addConstraintBtn_->setToolTip(trUi("在 3D 窗口中依次选中 2 个(键长)、3 个(键角) 或 4 个(二面角) 原子即可添加约束或扫描"));
    } else {
        if (selectedAtoms_.size() == 2) {
            scanEndSpin_->setRange(0.100, 100.000);
            scanEndSpin_->setValue(std::clamp(doc_.bondLength(selectedAtoms_[0], selectedAtoms_[1]) + 1.0, 0.100, 100.000));
        } else if (selectedAtoms_.size() == 3) {
            scanEndSpin_->setRange(1.000, 179.500);
            scanEndSpin_->setValue(std::clamp(doc_.bondAngleDeg(selectedAtoms_[0], selectedAtoms_[1], selectedAtoms_[2]) + 30.0, 1.000, 179.000));
        } else if (selectedAtoms_.size() == 4) {
            scanEndSpin_->setRange(-360.000, 360.000);
            double targetD = doc_.dihedralAngleDeg(selectedAtoms_[0], selectedAtoms_[1], selectedAtoms_[2], selectedAtoms_[3]) + 180.0;
            if (targetD > 360.0) targetD -= 360.0;
            scanEndSpin_->setValue(std::clamp(targetD, -360.000, 360.000));
        }
    }
    leftLayout->addWidget(cstGroup);
    leftLayout->addStretch(1);
    leftScroll->setWidget(leftWidget);

    // Right panel: Live Full-Text Editable Input Script Editor
    auto* rightWidget = new QWidget(splitter);
    auto* rightLayout = new QVBoxLayout(rightWidget);
    rightLayout->setContentsMargins(8, 4, 4, 4);

    auto* previewHdrWrap = new QWidget(rightWidget);
    auto* previewHdr = new FlowLayout();
    previewHdr->setSpacing(6);
    previewModeBadge_ = new QLabel(previewHdrWrap);
    resetPreviewBtn_ = new QPushButton(trUi("从左侧表单重新生成"), previewHdrWrap);
    resetPreviewBtn_->setEnabled(false);
    previewHdr->addWidget(new QLabel(trUi("完整输入文件脚本（可直接在此自由编辑修改所有关键词与脚本）："), previewHdrWrap));
    previewHdr->addWidget(previewModeBadge_);
    previewHdr->addWidget(resetPreviewBtn_);
    previewHdrWrap->setLayout(previewHdr);
    rightLayout->addWidget(previewHdrWrap);

    previewEditor_ = new QPlainTextEdit(rightWidget);
    QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    mono.setPointSize(11);
    previewEditor_->setFont(mono);
    previewEditor_->setLineWrapMode(QPlainTextEdit::NoWrap);
    rightLayout->addWidget(previewEditor_, 1);

    splitter->addWidget(leftScroll);
    splitter->addWidget(rightWidget);
    splitter->setStretchFactor(0, 5);
    splitter->setStretchFactor(1, 6);

    // Bottom action buttons
    auto* btnRow = new QHBoxLayout();
    copyBtn_ = new QPushButton(trUi("复制到剪贴板"), this);
    saveBtn_ = new QPushButton(trUi("保存输入文件 (.gjf / .inp)…"), this);
    saveBtn_->setDefault(true);
    auto* closeBtn = new QPushButton(trUi("关闭"), this);
    btnRow->addWidget(copyBtn_);
    btnRow->addStretch(1);
    btnRow->addWidget(saveBtn_);
    btnRow->addWidget(closeBtn);
    rootLayout->addLayout(btnRow);

    populateEnginePresets(initialEngine);

    // Wire signals
    connect(engineCombo_, &QComboBox::currentIndexChanged, this, &QmInputDialog::onEngineChanged);
    connect(jobKindCombo_, &QComboBox::currentIndexChanged, this, &QmInputDialog::onJobKindChanged);
    connect(coordFormatCombo_, &QComboBox::currentIndexChanged, this, &QmInputDialog::onFormEdited);
    connect(titleEdit_, &QLineEdit::textChanged, this, &QmInputDialog::onFormEdited);
    connect(chargeSpin_, &QSpinBox::valueChanged, this, &QmInputDialog::onFormEdited);
    connect(multSpin_, &QSpinBox::valueChanged, this, &QmInputDialog::onFormEdited);
    connect(methodCombo_, &QComboBox::currentTextChanged, this, &QmInputDialog::onFormEdited);
    connect(basisCombo_, &QComboBox::currentTextChanged, this, &QmInputDialog::onFormEdited);
    connect(auxBasisCombo_, &QComboBox::currentTextChanged, this, &QmInputDialog::onFormEdited);
    connect(dispersionCombo_, &QComboBox::currentTextChanged, this, &QmInputDialog::onFormEdited);
    connect(solvationModelCombo_, &QComboBox::currentTextChanged, this, &QmInputDialog::onFormEdited);
    connect(solventNameCombo_, &QComboBox::currentTextChanged, this, &QmInputDialog::onFormEdited);
    connect(coresSpin_, &QSpinBox::valueChanged, this, &QmInputDialog::onFormEdited);
    connect(memoryGbSpin_, &QSpinBox::valueChanged, this, &QmInputDialog::onFormEdited);
    connect(tdStatesSpin_, &QSpinBox::valueChanged, this, &QmInputDialog::onFormEdited);
    connect(chkNameEdit_, &QLineEdit::textChanged, this, &QmInputDialog::onFormEdited);
    connect(autoGenEcpCheck_, &QCheckBox::toggled, this, &QmInputDialog::onFormEdited);
    connect(heavyEcpCombo_, &QComboBox::currentTextChanged, this, &QmInputDialog::onFormEdited);
    connect(emitWfnCheck_, &QCheckBox::toggled, this, &QmInputDialog::onFormEdited);
    connect(freezeAtomsCheck_, &QCheckBox::toggled, this, &QmInputDialog::onFormEdited);
    connect(emitFragmentsCheck_, &QCheckBox::toggled, this, &QmInputDialog::onFormEdited);
    connect(extraKeywordsEdit_, &QLineEdit::textChanged, this, &QmInputDialog::onFormEdited);
    connect(extraBlocksEdit_, &QPlainTextEdit::textChanged, this, &QmInputDialog::onFormEdited);

    connect(addConstraintBtn_, &QPushButton::clicked, this, &QmInputDialog::onAddConstraintFromSelection);
    connect(removeConstraintBtn_, &QPushButton::clicked, this, &QmInputDialog::onRemoveSelectedConstraint);
    connect(previewEditor_, &QPlainTextEdit::textChanged, this, &QmInputDialog::onPreviewManuallyEdited);
    connect(resetPreviewBtn_, &QPushButton::clicked, this, &QmInputDialog::onResetFromForm);
    connect(copyBtn_, &QPushButton::clicked, this, &QmInputDialog::onCopyToClipboard);
    connect(saveBtn_, &QPushButton::clicked, this, &QmInputDialog::onSaveToFile);
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::accept);

    refreshSpinValidationBadge();
    regeneratePreview();
}

void QmInputDialog::populateEnginePresets(mol3d::QmEngineTarget engine) {
    updatingPreviewProgrammatically_ = true;
    methodCombo_->clear();
    basisCombo_->clear();
    auxBasisCombo_->clear();
    dispersionCombo_->clear();

    if (engine == mol3d::QmEngineTarget::Gaussian16) {
        methodCombo_->addItems({QStringLiteral("B3LYP"), QStringLiteral("M062X"), QStringLiteral("wB97XD"),
                                QStringLiteral("PBE1PBE"), QStringLiteral("CAM-B3LYP"), QStringLiteral("TPSSh"),
                                QStringLiteral("HF"), QStringLiteral("MP2"), QStringLiteral("CCSD(T)"),
                                QStringLiteral("PM7"), QStringLiteral("PM6")});
        basisCombo_->addItems({QStringLiteral("def2SVP"), QStringLiteral("def2TZVP"), QStringLiteral("6-31G(d)"),
                               QStringLiteral("6-31G(d,p)"), QStringLiteral("6-311+G(d,p)"), QStringLiteral("cc-pVDZ"),
                               QStringLiteral("cc-pVTZ"), QStringLiteral("aug-cc-pVTZ"), QStringLiteral("LANL2DZ"),
                               QStringLiteral("SDD")});
        auxBasisCombo_->addItem(QStringLiteral("None"));
        auxBasisCombo_->setEnabled(false);
        chkNameEdit_->setEnabled(true);
        autoGenEcpCheck_->setEnabled(true);
        heavyEcpCombo_->setEnabled(true);
        dispersionCombo_->addItems({QStringLiteral("GD3BJ"), QStringLiteral("GD3"), QStringLiteral("None")});
    } else {
        methodCombo_->addItems({QStringLiteral("B3LYP"), QStringLiteral("r2SCAN-3c"), QStringLiteral("B97-3c"),
                                QStringLiteral("PBE0"), QStringLiteral("wB97X-D3"), QStringLiteral("M062X"),
                                QStringLiteral("CAM-B3LYP"), QStringLiteral("TPSSh"), QStringLiteral("RI-MP2"),
                                QStringLiteral("DLPNO-CCSD(T)")});
        basisCombo_->addItems({QStringLiteral("def2-SVP"), QStringLiteral("def2-TZVP"), QStringLiteral("def2-TZVPP"),
                               QStringLiteral("def2-QZVP"), QStringLiteral("ma-def2-SVP"), QStringLiteral("ma-def2-TZVP"),
                               QStringLiteral("cc-pVDZ"), QStringLiteral("cc-pVTZ"), QStringLiteral("aug-cc-pVTZ")});
        auxBasisCombo_->setEnabled(true);
        auxBasisCombo_->addItems({QStringLiteral("def2/J"), QStringLiteral("def2/JK"), QStringLiteral("AutoAux"), QStringLiteral("None")});
        chkNameEdit_->setEnabled(false);
        autoGenEcpCheck_->setEnabled(false);
        heavyEcpCombo_->setEnabled(false);
        dispersionCombo_->addItems({QStringLiteral("D3BJ"), QStringLiteral("D4"), QStringLiteral("D3ZERO"), QStringLiteral("None")});
    }
    updatingPreviewProgrammatically_ = false;
}

mol3d::QmJobSpec QmInputDialog::currentJobSpec() const {
    mol3d::QmJobSpec s;
    s.engine = static_cast<mol3d::QmEngineTarget>(engineCombo_->currentData().toInt());
    s.jobKind = static_cast<mol3d::QmJobKind>(jobKindCombo_->currentData().toInt());
    s.title = titleEdit_->text().trimmed().toStdString();
    s.charge = chargeSpin_->value();
    s.multiplicity = multSpin_->value();
    s.method = methodCombo_->currentText().trimmed().toStdString();
    s.basisSet = basisCombo_->currentText().trimmed().toStdString();
    s.auxiliaryBasis = auxBasisCombo_->currentText().trimmed().toStdString();
    s.dispersion = dispersionCombo_->currentText().trimmed().toStdString();
    QString sm = solvationModelCombo_->currentText().trimmed();
    if (sm.compare(QStringLiteral("None"), Qt::CaseInsensitive) != 0) {
        s.solvationModel = sm.toStdString();
        s.solventName = solventNameCombo_->currentText().trimmed().toStdString();
    }
    s.cpuCores = coresSpin_->value();
    s.totalMemoryMB = memoryGbSpin_->value() * 1024;
    s.checkpointName = chkNameEdit_->text().trimmed().toStdString();
    s.tdNStates = tdStatesSpin_->value();
    s.autoAssignHeavyAtomEcp = autoGenEcpCheck_->isChecked();
    s.heavyAtomEcpBasis = heavyEcpCombo_->currentText().trimmed().toStdString();
    s.emitWavefunctionExportKeyword = emitWfnCheck_->isChecked();
    s.freezeFlaggedDocumentAtoms = freezeAtomsCheck_->isChecked();
    s.emitFragmentTags = emitFragmentsCheck_->isChecked();
    s.useInternalZMatrix = (coordFormatCombo_ && coordFormatCombo_->currentData().toInt() == 1);
    s.extraKeywords = extraKeywordsEdit_->text().trimmed().toStdString();
    s.customExtraBlocks = extraBlocksEdit_->toPlainText().toStdString();
    s.constraints = constraints_;
    return s;
}

QString QmInputDialog::currentScriptText() const {
    std::string raw = previewEditor_->toPlainText().toStdString();
    auto engine = static_cast<mol3d::QmEngineTarget>(engineCombo_->currentData().toInt());
    if (engine == mol3d::QmEngineTarget::Gaussian16) {
        raw = mol3d::QmIo::normalizeRawGaussianText(raw);
    } else if (!raw.empty() && raw.back() != '\n') {
        raw.push_back('\n');
    }
    return QString::fromStdString(raw);
}

void QmInputDialog::onEngineChanged(int) {
    // Save any active manual draft for the previous engine before switching so user edits are NEVER silently lost!
    if (manualOverrideActive_) {
        if (activeEngine_ == mol3d::QmEngineTarget::Gaussian16) {
            manualDraftGaussian_ = previewEditor_->toPlainText();
            hasManualDraftGaussian_ = true;
        } else {
            manualDraftOrca_ = previewEditor_->toPlainText();
            hasManualDraftOrca_ = true;
        }
    }

    auto eng = static_cast<mol3d::QmEngineTarget>(engineCombo_->currentData().toInt());
    activeEngine_ = eng;
    populateEnginePresets(eng);

    const bool restoreDraft = (eng == mol3d::QmEngineTarget::Gaussian16) ? hasManualDraftGaussian_ : hasManualDraftOrca_;
    if (restoreDraft) {
        updatingPreviewProgrammatically_ = true;
        const QString draft = (eng == mol3d::QmEngineTarget::Gaussian16) ? manualDraftGaussian_ : manualDraftOrca_;
        previewEditor_->setPlainText(draft);
        manualOverrideActive_ = true;
        latestGeneratorError_.clear();
        resetPreviewBtn_->setEnabled(true);
        const bool nonEmpty = !draft.trimmed().isEmpty();
        if (copyBtn_) copyBtn_->setEnabled(nonEmpty);
        if (saveBtn_) saveBtn_->setEnabled(nonEmpty);
        previewModeBadge_->setText(trUi("【手动自由编辑模式：保存/复制将原样保留您的修改】"));
        previewModeBadge_->setStyleSheet(QStringLiteral("color: #B45309; font-weight: 600;"));
        refreshSpinValidationBadge();
        updatingPreviewProgrammatically_ = false;
    } else {
        manualOverrideActive_ = false;
        refreshSpinValidationBadge();
        regeneratePreview();
    }
}

void QmInputDialog::onJobKindChanged(int) {
    auto jk = static_cast<mol3d::QmJobKind>(jobKindCombo_->currentData().toInt());
    if (jk == mol3d::QmJobKind::RelaxedScan) {
        constraintIsScanCheck_->setChecked(true);
    }
    onFormEdited();
}

void QmInputDialog::onFormEdited() {
    if (updatingPreviewProgrammatically_) return;
    refreshSpinValidationBadge();
    if (!manualOverrideActive_) {
        regeneratePreview();
    }
}

void QmInputDialog::onPreviewManuallyEdited() {
    if (updatingPreviewProgrammatically_) return;
    manualOverrideActive_ = true;
    latestGeneratorError_.clear();
    activeEngine_ = static_cast<mol3d::QmEngineTarget>(engineCombo_->currentData().toInt());
    const QString curText = previewEditor_->toPlainText();
    if (activeEngine_ == mol3d::QmEngineTarget::Gaussian16) {
        manualDraftGaussian_ = curText;
        hasManualDraftGaussian_ = true;
    } else {
        manualDraftOrca_ = curText;
        hasManualDraftOrca_ = true;
    }
    const bool nonEmpty = !curText.trimmed().isEmpty();
    if (copyBtn_) copyBtn_->setEnabled(nonEmpty);
    if (saveBtn_) saveBtn_->setEnabled(nonEmpty);
    resetPreviewBtn_->setEnabled(true);
    previewModeBadge_->setText(trUi("【手动自由编辑模式：保存/复制将原样保留您的修改】"));
    previewModeBadge_->setStyleSheet(QStringLiteral("color: #B45309; font-weight: 600;"));
    refreshSpinValidationBadge();
}

void QmInputDialog::onResetFromForm() {
    manualOverrideActive_ = false;
    activeEngine_ = static_cast<mol3d::QmEngineTarget>(engineCombo_->currentData().toInt());
    if (activeEngine_ == mol3d::QmEngineTarget::Gaussian16) hasManualDraftGaussian_ = false;
    else hasManualDraftOrca_ = false;
    resetPreviewBtn_->setEnabled(false);
    refreshSpinValidationBadge();
    regeneratePreview();
}

void QmInputDialog::refreshSpinValidationBadge() {
    if (manualOverrideActive_) {
        spinStatusLabel_->setText(trUi("【手动脚本模式：将在保存时直接校验右侧实际脚本】"));
        spinStatusLabel_->setStyleSheet(QStringLiteral("color: #B45309; font-weight: 600;"));
        return;
    }
    mol3d::Mol3DDocument tmp = doc_;
    tmp.netCharge = chargeSpin_->value();
    tmp.spinMultiplicity = multSpin_->value();
    auto res = tmp.validateChargeAndSpin();
    if (res.valid) {
        spinStatusLabel_->setText(
            trUi("✓ 电子数 = %1 (α=%2, β=%3)")
                .arg(res.totalElectrons)
                .arg(res.alphaElectrons)
                .arg(res.betaElectrons));
        spinStatusLabel_->setStyleSheet(QStringLiteral("color: #15803D; font-weight: 600;"));
    } else {
        spinStatusLabel_->setText(QStringLiteral("⚠ ") + xdc::i18n::coreMessage(xdc::i18n::current(), res.diagnostic));
        spinStatusLabel_->setStyleSheet(QStringLiteral("color: #DC2626; font-weight: 600;"));
    }
}

void QmInputDialog::regeneratePreview() {
    updatingPreviewProgrammatically_ = true;
    const auto spec = currentJobSpec();
    std::string blockErr, nonBlockWarn;
    const bool ok = mol3d::QmIo::validateJobSpecForGeneration(doc_, spec, &blockErr, &nonBlockWarn);
    if (!ok) {
        latestGeneratorError_ = xdc::i18n::coreMessage(xdc::i18n::current(), blockErr);
        previewEditor_->clear();
        previewModeBadge_->setText(QStringLiteral("⚠ ") + latestGeneratorError_);
        previewModeBadge_->setStyleSheet(QStringLiteral("color: #DC2626; font-weight: 600;"));
        if (copyBtn_) copyBtn_->setEnabled(false);
        if (saveBtn_) saveBtn_->setEnabled(false);
        resetPreviewBtn_->setEnabled(false);
        updatingPreviewProgrammatically_ = false;
        return;
    }

    latestGeneratorError_.clear();
    std::string genWarn;
    std::string txt = (spec.engine == mol3d::QmEngineTarget::Gaussian16)
        ? mol3d::QmIo::generateGaussianInput(doc_, spec, &genWarn)
        : mol3d::QmIo::generateOrcaInput(doc_, spec, &genWarn);
    previewEditor_->setPlainText(QString::fromStdString(txt));
    const std::string& activeWarn = !nonBlockWarn.empty() ? nonBlockWarn : genWarn;
    if (!activeWarn.empty()) {
        previewModeBadge_->setText(QStringLiteral("⚠ ") + xdc::i18n::coreMessage(xdc::i18n::current(), activeWarn));
        previewModeBadge_->setStyleSheet(QStringLiteral("color: #B45309; font-weight: 600;"));
    } else {
        previewModeBadge_->setText(trUi("【实时联动预览】"));
        previewModeBadge_->setStyleSheet(QStringLiteral("color: #0369A1;"));
    }
    const bool ready = !txt.empty();
    if (copyBtn_) copyBtn_->setEnabled(ready);
    if (saveBtn_) saveBtn_->setEnabled(ready);
    resetPreviewBtn_->setEnabled(false);
    updatingPreviewProgrammatically_ = false;
}

void QmInputDialog::onAddConstraintFromSelection() {
    if (selectedAtoms_.size() < 2 || selectedAtoms_.size() > 4) return;
    mol3d::QmConstraintSpec c;
    if (selectedAtoms_.size() == 2) c.kind = mol3d::InternalCoordKind::BondLength;
    else if (selectedAtoms_.size() == 3) c.kind = mol3d::InternalCoordKind::BondAngle;
    else c.kind = mol3d::InternalCoordKind::Dihedral;
    for (size_t k = 0; k < selectedAtoms_.size(); ++k) c.atomIndices0Based[k] = selectedAtoms_[k];
    c.isScan = constraintIsScanCheck_->isChecked();
    c.scanEndValue = scanEndSpin_->value();
    c.scanSteps = scanStepsSpin_->value();
    constraints_.push_back(c);
    refreshConstraintsTable();
    if (!manualOverrideActive_) regeneratePreview();
}

void QmInputDialog::onRemoveSelectedConstraint() {
    int row = constraintsTable_->currentRow();
    if (row < 0 || size_t(row) >= constraints_.size()) return;
    constraints_.erase(constraints_.begin() + row);
    refreshConstraintsTable();
    if (!manualOverrideActive_) regeneratePreview();
}

void QmInputDialog::refreshConstraintsTable() {
    constraintsTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    constraintsTable_->setRowCount(int(constraints_.size()));
    for (size_t i = 0; i < constraints_.size(); ++i) {
        const auto& c = constraints_[i];
        QString kindStr = (c.kind == mol3d::InternalCoordKind::BondLength) ? trUi("键长 (B)")
                        : (c.kind == mol3d::InternalCoordKind::BondAngle)  ? trUi("键角 (A)")
                                                                           : trUi("二面角 (D)");
        int nA = (c.kind == mol3d::InternalCoordKind::BondLength) ? 2
               : (c.kind == mol3d::InternalCoordKind::BondAngle)  ? 3 : 4;
        QStringList idxList;
        for (int k = 0; k < nA; ++k) {
            int ai = c.atomIndices0Based[size_t(k)];
            QString sym = (ai >= 0 && size_t(ai) < doc_.atoms.size())
                ? QString::fromLatin1(mol3d::elementInfo3D(doc_.atoms[size_t(ai)].atomicNumber).symbol)
                : QStringLiteral("?");
            idxList << QStringLiteral("%1%2").arg(sym).arg(ai + 1);
        }
        QString modeStr = c.isScan ? trUi("柔性扫描 (Scan)") : trUi("冻结固定 (Freeze)");
        QString detail = c.isScan
            ? trUi("终点 %1, %2 步").arg(c.scanEndValue, 0, 'f', 3).arg(c.scanSteps)
            : trUi("保持当前几何值");

        constraintsTable_->setItem(int(i), 0, new QTableWidgetItem(kindStr));
        constraintsTable_->setItem(int(i), 1, new QTableWidgetItem(idxList.join(QStringLiteral(" - "))));
        constraintsTable_->setItem(int(i), 2, new QTableWidgetItem(modeStr));
        constraintsTable_->setItem(int(i), 3, new QTableWidgetItem(detail));
    }
}

void QmInputDialog::onCopyToClipboard() {
    if (!manualOverrideActive_ && !latestGeneratorError_.isEmpty()) {
        QMessageBox::warning(this, trUi("输入参数尚未就绪"), latestGeneratorError_);
        return;
    }
    const QString script = currentScriptText();
    if (script.trimmed().isEmpty()) {
        QMessageBox::warning(this, trUi("输入脚本为空"), trUi("当前没有可复制的有效输入脚本内容。"));
        return;
    }
    QApplication::clipboard()->setText(script);
}

void QmInputDialog::onSaveToFile() {
    if (!manualOverrideActive_ && !latestGeneratorError_.isEmpty()) {
        QMessageBox::warning(this, trUi("输入参数尚未就绪"), latestGeneratorError_);
        return;
    }

    const QString script = currentScriptText();
    if (script.trimmed().isEmpty()) {
        QMessageBox::warning(this, trUi("输入脚本为空"), trUi("当前没有可保存的有效输入脚本内容。"));
        return;
    }

    const auto eng = static_cast<mol3d::QmEngineTarget>(engineCombo_->currentData().toInt());
    if (!manualOverrideActive_) {
        mol3d::Mol3DDocument checkDoc = doc_;
        checkDoc.netCharge = chargeSpin_->value();
        checkDoc.spinMultiplicity = multSpin_->value();
        auto sv = checkDoc.validateChargeAndSpin();
        if (!sv.valid) {
            auto ans = QMessageBox::question(
                this,
                trUi("电荷与自旋多重度校验警告"),
                xdc::i18n::coreMessage(xdc::i18n::current(), sv.diagnostic) + QStringLiteral("\n\n") +
                    trUi("是否仍要强制保存该输入文件？"),
                QMessageBox::Yes | QMessageBox::No,
                QMessageBox::No);
            if (ans != QMessageBox::Yes) return;
        }
    } else {
        // Validate the ACTUAL manual script text rather than stale left-hand form widgets!
        mol3d::Mol3DDocument parsedScriptDoc;
        std::string parseErr;
        const std::string rawStd = script.toStdString();
        const bool parsedOk = (eng == mol3d::QmEngineTarget::Gaussian16)
            ? mol3d::QmIo::parseGaussianInputText(rawStd, parsedScriptDoc, &parseErr)
            : mol3d::QmIo::parseOrcaInputText(rawStd, parsedScriptDoc, &parseErr);
        if (!parsedOk) {
            auto ans = QMessageBox::question(
                this,
                trUi("手动编辑脚本未通过标准坐标解析校验"),
                trUi("当前处于手动自由编辑模式，脚本未能按标准笛卡尔坐标输入解析（可能包含 Geom=Check 或自定义控制段落）：\n%1\n\n是否按原样保存此未经验证的手动脚本？")
                    .arg(xdc::i18n::coreMessage(xdc::i18n::current(), parseErr)),
                QMessageBox::Yes | QMessageBox::No,
                QMessageBox::No);
            if (ans != QMessageBox::Yes) return;
        } else {
            auto sv = parsedScriptDoc.validateChargeAndSpin();
            if (!sv.valid) {
                auto ans = QMessageBox::question(
                    this,
                    trUi("电荷与自旋多重度校验警告"),
                    xdc::i18n::coreMessage(xdc::i18n::current(), sv.diagnostic) + QStringLiteral("\n\n") +
                        trUi("是否仍要强制保存该输入文件？"),
                    QMessageBox::Yes | QMessageBox::No,
                    QMessageBox::No);
                if (ans != QMessageBox::Yes) return;
            }
        }
    }

    QString filter = (eng == mol3d::QmEngineTarget::Gaussian16)
        ? trUi("Gaussian 输入文件 (*.gjf *.com)")
        : trUi("ORCA 输入文件 (*.inp)");
    QString defName = (eng == mol3d::QmEngineTarget::Gaussian16) ? QStringLiteral("job.gjf") : QStringLiteral("job.inp");
    QString outPath = QFileDialog::getSaveFileName(this, trUi("保存量化输入文件"), defName, filter);
    if (outPath.isEmpty()) return;

    QSaveFile f(outPath);
    if (!f.open(QIODevice::WriteOnly)) {
        QMessageBox::warning(this, trUi("保存失败"), trUi("无法写入目标文件: %1").arg(outPath));
        return;
    }
    const QByteArray utf8 = script.toUtf8();
    f.write(utf8);
    if (!f.commit()) {
        QMessageBox::warning(this, trUi("保存失败"), trUi("提交保存失败: %1").arg(outPath));
    }
}

} // namespace xdc::ui3d
