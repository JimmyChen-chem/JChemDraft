// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "ChemTypes.hpp"
#include <cstdint>

namespace xdc {

enum class PaperSize : uint8_t {
    A4 = 0,       // 210 x 297 mm = 595.28 x 841.89 pt
    US_Letter = 1 // 8.5 x 11 in  = 612.00 x 792.00 pt
};

enum class PageOrientation : uint8_t {
    Portrait = 0,
    Landscape = 1
};

// Manages a dynamically expandable M (rows, vertical) x N (cols, horizontal) page matrix.
// Pages are laid out contiguously in document point space so large multi-step synthesis
// schemes can either stay within individual pages or span seamlessly across pages.
class PageGrid {
public:
    PageGrid() = default;

    static constexpr uint32_t kMaxTotalPages = 100u;

    uint32_t rows() const { return rows_; }
    uint32_t cols() const { return cols_; }
    uint32_t totalPages() const { return rows_ * cols_; }
    bool canAddColumnRight() const { return rows_ * (cols_ + 1u) <= kMaxTotalPages; }
    bool canRemoveColumnRight() const { return cols_ > 1u; }
    bool canAddRowBottom() const { return (rows_ + 1u) * cols_ <= kMaxTotalPages; }
    bool canRemoveRowBottom() const { return rows_ > 1u; }
    PaperSize paperSize() const { return paperSize_; }
    PageOrientation orientation() const { return orientation_; }
    float marginPt() const { return marginPt_; }

    void setGrid(uint32_t rows, uint32_t cols);
    bool addColumnRight();   // Horizontal page expansion
    bool removeColumnRight();
    bool addRowBottom();     // Vertical page expansion
    bool removeRowBottom();

    void setPaperSize(PaperSize size) { paperSize_ = size; }
    void setOrientation(PageOrientation orient) { orientation_ = orient; }
    void toggleOrientation();

    float singlePageWidthPt() const;
    float singlePageHeightPt() const;

    Rect2D pageRect(uint32_t row, uint32_t col) const;
    Rect2D pageInnerMarginRect(uint32_t row, uint32_t col) const;
    Rect2D totalDocumentRect() const;

private:
    uint32_t rows_ = 1;
    uint32_t cols_ = 1;
    PaperSize paperSize_ = PaperSize::A4;
    PageOrientation orientation_ = PageOrientation::Landscape; // Great default for reaction schemes
    float marginPt_ = 36.0f; // 0.5 inch margin
};

} // namespace xdc
