// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "../mol3d/QmIo.hpp"
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <vector>

namespace xdc::ui3d {

class QmInputDialog : public QDialog {
    Q_OBJECT
public:
    explicit QmInputDialog(const mol3d::Mol3DDocument& doc,
                           const std::vector<int>& selectedAtoms0Based = {},
                           mol3d::QmEngineTarget initialEngine = mol3d::QmEngineTarget::Gaussian16,
                           QWidget* parent = nullptr);

    mol3d::QmJobSpec currentJobSpec() const;
    QString currentScriptText() const;

private slots:
    void onEngineChanged(int idx);
    void onJobKindChanged(int idx);
    void onFormEdited();
    void onPreviewManuallyEdited();
    void onResetFromForm();
    void onAddConstraintFromSelection();
    void onRemoveSelectedConstraint();
    void onCopyToClipboard();
    void onSaveToFile();

private:
    void populateEnginePresets(mol3d::QmEngineTarget engine);
    void regeneratePreview();
    void refreshSpinValidationBadge();
    void refreshConstraintsTable();

    mol3d::Mol3DDocument doc_;
    std::vector<int> selectedAtoms_;
    std::vector<mol3d::QmConstraintSpec> constraints_;

    bool updatingPreviewProgrammatically_ = false;
    bool manualOverrideActive_ = false;
    mol3d::QmEngineTarget activeEngine_ = mol3d::QmEngineTarget::Gaussian16;
    QString latestGeneratorError_;
    QString manualDraftGaussian_;
    QString manualDraftOrca_;
    bool hasManualDraftGaussian_ = false;
    bool hasManualDraftOrca_ = false;

    QComboBox* engineCombo_ = nullptr;
    QComboBox* jobKindCombo_ = nullptr;
    QComboBox* coordFormatCombo_ = nullptr;
    QLineEdit* titleEdit_ = nullptr;
    QSpinBox* chargeSpin_ = nullptr;
    QSpinBox* multSpin_ = nullptr;
    QLabel* spinStatusLabel_ = nullptr;

    QComboBox* methodCombo_ = nullptr;
    QComboBox* basisCombo_ = nullptr;
    QComboBox* auxBasisCombo_ = nullptr;
    QComboBox* dispersionCombo_ = nullptr;
    QComboBox* solvationModelCombo_ = nullptr;
    QComboBox* solventNameCombo_ = nullptr;

    QSpinBox* coresSpin_ = nullptr;
    QSpinBox* memoryGbSpin_ = nullptr;
    QLineEdit* chkNameEdit_ = nullptr;
    QSpinBox* tdStatesSpin_ = nullptr;

    QCheckBox* autoGenEcpCheck_ = nullptr;
    QComboBox* heavyEcpCombo_ = nullptr;
    QCheckBox* emitWfnCheck_ = nullptr;
    QCheckBox* freezeAtomsCheck_ = nullptr;
    QCheckBox* emitFragmentsCheck_ = nullptr;

    QLineEdit* extraKeywordsEdit_ = nullptr;
    QPlainTextEdit* extraBlocksEdit_ = nullptr;

    QTableWidget* constraintsTable_ = nullptr;
    QCheckBox* constraintIsScanCheck_ = nullptr;
    QDoubleSpinBox* scanEndSpin_ = nullptr;
    QSpinBox* scanStepsSpin_ = nullptr;
    QPushButton* addConstraintBtn_ = nullptr;
    QPushButton* removeConstraintBtn_ = nullptr;

    QLabel* previewModeBadge_ = nullptr;
    QPushButton* resetPreviewBtn_ = nullptr;
    QPlainTextEdit* previewEditor_ = nullptr;
    QPushButton* copyBtn_ = nullptr;
    QPushButton* saveBtn_ = nullptr;
};

} // namespace xdc::ui3d
