// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "GpuTypes.hpp"
#include "SdfGlyphAtlas.hpp"
#include "VulkanDeviceSelector.hpp"

#include <QImage>
#include <QKeyEvent>
#include <QList>
#include <QMouseEvent>
#include <QUrl>
#include <QVulkanInstance>
#include <QVulkanWindow>
#include <QWheelEvent>
#include <functional>
#include <vector>

namespace xdc {

// Callback invoked each frame on the UI/render coordinator to supply visible SDF instances, image items & camera UBO
using FrameBuildCallback = std::function<void(QSize viewportPx,
                                              float devicePixelRatio,
                                              uint64_t perFrameVramCapBytes,
                                              const SdfGlyphAtlas& atlas,
                                              CameraUBO& outUbo,
                                              std::vector<SdfInstance>& outInstances,
                                              size_t& outBgCount,
                                              size_t& outOverlayStart,
                                              std::vector<GpuImageDrawItem>& outImages,
                                              uint32_t& outCulledCount)>;

class VulkanChemRenderer;

class VulkanChemWindow : public QVulkanWindow {
    Q_OBJECT
public:
    explicit VulkanChemWindow(QVulkanInstance* vkInst = nullptr,
                              GpuPowerPreference pref = GpuPowerPreference::AutoAdaptive);
    ~VulkanChemWindow() override = default;

    void attachAndSelectDevice(QVulkanInstance* vkInst);

    QVulkanWindowRenderer* createRenderer() override;

    void setFrameBuildCallback(FrameBuildCallback cb) { frameBuildCb_ = std::move(cb); }
    void setVramBudgetCapBytes(uint64_t capBytes) {
        vramBudgetCapBytes_ = capBytes;
        hasExplicitVramCap_ = true;
        requestUpdate();
    }
    uint64_t vramBudgetCapBytes() const { return vramBudgetCapBytes_; }

    const GpuTelemetry& telemetry() const { return telemetry_; }
    SdfGlyphAtlas& glyphAtlas() { return glyphAtlas_; }
    const SdfGlyphAtlas& glyphAtlas() const { return glyphAtlas_; }
    void rebuildFontAtlas(const std::string& fontFamily);

signals:
    void canvasMousePressed(QPointF localPosPx, Qt::MouseButton button, Qt::KeyboardModifiers mods);
    void canvasMouseMoved(QPointF localPosPx, Qt::MouseButtons buttons, Qt::KeyboardModifiers mods);
    void canvasMouseReleased(QPointF localPosPx, Qt::MouseButton button, Qt::KeyboardModifiers mods);
    void canvasMouseDoubleClicked(QPointF localPosPx, Qt::MouseButton button, Qt::KeyboardModifiers mods);
    void canvasWheelScrolled(QPointF localPosPx, QPoint pixelDelta, QPoint angleDelta, Qt::KeyboardModifiers mods);
    void canvasPinchZoomed(QPointF localPosPx, float scaleDelta);
    void canvasContextMenuRequested(QPointF localPosPx, QPoint globalPosPx);
    void canvasKeyPressed(int key, QString text, Qt::KeyboardModifiers mods);
    void canvasUrlsDropped(const QList<QUrl>& urls, QPointF localPosPx);
    void canvasImageDataDropped(const QByteArray& rawBytes, const QImage& image, QPointF localPosPx);
    void telemetryUpdated(const xdc::GpuTelemetry& info);

protected:
    bool event(QEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void mouseDoubleClickEvent(QMouseEvent* e) override;
    void wheelEvent(QWheelEvent* e) override;
    void keyPressEvent(QKeyEvent* e) override;

private:
    friend class VulkanChemRenderer;

    GpuPowerPreference powerPref_ = GpuPowerPreference::AutoAdaptive;
    uint64_t vramBudgetCapBytes_ = (sizeof(void*) == 4)
        ? (256ULL * 1024ULL * 1024ULL)
        : (2048ULL * 1024ULL * 1024ULL); // >= 2 GiB adaptive 64-bit ceiling (512 KiB initial per-frame allocation)
    bool hasExplicitVramCap_ = false;
    SdfGlyphAtlas glyphAtlas_;
    bool atlasUploadDirty_ = true;
    FrameBuildCallback frameBuildCb_;
    GpuTelemetry telemetry_{};
    QPointF rightPressPosPx_{};
    bool rightDragged_ = false;
    bool macFramePosted_ = false; // macOS: one deferred frame already queued (see event())
};

} // namespace xdc
