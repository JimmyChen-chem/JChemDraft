// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ClipboardCodec.hpp"

#include <QBuffer>
#include <QClipboard>
#include <QCryptographicHash>
#include <QGuiApplication>
#include <QImageReader>
#include <QMimeData>
#include <QRegularExpression>
#include <QUuid>
#include <QVariant>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <limits>
#include <list>
#include <mutex>
#include <sstream>
#include <unordered_map>
#include <zlib.h>

#if defined(Q_OS_MACOS) && QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
#include <QUtiMimeConverter>

extern "C" long xdc_mac_pasteboard_change_count(void);
extern "C" void xdc_mac_flush_clipboard_promises(long expectedChangeCount);
#endif

namespace xdc::ClipboardCodec {

namespace {

constexpr const char kPngKeyword[] = "JChemDraft-CDXML";
constexpr const char kSvgNamespace[] = "http://www.w3.org/2000/svg";
constexpr const char kSvgPayloadNamespace[] = "https://www.hajimmy.top/jchemdraft/ns/v1";
constexpr size_t kMaxCompressedCdxmlBytes = 8u * 1024u * 1024u;
constexpr size_t kMaxInflatedCdxmlBytes = 32u * 1024u * 1024u;
constexpr int kMaxImageInputBytes = 32 * 1024 * 1024;
constexpr int kMaxImageEdgePx = 8192;
constexpr size_t kMaxDecodeCacheBytes = 128u * 1024u * 1024u;

bool isWellFormedCdxml(const std::string& xmlUtf8) {
    if (xmlUtf8.empty() || xmlUtf8.size() > kMaxInflatedCdxmlBytes) return false;
    QXmlStreamReader xr(QByteArray::fromRawData(xmlUtf8.data(), qsizetype(xmlUtf8.size())));
    bool sawRoot = false;
    while (!xr.atEnd()) {
        xr.readNext();
        if (xr.hasError()) return false;
        if (xr.isStartElement() && !sawRoot) {
            if (xr.name() != u"CDXML") return false;
            sawRoot = true;
        }
    }
    return sawRoot && !xr.hasError();
}

bool isSvgMetadataElement(const QXmlStreamReader& xr) {
    return xr.name() == u"metadata" &&
           (xr.namespaceUri().isEmpty() || xr.namespaceUri() == QLatin1String(kSvgNamespace));
}

const uint8_t kPngSig[8] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};

uint32_t readBe32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

void appendBe32(QByteArray& out, uint32_t v) {
    char b[4] = {
        char((v >> 24) & 0xFFu),
        char((v >> 16) & 0xFFu),
        char((v >> 8) & 0xFFu),
        char(v & 0xFFu)
    };
    out.append(b, 4);
}

bool zlibCompress(const uint8_t* src, size_t srcLen, QByteArray& out) {
    if (srcLen == 0 || srcLen > kMaxInflatedCdxmlBytes) return false;
    uLongf destLen = compressBound(static_cast<uLong>(srcLen));
    out.resize(qsizetype(destLen));
    int rc = compress2(reinterpret_cast<Bytef*>(out.data()), &destLen,
                       reinterpret_cast<const Bytef*>(src), static_cast<uLong>(srcLen),
                       Z_DEFAULT_COMPRESSION);
    if (rc != Z_OK || destLen > kMaxCompressedCdxmlBytes) {
        out.clear();
        return false;
    }
    out.resize(qsizetype(destLen));
    return true;
}

bool zlibInflateBounded(const uint8_t* src, size_t srcLen, std::string& out) {
    if (srcLen == 0 || srcLen > kMaxCompressedCdxmlBytes) return false;
    z_stream strm{};
    if (inflateInit(&strm) != Z_OK) return false;
    strm.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(src));
    strm.avail_in = static_cast<uInt>(srcLen);

    out.clear();
    uint8_t chunk[16384];
    int ret = Z_OK;
    while (ret == Z_OK) {
        strm.next_out = chunk;
        strm.avail_out = sizeof(chunk);
        ret = inflate(&strm, Z_NO_FLUSH);
        if (ret != Z_OK && ret != Z_STREAM_END) {
            inflateEnd(&strm);
            out.clear();
            return false;
        }
        const size_t have = sizeof(chunk) - strm.avail_out;
        if (out.size() + have > kMaxInflatedCdxmlBytes) {
            inflateEnd(&strm);
            out.clear();
            return false;
        }
        out.append(reinterpret_cast<const char*>(chunk), have);
    }
    inflateEnd(&strm);
    return ret == Z_STREAM_END && !out.empty();
}

struct DecodeCacheKey {
    std::string sha256;
    int maxDim = 0;
    bool rgbaByteOrder = false;
    bool operator==(const DecodeCacheKey& o) const {
        return maxDim == o.maxDim && rgbaByteOrder == o.rgbaByteOrder && sha256 == o.sha256;
    }
};

struct DecodeCacheKeyHash {
    size_t operator()(const DecodeCacheKey& k) const noexcept {
        size_t h = std::hash<std::string>{}(k.sha256);
        h ^= std::hash<int>{}(k.maxDim) + 0x9e3779b9u + (h << 6) + (h >> 2);
        h ^= std::hash<bool>{}(k.rgbaByteOrder) + 0x9e3779b9u + (h << 6) + (h >> 2);
        return h;
    }
};

struct DecodeCacheState {
    std::mutex mtx;
    std::list<std::pair<DecodeCacheKey, QImage>> lru;
    std::unordered_map<DecodeCacheKey, std::list<std::pair<DecodeCacheKey, QImage>>::iterator, DecodeCacheKeyHash> index;
    size_t totalBytes = 0;
};

DecodeCacheState& decodeCache() {
    static DecodeCacheState s;
    return s;
}

std::mutex g_clipMtx;
std::optional<AppClipboardSnapshot> g_clipSnapshot;

#if defined(Q_OS_MACOS) && QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
struct UtiMimePair {
    const char* mime;
    const char* uti;
};

constexpr UtiMimePair kMacClipboardMappings[] = {
    {"image/png", "public.png"},
    {"image/svg+xml", "public.svg-image"},
    {"chemical/x-cdxml", "com.cambridgesoft.cdxml"},
    {"application/vnd.chemdraw+xml", "com.perkinelmer.cdxml"},
    {"application/x-revvity-cdxml", "com.revvity.cdxml"},
    {"chemical/x-cdx", "com.cambridgesoft.cdx"},
    {"application/x-chemdraw", "com.perkinelmer.chemdraw.cdx-clipboard"},
    {"application/x-revvity-cdx", "com.revvity.chemdraw.cdx-clipboard"},
    {"chemical/x-mdl-molfile", "com.mdli.molfile"},
};

class NativeChemUtiConverter final : public QUtiMimeConverter {
public:
    QString mimeForUti(const QString& uti) const override {
        for (const auto& pair : kMacClipboardMappings) {
            if (uti.compare(QLatin1String(pair.uti), Qt::CaseInsensitive) == 0) {
                return QString::fromLatin1(pair.mime);
            }
        }
        return {};
    }

    QString utiForMime(const QString& mime) const override {
        for (const auto& pair : kMacClipboardMappings) {
            if (mime.compare(QLatin1String(pair.mime), Qt::CaseInsensitive) == 0) {
                return QString::fromLatin1(pair.uti);
            }
        }
        return {};
    }

    QVariant convertToMime(const QString& mime, const QList<QByteArray>& data, const QString& uti) const override {
        if (data.isEmpty() || mimeForUti(uti).isEmpty() || utiForMime(mime).isEmpty()) return {};
        return QVariant::fromValue(data.first());
    }

    QList<QByteArray> convertFromMime(const QString& mime, const QVariant& data, const QString& uti) const override {
        if (mimeForUti(uti).isEmpty() || utiForMime(mime).isEmpty()) return {};
        if (!data.canConvert<QByteArray>()) return {};
        const QByteArray bytes = data.toByteArray();
        if (bytes.isEmpty()) return {};
        return {bytes};
    }
};

std::mutex g_macConvMtx;
std::unique_ptr<NativeChemUtiConverter> g_macConverter;
std::atomic<long> g_macLastOwnCopyChangeCount{-1L};
#endif

// Finds the index of the closing '>' of the root <svg ...> start tag, skipping comments,
// processing instructions, DOCTYPE declarations, and quoted attribute values.
int findSvgOpenTagEnd(const QByteArray& svg) {
    const int n = svg.size();
    int i = 0;
    if (n >= 3 && static_cast<uint8_t>(svg[0]) == 0xEF &&
        static_cast<uint8_t>(svg[1]) == 0xBB && static_cast<uint8_t>(svg[2]) == 0xBF) {
        i = 3;
    }
    while (i < n) {
        if (svg[i] != '<') {
            ++i;
            continue;
        }
        if (i + 3 < n && svg[i + 1] == '!' && svg[i + 2] == '-' && svg[i + 3] == '-') {
            const int end = svg.indexOf("-->", i + 4);
            if (end < 0) return -1;
            i = end + 3;
            continue;
        }
        if (i + 1 < n && svg[i + 1] == '?') {
            const int end = svg.indexOf("?>", i + 2);
            if (end < 0) return -1;
            i = end + 2;
            continue;
        }
        if (i + 1 < n && svg[i + 1] == '!') {
            // Skip <!DOCTYPE ...> including optional [...] internal subset and quotes
            int bracketDepth = 0;
            char quote = 0;
            i += 2;
            while (i < n) {
                const char c = svg[i];
                if (quote) {
                    if (c == quote) quote = 0;
                } else if (c == '"' || c == '\'') {
                    quote = c;
                } else if (c == '[') {
                    ++bracketDepth;
                } else if (c == ']' && bracketDepth > 0) {
                    --bracketDepth;
                } else if (c == '>' && bracketDepth == 0) {
                    ++i;
                    break;
                }
                ++i;
            }
            continue;
        }
        if (i + 1 < n && svg[i + 1] == '/') {
            ++i;
            continue;
        }

        // Read element tag name
        const int nameStart = i + 1;
        int nameEnd = nameStart;
        while (nameEnd < n) {
            const char c = svg[nameEnd];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '>' || c == '/') break;
            ++nameEnd;
        }
        const QByteArray tagName = svg.mid(nameStart, nameEnd - nameStart);
        const bool isSvgRoot = (tagName == "svg" || tagName.endsWith(":svg"));

        // Scan to matching '>' skipping quoted attribute values
        char quote = 0;
        int j = nameEnd;
        while (j < n) {
            const char c = svg[j];
            if (quote) {
                if (c == quote) quote = 0;
            } else if (c == '"' || c == '\'') {
                quote = c;
            } else if (c == '>') {
                if (isSvgRoot) {
                    int prev = j - 1;
                    while (prev >= nameEnd && (svg[prev] == ' ' || svg[prev] == '\t' || svg[prev] == '\r' || svg[prev] == '\n')) {
                        --prev;
                    }
                    if (prev >= nameEnd && svg[prev] == '/') return -1; // self-closing <svg/>
                    return j;
                }
                break;
            }
            ++j;
        }
        i = (j < n) ? (j + 1) : n;
    }
    return -1;
}

bool imageHasAnyTransparency(const QImage& img) {
    if (!img.hasAlphaChannel()) return false;
    QImage argb = (img.format() == QImage::Format_ARGB32) ? img : img.convertToFormat(QImage::Format_ARGB32);
    const int w = argb.width();
    const int h = argb.height();
    for (int y = 0; y < h; ++y) {
        const QRgb* row = reinterpret_cast<const QRgb*>(argb.constScanLine(y));
        for (int x = 0; x < w; ++x) {
            if (qAlpha(row[x]) < 255) return true;
        }
    }
    return false;
}

bool encodeBoundedImageBytes(QImage& image, QByteArray& outBytes, std::string& outFormat, QString* outError) {
    outBytes.clear();
    outFormat = "PNG";
    QImage cur = image;
    for (int attempt = 0; attempt < 8; ++attempt) {
        outBytes.clear();
        QBuffer outBuf(&outBytes);
        outBuf.open(QIODevice::WriteOnly);
        if (!cur.save(&outBuf, "PNG")) {
            if (outError) *outError = QStringLiteral("Failed to encode image as PNG");
            return false;
        }
        if (outBytes.size() <= kMaxImageInputBytes) {
            image = cur;
            outFormat = "PNG";
            return true;
        }
        // Before downsampling a full-resolution opaque photo (e.g. mirrored 4096x4096 JPEG whose PNG > 32 MiB),
        // preserve exact pixel dimensions via high-quality JPEG!
        if (attempt == 0 && !imageHasAnyTransparency(cur)) {
            static constexpr int kJpegQualities[] = {95, 92, 88, 85};
            for (int q : kJpegQualities) {
                QByteArray jpgBytes;
                QBuffer jBuf(&jpgBytes);
                jBuf.open(QIODevice::WriteOnly);
                if (cur.save(&jBuf, "JPEG", q) && !jpgBytes.isEmpty() && jpgBytes.size() <= kMaxImageInputBytes) {
                    image = cur;
                    outBytes = std::move(jpgBytes);
                    outFormat = "JPEG";
                    return true;
                }
            }
        }
        const int longest = std::max(cur.width(), cur.height());
        if (longest <= 256) break;
        const int nextLongest = std::max(256, int(std::floor(longest * 0.75)));
        cur = cur.scaled(nextLongest, nextLongest, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    if (outError) *outError = QStringLiteral("Encoded image exceeds 32 MiB storage limit");
    outBytes.clear();
    return false;
}

} // namespace

uint64_t fnv1a64(const uint8_t* data, size_t len) {
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < len; ++i) {
        h ^= uint64_t(data[i]);
        h *= 1099511628211ULL;
    }
    return h;
}

std::string sha256Hex(const uint8_t* data, size_t len) {
    const QByteArray digest = QCryptographicHash::hash(
        QByteArrayView(reinterpret_cast<const char*>(data), qsizetype(len)),
        QCryptographicHash::Sha256);
    return digest.toHex().toStdString();
}

QByteArray embedCdxmlInPng(const QByteArray& pngBytes, const std::string& cdxmlUtf8) {
    if (pngBytes.size() < 33 || cdxmlUtf8.empty() || cdxmlUtf8.size() > kMaxInflatedCdxmlBytes) {
        return pngBytes;
    }
    const auto* raw = reinterpret_cast<const uint8_t*>(pngBytes.constData());
    if (std::memcmp(raw, kPngSig, 8) != 0) return pngBytes;

    QByteArray compressed;
    if (!zlibCompress(reinterpret_cast<const uint8_t*>(cdxmlUtf8.data()), cdxmlUtf8.size(), compressed)) {
        return pngBytes;
    }

    // Build standard PNG iTXt chunk: keyword\0 + compFlag(1) + compMethod(0) + lang\0 + transKey\0 + zlibData
    QByteArray payload;
    payload.append(kPngKeyword, int(sizeof(kPngKeyword))); // includes trailing NUL
    payload.append(char(1)); // compression flag = compressed
    payload.append(char(0)); // compression method = zlib deflate
    payload.append(char(0)); // empty language tag
    payload.append(char(0)); // empty translated keyword
    payload.append(compressed);

    QByteArray chunk;
    chunk.reserve(12 + payload.size());
    appendBe32(chunk, uint32_t(payload.size()));
    chunk.append("iTXt", 4);
    chunk.append(payload);
    uLong crc = crc32(0L, Z_NULL, 0);
    crc = crc32(crc, reinterpret_cast<const Bytef*>(chunk.constData() + 4), static_cast<uInt>(4 + payload.size()));
    appendBe32(chunk, uint32_t(crc));

    // Locate first IDAT chunk (and strip any stale JChemDraft-CDXML chunk along the way)
    QByteArray out;
    out.reserve(pngBytes.size() + chunk.size());
    out.append(pngBytes.constData(), 8);

    size_t pos = 8;
    const size_t total = size_t(pngBytes.size());
    bool inserted = false;
    while (pos + 12 <= total) {
        const uint32_t len = readBe32(raw + pos);
        const size_t fullChunkLen = size_t(12) + size_t(len);
        if (pos + fullChunkLen > total) return pngBytes;
        const char* typePtr = reinterpret_cast<const char*>(raw + pos + 4);

        bool isStaleOwnChunk = false;
        if ((std::memcmp(typePtr, "iTXt", 4) == 0 ||
             std::memcmp(typePtr, "zTXt", 4) == 0 ||
             std::memcmp(typePtr, "tEXt", 4) == 0) &&
            len >= sizeof(kPngKeyword) &&
            std::memcmp(raw + pos + 8, kPngKeyword, sizeof(kPngKeyword)) == 0) {
            isStaleOwnChunk = true;
        }

        if (!inserted && std::memcmp(typePtr, "IDAT", 4) == 0) {
            out.append(chunk);
            inserted = true;
        }
        if (!isStaleOwnChunk) {
            out.append(pngBytes.constData() + qsizetype(pos), qsizetype(fullChunkLen));
        }
        pos += fullChunkLen;
    }
    return inserted ? out : pngBytes;
}

std::optional<std::string> extractCdxmlFromPng(const QByteArray& pngBytes) {
    if (pngBytes.size() < 33) return std::nullopt;
    const auto* raw = reinterpret_cast<const uint8_t*>(pngBytes.constData());
    if (std::memcmp(raw, kPngSig, 8) != 0) return std::nullopt;

    size_t pos = 8;
    const size_t total = size_t(pngBytes.size());
    while (pos + 12 <= total) {
        const uint32_t len = readBe32(raw + pos);
        const size_t fullChunkLen = size_t(12) + size_t(len);
        if (pos + fullChunkLen > total) return std::nullopt;

        const uint8_t* typeBytes = raw + pos + 4;
        const uint8_t* dataBytes = raw + pos + 8;
        const uint32_t storedCrc = readBe32(raw + pos + 8 + len);

        const bool isItxt = std::memcmp(typeBytes, "iTXt", 4) == 0;
        const bool isZtxt = std::memcmp(typeBytes, "zTXt", 4) == 0;
        const bool isText = std::memcmp(typeBytes, "tEXt", 4) == 0;
        if ((isItxt || isZtxt || isText) &&
            len >= sizeof(kPngKeyword) &&
            std::memcmp(dataBytes, kPngKeyword, sizeof(kPngKeyword)) == 0) {
            uLong calcCrc = crc32(0L, Z_NULL, 0);
            calcCrc = crc32(calcCrc, typeBytes, static_cast<uInt>(4 + len));
            if (uint32_t(calcCrc) == storedCrc) {
                size_t off = sizeof(kPngKeyword); // right after keyword + NUL
                if (isItxt) {
                    if (off + 2 <= len) {
                        const uint8_t compFlag = dataBytes[off++];
                        const uint8_t compMethod = dataBytes[off++];
                        const bool validFlags = (compFlag == 0 || compFlag == 1) && (compMethod == 0);
                        // Skip NUL-terminated language tag and translated keyword
                        while (off < len && dataBytes[off] != 0) ++off;
                        if (validFlags && off < len) {
                            ++off;
                            while (off < len && dataBytes[off] != 0) ++off;
                            if (off < len) {
                                ++off;
                                if (compFlag == 1) {
                                    std::string inflated;
                                    if (zlibInflateBounded(dataBytes + off, len - off, inflated) &&
                                        isWellFormedCdxml(inflated)) {
                                        return inflated;
                                    }
                                } else if (len - off <= kMaxInflatedCdxmlBytes) {
                                    std::string plain(reinterpret_cast<const char*>(dataBytes + off), len - off);
                                    if (isWellFormedCdxml(plain)) return plain;
                                }
                            }
                        }
                    }
                } else if (isZtxt) {
                    if (off + 1 <= len && dataBytes[off++] == 0) {
                        std::string inflated;
                        if (zlibInflateBounded(dataBytes + off, len - off, inflated) &&
                            isWellFormedCdxml(inflated)) {
                            return inflated;
                        }
                    }
                } else {
                    if (len - off <= kMaxInflatedCdxmlBytes) {
                        std::string plain(reinterpret_cast<const char*>(dataBytes + off), len - off);
                        if (isWellFormedCdxml(plain)) return plain;
                    }
                }
            }
            // Bad ancillary candidate with intact chunk boundaries: continue scanning later chunks.
        }
        if (std::memcmp(typeBytes, "IEND", 4) == 0) break;
        pos += fullChunkLen;
    }
    return std::nullopt;
}

QByteArray embedCdxmlInSvg(const QByteArray& svgBytes, const std::string& cdxmlUtf8) {
    if (svgBytes.isEmpty() || cdxmlUtf8.empty() || cdxmlUtf8.size() > kMaxInflatedCdxmlBytes) {
        return svgBytes;
    }
    QByteArray compressed;
    if (!zlibCompress(reinterpret_cast<const uint8_t*>(cdxmlUtf8.data()), cdxmlUtf8.size(), compressed)) {
        return svgBytes;
    }
    const QByteArray b64 = compressed.toBase64();

    // Check whether an existing JChemDraft payload already exists inside <metadata> (any prefix/quoting).
    bool hasExistingPayload = false;
    {
        QXmlStreamReader probe(svgBytes);
        int metaDepth = 0;
        while (!probe.atEnd()) {
            probe.readNext();
            if (probe.isStartElement()) {
                if (isSvgMetadataElement(probe)) {
                    ++metaDepth;
                } else if (metaDepth > 0 &&
                           probe.name() == u"payload" &&
                           probe.namespaceUri() == QLatin1String(kSvgPayloadNamespace)) {
                    hasExistingPayload = true;
                    break;
                }
            } else if (probe.isEndElement() && isSvgMetadataElement(probe) && metaDepth > 0) {
                --metaDepth;
            }
        }
    }

    if (hasExistingPayload) {
        QByteArray rewritten;
        QXmlStreamReader reader(svgBytes);
        QXmlStreamWriter writer(&rewritten);
        int metaDepth = 0;
        bool replacedOnce = false;
        while (!reader.atEnd()) {
            reader.readNext();
            if (reader.hasError()) break;
            if (reader.isStartElement()) {
                if (isSvgMetadataElement(reader)) {
                    ++metaDepth;
                    writer.writeCurrentToken(reader);
                } else if (metaDepth > 0 &&
                           reader.name() == u"payload" &&
                           reader.namespaceUri() == QLatin1String(kSvgPayloadNamespace)) {
                    reader.skipCurrentElement();
                    if (!replacedOnce) {
                        writer.writeStartElement(QStringLiteral("jchemdraft:payload"));
                        writer.writeNamespace(QString::fromLatin1(kSvgPayloadNamespace), QStringLiteral("jchemdraft"));
                        writer.writeAttribute(QStringLiteral("version"), QStringLiteral("1"));
                        writer.writeAttribute(QStringLiteral("encoding"), QStringLiteral("zlib+base64"));
                        writer.writeCharacters(QString::fromLatin1(b64));
                        writer.writeEndElement();
                        replacedOnce = true;
                    }
                } else {
                    writer.writeCurrentToken(reader);
                }
            } else if (reader.isEndElement()) {
                if (isSvgMetadataElement(reader) && metaDepth > 0) --metaDepth;
                writer.writeCurrentToken(reader);
            } else {
                writer.writeCurrentToken(reader);
            }
        }
        if (!reader.hasError() && replacedOnce && !rewritten.isEmpty()) {
            return rewritten;
        }
    }

    const int tagEnd = findSvgOpenTagEnd(svgBytes);
    if (tagEnd < 0) return svgBytes;

    QByteArray meta = "\n<metadata xmlns=\"";
    meta.append(kSvgNamespace);
    meta.append("\"><jchemdraft:payload xmlns:jchemdraft=\"");
    meta.append(kSvgPayloadNamespace);
    meta.append("\" version=\"1\" encoding=\"zlib+base64\">");
    meta.append(b64);
    meta.append("</jchemdraft:payload></metadata>");

    QByteArray out;
    out.reserve(svgBytes.size() + meta.size());
    out.append(svgBytes.constData(), tagEnd + 1);
    out.append(meta);
    out.append(svgBytes.constData() + tagEnd + 1, svgBytes.size() - (tagEnd + 1));
    return out;
}

std::optional<std::string> extractCdxmlFromSvg(const QByteArray& svgBytes) {
    if (svgBytes.isEmpty() || svgBytes.size() > int(kMaxInflatedCdxmlBytes)) return std::nullopt;

    QXmlStreamReader xml(svgBytes);
    int metadataDepth = 0;
    while (!xml.atEnd()) {
        xml.readNext();
        if (xml.isStartElement()) {
            if (isSvgMetadataElement(xml)) {
                ++metadataDepth;
            } else if (metadataDepth > 0 &&
                       xml.name() == u"payload" &&
                       xml.namespaceUri() == QLatin1String(kSvgPayloadNamespace)) {
                const auto attrs = xml.attributes();
                const QString version = attrs.value(QLatin1String("version")).toString().trimmed();
                const QString encoding = attrs.value(QLatin1String("encoding")).toString().trimmed();
                const QString b64Text = xml.readElementText(QXmlStreamReader::SkipChildElements);
                if (xml.hasError()) break;
                if (version != QStringLiteral("1") || encoding != QStringLiteral("zlib+base64")) {
                    continue;
                }
                const QByteArray comp = QByteArray::fromBase64(b64Text.toLatin1());
                if (comp.isEmpty()) continue;
                std::string inflated;
                if (zlibInflateBounded(reinterpret_cast<const uint8_t*>(comp.constData()),
                                       size_t(comp.size()), inflated) &&
                    isWellFormedCdxml(inflated)) {
                    return inflated;
                }
            }
        } else if (xml.isEndElement() && isSvgMetadataElement(xml) && metadataDepth > 0) {
            --metadataDepth;
        }
    }
    return std::nullopt;
}

std::optional<std::string> decodeMdlctBytes(const QByteArray& raw) {
    if (raw.isEmpty() || raw.size() > 8 * 1024 * 1024) return std::nullopt;
    const auto* p = reinterpret_cast<const uint8_t*>(raw.constData());
    const size_t n = size_t(raw.size());
    std::string out;
    out.reserve(n + 64);
    size_t pos = 0;
    int lineCount = 0;
    while (pos < n) {
        const uint8_t lineLen = p[pos++];
        if (pos + lineLen > n) return std::nullopt;
        if (lineLen > 0) {
            out.append(reinterpret_cast<const char*>(p + pos), lineLen);
            pos += lineLen;
        }
        out.push_back('\n');
        ++lineCount;
        if (lineCount > 200000) return std::nullopt;
    }
    if (out.find("M  END") == std::string::npos && out.find("V2000") == std::string::npos) {
        return std::nullopt;
    }
    return out;
}

static void seedDecodeCacheEntry(const std::string& sha256, const QImage& srcImg, int maxDimPx, bool rgbaByteOrder) {
    if (sha256.empty() || srcImg.isNull()) return;
    QImage scaled = srcImg;
    if (maxDimPx > 0 && (scaled.width() > maxDimPx || scaled.height() > maxDimPx)) {
        scaled = scaled.scaled(maxDimPx, maxDimPx, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    scaled = scaled.convertToFormat(rgbaByteOrder ? QImage::Format_RGBA8888_Premultiplied
                                                  : QImage::Format_ARGB32_Premultiplied);
    const size_t imgBytes = size_t(scaled.sizeInBytes());
    if (imgBytes == 0 || imgBytes > kMaxDecodeCacheBytes / 2) return;
    DecodeCacheKey key{sha256, maxDimPx, rgbaByteOrder};
    auto& c = decodeCache();
    std::lock_guard<std::mutex> lk(c.mtx);
    if (c.index.find(key) != c.index.end()) return;
    while (c.totalBytes + imgBytes > kMaxDecodeCacheBytes && !c.lru.empty()) {
        auto last = std::prev(c.lru.end());
        c.totalBytes -= std::min(c.totalBytes, size_t(last->second.sizeInBytes()));
        c.index.erase(last->first);
        c.lru.erase(last);
    }
    c.lru.emplace_front(key, scaled);
    c.index[key] = c.lru.begin();
    c.totalBytes += imgBytes;
}

std::shared_ptr<const CanvasImageBlob> createImageBlobFromBytes(const QByteArray& rawBytes, QString* outError) {
    if (rawBytes.isEmpty()) {
        if (outError) *outError = QStringLiteral("Empty image data");
        return nullptr;
    }
    if (rawBytes.size() > kMaxImageInputBytes) {
        if (outError) *outError = QStringLiteral("Image file exceeds 32 MiB limit");
        return nullptr;
    }

    QByteArray copy = rawBytes;
    QBuffer buf(&copy);
    buf.open(QIODevice::ReadOnly);
    QImageReader reader(&buf);
    reader.setAutoTransform(true);
    const QByteArray detectedFmt = reader.format().toUpper();
    const QSize declaredSize = reader.size();
    if (declaredSize.isValid() && (declaredSize.width() > kMaxImageEdgePx || declaredSize.height() > kMaxImageEdgePx)) {
        if (outError) *outError = QStringLiteral("Image dimensions exceed 8192x8192 limit");
        return nullptr;
    }
    QImage decoded = reader.read();
    if (decoded.isNull() || decoded.width() <= 0 || decoded.height() <= 0) {
        if (outError) *outError = reader.errorString().isEmpty() ? QStringLiteral("Unsupported or corrupted image") : reader.errorString();
        return nullptr;
    }
    if (decoded.width() > kMaxImageEdgePx || decoded.height() > kMaxImageEdgePx) {
        decoded = decoded.scaled(kMaxImageEdgePx, kMaxImageEdgePx, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }

    auto blob = std::make_shared<CanvasImageBlob>();
    blob->pixelWidth = uint32_t(decoded.width());
    blob->pixelHeight = uint32_t(decoded.height());

    // Keep native PNG/JPEG bytes intact when no EXIF rotation transform was required;
    // otherwise transcode (e.g., WebP/BMP/GIF or EXIF-rotated JPEG) to portable PNG.
    const bool needsTranscode =
        (detectedFmt != "PNG" && detectedFmt != "JPEG" && detectedFmt != "JPG") ||
        (reader.transformation() != QImageIOHandler::TransformationNone) ||
        (declaredSize.isValid() && declaredSize != decoded.size());

    QByteArray finalBytes;
    if (!needsTranscode) {
        finalBytes = rawBytes;
        blob->format = (detectedFmt == "PNG") ? "PNG" : "JPEG";
    } else {
        std::string encodedFormat;
        if (!encodeBoundedImageBytes(decoded, finalBytes, encodedFormat, outError)) {
            return nullptr;
        }
        blob->pixelWidth = uint32_t(decoded.width());
        blob->pixelHeight = uint32_t(decoded.height());
        blob->format = encodedFormat;
    }

    blob->encodedBytes.assign(reinterpret_cast<const uint8_t*>(finalBytes.constData()),
                              reinterpret_cast<const uint8_t*>(finalBytes.constData()) + finalBytes.size());
    blob->contentHash = fnv1a64(blob->encodedBytes.data(), blob->encodedBytes.size());
    blob->sha256Hex = sha256Hex(blob->encodedBytes.data(), blob->encodedBytes.size());
    blob->metadataDigestHex = computeBlobMetadataDigest(*blob);
    // Pre-seed a bounded painter preview from the already-decoded bitmap so Stage-1 clipboard copy and
    // software canvas rendering never re-decode a large PNG on the GUI thread.
    seedDecodeCacheEntry(blob->sha256Hex, decoded, 2048, false);
    return blob;
}

std::shared_ptr<const CanvasImageBlob> createImageBlobFromQImage(const QImage& image, QString* outError) {
    if (image.isNull() || image.width() <= 0 || image.height() <= 0) {
        if (outError) *outError = QStringLiteral("Empty image");
        return nullptr;
    }
    QImage norm = image;
    if (norm.width() > kMaxImageEdgePx || norm.height() > kMaxImageEdgePx) {
        norm = norm.scaled(kMaxImageEdgePx, kMaxImageEdgePx, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    QByteArray encodedBytes;
    std::string encodedFormat;
    if (!encodeBoundedImageBytes(norm, encodedBytes, encodedFormat, outError)) {
        return nullptr;
    }
    auto blob = std::make_shared<CanvasImageBlob>();
    blob->format = encodedFormat;
    blob->pixelWidth = uint32_t(norm.width());
    blob->pixelHeight = uint32_t(norm.height());
    blob->encodedBytes.assign(reinterpret_cast<const uint8_t*>(encodedBytes.constData()),
                              reinterpret_cast<const uint8_t*>(encodedBytes.constData()) + encodedBytes.size());
    blob->contentHash = fnv1a64(blob->encodedBytes.data(), blob->encodedBytes.size());
    blob->sha256Hex = sha256Hex(blob->encodedBytes.data(), blob->encodedBytes.size());
    blob->metadataDigestHex = computeBlobMetadataDigest(*blob);
    seedDecodeCacheEntry(blob->sha256Hex, norm, 2048, false);
    return blob;
}

static QImage decodeBlobCached(const std::shared_ptr<const CanvasImageBlob>& blob, int maxDimPx, bool rgbaByteOrder) {
    if (!blob || blob->encodedBytes.empty()) return {};
    const std::string keyDigest = !blob->sha256Hex.empty()
        ? blob->sha256Hex
        : sha256Hex(blob->encodedBytes.data(), blob->encodedBytes.size());
    DecodeCacheKey key{keyDigest, maxDimPx, rgbaByteOrder};

    QImage cachedSource;
    {
        auto& c = decodeCache();
        std::lock_guard<std::mutex> lk(c.mtx);
        auto it = c.index.find(key);
        if (it != c.index.end()) {
            c.lru.splice(c.lru.begin(), c.lru, it->second);
            return it->second->second;
        }
        // Reuse any already-cached decode for the same blob whose resolution covers the request
        // (including an already full-resolution cached decode when maxDimPx == 0 or > cached cap).
        {
            const uint32_t fullW = blob->pixelWidth;
            const uint32_t fullH = blob->pixelHeight;
            int bestSpan = std::numeric_limits<int>::max();
            for (const auto& entry : c.lru) {
                if (entry.first.sha256 != keyDigest) continue;
                const int cCap = entry.first.maxDim;
                const bool isFullNative = (cCap == 0) ||
                    (fullW > 0 && fullH > 0 &&
                     uint32_t(entry.second.width()) == fullW &&
                     uint32_t(entry.second.height()) == fullH);
                const bool covers = isFullNative || (maxDimPx > 0 && cCap >= maxDimPx);
                if (covers) {
                    const int span = std::max(entry.second.width(), entry.second.height());
                    if (span < bestSpan) {
                        bestSpan = span;
                        cachedSource = entry.second;
                    }
                }
            }
        }
    }

    QImage img;
    if (!cachedSource.isNull()) {
        img = cachedSource;
    } else {
        QByteArray raw = QByteArray::fromRawData(reinterpret_cast<const char*>(blob->encodedBytes.data()),
                                                 qsizetype(blob->encodedBytes.size()));
        QBuffer buf;
        buf.setData(raw);
        buf.open(QIODevice::ReadOnly);
        QImageReader reader(&buf);
        reader.setAutoTransform(true);
        if (maxDimPx > 0) {
            const QSize origSize = reader.size();
            if (origSize.isValid() && (origSize.width() > maxDimPx || origSize.height() > maxDimPx)) {
                QSize target = origSize.scaled(maxDimPx, maxDimPx, Qt::KeepAspectRatio);
                target.setWidth(std::max(1, target.width()));
                target.setHeight(std::max(1, target.height()));
                reader.setScaledSize(target);
            }
        }
        img = reader.read();
        if (img.isNull()) return {};
    }

    if (maxDimPx > 0 && (img.width() > maxDimPx || img.height() > maxDimPx)) {
        img = img.scaled(maxDimPx, maxDimPx, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    img = img.convertToFormat(rgbaByteOrder ? QImage::Format_RGBA8888_Premultiplied
                                            : QImage::Format_ARGB32_Premultiplied);

    const size_t imgBytes = size_t(img.sizeInBytes());
    if (imgBytes > 0 && imgBytes <= kMaxDecodeCacheBytes / 2) {
        auto& c = decodeCache();
        std::lock_guard<std::mutex> lk(c.mtx);
        if (c.index.find(key) == c.index.end()) {
            while (c.totalBytes + imgBytes > kMaxDecodeCacheBytes && !c.lru.empty()) {
                auto last = std::prev(c.lru.end());
                c.totalBytes -= std::min(c.totalBytes, size_t(last->second.sizeInBytes()));
                c.index.erase(last->first);
                c.lru.erase(last);
            }
            c.lru.emplace_front(key, img);
            c.index[key] = c.lru.begin();
            c.totalBytes += imgBytes;
        }
    }
    return img;
}

QImage decodeImageBlobPremultiplied(const std::shared_ptr<const CanvasImageBlob>& blob, int maxDimensionPx) {
    return decodeBlobCached(blob, maxDimensionPx, true);
}

QImage decodeImageBlobForPainter(const std::shared_ptr<const CanvasImageBlob>& blob, int maxDimensionPx) {
    return decodeBlobCached(blob, maxDimensionPx, false);
}

void ensureNativeClipboardConvertersRegistered() {
#if defined(Q_OS_MACOS) && QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    std::lock_guard<std::mutex> lk(g_macConvMtx);
    if (!g_macConverter) {
        g_macConverter = std::make_unique<NativeChemUtiConverter>();
    }
#endif
}

bool publishClipboardMimeData(QMimeData* mime, const QByteArray& verifyToken) {
    QClipboard* cb = QGuiApplication::clipboard();
    if (!cb || !mime) {
        delete mime;
        return false;
    }
    cb->setMimeData(mime);
    const QMimeData* cur = cb->mimeData();
    if (!cur) return false;
    if (!verifyToken.isEmpty() &&
        cur->data(QStringLiteral("application/x-jchemdraft-token")) != verifyToken) {
        return false;
    }
#if defined(Q_OS_MACOS) && QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    g_macLastOwnCopyChangeCount.store(xdc_mac_pasteboard_change_count(), std::memory_order_release);
#endif
    return true;
}

void flushNativeClipboardPromises() {
#if defined(Q_OS_MACOS) && QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    const long expectedCount = g_macLastOwnCopyChangeCount.exchange(-1L, std::memory_order_acq_rel);
    if (expectedCount >= 0) {
        xdc_mac_flush_clipboard_promises(expectedCount);
    }
#endif
}

void shutdownNativeClipboardConverters() {
#if defined(Q_OS_MACOS) && QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    flushNativeClipboardPromises();
    std::lock_guard<std::mutex> lk(g_macConvMtx);
    g_macConverter.reset();
#endif
}

std::string computeBlobMetadataDigest(const CanvasImageBlob& blob) {
    QCryptographicHash h(QCryptographicHash::Sha256);
    auto addU64 = [&](uint64_t v) {
        char buf[8];
        for (int i = 0; i < 8; ++i) buf[i] = char((v >> (i * 8)) & 0xFFu);
        h.addData(QByteArrayView(buf, 8));
    };
    auto addStr = [&](const std::string& s) {
        addU64(uint64_t(s.size()));
        if (!s.empty()) h.addData(QByteArrayView(s.data(), qsizetype(s.size())));
    };
    addStr(blob.format);
    addU64(uint64_t(blob.pixelWidth));
    addU64(uint64_t(blob.pixelHeight));
    if (!blob.sha256Hex.empty()) {
        addStr(blob.sha256Hex);
    } else if (!blob.encodedBytes.empty()) {
        addStr(sha256Hex(blob.encodedBytes.data(), blob.encodedBytes.size()));
    } else {
        addU64(0);
    }
    addU64(uint64_t(blob.preservedCdxmlNamespaces.size()));
    for (const auto& [p, u] : blob.preservedCdxmlNamespaces) {
        addStr(p);
        addStr(u);
    }
    addU64(uint64_t(blob.preservedCdxmlRawAttrs.size()));
    for (const auto& [k, v] : blob.preservedCdxmlRawAttrs) {
        addStr(k);
        addStr(v);
    }
    addU64(uint64_t(blob.preservedObjectTagsXml.size()));
    for (const auto& t : blob.preservedObjectTagsXml) {
        addStr(t);
    }
    return h.result().toHex().toStdString();
}

std::string attachRenderRectHint(const std::string& cdxmlUtf8, const Rect2D& renderRectPt) {
    if (cdxmlUtf8.empty() || !renderRectPt.isValid()) return cdxmlUtf8;
    const float w = renderRectPt.maxX - renderRectPt.minX;
    const float h = renderRectPt.maxY - renderRectPt.minY;
    if (!(w > 1e-4f) || !(h > 1e-4f) ||
        !std::isfinite(renderRectPt.minX) || !std::isfinite(renderRectPt.minY) ||
        !std::isfinite(renderRectPt.maxX) || !std::isfinite(renderRectPt.maxY)) {
        return cdxmlUtf8;
    }
    const size_t closePos = cdxmlUtf8.rfind("</CDXML>");
    if (closePos == std::string::npos) return cdxmlUtf8;

    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss << std::fixed << std::setprecision(4)
        << "<!-- jcd:renderRect "
        << renderRectPt.minX << ' ' << renderRectPt.minY << ' '
        << renderRectPt.maxX << ' ' << renderRectPt.maxY
        << " -->\n";
    std::string out;
    out.reserve(cdxmlUtf8.size() + 96);
    out.append(cdxmlUtf8, 0, closePos);
    out.append(oss.str());
    out.append(cdxmlUtf8, closePos, std::string::npos);
    return out;
}

std::optional<Rect2D> extractRenderRectHint(const std::string& cdxmlUtf8) {
    const std::string marker = "<!-- jcd:renderRect ";
    const size_t start = cdxmlUtf8.rfind(marker);
    if (start == std::string::npos) return std::nullopt;
    const size_t bodyStart = start + marker.size();
    const size_t end = cdxmlUtf8.find("-->", bodyStart);
    if (end == std::string::npos || end <= bodyStart || end - bodyStart > 160) return std::nullopt;
    std::istringstream iss(cdxmlUtf8.substr(bodyStart, end - bodyStart));
    iss.imbue(std::locale::classic());
    Rect2D r;
    if (!(iss >> r.minX >> r.minY >> r.maxX >> r.maxY)) return std::nullopt;
    if (!std::isfinite(r.minX) || !std::isfinite(r.minY) ||
        !std::isfinite(r.maxX) || !std::isfinite(r.maxY) ||
        !(r.maxX > r.minX + 1e-4f) || !(r.maxY > r.minY + 1e-4f)) {
        return std::nullopt;
    }
    return r;
}

QString storeAppClipboardSnapshot(const ChemGraph& sub,
                                  const StyleSheet& style,
                                  const PageGrid& pages,
                                  const std::string& cdxmlUtf8) {
    const QString tok = QUuid::createUuid().toString(QUuid::WithoutBraces);
    std::lock_guard<std::mutex> lk(g_clipMtx);
    g_clipSnapshot = AppClipboardSnapshot{tok, sub, style, pages, cdxmlUtf8};
    return tok;
}

std::optional<AppClipboardSnapshot> loadAppClipboardSnapshot(const QString& token) {
    if (token.isEmpty()) return std::nullopt;
    std::lock_guard<std::mutex> lk(g_clipMtx);
    if (!g_clipSnapshot || g_clipSnapshot->token != token) return std::nullopt;
    return g_clipSnapshot;
}

void clearAppClipboardSnapshot() {
    std::lock_guard<std::mutex> lk(g_clipMtx);
    g_clipSnapshot.reset();
}

} // namespace xdc::ClipboardCodec
