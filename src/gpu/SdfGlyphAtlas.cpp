// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "SdfGlyphAtlas.hpp"

#include <QFont>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QImage>
#include <QPainter>
#include <QString>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <mutex>
#include <vector>

static void mountEmbeddedJChemDraftResources() {
    Q_INIT_RESOURCE(jchemdraft);
}

namespace xdc {

namespace {

constexpr float kInf = 1e20f;

// Felzenszwalb & Huttenlocher O(N) exact 1D squared Euclidean distance transform
void edt1D(const float* f, float* d, int n, int* v, float* z) {
    int k = 0;
    v[0] = 0;
    z[0] = -kInf;
    z[1] = +kInf;
    for (int q = 1; q < n; ++q) {
        float s = 0.0f;
        while (true) {
            int vk = v[k];
            s = ((f[q] + float(q * q)) - (f[vk] + float(vk * vk))) / float(2 * q - 2 * vk);
            if (s <= z[k]) {
                --k;
            } else {
                break;
            }
        }
        ++k;
        v[k] = q;
        z[k] = s;
        z[k + 1] = +kInf;
    }
    k = 0;
    for (int q = 0; q < n; ++q) {
        while (z[k + 1] < float(q)) {
            ++k;
        }
        int dx = q - v[k];
        d[q] = float(dx * dx) + f[v[k]];
    }
}

void compute2DEdt(const std::vector<uint8_t>& mask, int w, int h, bool insideFlag, std::vector<float>& outDist) {
    std::vector<float> grid(size_t(w * h), 0.0f);
    for (int i = 0; i < w * h; ++i) {
        bool isTarget = insideFlag ? (mask[size_t(i)] >= 128) : (mask[size_t(i)] < 128);
        grid[size_t(i)] = isTarget ? 0.0f : kInf;
    }

    const size_t maxDim = static_cast<size_t>(std::max(w, h));
    std::vector<float> f(maxDim), d(maxDim), z(maxDim + 1);
    std::vector<int> v(maxDim);

    for (int x = 0; x < w; ++x) {
        for (int y = 0; y < h; ++y) f[size_t(y)] = grid[size_t(y * w + x)];
        edt1D(f.data(), d.data(), h, v.data(), z.data());
        for (int y = 0; y < h; ++y) grid[size_t(y * w + x)] = d[size_t(y)];
    }

    outDist.resize(size_t(w * h));
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) f[size_t(x)] = grid[size_t(y * w + x)];
        edt1D(f.data(), d.data(), w, v.data(), z.data());
        for (int x = 0; x < w; ++x) outDist[size_t(y * w + x)] = std::sqrt(d[size_t(x)]);
    }
}

} // namespace

void SdfGlyphAtlas::ensureBundledFontsRegistered() {
    static std::once_flag s_once;
    std::call_once(s_once, []() {
        mountEmbeddedJChemDraftResources();
        const char* const kBundledFontRes[] = {
            ":/fonts/DejaVuSans.ttf",
            ":/fonts/DejaVuSans-Bold.ttf",
            ":/fonts/DejaVuSans-Oblique.ttf",
            ":/fonts/DejaVuSans-BoldOblique.ttf",
            ":/fonts/DroidSansFallbackFull.ttf"
        };
        QStringList loadedFamilies;
        for (const char* resPath : kBundledFontRes) {
            int id = QFontDatabase::addApplicationFont(QString::fromLatin1(resPath));
            if (id >= 0) {
                for (const QString& fam : QFontDatabase::applicationFontFamilies(id)) {
                    if (!loadedFamilies.contains(fam)) loadedFamilies.append(fam);
                }
            }
        }
        if (!loadedFamilies.isEmpty()) {
            const char* const kPrimaryChemFonts[] = {
                "Arial", "Helvetica", "Times New Roman", "Liberation Sans",
                "Segoe UI", "Noto Sans", "Noto Sans CJK SC", "Microsoft YaHei",
                "PingFang SC", "Helvetica Neue", "Sans Serif", "sans-serif"
            };
            for (const char* base : kPrimaryChemFonts) {
                QFont::insertSubstitutions(QString::fromLatin1(base), loadedFamilies);
            }
        }
    });
}

uint16_t SdfGlyphAtlas::getOrRegisterFontLocked(const std::string& family) const {
    const std::string& eff = family.empty() ? defaultFontFamily_ : family;
    auto it = fontToId_.find(eff);
    if (it != fontToId_.end()) return it->second;
    uint16_t id = static_cast<uint16_t>(fontTable_.size());
    fontTable_.push_back(eff);
    fontToId_[eff] = id;
    return id;
}

GlyphMetric SdfGlyphAtlas::bakeGlyphSlotLocked(char32_t codepoint,
                                               const std::string& family,
                                               bool bold,
                                               bool italic,
                                               int slot) const {
    constexpr int kScale = 3;
    constexpr int kHiCell = kCellSize * kScale; // 216x216 subpixel buffer
    constexpr float kRefFontPx = 126.0f;        // Fits Latin + full-width CJK cleanly with 24px SDF padding

    ensureBundledFontsRegistered();
    QString glyphStr = QString::fromUcs4(&codepoint, 1);

    QFont font(QString::fromStdString(family.empty() ? defaultFontFamily_ : family));
    font.setPixelSize(int(kRefFontPx));
    font.setBold(bold);
    font.setItalic(italic);
    font.setStyleStrategy(QFont::PreferAntialias);
    QFontMetricsF fm(font);
    if (codepoint > U' ' && !fm.inFontUcs4(codepoint)) {
        for (const QString& fbFam : {QStringLiteral("DejaVu Sans"), QStringLiteral("Droid Sans Fallback")}) {
            QFont fb(fbFam);
            fb.setPixelSize(int(kRefFontPx));
            fb.setBold(bold);
            fb.setItalic(italic);
            fb.setStyleStrategy(QFont::PreferAntialias);
            QFontMetricsF fbFm(fb);
            if (fbFm.inFontUcs4(codepoint)) {
                font = fb;
                fm = fbFm;
                break;
            }
        }
    }

    if (codepoint == U' ' || codepoint == U'\t') {
        GlyphMetric ws;
        ws.valid = false;
        ws.advanceX = std::max(0.28f, float(fm.horizontalAdvance(QStringLiteral(" "))) / kRefFontPx);
        return ws;
    }

    int col = slot % kGridCols;
    int row = slot / kGridCols;

    QImage cellImg(kHiCell, kHiCell, QImage::Format_Grayscale8);
    cellImg.fill(0);

    QRectF br = fm.boundingRect(glyphStr);
    float drawX = float(kHiCell) * 0.5f - float(br.left() + br.width() * 0.5);
    float drawY = float(kHiCell) * 0.5f - float(br.top() + br.height() * 0.5);
    {
        QPainter p(&cellImg);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::TextAntialiasing, true);
        p.setPen(Qt::white);
        p.setFont(font);
        p.drawText(QPointF(drawX, drawY), glyphStr);
        p.end();
    }

    GlyphMetric gm;
    gm.valid = true;
    gm.uvMin = {
        (float(col * kCellSize) + 1.0f) / float(kAtlasWidth),
        (float(row * kCellSize) + 1.0f) / float(kAtlasHeight)
    };
    gm.uvMax = {
        (float((col + 1) * kCellSize) - 1.0f) / float(kAtlasWidth),
        (float((row + 1) * kCellSize) - 1.0f) / float(kAtlasHeight)
    };
    float padRatio = 1.0f / float(kCellSize);
    float usableHi = float(kHiCell) * (1.0f - 2.0f * padRatio);
    gm.quadW = usableHi / kRefFontPx;
    gm.quadH = usableHi / kRefFontPx;
    gm.bearingX = (float(kScale) - drawX) / kRefFontPx;
    gm.bearingY = (float(kScale) - drawY) / kRefFontPx;
    float defaultAdv = (codepoint >= 0x2E80) ? 1.0f : 0.55f;
    // Use the font's real advance. Narrow glyphs (Arial/Helvetica 'l', 'i', 'j' ~0.22 em) must keep it:
    // only fall back when the font reports no usable advance at all.
    const float fontAdv = float(fm.horizontalAdvance(glyphStr)) / kRefFontPx;
    gm.advanceX = (fontAdv > 0.05f) ? fontAdv : defaultAdv;

    std::vector<uint8_t> mask(size_t(kHiCell * kHiCell));
    bool anyInk = false;
    for (int y = 0; y < kHiCell; ++y) {
        const uchar* scan = cellImg.constScanLine(y);
        for (int x = 0; x < kHiCell; ++x) {
            uint8_t v = scan[x];
            mask[size_t(y * kHiCell + x)] = v;
            if (v > 8) anyInk = true;
        }
    }
    if (!anyInk) {
        gm.valid = false;
        return gm;
    }

    std::vector<float> distOutside, distInside;
    compute2DEdt(mask, kHiCell, kHiCell, true, distOutside);
    compute2DEdt(mask, kHiCell, kHiCell, false, distInside);

    const float hiSpread = kSdfSpreadTexels * float(kScale);
    for (int cy = 0; cy < kCellSize; ++cy) {
        for (int cx = 0; cx < kCellSize; ++cx) {
            float sumSigned = 0.0f;
            for (int sy = 0; sy < kScale; ++sy) {
                for (int sx = 0; sx < kScale; ++sx) {
                    size_t idx = size_t((cy * kScale + sy) * kHiCell + (cx * kScale + sx));
                    uint8_t a8 = mask[idx];
                    float signedPx = 0.0f;
                    if (a8 >= 6 && a8 <= 249) {
                        // Exact subpixel anti-aliased zero-crossing directly from FreeType/Qt coverage!
                        signedPx = 0.5f - (float(a8) / 255.0f);
                    } else if (a8 >= 128) {
                        // Continuous half-pixel offset eliminates the 2.0-px EDT zero-crossing cliff!
                        signedPx = -std::max(0.0f, distInside[idx] - 0.5f);
                    } else {
                        signedPx = +std::max(0.0f, distOutside[idx] - 0.5f);
                    }
                    sumSigned += signedPx;
                }
            }
            float avgHi = sumSigned / float(kScale * kScale);
            float norm = std::clamp(0.5f - 0.5f * (avgHi / hiSpread), 0.0f, 1.0f);
            int atlasX = col * kCellSize + cx;
            int atlasY = row * kCellSize + cy;
            pixels16_[size_t(atlasY * kAtlasWidth + atlasX)] =
                static_cast<uint16_t>(std::round(norm * 65535.0f));
        }
    }

    dirtyMinY_ = std::min(dirtyMinY_, row * kCellSize);
    dirtyMaxY_ = std::max(dirtyMaxY_, (row + 1) * kCellSize);
    gpuUploadNeeded_.store(true, std::memory_order_release);
    gm.slot = slot;
    return gm;
}

bool SdfGlyphAtlas::consumeDirtyRowSpan(int& outMinY, int& outHeight) const {
    if (!gpuUploadNeeded_.load(std::memory_order_acquire)) {
        return false;
    }
    std::unique_lock<std::shared_mutex> lock(mutex_);
    if (!gpuUploadNeeded_.exchange(false, std::memory_order_acq_rel)) {
        return false;
    }
    int y0 = std::clamp(dirtyMinY_, 0, kAtlasHeight);
    int y1 = std::clamp(dirtyMaxY_, 0, kAtlasHeight);
    dirtyMinY_ = kAtlasHeight;
    dirtyMaxY_ = 0;
    if (y1 <= y0) {
        outMinY = 0;
        outHeight = kAtlasHeight;
    } else {
        outMinY = y0;
        outHeight = y1 - y0;
    }
    return true;
}

void SdfGlyphAtlas::markDirtyRowSpan(int minY, int rowHeight) const {
    if (rowHeight <= 0) return;
    std::unique_lock<std::shared_mutex> lock(mutex_);
    const int y0 = std::clamp(minY, 0, kAtlasHeight);
    const int y1 = std::clamp(minY + rowHeight, y0, kAtlasHeight);
    if (y1 <= y0) return;
    dirtyMinY_ = std::min(dirtyMinY_, y0);
    dirtyMaxY_ = std::max(dirtyMaxY_, y1);
    gpuUploadNeeded_.store(true, std::memory_order_release);
}

void SdfGlyphAtlas::build(const std::string& defaultFontFamily) {
    std::unique_lock<std::shared_mutex> lock(mutex_);
    if (!pixels16_.empty() && defaultFontFamily_ == defaultFontFamily) return;

    defaultFontFamily_ = defaultFontFamily.empty() ? "Arial" : defaultFontFamily;
    pixels16_.assign(size_t(kAtlasWidth * kAtlasHeight), 0u); // 0.0 = far outside (0.5 - 0.0 > 0 => alpha = 0)
    fontTable_.clear();
    fontToId_.clear();
    cache_.clear();
    slotOwnerKeys_.assign(size_t(kMaxSlots), GlyphKey{});
    slotOccupied_.assign(size_t(kMaxSlots), 0u);
    slotLastUsedFrame_ = std::make_unique<std::atomic<uint64_t>[]>(size_t(kMaxSlots));
    slotLastUsedCount_ = size_t(kMaxSlots);
    for (size_t i = 0; i < slotLastUsedCount_; ++i) {
        slotLastUsedFrame_[i].store(0ULL, std::memory_order_relaxed);
    }
    nextDynamicSlot_ = 0;
    dirtyMinY_ = 0;
    dirtyMaxY_ = kAtlasHeight;

    uint16_t defFontId = getOrRegisterFontLocked(defaultFontFamily_);

    // Pre-warm core printable ASCII (32..126) + italic CIP symbols (R, S, E, Z, m, z)
    for (uint32_t c = 32; c <= 126; ++c) {
        GlyphKey key{static_cast<char32_t>(c), defFontId, 0};
        if (c == 32) {
            cache_[key] = bakeGlyphSlotLocked(U' ', defaultFontFamily_, false, false, 0);
        } else {
            int slot = nextDynamicSlot_++;
            cache_[key] = bakeGlyphSlotLocked(static_cast<char32_t>(c), defaultFontFamily_, false, false, slot);
            slotOwnerKeys_[size_t(slot)] = key;
            slotOccupied_[size_t(slot)] = 1u;
        }
    }

    const char32_t italicPrewarm[6] = {U'R', U'S', U'E', U'Z', U'm', U'z'};
    for (char32_t ic : italicPrewarm) {
        GlyphKey key{ic, defFontId, 2}; // bit1 = italic
        int slot = nextDynamicSlot_++;
        cache_[key] = bakeGlyphSlotLocked(ic, defaultFontFamily_, false, true, slot);
        slotOwnerKeys_[size_t(slot)] = key;
        slotOccupied_[size_t(slot)] = 1u;
    }

    pinnedSlotCount_ = nextDynamicSlot_;
    dirtyMinY_ = 0;
    dirtyMaxY_ = kAtlasHeight;
    gpuUploadNeeded_.store(true, std::memory_order_release);
}

GlyphMetric SdfGlyphAtlas::ensureGlyph(char32_t codepoint,
                                       const std::string& fontFamily,
                                       bool bold,
                                       bool italic) const {
    if (codepoint == U'\r' || codepoint == U'\n') return GlyphMetric{};
    uint8_t flags = (bold ? 1u : 0u) | (italic ? 2u : 0u);
    const std::string& effFamily = fontFamily.empty() ? defaultFontFamily_ : fontFamily;

    uint64_t frameGen = currentFrameGen_.load(std::memory_order_relaxed);
    {
        std::shared_lock<std::shared_mutex> rlock(mutex_);
        auto fit = fontToId_.find(effFamily);
        if (fit != fontToId_.end()) {
            auto cit = cache_.find(GlyphKey{codepoint, fit->second, flags});
            if (cit != cache_.end()) {
                int sl = cit->second.slot;
                if (sl >= 0 && slotLastUsedFrame_ && size_t(sl) < slotLastUsedCount_) {
                    slotLastUsedFrame_[size_t(sl)].store(frameGen, std::memory_order_relaxed);
                }
                return cit->second;
            }
        }
    }

    std::unique_lock<std::shared_mutex> wlock(mutex_);
    if (pixels16_.empty()) {
        // Auto-initialize if called in headless batch tests before Vulkan window init
        pixels16_.assign(size_t(kAtlasWidth * kAtlasHeight), 0u);
        slotOwnerKeys_.assign(size_t(kMaxSlots), GlyphKey{});
        slotOccupied_.assign(size_t(kMaxSlots), 0u);
        slotLastUsedFrame_ = std::make_unique<std::atomic<uint64_t>[]>(size_t(kMaxSlots));
        slotLastUsedCount_ = size_t(kMaxSlots);
        for (size_t i = 0; i < slotLastUsedCount_; ++i) {
            slotLastUsedFrame_[i].store(0ULL, std::memory_order_relaxed);
        }
        nextDynamicSlot_ = 1;
        dirtyMinY_ = 0;
        dirtyMaxY_ = kAtlasHeight;
    }
    uint16_t fid = getOrRegisterFontLocked(effFamily);
    GlyphKey key{codepoint, fid, flags};
    auto cit = cache_.find(key);
    if (cit != cache_.end()) {
        int sl = cit->second.slot;
        if (sl >= 0 && slotLastUsedFrame_ && size_t(sl) < slotLastUsedCount_) {
            slotLastUsedFrame_[size_t(sl)].store(frameGen, std::memory_order_relaxed);
        }
        return cit->second;
    }

    if (codepoint == U' ' || codepoint == U'\t') {
        GlyphMetric ws = bakeGlyphSlotLocked(codepoint, effFamily, bold, italic, 0);
        cache_[key] = ws;
        return ws;
    }

    const int minDynSlot = std::max(1, pinnedSlotCount_);
    const int dynCap = std::max(1, kMaxSlots - minDynSlot);
    int chosenSlot = -1;
    for (int probe = 0; probe < dynCap; ++probe) {
        if (nextDynamicSlot_ >= kMaxSlots || nextDynamicSlot_ < minDynSlot) {
            nextDynamicSlot_ = minDynSlot;
        }
        int cand = nextDynamicSlot_++;
        uint64_t lastGen = slotLastUsedFrame_[size_t(cand)].load(std::memory_order_relaxed);
        if (!slotOccupied_[size_t(cand)] || lastGen != frameGen) {
            chosenSlot = cand;
            break;
        }
    }
    if (chosenSlot < 0) {
        // All 3,036+ dynamic glyph slots are already actively referenced in THIS single frame:
        // never overwrite an in-flight UV within the same batch!
        return GlyphMetric{};
    }

    if (slotOccupied_[size_t(chosenSlot)]) {
        cache_.erase(slotOwnerKeys_[size_t(chosenSlot)]);
    }
    GlyphMetric gm = bakeGlyphSlotLocked(codepoint, effFamily, bold, italic, chosenSlot);
    cache_[key] = gm;
    slotOwnerKeys_[size_t(chosenSlot)] = key;
    slotOccupied_[size_t(chosenSlot)] = 1u;
    slotLastUsedFrame_[size_t(chosenSlot)].store(frameGen, std::memory_order_relaxed);
    return gm;
}

GlyphMetric SdfGlyphAtlas::metric(char ch) const {
    unsigned char uc = static_cast<unsigned char>(ch);
    if (uc >= 0x11 && uc <= 0x16) {
        static constexpr char32_t mapIt[6] = {U'R', U'S', U'E', U'Z', U'm', U'z'};
        return ensureGlyph(mapIt[uc - 0x11], defaultFontFamily_, false, true);
    }
    return ensureGlyph(static_cast<char32_t>(uc), defaultFontFamily_, false, false);
}

} // namespace xdc
