// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "VulkanMol3DTypes.hpp"
#include "../gpu/VulkanDeviceSelector.hpp"

#include <QEvent>
#include <QKeyEvent>
#include <QList>
#include <QMouseEvent>
#include <QUrl>
#include <QVulkanInstance>
#include <QVulkanWindow>
#include <QWheelEvent>
#include <QWidget>
#include <functional>

namespace xdc::gpu3d {

using Mol3DFrameBuildCallback = std::function<void(QSize physicalViewportPx,
                                                   float devicePixelRatio,
                                                   Mol3DRenderBatch& outBatch)>;

class VulkanMol3DRenderer;

// Live interactive Vulkan 1.2 3D Molecular & Orbital Viewport (used for both the Main 3D Modeling Canvas
// and the Dual-Viewport Active Fragment & Link-Point Preview Canvas).
class VulkanMol3DWindow : public QVulkanWindow {
    Q_OBJECT
public:
    explicit VulkanMol3DWindow(QVulkanInstance* vkInst = nullptr,
                               GpuPowerPreference pref = GpuPowerPreference::AutoAdaptive);
    ~VulkanMol3DWindow() override = default;

    void attachAndSelectDevice(QVulkanInstance* vkInst);
    QVulkanWindowRenderer* createRenderer() override;

    void setFrameBuildCallback(Mol3DFrameBuildCallback cb) { frameBuildCb_ = std::move(cb); }
    const GpuTelemetry& telemetry() const { return telemetry_; }
    uint64_t completedFrameCount() const { return completedFrameCount_; }

signals:
    void viewportMousePressed(QPointF logicalPos, Qt::MouseButton button, Qt::KeyboardModifiers mods);
    void viewportMouseMoved(QPointF logicalPos, Qt::MouseButtons buttons, Qt::KeyboardModifiers mods);
    void viewportMouseReleased(QPointF logicalPos, Qt::MouseButton button, Qt::KeyboardModifiers mods);
    void viewportMouseDoubleClicked(QPointF logicalPos, Qt::MouseButton button, Qt::KeyboardModifiers mods);
    void viewportWheelScrolled(QPointF logicalPos, QPoint pixelDelta, QPoint angleDelta, Qt::KeyboardModifiers mods);
    void viewportPinchZoomed(QPointF logicalPos, float scaleDelta);
    void viewportTwoFingerRotated(QPointF logicalPos, float angleDegDelta);
    void viewportContextMenuRequested(QPointF logicalPos, QPoint globalPos);
    void viewportKeyPressed(int key, QString text, Qt::KeyboardModifiers mods);
    void viewportKeyReleased(int key, Qt::KeyboardModifiers mods);
    void viewportFocusLost();
    void viewportUrlsDropped(const QList<QUrl>& urls);
    void telemetryUpdated(const xdc::GpuTelemetry& info);

protected:
    bool event(QEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void mouseDoubleClickEvent(QMouseEvent* e) override;
    void wheelEvent(QWheelEvent* e) override;
    void keyPressEvent(QKeyEvent* e) override;
    void keyReleaseEvent(QKeyEvent* e) override;

private:
    friend class VulkanMol3DRenderer;

    GpuPowerPreference powerPref_ = GpuPowerPreference::AutoAdaptive;
    Mol3DFrameBuildCallback frameBuildCb_;
    GpuTelemetry telemetry_{};
    uint64_t completedFrameCount_ = 0;
    QPointF rightPressPos_{};
    bool rightDragged_ = false;
    bool macCtrlRightLatched_ = false;
    bool macFramePosted_ = false;
};

// Software fallback QWidget viewport mirroring VulkanMol3DWindow's exact signals when `--software-canvas` is used
class SoftwareMol3DWidget : public QWidget {
    Q_OBJECT
public:
    explicit SoftwareMol3DWidget(Mol3DFrameBuildCallback cb, QWidget* parent = nullptr);

signals:
    void viewportMousePressed(QPointF logicalPos, Qt::MouseButton button, Qt::KeyboardModifiers mods);
    void viewportMouseMoved(QPointF logicalPos, Qt::MouseButtons buttons, Qt::KeyboardModifiers mods);
    void viewportMouseReleased(QPointF logicalPos, Qt::MouseButton button, Qt::KeyboardModifiers mods);
    void viewportMouseDoubleClicked(QPointF logicalPos, Qt::MouseButton button, Qt::KeyboardModifiers mods);
    void viewportWheelScrolled(QPointF logicalPos, QPoint pixelDelta, QPoint angleDelta, Qt::KeyboardModifiers mods);
    void viewportContextMenuRequested(QPointF logicalPos, QPoint globalPos);
    void viewportKeyPressed(int key, QString text, Qt::KeyboardModifiers mods);
    void viewportKeyReleased(int key, Qt::KeyboardModifiers mods);
    void viewportUrlsDropped(const QList<QUrl>& urls);

protected:
    void paintEvent(QPaintEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void mouseDoubleClickEvent(QMouseEvent* e) override;
    void wheelEvent(QWheelEvent* e) override;
    void keyPressEvent(QKeyEvent* e) override;
    void keyReleaseEvent(QKeyEvent* e) override;
    void dragEnterEvent(QDragEnterEvent* e) override;
    void dropEvent(QDropEvent* e) override;

private:
    Mol3DFrameBuildCallback frameBuildCb_;
    QPointF rightPressPos_{};
    bool rightDragged_ = false;
};

} // namespace xdc::gpu3d
