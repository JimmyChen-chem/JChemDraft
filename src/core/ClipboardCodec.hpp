// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "ChemGraph.hpp"
#include "PageGrid.hpp"
#include "StyleSheet.hpp"

#include <QByteArray>
#include <QImage>
#include <QString>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

class QMimeData;

namespace xdc {

namespace ClipboardCodec {

// Embeds UTF-8 CDXML inside a zlib-compressed PNG iTXt chunk ("JChemDraft-CDXML") before IDAT.
// Returns original pngBytes unchanged on invalid input or oversized payload.
QByteArray embedCdxmlInPng(const QByteArray& pngBytes, const std::string& cdxmlUtf8);

// Extracts UTF-8 CDXML from a PNG iTXt/zTXt/tEXt chunk ("JChemDraft-CDXML") with CRC & size checks.
std::optional<std::string> extractCdxmlFromPng(const QByteArray& pngBytes);

// Embeds zlib+base64 CDXML inside a versioned, namespaced SVG <metadata> block.
QByteArray embedCdxmlInSvg(const QByteArray& svgBytes, const std::string& cdxmlUtf8);

// Extracts CDXML from an SVG <metadata> block created by JChemDraft.
std::optional<std::string> extractCdxmlFromSvg(const QByteArray& svgBytes);

// Decodes MDLCT length-prefixed clipboard records into standard V2000 Molfile text.
std::optional<std::string> decodeMdlctBytes(const QByteArray& raw);

// Builds an immutable CanvasImageBlob from raw file/clipboard bytes (validates magic, auto-orients EXIF,
// transcodes non-PNG/JPEG formats like WebP/BMP/GIF to PNG for portable interchange).
std::shared_ptr<const CanvasImageBlob> createImageBlobFromBytes(const QByteArray& rawBytes,
                                                                QString* outError = nullptr);

// Builds an immutable CanvasImageBlob from an in-memory QImage (PNG encoded).
std::shared_ptr<const CanvasImageBlob> createImageBlobFromQImage(const QImage& image,
                                                                 QString* outError = nullptr);

// Decodes a CanvasImageBlob into byte-ordered premultiplied RGBA8 for Vulkan/QPainter (cached by sha256Hex).
// Thread-safe; safe to invoke from background worker threads.
QImage decodeImageBlobPremultiplied(const std::shared_ptr<const CanvasImageBlob>& blob,
                                    int maxDimensionPx = 4096);

// Decodes a CanvasImageBlob into a standard ARGB32_Premultiplied QImage for QPainter/PDF/SVG rendering.
// When maxDimensionPx > 0, caches a display-sized preview bounded by maxDimensionPx on the longest edge.
QImage decodeImageBlobForPainter(const std::shared_ptr<const CanvasImageBlob>& blob,
                                 int maxDimensionPx = 0);

// Registers/flushes/unregisters platform-native clipboard MIME <-> UTI converters (macOS NSPasteboard).
void ensureNativeClipboardConvertersRegistered();
bool publishClipboardMimeData(QMimeData* mime, const QByteArray& verifyToken = {});
void flushNativeClipboardPromises();
void shutdownNativeClipboardConverters();

// Computes a cached SHA-256 digest over all immutable CanvasImageBlob persisted fields.
std::string computeBlobMetadataDigest(const CanvasImageBlob& blob);

// Attaches/extracts the exact source render rectangle hint (including margins) on embedded CDXML.
std::string attachRenderRectHint(const std::string& cdxmlUtf8, const Rect2D& renderRectPt);
std::optional<Rect2D> extractRenderRectHint(const std::string& cdxmlUtf8);

// Computes FNV-1a 64-bit hash and lowercase SHA-256 hex digest for arbitrary bytes.
uint64_t fnv1a64(const uint8_t* data, size_t len);
std::string sha256Hex(const uint8_t* data, size_t len);

// Application-owned lossless clipboard snapshot service for instant cross-window copy/paste
// even after the originating document window has been closed.
struct AppClipboardSnapshot {
    QString token;
    ChemGraph graph;
    StyleSheet style;
    PageGrid pages;
    std::string cdxmlUtf8;
};

QString storeAppClipboardSnapshot(const ChemGraph& sub,
                                  const StyleSheet& style,
                                  const PageGrid& pages,
                                  const std::string& cdxmlUtf8);
std::optional<AppClipboardSnapshot> loadAppClipboardSnapshot(const QString& token);
void clearAppClipboardSnapshot();

} // namespace ClipboardCodec

} // namespace xdc
