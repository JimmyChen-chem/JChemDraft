// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "PageGrid.hpp"
#include <algorithm>

namespace xdc {

void PageGrid::setGrid(uint32_t rows, uint32_t cols) {
    rows_ = std::clamp(rows, 1u, kMaxTotalPages);
    const uint32_t maxCols = std::max(1u, kMaxTotalPages / rows_);
    cols_ = std::clamp(cols, 1u, maxCols);
}

bool PageGrid::addColumnRight() {
    if (!canAddColumnRight()) return false;
    ++cols_;
    return true;
}

bool PageGrid::removeColumnRight() {
    if (!canRemoveColumnRight()) return false;
    --cols_;
    return true;
}

bool PageGrid::addRowBottom() {
    if (!canAddRowBottom()) return false;
    ++rows_;
    return true;
}

bool PageGrid::removeRowBottom() {
    if (!canRemoveRowBottom()) return false;
    --rows_;
    return true;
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
