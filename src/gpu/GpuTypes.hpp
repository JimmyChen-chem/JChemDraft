// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "../core/ChemTypes.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace xdc {

struct CanvasImageBlob;

struct GpuImageDrawItem {
    uint32_t id = 0;
    Rect2D rect{};
    float rotationRad = 0.0f;
    float opacity = 1.0f;
    int16_t zOrder = -1;
    std::shared_ptr<const CanvasImageBlob> blob;
};

struct alignas(16) ImagePushConstants {
    float minX = 0.0f;
    float minY = 0.0f;
    float maxX = 0.0f;
    float maxY = 0.0f;
    float rotationRad = 0.0f;
    float opacity = 1.0f;
    float pad0 = 0.0f;
    float pad1 = 0.0f;
};

static_assert(sizeof(ImagePushConstants) == 32, "ImagePushConstants must match 32-byte shader push_constant layout");

enum class SdfKind : uint8_t {
    Segment = 0,
    TaperedWedge = 1,
    HashedWedge = 2,
    WavySegment = 3,
    CircleRing = 4,
    RoundedBox = 5,
    TriangleFill = 6,
    SdfGlyph = 7,
    OrbitalLobe = 8, // Exact C1-smooth analytical uneven-capsule teardrop lobe (with optional 3D Shaded gradient!)
    Ellipse = 9      // Exact rotated analytical ellipse / oval / torus collar (with optional dashed rim & 3D Shaded gradient!)
};

// Exactly 64 bytes per instance (4 x vec4) for optimal cache-line & GPU fetch alignment
// across NVIDIA, AMD, Intel Arc, and Apple Silicon GPUs.
struct alignas(16) SdfInstance {
    float p0x = 0.0f, p0y = 0.0f, p1x = 0.0f, p1y = 0.0f;
    float aux0 = 0.0f, aux1 = 0.0f, aux2 = 0.0f, aux3 = 0.0f;
    float r = 0.0f, g = 0.0f, b = 0.0f, a = 1.0f;
    float kind = 0.0f, extra0 = 0.0f, extra1 = 0.0f, extra2 = 0.0f;

    static SdfInstance makeSegment(Vec2 a, Vec2 b, float halfWidthPt, ColorRGBA col,
                                   bool buttCap = false, float dashPeriodPt = 0.0f, float dashDuty = 0.28f) {
        SdfInstance inst;
        inst.p0x = a.x; inst.p0y = a.y; inst.p1x = b.x; inst.p1y = b.y;
        inst.aux0 = halfWidthPt;
        inst.aux1 = buttCap ? 1.0f : 0.0f;
        inst.aux2 = dashPeriodPt;
        inst.aux3 = dashDuty;
        inst.r = col.r; inst.g = col.g; inst.b = col.b; inst.a = col.a;
        inst.kind = float(SdfKind::Segment);
        return inst;
    }

    static SdfInstance makeTaperedWedge(Vec2 a, Vec2 b, float halfW0, float halfW1, ColorRGBA col, float outlineHalfW = 0.0f) {
        SdfInstance inst;
        inst.p0x = a.x; inst.p0y = a.y; inst.p1x = b.x; inst.p1y = b.y;
        inst.aux0 = halfW0; inst.aux1 = halfW1; inst.aux2 = outlineHalfW;
        inst.r = col.r; inst.g = col.g; inst.b = col.b; inst.a = col.a;
        inst.kind = float(SdfKind::TaperedWedge);
        return inst;
    }

    static SdfInstance makeHashedWedge(Vec2 a, Vec2 b, float halfW0, float halfW1,
                                       float hashSpacingPt, float barHalfThickPt, ColorRGBA col) {
        SdfInstance inst;
        inst.p0x = a.x; inst.p0y = a.y; inst.p1x = b.x; inst.p1y = b.y;
        inst.aux0 = halfW0; inst.aux1 = halfW1;
        inst.aux2 = hashSpacingPt; inst.aux3 = barHalfThickPt;
        inst.r = col.r; inst.g = col.g; inst.b = col.b; inst.a = col.a;
        inst.kind = float(SdfKind::HashedWedge);
        return inst;
    }

    static SdfInstance makeWavy(Vec2 a, Vec2 b, float halfStrokePt, float ampPt, float wavelengthPt, ColorRGBA col,
                                bool taperedWedge = false, bool sawtoothZigZag = false) {
        SdfInstance inst;
        inst.p0x = a.x; inst.p0y = a.y; inst.p1x = b.x; inst.p1y = b.y;
        inst.aux0 = halfStrokePt; inst.aux1 = ampPt; inst.aux2 = wavelengthPt;
        inst.aux3 = taperedWedge ? 1.0f : 0.0f;
        inst.r = col.r; inst.g = col.g; inst.b = col.b; inst.a = col.a;
        inst.kind = float(SdfKind::WavySegment);
        inst.extra0 = sawtoothZigZag ? 1.0f : 0.0f;
        return inst;
    }

    static SdfInstance makeCircle(Vec2 center, float radiusPt, float strokeHalfWidthPt, ColorRGBA col,
                                  bool shaded3D = false) {
        SdfInstance inst;
        inst.p0x = center.x; inst.p0y = center.y;
        inst.p1x = center.x; inst.p1y = center.y;
        inst.aux0 = radiusPt; inst.aux1 = strokeHalfWidthPt;
        inst.r = col.r; inst.g = col.g; inst.b = col.b; inst.a = col.a;
        inst.kind = float(SdfKind::CircleRing);
        inst.extra0 = shaded3D ? 1.0f : 0.0f;
        return inst;
    }

    static SdfInstance makeRoundedBox(Vec2 minPt, Vec2 maxPt, float cornerRadiusPt,
                                      float strokeHalfWidthPt, float dashPeriodPt, ColorRGBA col,
                                      bool shaded3D = false) {
        SdfInstance inst;
        inst.p0x = minPt.x; inst.p0y = minPt.y;
        inst.p1x = maxPt.x; inst.p1y = maxPt.y;
        inst.aux0 = cornerRadiusPt;
        inst.aux1 = strokeHalfWidthPt;
        inst.aux2 = dashPeriodPt;
        inst.r = col.r; inst.g = col.g; inst.b = col.b; inst.a = col.a;
        inst.kind = float(SdfKind::RoundedBox);
        inst.extra0 = shaded3D ? 1.0f : 0.0f;
        return inst;
    }

    static SdfInstance makeTriangle(Vec2 v0, Vec2 v1, Vec2 v2, ColorRGBA col, bool seamlessFanWedge = false) {
        SdfInstance inst;
        inst.p0x = v0.x; inst.p0y = v0.y;
        inst.p1x = v1.x; inst.p1y = v1.y;
        inst.aux0 = v2.x; inst.aux1 = v2.y;
        inst.r = col.r; inst.g = col.g; inst.b = col.b; inst.a = col.a;
        inst.kind = float(SdfKind::TriangleFill);
        inst.extra0 = seamlessFanWedge ? 1.0f : 0.0f;
        return inst;
    }

    static SdfInstance makeGlyph(Vec2 minPt, Vec2 maxPt, Vec2 uvMin, Vec2 uvMax, ColorRGBA col,
                                 float angleRad = 0.0f, Vec2 pivotPt = {0.0f, 0.0f}) {
        SdfInstance inst;
        inst.p0x = minPt.x; inst.p0y = minPt.y;
        inst.p1x = maxPt.x; inst.p1y = maxPt.y;
        inst.aux0 = uvMin.x; inst.aux1 = uvMin.y;
        inst.aux2 = uvMax.x; inst.aux3 = uvMax.y;
        inst.r = col.r; inst.g = col.g; inst.b = col.b; inst.a = col.a;
        inst.kind = float(SdfKind::SdfGlyph);
        inst.extra0 = angleRad;
        inst.extra1 = pivotPt.x;
        inst.extra2 = pivotPt.y;
        return inst;
    }

    static SdfInstance makeOrbitalLobe(Vec2 tipCenter, Vec2 bulbCenter, float rTip, float rBulb,
                                       float strokeHalfWidthPt, ColorRGBA col, bool shaded3D = false) {
        SdfInstance inst;
        inst.p0x = tipCenter.x; inst.p0y = tipCenter.y;
        inst.p1x = bulbCenter.x; inst.p1y = bulbCenter.y;
        inst.aux0 = rTip;
        inst.aux1 = rBulb;
        inst.aux2 = strokeHalfWidthPt; // <= 0 for smooth filled lobe, > 0 for smooth outline!
        inst.r = col.r; inst.g = col.g; inst.b = col.b; inst.a = col.a;
        inst.kind = float(SdfKind::OrbitalLobe);
        inst.extra0 = shaded3D ? 1.0f : 0.0f;
        return inst;
    }

    static SdfInstance makeEllipse(Vec2 center, Vec2 radii, float strokeHalfWidthPt,
                                   float dashPeriodPt, float angleRad, ColorRGBA col, bool shaded3D = false) {
        SdfInstance inst;
        inst.p0x = center.x; inst.p0y = center.y;
        inst.p1x = std::max(0.25f, radii.x); inst.p1y = std::max(0.25f, radii.y);
        inst.aux0 = strokeHalfWidthPt;
        inst.aux1 = dashPeriodPt;
        inst.aux2 = angleRad;
        inst.r = col.r; inst.g = col.g; inst.b = col.b; inst.a = col.a;
        inst.kind = float(SdfKind::Ellipse);
        inst.extra0 = shaded3D ? 1.0f : 0.0f;
        return inst;
    }
};

static_assert(sizeof(SdfInstance) == 64, "SdfInstance must remain exactly 64 bytes");

struct alignas(16) CameraUBO {
    float camTopLeftX = 0.0f;
    float camTopLeftY = 0.0f;
    float viewportW = 1280.0f;
    float viewportH = 800.0f;
    float pixelsPerPt = 2.0f;
    float ptPerPixel = 0.5f;
    float yFlip = 1.0f;
    float reserved0 = 0.0f;
};

static_assert(sizeof(CameraUBO) == 32, "CameraUBO must match std140 layout");

enum class GpuVendor : uint8_t {
    Intel = 0,
    NVIDIA = 1,
    AMD = 2,
    Apple = 3,
    Other = 4
};

enum class GpuPowerPreference : uint8_t {
    AutoAdaptive = 0,             // Uses Unified/iGPU efficiently or dGPU if primary, zero-copy when available
    PreferIntegratedLowPower = 1, // Prefer Intel/AMD iGPU / Apple unified memory
    PreferDiscreteHighPerf = 2    // Prefer dedicated NVIDIA/AMD/Intel Arc discrete card
};

enum class GpuMemoryStrategy : uint8_t {
    UnifiedZeroCopy = 0,       // HOST_VISIBLE | DEVICE_LOCAL (Intel Arc iGPU, Apple M-series, AMD APU, ReBAR)
    DiscreteBoundedStream = 1  // Bounded ring buffer with strict VRAM cap
};

struct GpuAdapterInfo {
    uint32_t deviceIndex = 0;
    uint32_t vendorId = 0;
    GpuVendor vendor = GpuVendor::Other;
    std::string deviceName;
    bool isDiscrete = false;
    bool isIntegrated = false;
    bool isCpuFallback = false;
    bool hasUnifiedDeviceHostMemory = false;
    uint64_t deviceLocalBytes = 0;
    uint64_t unifiedHeapBytes = 0;
    GpuMemoryStrategy recommendedStrategy = GpuMemoryStrategy::DiscreteBoundedStream;
};

struct GpuTelemetry {
    std::string activeBackendName = "Initializing";
    std::string adapterName = "Unknown";
    GpuMemoryStrategy memoryStrategy = GpuMemoryStrategy::UnifiedZeroCopy;
    uint64_t vramBudgetCapBytes = (sizeof(void*) == 4)
        ? (256ULL * 1024ULL * 1024ULL)
        : (2048ULL * 1024ULL * 1024ULL); // >= 2 GiB adaptive 64-bit ceiling (512 KiB initial per-frame allocation)
    uint64_t allocatedVramBytes = 0;
    uint32_t visibleInstances = 0;
    uint32_t culledInstances = 0;
};

} // namespace xdc
