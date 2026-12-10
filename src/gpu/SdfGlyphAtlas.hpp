// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "../core/ChemTypes.hpp"
#include <atomic>
#include <cstdint>
#include <memory>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace xdc {

struct GlyphMetric {
    bool valid = false;
    int slot = -1;
    Vec2 uvMin{};
    Vec2 uvMax{};
    // Normalized metrics relative to fontSizePt == 1.0f
    float bearingX = 0.0f; // Offset from pen X to quad left
    float bearingY = 0.0f; // Offset from baseline Y (upwards negative) to quad top
    float quadW = 0.0f;
    float quadH = 0.0f;
    float advanceX = 0.6f;
};

// Dynamic Full-Unicode (Latin + Full Chinese CJK + Greek + Math Symbols) Multi-Font
// 16-bit R16_UNORM Subpixel-Exact Anti-Aliased SDF Glyph Atlas (4096x4096, 3136 live glyph slots).
class SdfGlyphAtlas {
public:
    static constexpr int kAtlasWidth = 4096;
    static constexpr int kAtlasHeight = 4096;
    static constexpr int kCellSize = 72;
    static constexpr int kGridCols = kAtlasWidth / kCellSize;  // 56
    static constexpr int kGridRows = kAtlasHeight / kCellSize; // 56 (3136 live glyph slots)
    static constexpr int kMaxSlots = kGridCols * kGridRows;
    static constexpr float kSdfSpreadTexels = 8.0f;

    SdfGlyphAtlas() = default;
    SdfGlyphAtlas(const SdfGlyphAtlas&) = delete;
    SdfGlyphAtlas& operator=(const SdfGlyphAtlas&) = delete;

    // Registers embedded DejaVu Sans (Latin/Greek/Math/Chem symbols) + Droid Sans Fallback (full CJK)
    // into QFontDatabase once per process so NO device ever renders missing-glyph tofu boxes!
    static void ensureBundledFontsRegistered();

    void build(const std::string& defaultFontFamily = "Arial");
    void beginFrame() const { currentFrameGen_.fetch_add(1, std::memory_order_relaxed); }

    bool isBuilt() const { return !pixels16_.empty(); }
    const std::string& fontFamily() const { return defaultFontFamily_; }
    const std::vector<uint16_t>& pixels16() const { return pixels16_; }
    size_t vramBytes() const { return pixels16_.size() * sizeof(uint16_t); }

    bool hasPendingUpload() const { return gpuUploadNeeded_.load(std::memory_order_acquire); }
    bool consumeGpuUploadNeeded() const { return gpuUploadNeeded_.exchange(false); }
    bool consumeDirtyRowSpan(int& outMinY, int& outHeight) const;
    void markDirtyRowSpan(int minY, int rowHeight) const;

    // Thread-safe on-demand Unicode + per-object font/bold/italic SDF glyph lookup & baking!
    GlyphMetric ensureGlyph(char32_t codepoint,
                            const std::string& fontFamily = {},
                            bool bold = false,
                            bool italic = false) const;

    // Legacy single-byte convenience wrapper (maps control slots 0x11..0x16 to italic R/S/E/Z/m/z)
    GlyphMetric metric(char ch) const;

private:
    struct GlyphKey {
        char32_t codepoint = 0;
        uint16_t fontId = 0;
        uint8_t flags = 0; // bit0 = bold, bit1 = italic
        bool operator==(const GlyphKey& o) const noexcept {
            return codepoint == o.codepoint && fontId == o.fontId && flags == o.flags;
        }
    };

    struct GlyphKeyHash {
        size_t operator()(const GlyphKey& k) const noexcept {
            uint64_t h = static_cast<uint64_t>(k.codepoint) * 11400714819323198485ULL;
            h ^= (static_cast<uint64_t>(k.fontId) << 16) | static_cast<uint64_t>(k.flags);
            return static_cast<size_t>(h ^ (h >> 29));
        }
    };

    uint16_t getOrRegisterFontLocked(const std::string& family) const;
    GlyphMetric bakeGlyphSlotLocked(char32_t codepoint, const std::string& family, bool bold, bool italic, int slot) const;

    std::string defaultFontFamily_ = "Arial";
    mutable std::shared_mutex mutex_;
    mutable std::vector<uint16_t> pixels16_;
    mutable std::vector<std::string> fontTable_;
    mutable std::unordered_map<std::string, uint16_t> fontToId_;
    mutable std::unordered_map<GlyphKey, GlyphMetric, GlyphKeyHash> cache_;
    mutable std::vector<GlyphKey> slotOwnerKeys_;
    mutable std::vector<uint8_t> slotOccupied_;
    mutable std::unique_ptr<std::atomic<uint64_t>[]> slotLastUsedFrame_;
    mutable size_t slotLastUsedCount_ = 0;
    mutable int nextDynamicSlot_ = 0;
    mutable int pinnedSlotCount_ = 0;
    mutable int dirtyMinY_ = kAtlasHeight;
    mutable int dirtyMaxY_ = 0;
    mutable std::atomic<uint64_t> currentFrameGen_{1};
    mutable std::atomic<bool> gpuUploadNeeded_{false};
};

} // namespace xdc
