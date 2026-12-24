// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "VulkanMol3DTypes.hpp"
#include <QImage>
#include <QSize>
#include <string>

namespace xdc::gpu3d {

struct OffscreenRender3DTelemetry {
    bool renderedOnVulkanGpu = false;
    bool isPhysicalHardwareGpu = false;
    std::string adapterName;
    uint32_t sphereInstances = 0;
    uint32_t cylinderInstances = 0;
    uint32_t meshTriangles = 0;
    double renderMs = 0.0;
};

// Standalone surface-free Vulkan 1.2 Offscreen 3D Renderer (`VK_FORMAT_R8G8B8A8_UNORM` + `VK_FORMAT_D32_SFLOAT`).
// Renders ray-cast spheres, cylinders/cones, and dual-pass depth-tested translucent orbital/ESP meshes directly on
// the physical GPU without requiring a native window surface (works in GUI export, CLI `--render-3d`, and CTest).
class VulkanOffscreen3D {
public:
    static QImage renderBatchToImage(const Mol3DRenderBatch& batch,
                                     QSize pixelSize,
                                     OffscreenRender3DTelemetry* outTelemetry = nullptr);

    // Pure C++20 software depth-buffered fallback rasterizer (used ONLY when `--software-canvas` is explicitly forced
    // or no Vulkan ICD exists on a headless VM).
    static QImage renderBatchSoftwareFallback(const Mol3DRenderBatch& batch,
                                              QSize pixelSize);
};

} // namespace xdc::gpu3d
