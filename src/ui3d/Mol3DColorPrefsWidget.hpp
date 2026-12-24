// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "../gpu3d/VulkanMol3DTypes.hpp"
#include <QCheckBox>
#include <QComboBox>
#include <QPushButton>
#include <QSpinBox>
#include <QWidget>
#include <vector>

namespace xdc::ui3d {

class Mol3DColorPrefsWidget : public QWidget {
    Q_OBJECT
public:
    explicit Mol3DColorPrefsWidget(gpu3d::Mol3DMaterialPreset referencePreset = gpu3d::Mol3DMaterialPreset::StudioMatte,
                                   bool persistImmediately = false,
                                   QWidget* parent = nullptr);

    void refreshSwatches();

    // Opens a standalone modal "Preferences -> Color" dialog with OK / Cancel / Reset All
    static bool execDialog(QWidget* parent = nullptr,
                           gpu3d::Mol3DMaterialPreset referencePreset = gpu3d::Mol3DMaterialPreset::StudioMatte);

private:
    void pickLabelColor();
    void pickElementColor(int atomicNumber, bool isGhost);
    void updateComboSelectedSwatch();

    gpu3d::Mol3DMaterialPreset refPreset_ = gpu3d::Mol3DMaterialPreset::StudioMatte;
    bool persistImmediately_ = false;

    QPushButton* labelColorBtn_ = nullptr;
    QCheckBox* haloCheck_ = nullptr;
    QSpinBox* fontSizeSpin_ = nullptr;

    struct ElemTile {
        int atomicNumber = 6;
        bool isGhost = false;
        QPushButton* button = nullptr;
    };
    std::vector<ElemTile> quickTiles_;

    QComboBox* anyElemCombo_ = nullptr;
    QPushButton* anyElemColorBtn_ = nullptr;
    QPushButton* resetOneElemBtn_ = nullptr;
};

} // namespace xdc::ui3d
