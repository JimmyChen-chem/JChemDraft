// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "PageGrid.hpp"
#include <algorithm>

namespace xdc {

void PageGrid::setGrid(uint32_t rows, uint32_t cols) {
    rows_ = std::clamp(rows, 1u, 100u);
    cols_ = std::clamp(cols, 1u, 100u);
}

void PageGrid::addColumnRight() {
    if (cols_ < 100u) ++cols_;
}

void PageGrid::removeColumnRight() {
    if (cols_ > 1u) --cols_;
}

void PageGrid::addRowBottom() {
    if (rows_ < 100u) ++rows_;
}

void PageGrid::removeRowBottom() {
    if (rows_ > 1u) --rows_;
}

void PageGrid::toggleOrientation() {
    orientation_ = (orientation_ == PageOrientation::Portrait)
        ? PageOrientation::Landscape
        : PageOrientation::Portrait;
}

float PageGrid::singlePageWidthPt() const {
    float w = (paperSize_ == PaperSize::A4) ? 595.28f : 612.0f;
    float h = (paperSize_ == PaperSize::A4) ? 841.89f : 792.0f;
    return (orientation_ == PageOrientation::Portrait) ? w : h;
}

float PageGrid::singlePageHeightPt() const {
    float w = (paperSize_ == PaperSize::A4) ? 595.28f : 612.0f;
    float h = (paperSize_ == PaperSize::A4) ? 841.89f : 792.0f;
    return (orientation_ == PageOrientation::Portrait) ? h : w;
}

Rect2D PageGrid::pageRect(uint32_t row, uint32_t col) const {
    float pw = singlePageWidthPt();
    float ph = singlePageHeightPt();
    float x0 = float(col) * pw;
    float y0 = float(row) * ph;
    return {x0, y0, x0 + pw, y0 + ph};
}

Rect2D PageGrid::pageInnerMarginRect(uint32_t row, uint32_t col) const {
    return pageRect(row, col).expanded(-marginPt_);
}

Rect2D PageGrid::totalDocumentRect() const {
    return {
        0.0f,
        0.0f,
        float(cols_) * singlePageWidthPt(),
        float(rows_) * singlePageHeightPt()
    };
}

} // namespace xdc
