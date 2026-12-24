// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "MainWindow.hpp"
#include "../ui3d/Mol3DColorPrefsWidget.hpp"
#include "../ui3d/Mol3DWorkbenchWindow.hpp"
#include <QTabWidget>
#include "../mol3d/Builder2DTo3D.hpp"
#include "../core/ClipboardCodec.hpp"
#include "../core/IoOpenBabel.hpp"
#include "../core/Stoichiometry.hpp"

#include <QAbstractItemView>
#include <algorithm>
#include <QAbstractSpinBox>
#include <QAction>
#include <QButtonGroup>
#include <QApplication>
#include <QPointer>
#include <QWindow>
#include <QClipboard>
#include <QCloseEvent>
#include <QColorDialog>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QImageReader>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QPainterPath>
#include <QPlainTextEdit>
#include <QPolygonF>
#include <QProcess>
#include <QRadioButton>
#include <QScreen>
#include <QScrollBar>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStatusBar>
#include <QSvgRenderer>
#include <QTableWidget>
#include <QVBoxLayout>
#include <cmath>
#include <limits>

namespace xdc {

namespace {

bool canAcceptCanvasDropMime(const QMimeData* md) {
    if (!md) return false;
    if (md->hasImage() ||
        md->hasFormat(QStringLiteral("image/png")) ||
        md->hasFormat(QStringLiteral("image/jpeg")) ||
        md->hasFormat(QStringLiteral("image/webp")) ||
        md->hasFormat(QStringLiteral("image/bmp")) ||
        md->hasFormat(QStringLiteral("image/gif"))) {
        return true;
    }
    if (md->hasUrls()) {
        for (const QUrl& u : md->urls()) {
            if (!u.isLocalFile()) continue;
            const QString ext = QFileInfo(u.toLocalFile()).suffix().toLower();
            if (ext == QLatin1String("cdxml") || ext == QLatin1String("mol") || ext == QLatin1String("sdf") ||
                ext == QLatin1String("png") || ext == QLatin1String("jpg") || ext == QLatin1String("jpeg") ||
                ext == QLatin1String("webp") || ext == QLatin1String("bmp") || ext == QLatin1String("gif") ||
                ext == QLatin1String("svg") || MainWindow::is3DOrQuantumDocumentPath(u.toLocalFile())) {
                return true;
            }
        }
    }
    return false;
}

class SoftwareFallbackCanvasWidget : public QWidget {
public:
    using PaintFn = std::function<void(QPainter&)>;
    using UrlsDropFn = std::function<void(const QList<QUrl>&, QPointF)>;
    using ImageDropFn = std::function<void(const QByteArray&, const QImage&, QPointF)>;

    SoftwareFallbackCanvasWidget(ChemCanvasController* ctrl,
                                 PaintFn paintFn,
                                 std::function<void()> beforePressFn,
                                 std::function<void(QPointF)> afterMoveFn,
                                 std::function<void(QPointF, QPoint)> contextMenuFn,
                                 UrlsDropFn urlsDropFn,
                                 ImageDropFn imageDropFn,
                                 QWidget* parent = nullptr)
        : QWidget(parent),
          ctrl_(ctrl),
          paintFn_(std::move(paintFn)),
          beforePressFn_(std::move(beforePressFn)),
          afterMoveFn_(std::move(afterMoveFn)),
          contextMenuFn_(std::move(contextMenuFn)),
          urlsDropFn_(std::move(urlsDropFn)),
          imageDropFn_(std::move(imageDropFn)) {
        setMouseTracking(true);
        setFocusPolicy(Qt::StrongFocus);
        setAttribute(Qt::WA_OpaquePaintEvent, true);
        setAcceptDrops(true);
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::TextAntialiasing, true);
        if (paintFn_) paintFn_(p);
    }

    void mousePressEvent(QMouseEvent* e) override {
        if (e->button() == Qt::RightButton) {
            rightPressPos_ = e->position();
            rightDragged_ = false;
        }
        if (beforePressFn_) beforePressFn_();
        if (ctrl_) ctrl_->onMousePressed(e->position(), e->button(), e->modifiers());
        update();
    }

    void mouseMoveEvent(QMouseEvent* e) override {
        if ((e->buttons() & Qt::RightButton) && QLineF(rightPressPos_, e->position()).length() >= 5.0) {
            rightDragged_ = true;
        }
        if (ctrl_) ctrl_->onMouseMoved(e->position(), e->buttons(), e->modifiers());
        if (afterMoveFn_) afterMoveFn_(e->position());
        update();
    }

    void mouseReleaseEvent(QMouseEvent* e) override {
        if (ctrl_) ctrl_->onMouseReleased(e->position(), e->button(), e->modifiers());
        if (e->button() == Qt::RightButton && !rightDragged_ && contextMenuFn_) {
            contextMenuFn_(e->position(), e->globalPosition().toPoint());
        }
        update();
    }

    void mouseDoubleClickEvent(QMouseEvent* e) override {
        if (ctrl_) ctrl_->onMouseDoubleClicked(e->position(), e->button(), e->modifiers());
        update();
    }

    void wheelEvent(QWheelEvent* e) override {
        if (ctrl_) ctrl_->onWheelScrolled(e->position(), e->pixelDelta(), e->angleDelta(), e->modifiers());
        e->accept();
        update();
    }

    void dragEnterEvent(QDragEnterEvent* e) override {
        if (canAcceptCanvasDropMime(e->mimeData())) {
            e->setDropAction(Qt::CopyAction);
            e->accept();
            return;
        }
        e->ignore();
    }

    void dragMoveEvent(QDragMoveEvent* e) override {
        if (canAcceptCanvasDropMime(e->mimeData())) {
            e->setDropAction(Qt::CopyAction);
            e->accept();
            return;
        }
        e->ignore();
    }

    void dropEvent(QDropEvent* e) override {
        const QMimeData* md = e->mimeData();
        if (!canAcceptCanvasDropMime(md)) { e->ignore(); return; }
        const QPointF posPx = e->position();
        if (md->hasUrls() && urlsDropFn_) {
            QList<QUrl> locals;
            for (const QUrl& u : md->urls()) {
                if (u.isLocalFile()) locals.push_back(u);
            }
            if (!locals.isEmpty()) {
                e->setDropAction(Qt::CopyAction);
                e->accept();
                urlsDropFn_(locals, posPx);
                return;
            }
        }
        if (imageDropFn_) {
            QByteArray raw;
            for (const char* m : {"image/png", "image/jpeg", "image/webp", "image/bmp", "image/gif"}) {
                if (md->hasFormat(QLatin1String(m))) {
                    raw = md->data(QLatin1String(m));
                    if (!raw.isEmpty()) break;
                }
            }
            QImage img;
            if (raw.isEmpty() && md->hasImage()) img = qvariant_cast<QImage>(md->imageData());
            if (!raw.isEmpty() || !img.isNull()) {
                e->setDropAction(Qt::CopyAction);
                e->accept();
                imageDropFn_(raw, img, posPx);
                return;
            }
        }
        e->ignore();
    }

private:
    ChemCanvasController* ctrl_ = nullptr;
    PaintFn paintFn_;
    std::function<void()> beforePressFn_;
    std::function<void(QPointF)> afterMoveFn_;
    std::function<void(QPointF, QPoint)> contextMenuFn_;
    UrlsDropFn urlsDropFn_;
    ImageDropFn imageDropFn_;
    QPointF rightPressPos_{};
    bool rightDragged_ = false;
};

// ---------------------------------------------------------------------------------------------
// Interactive overlay for the QPainter fallback canvas.
// IoChemBridge::paintSceneToPainter() only renders the *document* (it is the export renderer), so
// without this the software canvas showed no rubber-band bond, no hover/sprout preview, no lasso /
// marquee, no selection frame and no live previews -- which is exactly what happened on macOS when
// the Vulkan loader could not be found. Mirrors section 5/11/12 of SceneBatchBuilder::buildInstances.
// The painter must already be scaled to document points (1 unit = 1 pt).
// ---------------------------------------------------------------------------------------------
QColor overlayColor(uint32_t rgb, float alpha) {
    return QColor(int((rgb >> 16) & 0xFF), int((rgb >> 8) & 0xFF), int(rgb & 0xFF), int(std::clamp(alpha, 0.0f, 1.0f) * 255.0f));
}

void paintOverlayBond(QPainter& p, QPointF a, QPointF b, BondOrder order, BondStereo stereo,
                      const StyleSheet& st, const QColor& col) {
    QLineF ln(a, b);
    if (ln.length() < 1e-3) return;
    QPointF dir = (b - a) / ln.length();
    QPointF nrm(-dir.y(), dir.x());
    if (stereo == BondStereo::SolidWedge || stereo == BondStereo::HashedWedge) {
        const qreal half = st.boldWidthPt * 0.5;
        QPointF w0 = b + nrm * half, w1 = b - nrm * half;
        if (stereo == BondStereo::SolidWedge) {
            p.setPen(Qt::NoPen);
            p.setBrush(col);
            p.drawPolygon(QPolygonF({a, w0, w1}));
        } else {
            p.setPen(QPen(col, st.lineWidthPt, Qt::SolidLine, Qt::FlatCap));
            const int bars = std::max(3, int(ln.length() / std::max(0.8f, st.hashSpacingPt)));
            for (int i = 1; i <= bars; ++i) {
                qreal t = qreal(i) / qreal(bars);
                QPointF c = a + (b - a) * t;
                p.drawLine(c + nrm * half * t, c - nrm * half * t);
            }
        }
        return;
    }
    p.setPen(QPen(col, st.lineWidthPt, Qt::SolidLine, Qt::RoundCap));
    p.setBrush(Qt::NoBrush);
    p.drawLine(a, b);
    const qreal off = st.doubleBondOffsetPt();
    if (order == BondOrder::Double || order == BondOrder::Aromatic) {
        p.drawLine(a + nrm * off + dir * off * 0.6, b + nrm * off - dir * off * 0.6);
    } else if (order == BondOrder::Triple) {
        p.drawLine(a + nrm * off, b + nrm * off);
        p.drawLine(a - nrm * off, b - nrm * off);
    }
}

void paintInteractionOverlay(QPainter& p, const ChemGraph& g, const StyleSheet& st,
                             const CanvasOverlayState& ov, Vec2 camTL, const QRectF& visibleDocRect) {
    auto P = [&](Vec2 v) { return QPointF(v.x - camTL.x, v.y - camTL.y); };
    const float L = st.fixedBondLengthPt;
    const QColor selHalo = overlayColor(0x3B82F6, 0.28f);
    const QColor hot = ov.eraserHoverActive ? overlayColor(0xEF4444, 0.45f) : overlayColor(0x0EA5E9, 0.36f);
    const QColor preview = overlayColor(0x0284C7, 0.88f);

    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);

    // Selection halos
    p.setPen(Qt::NoPen);
    p.setBrush(selHalo);
    for (uint32_t aid : ov.sel.atoms) {
        if (const Atom* a = g.findAtom(aid)) p.drawEllipse(P(a->pos), L * 0.28f, L * 0.28f);
    }
    p.setPen(QPen(selHalo, st.boldWidthPt * 1.45f * 2.0f, Qt::SolidLine, Qt::RoundCap));
    for (uint32_t bid : ov.sel.bonds) {
        if (const Bond* b = g.findBond(bid)) {
            const Atom* a0 = g.findAtom(b->atomA);
            const Atom* a1 = g.findAtom(b->atomB);
            if (a0 && a1) p.drawLine(P(a0->pos), P(a1->pos));
        }
    }

    // Ring-colour tool hover preview
    if (ov.hoverRingAtoms.size() >= 3) {
        QPolygonF ring;
        for (uint32_t rid : ov.hoverRingAtoms) {
            if (const Atom* a = g.findAtom(rid)) ring << P(a->pos);
        }
        const ColorRGBA& rc = ov.hoverRingPreviewColor;
        p.setPen(Qt::NoPen);
        p.setBrush(QColor::fromRgbF(rc.r, rc.g, rc.b, rc.a));
        p.drawPolygon(ring);
    }

    // Hover hotspot + smart sprout preview (direction dot the next bond will take)
    if (ov.hoverHit.kind == HitKind::Atom) {
        if (const Atom* ha = g.findAtom(ov.hoverHit.id)) {
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(hot, 1.3f));
            p.drawEllipse(P(ha->pos), L * 0.30f, L * 0.30f);
            if (ov.showHoverSproutDot) {
                p.setPen(QPen(overlayColor(0x38BDF8, 0.22f), 0.56f));
                p.drawEllipse(P(ha->pos), L, L);
                p.setPen(Qt::NoPen);
                p.setBrush(overlayColor(0x0284C7, 0.32f));
                for (const Vec2& c : ov.hoverCandidateDotsPt) p.drawEllipse(P(c), 0.9, 0.9);
                paintOverlayBond(p, P(ha->pos), P(ov.hoverSproutPosPt), ov.rubberBondOrder, ov.rubberBondStereo,
                                 st, overlayColor(0x10B981, 0.55f));
                p.setPen(Qt::NoPen);
                p.setBrush(overlayColor(0x10B981, 0.96f));
                p.drawEllipse(P(ov.hoverSproutPosPt), 1.55, 1.55);
            }
        }
    } else if (ov.hoverHit.kind == HitKind::Bond) {
        if (const Bond* hb = g.findBond(ov.hoverHit.id)) {
            const Atom* a0 = g.findAtom(hb->atomA);
            const Atom* a1 = g.findAtom(hb->atomB);
            if (a0 && a1) {
                p.setPen(QPen(hot, st.boldWidthPt * 1.45f * 2.0f, Qt::SolidLine, Qt::RoundCap));
                p.drawLine(P(a0->pos), P(a1->pos));
            }
        }
    }

    // Embedded image selection borders, corner/edge/rotation handles & crop overlay (software fallback parity)
    for (const auto& im : g.images()) {
        if (!im.isVisuallyDrawable()) continue;
        const bool isCroppingThis = ov.imageCropActive && ov.cropImageId == im.id;
        const bool isSel = ov.sel.images.count(im.id) > 0;
        const bool isHov = (ov.hoverHit.kind == HitKind::ImageBody ||
                            ov.hoverHit.kind == HitKind::ImageCorner ||
                            ov.hoverHit.kind == HitKind::ImageEdge ||
                            ov.hoverHit.kind == HitKind::ImageRotateHandle) &&
                           ov.hoverHit.id == im.id;
        if (!isCroppingThis && !isSel && !isHov) continue;

        Vec2 corners[4]{}, edges[4]{}, rotHandle{};
        computeImageHandlesWorld(im, ov.imageRotateHandleStemPt, corners, edges, rotHandle);
        if (isCroppingThis) {
            const float u0 = std::clamp(std::min(ov.cropUvRect.minX, ov.cropUvRect.maxX), 0.0f, 1.0f);
            const float u1 = std::clamp(std::max(ov.cropUvRect.minX, ov.cropUvRect.maxX), 0.0f, 1.0f);
            const float v0 = std::clamp(std::min(ov.cropUvRect.minY, ov.cropUvRect.maxY), 0.0f, 1.0f);
            const float v1 = std::clamp(std::max(ov.cropUvRect.minY, ov.cropUvRect.maxY), 0.0f, 1.0f);
            const Vec2 ctr = im.rect.center();
            const float rad = im.rotationDeg * (kPi / 180.0f);
            const float cs = std::cos(rad), sn = std::sin(rad);
            auto toWorld = [&](float u, float v) -> QPointF {
                const Vec2 lp{im.rect.minX + im.rect.width() * u, im.rect.minY + im.rect.height() * v};
                if (std::abs(im.rotationDeg) < 1e-3f) return P(lp);
                const Vec2 d = lp - ctr;
                return P({ctr.x + d.x * cs - d.y * sn, ctr.y + d.x * sn + d.y * cs});
            };
            auto drawMaskBand = [&](float bu0, float bv0, float bu1, float bv1) {
                if ((bu1 - bu0) <= 1e-4f || (bv1 - bv0) <= 1e-4f) return;
                QPolygonF q;
                q << toWorld(bu0, bv0) << toWorld(bu1, bv0) << toWorld(bu1, bv1) << toWorld(bu0, bv1);
                p.setPen(Qt::NoPen);
                p.setBrush(overlayColor(0x0F172A, 0.48f));
                p.drawPolygon(q);
            };
            drawMaskBand(0.0f, 0.0f, 1.0f, v0);
            drawMaskBand(0.0f, v1, 1.0f, 1.0f);
            drawMaskBand(0.0f, v0, u0, v1);
            drawMaskBand(u1, v0, 1.0f, v1);

            Vec2 cc[4]{}, ce[4]{};
            computeImageCropHandlesWorld(im, ov.cropUvRect, cc, ce);
            QPolygonF cropPoly;
            for (int ci = 0; ci < 4; ++ci) cropPoly << P(cc[ci]);
            p.setPen(QPen(overlayColor(0xFFFFFF, 0.96f), 0.85, Qt::SolidLine));
            p.setBrush(Qt::NoBrush);
            p.drawPolygon(cropPoly);
            p.setPen(QPen(overlayColor(0x0F172A, 0.88f), 0.55, Qt::DashLine));
            p.drawPolygon(cropPoly);
            for (int ci = 0; ci < 4; ++ci) {
                const bool hotC = (ov.hoverCropHandle == ci);
                const qreal r = hotC ? 2.5 : 2.0;
                p.setPen(QPen(hotC ? overlayColor(0xF59E0B, 0.98f) : overlayColor(0xFFFFFF, 0.96f), 0.75));
                p.setBrush(hotC ? overlayColor(0xF59E0B, 0.95f) : overlayColor(0x0F172A, 0.95f));
                p.drawRect(QRectF(P(cc[ci]) - QPointF(r, r), QSizeF(r * 2.0, r * 2.0)));
            }
            for (int ei = 0; ei < 4; ++ei) {
                const bool hotE = (ov.hoverCropHandle == 4 + ei);
                const qreal r = hotE ? 2.2 : 1.75;
                p.setPen(QPen(hotE ? overlayColor(0xF59E0B, 0.98f) : overlayColor(0xFFFFFF, 0.96f), 0.7));
                p.setBrush(hotE ? overlayColor(0xF59E0B, 0.95f) : overlayColor(0x0F172A, 0.95f));
                p.drawRect(QRectF(P(ce[ei]) - QPointF(r, r), QSizeF(r * 2.0, r * 2.0)));
            }
            continue;
        }

        const QColor ec = (ov.eraserHoverActive && isHov)
            ? overlayColor(0xEF4444, 0.90f)
            : (isSel ? overlayColor(0x2563EB, 0.85f) : overlayColor(0x3B82F6, 0.55f));
        p.setPen(QPen(ec, 0.8, Qt::DashLine));
        p.setBrush(Qt::NoBrush);
        QPolygonF quad;
        for (int ci = 0; ci < 4; ++ci) quad << P(corners[ci]);
        p.drawPolygon(quad);
        if (ov.singleSelectedImageId() == im.id && !ov.hasSelectionFrame) {
            for (int ci = 0; ci < 4; ++ci) {
                const bool hotC = (ov.hoverHit.kind == HitKind::ImageCorner &&
                                   ov.hoverHit.id == im.id && ov.hoverHit.subIndex == ci);
                const qreal r = hotC ? 2.4 : 1.9;
                p.setPen(QPen(hotC ? overlayColor(0xF59E0B, 0.98f) : overlayColor(0x2563EB, 0.96f), 0.7));
                p.setBrush(Qt::white);
                p.drawRect(QRectF(P(corners[ci]) - QPointF(r, r), QSizeF(r * 2.0, r * 2.0)));
            }
            for (int ei = 0; ei < 4; ++ei) {
                const bool hotE = (ov.hoverHit.kind == HitKind::ImageEdge &&
                                   ov.hoverHit.id == im.id && ov.hoverHit.subIndex == ei);
                const qreal r = hotE ? 2.0 : 1.55;
                p.setPen(QPen(hotE ? overlayColor(0xF59E0B, 0.98f) : overlayColor(0x0284C7, 0.95f), 0.65));
                p.setBrush(Qt::white);
                p.drawRect(QRectF(P(edges[ei]) - QPointF(r, r), QSizeF(r * 2.0, r * 2.0)));
            }
            const bool hotR = (ov.hoverHit.kind == HitKind::ImageRotateHandle && ov.hoverHit.id == im.id);
            p.setPen(QPen(overlayColor(0x2563EB, 0.75f), 0.45));
            p.drawLine(P(edges[0]), P(rotHandle));
            p.setPen(QPen(hotR ? overlayColor(0xF59E0B, 0.98f) : overlayColor(0x0284C7, 0.98f), 0.68));
            p.setBrush(Qt::white);
            const qreal rr = hotR ? 2.75 : 2.3;
            p.drawEllipse(P(rotHandle), rr, rr);
        }
    }

    // Sole-selected arrow handles (endpoints, Bezier control points, circular-arc midpoint curvature handle & barb wings)
    if (const uint32_t soleArId = ov.soleSelectedArrowId(); soleArId != 0) {
        if (const ReactionArrow* ar = g.findArrow(soleArId)) {
            if (ar->kind != ArrowKind::CircularArc) {
                p.setPen(QPen(overlayColor(0x6366F1, 0.55f), 0.45));
                p.drawLine(P(ar->p0), P(ar->p1));
                p.drawLine(P(ar->p3), P(ar->p2));
                p.setPen(Qt::NoPen);
                p.setBrush(overlayColor(0xF59E0B, 0.95f));
                p.drawEllipse(P(ar->p1), 1.7, 1.7);
                p.drawEllipse(P(ar->p2), 1.7, 1.7);
            } else if (ar->arcAngleRad > 0.05f && distance(ar->p0, ar->p3) > 1e-2f) {
                const Vec2 arcMid = ChemGraph::arrowAnchorMidpoint(*ar);
                const bool hotMid = (ov.hoverHit.kind == HitKind::ArrowControlPoint &&
                                     ov.hoverHit.id == soleArId && ov.hoverHit.subIndex == 4);
                const qreal rMid = hotMid ? 2.4 : 1.95;
                p.setPen(QPen(hotMid ? overlayColor(0xD97706, 1.0f) : overlayColor(0xF59E0B, 0.95f), 0.72));
                p.setBrush(Qt::white);
                p.drawEllipse(P(arcMid), rMid, rMid);
            }
            p.setPen(Qt::NoPen);
            p.setBrush(overlayColor(0x2563EB, 0.95f));
            p.drawEllipse(P(ar->p0), 1.8, 1.8);
            p.drawEllipse(P(ar->p3), 1.8, 1.8);

            Vec2 bPts[4]{}, bV0[4]{}, bTips[4]{};
            bool bVal[4]{};
            computeArrowHeadBarbHandles(*ar, st.lineWidthPt, bPts, bV0, bTips, bVal);
            for (int k = 0; k < 4; ++k) {
                if (!bVal[k]) continue;
                const bool hotBarb = (ov.hoverHit.kind == HitKind::ArrowHeadSizeHandle &&
                                      ov.hoverHit.id == soleArId && ov.hoverHit.subIndex == k);
                const qreal rb = hotBarb ? 2.2 : 1.55;
                p.setPen(QPen(overlayColor(0x059669, 0.98f), 0.65));
                p.setBrush(Qt::white);
                p.drawEllipse(P(bPts[k]), rb, rb);
            }
        }
    }

    // Sole-selected text caption reflow box + 8 corner/edge handles + top rotation knob
    if (const uint32_t soleCapId = ov.soleSelectedCaptionId(); soleCapId != 0 && !ov.hasSelectionFrame) {
        if (const TextCaption* tc = g.findCaption(soleCapId)) {
            Vec2 corners[4]{}, edges[4]{}, rotHandle{};
            computeCaptionHandlesWorld(*tc, ov.imageRotateHandleStemPt, corners, edges, rotHandle,
                                       st.fontFamily, ov.autoFormulaSubscript);
            QPolygonF quad;
            for (int ci = 0; ci < 4; ++ci) quad << P(corners[ci]);
            p.setPen(QPen(overlayColor(0x2563EB, 0.85f), 0.75, Qt::DashLine));
            p.setBrush(Qt::NoBrush);
            p.drawPolygon(quad);
            for (int ci = 0; ci < 4; ++ci) {
                const bool hotC = (ov.hoverHit.kind == HitKind::CaptionCorner &&
                                   ov.hoverHit.id == soleCapId && ov.hoverHit.subIndex == ci);
                const qreal r = hotC ? 2.3 : 1.85;
                p.setPen(QPen(hotC ? overlayColor(0xF59E0B, 0.98f) : overlayColor(0x2563EB, 0.96f), 0.68));
                p.setBrush(Qt::white);
                p.drawRect(QRectF(P(corners[ci]) - QPointF(r, r), QSizeF(r * 2.0, r * 2.0)));
            }
            for (int ei = 0; ei < 4; ++ei) {
                const bool hotE = (ov.hoverHit.kind == HitKind::CaptionEdge &&
                                   ov.hoverHit.id == soleCapId && ov.hoverHit.subIndex == ei);
                const qreal r = hotE ? 2.0 : 1.55;
                p.setPen(QPen(hotE ? overlayColor(0xF59E0B, 0.98f) : overlayColor(0x0284C7, 0.95f), 0.62));
                p.setBrush(Qt::white);
                p.drawRect(QRectF(P(edges[ei]) - QPointF(r, r), QSizeF(r * 2.0, r * 2.0)));
            }
            const bool hotR = (ov.hoverHit.kind == HitKind::CaptionRotateHandle && ov.hoverHit.id == soleCapId);
            p.setPen(QPen(overlayColor(0x2563EB, 0.75f), 0.45));
            p.drawLine(P(edges[0]), P(rotHandle));
            p.setPen(QPen(hotR ? overlayColor(0xF59E0B, 0.98f) : overlayColor(0x0284C7, 0.98f), 0.65));
            p.setBrush(Qt::white);
            const qreal rr = hotR ? 2.75 : 2.3;
            p.drawEllipse(P(rotHandle), rr, rr);
        }
    }

    // Element-aware symbol hover target highlight (e.g., 'I' inside 'HI3')
    if (ov.hoverElementTargetActive && ov.hoverElementTargetRectPt.isValid()) {
        const Rect2D er = ov.hoverElementTargetRectPt.expanded(1.2f);
        QRectF qr(P({er.minX, er.minY}), P({er.maxX, er.maxY}));
        p.setPen(QPen(overlayColor(0x0284C7, 0.88f), 0.65));
        p.setBrush(overlayColor(0x0EA5E9, 0.16f));
        p.drawRoundedRect(qr, 1.4, 1.4);
    }

    // Selection frame, corner handles, rotation handle and pivot
    if (ov.hasSelectionFrame) {
        const Rect2D& sf = ov.selectionFrameRectPt;
        const QColor frameCol = overlayColor(0x2563EB, 0.72f);
        QPen dash(frameCol, 0.7f, Qt::DashLine);
        p.setPen(dash);
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(QRectF(P({sf.minX, sf.minY}), P({sf.maxX, sf.maxY})), 2.0, 2.0);
        p.setPen(QPen(overlayColor(0x2563EB, 0.95f), 0.5f));
        p.setBrush(Qt::white);
        const Vec2 corners[4] = {{sf.minX, sf.minY}, {sf.maxX, sf.minY}, {sf.maxX, sf.maxY}, {sf.minX, sf.maxY}};
        for (Vec2 c : corners) p.drawRect(QRectF(P(c) - QPointF(1.8, 1.8), QSizeF(3.6, 3.6)));
        if (ov.selectionIsRotatable()) {
            Vec2 topMid{(sf.minX + sf.maxX) * 0.5f, sf.minY};
            p.setPen(QPen(frameCol, 0.35f));
            p.drawLine(P(topMid), P(ov.rotationHandlePt));
            p.setPen(QPen(overlayColor(0x0284C7, 0.98f), 0.58f));
            p.setBrush(Qt::white);
            p.drawEllipse(P(ov.rotationHandlePt), 2.3, 2.3);
            if (!ov.sel.atoms.empty()) {
                QColor piv = ov.customRotationPivotSet ? overlayColor(0xD97706, 0.95f) : overlayColor(0x0284C7, 0.88f);
                QPointF pv = P(ov.rotationPivotPt);
                p.setPen(QPen(piv, 0.42f));
                p.setBrush(Qt::NoBrush);
                p.drawEllipse(pv, 2.2, 2.2);
                p.drawLine(pv - QPointF(3.1, 0), pv + QPointF(3.1, 0));
                p.drawLine(pv - QPointF(0, 3.1), pv + QPointF(0, 3.1));
            }
        }
    }

    // Live 3-atom bond-angle arc
    if (ov.hasAngleOverlay) {
        Vec2 vA = (ov.angleArmAPt - ov.angleVertexPt).normalized();
        Vec2 vC = (ov.angleArmCPt - ov.angleVertexPt).normalized();
        float a0 = std::atan2(vA.y, vA.x), a1 = std::atan2(vC.y, vC.x), diff = a1 - a0;
        while (diff > kPi) diff -= 2.0f * kPi;
        while (diff < -kPi) diff += 2.0f * kPi;
        const float r = std::max(7.0f, L * 0.52f);
        QPainterPath arc;
        for (int s = 0; s <= 16; ++s) {
            float ang = a0 + diff * (float(s) / 16.0f);
            QPointF q = P(ov.angleVertexPt + Vec2{std::cos(ang), std::sin(ang)} * r);
            if (s == 0) arc.moveTo(q); else arc.lineTo(q);
        }
        p.setPen(QPen(overlayColor(0x059669, 0.90f), 0.38f));
        p.setBrush(Qt::NoBrush);
        p.drawPath(arc);
        float mid = a0 + diff * 0.5f;
        QPointF badge = P(ov.angleVertexPt + Vec2{std::cos(mid), std::sin(mid)} * (r + 8.5f));
        QRectF br(badge - QPointF(13.5, 5.2), QSizeF(27.0, 10.4));
        p.setBrush(overlayColor(0xECFDF5, 0.95f));
        p.drawRoundedRect(br, 2.5, 2.5);
        QFont f(QString::fromStdString(st.fontFamily));
        f.setPointSizeF(7.2);
        p.setFont(f);
        p.setPen(overlayColor(0x065F46, 1.0f));
        p.drawText(br, Qt::AlignCenter, QString::number(double(ov.angleDeg), 'f', 1) + QChar(0x00B0));
    }

    // Live previews
    if (ov.hasRubberBandLine) {
        paintOverlayBond(p, P(ov.rubberStartPt), P(ov.rubberEndPt), ov.rubberBondOrder, ov.rubberBondStereo, st, preview);
        p.setPen(Qt::NoPen);
        p.setBrush(preview);
        p.drawEllipse(P(ov.rubberEndPt), 1.4, 1.4);
    }
    if (ov.hasPreviewChain && ov.previewChainPts.size() >= 2) {
        p.setPen(QPen(preview, st.lineWidthPt, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        QPolygonF poly;
        for (const Vec2& v : ov.previewChainPts) poly << P(v);
        p.drawPolyline(poly);
        p.setPen(Qt::NoPen);
        p.setBrush(preview);
        for (int i = 1; i < poly.size(); ++i) p.drawEllipse(poly[i], 1.25, 1.25);
        QPointF tip = P(ov.previewChainPts.back() + Vec2{10.0f, -8.0f});
        QRectF br(tip - QPointF(9.5, 5.5), QSizeF(19.0, 11.0));
        p.setBrush(overlayColor(0x0284C7, 0.92f));
        p.drawRoundedRect(br, 3.0, 3.0);
        QFont f(QString::fromStdString(st.fontFamily));
        f.setPointSizeF(8.2);
        p.setFont(f);
        p.setPen(Qt::white);
        p.drawText(br, Qt::AlignCenter, QStringLiteral("C%1").arg(ov.previewChainPts.size()));
    }
    if (ov.hasPreviewSlash) {
        p.setPen(QPen(overlayColor(0xDC2626, 0.90f), 1.1f, Qt::DashLine));
        p.drawLine(P(ov.slashStartPt), P(ov.slashEndPt));
    }
    if (ov.hasPreviewArrow) {
        const ReactionArrow& ar = ov.previewArrow;
        QPainterPath path(P(ar.p0));
        Vec2 tangentStart = ar.p0 - ar.p3;
        Vec2 tangentEnd = ar.p3 - ar.p0;
        bool drewArc = false;
        if (ar.kind == ArrowKind::CircularArc && ar.arcAngleRad > 0.05f) {
            CircularArcGeom cg = computeChordCircularArc(ar.p0, ar.p3, ar.arcAngleRad, ar.arcFlip);
            if (cg.valid) {
                drewArc = true;
                constexpr int kSegs = 40;
                for (int s = 1; s <= kSegs; ++s) {
                    const float ang = cg.startAngleRad + cg.signedSweepRad * (float(s) / float(kSegs));
                    path.lineTo(P(cg.center + Vec2{std::cos(ang), std::sin(ang)} * cg.radius));
                }
                tangentStart = cg.startTangentOut;
                tangentEnd = cg.endTangentOut;
            }
        }
        if (!drewArc) {
            if (ar.isLinear()) {
                path.lineTo(P(ar.p3));
                tangentStart = ar.p0 - ar.p3;
                tangentEnd = ar.p3 - ar.p0;
            } else {
                path.cubicTo(P(ar.p1), P(ar.p2), P(ar.p3));
                tangentStart = ar.p0 - ar.p1;
                tangentEnd = ar.p3 - ar.p2;
            }
        }
        Qt::PenStyle penStyle = Qt::SolidLine;
        if (ar.pattern == StrokePattern::Dashed) penStyle = Qt::DashLine;
        else if (ar.pattern == StrokePattern::Dotted) penStyle = Qt::DotLine;

        auto drawPreviewTip = [&](Vec2 tipPt, Vec2 outDir, ArrowTipStyle tipStyle) {
            if (tipStyle == ArrowTipStyle::None || outDir.lengthSq() <= 1e-6f) return;
            Vec2 d = outDir.normalized();
            Vec2 n{-d.y, d.x};
            const float hl = 6.0f * ar.headScale, hw = 2.4f * ar.headScale;
            if (tipStyle == ArrowTipStyle::FishhookLeft || tipStyle == ArrowTipStyle::FishhookRight) {
                const float sgn = (tipStyle == ArrowTipStyle::FishhookLeft) ? 1.0f : -1.0f;
                p.setPen(Qt::NoPen);
                p.setBrush(preview);
                p.drawPolygon(QPolygonF({P(tipPt), P(tipPt - d * hl + n * (hw * 1.35f * sgn)), P(tipPt - d * (hl * 0.68f))}));
            } else if (tipStyle == ArrowTipStyle::Chevron) {
                p.setPen(QPen(preview, st.lineWidthPt * 1.2f, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                p.setBrush(Qt::NoBrush);
                p.drawPolyline(QPolygonF({P(tipPt - d * hl + n * hw), P(tipPt), P(tipPt - d * hl - n * hw)}));
            } else if (tipStyle == ArrowTipStyle::HollowOpen) {
                p.setPen(QPen(preview, st.lineWidthPt * 1.0f, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                p.setBrush(Qt::white);
                p.drawPolygon(QPolygonF({P(tipPt), P(tipPt - d * hl + n * hw), P(tipPt - d * hl - n * hw)}));
            } else {
                p.setPen(Qt::NoPen);
                p.setBrush(preview);
                p.drawPolygon(QPolygonF({P(tipPt), P(tipPt - d * hl + n * hw), P(tipPt - d * hl - n * hw)}));
            }
        };

        if (ar.kind == ArrowKind::Equilibrium && tangentEnd.lengthSq() > 1e-6f) {
            Vec2 d = tangentEnd.normalized();
            Vec2 n{-d.y, d.x};
            const float lw = ar.customLineWidthPt.value_or(st.lineWidthPt);
            const Vec2 off = n * (lw * 2.0f);
            p.setPen(QPen(preview, st.lineWidthPt * 1.2f, penStyle, Qt::RoundCap));
            p.setBrush(Qt::NoBrush);
            p.drawLine(P(ar.p0 + off), P(ar.p3 + off));
            p.drawLine(P(ar.p3 - off), P(ar.p0 - off));
            drawPreviewTip(ar.p3 + off, d, ArrowTipStyle::FishhookLeft);
            drawPreviewTip(ar.p0 - off, d * -1.0f, ArrowTipStyle::FishhookLeft);
        } else {
            p.setPen(QPen(preview, st.lineWidthPt * 1.2f, penStyle, Qt::RoundCap));
            p.setBrush(Qt::NoBrush);
            p.drawPath(path);
            drawPreviewTip(ar.p0, tangentStart, ar.startTip);
            drawPreviewTip(ar.p3, tangentEnd, ar.endTip);
        }
    }
    if (ov.hasPreviewCurve && ov.previewCurve.anchors.size() >= 2) {
        const auto& an = ov.previewCurve.anchors;
        QPainterPath path(P(an[0]));
        if (ov.previewCurve.smoothSpline && an.size() > 2) {
            for (size_t i = 1; i + 1 < an.size(); ++i) {
                Vec2 m = (an[i] + an[i + 1]) * 0.5f;
                path.quadTo(P(an[i]), P(m));
            }
            path.lineTo(P(an.back()));
        } else {
            for (size_t i = 1; i < an.size(); ++i) path.lineTo(P(an[i]));
        }
        p.setPen(QPen(preview, std::max(0.4f, ov.previewCurve.lineWidthPt), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        p.drawPath(path);
    }
    auto drawPreviewRect = [&](const Rect2D& r) {
        p.setPen(QPen(preview, 0.7f, Qt::DashLine));
        p.setBrush(Qt::NoBrush);
        p.drawRect(QRectF(P({r.minX, r.minY}), P({r.maxX, r.maxY})));
    };
    if (ov.hasPreviewBox) drawPreviewRect(ov.previewBox.rect);
    if (ov.hasPreviewBracket) drawPreviewRect(ov.previewBracket.rect);
    if (ov.hasPreviewTlc) drawPreviewRect(ov.previewTlc.rect);
    if (ov.hasPreviewOrbital) {
        const auto& o = ov.previewOrbital;
        Vec2 d{std::cos(o.angleRad), std::sin(o.angleRad)};
        p.setPen(QPen(preview, 0.8f, Qt::DashLine));
        p.setBrush(Qt::NoBrush);
        p.drawLine(P(o.center - d * o.lengthPt), P(o.center + d * o.lengthPt));
        p.drawEllipse(P(o.center), 1.6, 1.6);
    }
    if (ov.hasPreviewTemplate && !ov.previewTemplateGraph.atoms().empty()) {
        const QColor ghost = overlayColor(0x0284C7, 0.62f);
        for (const auto& tb : ov.previewTemplateGraph.bonds()) {
            const Atom* t0 = ov.previewTemplateGraph.findAtom(tb.atomA);
            const Atom* t1 = ov.previewTemplateGraph.findAtom(tb.atomB);
            if (t0 && t1) paintOverlayBond(p, P(t0->pos), P(t1->pos), tb.order, tb.stereo, st, ghost);
        }
    }
    if (ov.hasMarqueeBox) {
        QRectF mr(P({ov.marqueeRectPt.minX, ov.marqueeRectPt.minY}), P({ov.marqueeRectPt.maxX, ov.marqueeRectPt.maxY}));
        p.setPen(Qt::NoPen);
        p.setBrush(overlayColor(0x3B82F6, 0.08f));
        p.drawRect(mr);
        p.setPen(QPen(overlayColor(0x2563EB, 0.82f), 0.7f, Qt::DashLine));
        p.setBrush(Qt::NoBrush);
        p.drawRect(mr);
    }
    if (ov.hasLassoCurve && ov.lassoPointsPt.size() >= 2) {
        QPolygonF poly;
        for (const Vec2& v : ov.lassoPointsPt) poly << P(v);
        p.setPen(QPen(overlayColor(0x0284C7, 0.85f), 0.84f, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        p.drawPolyline(poly);
        if (poly.size() >= 3) {
            p.setPen(QPen(overlayColor(0x0284C7, 0.38f), 0.64f, Qt::DashLine));
            p.drawLine(poly.back(), poly.front());
        }
    }
    const QPen guidePen(overlayColor(0xEC4899, 0.65f), 0.56f);
    if (ov.snapGuideXActive) {
        p.setPen(guidePen);
        p.drawLine(QPointF(ov.snapGuideX - camTL.x, visibleDocRect.top() - camTL.y),
                   QPointF(ov.snapGuideX - camTL.x, visibleDocRect.bottom() - camTL.y));
    }
    if (ov.snapGuideYActive) {
        p.setPen(guidePen);
        p.drawLine(QPointF(visibleDocRect.left() - camTL.x, ov.snapGuideY - camTL.y),
                   QPointF(visibleDocRect.right() - camTL.x, ov.snapGuideY - camTL.y));
    }
    p.restore();
}

} // namespace

QVulkanInstance* MainWindow::sharedVkInstance_ = nullptr;

void MainWindow::setSharedVulkanInstance(QVulkanInstance* inst) {
    sharedVkInstance_ = inst;
}

QList<MainWindow*> MainWindow::documentWindows() {
    QList<MainWindow*> out;
    for (QWidget* w : QApplication::topLevelWidgets()) {
        if (auto* mw = qobject_cast<MainWindow*>(w)) {
            if (mw->isVisible() || mw->isMinimized()) out.push_back(mw);
        }
    }
    return out;
}

MainWindow* MainWindow::activeDocumentWindow() {
    if (auto* mw = qobject_cast<MainWindow*>(QApplication::activeWindow())) return mw;
    QList<MainWindow*> all = documentWindows();
    return all.isEmpty() ? nullptr : all.back();
}

MainWindow* MainWindow::createDocumentWindow(MainWindow* cascadeFrom) {
    auto* w = new MainWindow(sharedVkInstance_);
    w->setAttribute(Qt::WA_DeleteOnClose, true);
    if (cascadeFrom) {
        w->setScreen(cascadeFrom->screen());
        w->resize(cascadeFrom->size());
        w->initialFramePosition_ = cascadeFrom->pos() + QPoint(28, 28);
    } else if (!w->restoreGeometry(uiSettings().value("ui/windowGeometry").toByteArray())) {
        const QRect area = w->screen()->availableGeometry();
        w->resize(QSize(1500, 920).boundedTo(area.size() * 0.9));
        w->initialFramePosition_ = area.center() - w->rect().center();
    }
    if (w->initialFramePosition_) w->move(*w->initialFramePosition_);
    w->clampToScreen(w->screen());
    return w;
}

void MainWindow::clampToScreen(QScreen* target) {
    if (!target || isMaximized() || isFullScreen()) return;
    const QRect area = target->availableGeometry();
    const QMargins frame = windowHandle() ? windowHandle()->frameMargins() : QMargins();
    const QSize available = area.marginsRemoved(frame).size();
    setMinimumSize(QSize(560, 420).boundedTo(available));
    const QSize bounded = size().boundedTo(available);
    if (size() != bounded) resize(bounded);
    const QSize outer = bounded.grownBy(frame);
    const QPoint position(std::clamp(x(), area.x(), area.x() + std::max(0, area.width() - outer.width())),
                          std::clamp(y(), area.y(), area.y() + std::max(0, area.height() - outer.height())));
    // restoreGeometry knows whether its position includes the frame. An unnecessary
    // move before the native window is shown would add the title-bar offset again.
    if (pos() != position) move(position);
}

void MainWindow::showEvent(QShowEvent* event) {
    QMainWindow::showEvent(event);
    // Decorations and their actual margins are available after the native show.
    QTimer::singleShot(0, this, [this] {
        if (initialFramePosition_) {
            move(*initialFramePosition_);
            initialFramePosition_.reset();
        }
        clampToScreen(screen());
    });
}

void MainWindow::closeEvent(QCloseEvent* event) {
    commitActiveInlineEditor();
    const bool skipPrompt = qEnvironmentVariableIntValue("JCHEMDRAFT_SKIP_CLOSE_PROMPT") != 0 ||
                            QCoreApplication::arguments().contains(QStringLiteral("--screenshot"));
    if (!skipPrompt && hasUnsavedChanges()) {
        const bool hasImages = controller_ && !controller_->graph().images().empty();
        const QString msg = hasImages
            ? i18n::tr(language_, "当前文档有未保存的更改（包含嵌入图片，需保存为 .cdxml 以保留图片）。关闭前是否保存？")
            : i18n::tr(language_, "当前文档有未保存的更改。关闭前是否保存？");
        const auto choice = QMessageBox::question(
            this,
            i18n::tr(language_, "保存更改"),
            msg,
            QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
            QMessageBox::Save);
        if (choice == QMessageBox::Save) {
            onSaveCdxmlDocument();
            if (documentDigest() != savedDigest_ || (controller_ && controller_->hasSaveablePendingSpline())) {
                // Save cancelled, failed, or exported as lossy .mol/.sdf: keep open without destroying pending edits.
                event->ignore();
                return;
            }
        } else if (choice != QMessageBox::Discard) {
            // Cancel, Escape, or dismissing the prompt keeps the document open with pending spline/crop intact!
            event->ignore();
            return;
        }
    }
    if (controller_) {
        controller_->commitPendingSplineCurve();
        controller_->cancelImageCrop();
    }
    QMainWindow::closeEvent(event);
    if (event->isAccepted() && documentWindows().size() == 1)
        uiSettings().setValue("ui/windowGeometry", saveGeometry());
}

void MainWindow::resizeEvent(QResizeEvent* event) {
    QMainWindow::resizeEvent(event);
    updateRightDrawer();
}

void MainWindow::updateRightDrawer() {
    if (!rightDrawer_) return;
    const bool visible = drawerPreference_.value_or(width() >= 1100);
    if (rightDrawer_->isHidden() == !visible && !drawerAction_->icon().isNull()) return;
    rightDrawer_->setVisible(visible);
    drawerAction_->setChecked(visible);
    drawerAction_->setIcon(VectorIconFactory::makeDrawerChevron(visible));
    drawerAction_->setToolTip(visible ? i18n::tr(language_, "隐藏右侧快捷栏") : drawerAction_->text());
}

bool MainWindow::is3DOrQuantumDocumentPath(const QString& path) {
    const QFileInfo fi(path);
    const QString fn = fi.fileName().toLower();
    const QString ext = fi.suffix().toLower();
    if (fn == QLatin1String("xtbopt.log") || fn.endsWith(QLatin1String(".molden.input")) ||
        fn.endsWith(QLatin1String(".orca.json"))) {
        return true;
    }
    return ext == QLatin1String("xyz") || ext == QLatin1String("trj") || ext == QLatin1String("allxyz") ||
           ext == QLatin1String("gjf") || ext == QLatin1String("com") || ext == QLatin1String("inp") ||
           ext == QLatin1String("out") || ext == QLatin1String("log") || ext == QLatin1String("pdb") ||
           ext == QLatin1String("fchk") || ext == QLatin1String("fch") || ext == QLatin1String("chk") ||
           ext == QLatin1String("gbw") || ext == QLatin1String("molden") || ext == QLatin1String("wfn") ||
           ext == QLatin1String("wfx") || ext == QLatin1String("cube") || ext == QLatin1String("cub") ||
           ext == QLatin1String("hess");
}

ui3d::Mol3DWorkbenchWindow* MainWindow::spawnConnected3DWorkbench() {
    const bool forceSw = (sharedVkInstance_ == nullptr);
    auto* wb = new ui3d::Mol3DWorkbenchWindow(sharedVkInstance_, forceSw, GpuPowerPreference::AutoAdaptive, nullptr);
    wb->setAttribute(Qt::WA_DeleteOnClose, true);
    QPointer<MainWindow> self(this);
    connect(wb, &ui3d::Mol3DWorkbenchWindow::projectTo2DCanvasRequested, this, [self](const ChemGraph& g2) {
        if (!self || g2.atoms().empty()) return;
        self->commitActiveInlineEditor();
        self->controller_->undoStack().pushState(self->controller_->graph());
        self->controller_->clearSelection();
        Vec2 center = self->controller_->pages().pageRect(0, 0).center();
        Rect2D pb = g2.computeBounds();
        self->controller_->graph().mergeSubgraphWithSelection(g2, center - pb.center());
        IoChemBridge::refreshAutoCIP(self->controller_->graph(), self->controller_->style().fontSizePt);
        emit self->controller_->sceneChanged();
        self->raise();
        self->activateWindow();
    });
    connect(wb, &ui3d::Mol3DWorkbenchWindow::insert3DRenderInto2DCanvasRequested, this, [self](const QImage& img) {
        if (!self || img.isNull()) return;
        self->handleDroppedImageData(QByteArray{}, img, std::nullopt);
        self->raise();
        self->activateWindow();
    });
    return wb;
}

ui3d::Mol3DWorkbenchWindow* MainWindow::open3DOrQuantumFileInWorkbench(const QString& path, MainWindow* ownerWindow) {
    MainWindow* host = ownerWindow ? ownerWindow : activeDocumentWindow();
    ui3d::Mol3DWorkbenchWindow* wb = host
        ? host->spawnConnected3DWorkbench()
        : new ui3d::Mol3DWorkbenchWindow(sharedVkInstance_, sharedVkInstance_ == nullptr);
    if (!host) wb->setAttribute(Qt::WA_DeleteOnClose, true);
    wb->show();
    if (!wb->openAny3DOrQuantumFile(path, false, /*closeWindowOnAsyncFailure=*/true)) {
        wb->close();
        return nullptr;
    }
    wb->raise();
    wb->activateWindow();
    return wb;
}

void MainWindow::onOpen3DOrQuantumFileDialog() {
    commitActiveInlineEditor();
    QString filter = i18n::tr(
        language_,
        "全部支持的 3D 与量化文件 (*.xyz *.gjf *.com *.inp *.out *.log *.fchk *.fch *.chk *.gbw *.molden *.input *.json *.wfn *.wfx *.cube *.cub *.hess *.mol *.sdf *.pdb);;"
        "量化输出与结构 (*.out *.log *.gjf *.com *.inp *.xyz *.mol *.sdf *.pdb);;"
        "波函数与检查点 (*.fchk *.fch *.chk *.gbw *.molden *.input *.json *.wfn *.wfx *.cube *.cub *.hess)");
    QString path = QFileDialog::getOpenFileName(
        this, i18n::tr(language_, "打开 3D 分子结构、量化输出或波函数文件"), QString(), filter);
    if (!path.isEmpty()) {
        open3DOrQuantumFileInWorkbench(path, this);
    }
}

void MainWindow::onOpenSelectionIn3DWorkbench() {
    commitActiveInlineEditor();
    std::unordered_set<uint32_t> selAtoms = controller_->overlay().sel.atoms;
    for (uint32_t bid : controller_->overlay().sel.bonds) {
        if (const Bond* b = controller_->graph().findBond(bid)) {
            selAtoms.insert(b->atomA);
            selAtoms.insert(b->atomB);
        }
    }

    if (controller_->graph().atoms().empty()) {
        auto* wb = spawnConnected3DWorkbench();
        wb->show();
        wb->raise();
        wb->activateWindow();
        return;
    }

    mol3d::Build3DOptions bOpts;
    bOpts.addExplicitHydrogens = true;
    bOpts.capSeveredSelectionBondsWithHydrogen = true;
    bOpts.enforce2DStereo = true;
    bOpts.optimizeWithUff = true;
    auto res = mol3d::Builder2DTo3D::convertFrom2D(controller_->graph(), selAtoms, bOpts);
    if (!res.success) {
        if (!res.allStereoVerified && !res.document.atoms.empty()) {
            const QString detail = i18n::coreMessage(language_, res.warningMessage.empty() ? res.errorMessage : res.warningMessage);
            auto ans = QMessageBox::question(
                this,
                i18n::tr(language_, "立体化学几何张力确认"),
                i18n::tr(language_, "部分高张力或冲突立体中心未能全部满足目标构型：\n%1\n\n是否仍要在 3D 工作台中打开该近似三维结构？")
                    .arg(detail),
                QMessageBox::Yes | QMessageBox::No,
                QMessageBox::No);
            if (ans != QMessageBox::Yes) {
                return;
            }
        } else {
            QMessageBox::warning(this, i18n::tr(language_, "2D 转 3D 建模失败"),
                                 i18n::coreMessage(language_, res.errorMessage));
            return;
        }
    }

    auto* wb = spawnConnected3DWorkbench();
    wb->setDocument(std::move(res.document), true);
    wb->show();
    wb->raise();
    wb->activateWindow();
    if (hintLabel_) {
        if (res.allStereoVerified) {
            hintLabel_->setText(i18n::tr(language_, "已在 3D 建模与量子化学工作台中打开 (%1 个三维原子，保留手性与顺反构型)")
                                    .arg(wb->document().atoms.size()));
        } else {
            hintLabel_->setText(i18n::tr(language_, "已在 3D 工作台中打开 (%1 个三维原子；注意: 部分高张力/冲突立体中心未能全部满足)")
                                    .arg(wb->document().atoms.size()));
        }
    }
}

MainWindow* MainWindow::openDocumentInBestWindow(const QString& path, MainWindow* preferred) {
    if (path.isEmpty()) return nullptr;
    if (is3DOrQuantumDocumentPath(path)) {
        open3DOrQuantumFileInWorkbench(path, preferred);
        return preferred;
    }
    const QString canon = QFileInfo(path).canonicalFilePath();
    // Already open somewhere? Just bring that window forward instead of opening a second copy.
    for (MainWindow* mw : documentWindows()) {
        if (!mw->currentFilePath_.isEmpty() && QFileInfo(mw->currentFilePath_).canonicalFilePath() == canon) {
            mw->show();
            mw->raise();
            mw->activateWindow();
            return mw;
        }
    }
    if (preferred && preferred->isPristineDocument()) {
        if (preferred->openDocumentPath(path)) {
            preferred->raise();
            preferred->activateWindow();
            return preferred;
        }
        return nullptr;
    }
    MainWindow* w = createDocumentWindow(preferred ? preferred : activeDocumentWindow());
    w->show();
    if (!w->openDocumentPath(path)) {
        w->close();
        return nullptr;
    }
    w->raise();
    w->activateWindow();
    return w;
}

bool MainWindow::isPristineDocument() const {
    if (!currentFilePath_.isEmpty() || inlineEditor_->isEditing() || controller_->hasUncommittedDrawing()) return false;
    const ChemGraph& g = controller_->graph();
    return g.atoms().empty() && g.bonds().empty() && g.arrows().empty() && g.curves().empty() &&
           g.boxes().empty() && g.brackets().empty() && g.captions().empty() && g.symbols().empty() &&
           g.orbitals().empty() && g.tlcPlates().empty() && g.stoichiometryTables().empty() &&
           g.ringFills().empty() && g.images().empty() &&
           !controller_->undoStack().canUndo() && documentDigest() == savedDigest_;
}

bool MainWindow::hasUnsavedChanges() const {
    if (!controller_) return false;
    if (controller_->hasSaveablePendingSpline()) return true;
    if (isPristineDocument()) return false;
    return documentDigest() != savedDigest_;
}

QByteArray MainWindow::documentDigest() const {
    // Serialize chemistry/style/pages once with images omitted, then hash all persisted image fields
    // at full floating-point precision with length-prefixed strings and cached blob metadata digests.
    const ChemGraph& g = controller_->graph();
    QCryptographicHash hash(QCryptographicHash::Sha256);
    const auto xml = IoChemBridge::writeCdxmlString(
        g, controller_->style(), controller_->pages(), /*omitImages=*/true);
    hash.addData(QByteArrayView(xml.data(), qsizetype(xml.size())));
    if (!g.images().empty()) {
        auto addU64 = [&](uint64_t v) {
            char b[8];
            for (int i = 0; i < 8; ++i) b[i] = char((v >> (i * 8)) & 0xFFu);
            hash.addData(QByteArrayView(b, 8));
        };
        auto addFloat = [&](float v) {
            const float norm = (v == 0.0f) ? 0.0f : v;
            uint32_t bits = 0;
            std::memcpy(&bits, &norm, sizeof(bits));
            char b[4];
            for (int i = 0; i < 4; ++i) b[i] = char((bits >> (i * 8)) & 0xFFu);
            hash.addData(QByteArrayView(b, 4));
        };
        auto addStr = [&](const std::string& s) {
            addU64(uint64_t(s.size()));
            if (!s.empty()) hash.addData(QByteArrayView(s.data(), qsizetype(s.size())));
        };
        auto addOptColor = [&](const std::optional<ColorRGBA>& oc) {
            const char flag = oc.has_value() ? char(1) : char(0);
            hash.addData(QByteArrayView(&flag, 1));
            if (oc) {
                addFloat(oc->r);
                addFloat(oc->g);
                addFloat(oc->b);
                addFloat(oc->a);
            }
        };

        hash.addData(QByteArrayView("\nIMAGES_V2:\n", 12));
        addU64(uint64_t(g.images().size()));
        for (const auto& im : g.images()) {
            addFloat(im.rect.minX);
            addFloat(im.rect.minY);
            addFloat(im.rect.maxX);
            addFloat(im.rect.maxY);
            addFloat(im.rotationDeg);
            addFloat(std::clamp(im.opacity, 0.0f, 1.0f));
            const int32_t z = int32_t(im.zOrder);
            addU64(uint64_t(int64_t(z)));
            const char lockFlag = im.lockAspectRatio ? char(1) : char(0);
            hash.addData(QByteArrayView(&lockFlag, 1));
            addOptColor(im.customColor);
            addOptColor(im.customBgColor);
            if (im.blob) {
                const std::string metaDigest = !im.blob->metadataDigestHex.empty()
                    ? im.blob->metadataDigestHex
                    : ClipboardCodec::computeBlobMetadataDigest(*im.blob);
                addStr(metaDigest);
            } else {
                addU64(0);
            }
        }
    }
    return hash.result();
}

void MainWindow::updateWindowTitleFromPath() {
    const QString name = currentFilePath_.isEmpty() ? i18n::tr(language_, "未命名.cdxml") : QFileInfo(currentFilePath_).fileName();
    setWindowTitle(QString("%1 — JChemDraft").arg(name));
    setWindowFilePath(currentFilePath_);
}

void MainWindow::updateUndoRedoButtons() {
    if (btnUndo_) btnUndo_->setEnabled(controller_->undoStack().canUndo());
    if (btnRedo_) btnRedo_->setEnabled(controller_->undoStack().canRedo());
}

void MainWindow::rebuildWindowMenu() {
    if (!windowMenu_) return;
    windowMenu_->clear();
    windowMenu_->addAction(i18n::tr(language_, "最小化"), QKeySequence(Qt::CTRL | Qt::Key_M), this, &QWidget::showMinimized);
    windowMenu_->addSeparator();
    const QList<MainWindow*> all = documentWindows();
    int idx = 1;
    for (MainWindow* mw : all) {
        const QString name = mw->currentFilePath_.isEmpty() ? i18n::tr(language_, "未命名.cdxml") : QFileInfo(mw->currentFilePath_).fileName();
        QAction* act = windowMenu_->addAction(QString("%1. %2").arg(idx++).arg(name));
        act->setCheckable(true);
        act->setChecked(mw == this);
        QPointer<MainWindow> target(mw);
        connect(act, &QAction::triggered, this, [target]() {
            if (!target) return;
            if (target->isMinimized()) target->showNormal();
            target->show();
            target->raise();
            target->activateWindow();
        });
    }
}

MainWindow::MainWindow(QVulkanInstance* vkInstance, QWidget* parent)
    : QMainWindow(parent),
      vkInstance_(vkInstance),
      controller_(new ChemCanvasController(this)),
      updateChecker_(new UpdateChecker(this)) {
    updateWindowTitleFromPath();
    setMinimumSize(560, 420);
    setAcceptDrops(true);
    applyModernStylesheet();
    buildMenus();

    connect(updateChecker_, &UpdateChecker::checkFinished, this, [this](const UpdateCheckResult& res) {
        if (settingsUpdateReqId_ != 0 && res.requestId == settingsUpdateReqId_) {
            return; // Settings dialog handles its own inline status & modal presentation
        }
        presentUpdateCheckResult(res);
    });

    auto* rootWidget = new QWidget(this);
    auto* rootVBox = new QVBoxLayout(rootWidget);
    rootVBox->setContentsMargins(0, 0, 0, 0);
    rootVBox->setSpacing(0);

    rootVBox->addWidget(new StudioBarScrollArea(buildTopStudioBars()));

    auto* workspaceHBox = new QHBoxLayout();
    workspaceHBox->setContentsMargins(0, 0, 0, 0);
    workspaceHBox->setSpacing(0);

    workspaceHBox->addWidget(buildLeftToolPalette());

    auto* canvasGridWidget = new QWidget(this);
    auto* grid = new QGridLayout(canvasGridWidget);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setSpacing(0);

    auto* cornerBox = new QLabel("cm", this);
    cornerBox->setFixedSize(20, 20);
    cornerBox->setAlignment(Qt::AlignCenter);
    cornerBox->setStyleSheet("background:#F1F5F9; color:#64748B; font-size:8pt; border-right:1px solid #CBD5E1; border-bottom:1px solid #CBD5E1;");

    topRuler_ = new CanvasRulerWidget(Qt::Horizontal, this);
    leftRuler_ = new CanvasRulerWidget(Qt::Vertical, this);

    canvasStack_ = new QStackedWidget(canvasGridWidget);
    canvasStack_->setMinimumSize(200, 150);

    auto paintCanvasScene = [this](QPainter& p, const VectorSceneSkipFilter& skip) {
        p.fillRect(QRect(0, 0, canvasStack_->width(), canvasStack_->height()), QColor(0xEE, 0xF2, 0xF7));
        float ppp = std::max(0.05f, controller_->pixelsPerPt());
        Vec2 camTL = controller_->camTopLeftPt();
        p.save();
        p.scale(ppp, ppp);
        for (uint32_t r = 0; r < controller_->pages().rows(); ++r) {
            for (uint32_t c = 0; c < controller_->pages().cols(); ++c) {
                Rect2D pr = controller_->pages().pageRect(r, c);
                QRectF qr(pr.minX - camTL.x, pr.minY - camTL.y, pr.width(), pr.height());
                p.setPen(Qt::NoPen);
                p.setBrush(QColor(0xCB, 0xD5, 0xE1, 185));
                p.drawRect(qr.translated(2.2, 2.2));
                p.setPen(QPen(QColor(0x94, 0xA3, 0xB8), 0.7));
                p.setBrush(Qt::white);
                p.drawRect(qr);
                Rect2D mr = controller_->pages().pageInnerMarginRect(r, c);
                QRectF qm(mr.minX - camTL.x, mr.minY - camTL.y, mr.width(), mr.height());
                p.setPen(QPen(QColor(0xE2, 0xE8, 0xF0), 0.45, Qt::DashLine));
                p.setBrush(Qt::NoBrush);
                p.drawRect(qm);
            }
        }
        IoChemBridge::paintSceneToPainter(
            p, controller_->graph(), controller_->style(),
            camTL, /*transparentBackground=*/false, /*outlineTextAsPaths=*/false,
            controller_->autoFormulaSubscript(), skip, /*maxImageDecodeDimPx=*/2048);
        p.restore();
    };

    if (vkInstance_) {
        vulkanWin_ = new VulkanChemWindow(vkInstance_, GpuPowerPreference::AutoAdaptive);
        vulkanWin_->setFrameBuildCallback([this](QSize logicalSz,
                                                 float dpr,
                                                 uint64_t vramCap,
                                                 const SdfGlyphAtlas& atlas,
                                                 CameraUBO& outUbo,
                                                 std::vector<SdfInstance>& outInst,
                                                 size_t& outBgCount,
                                                 size_t& outOverlayStart,
                                                 std::vector<GpuImageDrawItem>& outImages,
                                                 uint32_t& outCulled) {
            uint32_t unusedThreads = 1;
            controller_->buildGpuFrame(logicalSz, dpr, vramCap, atlas, outUbo, outInst,
                                       outBgCount, outOverlayStart, outImages, outCulled, unusedThreads);
        });
#if defined(Q_OS_MACOS)
        // The embedded Vulkan QWindow must never become Qt's focus window: on macOS the native menu bar is
        // looked up from the focus window when the document window becomes key, and an embedded child window
        // has no QMenuBar -> File / Edit / ... silently vanished from the system menu bar (0.5.0 regression).
        // Keyboard input still reaches the canvas through the container widget (StrongFocus) and this
        // window's app-wide key filter. Linux / Windows keep their in-window QMenuBar and the 0.4.0 behaviour.
        vulkanWin_->setFlag(Qt::WindowDoesNotAcceptFocus, true);
#endif
        vulkanContainer_ = QWidget::createWindowContainer(vulkanWin_, canvasStack_);
        vulkanContainer_->setFocusPolicy(Qt::StrongFocus);
        vulkanContainer_->setAcceptDrops(true);
    } else {
        vulkanWin_ = nullptr;
        vulkanContainer_ = new SoftwareFallbackCanvasWidget(
            controller_,
            [this, paintCanvasScene](QPainter& p) {
                paintCanvasScene(p, VectorSceneSkipFilter{});
                // Live interaction layer (rubber band, hover/sprout dot, lasso, marquee, selection frame, previews)
                const float ppp = std::max(0.05f, controller_->pixelsPerPt());
                const Vec2 camTL = controller_->camTopLeftPt();
                const QRectF visibleDoc(camTL.x, camTL.y,
                                        canvasStack_->width() / ppp, canvasStack_->height() / ppp);
                p.save();
                p.scale(ppp, ppp);
                paintInteractionOverlay(p, controller_->graph(), controller_->style(), controller_->overlay(),
                                        camTL, visibleDoc);
                p.restore();
            },
            [this]() {
                if (inlineEditor_ && inlineEditor_->isEditing()) inlineEditor_->commitAndClose();
                restoreCanvasKeyboardFocus();
            },
            [this](QPointF pos) { updateRulers(pos); },
            [this](QPointF localPos, QPoint globalPos) { onCanvasContextMenu(localPos, globalPos); },
            [this](const QList<QUrl>& urls, QPointF posPx) { handleDroppedUrls(urls, posPx); },
            [this](const QByteArray& raw, const QImage& img, QPointF posPx) { handleDroppedImageData(raw, img, posPx); },
            canvasStack_);
    }

    editBackdrop_ = new CanvasEditBackdropWidget(
        paintCanvasScene,
        [this](QPointF clickPx) {
            if (inlineEditor_ && inlineEditor_->isEditing()) {
                inlineEditor_->requestCloseFromOutsideClick(clickPx, [this](QPointF pt) {
                    if (controller_->activeTool() == ActiveTool::AtomOrCaptionText) {
                        controller_->triggerInlineEditAtScreenPos(pt);
                    }
                });
            }
        },
        canvasStack_,
        [this](const QList<QUrl>& urls, QPointF posPx) {
            commitActiveInlineEditor();
            handleDroppedUrls(urls, posPx);
        },
        [this](const QByteArray& raw, const QImage& img, QPointF posPx) {
            commitActiveInlineEditor();
            handleDroppedImageData(raw, img, posPx);
        });

    inlineEditor_ = new InlineCanvasTextEditor(editBackdrop_);

    canvasStack_->addWidget(vulkanContainer_); // Page 0: Live Vulkan 1.4 SDF Canvas
    canvasStack_->addWidget(editBackdrop_);    // Page 1: Wayland-Safe Same-Surface Rich Edit Backdrop

    vScrollBar_ = new QScrollBar(Qt::Vertical, canvasGridWidget);
    vScrollBar_->setObjectName("canvasScrollBar");
    vScrollBar_->setFocusPolicy(Qt::NoFocus);
    hScrollBar_ = new QScrollBar(Qt::Horizontal, canvasGridWidget);
    hScrollBar_->setObjectName("canvasScrollBar");
    hScrollBar_->setFocusPolicy(Qt::NoFocus);

    auto* topRightCorner = new QWidget(canvasGridWidget);
    topRightCorner->setFixedHeight(20);
    topRightCorner->setStyleSheet("background:#F1F5F9; border-left:1px solid #CBD5E1; border-bottom:1px solid #CBD5E1;");

    auto* bottomLeftCorner = new QWidget(canvasGridWidget);
    bottomLeftCorner->setFixedWidth(20);
    bottomLeftCorner->setStyleSheet("background:#F1F5F9; border-top:1px solid #CBD5E1; border-right:1px solid #CBD5E1;");

    auto* bottomRightCorner = new QWidget(canvasGridWidget);
    bottomRightCorner->setStyleSheet("background:#F1F5F9; border-top:1px solid #CBD5E1; border-left:1px solid #CBD5E1;");

    grid->addWidget(cornerBox, 0, 0);
    grid->addWidget(topRuler_, 0, 1);
    grid->addWidget(topRightCorner, 0, 2);
    grid->addWidget(leftRuler_, 1, 0);
    grid->addWidget(canvasStack_, 1, 1);
    grid->addWidget(vScrollBar_, 1, 2);
    grid->addWidget(bottomLeftCorner, 2, 0);
    grid->addWidget(hScrollBar_, 2, 1);
    grid->addWidget(bottomRightCorner, 2, 2);
    grid->setRowStretch(1, 1);
    grid->setColumnStretch(1, 1);

    auto beginScrollDrag = [this]() {
        frozenScrollBounds_ = lastScrollBounds_;
        frozenScrollScale_ = std::max(0.01f, lastScrollScale_);
        scrollDragFrozen_ = true;
    };
    auto endScrollDrag = [this]() {
        scrollDragFrozen_ = false;
        syncCanvasScrollBars();
        restoreCanvasKeyboardFocus();
    };
    connect(hScrollBar_, &QScrollBar::sliderPressed, this, beginScrollDrag);
    connect(vScrollBar_, &QScrollBar::sliderPressed, this, beginScrollDrag);
    connect(hScrollBar_, &QScrollBar::sliderReleased, this, endScrollDrag);
    connect(vScrollBar_, &QScrollBar::sliderReleased, this, endScrollDrag);
    connect(hScrollBar_, &QScrollBar::valueChanged, this, [this](int val) {
        const float sc = std::max(0.01f, scrollDragFrozen_ ? frozenScrollScale_ : lastScrollScale_);
        Vec2 tl = controller_->camTopLeftPt();
        tl.x = float(val) / sc;
        controller_->setCameraTopLeftPt(tl);
    });
    connect(vScrollBar_, &QScrollBar::valueChanged, this, [this](int val) {
        const float sc = std::max(0.01f, scrollDragFrozen_ ? frozenScrollScale_ : lastScrollScale_);
        Vec2 tl = controller_->camTopLeftPt();
        tl.y = float(val) / sc;
        controller_->setCameraTopLeftPt(tl);
    });

    workspaceHBox->addWidget(canvasGridWidget, 1);
    rightDrawer_ = buildRightQuickDrawer();
    rightDrawer_->setObjectName(QStringLiteral("rightQuickDrawer"));
    workspaceHBox->addWidget(rightDrawer_);
    updateRightDrawer();

    rootVBox->addLayout(workspaceHBox, 1);
    setCentralWidget(rootWidget);
    buildBottomStatusBar();

    qApp->installEventFilter(this);

    if (vulkanWin_) {
        connect(vulkanWin_, &VulkanChemWindow::canvasMousePressed, this,
                [this](QPointF pos, Qt::MouseButton btn, Qt::KeyboardModifiers mods) {
            if (inlineEditor_ && inlineEditor_->isEditing()) {
                inlineEditor_->commitAndClose();
            }
            restoreCanvasKeyboardFocus();
            controller_->onMousePressed(pos, btn, mods);
        });
        connect(vulkanWin_, &VulkanChemWindow::canvasMouseMoved, this,
                [this](QPointF pos, Qt::MouseButtons btns, Qt::KeyboardModifiers mods) {
            if (QApplication::activePopupWidget() == nullptr && QApplication::activeModalWidget() == nullptr) {
                QWidget* fw = QApplication::focusWidget();
                if (fw && (qobject_cast<QComboBox*>(fw) || qobject_cast<QAbstractSpinBox*>(fw)) && !fw->hasFocus()) {
                    restoreCanvasKeyboardFocus();
                }
            }
            controller_->onMouseMoved(pos, btns, mods);
            updateRulers(pos);
        });
        connect(vulkanWin_, &VulkanChemWindow::canvasMouseReleased, controller_, &ChemCanvasController::onMouseReleased);
        connect(vulkanWin_, &VulkanChemWindow::canvasMouseDoubleClicked, controller_, &ChemCanvasController::onMouseDoubleClicked);
        connect(vulkanWin_, &VulkanChemWindow::canvasWheelScrolled, controller_, &ChemCanvasController::onWheelScrolled);
        connect(vulkanWin_, &VulkanChemWindow::canvasPinchZoomed, controller_, &ChemCanvasController::onPinchZoomed);
        connect(vulkanWin_, &VulkanChemWindow::canvasContextMenuRequested, this, &MainWindow::onCanvasContextMenu);
        connect(vulkanWin_, &VulkanChemWindow::canvasUrlsDropped, this,
                [this](const QList<QUrl>& urls, QPointF posPx) { handleDroppedUrls(urls, posPx); });
        connect(vulkanWin_, &VulkanChemWindow::canvasImageDataDropped, this,
                [this](const QByteArray& raw, const QImage& img, QPointF posPx) { handleDroppedImageData(raw, img, posPx); });
    }

    connect(controller_, &ChemCanvasController::cursorShapeRequested, this, [this](Qt::CursorShape shape) {
        if (vulkanWin_) vulkanWin_->setCursor(shape);
        else if (vulkanContainer_) vulkanContainer_->setCursor(shape);
    });
    connect(controller_, &ChemCanvasController::toolStateChanged, this, &MainWindow::syncToolButtonsFromController);
    connect(controller_, &ChemCanvasController::strokeStateChanged, this, &MainWindow::syncStrokeControlsFromController);
    connect(controller_, &ChemCanvasController::selectionTypographyChanged, this, &MainWindow::syncTypographyControlsFromController);
    connect(controller_, &ChemCanvasController::pageGridChanged, this, [this]() {
        if (controller_->isPageFitted() && canvasStack_ && canvasStack_->width() > 40 && canvasStack_->height() > 40) {
            controller_->fitPageInView(canvasStack_->size());
        }
        updatePageControlsState();
        syncCanvasScrollBars();
        updateFormulaAndPageStatus();
        updateUndoRedoButtons();
    });
    connect(controller_, &ChemCanvasController::sceneChanged, this, [this]() {
        if (vulkanWin_) vulkanWin_->requestUpdate();
        else if (vulkanContainer_) vulkanContainer_->update();
        if (editBackdrop_ && canvasStack_ && canvasStack_->currentIndex() == 1) editBackdrop_->update();
        updateFormulaAndPageStatus();
        updateUndoRedoButtons();
        syncCanvasScrollBars();
    });
    connect(controller_, &ChemCanvasController::viewTransformChanged, this, [this]() {
        updateRulers();
        if (vulkanWin_) {
            vulkanWin_->requestUpdate();
        } else if (vulkanContainer_) {
            vulkanContainer_->update();
        }
        if (editBackdrop_ && canvasStack_ && canvasStack_->currentIndex() == 1) {
            editBackdrop_->update();
        }
        if (inlineEditor_ && inlineEditor_->isEditing()) {
            QPoint anchorPx = controller_->docToScreenPx(inlineEditor_->docAnchorPt()).toPoint();
            inlineEditor_->repositionFromDocAnchor(anchorPx, controller_->pixelsPerPt());
        }
        if (zoomCombo_) {
            zoomCombo_->blockSignals(true);
            zoomCombo_->setCurrentText(QString("%1%").arg(int(std::round(controller_->zoom() * 100.0f))));
            zoomCombo_->blockSignals(false);
        }
        syncCanvasScrollBars();
    });
    connect(controller_, &ChemCanvasController::requestFitPageInView, this, [this]() {
        controller_->fitPageInView(vulkanContainer_->size());
    });
    connect(controller_, &ChemCanvasController::statusMessageRequested, this, [this](const QString& msg) {
        if (hintLabel_) hintLabel_->setText(msg);
    });
    connect(controller_, &ChemCanvasController::requestInlineAtomEditor, this, &MainWindow::onInlineAtomEditorRequested);
    connect(controller_, &ChemCanvasController::requestInlineCaptionEditor, this, &MainWindow::onInlineCaptionEditorRequested);
    connect(controller_, &ChemCanvasController::requestInlineTlcLaneEditor, this, &MainWindow::onInlineTlcLaneEditorRequested);
    connect(controller_, &ChemCanvasController::requestEditTlcPlateDialog, this, &MainWindow::onEditTlcPlateDialog);
    connect(controller_, &ChemCanvasController::requestGenerateStoichiometryFromRect, this, &MainWindow::onGenerateStoichiometryFromRect);
    connect(controller_, &ChemCanvasController::requestEditStoichiometryTableDialog, this, &MainWindow::onEditStoichiometryTableDialog);

    syncUiFromStyle();
    syncStrokeControlsFromController();
    syncTypographyControlsFromController();
    syncToolButtonsFromController();
    updatePageControlsState();
    updateFormulaAndPageStatus();
    updateRulers();
    syncCanvasScrollBars();
    savedDigest_ = documentDigest();
    restoreCanvasKeyboardFocus();
}

void MainWindow::commitActiveInlineEditor() {
    if (inlineEditor_ && inlineEditor_->isEditing()) {
        inlineEditor_->commitAndClose();
    }
}

void MainWindow::restoreCanvasKeyboardFocus() {
    if (inlineEditor_ && inlineEditor_->isEditing()) return;
    if (QApplication::activePopupWidget() != nullptr || QApplication::activeModalWidget() != nullptr) return;
    if (vulkanContainer_) vulkanContainer_->setFocus(Qt::MouseFocusReason);
}

bool MainWindow::eventFilter(QObject* watched, QEvent* event) {
    if (watched == canvasStack_ && event->type() == QEvent::Resize) {
        if (controller_->isPageFitted()) {
            controller_->fitPageInView(static_cast<QResizeEvent*>(event)->size());
        } else {
            syncCanvasScrollBars();
        }
    }
    if (inlineEditor_ && inlineEditor_->isEditing()) return false;
    if (QApplication::activeModalWidget() != nullptr || QApplication::activePopupWidget() != nullptr) return false;
    if (event->type() == QEvent::KeyPress || event->type() == QEvent::KeyRelease || event->type() == QEvent::ShortcutOverride) {
        // Several document windows each install this app-wide filter: only handle keys aimed at THIS window.
        bool mine = (watched == vulkanWin_);
        if (!mine) {
            if (auto* w = qobject_cast<QWidget*>(watched)) mine = (w->window() == this);
            else if (auto* qw = qobject_cast<QWindow*>(watched)) mine = (qw == windowHandle());
        }
        if (!mine) return false;
    }

#if defined(__APPLE__)
    // macOS: Qt maps Ctrl -> Command, so the documented Ctrl+H (hashed wedge) is Command-H, which Cocoa's
    // app menu owns as "Hide JChemDraft" -- pressing it hid the whole app. Claim the shortcut while the
    // drawing canvas has focus (Photoshop-style) so the KeyPress reaches the hotkey handler below; text
    // fields keep the system behaviour, and Hide stays available from the JChemDraft menu.
    if (event->type() == QEvent::ShortcutOverride) {
        auto* ke = static_cast<QKeyEvent*>(event);
        const Qt::KeyboardModifiers mods = ke->modifiers() & ~Qt::KeypadModifier;
        if (ke->key() == Qt::Key_H && mods == Qt::ControlModifier) {
            QWidget* fw = QApplication::focusWidget();
            const bool textInput = fw && (qobject_cast<QLineEdit*>(fw) || qobject_cast<QTextEdit*>(fw) ||
                                          qobject_cast<QAbstractSpinBox*>(fw) || qobject_cast<QComboBox*>(fw));
            if (!textInput) {
                event->accept();
                return true;
            }
        }
    }
#endif

    if (event->type() == QEvent::KeyPress || event->type() == QEvent::KeyRelease) {
        QWidget* fw = QApplication::focusWidget();
        // Only let text input boxes capture keys while user is actively typing inside a SpinBox/Editable Combo!
        if (fw && (qobject_cast<QLineEdit*>(fw) || qobject_cast<QTextEdit*>(fw) ||
                   qobject_cast<QAbstractSpinBox*>(fw) || qobject_cast<QComboBox*>(fw))) {
            auto* ke = static_cast<QKeyEvent*>(event);
            if (event->type() == QEvent::KeyPress &&
                (ke->key() == Qt::Key_Escape || ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter)) {
                // Let the field commit its value before moving focus back to the canvas.
                QTimer::singleShot(0, this, &MainWindow::restoreCanvasKeyboardFocus);
            }
            return false;
        }

        auto* ke = static_cast<QKeyEvent*>(event);
        if (ke->key() == Qt::Key_Space && !ke->isAutoRepeat()) {
            controller_->setTemporarySpacePan(event->type() == QEvent::KeyPress);
            return true;
        }
        if (event->type() == QEvent::KeyPress) {
            controller_->onKeyPressed(ke->key(), ke->text(), ke->modifiers());
            return true;
        }
    }
    return false;
}

void MainWindow::applyModernStylesheet() {
    setStyleSheet(R"(
        QMainWindow, QWidget {
            background-color: #F8FAFC;
            color: #1E293B;
            font-family: "Noto Sans CJK SC", "Microsoft YaHei", "PingFang SC", "Inter", "Segoe UI", "DejaVu Sans", "Droid Sans Fallback", sans-serif;
            font-size: 9.0pt;
        }
        QMenuBar {
            background-color: #FFFFFF;
            border-bottom: 1px solid #EAEEF4;
            padding: 3px 8px;
            color: #334155;
        }
        QMenuBar::item {
            padding: 4px 9px;
            border-radius: 5px;
            background: transparent;
        }
        QMenuBar::item:selected {
            background-color: #F1F5F9;
            color: #0F172A;
        }
        QMenu {
            background-color: #FFFFFF;
            border: 1px solid #E2E8F0;
            border-radius: 8px;
            padding: 5px;
        }
        QMenu::separator {
            height: 1px;
            background: #F1F5F9;
            margin: 4px 6px;
        }
        QMenu::item {
            padding: 6px 18px;
            border-radius: 5px;
            color: #1E293B;
        }
        QMenu::item:selected {
            background-color: #EFF6FF;
            color: #1D4ED8;
        }
        QToolButton, QPushButton {
            background-color: #F8FAFC;
            border: 1px solid #E2E8F0;
            border-radius: 6px;
            padding: 2px 8px;
            color: #334155;
        }
        QToolButton:hover, QPushButton:hover {
            background-color: #F1F5F9;
            border-color: #CBD5E1;
            color: #0F172A;
        }
        QToolButton:pressed, QPushButton:pressed {
            background-color: #E2E8F0;
        }
        QToolButton:checked, QPushButton:checked {
            background-color: #EFF6FF;
            border: 1px solid #93C5FD;
            color: #1D4ED8;
            font-weight: 600;
        }
        QWidget#leftPalette QToolButton {
            background-color: transparent;
            border: 1px solid transparent;
            border-radius: 7px;
            padding: 2px;
        }
        QWidget#leftPalette QToolButton:hover {
            background-color: #F1F5F9;
            border: 1px solid #E2E8F0;
        }
        QWidget#leftPalette QToolButton:checked {
            background-color: #EFF6FF;
            border: 1px solid #93C5FD;
        }
        QComboBox, QDoubleSpinBox, QSpinBox {
            background-color: #F8FAFC;
            border: 1px solid #E2E8F0;
            border-radius: 6px;
            padding: 2px 6px;
            min-height: 22px;
            color: #1E293B;
        }
        QComboBox:hover, QDoubleSpinBox:hover, QSpinBox:hover {
            background-color: #FFFFFF;
            border-color: #CBD5E1;
        }
        QComboBox:focus, QDoubleSpinBox:focus, QSpinBox:focus {
            background-color: #FFFFFF;
            border-color: #3B82F6;
        }
        QComboBox:disabled, QDoubleSpinBox:disabled, QSpinBox:disabled {
            background-color: #F8FAFC;
            color: #94A3B8;
            border-color: #F1F5F9;
        }
        QComboBox::drop-down {
            border: none;
            width: 16px;
        }
        QAbstractSpinBox::up-button, QAbstractSpinBox::down-button {
            border: none;
            background: transparent;
            width: 13px;
        }
        QCheckBox {
            color: #475569;
            spacing: 5px;
        }
        QStatusBar {
            background-color: #FFFFFF;
            border-top: 1px solid #EAEEF4;
        }
        QScrollBar#canvasScrollBar:vertical {
            background: #F1F5F9;
            width: 12px;
            margin: 0px;
            border-left: 1px solid #E2E8F0;
        }
        QScrollBar#canvasScrollBar::handle:vertical {
            background: #CBD5E1;
            min-height: 28px;
            border-radius: 4px;
            margin: 2px;
        }
        QScrollBar#canvasScrollBar::handle:vertical:hover {
            background: #94A3B8;
        }
        QScrollBar#canvasScrollBar:horizontal {
            background: #F1F5F9;
            height: 12px;
            margin: 0px;
            border-top: 1px solid #E2E8F0;
        }
        QScrollBar#canvasScrollBar::handle:horizontal {
            background: #CBD5E1;
            min-width: 28px;
            border-radius: 4px;
            margin: 2px;
        }
        QScrollBar#canvasScrollBar::handle:horizontal:hover {
            background: #94A3B8;
        }
        QScrollBar#canvasScrollBar::add-line,
        QScrollBar#canvasScrollBar::sub-line,
        QScrollBar#canvasScrollBar::add-page,
        QScrollBar#canvasScrollBar::sub-page {
            background: none;
            border: none;
            width: 0px;
            height: 0px;
        }
    )");
}

void MainWindow::populateCopyAsMenu(QMenu* menu) {
    menu->addAction(i18n::tr(language_, "智能复制：1200 DPI 全透明 PNG + 矢量 SVG + CDXML (Ctrl+C)"), this, [this]() {
        controller_->copySelectionAs(ClipboardCopyFormat::SmartTransparentHdAndVector);
    });
    menu->addAction(i18n::tr(language_, "复制为 纯矢量 SVG 通道（透明底 · PPT/AI 无限放大, Ctrl+Shift+C）"), this, [this]() {
        controller_->copySelectionAs(ClipboardCopyFormat::SvgVectorOnly);
    });
    menu->addAction(i18n::tr(language_, "复制为 1200 DPI 超清透明底 PNG（深色/彩色 PPT 完美透底）"), this, [this]() {
        controller_->copySelectionAs(ClipboardCopyFormat::PngTransparent1200Dpi);
    });
    menu->addAction(i18n::tr(language_, "复制为 600 DPI 白底高清 PNG"), this, [this]() {
        controller_->copySelectionAs(ClipboardCopyFormat::PngWhite600Dpi);
    });
    menu->addAction(i18n::tr(language_, "复制为 600 DPI 白底 JPG 图片"), this, [this]() {
        controller_->copySelectionAs(ClipboardCopyFormat::JpgWhite600Dpi);
    });
    menu->addAction(i18n::tr(language_, "复制为 <svg> 矢量源码文本"), this, [this]() {
        controller_->copySelectionAs(ClipboardCopyFormat::SvgSourceText);
    });
    menu->addSeparator();
    menu->addAction(i18n::tr(language_, "复制为 IUPAC 系统命名文本"), this, [this]() {
        controller_->copySelectionAs(ClipboardCopyFormat::IupacName);
    });
    menu->addAction(i18n::tr(language_, "复制为 SMILES 规范字符串 (Ctrl+Alt+C)"), this, [this]() {
        controller_->copySelectionAs(ClipboardCopyFormat::Smiles);
    });
    menu->addAction(i18n::tr(language_, "复制为 IUPAC InChI 标准标识符"), this, [this]() {
        controller_->copySelectionAs(ClipboardCopyFormat::InChI);
    });
    menu->addAction(i18n::tr(language_, "复制为 InChIKey 文献检索码"), this, [this]() {
        controller_->copySelectionAs(ClipboardCopyFormat::InChIKey);
    });
    menu->addAction(i18n::tr(language_, "复制为 MDL Molfile (V2000 .mol 文本)"), this, [this]() {
        controller_->copySelectionAs(ClipboardCopyFormat::MolfileV2000);
    });
    menu->addAction(i18n::tr(language_, "复制为 XYZ 笛卡尔原子坐标"), this, [this]() {
        controller_->copySelectionAs(ClipboardCopyFormat::XyzCoords);
    });
    menu->addAction(i18n::tr(language_, "复制为 CDXML 结构文档源码"), this, [this]() {
        controller_->copySelectionAs(ClipboardCopyFormat::CdxmlSource);
    });
    menu->addSeparator();
    menu->addAction(i18n::tr(language_, "复制 分子式 + HRMS 精确质量 ([M+H]+/[M+Na]+) + 元素分析文本"), this, [this]() {
        controller_->copySelectionAs(ClipboardCopyFormat::FormulaExactMassEA);
    });
}

void MainWindow::buildMenus() {
    QMenu* fileMenu = menuBar()->addMenu(i18n::tr(language_, "文件 (&F)"));
    fileMenu->addAction(i18n::tr(language_, "新建空白文档（新窗口） (&N)"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_N), this, [this]() {
        commitActiveInlineEditor();
        MainWindow* w = createDocumentWindow(this);
        w->show();
        w->raise();
        w->activateWindow();
    });
    fileMenu->addSeparator();
    fileMenu->addAction(i18n::tr(language_, "打开 (.cdxml / .mol / .sdf)..."), QKeySequence::Open, this, &MainWindow::onOpenDocument);
    fileMenu->addAction(i18n::tr(language_, "打开 3D 结构 / 量化输出 / 波函数文件 (.gjf/.inp/.out/.fchk/.chk/.gbw)…"),
                        this, &MainWindow::onOpen3DOrQuantumFileDialog);
    fileMenu->addAction(i18n::tr(language_, "保存 (.cdxml / .mol)"), QKeySequence::Save, this, &MainWindow::onSaveCdxmlDocument);
    fileMenu->addAction(i18n::tr(language_, "另存为..."), this, [this]() {
        const QString keep = currentFilePath_;
        currentFilePath_.clear();
        onSaveCdxmlDocument();
        if (currentFilePath_.isEmpty()) currentFilePath_ = keep;
        updateWindowTitleFromPath();
    });
    fileMenu->addSeparator();
    fileMenu->addAction(i18n::tr(language_, "插入图片 (PNG / JPG / BMP / GIF / SVG)..."), this, &MainWindow::onInsertImageFromFile);
    fileMenu->addAction(i18n::tr(language_, "导出图片与矢量文档 (SVG / PDF / PNG / JPG)..."), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_S),
                        this, &MainWindow::onExportCustomFormat);
    fileMenu->addSeparator();
    fileMenu->addAction(i18n::tr(language_, "关闭窗口 (&W)"), QKeySequence::Close, this, &QWidget::close);
    fileMenu->addAction(i18n::tr(language_, "退出 (&Q)"), QKeySequence::Quit, qApp, []() { QApplication::closeAllWindows(); });

    QMenu* editMenu = menuBar()->addMenu(i18n::tr(language_, "编辑 (&E)"));
    editMenu->addAction(i18n::tr(language_, "撤销 (&U)"), QKeySequence::Undo, this, [this]() {
        commitActiveInlineEditor();
        controller_->performUndo();
        updateUndoRedoButtons();
    });
    QList<QKeySequence> redoKeys = QKeySequence::keyBindings(QKeySequence::Redo);
    if (!redoKeys.contains(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Z))) redoKeys << QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Z);
    QAction* redoAct = editMenu->addAction(i18n::tr(language_, "重做 (&R)"), this, [this]() {
        commitActiveInlineEditor();
        controller_->performRedo();
        updateUndoRedoButtons();
    });
    redoAct->setShortcuts(redoKeys);
    editMenu->addSeparator();
    editMenu->addAction(i18n::tr(language_, "剪切选中项 (Ctrl+X)"), QKeySequence::Cut,
                        controller_, &ChemCanvasController::cutSelectionToClipboard);
    editMenu->addAction(i18n::tr(language_, "复制 (1200 DPI 全透明 PNG + 矢量 SVG + CDXML)"), QKeySequence::Copy,
                        controller_, &ChemCanvasController::copySelectionToClipboard);
    QMenu* copyAsMenu = editMenu->addMenu(i18n::tr(language_, "复制为 (Copy As...)"));
    populateCopyAsMenu(copyAsMenu);

    editMenu->addAction(i18n::tr(language_, "粘贴结构 / SMILES"), QKeySequence::Paste,
                        controller_, &ChemCanvasController::pasteFromClipboard);
    editMenu->addAction(i18n::tr(language_, "全选 (含分子/文本/箭头/方括号)"), QKeySequence::SelectAll,
                        controller_, &ChemCanvasController::selectAll);
    editMenu->addAction(i18n::tr(language_, "删除选中项"), QKeySequence::Delete, controller_, &ChemCanvasController::deleteSelectionOrHovered);
    editMenu->addSeparator();
    auto* settings = new QAction(i18n::tr(language_, "设置…"), this);
    settings->setMenuRole(QAction::PreferencesRole);
    settings->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Comma));
    connect(settings, &QAction::triggered, this, &MainWindow::showSettings);
    editMenu->addAction(settings);

    QMenu* structMenu = menuBar()->addMenu(i18n::tr(language_, "结构与高阶化学 (&S)"));
#if defined(Q_OS_MACOS)
    const QKeySequence open3DShortcut(Qt::CTRL | Qt::ALT | Qt::Key_3); // Option+Cmd+3 (avoids macOS Cmd+Shift+3 screenshot)
#else
    const QKeySequence open3DShortcut(Qt::CTRL | Qt::SHIFT | Qt::Key_3);
#endif
    structMenu->addAction(i18n::tr(language_, "在独立 3D 建模与量子化学工作台中打开 (三维建模 / 轨道 / 光谱)…"),
                          open3DShortcut,
                          this, &MainWindow::onOpenSelectionIn3DWorkbench);
    structMenu->addSeparator();
    structMenu->addAction(i18n::tr(language_, "一键 2D 结构规整美化 — 支持局部选中美化且绝不翻转骨架 (Clean Up 2D)"),
                          QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_K),
                          controller_, &ChemCanvasController::cleanUpStructure2D);
    structMenu->addAction(i18n::tr(language_, "一键 3D 空间构象生成 (Clean Up 3D, Ctrl+Shift+D)"),
                          QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_D),
                          controller_, &ChemCanvasController::cleanUpStructure3D);
    structMenu->addAction(i18n::tr(language_, "3D 透视旋转"), this, [this]() {
        controller_->setActiveTool(ActiveTool::Perspective3D);
    });
    structMenu->addAction(i18n::tr(language_, "切换 3D 远近景深浓淡着色 (Alt+D)"), QKeySequence(Qt::ALT | Qt::Key_D),
                          controller_, &ChemCanvasController::togglePerspectiveDepthShading);
    structMenu->addAction(i18n::tr(language_, "将选中 3D 结构压平回 2D 纸面 (Flatten Z=0)"),
                          controller_, &ChemCanvasController::flattenSelection3D);
    structMenu->addSeparator();
    structMenu->addAction(i18n::tr(language_, "自动感知并标注全分子 (R)/(S) 与 (E)/(Z) 立体构型"), this, [this]() {
        controller_->annotateAllStereocenters();
    });
    structMenu->addAction(i18n::tr(language_, "清除所有立体构型标识"), this, [this]() { controller_->clearAllStereoLabels(); });
    structMenu->addAction(i18n::tr(language_, "化学键置于前层 Front — 自动生成交叉断口 (F2)"), QKeySequence(Qt::Key_F2),
                          controller_, &ChemCanvasController::bringHoveredOrSelectedBondsToFront);
    structMenu->addAction(i18n::tr(language_, "化学键置于后层 Back — 自动生成交叉断口 (F3)"), QKeySequence(Qt::Key_F3),
                          controller_, &ChemCanvasController::sendHoveredOrSelectedBondsToBack);
    structMenu->addSeparator();
    structMenu->addAction(i18n::tr(language_, "展开官能团缩写为显式结构 (Boc/Ph/CF3/CO2Et/OAc/Fmoc...)"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_E),
                          controller_, &ChemCanvasController::expandSelectedOrHoveredNicknames);
    structMenu->addAction(i18n::tr(language_, "折叠选中取代基为缩写基团 (Contract to Nickname)..."), this, [this]() {
        bool ok = false;
        QString nick = QInputDialog::getText(this, i18n::tr(language_, "折叠为官能团缩写"), i18n::tr(language_, "输入缩写名 (如 Boc, Ph, CF3, tBu, OTBS):"), QLineEdit::Normal, "Boc", &ok);
        if (ok && !nick.trimmed().isEmpty()) controller_->contractSelectionToNickname(nick.trimmed().toStdString());
    });
    structMenu->addAction(i18n::tr(language_, "添加多中心金属配位连接点 ηⁿ (*)"), this, [this]() {
        controller_->addMultiCenterOrVariableAttachmentOnSelection(false);
    });
    structMenu->addAction(i18n::tr(language_, "添加可变位置取代基连接点 (邻/间/对马库什连接)"), this, [this]() {
        controller_->addMultiCenterOrVariableAttachmentOnSelection(true);
    });
    structMenu->addSeparator();
    structMenu->addAction(i18n::tr(language_, "元素周期表与同位素选择面板 (Periodic Table & Isotopes)..."), this, &MainWindow::onOpenPeriodicTableDialog);
    structMenu->addAction(i18n::tr(language_, "多肽氨基酸序列构建器 (L/D Peptide Sequence Builder)..."), this, &MainWindow::onOpenPeptideBuilderDialog);
    structMenu->addAction(i18n::tr(language_, "化学反应方程式精确自动配平 (Balance Reaction Equation)"), this, &MainWindow::onBalanceReactionEquation);
    structMenu->addAction(i18n::tr(language_, "逆合成断键生成前体工具 (Retrosynthetic Disconnection ✂⇒)"), this, [this]() {
        controller_->setActiveTool(ActiveTool::RetrosynDisconnect);
    });
    structMenu->addAction(i18n::tr(language_, "反应化学计量表计算器 (Reaction Stoichiometry Grid)..."), this, &MainWindow::onOpenStoichiometryGrid);
    structMenu->addAction(i18n::tr(language_, "¹H NMR 一阶多重峰 J 裂分模拟预览..."), this, &MainWindow::onOpenProtonNmrDialog);
    structMenu->addAction(i18n::tr(language_, "切换实时化合价超价红框预警 (Check Valence, F7)"), QKeySequence(Qt::Key_F7), this, [this]() {
        controller_->setShowValenceWarnings(!controller_->showValenceWarnings());
    });
    structMenu->addSeparator();
    structMenu->addAction(i18n::tr(language_, "切换六元芳环 凯库勒/内圆表示法 (Alt+K)"), QKeySequence(Qt::ALT | Qt::Key_K),
                          controller_, &ChemCanvasController::toggleAromaticDisplay);
    structMenu->addAction(i18n::tr(language_, "水平镜像翻转 (对映体翻转)"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_H),
                          controller_, &ChemCanvasController::flipSelectionHorizontal);
    structMenu->addAction(i18n::tr(language_, "垂直镜像翻转"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_V),
                          controller_, &ChemCanvasController::flipSelectionVertical);
    structMenu->addAction(i18n::tr(language_, "三维透视俯仰压扁变换 (Tilt Perspective, Ctrl+Shift+P)"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_P),
                          controller_, &ChemCanvasController::tiltSelectionPerspective);
    QMenu* alignSub = structMenu->addMenu(i18n::tr(language_, "选中片段边缘对齐与等距分布"));
    alignSub->addAction(i18n::tr(language_, "左边缘对齐 (Align Left Edges)"), controller_, &ChemCanvasController::alignSelectionLeft);
    alignSub->addAction(i18n::tr(language_, "右边缘对齐 (Align Right Edges)"), controller_, &ChemCanvasController::alignSelectionRight);
    alignSub->addAction(i18n::tr(language_, "顶边缘对齐 (Align Top Edges)"), controller_, &ChemCanvasController::alignSelectionTop);
    alignSub->addAction(i18n::tr(language_, "底边缘对齐 (Align Bottom Edges)"), controller_, &ChemCanvasController::alignSelectionBottom);
    alignSub->addSeparator();
    alignSub->addAction(i18n::tr(language_, "横向垂直居中对齐 (Ctrl+Shift+M)"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_M),
                        controller_, &ChemCanvasController::alignSelectionVerticalMiddle);
    alignSub->addAction(i18n::tr(language_, "纵向水平中心对齐"), controller_, &ChemCanvasController::alignSelectionHorizontalCenter);
    alignSub->addAction(i18n::tr(language_, "水平等间隙分布 (Distribute Horizontally)"), controller_, &ChemCanvasController::distributeSelectionHorizontally);
    alignSub->addAction(i18n::tr(language_, "垂直等间隙分布 (Distribute Vertically)"), controller_, &ChemCanvasController::distributeSelectionVertically);
    structMenu->addSeparator();
    structMenu->addAction(i18n::tr(language_, "由结构生成 IUPAC 系统命名标签 (Ctrl+N)"), QKeySequence(Qt::CTRL | Qt::Key_N),
                          this, &MainWindow::onGenerateIupacCaptionBelowSelection);
    structMenu->addAction(i18n::tr(language_, "由 SMILES 或 IUPAC 英文名生成结构..."), this, &MainWindow::onImportSmilesPrompt);
    structMenu->addAction(i18n::tr(language_, "二维分子模板库与交互接点接枝 (25 类 / 372 结构)..."), this, &MainWindow::onOpenChemDoodleTemplatesDialog);
    structMenu->addAction(i18n::tr(language_, "加载期刊排版预设 (内置 14 套 / .cds)..."), this, &MainWindow::onImportChemDoodleCdsStyle);

    QMenu* viewMenu = menuBar()->addMenu(i18n::tr(language_, "页面与视图 (&V)"));
    drawerAction_ = viewMenu->addAction(i18n::tr(language_, "显示右侧快捷栏"));
    drawerAction_->setObjectName(QStringLiteral("toggleRightDrawerAction"));
    drawerAction_->setCheckable(true);
    const QVariant preference = uiSettings().value("ui/rightDrawerVisible");
    if (preference.isValid()) drawerPreference_ = preference.toBool();
    connect(drawerAction_, &QAction::triggered, this, [this](bool visible) {
        // Opening the drawer in Split View pins it open. Opening it at desktop width
        // restores automatic collapse on the next narrow resize.
        auto settings = uiSettings();
        if (visible && width() >= 1100) {
            drawerPreference_.reset();
            settings.remove("ui/rightDrawerVisible");
        } else {
            drawerPreference_ = visible;
            settings.setValue("ui/rightDrawerVisible", visible);
        }
        updateRightDrawer();
    });
    viewMenu->addSeparator();
    viewMenu->addAction(i18n::tr(language_, "恢复 100% 实际尺寸 (F5)"), QKeySequence(Qt::Key_F5), this, [this]() { controller_->setZoom(1.0f); });
    viewMenu->addAction(i18n::tr(language_, "适配整页视图 (F6)"), QKeySequence(Qt::Key_F6), this, [this]() { controller_->fitPageInView(vulkanContainer_->size()); });
    viewMenu->addSeparator();
    actAddPageRight_ = viewMenu->addAction(i18n::tr(language_, "向右增添页面 (横向扩展)"), this, &MainWindow::onAddPageRight);
    actRemovePageRight_ = viewMenu->addAction(i18n::tr(language_, "减少右侧页面 (横向缩减)"), this, &MainWindow::onRemovePageRight);
    actAddPageBelow_ = viewMenu->addAction(i18n::tr(language_, "向下增添页面 (纵向扩展)"), this, &MainWindow::onAddPageBelow);
    actRemovePageBelow_ = viewMenu->addAction(i18n::tr(language_, "减少下方页面 (纵向缩减)"), this, &MainWindow::onRemovePageBelow);
    viewMenu->addAction(i18n::tr(language_, "切换 A4 纸张横纵方向"), this, [this]() {
        controller_->pushPageGridUndoState();
        controller_->pages().toggleOrientation();
        controller_->fitPageInView(canvasStack_->size());
        updatePageControlsState();
    });

    windowMenu_ = menuBar()->addMenu(i18n::tr(language_, "窗口 (&W)"));
    connect(windowMenu_, &QMenu::aboutToShow, this, &MainWindow::rebuildWindowMenu);
    rebuildWindowMenu();

    QMenu* helpMenu = menuBar()->addMenu(i18n::tr(language_, "帮助 (&H)"));
    helpMenu->addAction(i18n::tr(language_, "检查更新…"), this, &MainWindow::onCheckForUpdatesManual);
    helpMenu->addSeparator();
    helpMenu->addAction(i18n::tr(language_, "关于 JChemDraft (About)..."), this, [this]() {
        QMessageBox box(this);
        box.setWindowTitle(i18n::tr(language_, "关于 JChemDraft"));
        box.setIconPixmap(QPixmap(QStringLiteral(":/icons/jchemdraft_256.png")).scaled(72, 72, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        box.setTextFormat(Qt::RichText);
        box.setText(
            i18n::tr(language_, "<div style='font-size:11pt; font-weight:700; color:#0F172A;'>JChemDraft %1</div>"
            "<div style='color:#475569; margin-top:4px;'>出版级化学结构、反应机理与实验图谱绘图工作室</div>"
            "<div style='margin-top:8px; color:#1E293B;'>"
            "<b>作者 (Author):</b> Jimmy Chen<br>"
            "<b>许可协议:</b> Copyright &copy; 2026 Jimmy Chen. GNU GPL-3.0-or-later."
            "</div>").arg(QStringLiteral(JCHEMDRAFT_VERSION_STRING)));
        box.exec();
    });
}

void MainWindow::showSettings() {
    const auto saved3DColors = gpu3d::Mol3DColorPreferences::instance().snapshot();

    QDialog dialog(this);
    dialog.setWindowTitle(i18n::tr(language_, "设置… / Settings"));
    dialog.setMinimumWidth(560);
    auto* rootLay = new QVBoxLayout(&dialog);
    rootLay->setSpacing(10);

    auto* prefsTabs = new QTabWidget(&dialog);
    auto* generalPage = new QWidget(prefsTabs);
    auto* layout = new QVBoxLayout(generalPage);
    layout->setSpacing(10);

    // 1. Language Group
    auto* langGroup = new QGroupBox(i18n::tr(language_, "界面语言 / Language"), generalPage);
    auto* langLay = new QVBoxLayout(langGroup);
    QButtonGroup choices(&dialog);
    using Preference = i18n::LanguagePreference;
    auto choice = [&](Preference value, const QString& label) {
        auto* button = new QRadioButton(label, langGroup);
        choices.addButton(button, int(value));
        button->setChecked(value == i18n::preference());
        langLay->addWidget(button);
    };
    choice(Preference::System, i18n::tr(language_, "跟随系统 / Follow system"));
    choice(Preference::Chinese, i18n::tr(language_, "中文 / Chinese"));
    choice(Preference::English, i18n::tr(language_, "英文 / English"));
    layout->addWidget(langGroup);

    // 2. Software Updates Group (non-hardcoded GitHub Releases API + Chinese proxy guidance)
    auto* updGroup = new QGroupBox(i18n::tr(language_, "软件更新"), generalPage);
    auto* updLay = new QVBoxLayout(updGroup);
    updLay->setSpacing(6);

    auto* autoCheckBox = new QCheckBox(i18n::tr(language_, "启动时自动检查版本更新"), updGroup);
    autoCheckBox->setChecked(UpdateChecker::autoCheckEnabled());
    updLay->addWidget(autoCheckBox);

    auto* apiRow = new QHBoxLayout();
    auto* apiLabel = new QLabel(i18n::tr(language_, "更新接口 URL:"), updGroup);
    auto* apiEdit = new QLineEdit(updGroup);
    apiEdit->setText(UpdateChecker::configuredApiUrl());
    apiEdit->setPlaceholderText(UpdateChecker::defaultApiUrl());
    auto* btnResetApi = new QPushButton(i18n::tr(language_, "恢复默认"), updGroup);
    connect(btnResetApi, &QPushButton::clicked, &dialog, [apiEdit]() {
        apiEdit->clear();
    });
    apiRow->addWidget(apiLabel);
    apiRow->addWidget(apiEdit, 1);
    apiRow->addWidget(btnResetApi);
    updLay->addLayout(apiRow);

    auto* checkRow = new QHBoxLayout();
    auto* btnCheckNow = new QPushButton(i18n::tr(language_, "立即检查更新"), updGroup);
    auto* statusLbl = new QLabel(
        i18n::tr(language_, "当前版本: v%1").arg(QStringLiteral(JCHEMDRAFT_VERSION_STRING)), updGroup);
    statusLbl->setTextFormat(Qt::PlainText);
    statusLbl->setWordWrap(true);
    statusLbl->setStyleSheet("color:#475569; font-size:8.4pt;");
    checkRow->addWidget(btnCheckNow);
    checkRow->addWidget(statusLbl, 1);
    updLay->addLayout(checkRow);

    auto* proxyHintLbl = new QLabel(
        i18n::tr(language_, "默认使用 GitHub Releases 接口（可在上方自定义镜像地址）。如果检查失败或超时，请科学上网。"),
        updGroup);
    proxyHintLbl->setWordWrap(true);
    proxyHintLbl->setStyleSheet("color:#64748B; font-size:8.1pt;");
    updLay->addWidget(proxyHintLbl);
    layout->addWidget(updGroup);

    QPointer<QPushButton> btnPtr(btnCheckNow);
    QPointer<QLabel> statusPtr(statusLbl);
    QPointer<QDialog> dlgPtr(&dialog);

    QMetaObject::Connection finishConn = connect(updateChecker_, &UpdateChecker::checkFinished, &dialog,
        [this, btnPtr, statusPtr, dlgPtr](const UpdateCheckResult& res) {
            if (settingsUpdateReqId_ == 0 || res.requestId != settingsUpdateReqId_) return;
            settingsUpdateReqId_ = 0;
            if (btnPtr) btnPtr->setEnabled(true);
            if (!dlgPtr) return;
            if (statusPtr) {
                switch (res.status) {
                    case UpdateCheckStatus::UpToDate:
                        statusPtr->setText(i18n::tr(language_, "当前已是最新版本 (v%1)").arg(res.currentVersion));
                        break;
                    case UpdateCheckStatus::UpdateAvailable:
                        statusPtr->setText(i18n::tr(language_, "发现新版本: v%1").arg(res.latestVersion));
                        break;
                    case UpdateCheckStatus::TimedOut:
                    case UpdateCheckStatus::NetworkError:
                        statusPtr->setText(i18n::tr(language_, "检查失败或超时（如果检查失败或超时，请科学上网）"));
                        break;
                    case UpdateCheckStatus::InvalidEndpoint:
                        statusPtr->setText(i18n::tr(language_, "更新接口地址无效（仅支持安全的 HTTPS 地址）"));
                        break;
                    case UpdateCheckStatus::ParseError:
                        statusPtr->setText(i18n::tr(language_, "无法解析更新服务器返回的数据"));
                        break;
                }
            }
            if (res.status == UpdateCheckStatus::UpdateAvailable) {
                presentUpdateCheckResult(res);
            }
        });

    connect(btnCheckNow, &QPushButton::clicked, &dialog, [this, apiEdit, statusLbl, btnCheckNow]() {
        const QString overrideUrl = apiEdit->text().trimmed();
        const QString effectiveUrl = overrideUrl.isEmpty() ? UpdateChecker::defaultApiUrl() : overrideUrl;
        if (!UpdateChecker::isValidApiEndpointUrl(QUrl(effectiveUrl))) {
            statusLbl->setText(i18n::tr(language_, "更新接口地址无效（仅支持安全的 HTTPS 地址）"));
            return;
        }
        btnCheckNow->setEnabled(false);
        statusLbl->setText(i18n::tr(language_, "正在检查最新版本…"));
        const uint64_t reqId = updateChecker_->checkForUpdates(/*interactive=*/true, effectiveUrl);
        if (reqId != 0) {
            settingsUpdateReqId_ = reqId;
        } else {
            settingsUpdateReqId_ = 0;
            btnCheckNow->setEnabled(true);
        }
    });

    // 3. External Quantum Chemistry Tools (xTB / Gaussian formchk / ORCA)
    auto* qmGroup = new QGroupBox(i18n::tr(language_, "3D 量化外部工具路径 (可选：用于直读 .chk/.gbw 与运行 xTB)"), generalPage);
    auto* qmForm = new QFormLayout(qmGroup);
    auto settingsObj = uiSettings();
    auto* xtbPathEdit = new QLineEdit(settingsObj.value("qm/xtbPath").toString(), qmGroup);
    xtbPathEdit->setPlaceholderText(QStringLiteral("xtb (GFN2-xTB / GFN-FF)"));
    auto* formchkPathEdit = new QLineEdit(settingsObj.value("qm/formchkPath").toString(), qmGroup);
    formchkPathEdit->setPlaceholderText(i18n::tr(language_, "formchk (Gaussian .chk 自动转换)"));
    auto* orca2jsonPathEdit = new QLineEdit(settingsObj.value("qm/orca2jsonPath").toString(), qmGroup);
    orca2jsonPathEdit->setPlaceholderText(i18n::tr(language_, "orca_2json (ORCA 6 .gbw 自动转换)"));
    auto* orca2mklPathEdit = new QLineEdit(settingsObj.value("qm/orca2mklPath").toString(), qmGroup);
    orca2mklPathEdit->setPlaceholderText(i18n::tr(language_, "orca_2mkl (ORCA 5/6 .gbw 自动转换)"));
    qmForm->addRow(QStringLiteral("xtb:"), xtbPathEdit);
    qmForm->addRow(QStringLiteral("formchk:"), formchkPathEdit);
    qmForm->addRow(QStringLiteral("orca_2json:"), orca2jsonPathEdit);
    qmForm->addRow(QStringLiteral("orca_2mkl:"), orca2mklPathEdit);
    layout->addWidget(qmGroup);
    layout->addStretch(1);

    prefsTabs->addTab(generalPage, i18n::tr(language_, "常规与量化工具 / General"));
    auto* colorPage = new ui3d::Mol3DColorPrefsWidget(
        gpu3d::Mol3DMaterialPreset::StudioMatte, /*persistImmediately=*/false, prefsTabs);
    prefsTabs->addTab(colorPage, i18n::tr(language_, "颜色 / Color"));
    rootLay->addWidget(prefsTabs, 1);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    rootLay->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&dialog, apiEdit, this]() {
        const QString trimmed = apiEdit->text().trimmed();
        if (!trimmed.isEmpty() && !UpdateChecker::isValidApiEndpointUrl(QUrl(trimmed))) {
            QMessageBox::warning(&dialog, i18n::tr(language_, "无效的更新接口"),
                                 i18n::tr(language_, "请输入有效的 HTTPS 更新接口地址，或留空以使用默认地址。"));
            return;
        }
        dialog.accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    const int rc = dialog.exec();
    disconnect(finishConn);
    settingsUpdateReqId_ = 0;
    if (rc != QDialog::Accepted) {
        gpu3d::Mol3DColorPreferences::instance().restoreSnapshot(saved3DColors, /*persist=*/false);
        return;
    }

    gpu3d::Mol3DColorPreferences::instance().saveToSettings();

    UpdateChecker::setAutoCheckEnabled(autoCheckBox->isChecked());
    UpdateChecker::setConfiguredApiUrl(apiEdit->text().trimmed());
    {
        auto sSave = uiSettings();
        sSave.setValue("qm/xtbPath", xtbPathEdit->text().trimmed());
        sSave.setValue("qm/formchkPath", formchkPathEdit->text().trimmed());
        sSave.setValue("qm/orca2jsonPath", orca2jsonPathEdit->text().trimmed());
        sSave.setValue("qm/orca2mklPath", orca2mklPathEdit->text().trimmed());
    }

    const auto selected = static_cast<Preference>(choices.checkedId());
    if (selected == i18n::preference()) return;
    i18n::setPreference(selected);
    const bool canRestart = canRestartWithSavedDocuments();
    for (auto* window : documentWindows()) window->showLanguageNotice(canRestart);
}

void MainWindow::dragEnterEvent(QDragEnterEvent* event) {
    if (canAcceptCanvasDropMime(event->mimeData())) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
        return;
    }
    QMainWindow::dragEnterEvent(event);
}

void MainWindow::dragMoveEvent(QDragMoveEvent* event) {
    if (canAcceptCanvasDropMime(event->mimeData())) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
        return;
    }
    QMainWindow::dragMoveEvent(event);
}

void MainWindow::dropEvent(QDropEvent* event) {
    const QMimeData* md = event->mimeData();
    if (!canAcceptCanvasDropMime(md)) {
        QMainWindow::dropEvent(event);
        return;
    }
    std::optional<QPointF> canvasPt;
    if (canvasStack_) {
        const QPointF mapped = canvasStack_->mapFrom(this, event->position());
        if (canvasStack_->rect().contains(mapped.toPoint())) {
            canvasPt = mapped;
        }
    }
    if (md->hasUrls()) {
        QList<QUrl> locals;
        for (const QUrl& u : md->urls()) {
            if (u.isLocalFile()) locals.push_back(u);
        }
        if (!locals.isEmpty()) {
            event->setDropAction(Qt::CopyAction);
            event->accept();
            handleDroppedUrls(locals, canvasPt);
            return;
        }
    }
    QByteArray raw;
    for (const char* m : {"image/png", "image/jpeg", "image/webp", "image/bmp", "image/gif"}) {
        if (md->hasFormat(QLatin1String(m))) {
            raw = md->data(QLatin1String(m));
            if (!raw.isEmpty()) break;
        }
    }
    QImage img;
    if (raw.isEmpty() && md->hasImage()) img = qvariant_cast<QImage>(md->imageData());
    if (!raw.isEmpty() || !img.isNull()) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
        handleDroppedImageData(raw, img, canvasPt);
        return;
    }
    QMainWindow::dropEvent(event);
}

void MainWindow::syncCanvasScrollBars() {
    if (!hScrollBar_ || !vScrollBar_ || !canvasStack_ || !controller_) return;
    if (scrollDragFrozen_ || hScrollBar_->isSliderDown() || vScrollBar_->isSliderDown()) return;

    const QSize vp = canvasStack_->size();
    const float ppp = std::max(0.05f, controller_->pixelsPerPt());
    const float viewW = float(std::max(1, vp.width())) / ppp;
    const float viewH = float(std::max(1, vp.height())) / ppp;
    const Vec2 cam = controller_->camTopLeftPt();

    Rect2D bounds = controller_->scrollableBoundsPt();
    bounds.include(cam);
    bounds.include({cam.x + viewW, cam.y + viewH});

    float scale = 10.0f;
    const float maxCoord = std::max({std::abs(bounds.minX), std::abs(bounds.maxX),
                                     std::abs(bounds.minY), std::abs(bounds.maxY), 1.0f});
    if (maxCoord * scale > 1.0e8f) {
        scale = std::max(0.01f, 1.0e8f / maxCoord);
    }
    lastScrollBounds_ = bounds;
    lastScrollScale_ = scale;

    auto toIntClamped = [](double v) -> int {
        return int(std::clamp(std::llround(v),
                              static_cast<long long>(std::numeric_limits<int>::min() / 2),
                              static_cast<long long>(std::numeric_limits<int>::max() / 2)));
    };

    const int minX = toIntClamped(double(bounds.minX) * double(scale));
    const int maxX = std::max(minX, toIntClamped(double(bounds.maxX - viewW) * double(scale)));
    const int pageX = std::max(1, toIntClamped(double(viewW) * double(scale)));
    const int singleX = std::max(1, toIntClamped(36.0 * double(scale)));
    const int valX = std::clamp(toIntClamped(double(cam.x) * double(scale)), minX, maxX);

    const int minY = toIntClamped(double(bounds.minY) * double(scale));
    const int maxY = std::max(minY, toIntClamped(double(bounds.maxY - viewH) * double(scale)));
    const int pageY = std::max(1, toIntClamped(double(viewH) * double(scale)));
    const int singleY = std::max(1, toIntClamped(36.0 * double(scale)));
    const int valY = std::clamp(toIntClamped(double(cam.y) * double(scale)), minY, maxY);

    QSignalBlocker blockH(hScrollBar_);
    QSignalBlocker blockV(vScrollBar_);
    hScrollBar_->setRange(minX, maxX);
    hScrollBar_->setPageStep(pageX);
    hScrollBar_->setSingleStep(singleX);
    hScrollBar_->setValue(valX);

    vScrollBar_->setRange(minY, maxY);
    vScrollBar_->setPageStep(pageY);
    vScrollBar_->setSingleStep(singleY);
    vScrollBar_->setValue(valY);
}

void MainWindow::updatePageControlsState() {
    if (!controller_) return;
    const bool canAddRight = controller_->pages().canAddColumnRight();
    const bool canAddBelow = controller_->pages().canAddRowBottom();
    const bool canRemRight = controller_->pages().canRemoveColumnRight();
    const bool canRemBelow = controller_->pages().canRemoveRowBottom();
    if (actAddPageRight_) actAddPageRight_->setEnabled(canAddRight);
    if (actAddPageBelow_) actAddPageBelow_->setEnabled(canAddBelow);
    if (btnAddPageRight_) btnAddPageRight_->setEnabled(canAddRight);
    if (btnAddPageBelow_) btnAddPageBelow_->setEnabled(canAddBelow);
    if (actRemovePageRight_) actRemovePageRight_->setEnabled(canRemRight);
    if (actRemovePageBelow_) actRemovePageBelow_->setEnabled(canRemBelow);
    if (btnRemovePageRight_) btnRemovePageRight_->setEnabled(canRemRight);
    if (btnRemovePageBelow_) btnRemovePageBelow_->setEnabled(canRemBelow);
}

void MainWindow::onAddPageRight() {
    commitActiveInlineEditor();
    if (!controller_->addPageColumnRight()) return;
    controller_->fitPageInView(canvasStack_->size());
    updatePageControlsState();
    restoreCanvasKeyboardFocus();
}

void MainWindow::onRemovePageRight() {
    commitActiveInlineEditor();
    const auto& pages = controller_->pages();
    if (pages.cols() <= 1) return;
    const Rect2D total = pages.totalDocumentRect();
    const Rect2D lastCol = pages.pageRect(0, pages.cols() - 1);
    const Rect2D strip{lastCol.minX, total.minY, total.maxX, total.maxY};
    if (controller_->graph().hasContentInRect(strip, &controller_->style())) {
        const auto ans = QMessageBox::question(
            this,
            i18n::tr(language_, "确认减少右侧页面"),
            i18n::tr(language_, "最右侧页面列中存在绘图内容。减少页面不会删除这些内容，但超出页面网格区域的对象在导出多页 PDF 或打印时将被忽略。\n\n是否继续减少右侧一列页面？"),
            QMessageBox::Yes | QMessageBox::Cancel,
            QMessageBox::Cancel);
        if (ans != QMessageBox::Yes) {
            restoreCanvasKeyboardFocus();
            return;
        }
    }
    if (!controller_->removePageColumnRight()) return;
    if (controller_->isPageFitted()) {
        controller_->fitPageInView(canvasStack_->size());
    } else {
        syncCanvasScrollBars();
    }
    updatePageControlsState();
    restoreCanvasKeyboardFocus();
}

void MainWindow::onAddPageBelow() {
    commitActiveInlineEditor();
    if (!controller_->addPageRowBottom()) return;
    controller_->fitPageInView(canvasStack_->size());
    updatePageControlsState();
    restoreCanvasKeyboardFocus();
}

void MainWindow::onRemovePageBelow() {
    commitActiveInlineEditor();
    const auto& pages = controller_->pages();
    if (pages.rows() <= 1) return;
    const Rect2D total = pages.totalDocumentRect();
    const Rect2D lastRow = pages.pageRect(pages.rows() - 1, 0);
    const Rect2D strip{total.minX, lastRow.minY, total.maxX, total.maxY};
    if (controller_->graph().hasContentInRect(strip, &controller_->style())) {
        const auto ans = QMessageBox::question(
            this,
            i18n::tr(language_, "确认减少下方页面"),
            i18n::tr(language_, "最下方页面行中存在绘图内容。减少页面不会删除这些内容，但超出页面网格区域的对象在导出多页 PDF 或打印时将被忽略。\n\n是否继续减少下方一行页面？"),
            QMessageBox::Yes | QMessageBox::Cancel,
            QMessageBox::Cancel);
        if (ans != QMessageBox::Yes) {
            restoreCanvasKeyboardFocus();
            return;
        }
    }
    if (!controller_->removePageRowBottom()) return;
    if (controller_->isPageFitted()) {
        controller_->fitPageInView(canvasStack_->size());
    } else {
        syncCanvasScrollBars();
    }
    updatePageControlsState();
    restoreCanvasKeyboardFocus();
}

void MainWindow::handleDroppedUrls(const QList<QUrl>& urls, std::optional<QPointF> canvasLocalPx) {
    commitActiveInlineEditor();
    std::optional<Vec2> baseDocPt;
    if (canvasLocalPx) {
        baseDocPt = controller_->screenToDocPt(*canvasLocalPx);
    }
    int insertedImages = 0;
    for (const QUrl& u : urls) {
        if (!u.isLocalFile()) continue;
        const QString localPath = u.toLocalFile();
        if (!QFileInfo::exists(localPath)) continue;
        const QString ext = QFileInfo(localPath).suffix().toLower();
        if (is3DOrQuantumDocumentPath(localPath)) {
            open3DOrQuantumFileInWorkbench(localPath, this);
            continue;
        }
        if (ext == QLatin1String("cdxml") || ext == QLatin1String("mol") || ext == QLatin1String("sdf")) {
            openDocumentInBestWindow(localPath, this);
            continue;
        }
        if (ext == QLatin1String("svg")) {
            QFile f(localPath);
            if (!f.open(QIODevice::ReadOnly) || f.size() > 32 * 1024 * 1024) {
                QMessageBox::warning(this, i18n::tr(language_, "插入图片失败"),
                                     i18n::tr(language_, "无法读取图片文件或文件过大（超过 32 MB）。"));
                continue;
            }
            const QByteArray bytes = f.readAll();
            if (auto xmlOpt = ClipboardCodec::extractCdxmlFromSvg(bytes)) {
                ChemGraph parsed;
                if (IoChemBridge::readCdxmlString(*xmlOpt, parsed) && parsed.hasAnyDrawableContent()) {
                    controller_->undoStack().pushState(controller_->graph());
                    const Rect2D pb = parsed.computeBounds();
                    const Vec2 target = baseDocPt.value_or(controller_->pages().pageRect(0, 0).center());
                    controller_->graph().mergeSubgraphWithSelection(parsed, target - pb.center());
                    IoChemBridge::refreshAutoCIP(controller_->graph(), controller_->style().fontSizePt);
                    emit controller_->sceneChanged();
                    if (hintLabel_) hintLabel_->setText(i18n::tr(language_, "已从 SVG 内嵌数据导入可编辑化学结构"));
                    continue;
                }
            }
            // Fallback for plain SVGs without embedded CDXML: render bounded transparent raster image.
            QSvgRenderer svgRen(bytes);
            if (svgRen.isValid()) {
                QSizeF defSz = svgRen.defaultSize();
                if (!defSz.isValid() || defSz.width() <= 0.0 || defSz.height() <= 0.0) {
                    defSz = QSizeF(512.0, 512.0);
                }
                const double longest = std::max(defSz.width(), defSz.height());
                const double scale = (longest > 2048.0)
                    ? (2048.0 / longest)
                    : (longest < 256.0
                        ? std::min(512.0 / std::max(1.0, longest), 2048.0 / std::max(1.0, longest))
                        : std::min(2.0, 2048.0 / longest));
                const int rw = std::max(1, int(std::round(defSz.width() * scale)));
                const int rh = std::max(1, int(std::round(defSz.height() * scale)));
                QImage rast(rw, rh, QImage::Format_ARGB32_Premultiplied);
                rast.fill(Qt::transparent);
                QPainter sp(&rast);
                sp.setRenderHint(QPainter::Antialiasing, true);
                svgRen.render(&sp, QRectF(0.0, 0.0, double(rw), double(rh)));
                sp.end();
                std::optional<Vec2> pt = baseDocPt;
                if (pt && insertedImages > 0) {
                    pt->x += float(insertedImages) * 18.0f;
                    pt->y += float(insertedImages) * 18.0f;
                }
                QString err;
                if (controller_->insertImageFromQImage(rast, pt, &err) != 0) {
                    ++insertedImages;
                    if (hintLabel_) {
                        hintLabel_->setText(i18n::tr(language_, "已插入图片: %1").arg(QFileInfo(localPath).fileName()));
                    }
                } else if (!err.isEmpty()) {
                    QMessageBox::warning(this, i18n::tr(language_, "插入图片失败"), err);
                }
            } else {
                QMessageBox::warning(this, i18n::tr(language_, "插入图片失败"),
                                     i18n::tr(language_, "无法解析该 SVG 文件。"));
            }
            continue;
        }
        if (ext == QLatin1String("png") || ext == QLatin1String("jpg") || ext == QLatin1String("jpeg") ||
            ext == QLatin1String("webp") || ext == QLatin1String("bmp") || ext == QLatin1String("gif") ||
            ext == QLatin1String("tif") || ext == QLatin1String("tiff")) {
            QFile f(localPath);
            if (!f.open(QIODevice::ReadOnly) || f.size() > 32 * 1024 * 1024) {
                QMessageBox::warning(this, i18n::tr(language_, "插入图片失败"),
                                     i18n::tr(language_, "无法读取图片文件或文件过大（超过 32 MB）。"));
                continue;
            }
            const QByteArray raw = f.readAll();
            std::optional<Vec2> pt = baseDocPt;
            if (pt && insertedImages > 0) {
                pt->x += float(insertedImages) * 18.0f;
                pt->y += float(insertedImages) * 18.0f;
            }
            QString err;
            if (controller_->insertImageFromBytes(raw, pt, &err) != 0) {
                ++insertedImages;
                const bool hasEmbedded = (ext == QLatin1String("png")) && ClipboardCodec::extractCdxmlFromPng(raw).has_value();
                if (hintLabel_) {
                    hintLabel_->setText(hasEmbedded
                        ? i18n::tr(language_, "已插入图片（含可编辑结构数据，双击即可原位还原编辑）")
                        : i18n::tr(language_, "已插入图片: %1").arg(QFileInfo(localPath).fileName()));
                }
            } else if (!err.isEmpty()) {
                QMessageBox::warning(this, i18n::tr(language_, "插入图片失败"), err);
            }
        }
    }
    restoreCanvasKeyboardFocus();
}

void MainWindow::handleDroppedImageData(const QByteArray& rawBytes, const QImage& img, std::optional<QPointF> canvasLocalPx) {
    commitActiveInlineEditor();
    std::optional<Vec2> docPt;
    if (canvasLocalPx) docPt = controller_->screenToDocPt(*canvasLocalPx);
    QString err;
    uint32_t iid = 0;
    if (!rawBytes.isEmpty()) {
        iid = controller_->insertImageFromBytes(rawBytes, docPt, &err);
    } else if (!img.isNull()) {
        iid = controller_->insertImageFromQImage(img, docPt, &err);
    }
    if (iid != 0) {
        const bool hasEmbedded = !rawBytes.isEmpty() && ClipboardCodec::extractCdxmlFromPng(rawBytes).has_value();
        if (hintLabel_) {
            hintLabel_->setText(hasEmbedded
                ? i18n::tr(language_, "已插入图片（含可编辑结构数据，双击即可原位还原编辑）")
                : i18n::tr(language_, "已插入图片到画布"));
        }
    } else if (!err.isEmpty()) {
        QMessageBox::warning(this, i18n::tr(language_, "插入图片失败"), err);
    }
    restoreCanvasKeyboardFocus();
}

void MainWindow::onInsertImageFromFile() {
    commitActiveInlineEditor();
    const QList<QByteArray> supported = QImageReader::supportedImageFormats();
    QStringList exts = {
        QStringLiteral("*.png"),
        QStringLiteral("*.jpg"),
        QStringLiteral("*.jpeg"),
        QStringLiteral("*.bmp"),
        QStringLiteral("*.gif"),
        QStringLiteral("*.svg")
    };
    if (supported.contains("webp")) exts << QStringLiteral("*.webp");
    if (supported.contains("tiff") || supported.contains("tif")) {
        exts << QStringLiteral("*.tif") << QStringLiteral("*.tiff");
    }
    const QString filter = QStringLiteral("%1 (%2);;%3 (*)")
        .arg(i18n::tr(language_, "图片文件"), exts.join(QLatin1Char(' ')), i18n::tr(language_, "所有文件"));
    const QString path = QFileDialog::getOpenFileName(
        this,
        i18n::tr(language_, "插入图片"),
        QString(),
        filter);
    if (path.isEmpty()) {
        restoreCanvasKeyboardFocus();
        return;
    }
    handleDroppedUrls({QUrl::fromLocalFile(path)}, std::nullopt);
}

void MainWindow::scheduleStartupUpdateCheck() {
    static bool s_startupScheduled = false;
    if (s_startupScheduled) return;
    if (!UpdateChecker::autoCheckEnabled()) return;
    if (qEnvironmentVariableIntValue("JCHEMDRAFT_DISABLE_UPDATE_CHECK") != 0) return;
    if (qEnvironmentVariableIntValue("JCHEMDRAFT_I18N_REPORT") != 0) return;
    s_startupScheduled = true;
    QPointer<MainWindow> self(this);
    QTimer::singleShot(2500, this, [self]() {
        if (!self || !self->updateChecker_) return;
        if (!UpdateChecker::autoCheckEnabled()) return;
        self->updateChecker_->checkForUpdates(/*interactive=*/false);
    });
}

void MainWindow::onCheckForUpdatesManual() {
    if (!updateChecker_) return;
    if (hintLabel_) hintLabel_->setText(i18n::tr(language_, "正在检查最新版本…"));
    settingsUpdateReqId_ = 0;
    updateChecker_->checkForUpdates(/*interactive=*/true);
}

void MainWindow::presentUpdateCheckResult(const UpdateCheckResult& result) {
    if (!result.interactive) {
        if (result.status != UpdateCheckStatus::UpdateAvailable) return;
        if (!result.latestVersion.isEmpty() && result.latestVersion == UpdateChecker::skippedVersion()) return;
    }

    if (result.status == UpdateCheckStatus::UpdateAvailable) {
        QMessageBox box(this);
        box.setTextFormat(Qt::PlainText);
        box.setWindowTitle(i18n::tr(language_, "发现新版本"));
        box.setIcon(QMessageBox::Information);
        const QString titleLine = result.releaseTitle.isEmpty()
            ? QStringLiteral("JChemDraft v%1").arg(result.latestVersion)
            : result.releaseTitle;
        box.setText(i18n::tr(language_, "发现新版本：%1\n当前版本：v%2")
                        .arg(titleLine, result.currentVersion));
        if (!result.releaseNotes.trimmed().isEmpty()) {
            QString excerpt = result.releaseNotes.trimmed();
            if (excerpt.size() > 600) excerpt = excerpt.left(600) + QStringLiteral("…");
            box.setInformativeText(excerpt);
        }
        const QUrl downloadTarget = UpdateChecker::isSafeReleaseOpenUrl(result.releasePageUrl)
            ? result.releasePageUrl
            : (UpdateChecker::isSafeReleaseOpenUrl(result.directDownloadUrl) ? result.directDownloadUrl : QUrl{});
        QPushButton* btnDownload = nullptr;
        if (downloadTarget.isValid()) {
            btnDownload = box.addButton(i18n::tr(language_, "前往下载页"), QMessageBox::AcceptRole);
        }
        auto* btnSkip = box.addButton(i18n::tr(language_, "跳过此版本"), QMessageBox::DestructiveRole);
        box.addButton(i18n::tr(language_, "稍后提醒"), QMessageBox::RejectRole);
        box.exec();
        if (btnDownload && box.clickedButton() == btnDownload) {
            QDesktopServices::openUrl(downloadTarget);
        } else if (box.clickedButton() == btnSkip && !result.latestVersion.isEmpty()) {
            UpdateChecker::setSkippedVersion(result.latestVersion);
        }
        return;
    }

    if (result.status == UpdateCheckStatus::UpToDate) {
        if (hintLabel_) hintLabel_->setText(i18n::tr(language_, "当前已是最新版本 (v%1)").arg(result.currentVersion));
        QMessageBox::information(this,
                                 i18n::tr(language_, "检查更新"),
                                 i18n::tr(language_, "当前已是最新版本 (v%1)。").arg(result.currentVersion));
        return;
    }

    if (result.status == UpdateCheckStatus::TimedOut || result.status == UpdateCheckStatus::NetworkError) {
        if (hintLabel_) hintLabel_->setText(i18n::tr(language_, "检查更新失败或超时（如果检查失败或超时，请科学上网）"));
        QString msg = i18n::tr(language_, "检查更新失败或连接超时。\n\n如果检查失败或超时，请科学上网。");
        if (!result.errorDetail.isEmpty()) {
            msg += QStringLiteral("\n\n") + i18n::tr(language_, "详细信息: %1").arg(result.errorDetail);
        }
        QMessageBox::warning(this, i18n::tr(language_, "检查更新失败"), msg);
        return;
    }

    if (result.status == UpdateCheckStatus::InvalidEndpoint) {
        QMessageBox::warning(this, i18n::tr(language_, "检查更新失败"),
                             i18n::tr(language_, "更新接口地址无效（仅支持安全的 HTTPS 地址）。"));
        return;
    }

    QMessageBox::warning(this, i18n::tr(language_, "检查更新失败"),
                         i18n::tr(language_, "无法解析更新服务器返回的版本数据。"));
}

bool MainWindow::canRestartWithSavedDocuments() {
    for (auto* window : documentWindows()) {
        if (window->inlineEditor_->isEditing() || window->controller_->hasUncommittedDrawing() ||
            window->documentDigest() != window->savedDigest_) return false;
    }
    return true;
}

void MainWindow::showLanguageNotice(bool canRestart) {
    if (languageNotice_) languageNotice_->close();
    auto* box = new QMessageBox(QMessageBox::Information, i18n::tr("界面语言 / Language"),
                                i18n::tr("新语言将应用于新窗口，并在重启后生效。"), QMessageBox::Ok, this);
    languageNotice_ = box;
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->setWindowModality(Qt::NonModal);
    box->setEscapeButton(box->button(QMessageBox::Ok));
    if (canRestart) {
        auto* restart = box->addButton(i18n::tr("立即重启"), QMessageBox::ActionRole);
        // Let the message box finish closing before asking Qt to close every window.
        connect(restart, &QPushButton::clicked, this, [this] {
            if (!canRestartWithSavedDocuments()) {
                showLanguageNotice(false);
                return;
            }
            if (QProcess::startDetached(QCoreApplication::applicationFilePath(), QStringList{}))
                QApplication::closeAllWindows();
            else
                hintLabel_->setText(i18n::tr("无法重新启动应用程序。"));
        }, Qt::QueuedConnection);
    } else {
        box->setInformativeText(i18n::tr("请先保存所有文档，再重新启动应用程序。"));
    }
    box->show();
}

QWidget* MainWindow::buildTopStudioBars() {
    auto* container = new QWidget(this);
    container->setObjectName("topStudioContainer");
    container->setStyleSheet("QWidget#topStudioContainer { background-color: #FFFFFF; border-bottom: 1px solid #EAEEF4; } QWidget#studioGroup { background: transparent; }");

    auto* vbox = new QVBoxLayout(container);
    vbox->setContentsMargins(10, 5, 10, 5);
    vbox->setSpacing(4);

    auto makeSep = [&]() {
        auto* line = new QFrame(container);
        line->setFrameShape(QFrame::VLine);
        line->setFixedWidth(1);
        line->setFixedHeight(18);
        line->setStyleSheet("background-color: #E2E8F0; border: none;");
        return line;
    };

    auto makeFieldLabel = [&](const QString& txt) {
        auto* lbl = new QLabel(txt, container);
        lbl->setStyleSheet("color: #64748B; font-size: 8.6pt; background: transparent;");
        return lbl;
    };

    // ========================================================================
    // ROW 1 (TOP-LEFT): Start/End Arrowheads, Stroke Pattern, Width, Ink Color & Fluorescent Marker!
    // ========================================================================
    auto* row1 = new FlowLayout;
    auto* group = row1->addGroup();
    group->addWidget(makeFieldLabel(i18n::tr(language_, "起点箭头")));
    startArrowCombo_ = new QComboBox(container);
    startArrowCombo_->setFocusPolicy(Qt::NoFocus);
    startArrowCombo_->addItems({
        i18n::tr(language_, "无 (None)"), i18n::tr(language_, "← 实心燕尾"), i18n::tr(language_, "↽ 左鱼钩(1e⁻)"),
        i18n::tr(language_, "↾ 右鱼钩(1e⁻)"), i18n::tr(language_, "⇐ 空心三角"), i18n::tr(language_, "< 折线箭头"),
        i18n::tr(language_, "◀ 实心三角")
    });
    connect(startArrowCombo_, &QComboBox::currentIndexChanged, this, [this](int idx) {
        if (!updatingStrokeUi_) controller_->setActiveStartArrowTip(static_cast<ArrowTipStyle>(idx));
        restoreCanvasKeyboardFocus();
    });
    group->addWidget(startArrowCombo_);

    group = row1->addGroup();
    group->addWidget(makeFieldLabel(i18n::tr(language_, "线型")));
    strokePatternCombo_ = new QComboBox(container);
    strokePatternCombo_->setFocusPolicy(Qt::NoFocus);
    strokePatternCombo_->addItems({
        i18n::tr(language_, "——— 实线"), i18n::tr(language_, "- - - 虚线"), i18n::tr(language_, "· · · 点线"),
        i18n::tr(language_, "~~~ 波浪线"), i18n::tr(language_, "⋀⋁⋀ 锯齿线"), i18n::tr(language_, "—✕— 禁阻叉"),
        i18n::tr(language_, "—//— 双斜杠")
    });
    connect(strokePatternCombo_, &QComboBox::currentIndexChanged, this, [this](int idx) {
        if (!updatingStrokeUi_) controller_->setActiveStrokePattern(static_cast<StrokePattern>(idx));
        restoreCanvasKeyboardFocus();
    });
    group->addWidget(strokePatternCombo_);

    group = row1->addGroup();
    group->addWidget(makeFieldLabel(i18n::tr(language_, "末端箭头")));
    endArrowCombo_ = new QComboBox(container);
    endArrowCombo_->setFocusPolicy(Qt::NoFocus);
    endArrowCombo_->addItems({
        i18n::tr(language_, "无 (None)"), i18n::tr(language_, "→ 实心燕尾"), i18n::tr(language_, "⇀ 左鱼钩(1e⁻)"),
        i18n::tr(language_, "⇁ 右鱼钩(1e⁻)"), i18n::tr(language_, "⇒ 空心三角"), i18n::tr(language_, "> 折线箭头"),
        i18n::tr(language_, "▶ 实心三角")
    });
    connect(endArrowCombo_, &QComboBox::currentIndexChanged, this, [this](int idx) {
        if (!updatingStrokeUi_) controller_->setActiveEndArrowTip(static_cast<ArrowTipStyle>(idx));
        restoreCanvasKeyboardFocus();
    });
    group->addWidget(endArrowCombo_);

    group = row1->addGroup();
    group->addWidget(makeFieldLabel(i18n::tr(language_, "箭头大小")));
    arrowHeadScaleSpin_ = new QDoubleSpinBox(container);
    arrowHeadScaleSpin_->setMaximumWidth(72);
    arrowHeadScaleSpin_->setFocusPolicy(Qt::ClickFocus);
    arrowHeadScaleSpin_->setRange(0.35, 4.50);
    arrowHeadScaleSpin_->setSingleStep(0.10);
    arrowHeadScaleSpin_->setDecimals(2);
    arrowHeadScaleSpin_->setValue(1.00);
    arrowHeadScaleSpin_->setSuffix(" ×");
    arrowHeadScaleSpin_->setToolTip(i18n::tr(language_, "调整选中或新建箭头的头部缩放倍数（亦可选中箭头后直接拖拽箭头绿色翼尖手柄无级放大缩小！）"));
    connect(arrowHeadScaleSpin_, &QDoubleSpinBox::valueChanged, this, [this](double v) {
        if (!updatingStrokeUi_ && !updatingStyleUi_) controller_->setSelectionOrGlobalArrowHeadScale(float(v));
    });
    group->addWidget(arrowHeadScaleSpin_);


    group = row1->addGroup();
    group->addWidget(makeSep());
    group->addWidget(makeFieldLabel(i18n::tr(language_, "粗细")));
    auto* btnThin = new QPushButton("−", container);
    btnThin->setFixedSize(22, 24);
    btnThin->setFocusPolicy(Qt::NoFocus);
    btnThin->setStyleSheet("QPushButton { padding: 0px; font-weight: 600; color: #475569; }");
    group->addWidget(btnThin);

    lineWidthSpin_ = new QDoubleSpinBox(container);
    lineWidthSpin_->setMaximumWidth(61);
    lineWidthSpin_->setFocusPolicy(Qt::ClickFocus);
    lineWidthSpin_->setButtonSymbols(QAbstractSpinBox::NoButtons);
    lineWidthSpin_->setRange(0.15, 6.00);
    lineWidthSpin_->setSingleStep(0.05);
    lineWidthSpin_->setDecimals(2);
    lineWidthSpin_->setSuffix(" pt");
    connect(lineWidthSpin_, &QDoubleSpinBox::valueChanged, this, [this](double v) {
        if (!updatingStrokeUi_ && !updatingStyleUi_) controller_->setSelectionOrGlobalLineWidth(float(v));
    });
    group->addWidget(lineWidthSpin_);

    auto* btnThick = new QPushButton("+", container);
    btnThick->setFixedSize(22, 24);
    btnThick->setFocusPolicy(Qt::NoFocus);
    btnThick->setStyleSheet("QPushButton { padding: 0px; font-weight: 600; color: #475569; }");
    group->addWidget(btnThick);

    connect(btnThin, &QPushButton::clicked, this, [this]() {
        lineWidthSpin_->setValue(std::max(0.15, lineWidthSpin_->value() - 0.10));
        restoreCanvasKeyboardFocus();
    });
    connect(btnThick, &QPushButton::clicked, this, [this]() {
        lineWidthSpin_->setValue(std::min(6.00, lineWidthSpin_->value() + 0.10));
        restoreCanvasKeyboardFocus();
    });


    group = row1->addGroup();
    group->addWidget(makeSep());
    group->setSpacing(3);
    group->addWidget(makeFieldLabel(i18n::tr(language_, "墨色")));
    const uint32_t quickHex[6] = {0x111111, 0xDC2626, 0x2563EB, 0x059669, 0x7C3AED, 0xD97706};
    for (int i = 0; i < 6; ++i) {
        auto* cbtn = new QPushButton(container);
        cbtn->setFixedSize(18, 18);
        cbtn->setFocusPolicy(Qt::NoFocus);
        QColor qc(quickHex[i]);
        cbtn->setStyleSheet(QString(
            "QPushButton { background-color:%1; border:1px solid rgba(15,23,42,36); border-radius:5px; padding:0px; }"
            "QPushButton:hover { border:1.5px solid #0F172A; }").arg(qc.name()));
        uint32_t hx = quickHex[i];
        connect(cbtn, &QPushButton::clicked, this, [this, hx, qc]() {
            ColorRGBA col = ColorRGBA::fromHex(hx);
            inkColorBtn_->setIcon(VectorIconFactory::makeColorDotIcon(qc));
            if (inlineEditor_ && inlineEditor_->isEditing()) {
                inlineEditor_->applyInkColor(col);
                return;
            }
            controller_->setActiveInkColor(col);
            restoreCanvasKeyboardFocus();
        });
        group->addWidget(cbtn);
    }

    const QString ghostChipStyle =
        "QPushButton { background-color:#F8FAFC; color:#334155; font-weight:500; border:1px solid #E2E8F0; border-radius:6px; padding:2px 5px; }"
        "QPushButton:hover { background-color:#F1F5F9; color:#0F172A; border-color:#CBD5E1; }";

    inkColorBtn_ = new QPushButton(i18n::tr(language_, "自选色"), container);
    inkColorBtn_->setFocusPolicy(Qt::NoFocus);
    inkColorBtn_->setFixedHeight(24);
    inkColorBtn_->setIcon(VectorIconFactory::makeColorDotIcon(QColor(0x11, 0x11, 0x11)));
    inkColorBtn_->setIconSize(QSize(13, 13));
    inkColorBtn_->setStyleSheet(ghostChipStyle);
    connect(inkColorBtn_, &QPushButton::clicked, this, [this]() {
        ColorRGBA cur = controller_->activeInkColor();
        QColor chosen = QColorDialog::getColor(QColor::fromRgbF(cur.r, cur.g, cur.b), this, i18n::tr(language_, "选择线条/原子/文字颜色"));
        if (chosen.isValid()) {
            ColorRGBA nc{float(chosen.redF()), float(chosen.greenF()), float(chosen.blueF()), 1.0f};
            inkColorBtn_->setIcon(VectorIconFactory::makeColorDotIcon(chosen));
            if (inlineEditor_ && inlineEditor_->isEditing()) {
                inlineEditor_->applyInkColor(nc);
                return;
            }
            controller_->setActiveInkColor(nc);
        }
        restoreCanvasKeyboardFocus();
    });
    group->addWidget(inkColorBtn_);


    // Fluorescent Marker Swatches right in Top Studio Bar!
    group = row1->addGroup();
    group->addWidget(makeSep());
    group->setSpacing(3);
    group->addWidget(makeFieldLabel(i18n::tr(language_, "荧光高亮")));
    const uint32_t glowHex[5] = {0xFDE047, 0x7DD3FC, 0x86EFAC, 0xFDA4AF, 0xD8B4FE};
    const QString glowTips[5] = {
        i18n::tr(language_, "荧光柠檬黄"), i18n::tr(language_, "荧光冰蓝"), i18n::tr(language_, "荧光薄荷绿"),
        i18n::tr(language_, "荧光珊瑚粉"), i18n::tr(language_, "荧光薰衣紫")
    };
    for (int i = 0; i < 5; ++i) {
        auto* gbtn = new QPushButton(container);
        gbtn->setFixedSize(18, 18);
        gbtn->setFocusPolicy(Qt::NoFocus);
        gbtn->setToolTip(i18n::tr(language_, "%1：选中分子后点击直接高亮骨架/原子名，或切换为荧光笔涂抹").arg(glowTips[i]));
        QColor qc(glowHex[i]);
        gbtn->setStyleSheet(QString(
            "QPushButton { background-color:%1; border:1px solid rgba(15,23,42,38); border-radius:9px; padding:0px; }"
            "QPushButton:hover { border:1.5px solid #334155; }").arg(qc.name()));
        uint32_t hx = glowHex[i];
        connect(gbtn, &QPushButton::clicked, this, [this, hx, qc]() {
            bool hadSel = !controller_->overlay().sel.atoms.empty() || !controller_->overlay().sel.bonds.empty();
            controller_->setActiveHighlightColor(ColorRGBA::fromHex(hx, 0.56f), true);
            customGlowBtn_->setIcon(VectorIconFactory::makeColorDotIcon(qc, true));
            if (!hadSel) controller_->setActiveTool(ActiveTool::HighlightMarker);
            restoreCanvasKeyboardFocus();
        });
        group->addWidget(gbtn);
    }
    customGlowBtn_ = new QPushButton(i18n::tr(language_, "自选荧光"), container);
    customGlowBtn_->setFocusPolicy(Qt::NoFocus);
    customGlowBtn_->setFixedHeight(24);
    customGlowBtn_->setIcon(VectorIconFactory::makeColorDotIcon(QColor(0xFD, 0xE0, 0x47), true));
    customGlowBtn_->setIconSize(QSize(14, 14));
    customGlowBtn_->setStyleSheet(ghostChipStyle);
    connect(customGlowBtn_, &QPushButton::clicked, this, [this]() {
        ColorRGBA cur = controller_->activeHighlightColor();
        QColor initCol = QColor::fromRgbF(cur.r, cur.g, cur.b, std::clamp(cur.a, 0.35f, 0.85f));
        QColor chosen = QColorDialog::getColor(initCol, this, i18n::tr(language_, "选择自定义荧光高亮色"), QColorDialog::ShowAlphaChannel);
        if (chosen.isValid()) {
            float alpha = (chosen.alpha() >= 250) ? 0.54f : std::clamp(float(chosen.alphaF()), 0.20f, 0.88f);
            bool hadSel = !controller_->overlay().sel.atoms.empty() || !controller_->overlay().sel.bonds.empty();
            controller_->setActiveHighlightColor({float(chosen.redF()), float(chosen.greenF()), float(chosen.blueF()), alpha}, true);
            customGlowBtn_->setIcon(VectorIconFactory::makeColorDotIcon(chosen, true));
            if (!hadSel) controller_->setActiveTool(ActiveTool::HighlightMarker);
        }
        restoreCanvasKeyboardFocus();
    });
    group->addWidget(customGlowBtn_);

    auto* btnClearGlow = new QPushButton(i18n::tr(language_, "消荧光"), container);
    btnClearGlow->setFocusPolicy(Qt::NoFocus);
    btnClearGlow->setFixedHeight(24);
    btnClearGlow->setToolTip(i18n::tr(language_, "清除选中区域（或全部）的荧光高亮"));
    btnClearGlow->setStyleSheet(
        "QPushButton { background-color:transparent; color:#64748B; font-weight:500; border:1px solid transparent; border-radius:6px; padding:2px 7px; }"
        "QPushButton:hover { background-color:#FEF2F2; color:#DC2626; border-color:#FECACA; }");
    connect(btnClearGlow, &QPushButton::clicked, this, [this]() {
        controller_->clearHighlightOnSelection();
        restoreCanvasKeyboardFocus();
    });
    group->addWidget(btnClearGlow);

    vbox->addLayout(row1);

    // ========================================================================
    // ROW 2: Local Typography (Font / Size / B / I / X₂ / X² / Auto-Subscript) | Style & Bond Length | Copy As & Export
    // ========================================================================
    auto* row2 = new FlowLayout;
    group = row2->addGroup();
    group->addWidget(makeFieldLabel(i18n::tr(language_, "字体")));
    fontCombo_ = new QFontComboBox(container);
    fontCombo_->setFocusPolicy(Qt::NoFocus);
    fontCombo_->setMaximumWidth(148);
    connect(fontCombo_, &QFontComboBox::currentFontChanged, this, [this](const QFont& f) {
        if (updatingStyleUi_) return;
        if (inlineEditor_ && inlineEditor_->isEditing()) {
            inlineEditor_->applyFontFamily(f.family());
            return;
        }
        controller_->setSelectionFontFamily(f.family().toStdString());
        restoreCanvasKeyboardFocus();
    });
    group->addWidget(fontCombo_);

    group = row2->addGroup();
    group->addWidget(makeFieldLabel(i18n::tr(language_, "字号")));
    fontSizeSpin_ = new QDoubleSpinBox(container);
    fontSizeSpin_->setMaximumWidth(76);
    fontSizeSpin_->setFocusPolicy(Qt::ClickFocus);
    fontSizeSpin_->setRange(4.0, 48.0);
    fontSizeSpin_->setSingleStep(0.5);
    fontSizeSpin_->setDecimals(1);
    fontSizeSpin_->setSuffix(" pt");
    fontSizeSpin_->setToolTip(i18n::tr(language_, "调整当前选中原子、文本框、反应条件、电荷符号(⊕)或轨道的大小"));
    connect(fontSizeSpin_, &QDoubleSpinBox::valueChanged, this, [this](double v) {
        if (!updatingStyleUi_) {
            if (inlineEditor_ && inlineEditor_->isEditing()) {
                inlineEditor_->applyFontSizePt(float(v));
                return;
            }
            controller_->setSelectionFontSizeOrScale(float(v));
        }
    });
    group->addWidget(fontSizeSpin_);

    group = row2->addGroup();
    btnBold_ = new QToolButton(container);
    btnBold_->setText("B");
    btnBold_->setCheckable(true);
    btnBold_->setFocusPolicy(Qt::NoFocus);
    btnBold_->setFixedSize(26, 24);
    btnBold_->setStyleSheet("padding:0px; font-weight:700;");
    btnBold_->setToolTip(i18n::tr(language_, "加粗 (Ctrl+B)"));
    connect(btnBold_, &QToolButton::clicked, this, [this]() {
        if (inlineEditor_ && inlineEditor_->isEditing()) {
            inlineEditor_->toggleBoldFormat();
            return;
        }
        controller_->toggleSelectionBold();
        restoreCanvasKeyboardFocus();
    });
    group->addWidget(btnBold_);

    btnItalic_ = new QToolButton(container);
    btnItalic_->setText("I");
    btnItalic_->setCheckable(true);
    btnItalic_->setFocusPolicy(Qt::NoFocus);
    btnItalic_->setFixedSize(26, 24);
    btnItalic_->setStyleSheet("padding:0px; font-style:italic; font-family:serif; font-weight:600;");
    btnItalic_->setToolTip(i18n::tr(language_, "斜体 (Ctrl+I)"));
    connect(btnItalic_, &QToolButton::clicked, this, [this]() {
        if (inlineEditor_ && inlineEditor_->isEditing()) {
            inlineEditor_->toggleItalicFormat();
            return;
        }
        controller_->toggleSelectionItalic();
        restoreCanvasKeyboardFocus();
    });
    group->addWidget(btnItalic_);

    btnSubscript_ = new QToolButton(container);
    btnSubscript_->setText("X₂");
    btnSubscript_->setCheckable(true);
    btnSubscript_->setFocusPolicy(Qt::NoFocus);
    btnSubscript_->setFixedSize(30, 24);
    btnSubscript_->setStyleSheet("padding:0px;");
    btnSubscript_->setToolTip(i18n::tr(language_, "下标 (Ctrl+=)：在原位编辑框中刷选字符点击可设为局部下标，或对选中文本整体切换下标"));
    connect(btnSubscript_, &QToolButton::clicked, this, [this]() {
        if (inlineEditor_ && inlineEditor_->isEditing()) {
            inlineEditor_->toggleScriptFormat(false);
            btnSubscript_->setChecked(false);
            return;
        }
        controller_->setSelectionScriptMode(TextScriptMode::Subscript);
        restoreCanvasKeyboardFocus();
    });
    group->addWidget(btnSubscript_);

    btnSuperscript_ = new QToolButton(container);
    btnSuperscript_->setText("X²");
    btnSuperscript_->setCheckable(true);
    btnSuperscript_->setFocusPolicy(Qt::NoFocus);
    btnSuperscript_->setFixedSize(30, 24);
    btnSuperscript_->setStyleSheet("padding:0px;");
    btnSuperscript_->setToolTip(i18n::tr(language_, "上标 (Ctrl+Shift+=)：在原位编辑框中刷选字符点击可设为局部上标，或对选中文本整体切换上标"));
    connect(btnSuperscript_, &QToolButton::clicked, this, [this]() {
        if (inlineEditor_ && inlineEditor_->isEditing()) {
            inlineEditor_->toggleScriptFormat(true);
            btnSuperscript_->setChecked(false);
            return;
        }
        controller_->setSelectionScriptMode(TextScriptMode::Superscript);
        restoreCanvasKeyboardFocus();
    });
    group->addWidget(btnSuperscript_);

    group = row2->addGroup();
    autoSubCheck_ = new QCheckBox(i18n::tr(language_, "结构式数字自动下标"), container);
    autoSubCheck_->setFocusPolicy(Qt::NoFocus);
    autoSubCheck_->setChecked(true);
    autoSubCheck_->setToolTip(i18n::tr(language_, "开启后，输入化学式（如 CH3CH2OH、Pd(PPh3)4、K2CO3）自动将化学计量数字转为下标，而 80 °C、5 mol% 保持常规数字"));
    connect(autoSubCheck_, &QCheckBox::toggled, this, [this](bool checked) {
        if (!updatingStyleUi_) controller_->setAutoFormulaSubscript(checked);
        restoreCanvasKeyboardFocus();
    });
    group->addWidget(autoSubCheck_);


    group = row2->addGroup();
    group->addWidget(makeSep());
    group->addWidget(makeFieldLabel(i18n::tr(language_, "规范")));
    presetCombo_ = new QComboBox(container);
    presetCombo_->setFocusPolicy(Qt::NoFocus);
    presetCombo_->addItems({"ACS 1996 (JACS)", "RSC", "Nature", "Science", "Wiley (Angew.)"});
    connect(presetCombo_, &QComboBox::currentIndexChanged, this, [this](int idx) {
        if (updatingStyleUi_) return;
        const JournalPreset map[5] = {
            JournalPreset::ACS_1996, JournalPreset::RSC,
            JournalPreset::Nature, JournalPreset::Science, JournalPreset::Wiley
        };
        if (idx >= 0 && idx < 5) {
            controller_->applyJournalPreset(map[idx], true);
            syncUiFromStyle();
        }
        restoreCanvasKeyboardFocus();
    });
    group->addWidget(presetCombo_);

    group = row2->addGroup();
    group->addWidget(makeFieldLabel(i18n::tr(language_, "键长")));
    bondLenSpin_ = new QDoubleSpinBox(container);
    bondLenSpin_->setMaximumWidth(76);
    bondLenSpin_->setFocusPolicy(Qt::ClickFocus);
    bondLenSpin_->setRange(6.0, 48.0);
    bondLenSpin_->setDecimals(1);
    bondLenSpin_->setSuffix(" pt");
    bondLenSpin_->setToolTip(i18n::tr(language_, "选中单根键（或 2 个相连原子）时仅无损调整该键及远端取代基长度，不改动主环骨架；未选中时设置全局键长"));
    connect(bondLenSpin_, &QDoubleSpinBox::valueChanged, this, [this](double v) {
        if (!updatingStyleUi_) controller_->setSelectionOrGlobalBondLength(float(v));
    });
    group->addWidget(bondLenSpin_);

    group = row2->addGroup();
    group->addWidget(makeFieldLabel(i18n::tr(language_, "键角")));
    bondAngleSpin_ = new QDoubleSpinBox(container);
    bondAngleSpin_->setMaximumWidth(76);
    bondAngleSpin_->setFocusPolicy(Qt::ClickFocus);
    bondAngleSpin_->setRange(5.0, 179.5);
    bondAngleSpin_->setSingleStep(1.0);
    bondAngleSpin_->setDecimals(1);
    bondAngleSpin_->setValue(120.0);
    bondAngleSpin_->setSuffix("°");
    bondAngleSpin_->setEnabled(false);
    bondAngleSpin_->setToolTip(i18n::tr(language_, "按住 Shift 点选或框选相连的三个原子 A—B—C，即可实时显示并精确设定 ∠ABC 键角（自动固定大骨架一侧不动！）"));
    connect(bondAngleSpin_, &QDoubleSpinBox::valueChanged, this, [this](double v) {
        if (!updatingStyleUi_) controller_->setSelectedBondAngleDeg(float(v));
    });
    group->addWidget(bondAngleSpin_);

    group = row2->addGroup();
    snapCheck_ = new QCheckBox(i18n::tr(language_, "磁吸"), container);
    snapCheck_->setFocusPolicy(Qt::NoFocus);
    snapCheck_->setChecked(true);
    connect(snapCheck_, &QCheckBox::toggled, controller_, &ChemCanvasController::setMagneticSnapEnabled);
    group->addWidget(snapCheck_);

    group = row2->addGroup(Qt::AlignRight);

    // History pair: ← Undo / Redo → (enabled state follows the undo stack)
    auto makeHistoryBtn = [&](bool redo) {
        auto* b = new QToolButton(container);
        b->setObjectName(redo ? "btnRedo" : "btnUndo");
        b->setIcon(VectorIconFactory::makeHistoryArrowIcon(redo));
        b->setIconSize(QSize(16, 16));
        b->setFixedSize(30, 26);
        b->setFocusPolicy(Qt::NoFocus);
#if defined(__APPLE__)
        b->setToolTip(redo ? i18n::tr(language_, "重做 (⌘⇧Z)") : i18n::tr(language_, "撤销 (⌘Z)"));
#else
        b->setToolTip(redo ? i18n::tr(language_, "重做 (Ctrl+Y / Ctrl+Shift+Z)") : i18n::tr(language_, "撤销 (Ctrl+Z)"));
#endif
        b->setStyleSheet(QString(
            "QToolButton#%1 { background-color:#F8FAFC; border:1px solid #E2E8F0; border-radius:6px; padding:0; }"
            "QToolButton#%1:hover { background-color:#F1F5F9; border-color:#CBD5E1; }"
            "QToolButton#%1:pressed { background-color:#E2E8F0; }"
            "QToolButton#%1:disabled { background-color:#FFFFFF; border-color:#F1F5F9; }").arg(b->objectName()));
        connect(b, &QToolButton::clicked, this, [this, redo]() {
            commitActiveInlineEditor();
            if (redo) controller_->performRedo();
            else controller_->performUndo();
            updateUndoRedoButtons();
            restoreCanvasKeyboardFocus();
        });
        group->addWidget(b);
        return b;
    };
    btnUndo_ = makeHistoryBtn(false);
    btnRedo_ = makeHistoryBtn(true);
    group->addSpacing(6);
    updateUndoRedoButtons();

    // Minimalist Flat Action Pair: `复制为 ▾` (ghost pill, single chevron) + `导出` (modern dark-slate / indigo accent pill)
    auto* btnCopyAs = new QToolButton(container);
    btnCopyAs->setObjectName("btnCopyAs");
    btnCopyAs->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    btnCopyAs->setIcon(VectorIconFactory::makeCopyActionIcon(QColor(0x33, 0x41, 0x55)));
    btnCopyAs->setIconSize(QSize(14, 14));
    btnCopyAs->setText(i18n::tr(language_, "复制为 ▾"));
    btnCopyAs->setFixedHeight(26);
    btnCopyAs->setPopupMode(QToolButton::InstantPopup);
    btnCopyAs->setFocusPolicy(Qt::NoFocus);
    btnCopyAs->setToolTip(i18n::tr(language_, "将选中结构或整页复制为 PNG / SVG / SMILES / InChI / IUPAC 名称 / CDXML"));
    btnCopyAs->setStyleSheet(
        "QToolButton#btnCopyAs { background-color:#F8FAFC; color:#1E293B; font-weight:500; border:1px solid #E2E8F0; border-radius:6px; padding:0px 10px; }"
        "QToolButton#btnCopyAs:hover { background-color:#F1F5F9; color:#0F172A; border-color:#CBD5E1; }"
        "QToolButton#btnCopyAs::menu-indicator { image: none; width: 0px; }");
    auto* topCopyMenu = new QMenu(btnCopyAs);
    populateCopyAsMenu(topCopyMenu);
    btnCopyAs->setMenu(topCopyMenu);
    group->addWidget(btnCopyAs);

    auto* btn3DWorkbench = new QPushButton(i18n::tr(language_, "3D 建模与量子工作台"), container);
    btn3DWorkbench->setFixedHeight(26);
    btn3DWorkbench->setFocusPolicy(Qt::NoFocus);
    btn3DWorkbench->setToolTip(i18n::tr(language_, "将圈选或画布中的 2D 结构在独立 3D 建模与 Vulkan 轨道工作台中打开"));
    btn3DWorkbench->setStyleSheet(
        "QPushButton { background-color:#0284C7; color:#FFFFFF; font-weight:600; border:1px solid #0369A1; border-radius:6px; padding:0px 11px; }"
        "QPushButton:hover { background-color:#0369A1; border-color:#075985; }");
    connect(btn3DWorkbench, &QPushButton::clicked, this, &MainWindow::onOpenSelectionIn3DWorkbench);
    group->addWidget(btn3DWorkbench);

    auto* btnExport = new QPushButton(i18n::tr(language_, "导出 SVG / PDF / PNG"), container);
    btnExport->setIcon(VectorIconFactory::makeExportActionIcon(QColor(0xFF, 0xFF, 0xFF)));
    btnExport->setIconSize(QSize(14, 14));
    btnExport->setFixedHeight(26);
    btnExport->setFocusPolicy(Qt::NoFocus);
    btnExport->setToolTip(i18n::tr(language_, "导出出版级矢量图 (SVG / PDF) 或高分辨率位图 (PNG / JPG)"));
    btnExport->setStyleSheet(
        "QPushButton { background-color:#1E293B; color:#FFFFFF; font-weight:500; border:1px solid #0F172A; border-radius:6px; padding:0px 12px; }"
        "QPushButton:hover { background-color:#2563EB; border-color:#1D4ED8; }");
    connect(btnExport, &QPushButton::clicked, this, &MainWindow::onExportCustomFormat);
    group->addWidget(btnExport);

    vbox->addLayout(row2);
    return container;
}

QWidget* MainWindow::buildLeftToolPalette() {
    auto* panel = new QWidget(this);
    panel->setObjectName("leftPalette");
    panel->setStyleSheet("QWidget#leftPalette { background-color: #FFFFFF; border-right: 1px solid #EAEEF4; }");

    auto* v = new QVBoxLayout(panel);
    v->setContentsMargins(6, 5, 6, 5);
    v->setSpacing(3);

    leftToolGroup_ = new QButtonGroup(this);
    leftToolGroup_->setExclusive(true);
    connect(leftToolGroup_, &QButtonGroup::buttonClicked, this, [this](QAbstractButton*) {
        commitActiveInlineEditor();
    });

    auto makeExpBtn = [&](ToolIconId ico, const QString& tip) {
        auto* b = new ExpandableToolButton(panel);
        b->setFocusPolicy(Qt::NoFocus);
        b->setIcon(VectorIconFactory::make(ico));
        b->setToolTip(tip);
        leftToolGroup_->addButton(b);
        v->addWidget(b);
        return b;
    };

    // #0 Dedicated Hand / Pan Page Tool (`✋ 拖动页面`) right at #1 position!
    btnPan_ = makeExpBtn(ToolIconId::HandPan,
        i18n::tr(language_, "拖动页面工具（按住 Space 可临时拖页）\n• 单击原子或键选中它，拖动可调整位置；单击空白处取消选中\n• 双击原子或键选中整个片段，拖动选区可整体移动\n• 在空白处拖动或用触控板双指平移页面，捏合或 Ctrl+滚轮缩放"));
    connect(btnPan_, &QToolButton::clicked, this, [this]() { controller_->setActiveTool(ActiveTool::PanCanvas); });

    // #1 Lasso & Marquee Selection
    btnLasso_ = makeExpBtn(ToolIconId::SelectLasso,
        i18n::tr(language_, "自由套索选取 (V)\n• 完整支持选取分子、文本框、箭头、过渡态方括号、曲线与轨道！\n• 悬停任意原子直接按 1/2/3/W/H 原位插入化学键且【不切换当前工具】！"));
    connect(btnLasso_, &QToolButton::clicked, this, [this]() { controller_->setActiveTool(ActiveTool::SelectLasso); });

    btnMarquee_ = makeExpBtn(ToolIconId::SelectMarquee,
        i18n::tr(language_, "矩形方框选取 (M)\n• 完整支持框选分子、文本框、立体构型标识、箭头、方括号、圆弧、轨道与 TLC 板！"));
    connect(btnMarquee_, &QToolButton::clicked, this, [this]() { controller_->setActiveTool(ActiveTool::SelectMarquee); });

    // Prominent 3D Modeling & Quantum Workbench Launcher right below Selection!
    btnLaunch3DWorkbench_ = new QToolButton(panel);
    btnLaunch3DWorkbench_->setObjectName("btnLaunch3DWorkbench");
    btnLaunch3DWorkbench_->setFocusPolicy(Qt::NoFocus);
    btnLaunch3DWorkbench_->setCheckable(false);
    btnLaunch3DWorkbench_->setFixedSize(40, 38);
    btnLaunch3DWorkbench_->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
    btnLaunch3DWorkbench_->setIcon(VectorIconFactory::make(ToolIconId::Workbench3D, QColor(0xFF, 0xFF, 0xFF)));
    btnLaunch3DWorkbench_->setIconSize(QSize(19, 19));
    btnLaunch3DWorkbench_->setText(i18n::tr(language_, "3D建模"));
    btnLaunch3DWorkbench_->setToolTip(i18n::tr(
        language_,
        "进入 3D 分子建模与量子化学工作台\n"
        "• 圈选或绘制 2D 结构后点击：自动保留手性与顺反构型生成三维模型并在独立窗口打开\n"
        "• 空白画布点击：直接打开 3D 建模、Vulkan 轨道渲染与 Gaussian/ORCA 输入工作台"));
    btnLaunch3DWorkbench_->setStyleSheet(
        "QToolButton#btnLaunch3DWorkbench {"
        "  background-color: #0284C7; color: #FFFFFF; border: 1px solid #0369A1;"
        "  border-radius: 7px; font-size: 9px; font-weight: 700; padding: 2px 1px 1px 1px;"
        "}"
        "QToolButton#btnLaunch3DWorkbench:hover {"
        "  background-color: #0369A1; color: #FFFFFF; border: 1px solid #075985;"
        "}"
        "QToolButton#btnLaunch3DWorkbench:pressed {"
        "  background-color: #075985; color: #FFFFFF;"
        "}");
    connect(btnLaunch3DWorkbench_, &QToolButton::clicked, this, &MainWindow::onOpenSelectionIn3DWorkbench);
    v->addWidget(btnLaunch3DWorkbench_);

    // Rotate the molecular structure in 3D on the canvas.
    btnPerspective3D_ = makeExpBtn(ToolIconId::Perspective3D,
        i18n::tr(language_, "3D 透视旋转 (Ctrl+Shift+D 生成三维构象)\n"
        "拖动可旋转整个分子，或绕单键旋转取代基。\n"
        "按住 Shift 可锁定旋转轴，按 Alt+D 可切换景深着色。"));
    connect(btnPerspective3D_, &QToolButton::clicked, this, [this]() { controller_->setActiveTool(ActiveTool::Perspective3D); });

    btnEraser_ = makeExpBtn(ToolIconId::Eraser,
        i18n::tr(language_, "精准橡皮擦工具\n• 点击或按住滑过即可精准擦除原子、化学键、文本框、立体构型标识或单个 TLC 斑点！"));
    connect(btnEraser_, &QToolButton::clicked, this, [this]() { controller_->setActiveTool(ActiveTool::Eraser); });

    // #2 Fluorescent Skeleton & Atom Highlighter Marker
    btnHighlight_ = makeExpBtn(ToolIconId::HighlighterMarker,
        i18n::tr(language_, "荧光高亮笔工具\n• 按住滑过化学键骨架或原子名即可涂抹荧光高亮（按住 Alt 擦除）\n• 顶栏右侧可切换黄/蓝/绿/粉/紫荧光色"));
    connect(btnHighlight_, &QToolButton::clicked, this, [this]() { controller_->setActiveTool(ActiveTool::HighlightMarker); });

    // #3 Curve Pen Tool
    btnPen_ = makeExpBtn(ToolIconId::PenFreehand,
        i18n::tr(language_, "曲线绘笔工具 (P — 点右下角三角切换【自由曲线】或【多节点样条】)\n• 虚线/点线/波浪线自动在箭头颈部优雅裁剪，绝不穿入箭头！"));
    auto* penGrid = new IconGridPopup(2, this);
    penGrid->addTile(ToolIconId::PenFreehand, i18n::tr(language_, "自由手绘平滑曲线绘笔"), [this]() {
        btnPen_->setIcon(VectorIconFactory::make(ToolIconId::PenFreehand));
        controller_->setActiveTool(ActiveTool::PenFreehand);
    });
    penGrid->addTile(ToolIconId::PenSplineNodes, i18n::tr(language_, "多节点控制样条曲线 (双击或 Enter 结束)"), [this]() {
        btnPen_->setIcon(VectorIconFactory::make(ToolIconId::PenSplineNodes));
        controller_->setActiveTool(ActiveTool::PenControlSpline);
    });
    btnPen_->setGridPopup(penGrid);
    connect(btnPen_, &QToolButton::clicked, this, [this]() { controller_->setActiveTool(ActiveTool::PenFreehand); });

    // #4 PPT-Style Direct In-Place Text Box & Atom Label Tool
    btnAtomText_ = makeExpBtn(ToolIconId::AtomText,
        i18n::tr(language_, "画布原位文本框与原子基团输入 (T)\n"
        "• 点击空白处直接输入，选中文本框后可拖拽顶部旋转柄自由旋转任意角度！"));
    connect(btnAtomText_, &QToolButton::clicked, this, [this]() { controller_->setActiveTool(ActiveTool::AtomOrCaptionText); });

    // ========================================================================
    // PALETTE 1: Full 24 Bond Forms (`6 rows × 4 cols`)!
    // ========================================================================
    btnBond_ = makeExpBtn(ToolIconId::BondSingle,
        i18n::tr(language_, "全系列 24 种化学键工具面板 (点右下角展开 6×4 = 24 种完整键型)\n"
        "• 含零级配位点键、半键虚线、锯齿键、波浪键、单/双/三/四/五/六重键、双电子点键、配位箭头键 (→)、锯齿楔键、波浪楔键\n"
        "• 快捷键：实心锥形楔键 Ctrl+B (再按切换粗直键)，虚线锥形楔键 Ctrl+H (再按切换平行排线键)"));
    auto* bondGrid = new IconGridPopup(4, this);
    auto addBond24 = [&](const QString& tip, BondOrder ord, BondStereo st) {
        QIcon ico = VectorIconFactory::makeBondPaletteIcon(ord, st);
        bondGrid->addCustomTile(ico, tip, [this, ico, ord, st]() {
            btnBond_->setIcon(ico);
            controller_->setBondSubMode(ord, st);
        });
    };
    // Row 1
    addBond24(i18n::tr(language_, "零级键 / 氢键点线 (Zero Bond, 0 价态消耗)"), BondOrder::Zero, BondStereo::Plain);
    addBond24(i18n::tr(language_, "半单键 / 过渡态虚线键 (Half Single, 0 价态消耗) [D]"), BondOrder::Single, BondStereo::Dashed);
    addBond24(i18n::tr(language_, "锯齿共价键 (ZigZag Bond)"), BondOrder::Single, BondStereo::ZigZag);
    addBond24(i18n::tr(language_, "波浪未知立体构型键 (Wavy Bond) [Y / ~]"), BondOrder::Single, BondStereo::Wavy);
    // Row 2
    addBond24(i18n::tr(language_, "标准共价单键 (Single Bond) [1]"), BondOrder::Single, BondStereo::Plain);
    addBond24(i18n::tr(language_, "等宽平行排线直键 — 相对构型朝后 (Bold Dashed) [Ctrl+H 二次切换 / Shift+H]"), BondOrder::Single, BondStereo::HashedParallel);
    addBond24(i18n::tr(language_, "等宽粗直键 — 相对构型朝前 (Bold Single) [Ctrl+B 二次切换 / B]"), BondOrder::Single, BondStereo::Bold);
    addBond24(i18n::tr(language_, "等宽空心粗直键 (Bold Hollow)"), BondOrder::Single, BondStereo::BoldHollow);
    // Row 3
    addBond24(i18n::tr(language_, "1.5 级共振半双键 (Resonance Bond) [Shift+D]"), BondOrder::Single, BondStereo::PartialDouble);
    addBond24(i18n::tr(language_, "虚线锥形楔键 — 绝对构型朝后 (Recessed Hashed Wedge) [Ctrl+H / H]"), BondOrder::Single, BondStereo::HashedWedge);
    addBond24(i18n::tr(language_, "实心锥形楔键 — 绝对构型朝前 (Protruding Solid Wedge) [Ctrl+B / W]"), BondOrder::Single, BondStereo::SolidWedge);
    addBond24(i18n::tr(language_, "空心锥形楔键 — 相对/消旋立体键 (Hollow Wedge) [Shift+W]"), BondOrder::Single, BondStereo::HollowWedge);
    // Row 4
    addBond24(i18n::tr(language_, "标准共价双键 (Double Bond) [2]"), BondOrder::Double, BondStereo::Plain);
    addBond24(i18n::tr(language_, "双虚线离域共振键 (Double Resonance)"), BondOrder::Double, BondStereo::DoubleResonance);
    addBond24(i18n::tr(language_, "一粗一细哈沃斯环前双键 (Bold & Thin Double)"), BondOrder::Double, BondStereo::BoldAndThinDouble);
    addBond24(i18n::tr(language_, "顺反异构未知交叉双键 (Ambiguous Crossed Double)"), BondOrder::Double, BondStereo::CrossedDouble);
    // Row 5
    addBond24(i18n::tr(language_, "三重键 (Triple Bond) [3]"), BondOrder::Triple, BondStereo::Plain);
    addBond24(i18n::tr(language_, "四重金属-金属键 (Quadruple Bond, δ 键)"), BondOrder::Quadruple, BondStereo::Plain);
    addBond24(i18n::tr(language_, "五重金属-金属键 (Quintuple Bond)"), BondOrder::Quintuple, BondStereo::Plain);
    addBond24(i18n::tr(language_, "六重双金属键 (Sextuple Bond, 如 W₂ / Mo₂)"), BondOrder::Sextuple, BondStereo::Plain);
    // Row 6
    addBond24(i18n::tr(language_, "路易斯双电子共享点键 (Two-Electron Bond ••)"), BondOrder::Single, BondStereo::TwoElectronDots);
    addBond24(i18n::tr(language_, "配位共价箭头键 (Dative Coordinate Bond →, 不扣减隐式氢)"), BondOrder::Single, BondStereo::Dative);
    addBond24(i18n::tr(language_, "锥形锯齿楔键 (ZigZag Wedge)"), BondOrder::Single, BondStereo::ZigZagWedge);
    addBond24(i18n::tr(language_, "锥形波浪楔键 (Wavy Wedge)"), BondOrder::Single, BondStereo::WavyWedge);
    btnBond_->setGridPopup(bondGrid);
    btnBond_->setIcon(VectorIconFactory::makeBondPaletteIcon(BondOrder::Single, BondStereo::Plain));
    connect(btnBond_, &QToolButton::clicked, this, [this]() { controller_->setActiveTool(ActiveTool::DrawBond); });

    btnChain_ = makeExpBtn(ToolIconId::AcyclicChain,
        i18n::tr(language_, "无环长碳链拖拽计数工具 (Shift+X)\n• 按住鼠标拉出任意长度锯齿正构烷烃链，实时浮动显示碳数 C1..C32！"));
    connect(btnChain_, &QToolButton::clicked, this, [this]() { controller_->setActiveTool(ActiveTool::DrawAcyclicChain); });

    // #7 Rings + Chairs + Newman + Sawhorse + 3D Bridged Norbornane + Indole!
    btnRing_ = makeExpBtn(ToolIconId::RingBenzene,
        i18n::tr(language_, "环、椅式构象、纽曼投影与桥环模板 (点右下角展开 15 种立体与芳杂环模板！)"));
    auto* ringGrid = new IconGridPopup(3, this);
    auto addRingTile = [&](ToolIconId ico, const QString& tip, int sz, bool arom, RingTemplateKind tpl) {
        ringGrid->addTile(ico, tip, [this, ico, sz, arom, tpl]() {
            btnRing_->setIcon(VectorIconFactory::make(ico));
            controller_->setRingSubMode(sz, arom, tpl);
        });
    };
    addRingTile(ToolIconId::RingBenzene,         i18n::tr(language_, "苯环 [A] (Alt+K 切内圆)"), 6, true, RingTemplateKind::RegularPolygon);
    addRingTile(ToolIconId::RingCyclohexane,     i18n::tr(language_, "环己烷 [6]"), 6, false, RingTemplateKind::RegularPolygon);
    addRingTile(ToolIconId::RingCyclopentane,    i18n::tr(language_, "环戊烷 [5]"), 5, false, RingTemplateKind::RegularPolygon);
    addRingTile(ToolIconId::RingCyclopentadiene, i18n::tr(language_, "环戊二烯 [Z]"), 5, true, RingTemplateKind::RegularPolygon);
    addRingTile(ToolIconId::RingCyclobutane,     i18n::tr(language_, "环丁烷 [4]"), 4, false, RingTemplateKind::RegularPolygon);
    addRingTile(ToolIconId::RingCyclopropane,    i18n::tr(language_, "环丙烷"), 3, false, RingTemplateKind::RegularPolygon);
    addRingTile(ToolIconId::RingCycloheptane,    i18n::tr(language_, "环庚烷 [7]"), 7, false, RingTemplateKind::RegularPolygon);
    addRingTile(ToolIconId::RingCyclooctane,     i18n::tr(language_, "环辛烷 [8]"), 8, false, RingTemplateKind::RegularPolygon);
    addRingTile(ToolIconId::RingChair1,          i18n::tr(language_, "环己烷椅式构象 1"), 6, false, RingTemplateKind::Chair1);
    addRingTile(ToolIconId::RingChair2,          i18n::tr(language_, "环己烷椅式构象 2"), 6, false, RingTemplateKind::Chair2);
    addRingTile(ToolIconId::RingNewmanStag,      i18n::tr(language_, "纽曼投影式 — 交叉式 (带后碳圆盘遮挡消隐！)"), 6, false, RingTemplateKind::NewmanStaggered);
    addRingTile(ToolIconId::RingNewmanStag,      i18n::tr(language_, "纽曼投影式 — 重叠式"), 6, false, RingTemplateKind::NewmanEclipsed);
    addRingTile(ToolIconId::RingSawhorse,        i18n::tr(language_, "锯架式立体构象 (Sawhorse)"), 6, false, RingTemplateKind::Sawhorse);
    addRingTile(ToolIconId::RingNorbornane,      i18n::tr(language_, "降冰片烷 3D 桥环 (自动三维交叉键留白断口！)"), 6, false, RingTemplateKind::Norbornane3D);
    addRingTile(ToolIconId::RingIndole,          i18n::tr(language_, "吲哚稠杂环 (Indole)"), 6, true, RingTemplateKind::Indole);
    btnRing_->setGridPopup(ringGrid);
    connect(btnRing_, &QToolButton::clicked, this, [this]() { controller_->setActiveTool(ActiveTool::DrawRing); });

    btnRingFill_ = makeExpBtn(ToolIconId::RingColorFill, i18n::tr(language_, "给环上色 [G] (左键填色，右键清除)"));
    connect(btnRingFill_, &QToolButton::clicked, this, [this]() { controller_->setActiveTool(ActiveTool::ColorRing); });

    // ========================================================================
    // PALETTE 2: 14 Charge, Dipole, Radical, Lone-Pair & Auto-Counter Tools (`7 rows × 2 cols`)!
    // ========================================================================
    btnSymbols_ = makeExpBtn(ToolIconId::SymPlusCircle,
        i18n::tr(language_, "化学电荷、偶极、自由基、孤对电子与自动递增编号工具 (点右下角展开 7×2 = 14 种符号)"));
    auto* symGrid = new IconGridPopup(2, this);
    auto addSym14 = [&](const QString& tip, ChemSymbolKind k) {
        QIcon ico = VectorIconFactory::makeSymbolOrCounterIcon(k, 0);
        symGrid->addCustomTile(ico, tip, [this, ico, k]() {
            btnSymbols_->setIcon(ico);
            controller_->setSymbolSubKind(k);
        });
    };
    auto addCounterTile = [&](const QString& tip, int code, CounterStyle cs) {
        QIcon ico = VectorIconFactory::makeSymbolOrCounterIcon(ChemSymbolKind::PlusCircle, code);
        symGrid->addCustomTile(ico, tip, [this, ico, cs]() {
            btnSymbols_->setIcon(ico);
            controller_->setCounterSubMode(cs);
        });
    };
    addSym14(i18n::tr(language_, "圆圈形式正电荷 (⊕)"), ChemSymbolKind::PlusCircle);
    addSym14(i18n::tr(language_, "圆圈形式负电荷 (⊖)"), ChemSymbolKind::MinusCircle);
    addSym14(i18n::tr(language_, "部分正偶极电荷 (δ+)"), ChemSymbolKind::PartialPlus);
    addSym14(i18n::tr(language_, "部分负偶极电荷 (δ−)"), ChemSymbolKind::PartialMinus);
    addSym14(i18n::tr(language_, "孤对电子双圆点 (••)"), ChemSymbolKind::LonePairDots);
    addSym14(i18n::tr(language_, "自由基单电子圆点 (•)"), ChemSymbolKind::RadicalDot);
    addSym14(i18n::tr(language_, "自由基阳离子 (•+)"), ChemSymbolKind::RadicalCation);
    addSym14(i18n::tr(language_, "自由基阴离子 (•−)"), ChemSymbolKind::RadicalAnion);
    addSym14(i18n::tr(language_, "路易斯孤对电子短横杆 (▬, 可随原子方向自动排布并自由旋转)"), ChemSymbolKind::LonePairBar);
    addSym14(i18n::tr(language_, "手性/同位素/激发态星号标记 (*)"), ChemSymbolKind::Asterisk);
    addCounterTile(i18n::tr(language_, "阿拉伯数字自动递增编号 (1, 2, 3...)"), 1, CounterStyle::Arabic123);
    addCounterTile(i18n::tr(language_, "罗马数字自动递增编号 (I, II, III, IV...)"), 2, CounterStyle::RomanIII);
    addCounterTile(i18n::tr(language_, "英文字母自动递增编号 (a, b, c...)"), 3, CounterStyle::AlphaAbc);
    addCounterTile(i18n::tr(language_, "希腊字母自动递增碳位编号 (α, β, γ, δ...)"), 4, CounterStyle::GreekAlphaBeta);
    btnSymbols_->setGridPopup(symGrid);
    connect(btnSymbols_, &QToolButton::clicked, this, [this]() { controller_->setActiveTool(ActiveTool::PlaceSymbol); });

    // ========================================================================
    // PALETTE 3: Full 34 Orbital Variants across 10 Rows (Open + 3D Shaded + Pure Filled)!
    // ========================================================================
    btnOrbitals_ = makeExpBtn(ToolIconId::OrbitalPLobe,
        i18n::tr(language_, "全系列 34 种原子轨道 / 杂化轨道 / 离域键合轨道工具 (含纯白空心、3D Shadow 立体阴影渲染与纯实心相位波瓣！)\n"
        "• 点击原子或空白处并拖动鼠标即可自由调整轨道旋转朝向与尺寸！"));
    auto* orbGrid = new IconGridPopup(5, this);
    auto addOrbAt = [&](int r, int c, const QString& tip, OrbitalKind k, bool shaded, uint8_t mask) {
        QIcon ico = VectorIconFactory::makeOrbitalPaletteIcon(k, shaded, mask);
        orbGrid->addCustomTileAt(r, c, ico, tip, [this, ico, k, shaded, mask]() {
            btnOrbitals_->setIcon(ico);
            controller_->setOrbitalVariant(k, shaded, mask);
        }, 34);
    };
    // Row 0: s orbital
    addOrbAt(0, 0, i18n::tr(language_, "s 球形轨道 — 空心 (Open)"), OrbitalKind::SOrbitalSphere, false, 0x00);
    addOrbAt(0, 1, i18n::tr(language_, "s 球形轨道 — 3D 立体阴影渲染 (Shaded)"), OrbitalKind::SOrbitalSphere, true, 0x01);
    addOrbAt(0, 2, i18n::tr(language_, "s 球形轨道 — 纯实心 (Filled)"), OrbitalKind::SOrbitalSphere, false, 0x01);
    // Row 1: p orbital
    addOrbAt(1, 0, i18n::tr(language_, "p 哑铃轨道 — 双叶空心 (Open)"), OrbitalKind::PLobeDumbbell, false, 0x00);
    addOrbAt(1, 1, i18n::tr(language_, "p 哑铃轨道 — 上叶 3D 阴影异相 (Shaded +/-)"), OrbitalKind::PLobeDumbbell, true, 0x01);
    addOrbAt(1, 2, i18n::tr(language_, "p 哑铃轨道 — 上叶纯实心异相 (Filled +/-)"), OrbitalKind::PLobeDumbbell, false, 0x01);
    // Row 2: d clover orbital
    addOrbAt(2, 0, i18n::tr(language_, "d 四叶草轨道 — 空心 (Open)"), OrbitalKind::DOrbitalClover, false, 0x00);
    addOrbAt(2, 1, i18n::tr(language_, "d 四叶草轨道 — 对角双叶 3D 阴影 (Shaded)"), OrbitalKind::DOrbitalClover, true, 0x05);
    addOrbAt(2, 2, i18n::tr(language_, "d 四叶草轨道 — 对角双叶纯实心 (Filled)"), OrbitalKind::DOrbitalClover, false, 0x05);
    // Row 3: dz2 orbital (5 columns!)
    addOrbAt(3, 0, i18n::tr(language_, "dz² 轨道 — 空心 (Open)"), OrbitalKind::DZ2Collar, false, 0x00);
    addOrbAt(3, 1, i18n::tr(language_, "dz² 轨道 — 上下双叶 3D 阴影 (Lobes Shaded)"), OrbitalKind::DZ2Collar, true, 0x05);
    addOrbAt(3, 2, i18n::tr(language_, "dz² 轨道 — 中央节面环 3D 阴影 (Collar Shaded)"), OrbitalKind::DZ2Collar, true, 0x02);
    addOrbAt(3, 3, i18n::tr(language_, "dz² 轨道 — 上下双叶纯实心 (Lobes Filled)"), OrbitalKind::DZ2Collar, false, 0x05);
    addOrbAt(3, 4, i18n::tr(language_, "dz² 轨道 — 中央节面环纯实心 (Collar Filled)"), OrbitalKind::DZ2Collar, false, 0x02);
    // Row 4: f 6-lobe rosette
    addOrbAt(4, 0, i18n::tr(language_, "f 六叶花瓣轨道 — 空心 (Open)"), OrbitalKind::FRosette6, false, 0x00);
    addOrbAt(4, 1, i18n::tr(language_, "f 六叶花瓣轨道 — 交替三叶 3D 阴影 (Shaded)"), OrbitalKind::FRosette6, true, 0x15);
    addOrbAt(4, 2, i18n::tr(language_, "f 六叶花瓣轨道 — 交替三叶纯实心 (Filled)"), OrbitalKind::FRosette6, false, 0x15);
    // Row 5: fz3 double-collar orbital
    addOrbAt(5, 0, i18n::tr(language_, "fz³ 双环哑铃轨道 — 空心 (Open)"), OrbitalKind::FZ3DoubleCollar, false, 0x00);
    addOrbAt(5, 1, i18n::tr(language_, "fz³ 双环哑铃轨道 — 交替相位 3D 阴影 (Shaded)"), OrbitalKind::FZ3DoubleCollar, true, 0x05);
    addOrbAt(5, 2, i18n::tr(language_, "fz³ 双环哑铃轨道 — 交替相位纯实心 (Filled)"), OrbitalKind::FZ3DoubleCollar, false, 0x05);
    // Row 6: sp3 hybrid orbital (5 columns!)
    addOrbAt(6, 0, i18n::tr(language_, "sp³ 杂化轨道 — 空心 (Open)"), OrbitalKind::HybridSp3Lobe, false, 0x00);
    addOrbAt(6, 1, i18n::tr(language_, "sp³ 杂化轨道 — 主波瓣 3D 阴影 (Major Lobe Shaded)"), OrbitalKind::HybridSp3Lobe, true, 0x01);
    addOrbAt(6, 2, i18n::tr(language_, "sp³ 杂化轨道 — 尾小叶 3D 阴影 (Minor Lobe Shaded)"), OrbitalKind::HybridSp3Lobe, true, 0x02);
    addOrbAt(6, 3, i18n::tr(language_, "sp³ 杂化轨道 — 主波瓣纯实心 (Major Lobe Filled)"), OrbitalKind::HybridSp3Lobe, false, 0x01);
    addOrbAt(6, 4, i18n::tr(language_, "sp³ 杂化轨道 — 尾小叶纯实心 (Minor Lobe Filled)"), OrbitalKind::HybridSp3Lobe, false, 0x02);
    // Row 7: sp single teardrop lobe
    addOrbAt(7, 0, i18n::tr(language_, "单水滴孤对/杂化波瓣 — 空心 (Open)"), OrbitalKind::HybridSpSingle, false, 0x00);
    addOrbAt(7, 1, i18n::tr(language_, "单水滴孤对/杂化波瓣 — 3D 阴影 (Shaded)"), OrbitalKind::HybridSpSingle, true, 0x01);
    addOrbAt(7, 2, i18n::tr(language_, "单水滴孤对/杂化波瓣 — 纯实心 (Filled)"), OrbitalKind::HybridSpSingle, false, 0x01);
    // Row 8: Single oval bonding orbital
    addOrbAt(8, 0, i18n::tr(language_, "单椭圆离域轨道 — 空心 (Open)"), OrbitalKind::BondingOvalSingle, false, 0x00);
    addOrbAt(8, 1, i18n::tr(language_, "单椭圆离域轨道 — 3D 立体阴影 (Shaded)"), OrbitalKind::BondingOvalSingle, true, 0x01);
    addOrbAt(8, 2, i18n::tr(language_, "单椭圆离域轨道 — 纯实心 (Filled)"), OrbitalKind::BondingOvalSingle, false, 0x01);
    // Row 9: Double stacked oval π-bonding orbital
    addOrbAt(9, 0, i18n::tr(language_, "双椭圆 π 键合轨道 — 双叶空心 (Open)"), OrbitalKind::BondingOvalDouble, false, 0x00);
    addOrbAt(9, 1, i18n::tr(language_, "双椭圆 π 键合轨道 — 上瓣 3D 立体阴影 (Top Shaded)"), OrbitalKind::BondingOvalDouble, true, 0x01);
    addOrbAt(9, 2, i18n::tr(language_, "双椭圆 π 键合轨道 — 上瓣纯实心 (Top Filled)"), OrbitalKind::BondingOvalDouble, false, 0x01);
    btnOrbitals_->setGridPopup(orbGrid);
    btnOrbitals_->setIcon(VectorIconFactory::makeOrbitalPaletteIcon(OrbitalKind::PLobeDumbbell, true, 0x01));
    connect(btnOrbitals_, &QToolButton::clicked, this, [this]() { controller_->setActiveTool(ActiveTool::DrawOrbital); });

    // ========================================================================
    // PALETTE 4: Arrow Popup with Top 3 Header Combos + `2×6 = 12` Arrow/Pusher/Atom-Map Tools!
    // ========================================================================
    btnArrow2e_ = makeExpBtn(ToolIconId::ArrowStraight,
        i18n::tr(language_, "全系列反应箭头、固定圆弧箭头 (90°/120°/180°/270°)、推电子机理弯箭头与反应原子映射工具 (E)\n"
        "• 弹窗顶部可直接切换起点箭头、中轴线型（含禁阻 ✕ / 双斜杠 //）与末端箭头\n"
        "• 选中任意箭头后可直接拖拽箭头绿色翼尖手柄自由无级放大缩小箭头！"));
    auto* arrowGrid = new IconGridPopup(6, this);
    auto* arrowHdr = new QWidget(arrowGrid);
    auto* hdrBox = new QHBoxLayout(arrowHdr);
    hdrBox->setContentsMargins(0, 0, 0, 2);
    hdrBox->setSpacing(4);
    popupStartArrowCombo_ = new QComboBox(arrowHdr);
    popupStartArrowCombo_->addItems({
        i18n::tr(language_, "无"), i18n::tr(language_, "← 燕尾"), i18n::tr(language_, "↽ 左钩"),
        i18n::tr(language_, "↾ 右钩"), i18n::tr(language_, "⇐ 空心"), i18n::tr(language_, "< 折线"),
        i18n::tr(language_, "◀ 三角")
    });
    popupShaftPatternCombo_ = new QComboBox(arrowHdr);
    popupShaftPatternCombo_->addItems({
        i18n::tr(language_, "——— 实线"), i18n::tr(language_, "- - - 虚线"), i18n::tr(language_, "· · · 点线"),
        i18n::tr(language_, "~~~ 波浪"), i18n::tr(language_, "⋀⋁ 锯齿"), i18n::tr(language_, "—✕— 禁阻"),
        i18n::tr(language_, "—//— 斜杠")
    });
    popupEndArrowCombo_ = new QComboBox(arrowHdr);
    popupEndArrowCombo_->addItems({
        i18n::tr(language_, "无"), i18n::tr(language_, "→ 燕尾"), i18n::tr(language_, "⇀ 左钩"),
        i18n::tr(language_, "⇁ 右钩"), i18n::tr(language_, "⇒ 空心"), i18n::tr(language_, "> 折线"),
        i18n::tr(language_, "▶ 三角")
    });
    popupEndArrowCombo_->setCurrentIndex(1);
    connect(popupStartArrowCombo_, &QComboBox::currentIndexChanged, this, [this](int idx) {
        if (!updatingStrokeUi_) controller_->setActiveStartArrowTip(static_cast<ArrowTipStyle>(idx));
    });
    connect(popupShaftPatternCombo_, &QComboBox::currentIndexChanged, this, [this](int idx) {
        if (!updatingStrokeUi_) controller_->setActiveStrokePattern(static_cast<StrokePattern>(idx));
    });
    connect(popupEndArrowCombo_, &QComboBox::currentIndexChanged, this, [this](int idx) {
        if (!updatingStrokeUi_) controller_->setActiveEndArrowTip(static_cast<ArrowTipStyle>(idx));
    });
    hdrBox->addWidget(popupStartArrowCombo_);
    hdrBox->addWidget(popupShaftPatternCombo_, 1);
    hdrBox->addWidget(popupEndArrowCombo_);
    arrowGrid->setHeaderWidget(arrowHdr);

    auto addArrow12 = [&](int vIdx, const QString& tip, std::function<void()> act) {
        QIcon ico = VectorIconFactory::makeArrowPaletteIcon(vIdx);
        arrowGrid->addCustomTile(ico, tip, [this, ico, act = std::move(act)]() {
            btnArrow2e_->setIcon(ico);
            lastArrowPaletteAction_ = act;
            act();
        });
    };
    // Row 0: [1][1] Atom Mapping, CCW 270°/180°/120°/90° Arced Arrows, Straight Arrow
    addArrow12(0, i18n::tr(language_, "反应原子一对一映射工具 ([1] -> [1]：按住反应物原子拖向产物对应原子)"), [this]() {
        controller_->setActiveTool(ActiveTool::AtomMapping);
    });
    addArrow12(1, i18n::tr(language_, "逆时针 270° 固定圆弧反应箭头 (拖拽时按住 Shift 翻转方向)"), [this]() {
        controller_->setArrowArcSubMode(1.5f * kPi, true, controller_->activeStrokePattern(), /*defaultFlip=*/true);
    });
    addArrow12(2, i18n::tr(language_, "逆时针 180° 半圆弧反应箭头 (拖拽时按住 Shift 翻转方向)"), [this]() {
        controller_->setArrowArcSubMode(kPi, true, controller_->activeStrokePattern(), /*defaultFlip=*/true);
    });
    addArrow12(3, i18n::tr(language_, "逆时针 120° 固定圆弧反应箭头 (拖拽时按住 Shift 翻转方向)"), [this]() {
        controller_->setArrowArcSubMode((2.0f * kPi) / 3.0f, true, controller_->activeStrokePattern(), /*defaultFlip=*/true);
    });
    addArrow12(4, i18n::tr(language_, "逆时针 90° 固定圆弧反应箭头 (拖拽时按住 Shift 翻转方向)"), [this]() {
        controller_->setArrowArcSubMode(0.5f * kPi, true, controller_->activeStrokePattern(), /*defaultFlip=*/true);
    });
    addArrow12(5, i18n::tr(language_, "标准直线反应箭头 (→)"), [this]() {
        controller_->setArrowSubKind(ArrowKind::Straight);
    });
    // Row 1: Retrosynthetic ==>, CW 270°/180°/120°/90° Arced Arrows, Hollow Block ⇨
    addArrow12(6, i18n::tr(language_, "逆合成双线开放箭头 (==>)"), [this]() {
        controller_->setArrowSubKind(ArrowKind::Retrosynthetic);
    });
    addArrow12(12, i18n::tr(language_, "顺时针 270° 固定圆弧反应箭头 (拖拽时按住 Shift 翻转方向)"), [this]() {
        controller_->setArrowArcSubMode(1.5f * kPi, true, controller_->activeStrokePattern(), /*defaultFlip=*/false);
    });
    addArrow12(13, i18n::tr(language_, "顺时针 180° 半圆弧反应箭头 (拖拽时按住 Shift 翻转方向)"), [this]() {
        controller_->setArrowArcSubMode(kPi, true, controller_->activeStrokePattern(), /*defaultFlip=*/false);
    });
    addArrow12(14, i18n::tr(language_, "顺时针 120° 固定圆弧反应箭头 (拖拽时按住 Shift 翻转方向)"), [this]() {
        controller_->setArrowArcSubMode((2.0f * kPi) / 3.0f, true, controller_->activeStrokePattern(), /*defaultFlip=*/false);
    });
    addArrow12(15, i18n::tr(language_, "顺时针 90° 固定圆弧反应箭头 (拖拽时按住 Shift 翻转方向)"), [this]() {
        controller_->setArrowArcSubMode(0.5f * kPi, true, controller_->activeStrokePattern(), /*defaultFlip=*/false);
    });
    addArrow12(7, i18n::tr(language_, "宽体空心大块箭头 (⇨ Hollow Block Arrow)"), [this]() {
        controller_->setArrowSubKind(ArrowKind::HollowBlock);
    });
    // Row 2: Equilibrium ⇌, 1e⁻ Pusher CW / CCW, 2e⁻ Lone-Pair Pusher CW / CCW, Bond-Forming Pusher
    addArrow12(8, i18n::tr(language_, "可逆化学平衡鱼钩双箭头 (⇌)"), [this]() {
        controller_->setArrowSubKind(ArrowKind::Equilibrium);
    });
    addArrow12(9, i18n::tr(language_, "顺时针单电子自由基机理推电子鱼钩弯箭头 (• 1e⁻ Pusher CW，按 Shift 翻转)"), [this]() {
        controller_->setArrowPusherSubMode(ArrowKind::BezierFishhookRight, 1, /*counterClockwise=*/false);
    });
    addArrow12(16, i18n::tr(language_, "逆时针单电子自由基机理推电子鱼钩弯箭头 (• 1e⁻ Pusher CCW，按 Shift 翻转)"), [this]() {
        controller_->setArrowPusherSubMode(ArrowKind::BezierFishhookLeft, 1, /*counterClockwise=*/true);
    });
    addArrow12(10, i18n::tr(language_, "顺时针孤对电子双电子机理推电子弯箭头 (•• 2e⁻ Pusher CW，按 Shift 翻转)"), [this]() {
        controller_->setArrowPusherSubMode(ArrowKind::BezierFull, 2, /*counterClockwise=*/false);
    });
    addArrow12(17, i18n::tr(language_, "逆时针孤对电子双电子机理推电子弯箭头 (•• 2e⁻ Pusher CCW，按 Shift 翻转)"), [this]() {
        controller_->setArrowPusherSubMode(ArrowKind::BezierFull, 2, /*counterClockwise=*/true);
    });
    addArrow12(11, i18n::tr(language_, "双自由基协同偶联成键双鱼钩推电子工具 (Bond-Forming Pusher，按 Shift 翻转)"), [this]() {
        controller_->setActiveTool(ActiveTool::BondFormingPusher);
    });
    btnArrow2e_->setGridPopup(arrowGrid);
    btnArrow2e_->setIcon(VectorIconFactory::makeArrowPaletteIcon(5));
    lastArrowPaletteAction_ = [this]() { controller_->setArrowSubKind(ArrowKind::Straight); };
    connect(btnArrow2e_, &QToolButton::clicked, this, [this]() {
        if (lastArrowPaletteAction_) lastArrowPaletteAction_();
        else controller_->setActiveTool(ActiveTool::DrawArrow);
    });

    // ========================================================================
    // PALETTE 5: 20 Graphic Lines, Fixed-Angle Arcs (`90°/120°/180°/270°`) & 4-Style Borders (`5×4`)!
    // ========================================================================
    btnShapesAndArcs_ = makeExpBtn(ToolIconId::BoxSolid,
        i18n::tr(language_, "图形直线、固定弧度圆弧曲线 (90° / 120° / 180° / 270° Arc) 与四风格椭圆/矩形/圆角边框工具\n"
        "• 含纯绘图实线/虚线/波浪线/锯齿线（绝不误生碳原子！）\n"
        "• 含普通、虚线、投射阴影 (Shadowed) 与 3D 渐变立体阴影 (Shaded) 椭圆/矩形/圆角框\n"
        "• 双击边框或框体内部即可选中并按住拖动，点击空白区域立即取消选中！"));
    auto* shapeGrid = new IconGridPopup(4, this);
    auto addLineOrArcTile = [&](int kindCode, float param, const QString& tip, float sweepRad, StrokePattern pat) {
        QIcon ico = VectorIconFactory::makeShapeOrArcIcon(kindCode, param, BoxShapeKind::Rectangle, BoxVisualStyle::Plain);
        shapeGrid->addCustomTile(ico, tip, [this, ico, sweepRad, pat]() {
            btnShapesAndArcs_->setIcon(ico);
            controller_->setArrowArcSubMode(sweepRad, /*withArrowHead=*/false, pat, /*defaultFlip=*/sweepRad > 0.05f);
        });
    };
    auto addBoxStyleTile = [&](BoxShapeKind sh, BoxVisualStyle vs, const QString& tip) {
        QIcon ico = VectorIconFactory::makeShapeOrArcIcon(2, 0.0f, sh, vs);
        shapeGrid->addCustomTile(ico, tip, [this, ico, sh, vs]() {
            btnShapesAndArcs_->setIcon(ico);
            controller_->setBoxVariant(sh, vs);
        });
    };
    // Row 0: 4 Graphic Straight Lines (NO arrowheads, NO carbon atoms!)
    addLineOrArcTile(0, 0.0f, i18n::tr(language_, "绘图直线 — 实线 (Solid Line)"), 0.0f, StrokePattern::Solid);
    addLineOrArcTile(0, 1.0f, i18n::tr(language_, "绘图直线 — 虚线 (Dashed Line)"), 0.0f, StrokePattern::Dashed);
    addLineOrArcTile(0, 2.0f, i18n::tr(language_, "绘图直线 — 波浪线 (Wavy Line)"), 0.0f, StrokePattern::Wavy);
    addLineOrArcTile(0, 3.0f, i18n::tr(language_, "绘图直线 — 锯齿折线 (ZigZag Line)"), 0.0f, StrokePattern::ZigZag);
    // Row 1: 4 Fixed-Angle Circular Arcs (90°, 120°, 180°, 270° Arc — Shift flips arch side!)
    addLineOrArcTile(1, 0.5f * kPi,         i18n::tr(language_, "90° 固定圆弧曲线 (90° Arc — 拖拽按 Shift 翻转弧线方向)"), 0.5f * kPi, StrokePattern::Solid);
    addLineOrArcTile(1, (2.0f * kPi) / 3.0f,i18n::tr(language_, "120° 固定圆弧曲线 (120° Arc — 拖拽按 Shift 翻转弧线方向)"), (2.0f * kPi) / 3.0f, StrokePattern::Solid);
    addLineOrArcTile(1, kPi,                i18n::tr(language_, "180° 半圆弧曲线 (180° Arc — 拖拽按 Shift 翻转弧线方向)"), kPi, StrokePattern::Solid);
    addLineOrArcTile(1, 1.5f * kPi,         i18n::tr(language_, "270° 优弧圆弧曲线 (270° Arc — 拖拽按 Shift 翻转弧线方向)"), 1.5f * kPi, StrokePattern::Solid);
    // Row 2: Oval (Plain, Dashed, Shadowed, Shaded)
    addBoxStyleTile(BoxShapeKind::Oval, BoxVisualStyle::Plain,    i18n::tr(language_, "椭圆边框 (Oval)"));
    addBoxStyleTile(BoxShapeKind::Oval, BoxVisualStyle::Dashed,   i18n::tr(language_, "虚线椭圆边框 (Dashed Oval)"));
    addBoxStyleTile(BoxShapeKind::Oval, BoxVisualStyle::Shadowed, i18n::tr(language_, "投射阴影椭圆 (Shadowed Oval)"));
    addBoxStyleTile(BoxShapeKind::Oval, BoxVisualStyle::Shaded,   i18n::tr(language_, "3D 渐变立体椭圆 (Shaded Oval)"));
    // Row 3: Rectangle (Plain, Dashed, Shadowed, Shaded)
    addBoxStyleTile(BoxShapeKind::Rectangle, BoxVisualStyle::Plain,    i18n::tr(language_, "直角矩形边框 (Rectangle)"));
    addBoxStyleTile(BoxShapeKind::Rectangle, BoxVisualStyle::Dashed,   i18n::tr(language_, "虚线矩形边框 (Dashed Rectangle)"));
    addBoxStyleTile(BoxShapeKind::Rectangle, BoxVisualStyle::Shadowed, i18n::tr(language_, "投射阴影矩形边框 (Shadowed Rectangle)"));
    addBoxStyleTile(BoxShapeKind::Rectangle, BoxVisualStyle::Shaded,   i18n::tr(language_, "3D 渐变立体矩形 (Shaded Rectangle)"));
    // Row 4: Rounded Rectangle (Plain, Dashed, Shadowed, Shaded)
    addBoxStyleTile(BoxShapeKind::RoundedRect, BoxVisualStyle::Plain,    i18n::tr(language_, "圆角矩形边框 (Rounded Rectangle)"));
    addBoxStyleTile(BoxShapeKind::RoundedRect, BoxVisualStyle::Dashed,   i18n::tr(language_, "虚线圆角矩形边框 (Dashed Rounded Rectangle)"));
    addBoxStyleTile(BoxShapeKind::RoundedRect, BoxVisualStyle::Shadowed, i18n::tr(language_, "投射阴影圆角矩形 (Shadowed Rounded Rectangle)"));
    addBoxStyleTile(BoxShapeKind::RoundedRect, BoxVisualStyle::Shaded,   i18n::tr(language_, "3D 渐变立体圆角矩形 (Shaded Rounded Rectangle)"));
    btnShapesAndArcs_->setGridPopup(shapeGrid);
    btnShapesAndArcs_->setIcon(VectorIconFactory::makeShapeOrArcIcon(2, 0.0f, BoxShapeKind::Rectangle, BoxVisualStyle::Plain));
    connect(btnShapesAndArcs_, &QToolButton::clicked, this, [this]() {
        controller_->setBoxVariant(BoxShapeKind::Rectangle, BoxVisualStyle::Plain);
    });

    // #10 Transition-State, Polymer, Square, Curly Brace & Round Brackets
    btnBracket_ = makeExpBtn(ToolIconId::BracketTS,
        i18n::tr(language_, "成对括号工具：[ ]‡ 过渡态 / [ ]n 聚合物 / [ ] 方括号 / { } 花括号 / ( ) 圆括号 (Shift+T)"));
    auto* brkGrid = new IconGridPopup(5, this);
    auto selectBracketPreset = [this](ToolIconId ico, BracketStyle st, const std::string& sup, const std::string& sub) {
        lastBracketStyle_ = st;
        lastBracketSup_ = sup;
        lastBracketSub_ = sub;
        btnBracket_->setIcon(VectorIconFactory::make(ico));
        controller_->setBracketSuperscriptMode(sup, sub, st);
    };
    brkGrid->addTile(ToolIconId::BracketTS, i18n::tr(language_, "过渡态方括号 [ ]‡"), [selectBracketPreset]() {
        selectBracketPreset(ToolIconId::BracketTS, BracketStyle::Square, "‡", "");
    });
    brkGrid->addTile(ToolIconId::BracketPolymer, i18n::tr(language_, "聚合物重复单元括号 [ ]n"), [selectBracketPreset]() {
        selectBracketPreset(ToolIconId::BracketPolymer, BracketStyle::Square, "", "n");
    });
    brkGrid->addTile(ToolIconId::BracketPlainSquare, i18n::tr(language_, "标准方括号 [ ]"), [selectBracketPreset]() {
        selectBracketPreset(ToolIconId::BracketPlainSquare, BracketStyle::Square, "", "");
    });
    brkGrid->addTile(ToolIconId::BracketCurly, i18n::tr(language_, "对称花括号 { }"), [selectBracketPreset]() {
        selectBracketPreset(ToolIconId::BracketCurly, BracketStyle::Curly, "", "");
    });
    brkGrid->addTile(ToolIconId::BracketRound, i18n::tr(language_, "圆括号 ( )"), [selectBracketPreset]() {
        selectBracketPreset(ToolIconId::BracketRound, BracketStyle::Round, "", "");
    });
    btnBracket_->setGridPopup(brkGrid);
    connect(btnBracket_, &QToolButton::clicked, this, [this]() {
        controller_->setBracketSuperscriptMode(lastBracketSup_, lastBracketSub_, lastBracketStyle_);
    });

    // #12 Organic Lab Notebook, TLC, Mass Spec, Retrosynthesis & Stoichiometry Table Tools!
    btnLabTools_ = makeExpBtn(ToolIconId::TlcPlate,
        i18n::tr(language_, "有机实验记录与分析组件 (TLC 薄层色谱板 / 质谱断裂 m/z / 逆合成断键 ✂⇒ / 框选反应自动生成投料表)"));
    auto* labGrid = new IconGridPopup(4, this);
    labGrid->addTile(ToolIconId::TlcPlate, i18n::tr(language_, "TLC 薄层色谱板 (拖拽绘制，自动计算标注 Rf 值)"), [this]() {
        lastLabTool_ = ActiveTool::DrawTlcPlate;
        btnLabTools_->setIcon(VectorIconFactory::make(ToolIconId::TlcPlate));
        controller_->setActiveTool(ActiveTool::DrawTlcPlate);
    });
    labGrid->addTile(ToolIconId::MassFrag, i18n::tr(language_, "质谱断裂切割工具 (划过单键自动生成裂解符号并计算两侧精确 m/z！)"), [this]() {
        lastLabTool_ = ActiveTool::MassFragmentation;
        btnLabTools_->setIcon(VectorIconFactory::make(ToolIconId::MassFrag));
        controller_->setActiveTool(ActiveTool::MassFragmentation);
    });
    labGrid->addTile(ToolIconId::RetrosynCut, i18n::tr(language_, "逆合成断键工具 ✂⇒ (划过化学键自动生成逆合成箭头与合成子前体！)"), [this]() {
        lastLabTool_ = ActiveTool::RetrosynDisconnect;
        btnLabTools_->setIcon(VectorIconFactory::make(ToolIconId::RetrosynCut));
        controller_->setActiveTool(ActiveTool::RetrosynDisconnect);
    });
    labGrid->addTile(ToolIconId::StoichiometryTable, i18n::tr(language_, "反应投料表生成工具 (拖拽框选反应式，自动识别箭头方向/反应物/条件/产物并生成 GPU 加速可编辑投料表！)"), [this]() {
        lastLabTool_ = ActiveTool::ReactionStoichiometry;
        btnLabTools_->setIcon(VectorIconFactory::make(ToolIconId::StoichiometryTable));
        controller_->setActiveTool(ActiveTool::ReactionStoichiometry);
        if (hintLabel_) {
            hintLabel_->setText(i18n::tr(language_, "反应投料表工具：请在画布上拖拽框选一个完整反应（含箭头、反应物、条件与产物），松开鼠标自动生成可编辑投料表"));
        }
    });
    btnLabTools_->setGridPopup(labGrid);
    connect(btnLabTools_, &QToolButton::clicked, this, [this]() { controller_->setActiveTool(lastLabTool_); });

    v->addStretch(1);
    return scrollablePalette(panel, 52);
}

QWidget* MainWindow::buildRightQuickDrawer() {
    auto* drawer = new QWidget(this);
    drawer->setObjectName("rightDrawer");
    drawer->setStyleSheet("QWidget#rightDrawer { background-color: #FFFFFF; border-left: 1px solid #EAEEF4; }");

    auto* v = new QVBoxLayout(drawer);
    v->setContentsMargins(10, 10, 10, 10);
    v->setSpacing(6);

    auto makeHeader = [&](const QString& txt, bool withDivider = true) {
        if (withDivider) {
            auto* sep = new QFrame(drawer);
            sep->setFrameShape(QFrame::HLine);
            sep->setFixedHeight(1);
            sep->setStyleSheet("background-color: #F1F5F9; border: none; margin-top: 2px;");
            v->addWidget(sep);
        }
        auto* lbl = new QLabel(txt, drawer);
        lbl->setWordWrap(true);
        lbl->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        lbl->setStyleSheet("color:#64748B; font-weight:600; font-size:8.2pt; background:transparent; margin-top:2px;");
        v->addWidget(lbl);
    };

    const QString drawerGhostBtnStyle =
        "QPushButton { background-color:#F8FAFC; color:#334155; font-weight:500; border:1px solid #EAEEF4; border-radius:6px; padding:5px 6px; font-size:8.4pt; }"
        "QPushButton:hover { background-color:#EFF6FF; color:#1D4ED8; border-color:#BFDBFE; }"
        "QPushButton:disabled { background-color:#F8FAFC; color:#CBD5E1; border-color:#F1F5F9; }";

    makeHeader(i18n::tr(language_, "环填充柔和色板"), false);
    auto* swatchGrid = new QGridLayout();
    swatchGrid->setSpacing(5);
    const uint32_t ringHex[6] = {0x38BDF8, 0x34D399, 0xFB7185, 0xFBBF24, 0xA78BFA, 0xA3E635};
    for (int i = 0; i < 6; ++i) {
        auto* sb = new QPushButton(drawer);
        sb->setFixedHeight(20);
        sb->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        sb->setFocusPolicy(Qt::NoFocus);
        QColor qc(ringHex[i]);
        sb->setStyleSheet(QString(
            "QPushButton { background-color:%1; border:1px solid rgba(15,23,42,26); border-radius:5px; }"
            "QPushButton:hover { border:1.5px solid %2; }")
            .arg(qc.lighter(148).name(), qc.darker(115).name()));
        uint32_t hx = ringHex[i];
        connect(sb, &QPushButton::clicked, this, [this, hx]() {
            controller_->setActiveRingFillColor(ColorRGBA::fromHex(hx, 0.34f));
            if (controller_->overlay().sel.atoms.size() < 3) controller_->setActiveTool(ActiveTool::ColorRing);
            restoreCanvasKeyboardFocus();
        });
        swatchGrid->addWidget(sb, i / 3, i % 3);
    }
    v->addLayout(swatchGrid);

    // Ring fill style: flat tint, 3D "shadow" gradient or soft fade (0.6.0). Also restyles selected filled rings.
    {
        auto* styleRow = new QHBoxLayout();
        styleRow->setSpacing(4);
        auto* grp = new QButtonGroup(drawer);
        grp->setExclusive(true);
        const struct { const char* zh; FillStyle st; const char* tip; } styles[3] = {
            {"平涂", FillStyle::Solid, "环填充：平涂单色"},
            {"阴影", FillStyle::Shaded, "环填充：立体阴影渐变"},
            {"渐隐", FillStyle::Faded, "环填充：从边缘向中心渐隐"},
        };
        for (const auto& st : styles) {
            auto* b = new QPushButton(i18n::tr(language_, st.zh), drawer);
            b->setCheckable(true);
            b->setChecked(st.st == controller_->activeRingFillStyle());
            b->setFocusPolicy(Qt::NoFocus);
            b->setToolTip(i18n::tr(language_, st.tip));
            b->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
            b->setStyleSheet(drawerGhostBtnStyle + "QPushButton:checked { background-color:#DBEAFE; color:#1D4ED8; border-color:#93C5FD; }");
            grp->addButton(b);
            const FillStyle fs = st.st;
            connect(b, &QPushButton::clicked, this, [this, fs]() {
                controller_->setActiveRingFillStyle(fs);
                restoreCanvasKeyboardFocus();
            });
            styleRow->addWidget(b);
        }
        v->addLayout(styleRow);
    }

    auto* btnCustomRing = new QPushButton(i18n::tr(language_, "自选环填充色..."), drawer);
    btnCustomRing->setFocusPolicy(Qt::NoFocus);
    btnCustomRing->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    btnCustomRing->setStyleSheet(drawerGhostBtnStyle);
    connect(btnCustomRing, &QPushButton::clicked, this, [this]() {
        ColorRGBA cur = controller_->activeRingFillColor();
        QColor chosen = QColorDialog::getColor(QColor::fromRgbF(cur.r, cur.g, cur.b), this, i18n::tr(language_, "选择环填充颜色"));
        if (chosen.isValid()) {
            controller_->setActiveRingFillColor({float(chosen.redF()), float(chosen.greenF()), float(chosen.blueF()), 0.34f});
            if (controller_->overlay().sel.atoms.size() < 3) controller_->setActiveTool(ActiveTool::ColorRing);
        }
        restoreCanvasKeyboardFocus();
    });
    v->addWidget(btnCustomRing);

    makeHeader(i18n::tr(language_, "精确质量与元素分析"));
    hrmsCardLabel_ = new WrappingCardLabel("", drawer);
    hrmsCardLabel_->setStyleSheet("background:#F8FAFC; border:1px solid #EAEEF4; border-radius:8px; padding:8px 9px; font-size:8.0pt; color:#1E293B;");
    v->addWidget(hrmsCardLabel_);

    auto* btnCopyEA = new QPushButton(i18n::tr(language_, "复制分析数据"), drawer);
    btnCopyEA->setIcon(VectorIconFactory::makeCopyActionIcon(QColor(0x47, 0x55, 0x69)));
    btnCopyEA->setIconSize(QSize(13, 13));
    btnCopyEA->setFocusPolicy(Qt::NoFocus);
    btnCopyEA->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    btnCopyEA->setStyleSheet(drawerGhostBtnStyle);
    connect(btnCopyEA, &QPushButton::clicked, this, [this]() {
        controller_->copySelectionAs(ClipboardCopyFormat::FormulaExactMassEA);
        restoreCanvasKeyboardFocus();
    });
    v->addWidget(btnCopyEA);

    makeHeader(i18n::tr(language_, "模板与命名直通"));
    auto* btnCdtLib = new QPushButton(i18n::tr(language_, "模板库 (25 类 · 372 结构)"), drawer);
    btnCdtLib->setFocusPolicy(Qt::NoFocus);
    btnCdtLib->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    btnCdtLib->setStyleSheet(drawerGhostBtnStyle);
    connect(btnCdtLib, &QPushButton::clicked, this, &MainWindow::onOpenChemDoodleTemplatesDialog);
    v->addWidget(btnCdtLib);

    auto* btnNameSmi = new QPushButton(i18n::tr(language_, "名称 / SMILES 转结构"), drawer);
    btnNameSmi->setFocusPolicy(Qt::NoFocus);
    btnNameSmi->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    btnNameSmi->setStyleSheet(drawerGhostBtnStyle);
    connect(btnNameSmi, &QPushButton::clicked, this, &MainWindow::onImportSmilesPrompt);
    v->addWidget(btnNameSmi);

    auto* btnGenIupac = new QPushButton(i18n::tr(language_, "结构生成 IUPAC 名 (Ctrl+N)"), drawer);
    btnGenIupac->setFocusPolicy(Qt::NoFocus);
    btnGenIupac->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    btnGenIupac->setToolTip(i18n::tr(language_, "选中分子后按 Ctrl+N（或点击此处），自动在结构正下方生成 IUPAC 系统命名文本框"));
    btnGenIupac->setStyleSheet(drawerGhostBtnStyle);
    connect(btnGenIupac, &QPushButton::clicked, this, &MainWindow::onGenerateIupacCaptionBelowSelection);
    v->addWidget(btnGenIupac);

    makeHeader(i18n::tr(language_, "页面管理"));
    auto* pageGrid = new QGridLayout();
    pageGrid->setContentsMargins(0, 0, 0, 0);
    pageGrid->setSpacing(5);

    auto makePageBtn = [&](const QString& text, const QString& tip) {
        auto* b = new QPushButton(text, drawer);
        b->setFocusPolicy(Qt::NoFocus);
        b->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        b->setToolTip(tip);
        b->setStyleSheet(drawerGhostBtnStyle);
        return b;
    };

    btnAddPageRight_ = makePageBtn(i18n::tr(language_, "+ 右侧页"), i18n::tr(language_, "在当前文档右侧扩展一列页面"));
    connect(btnAddPageRight_, &QPushButton::clicked, this, &MainWindow::onAddPageRight);
    pageGrid->addWidget(btnAddPageRight_, 0, 0);

    btnRemovePageRight_ = makePageBtn(i18n::tr(language_, "- 右侧页"), i18n::tr(language_, "减少当前文档最右侧的一列页面"));
    connect(btnRemovePageRight_, &QPushButton::clicked, this, &MainWindow::onRemovePageRight);
    pageGrid->addWidget(btnRemovePageRight_, 0, 1);

    btnAddPageBelow_ = makePageBtn(i18n::tr(language_, "+ 下方页"), i18n::tr(language_, "在当前文档下方扩展一行页面"));
    connect(btnAddPageBelow_, &QPushButton::clicked, this, &MainWindow::onAddPageBelow);
    pageGrid->addWidget(btnAddPageBelow_, 1, 0);

    btnRemovePageBelow_ = makePageBtn(i18n::tr(language_, "- 下方页"), i18n::tr(language_, "减少当前文档最下方的一行页面"));
    connect(btnRemovePageBelow_, &QPushButton::clicked, this, &MainWindow::onRemovePageBelow);
    pageGrid->addWidget(btnRemovePageBelow_, 1, 1);
    v->addLayout(pageGrid);

    v->addStretch(1);
    return scrollablePalette(drawer, 196);
}

void MainWindow::buildBottomStatusBar() {
    statusBar()->setContentsMargins(8, 2, 8, 2);

    zoomCombo_ = new QComboBox(this);
    zoomCombo_->setEditable(true);
    zoomCombo_->setFocusPolicy(Qt::ClickFocus);
    zoomCombo_->addItems({"50%", "75%", "100%", "125%", "150%", "200%", "300%"});
    zoomCombo_->addItem(i18n::tr(language_, "适配页面"), true);
    zoomCombo_->setInsertPolicy(QComboBox::NoInsert);
    zoomCombo_->setCurrentText("100%");
    zoomCombo_->setFixedWidth(92);
    auto applyZoom = [this] {
        QString clean = zoomCombo_->currentText();
        clean.remove('%');
        bool ok = false;
        float val = clean.toFloat(&ok);
        if (ok && val > 5.0f) {
            controller_->setZoom(val / 100.0f, QPointF(vulkanContainer_->width() * 0.5, vulkanContainer_->height() * 0.5));
        }
        restoreCanvasKeyboardFocus();
    };
    connect(zoomCombo_, &QComboBox::activated, this, [this, applyZoom](int index) {
        if (zoomCombo_->itemData(index).toBool()) {
            controller_->fitPageInView(vulkanContainer_->size());
            restoreCanvasKeyboardFocus();
        } else {
            applyZoom();
        }
    });
    connect(zoomCombo_->lineEdit(), &QLineEdit::returnPressed, this, [this, applyZoom] {
        if (zoomCombo_->findText(zoomCombo_->currentText()) < 0) applyZoom();
    });
    statusBar()->addWidget(zoomCombo_);

    pageBadgeLabel_ = new ElidedLabel(QString(), this);
    pageBadgeLabel_->setStyleSheet("color:#334155; font-weight:600; padding:0 8px;");
    statusBar()->addWidget(pageBadgeLabel_);

    hintLabel_ = new ElidedLabel(i18n::tr(language_, "就绪"), this);
    hintLabel_->setStyleSheet("color:#64748B;");
    statusBar()->addWidget(hintLabel_, 1);

    formulaMwLabel_ = new ElidedLabel(QString(), this);
    formulaMwLabel_->setStyleSheet("color:#0F172A; font-weight:600; padding:0 8px;");
    statusBar()->addPermanentWidget(formulaMwLabel_);

    auto* drawerToggle = new QToolButton(this);
    drawerToggle->setStyleSheet("padding: 0;");
    drawerToggle->setToolButtonStyle(Qt::ToolButtonIconOnly);
    drawerToggle->setIconSize(QSize(16, 16));
    drawerToggle->setFixedSize(24, 24);
    drawerToggle->setFocusPolicy(Qt::NoFocus);
    drawerToggle->setDefaultAction(drawerAction_);
    statusBar()->addPermanentWidget(drawerToggle);
}

void MainWindow::syncStrokeControlsFromController() {
    updatingStrokeUi_ = true;
    if (startArrowCombo_) startArrowCombo_->setCurrentIndex(int(controller_->activeStartArrowTip()));
    if (endArrowCombo_) endArrowCombo_->setCurrentIndex(int(controller_->activeEndArrowTip()));
    if (strokePatternCombo_) strokePatternCombo_->setCurrentIndex(int(controller_->activeStrokePattern()));
    if (popupStartArrowCombo_) popupStartArrowCombo_->setCurrentIndex(int(controller_->activeStartArrowTip()));
    if (popupEndArrowCombo_) popupEndArrowCombo_->setCurrentIndex(int(controller_->activeEndArrowTip()));
    if (popupShaftPatternCombo_) popupShaftPatternCombo_->setCurrentIndex(int(controller_->activeStrokePattern()));
    if (arrowHeadScaleSpin_) arrowHeadScaleSpin_->setValue(controller_->activeOrSelectedArrowHeadScale());
    if (lineWidthSpin_) lineWidthSpin_->setValue(controller_->activeStrokeWidthPt());
    updatingStrokeUi_ = false;
}

void MainWindow::syncTypographyControlsFromController() {
    updatingStyleUi_ = true;
    if (fontCombo_) fontCombo_->setCurrentFont(QFont(QString::fromStdString(controller_->activeOrSelectedFontFamily())));
    if (fontSizeSpin_) fontSizeSpin_->setValue(controller_->activeOrSelectedFontSizePt());
    if (btnBold_) btnBold_->setChecked(controller_->isSelectionBold());
    if (btnItalic_) btnItalic_->setChecked(controller_->isSelectionItalic());
    TextScriptMode sm = controller_->selectionScriptMode();
    if (btnSubscript_) btnSubscript_->setChecked(sm == TextScriptMode::Subscript);
    if (btnSuperscript_) btnSuperscript_->setChecked(sm == TextScriptMode::Superscript);
    if (autoSubCheck_) autoSubCheck_->setChecked(controller_->autoFormulaSubscript());
    if (bondAngleSpin_) {
        float ang = 0.0f;
        bool hasAng = controller_->selectedBondAngleDeg(ang);
        bondAngleSpin_->setEnabled(hasAng);
        if (hasAng) bondAngleSpin_->setValue(ang);
    }
    updatingStyleUi_ = false;
}

void MainWindow::syncToolButtonsFromController() {
    ActiveTool t = controller_->activeTool();
    if (t == ActiveTool::PanCanvas && btnPan_) btnPan_->setChecked(true);
    else if (t == ActiveTool::SelectLasso && btnLasso_) btnLasso_->setChecked(true);
    else if (t == ActiveTool::SelectMarquee && btnMarquee_) btnMarquee_->setChecked(true);
    else if (t == ActiveTool::Perspective3D && btnPerspective3D_) btnPerspective3D_->setChecked(true);
    else if (t == ActiveTool::Eraser && btnEraser_) btnEraser_->setChecked(true);
    else if (t == ActiveTool::HighlightMarker && btnHighlight_) btnHighlight_->setChecked(true);
    else if ((t == ActiveTool::PenFreehand || t == ActiveTool::PenControlSpline) && btnPen_) btnPen_->setChecked(true);
    else if (t == ActiveTool::AtomOrCaptionText && btnAtomText_) btnAtomText_->setChecked(true);
    else if (t == ActiveTool::DrawBond && btnBond_) {
        btnBond_->setChecked(true);
        btnBond_->setIcon(VectorIconFactory::makeBondPaletteIcon(controller_->bondSubOrder(), controller_->bondSubStereo()));
    }
    else if (t == ActiveTool::DrawAcyclicChain && btnChain_) btnChain_->setChecked(true);
    else if ((t == ActiveTool::DrawRing || t == ActiveTool::StampCustomTemplate) && btnRing_) btnRing_->setChecked(true);
    else if (t == ActiveTool::ColorRing && btnRingFill_) btnRingFill_->setChecked(true);
    else if (t == ActiveTool::DrawArrow || t == ActiveTool::AtomMapping || t == ActiveTool::BondFormingPusher) {
        if (t == ActiveTool::DrawArrow && !controller_->arrowArcHasHead() && btnShapesAndArcs_) {
            btnShapesAndArcs_->setChecked(true);
        } else if (btnArrow2e_) {
            btnArrow2e_->setChecked(true);
        }
    } else if (t == ActiveTool::DrawFrameBox && btnShapesAndArcs_) {
        btnShapesAndArcs_->setChecked(true);
    } else if (t == ActiveTool::DrawBracket && btnBracket_) {
        btnBracket_->setChecked(true);
    } else if (t == ActiveTool::PlaceSymbol && btnSymbols_) {
        btnSymbols_->setChecked(true);
    } else if (t == ActiveTool::DrawOrbital && btnOrbitals_) {
        btnOrbitals_->setChecked(true);
    } else if ((t == ActiveTool::DrawTlcPlate || t == ActiveTool::MassFragmentation ||
                t == ActiveTool::RetrosynDisconnect || t == ActiveTool::ReactionStoichiometry) && btnLabTools_) {
        btnLabTools_->setChecked(true);
    }
}

void MainWindow::syncUiFromStyle() {
    updatingStyleUi_ = true;
    fontCombo_->setCurrentFont(QFont(QString::fromStdString(controller_->style().fontFamily)));
    fontSizeSpin_->setValue(controller_->style().fontSizePt);
    bondLenSpin_->setValue(controller_->style().fixedBondLengthPt);
    lineWidthSpin_->setValue(controller_->style().lineWidthPt);
    updatingStyleUi_ = false;
}

void MainWindow::updateRulers(QPointF cursorPx) {
    if (!topRuler_ || !leftRuler_) return;
    Vec2 tl = controller_->camTopLeftPt();
    float ppp = controller_->pixelsPerPt();
    topRuler_->updateTransform(tl.x, ppp, float(cursorPx.x()));
    leftRuler_->updateTransform(tl.y, ppp, float(cursorPx.y()));
}

void MainWindow::updateFormulaAndPageStatus() {
    uint32_t pRows = controller_->pages().rows();
    uint32_t pCols = controller_->pages().cols();
    if (pageBadgeLabel_ && (pRows != cachedPageRows_ || pCols != cachedPageCols_)) {
        cachedPageRows_ = pRows;
        cachedPageCols_ = pCols;
        pageBadgeLabel_->setText(i18n::tr(language_, "页面: %1 × %2").arg(pRows).arg(pCols));
        updatePageControlsState();
    }

    std::unordered_set<uint32_t> subset = controller_->overlay().sel.atoms;
    for (uint32_t bid : controller_->overlay().sel.bonds) {
        if (const Bond* b = controller_->graph().findBond(bid)) {
            subset.insert(b->atomA);
            subset.insert(b->atomB);
        }
    }
    uint64_t rev = controller_->graph().revision();
    if (rev == cachedFormulaRev_ && subset.size() == cachedFormulaSelCount_) {
        return; // Skip redundant formula/HRMS string rebuilds on pure hover repaints!
    }
    cachedFormulaRev_ = rev;
    cachedFormulaSelCount_ = subset.size();

    FormulaStats fs = controller_->graph().computeFormulaAndWeight(subset);
    if (fs.atomCount == 0) {
        if (formulaMwLabel_) formulaMwLabel_->setText("");
        if (hrmsCardLabel_) hrmsCardLabel_->setText(i18n::tr(language_, "画布暂无分子"));
    } else {
        QString scope = subset.empty() ? i18n::tr(language_, "总式") : i18n::tr(language_, "选中");
        if (formulaMwLabel_) {
            formulaMwLabel_->setText(i18n::tr(language_, "%1: %2  ·  精确质量: %3  ·  分子量: %4 g/mol")
                .arg(scope)
                .arg(QString::fromStdString(fs.hillFormula))
                .arg(fs.exactMass, 0, 'f', 4)
                .arg(fs.molecularWeight, 0, 'f', 2));
        }
        if (hrmsCardLabel_) {
            hrmsCardLabel_->setText(QString(
                i18n::tr(language_, "<b>%1:</b> %2<br>"
                "<b>精确质量:</b> %3<br>"
                "<b>[M+H]<sup>+</sup>:</b> %4<br>"
                "<b>[M+Na]<sup>+</sup>:</b> %5<br>"
                "<b>分子量:</b> %6<br>"
                "<b>元素分析:</b> %7"))
                .arg(scope)
                .arg(formatWrappableFormulaHtml(fs.hillFormula))
                .arg(fs.exactMass, 0, 'f', 4)
                .arg(fs.exactMass + 1.007276, 0, 'f', 4)
                .arg(fs.exactMass + 22.989218, 0, 'f', 4)
                .arg(fs.molecularWeight, 0, 'f', 2)
                .arg(QString::fromStdString(fs.elementalAnalysis).toHtmlEscaped()));
        }
    }
}

// ============================================================================
// Wayland-Safe Same-Surface Rich In-Place Canvas Text / Atom / Stereo / TLC Editor!
// ============================================================================
void MainWindow::onInlineAtomEditorRequested(uint32_t atomId, QPointF /*anchorLocalPx*/, QString /*currentLabel*/) {
    uint64_t expectedGen = controller_->docGeneration();
    QTimer::singleShot(0, this, [this, atomId, expectedGen]() {
        if (controller_->docGeneration() != expectedGen) return;
        commitActiveInlineEditor();
        const Atom* a = controller_->graph().findAtom(atomId);
        if (!a) return;

        Vec2 docAnchor = a->pos;
        QPoint livePx = controller_->docToScreenPx(docAnchor).toPoint();
        QString liveMarkup = QString::fromStdString(controller_->graph().editableAtomInitialMarkup(atomId));
        QString fam = QString::fromStdString(!a->customFontFamily.empty() ? a->customFontFamily : controller_->style().fontFamily);
        float fs = (a->customFontSizePt > 1.0f) ? a->customFontSizePt : controller_->style().fontSizePt;
        ColorRGBA initCol = a->customColor.value_or(controller_->style().defaultInkColor);

        VectorSceneSkipFilter skip;
        skip.skipAtomLabelId = atomId;
        editBackdrop_->setSkipFilter(skip);
        canvasStack_->setCurrentIndex(1);

        inlineEditor_->openAtParentPos(
            livePx,
            docAnchor,
            fam,
            fs,
            controller_->pixelsPerPt(),
            initCol,
            liveMarkup,
            i18n::tr(language_, "输入元素或官能团 (如 O, NHBoc, CF3, B(OH)2, 13CH3)..."),
            /*singleLineAtomMode=*/true,
            [this, atomId, expectedGen](const InlineRichEditResult& res) {
                if (controller_->docGeneration() != expectedGen) return;
                controller_->commitInlineAtomLabel(
                    atomId,
                    res.markupText,
                    res.fontChanged ? res.fontFamily.toStdString() : std::string{},
                    res.sizeChanged ? res.fontSizePt : 0.0f,
                    res.colorChanged ? std::optional<ColorRGBA>(res.color) : std::nullopt);
            },
            [this]() {
                editBackdrop_->setSkipFilter({});
                if (canvasStack_) canvasStack_->setCurrentIndex(0);
                if (vulkanWin_) vulkanWin_->requestUpdate();
                restoreCanvasKeyboardFocus();
            });
    });
}

void MainWindow::onInlineCaptionEditorRequested(Vec2 posPt,
                                                QPointF /*anchorLocalPx*/,
                                                uint32_t existingId,
                                                QString currentText,
                                                CaptionOwnerKind newOwnerKind,
                                                uint32_t newOwnerId) {
    uint64_t expectedGen = controller_->docGeneration();
    QTimer::singleShot(0, this, [this, posPt, existingId, currentText, newOwnerKind, newOwnerId, expectedGen]() {
        if (controller_->docGeneration() != expectedGen) return;
        commitActiveInlineEditor();
        const TextCaption* tc = (existingId != 0) ? controller_->graph().findCaption(existingId) : nullptr;
        if (existingId != 0 && !tc) return;

        Vec2 docAnchor = tc ? tc->pos : posPt;
        QPoint livePx = controller_->docToScreenPx(docAnchor).toPoint();
        QString liveText = tc ? QString::fromStdString(tc->text) : currentText;
        QString fam = QString::fromStdString((tc && !tc->fontFamily.empty()) ? tc->fontFamily : controller_->activeOrSelectedFontFamily());
        float fs = tc ? tc->fontSizePt : controller_->activeOrSelectedFontSizePt();
        ColorRGBA initCol = tc ? tc->color : controller_->activeInkColor();

        VectorSceneSkipFilter skip;
        skip.skipCaptionId = existingId;
        editBackdrop_->setSkipFilter(skip);
        canvasStack_->setCurrentIndex(1);

        QString placeholder = (newOwnerKind == CaptionOwnerKind::ArrowAbove || newOwnerKind == CaptionOwnerKind::ArrowBelow)
            ? i18n::tr(language_, "输入反应条件 (如 Pd(PPh3)4, K2CO3, THF, 80 °C; Shift+Enter 换行)...")
            : i18n::tr(language_, "输入文本、试剂或构型标识 (Enter 确认, Shift+Enter 换行)...");

        inlineEditor_->openAtParentPos(
            livePx,
            docAnchor,
            fam,
            fs,
            controller_->pixelsPerPt(),
            initCol,
            liveText,
            placeholder,
            /*singleLineAtomMode=*/false,
            [this, docAnchor, existingId, newOwnerKind, newOwnerId, expectedGen](const InlineRichEditResult& res) {
                if (controller_->docGeneration() != expectedGen) return;
                controller_->commitInlineCaption(
                    docAnchor,
                    existingId,
                    res.markupText,
                    res.fontChanged ? res.fontFamily.toStdString() : std::string{},
                    res.sizeChanged ? res.fontSizePt : 0.0f,
                    res.colorChanged ? std::optional<ColorRGBA>(res.color) : std::nullopt,
                    newOwnerKind,
                    newOwnerId,
                    res.layoutChanged ? std::optional<float>(res.wrapWidthPt) : std::nullopt,
                    res.layoutChanged ? std::optional<float>(res.boxHeightPt) : std::nullopt);
            },
            [this]() {
                editBackdrop_->setSkipFilter({});
                if (canvasStack_) canvasStack_->setCurrentIndex(0);
                if (vulkanWin_) vulkanWin_->requestUpdate();
                restoreCanvasKeyboardFocus();
            },
            tc ? tc->wrapWidthPt : 0.0f,
            tc ? tc->boxHeightPt : 0.0f);
    });
}

void MainWindow::onInlineTlcLaneEditorRequested(uint32_t tlcId, int fieldCode, QPointF anchorLocalPx, QString currentText) {
    uint64_t expectedGen = controller_->docGeneration();
    Vec2 docAnchor = controller_->screenToDocPt(anchorLocalPx);
    QTimer::singleShot(0, this, [this, tlcId, fieldCode, docAnchor, currentText, expectedGen]() {
        if (controller_->docGeneration() != expectedGen) return;
        commitActiveInlineEditor();
        const TlcPlateAnnotation* tp = controller_->graph().findTlcPlate(tlcId);
        if (!tp) return;

        QString liveText = currentText;
        if (fieldCode == TlcHitSub::EluentHeader) {
            liveText = QString::fromStdString(tp->eluentText);
        } else if (fieldCode >= 0 && fieldCode < TlcHitSub::LaneBase) {
            liveText = (fieldCode < int(tp->laneCaptions.size())) ? QString::fromStdString(tp->laneCaptions[size_t(fieldCode)]) : QString();
        } else if (fieldCode >= TlcHitSub::RfLabelBase) {
            int si = fieldCode - TlcHitSub::RfLabelBase;
            if (si < 0 || si >= int(tp->spots.size())) return;
            const auto& sp = tp->spots[size_t(si)];
            liveText = QString::number(sp.rf, 'f', std::clamp(sp.rfDecimals, 2, 4));
        }

        VectorSceneSkipFilter skip;
        skip.skipTlcId = tlcId;
        skip.skipTlcSub = (fieldCode >= 0 && fieldCode < TlcHitSub::LaneBase) ? (TlcHitSub::LaneBase + fieldCode) : fieldCode;
        editBackdrop_->setSkipFilter(skip);
        canvasStack_->setCurrentIndex(1);

        QString placeholder = i18n::tr(language_, "输入泳道名称 (如 原料 / 共点 / 产物)...");
        if (fieldCode == TlcHitSub::EluentHeader) placeholder = i18n::tr(language_, "输入顶部展开剂 (如 PE / EtOAc = 4 : 1)...");
        else if (fieldCode >= TlcHitSub::RfLabelBase) placeholder = i18n::tr(language_, "输入斑点精确 Rf 值 (0.00 ~ 1.00)...");

        inlineEditor_->openAtParentPos(
            controller_->docToScreenPx(docAnchor).toPoint(),
            docAnchor,
            QString::fromStdString(controller_->style().fontFamily),
            std::max(8.0f, controller_->style().fontSizePt * 0.85f),
            controller_->pixelsPerPt(),
            ColorRGBA::fromHex(0x1E293B),
            liveText,
            placeholder,
            /*singleLineAtomMode=*/true,
            [this, tlcId, fieldCode, expectedGen](const InlineRichEditResult& res) {
                if (controller_->docGeneration() != expectedGen) return;
                controller_->commitInlineTlcLaneCaption(tlcId, fieldCode, res.markupText);
            },
            [this]() {
                editBackdrop_->setSkipFilter({});
                if (canvasStack_) canvasStack_->setCurrentIndex(0);
                if (vulkanWin_) vulkanWin_->requestUpdate();
                restoreCanvasKeyboardFocus();
            });
    });
}

// ============================================================================
// Rich Chemistry Right-Click Context Menu:
// Single-Stereocenter Checkable `(R)/(S)/(E)/(Z)` Toggle + Interactive TLC Editor + Copy As!
// ============================================================================
void MainWindow::onCanvasContextMenu(QPointF localPx, QPoint globalPos) {
    Vec2 docPt = controller_->screenToDocPt(localPx);
    controller_->onMouseMoved(localPx, Qt::NoButton, Qt::NoModifier);
    HitResult hit = controller_->overlay().hoverHit;

    QMenu menu(this);

    if (controller_->isImageCropActive()) {
        menu.addAction(i18n::tr(language_, "完成裁剪 (Enter)"), this, [this]() {
            controller_->commitImageCrop();
        });
        menu.addAction(i18n::tr(language_, "取消裁剪 (Esc)"), this, [this]() {
            controller_->cancelImageCrop();
        });
        menu.exec(globalPos);
        return;
    }

    // 1. Single-Stereocenter CIP `(R)/(S)` or `(E)/(Z)` checkable toggle ONLY when right-clicking a stereocenter!
    bool cipCurrentlyShown = false;
    std::string cip = controller_->perceiveHitCIP(hit, &cipCurrentlyShown);
    if (!cip.empty()) {
        QAction* actCip = menu.addAction(i18n::tr(language_, "显示此立体中心构型标识 %1").arg(QString::fromStdString(cip)));
        actCip->setCheckable(true);
        actCip->setChecked(cipCurrentlyShown);
        QFont bf = actCip->font();
        bf.setBold(true);
        actCip->setFont(bf);
        connect(actCip, &QAction::triggered, this, [this, hit]() {
            controller_->toggleOrApplyHitCIP(hit);
        });
        menu.addSeparator();
    }

    if (hit.kind == HitKind::Atom) {
        if (const Atom* a = controller_->graph().findAtom(hit.id)) {
            uint32_t aid = a->id;
            Vec2 apos = a->pos;
            std::string initMarkup = controller_->graph().editableAtomInitialMarkup(aid);
            menu.addAction(i18n::tr(language_, "编辑原子 / 基团标签"), this, [this, aid, apos, initMarkup]() {
                onInlineAtomEditorRequested(aid, controller_->docToScreenPx(apos), QString::fromStdString(initMarkup));
            });
            if (!a->customLabel.empty()) {
                menu.addAction(i18n::tr(language_, "展开缩写基团 '%1' 为显式结构 (Ctrl+Shift+E)").arg(QString::fromStdString(stripChemMarkup(a->customLabel))),
                               this, [this]() { controller_->expandSelectedOrHoveredNicknames(); });
            }
            if (controller_->graph().hasValenceWarning(a->id)) {
                menu.addAction(i18n::tr(language_, "忽略此原子的化合价预警"), this, [this, aid]() {
                    if (Atom* ma = controller_->graph().findAtomMutable(aid)) {
                        ma->ignoreValenceWarning = true;
                        emit controller_->sceneChanged();
                    }
                });
            }
            menu.addSeparator();
        }
    } else if (hit.kind == HitKind::Bond) {
        uint32_t bid = hit.id;
        // Ring fill / ring shadow of the smallest ring through this bond
        {
            auto ring = controller_->graph().findSmallestRingForBond(bid);
            uint32_t rfId = 0;
            FillStyle curStyle = FillStyle::Solid;
            if (ring.size() >= 3) {
                std::vector<uint32_t> s2 = ring;
                std::sort(s2.begin(), s2.end());
                for (const auto& rf : controller_->graph().ringFills()) {
                    std::vector<uint32_t> s1 = rf.atomIds;
                    std::sort(s1.begin(), s1.end());
                    if (s1 == s2) { rfId = rf.id; curStyle = rf.style; break; }
                }
            }
            if (ring.size() >= 3) {
                QMenu* ringMenu = menu.addMenu(i18n::tr(language_, "环填充 / 环阴影"));
                const struct { const char* zh; FillStyle st; } items[3] = {
                    {"平涂填充", FillStyle::Solid}, {"阴影 (Shaded)", FillStyle::Shaded}, {"渐隐 (Faded)", FillStyle::Faded}};
                for (const auto& it : items) {
                    QAction* a = ringMenu->addAction(i18n::tr(language_, it.zh));
                    a->setCheckable(true);
                    a->setChecked(rfId != 0 && curStyle == it.st);
                    const FillStyle fs = it.st;
                    connect(a, &QAction::triggered, this, [this, ring, rfId, fs]() {
                        controller_->undoStack().pushState(controller_->graph());
                        ColorRGBA col = controller_->activeRingFillColor();
                        if (rfId != 0) {
                            if (const RingFill* rf = controller_->graph().findRingFill(rfId)) col = rf->color;
                        }
                        controller_->graph().setOrUpdateRingFill(ring, col, fs);
                        emit controller_->sceneChanged();
                    });
                }
                ringMenu->addSeparator();
                ringMenu->addAction(i18n::tr(language_, "填充颜色..."), this, [this, ring, rfId]() {
                    ColorRGBA cur = controller_->activeRingFillColor();
                    FillStyle st = controller_->activeRingFillStyle();
                    if (const RingFill* rf = controller_->graph().findRingFill(rfId)) { cur = rf->color; st = rf->style; }
                    QColor chosen = QColorDialog::getColor(QColor::fromRgbF(cur.r, cur.g, cur.b), this, i18n::tr(language_, "选择环填充颜色"));
                    if (!chosen.isValid()) return;
                    controller_->undoStack().pushState(controller_->graph());
                    controller_->graph().setOrUpdateRingFill(ring, {float(chosen.redF()), float(chosen.greenF()), float(chosen.blueF()),
                                                                     st == FillStyle::Solid ? std::max(0.34f, cur.a) : 1.0f}, st);
                    emit controller_->sceneChanged();
                });
                if (rfId != 0) {
                    ringMenu->addAction(i18n::tr(language_, "移除环填充"), this, [this, rfId]() {
                        controller_->undoStack().pushState(controller_->graph());
                        controller_->graph().removeRingFill(rfId);
                        emit controller_->sceneChanged();
                    });
                }
                menu.addSeparator();
            }
        }
        menu.addAction(i18n::tr(language_, "将此键置于前层 Front — 下层交叉键自动留白断口 (F2)"), this, [this, bid]() {
            controller_->bringBondToFront(bid);
        });
        menu.addAction(i18n::tr(language_, "将此键置于后层 Back — 与前层交叉处自动留白断口 (F3)"), this, [this, bid]() {
            controller_->undoStack().pushState(controller_->graph());
            controller_->graph().sendBondsToBack({bid});
            emit controller_->sceneChanged();
        });
        menu.addSeparator();
    } else if (hit.kind == HitKind::Caption) {
        if (const TextCaption* tc = controller_->graph().findCaption(hit.id)) {
            uint32_t tcid = tc->id;
            Vec2 tcpos = tc->pos;
            QString curTxt = QString::fromStdString(tc->text);
            menu.addAction(i18n::tr(language_, "编辑文本与字体颜色"), this, [this, tcpos, tcid, curTxt]() {
                onInlineCaptionEditorRequested(tcpos, controller_->docToScreenPx(tcpos), tcid, curTxt, CaptionOwnerKind::None, 0);
            });
            if (tc->ownerKind == CaptionOwnerKind::StereoAtom || tc->ownerKind == CaptionOwnerKind::StereoBond) {
                if (!tc->isAutoText) {
                    menu.addAction(i18n::tr(language_, "恢复自动感知构型文字"), this, [this, tcid]() {
                        if (TextCaption* mtc = controller_->graph().findCaptionMutable(tcid)) {
                            controller_->undoStack().pushState(controller_->graph());
                            mtc->isAutoText = true;
                            IoChemBridge::refreshAutoCIP(controller_->graph(), controller_->style().fontSizePt);
                            emit controller_->sceneChanged();
                        }
                    });
                }
                if (tc->hasCustomOffset) {
                    menu.addAction(i18n::tr(language_, "恢复默认立体构型位置"), this, [this, tcid]() {
                        if (TextCaption* mtc = controller_->graph().findCaptionMutable(tcid)) {
                            controller_->undoStack().pushState(controller_->graph());
                            mtc->hasCustomOffset = false;
                            controller_->graph().syncOwnedCaptions();
                            emit controller_->sceneChanged();
                        }
                    });
                }
            }
            menu.addSeparator();
        }
    } else if (hit.kind == HitKind::Curve) {
        // Applying a fill closes the pen curve. Shaded and faded fills also hide its outline.
        if (const PenCurve* cv = controller_->graph().findCurve(hit.id)) {
            const uint32_t cid = cv->id;
            auto mutateCurve = [this, cid](auto&& fn) {
                if (PenCurve* mc = controller_->graph().findCurveMutable(cid)) {
                    controller_->undoStack().pushState(controller_->graph());
                    fn(*mc);
                    controller_->graph().bumpRevision();
                    emit controller_->sceneChanged();
                }
            };
            QMenu* fillMenu = menu.addMenu(i18n::tr(language_, "钢笔形状填充 / 阴影"));
            const struct { const char* zh; FillStyle st; } items[4] = {
                {"无填充", FillStyle::None}, {"实心填充 (Filled)", FillStyle::Solid},
                {"阴影 (Shaded)", FillStyle::Shaded}, {"渐隐 (Faded)", FillStyle::Faded}};
            for (const auto& it : items) {
                QAction* a = fillMenu->addAction(i18n::tr(language_, it.zh));
                a->setCheckable(true);
                a->setChecked(cv->fill == it.st);
                const FillStyle fs = it.st;
                connect(a, &QAction::triggered, this, [mutateCurve, fs]() {
                    mutateCurve([fs](PenCurve& c) {
                        c.fill = fs;
                        if (fs != FillStyle::None) {
                            c.closed = true;
                            c.startTip = ArrowTipStyle::None;
                            c.endTip = ArrowTipStyle::None;
                        }
                        c.hideOutline = (fs == FillStyle::Shaded || fs == FillStyle::Faded);
                    });
                });
            }
            fillMenu->addSeparator();
            fillMenu->addAction(i18n::tr(language_, "填充颜色..."), this, [this, cid, mutateCurve]() {
                const PenCurve* c0 = controller_->graph().findCurve(cid);
                if (!c0) return;
                const ColorRGBA cur = c0->fillColor.value_or(c0->color);
                QColor chosen = QColorDialog::getColor(QColor::fromRgbF(cur.r, cur.g, cur.b), this, i18n::tr(language_, "选择填充颜色"));
                if (!chosen.isValid()) return;
                const ColorRGBA nc{float(chosen.redF()), float(chosen.greenF()), float(chosen.blueF()), 1.0f};
                mutateCurve([nc](PenCurve& c) {
                    c.fillColor = nc;
                    if (c.fill == FillStyle::None) { c.fill = FillStyle::Shaded; c.closed = true; c.hideOutline = true; }
                });
            });
            if (cv->fill != FillStyle::None) {
                QAction* outlineAct = fillMenu->addAction(i18n::tr(language_, "显示轮廓线"));
                outlineAct->setCheckable(true);
                outlineAct->setChecked(!cv->hideOutline);
                connect(outlineAct, &QAction::triggered, this, [mutateCurve](bool on) {
                    mutateCurve([on](PenCurve& c) { c.hideOutline = !on; });
                });
            }
            QAction* closedAct = menu.addAction(i18n::tr(language_, "闭合曲线"));
            closedAct->setCheckable(true);
            closedAct->setChecked(cv->closed || cv->fill != FillStyle::None);
            closedAct->setEnabled(cv->fill == FillStyle::None);
            connect(closedAct, &QAction::triggered, this, [mutateCurve](bool on) {
                mutateCurve([on](PenCurve& c) { c.closed = on; });
            });
            menu.addSeparator();
        }
    } else if (hit.kind == HitKind::Symbol) {
        uint32_t sid = hit.id;
        menu.addAction(i18n::tr(language_, "设置电荷 / 符号颜色..."), this, [this, sid]() {
            if (ChemSymbolAnnotation* s = controller_->graph().findSymbolMutable(sid)) {
                QColor chosen = QColorDialog::getColor(QColor::fromRgbF(s->color.r, s->color.g, s->color.b), this, i18n::tr(language_, "选择符号颜色"));
                if (chosen.isValid()) {
                    controller_->undoStack().pushState(controller_->graph());
                    s->color = {float(chosen.redF()), float(chosen.greenF()), float(chosen.blueF()), 1.0f};
                    emit controller_->sceneChanged();
                }
            }
        });
        menu.addSeparator();
    } else if (hit.kind == HitKind::TlcPlate) {
        uint32_t tid = hit.id;
        int subIdx = hit.subIndex;
        menu.addAction(i18n::tr(language_, "编辑 TLC 板内容 (泳道名称 / 展开剂 / 斑点列表)..."), this, [this, tid]() {
            onEditTlcPlateDialog(tid);
        });
        if (subIdx >= 0 && subIdx < TlcHitSub::LaneBase) {
            menu.addAction(i18n::tr(language_, "切换此斑点 实心显色 / 紫外空心圈 (UV254)"), this, [this, tid, subIdx]() {
                if (TlcPlateAnnotation* tp = controller_->graph().findTlcPlateMutable(tid)) {
                    if (subIdx < int(tp->spots.size())) {
                        controller_->undoStack().pushState(controller_->graph());
                        tp->spots[size_t(subIdx)].hollowUv = !tp->spots[size_t(subIdx)].hollowUv;
                        emit controller_->sceneChanged();
                    }
                }
            });
            menu.addAction(i18n::tr(language_, "更改此斑点颜色..."), this, [this, tid, subIdx]() {
                if (TlcPlateAnnotation* tp = controller_->graph().findTlcPlateMutable(tid)) {
                    if (subIdx < int(tp->spots.size())) {
                        ColorRGBA c = tp->spots[size_t(subIdx)].color;
                        QColor chosen = QColorDialog::getColor(QColor::fromRgbF(c.r, c.g, c.b), this, i18n::tr(language_, "选择斑点显色颜色"));
                        if (chosen.isValid()) {
                            controller_->undoStack().pushState(controller_->graph());
                            tp->spots[size_t(subIdx)].color = {float(chosen.redF()), float(chosen.greenF()), float(chosen.blueF()), 0.90f};
                            emit controller_->sceneChanged();
                        }
                    }
                }
            });
            if (const TlcPlateAnnotation* ctp = controller_->graph().findTlcPlate(tid); ctp && subIdx < int(ctp->spots.size())) {
                QAction* actSpotRf = menu.addAction(i18n::tr(language_, "显示此斑点 Rf 值"));
                actSpotRf->setCheckable(true);
                actSpotRf->setChecked(ctp->spots[size_t(subIdx)].showRf);
                connect(actSpotRf, &QAction::triggered, this, [this, tid, subIdx](bool on) {
                    if (TlcPlateAnnotation* tp = controller_->graph().findTlcPlateMutable(tid)) {
                        if (subIdx < int(tp->spots.size())) {
                            controller_->undoStack().pushState(controller_->graph());
                            tp->spots[size_t(subIdx)].showRf = on;
                            emit controller_->sceneChanged();
                        }
                    }
                });
            }
            menu.addAction(i18n::tr(language_, "删除此斑点"), this, [this, tid, subIdx]() {
                if (TlcPlateAnnotation* tp = controller_->graph().findTlcPlateMutable(tid)) {
                    if (subIdx < int(tp->spots.size())) {
                        controller_->undoStack().pushState(controller_->graph());
                        tp->spots.erase(tp->spots.begin() + subIdx);
                        emit controller_->sceneChanged();
                    }
                }
            });
        } else {
            menu.addAction(i18n::tr(language_, "在此位置添加斑点"), this, [this, tid, docPt]() {
                if (TlcPlateAnnotation* tp = controller_->graph().findTlcPlateMutable(tid)) {
                    float yBase = tp->rect.minY + tp->rect.height() * tp->baselineRatio;
                    float yFront = tp->rect.minY + tp->rect.height() * tp->solventFrontRatio;
                    float rf = std::clamp((yBase - docPt.y) / std::max(5.0f, yBase - yFront), 0.02f, 0.98f);
                    int lane = std::clamp(int(((docPt.x - tp->rect.minX) / std::max(5.0f, tp->rect.width())) * tp->numLanes), 0, tp->numLanes - 1);
                    controller_->undoStack().pushState(controller_->graph());
                    TlcSpot nsp{lane, rf, 3.0f, 0.0f, false, true, ColorRGBA::fromHex(0xDC2626, 0.90f)};
                    nsp.id = controller_->graph().allocateTlcSpotId();
                    tp->spots.push_back(nsp);
                    emit controller_->sceneChanged();
                }
            });
        }
        menu.addAction(i18n::tr(language_, "切换显示全部斑点 Rf 数值"), this, [this, tid]() {
            if (TlcPlateAnnotation* tp = controller_->graph().findTlcPlateMutable(tid)) {
                controller_->undoStack().pushState(controller_->graph());
                tp->showRfLabels = !tp->showRfLabels;
                emit controller_->sceneChanged();
            }
        });
        menu.addSeparator();
    } else if (hit.kind == HitKind::StoichiometryTable) {
        uint32_t stId = hit.id;
        menu.addAction(i18n::tr(language_, "编辑反应投料表 (修改当量 / 质量 / 摩尔 / 密度 / 产率)..."), this, [this, stId]() {
            onEditStoichiometryTableDialog(stId);
        });
        menu.addAction(i18n::tr(language_, "复制投料表 (可直接粘贴至 Word / Excel)"), this, [this, stId]() {
            if (const StoichiometryTableAnnotation* st = controller_->graph().findStoichiometryTable(stId)) {
                copyStoichiometryTableToClipboard(*st, false);
            }
        });
        menu.addAction(i18n::tr(language_, "复制完整实验记录模板 (含 Experiment Number / Protocol / Result)"), this, [this, stId]() {
            if (const StoichiometryTableAnnotation* st = controller_->graph().findStoichiometryTable(stId)) {
                copyStoichiometryTableToClipboard(*st, true);
            }
        });
        menu.addAction(i18n::tr(language_, "自动贴合表格尺寸"), this, [this, stId]() {
            if (StoichiometryTableAnnotation* st = controller_->graph().findStoichiometryTableMutable(stId)) {
                controller_->undoStack().pushState(controller_->graph());
                autoSizeStoichiometryTableRect(*st, {st->rect.minX, st->rect.minY}, controller_->style().fontFamily);
                controller_->graph().bumpRevision();
                controller_->selectStoichiometryTable(stId);
            }
        });
        menu.addAction(i18n::tr(language_, "删除投料表"), this, [this, stId]() {
            controller_->undoStack().pushState(controller_->graph());
            controller_->graph().removeStoichiometryTable(stId);
            controller_->clearSelection();
            emit controller_->sceneChanged();
        });
        menu.addSeparator();
    } else if (hit.kind == HitKind::ImageBody || hit.kind == HitKind::ImageCorner ||
               hit.kind == HitKind::ImageEdge || hit.kind == HitKind::ImageRotateHandle) {
        const uint32_t imgId = hit.id;
        if (const CanvasImageAnnotation* im = controller_->graph().findImage(imgId)) {
            menu.addAction(i18n::tr(language_, "裁剪图片..."), this, [this, imgId]() {
                controller_->beginImageCrop(imgId);
            });
            if (im->blob && !im->blob->encodedBytes.empty()) {
                QByteArray raw(reinterpret_cast<const char*>(im->blob->encodedBytes.data()),
                               qsizetype(im->blob->encodedBytes.size()));
                if (ClipboardCodec::extractCdxmlFromPng(raw).has_value()) {
                    menu.addAction(i18n::tr(language_, "还原为可编辑化学结构 (双击)"), this, [this, imgId]() {
                        controller_->unpackEmbeddedCdxmlFromImage(imgId);
                    });
                }
            }
            QMenu* xformMenu = menu.addMenu(i18n::tr(language_, "旋转与拉伸"));
            xformMenu->addAction(i18n::tr(language_, "顺时针旋转 90°"), this, [this, imgId]() {
                controller_->rotateImageByDeg(imgId, 90.0f);
            });
            xformMenu->addAction(i18n::tr(language_, "逆时针旋转 90°"), this, [this, imgId]() {
                controller_->rotateImageByDeg(imgId, -90.0f);
            });
            xformMenu->addAction(i18n::tr(language_, "旋转 180°"), this, [this, imgId]() {
                controller_->rotateImageByDeg(imgId, 180.0f);
            });
            const float curRot = im->rotationDeg;
            xformMenu->addAction(i18n::tr(language_, "精确设定旋转角度 (当前 %1°)...").arg(curRot, 0, 'f', 1), this, [this, imgId, curRot]() {
                bool ok = false;
                double v = QInputDialog::getDouble(
                    this,
                    i18n::tr(language_, "设定图片旋转角度"),
                    i18n::tr(language_, "目标旋转角度 (度, -180° ~ 180°):"),
                    curRot, -180.0, 180.0, 1, &ok);
                if (ok) controller_->setImageRotationDeg(imgId, float(v));
            });
            xformMenu->addAction(i18n::tr(language_, "重置旋转角度 (0°)"), this, [this, imgId]() {
                controller_->setImageRotationDeg(imgId, 0.0f);
            });
            xformMenu->addSeparator();
            xformMenu->addAction(i18n::tr(language_, "水平镜像翻转 (Ctrl+Shift+H)"), this, [this, imgId]() {
                controller_->selectSingleImage(imgId);
                controller_->flipSelectionHorizontal();
            });
            xformMenu->addAction(i18n::tr(language_, "垂直镜像翻转 (Ctrl+Shift+V)"), this, [this, imgId]() {
                controller_->selectSingleImage(imgId);
                controller_->flipSelectionVertical();
            });
            xformMenu->addSeparator();
            QAction* lockAct = xformMenu->addAction(i18n::tr(language_, "锁定纵横比 (边角缩放)"));
            lockAct->setCheckable(true);
            lockAct->setChecked(im->lockAspectRatio);
            connect(lockAct, &QAction::triggered, this, [this, imgId](bool locked) {
                controller_->setImageLockAspectRatio(imgId, locked);
            });
            xformMenu->addAction(i18n::tr(language_, "恢复图片原始宽高比"), this, [this, imgId]() {
                controller_->resetImageAspectRatio(imgId);
            });

            if (im->zOrder <= 0) {
                menu.addAction(i18n::tr(language_, "置于化学结构之上"), this, [this, imgId]() {
                    controller_->setImageZOrder(imgId, 1);
                });
            } else {
                menu.addAction(i18n::tr(language_, "置于化学结构之下"), this, [this, imgId]() {
                    controller_->setImageZOrder(imgId, -1);
                });
            }
            menu.addSeparator();
            menu.addAction(i18n::tr(language_, "剪切图片 (Ctrl+X)"), this, [this, imgId]() {
                controller_->selectSingleImage(imgId);
                controller_->cutSelectionToClipboard();
            });
            menu.addAction(i18n::tr(language_, "复制图片 (Ctrl+C)"), this, [this, imgId]() {
                controller_->selectSingleImage(imgId);
                controller_->copySelectionToClipboard();
            });
            menu.addAction(i18n::tr(language_, "删除图片 (Delete)"), this, [this, imgId]() {
                controller_->selectSingleImage(imgId);
                controller_->deleteSelectionOrHovered();
            });
            menu.addSeparator();
        }
    }

    if (!controller_->overlay().sel.bonds.empty()) {
        menu.addAction(i18n::tr(language_, "选中化学键置于前层 Front (F2)"), controller_, &ChemCanvasController::bringHoveredOrSelectedBondsToFront);
        menu.addAction(i18n::tr(language_, "选中化学键置于后层 Back (F3)"), controller_, &ChemCanvasController::sendHoveredOrSelectedBondsToBack);
        menu.addSeparator();
    }

    float curAngVal = 0.0f;
    if (controller_->selectedBondAngleDeg(curAngVal)) {
        menu.addAction(i18n::tr(language_, "精确设定键角 ∠ABC (当前 %1°)...").arg(curAngVal, 0, 'f', 1), this, [this, curAngVal]() {
            bool ok = false;
            double v = QInputDialog::getDouble(this, i18n::tr(language_, "精确调整键角 ∠ABC"), i18n::tr(language_, "目标键角 (度, 5° ~ 179.5°):"), curAngVal, 5.0, 179.5, 1, &ok);
            if (ok) controller_->setSelectedBondAngleDeg(float(v));
        });
    }

    if (!controller_->overlay().sel.empty()) {
        menu.addAction(i18n::tr(language_, "水平镜像翻转 (Ctrl+Shift+H)"), controller_, &ChemCanvasController::flipSelectionHorizontal);
        menu.addAction(i18n::tr(language_, "垂直镜像翻转 (Ctrl+Shift+V)"), controller_, &ChemCanvasController::flipSelectionVertical);
        QMenu* alignMenu = menu.addMenu(i18n::tr(language_, "选中对象边缘对齐与分布"));
        alignMenu->addAction(i18n::tr(language_, "左边缘对齐 (Align Left Edges)"), controller_, &ChemCanvasController::alignSelectionLeft);
        alignMenu->addAction(i18n::tr(language_, "右边缘对齐 (Align Right Edges)"), controller_, &ChemCanvasController::alignSelectionRight);
        alignMenu->addAction(i18n::tr(language_, "顶边缘对齐 (Align Top Edges)"), controller_, &ChemCanvasController::alignSelectionTop);
        alignMenu->addAction(i18n::tr(language_, "底边缘对齐 (Align Bottom Edges)"), controller_, &ChemCanvasController::alignSelectionBottom);
        alignMenu->addSeparator();
        alignMenu->addAction(i18n::tr(language_, "横向垂直居中对齐 (Ctrl+Shift+M)"), controller_, &ChemCanvasController::alignSelectionVerticalMiddle);
        alignMenu->addAction(i18n::tr(language_, "纵向水平中心对齐"), controller_, &ChemCanvasController::alignSelectionHorizontalCenter);
        alignMenu->addAction(i18n::tr(language_, "水平等间隙分布"), controller_, &ChemCanvasController::distributeSelectionHorizontally);
        alignMenu->addAction(i18n::tr(language_, "垂直等间隙分布"), controller_, &ChemCanvasController::distributeSelectionVertically);
    }

    if (!controller_->overlay().sel.atoms.empty() || hit.kind == HitKind::Atom || hit.kind == HitKind::Bond) {
        menu.addAction(i18n::tr(language_, "在独立 3D 建模与量子化学工作台中打开选中结构…"),
                       this, &MainWindow::onOpenSelectionIn3DWorkbench);
        menu.addAction(i18n::tr(language_, "在结构下方生成 IUPAC 系统命名 (Ctrl+N)"), this, &MainWindow::onGenerateIupacCaptionBelowSelection);
        menu.addSeparator();
    }
    if (!controller_->overlay().sel.arrows.empty() ||
        (!controller_->overlay().sel.atoms.empty() && !controller_->graph().arrows().empty())) {
        menu.addAction(i18n::tr(language_, "从选中反应自动生成投料表..."), this, &MainWindow::onOpenStoichiometryGrid);
        menu.addSeparator();
    }

    if (controller_->overlay().sel.atoms.size() >= 2) {
        menu.addAction(i18n::tr(language_, "添加多中心金属配位连接点 ηⁿ (*)"), this, [this]() {
            controller_->addMultiCenterOrVariableAttachmentOnSelection(false);
        });
        menu.addAction(i18n::tr(language_, "添加可变位置取代基连接点 (邻/间/对)"), this, [this]() {
            controller_->addMultiCenterOrVariableAttachmentOnSelection(true);
        });
        QMenu* contractMenu = menu.addMenu(i18n::tr(language_, "折叠选中取代基为官能团缩写"));
        for (const char* nk : {"Boc", "Ph", "CF3", "tBu", "iPr", "Et", "Ac", "CO2Me", "OTBS"}) {
            QString qnk(nk);
            contractMenu->addAction(i18n::tr(language_, "折叠为 %1").arg(qnk), this, [this, qnk]() {
                controller_->contractSelectionToNickname(qnk.toStdString());
            });
        }
    }

    QMenu* copyAsSub = menu.addMenu(i18n::tr(language_, "复制为 (Copy As...)"));
    populateCopyAsMenu(copyAsSub);

    menu.addAction(i18n::tr(language_, "在此处原位插入文本框"), this, [this, docPt, localPx]() {
        onInlineCaptionEditorRequested(docPt, localPx, 0, QString(), CaptionOwnerKind::None, 0);
    });

    menu.exec(globalPos);
    restoreCanvasKeyboardFocus();
}

void MainWindow::onEditTlcPlateDialog(uint32_t tlcId) {
    commitActiveInlineEditor();
    TlcPlateAnnotation* tp = controller_->graph().findTlcPlateMutable(tlcId);
    if (!tp) return;

    QDialog dlg(this);
    dlg.setWindowTitle(i18n::tr(language_, "编辑 TLC 薄层层析板"));
    dlg.resize(700, 440);
    auto* vbox = new QVBoxLayout(&dlg);

    auto* form = new QFormLayout();
    auto* laneCountSpin = new QSpinBox(&dlg);
    laneCountSpin->setRange(1, 10);
    laneCountSpin->setValue(std::max(1, tp->numLanes));
    form->addRow(i18n::tr(language_, "泳道数量:"), laneCountSpin);

    QStringList curLanes;
    for (int i = 0; i < std::max(1, tp->numLanes); ++i) {
        curLanes << ((i < int(tp->laneCaptions.size())) ? QString::fromStdString(tp->laneCaptions[size_t(i)]) : QString::number(i + 1));
    }
    auto* laneNamesEdit = new QLineEdit(curLanes.join(", "), &dlg);
    laneNamesEdit->setPlaceholderText(i18n::tr(language_, "以逗号分隔，例如: 原料, 共点, 反应液, 产物"));
    form->addRow(i18n::tr(language_, "各泳道下方文字 (逗号分隔):"), laneNamesEdit);

    auto* eluentEdit = new QLineEdit(QString::fromStdString(tp->eluentText), &dlg);
    eluentEdit->setPlaceholderText(i18n::tr(language_, "可选，例如: PE / EtOAc = 4 : 1"));
    form->addRow(i18n::tr(language_, "顶部展开剂标注:"), eluentEdit);

    auto* showRfCheck = new QCheckBox(i18n::tr(language_, "显示斑点旁斜体 Rf 数值"), &dlg);
    showRfCheck->setChecked(tp->showRfLabels);
    form->addRow("", showRfCheck);
    vbox->addLayout(form);

    auto* spotTable = new QTableWidget(int(tp->spots.size()), 7, &dlg);
    spotTable->setHorizontalHeaderLabels({
        i18n::tr(language_, "泳道 (1..N)"), "Rf (0..1)", i18n::tr(language_, "半径 (pt)"),
        i18n::tr(language_, "拖尾 (0..2.5)"), i18n::tr(language_, "紫外空心 (0/1)"), i18n::tr(language_, "显示 Rf (0/1)"),
        i18n::tr(language_, "显色颜色")
    });
    spotTable->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);

    auto makeColorBtn = [&](ColorRGBA col) {
        auto* cb = new QPushButton(&dlg);
        QColor qc = QColor::fromRgbF(std::clamp(col.r, 0.0f, 1.0f), std::clamp(col.g, 0.0f, 1.0f), std::clamp(col.b, 0.0f, 1.0f));
        cb->setProperty("colHex", int(col.toHexRGB()));
        cb->setProperty("colAlpha", double(col.a));
        cb->setText(qc.name());
        QString fg = (qc.lightness() < 135) ? "#FFFFFF" : "#0F172A";
        cb->setStyleSheet(QString("background-color:%1; color:%2; font-weight:600; border-radius:4px; padding:2px 4px;").arg(qc.name(), fg));
        connect(cb, &QPushButton::clicked, &dlg, [this, cb, &dlg]() {
            QColor cur(uint32_t(cb->property("colHex").toInt()));
            QColor chosen = QColorDialog::getColor(cur, &dlg, i18n::tr(language_, "选择斑点显色颜色"));
            if (chosen.isValid()) {
                ColorRGBA nc{float(chosen.redF()), float(chosen.greenF()), float(chosen.blueF()), 0.90f};
                cb->setProperty("colHex", int(nc.toHexRGB()));
                cb->setProperty("colAlpha", 0.90);
                cb->setText(chosen.name());
                QString nfg = (chosen.lightness() < 135) ? "#FFFFFF" : "#0F172A";
                cb->setStyleSheet(QString("background-color:%1; color:%2; font-weight:600; border-radius:4px; padding:2px 4px;").arg(chosen.name(), nfg));
            }
        });
        return cb;
    };

    auto populateRow = [&](int r, const TlcSpot& sp) {
        int decs = std::clamp(int(sp.rfDecimals), 2, 4);
        spotTable->setItem(r, 0, new QTableWidgetItem(QString::number(sp.laneIndex + 1)));
        QString rfInit = QString::number(sp.rf, 'f', decs);
        auto* rfItem = new QTableWidgetItem(rfInit);
        rfItem->setData(Qt::UserRole, int(sp.id));
        rfItem->setData(Qt::UserRole + 1, double(sp.rf));
        rfItem->setData(Qt::UserRole + 2, rfInit);
        rfItem->setData(Qt::UserRole + 3, decs);
        spotTable->setItem(r, 1, rfItem);

        QString radInit = QString::number(sp.radiusPt, 'f', 2);
        auto* radItem = new QTableWidgetItem(radInit);
        radItem->setData(Qt::UserRole + 1, double(sp.radiusPt));
        radItem->setData(Qt::UserRole + 2, radInit);
        spotTable->setItem(r, 2, radItem);

        QString tailInit = QString::number(sp.tailing, 'f', 2);
        auto* tailItem = new QTableWidgetItem(tailInit);
        tailItem->setData(Qt::UserRole + 1, double(sp.tailing));
        tailItem->setData(Qt::UserRole + 2, tailInit);
        spotTable->setItem(r, 3, tailItem);

        spotTable->setItem(r, 4, new QTableWidgetItem(sp.hollowUv ? "1" : "0"));
        spotTable->setItem(r, 5, new QTableWidgetItem(sp.showRf ? "1" : "0"));
        spotTable->setCellWidget(r, 6, makeColorBtn(sp.color));
    };
    for (int i = 0; i < int(tp->spots.size()); ++i) populateRow(i, tp->spots[size_t(i)]);
    vbox->addWidget(spotTable);

    auto* rowBtns = new QHBoxLayout();
    auto* btnAddSpot = new QPushButton(i18n::tr(language_, "+ 新增斑点"), &dlg);
    auto* btnDelSpot = new QPushButton(i18n::tr(language_, "- 删除选中斑点"), &dlg);
    rowBtns->addWidget(btnAddSpot);
    rowBtns->addWidget(btnDelSpot);
    rowBtns->addStretch(1);
    vbox->addLayout(rowBtns);

    connect(btnAddSpot, &QPushButton::clicked, &dlg, [&]() {
        int r = spotTable->rowCount();
        spotTable->insertRow(r);
        populateRow(r, TlcSpot{0, 0.50f, 3.0f, 0.0f, false, true, ColorRGBA::fromHex(0x1D4ED8, 0.90f)});
    });
    connect(btnDelSpot, &QPushButton::clicked, &dlg, [&]() {
        int r = spotTable->currentRow();
        if (r >= 0) spotTable->removeRow(r);
    });

    auto* dlgBtns = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(dlgBtns, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(dlgBtns, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    vbox->addWidget(dlgBtns);

    if (dlg.exec() == QDialog::Accepted) {
        controller_->undoStack().pushState(controller_->graph());
        tp->numLanes = laneCountSpin->value();
        tp->eluentText = eluentEdit->text().trimmed().toStdString();
        tp->showRfLabels = showRfCheck->isChecked();

        QStringList parts = laneNamesEdit->text().split(',');
        tp->laneCaptions.clear();
        for (int i = 0; i < tp->numLanes; ++i) {
            tp->laneCaptions.push_back(i < parts.size() ? parts[i].trimmed().toStdString() : "");
        }

        tp->spots.clear();
        for (int r = 0; r < spotTable->rowCount(); ++r) {
            TlcSpot sp;
            if (auto* cb = qobject_cast<QPushButton*>(spotTable->cellWidget(r, 6))) {
                uint32_t hx = uint32_t(cb->property("colHex").toInt());
                float al = float(cb->property("colAlpha").toDouble());
                sp.color = ColorRGBA::fromHex(hx, al > 0.05f ? al : 0.90f);
            }
            auto* rfIt   = spotTable->item(r, 1);
            auto* radIt  = spotTable->item(r, 2);
            auto* tailIt = spotTable->item(r, 3);

            QString rfStr = rfIt->text().trimmed();
            if (rfStr == rfIt->data(Qt::UserRole + 2).toString()) {
                sp.rf = std::clamp(float(rfIt->data(Qt::UserRole + 1).toDouble()), 0.0f, 1.0f);
                sp.rfDecimals = std::clamp(rfIt->data(Qt::UserRole + 3).toInt(), 2, 4);
            } else {
                bool okRf = false;
                float parsedRf = rfStr.toFloat(&okRf);
                if (!okRf || !std::isfinite(parsedRf)) {
                    parsedRf = float(rfIt->data(Qt::UserRole + 1).toDouble());
                }
                sp.rf = std::clamp(parsedRf, 0.0f, 1.0f);
                int dotPos = rfStr.indexOf('.');
                sp.rfDecimals = (dotPos >= 0) ? std::clamp(int(rfStr.size()) - dotPos - 1, 2, 4) : 2;
            }

            auto parseOrKeep = [](QTableWidgetItem* it, float lo, float hi) -> float {
                QString s = it->text().trimmed();
                if (s == it->data(Qt::UserRole + 2).toString()) {
                    return std::clamp(float(it->data(Qt::UserRole + 1).toDouble()), lo, hi);
                }
                bool ok = false;
                float v = s.toFloat(&ok);
                if (!ok || !std::isfinite(v)) v = float(it->data(Qt::UserRole + 1).toDouble());
                return std::clamp(v, lo, hi);
            };

            uint32_t existingSpotId = uint32_t(rfIt->data(Qt::UserRole).toInt());
            sp.id        = (existingSpotId != 0) ? existingSpotId : controller_->graph().allocateTlcSpotId();
            sp.laneIndex = std::clamp(spotTable->item(r, 0)->text().toInt() - 1, 0, tp->numLanes - 1);
            sp.radiusPt  = parseOrKeep(radIt, 1.2f, 10.0f);
            sp.tailing   = parseOrKeep(tailIt, 0.0f, 2.5f);
            sp.hollowUv  = (spotTable->item(r, 4)->text().trimmed().toInt() != 0);
            sp.showRf    = (spotTable->item(r, 5)->text().trimmed().toInt() != 0);
            tp->spots.push_back(sp);
        }
        emit controller_->sceneChanged();
    }
    restoreCanvasKeyboardFocus();
}

// ============================================================================
// #40 Interactive Reaction Stoichiometry Table (GPU SDF + ELN Export)
// ============================================================================
void MainWindow::copyStoichiometryTableToClipboard(const StoichiometryTableAnnotation& table, bool includeElnTemplate) {
    auto* mime = new QMimeData();
    std::string html = exportStoichiometryTableHtml(table, includeElnTemplate);
    std::string tsv = exportStoichiometryTableTsv(table);
    mime->setHtml(QString::fromStdString(html));
    mime->setText(QString::fromStdString(tsv));
    ClipboardCodec::publishClipboardMimeData(mime);
    if (hintLabel_) {
        hintLabel_->setText(includeElnTemplate
            ? i18n::tr(language_, "已复制完整有机实验记录模板 (HTML + TSV，可直接粘贴至 Word / ELN)")
            : i18n::tr(language_, "已复制反应投料表 (Word 富文本表格 + Excel 制表符格式)"));
    }
}

bool MainWindow::runAbbreviationConfirmationDialog(ReactionDetectionResult& det) {
    if (!det.needsAbbreviationConfirmation()) return true;

    struct RowBinding {
        DetectedReactionSpecies* sp = nullptr;
        QCheckBox* chkInclude = nullptr;
        QComboBox* cmbCandidate = nullptr;
        QLineEdit* edtFormula = nullptr;
        QLabel* lblMw = nullptr;
        QCheckBox* chkUseDensity = nullptr;
    };

    std::vector<DetectedReactionSpecies*> targets;
    int drawnReactants = 0;
    int drawnProducts = 0;
    for (auto& sp : det.reactants) {
        if (sp.source == DetectedSpeciesSource::ReagentAbbreviation ||
            sp.source == DetectedSpeciesSource::AmbiguousAbbreviation ||
            sp.source == DetectedSpeciesSource::UnresolvedText) {
            targets.push_back(&sp);
        } else {
            ++drawnReactants;
        }
    }
    for (auto& sp : det.products) {
        if (sp.source == DetectedSpeciesSource::ReagentAbbreviation ||
            sp.source == DetectedSpeciesSource::AmbiguousAbbreviation ||
            sp.source == DetectedSpeciesSource::UnresolvedText) {
            targets.push_back(&sp);
        } else {
            ++drawnProducts;
        }
    }
    if (targets.empty()) return true;

    QDialog dlg(this);
    dlg.setWindowTitle(i18n::tr(language_, "试剂缩写映射与分子式确认 — JChemDraft"));
    dlg.resize(980, std::clamp(260 + int(targets.size()) * 46, 360, 620));
    auto* vbox = new QVBoxLayout(&dlg);
    vbox->setSpacing(8);

    auto* infoBanner = new QLabel(
        i18n::tr(language_,
                 "已自动解析 %1 个结构式/分子式反应物、%2 个产物。以下 %3 项为试剂缩写或未指定分子式的文本条件：\n"
                 "• 已知缩写已默认映射至本地化学试剂库（显示全称与分子式）；若存在多个试剂共用同一缩写已标红警示，请在下拉框中确认。\n"
                 "• 未识别缩写请手动填写分子式（如 C8H19N），或取消勾选“纳入”以跳过非投料备注。")
            .arg(drawnReactants).arg(drawnProducts).arg(int(targets.size())),
        &dlg);
    infoBanner->setWordWrap(true);
    infoBanner->setStyleSheet(
        "background:#F8FAFC; color:#1E293B; border:1px solid #CBD5E1; border-radius:6px; padding:8px 10px; font-size:9pt;");
    vbox->addWidget(infoBanner);

    auto* tbl = new QTableWidget(int(targets.size()), 7, &dlg);
    tbl->setHorizontalHeaderLabels({
        i18n::tr(language_, "纳入"),
        i18n::tr(language_, "位置/角色"),
        i18n::tr(language_, "原标注"),
        i18n::tr(language_, "识别状态"),
        i18n::tr(language_, "本地库映射 (全称与分子式)"),
        i18n::tr(language_, "确认分子式 (可手动输入)"),
        i18n::tr(language_, "MW / 参考密度")
    });
    tbl->verticalHeader()->setVisible(false);
    tbl->verticalHeader()->setDefaultSectionSize(38);
    tbl->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    tbl->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    tbl->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    tbl->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    tbl->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Stretch);
    tbl->horizontalHeader()->setSectionResizeMode(5, QHeaderView::Interactive);
    tbl->horizontalHeader()->setSectionResizeMode(6, QHeaderView::ResizeToContents);
    tbl->setColumnWidth(5, 145);

    auto roleLabelFor = [&](DetectedReactionRole role) -> QString {
        switch (role) {
            case DetectedReactionRole::Reactant:       return i18n::tr(language_, "反应物");
            case DetectedReactionRole::ConditionAbove: return i18n::tr(language_, "箭头上方条件");
            case DetectedReactionRole::ConditionBelow: return i18n::tr(language_, "箭头下方条件");
            case DetectedReactionRole::Product:        return i18n::tr(language_, "产物");
        }
        return i18n::tr(language_, "反应物");
    };

    std::vector<RowBinding> bindings;
    bindings.reserve(targets.size());

    for (int row = 0; row < int(targets.size()); ++row) {
        DetectedReactionSpecies* sp = targets[size_t(row)];
        RowBinding rb;
        rb.sp = sp;

        // Col 0: Include checkbox
        auto* chkHost = new QWidget(tbl);
        auto* chkLay = new QHBoxLayout(chkHost);
        chkLay->setContentsMargins(6, 0, 6, 0);
        chkLay->setAlignment(Qt::AlignCenter);
        rb.chkInclude = new QCheckBox(chkHost);
        rb.chkInclude->setChecked(sp->includeInTable);
        chkLay->addWidget(rb.chkInclude);
        tbl->setCellWidget(row, 0, chkHost);

        // Col 1: Role
        auto* roleItem = new QTableWidgetItem(roleLabelFor(sp->role));
        roleItem->setFlags(roleItem->flags() & ~Qt::ItemIsEditable);
        tbl->setItem(row, 1, roleItem);

        // Col 2: Raw text
        auto* rawItem = new QTableWidgetItem(QString::fromStdString(sp->rawText));
        rawItem->setFlags(rawItem->flags() & ~Qt::ItemIsEditable);
        QFont bf = rawItem->font();
        bf.setBold(true);
        rawItem->setFont(bf);
        tbl->setItem(row, 2, rawItem);

        // Col 3: Status badge
        QString statusTxt;
        QColor statusFg(0x1D, 0x4E, 0xD8);
        QColor statusBg(0xEF, 0xF6, 0xFF);
        if (sp->source == DetectedSpeciesSource::AmbiguousAbbreviation) {
            statusTxt = i18n::tr(language_, "⚠ 多试剂歧义 (%1 候选)").arg(int(sp->candidates.size()));
            statusFg = QColor(0xB4, 0x53, 0x09);
            statusBg = QColor(0xFF, 0xFB, 0xEB);
        } else if (sp->source == DetectedSpeciesSource::UnresolvedText) {
            statusTxt = i18n::tr(language_, "❌ 未识别：请手动填分子式");
            statusFg = QColor(0xB9, 0x1C, 0x1C);
            statusBg = QColor(0xFE, 0xF2, 0xF2);
        } else {
            statusTxt = sp->isSolvent
                ? i18n::tr(language_, "本地库默认映射 (溶剂)")
                : i18n::tr(language_, "本地库默认映射");
        }
        auto* statusItem = new QTableWidgetItem(statusTxt);
        statusItem->setFlags(statusItem->flags() & ~Qt::ItemIsEditable);
        statusItem->setForeground(statusFg);
        statusItem->setBackground(statusBg);
        QFont sf = statusItem->font();
        if (sp->source != DetectedSpeciesSource::ReagentAbbreviation) sf.setBold(true);
        statusItem->setFont(sf);
        tbl->setItem(row, 3, statusItem);

        // Col 4: Candidate combo
        rb.cmbCandidate = new QComboBox(tbl);
        for (size_t ci = 0; ci < sp->candidates.size(); ++ci) {
            const auto& cand = sp->candidates[ci];
            QString desc = QString("%1  [%2, MW %3]")
                .arg(QString::fromStdString(cand.fullName))
                .arg(QString::fromStdString(cand.hillFormula))
                .arg(cand.mw, 0, 'f', 2);
            if (ci == 0 && sp->candidates.size() > 1) {
                desc = i18n::tr(language_, "默认: %1").arg(desc);
            }
            rb.cmbCandidate->addItem(desc, int(ci));
        }
        rb.cmbCandidate->addItem(i18n::tr(language_, "手动输入自定义分子式..."), -1);
        if (!sp->candidates.empty()) {
            int initIdx = std::clamp(sp->selectedCandidateIdx, 0, int(sp->candidates.size()) - 1);
            rb.cmbCandidate->setCurrentIndex(initIdx);
        } else {
            rb.cmbCandidate->setCurrentIndex(0);
        }
        tbl->setCellWidget(row, 4, rb.cmbCandidate);

        // Col 5: Editable molecular formula
        rb.edtFormula = new QLineEdit(QString::fromStdString(sp->hillFormula), tbl);
        rb.edtFormula->setPlaceholderText(i18n::tr(language_, "如 C8H19N / NaBH4"));
        tbl->setCellWidget(row, 5, rb.edtFormula);

        // Col 6: Live MW + optional reference density checkbox
        auto* mwHost = new QWidget(tbl);
        auto* mwLay = new QHBoxLayout(mwHost);
        mwLay->setContentsMargins(4, 0, 4, 0);
        mwLay->setSpacing(6);
        rb.lblMw = new QLabel(mwHost);
        rb.chkUseDensity = new QCheckBox(mwHost);
        rb.chkUseDensity->setChecked(false);
        mwLay->addWidget(rb.lblMw);
        mwLay->addWidget(rb.chkUseDensity);
        tbl->setCellWidget(row, 6, mwHost);

        bindings.push_back(rb);
    }

    auto refreshRowMwAndDensity = [&](size_t idx) {
        auto& rb = bindings[idx];
        FormulaParseResult fp = parseChemicalFormula(rb.edtFormula->text().trimmed().toStdString());
        if (fp.valid && fp.mw > 0.1) {
            rb.lblMw->setText(QString("MW %1").arg(fp.mw, 0, 'f', 2));
            rb.lblMw->setStyleSheet("color:#0F766E; font-weight:600;");
        } else {
            rb.lblMw->setText(i18n::tr(language_, "分子式无效"));
            rb.lblMw->setStyleSheet("color:#DC2626; font-weight:600;");
        }

        std::optional<double> refD;
        int candIdx = rb.cmbCandidate->currentData().toInt();
        // Bind reference density strictly to the selected candidate's exact Hill formula:
        // if the user edits the formula manually to another substance, hide & uncheck density!
        if (fp.valid && candIdx >= 0 && candIdx < int(rb.sp->candidates.size()) &&
            rb.sp->candidates[size_t(candIdx)].hillFormula == fp.hillFormula) {
            refD = rb.sp->candidates[size_t(candIdx)].referenceDensityGPerMl;
        }
        if (refD && *refD > 0.0) {
            rb.chkUseDensity->setVisible(true);
            rb.chkUseDensity->setText(QString("ρ=%1").arg(*refD, 0, 'f', 3));
            rb.chkUseDensity->setToolTip(i18n::tr(language_, "勾选后将自动填入参考密度 %1 g/mL").arg(*refD, 0, 'f', 3));
            rb.chkUseDensity->setProperty("refDensity", *refD);
        } else {
            rb.chkUseDensity->setVisible(false);
            rb.chkUseDensity->setChecked(false);
            rb.chkUseDensity->setProperty("refDensity", QVariant());
        }
    };

    for (size_t i = 0; i < bindings.size(); ++i) {
        refreshRowMwAndDensity(i);
        connect(bindings[i].cmbCandidate, QOverload<int>::of(&QComboBox::currentIndexChanged), &dlg, [&, i](int) {
            auto& rb = bindings[i];
            int candIdx = rb.cmbCandidate->currentData().toInt();
            if (candIdx >= 0 && candIdx < int(rb.sp->candidates.size())) {
                QSignalBlocker blk(rb.edtFormula);
                rb.edtFormula->setText(QString::fromStdString(rb.sp->candidates[size_t(candIdx)].hillFormula));
            }
            rb.chkUseDensity->setChecked(false);
            refreshRowMwAndDensity(i);
        });
        connect(bindings[i].edtFormula, &QLineEdit::textChanged, &dlg, [&, i](const QString&) {
            refreshRowMwAndDensity(i);
        });
    }

    vbox->addWidget(tbl, 1);

    // Quick local reagent library search bar
    auto* libRow = new QHBoxLayout();
    libRow->addWidget(new QLabel(i18n::tr(language_, "查询本地试剂库:"), &dlg));
    auto* libFilter = new QLineEdit(&dlg);
    libFilter->setPlaceholderText(i18n::tr(language_, "输入缩写或英文全称筛选（如 HATU / DMAP / Pyridine / NaH）..."));
    auto* libCombo = new QComboBox(&dlg);
    libCombo->setMinimumWidth(340);
    const auto& allReag = allBuiltinReagents();
    auto populateLibCombo = [&](const QString& qStr) {
        libCombo->clear();
        QString q = qStr.trimmed().toLower();
        int shown = 0;
        for (size_t ri = 0; ri < allReag.size() && shown < 80; ++ri) {
            const auto& r = allReag[ri];
            QString ab = QString::fromStdString(r.abbrev);
            QString fn = QString::fromStdString(r.fullName);
            QString fm = QString::fromStdString(r.hillFormula);
            if (!q.isEmpty() && !ab.toLower().contains(q) && !fn.toLower().contains(q) && !fm.toLower().contains(q)) {
                continue;
            }
            libCombo->addItem(QString("%1 — %2 [%3, MW %4]").arg(ab, fn, fm).arg(r.mw, 0, 'f', 2), int(ri));
            ++shown;
        }
    };
    populateLibCombo(QString());
    connect(libFilter, &QLineEdit::textChanged, &dlg, populateLibCombo);

    auto* btnApplyLib = new QPushButton(i18n::tr(language_, "填入当前选中行"), &dlg);
    connect(btnApplyLib, &QPushButton::clicked, &dlg, [&]() {
        int curRow = tbl->currentRow();
        if (curRow < 0 || curRow >= int(bindings.size())) curRow = 0;
        if (curRow >= int(bindings.size()) || libCombo->currentIndex() < 0) return;
        int libIdx = libCombo->currentData().toInt();
        if (libIdx < 0 || libIdx >= int(allReag.size())) return;
        const auto& picked = allReag[size_t(libIdx)];
        auto& rb = bindings[size_t(curRow)];
        rb.sp->candidates.push_back(picked);
        int newCandIdx = int(rb.sp->candidates.size()) - 1;
        QString desc = QString("%1  [%2, MW %3]")
            .arg(QString::fromStdString(picked.fullName))
            .arg(QString::fromStdString(picked.hillFormula))
            .arg(picked.mw, 0, 'f', 2);
        int insertPos = std::max(0, rb.cmbCandidate->count() - 1);
        rb.cmbCandidate->insertItem(insertPos, desc, newCandIdx);
        rb.cmbCandidate->setCurrentIndex(insertPos);
        rb.edtFormula->setText(QString::fromStdString(picked.hillFormula));
        rb.chkInclude->setChecked(true);
        refreshRowMwAndDensity(size_t(curRow));
    });

    libRow->addWidget(libFilter, 1);
    libRow->addWidget(libCombo, 2);
    libRow->addWidget(btnApplyLib);
    vbox->addLayout(libRow);

    auto* btnRow = new QHBoxLayout();
    btnRow->addStretch(1);
    auto* btnCancel = new QPushButton(i18n::tr(language_, "取消"), &dlg);
    auto* btnOk = new QPushButton(i18n::tr(language_, "确认并进入投料表"), &dlg);
    btnOk->setDefault(true);
    btnOk->setStyleSheet("background:#0284C7; color:#FFFFFF; font-weight:600; padding:6px 16px; border-radius:5px;");
    btnRow->addWidget(btnCancel);
    btnRow->addWidget(btnOk);
    vbox->addLayout(btnRow);

    connect(btnCancel, &QPushButton::clicked, &dlg, &QDialog::reject);
    connect(btnOk, &QPushButton::clicked, &dlg, [&]() {
        for (size_t i = 0; i < bindings.size(); ++i) {
            const auto& rb = bindings[i];
            if (!rb.chkInclude->isChecked()) continue;
            FormulaParseResult fp = parseChemicalFormula(rb.edtFormula->text().trimmed().toStdString());
            if (!fp.valid || fp.mw <= 0.1) {
                tbl->setCurrentCell(int(i), 5);
                rb.edtFormula->setFocus();
                QMessageBox::warning(
                    &dlg,
                    i18n::tr(language_, "需要有效的分子式"),
                    i18n::tr(language_, "已勾选的试剂「%1」尚未填写有效的分子式。请手动输入分子式（例如 C8H19N），或取消勾选“纳入”以跳过该项。")
                        .arg(QString::fromStdString(rb.sp->rawText)));
                return;
            }
        }

        // Write confirmed mappings back to ReactionDetectionResult
        for (size_t i = 0; i < bindings.size(); ++i) {
            auto& rb = bindings[i];
            DetectedReactionSpecies* sp = rb.sp;
            sp->includeInTable = rb.chkInclude->isChecked();
            if (!sp->includeInTable) continue;

            std::string rawF = rb.edtFormula->text().trimmed().toStdString();
            FormulaParseResult fp = parseChemicalFormula(rawF);
            sp->hillFormula = fp.hillFormula;
            sp->mw = fp.mw;

            int candIdx = rb.cmbCandidate->currentData().toInt();
            const bool matchesCandidate = (candIdx >= 0 && candIdx < int(sp->candidates.size()) &&
                                           sp->candidates[size_t(candIdx)].hillFormula == fp.hillFormula);
            if (matchesCandidate) {
                sp->selectedCandidateIdx = candIdx;
                sp->resolvedFullName = sp->candidates[size_t(candIdx)].fullName;
            } else {
                sp->resolvedFullName.clear();
            }

            if (matchesCandidate && rb.chkUseDensity->isVisible() && rb.chkUseDensity->isChecked()) {
                sp->acceptedDensityGPerMl = rb.chkUseDensity->property("refDensity").toDouble();
            } else {
                sp->acceptedDensityGPerMl.reset();
            }
        }
        dlg.accept();
    });

    return (dlg.exec() == QDialog::Accepted);
}

void MainWindow::openStoichiometryTableEditorDialog(StoichiometryTableAnnotation& table, uint32_t existingTableId) {
    recalculateStoichiometryTable(table);

    QDialog dlg(this);
    dlg.setWindowTitle(i18n::tr(language_, "反应投料表编辑器 (Reaction Stoichiometry Table) — JChemDraft"));
    dlg.resize(1060, 560);
    auto* vbox = new QVBoxLayout(&dlg);
    vbox->setSpacing(8);

    // Top mapping / diagnostic banner
    auto* bannerLabel = new QLabel(&dlg);
    bannerLabel->setWordWrap(true);
    bannerLabel->setStyleSheet(
        "background:#F0F9FF; color:#0C4A6E; border:1px solid #BAE6FD; border-radius:6px; padding:6px 10px; font-size:8.6pt;");
    vbox->addWidget(bannerLabel);

    // Toolbar row: add/remove reactant & product + options
    auto* toolRow = new QHBoxLayout();
    auto* btnAddR = new QPushButton(i18n::tr(language_, "+ 添加反应物"), &dlg);
    auto* btnAddP = new QPushButton(i18n::tr(language_, "+ 添加产物"), &dlg);
    auto* btnDelCol = new QPushButton(i18n::tr(language_, "- 删除当前列"), &dlg);
    auto* chkAnnotations = new QCheckBox(i18n::tr(language_, "画布标注缩写/编号来源"), &dlg);
    chkAnnotations->setChecked(table.showAbbrevTags);
    toolRow->addWidget(btnAddR);
    toolRow->addWidget(btnAddP);
    toolRow->addWidget(btnDelCol);
    toolRow->addSpacing(12);
    toolRow->addWidget(chkAnnotations);
    toolRow->addStretch(1);
    auto* fontBadge = new QLabel(
        i18n::tr(language_, "画布默认排版: %1 %2 pt (Vulkan GPU SDF 加速渲染)")
            .arg(QString::fromStdString(table.fontFamily.empty() ? std::string("Arial") : table.fontFamily))
            .arg(table.fontSizePt, 0, 'f', 1),
        &dlg);
    fontBadge->setStyleSheet("color:#64748B; font-size:8.5pt;");
    toolRow->addWidget(fontBadge);
    vbox->addLayout(toolRow);

    // Main 11-row two-sided table matching the standard lab notebook stoichiometry grid
    auto* grid = new QTableWidget(&dlg);
    grid->setRowCount(kStoichRowCount);
    grid->verticalHeader()->setVisible(false);
    grid->verticalHeader()->setDefaultSectionSize(28);
    grid->setAlternatingRowColors(false);
    grid->setStyleSheet(
        "QTableWidget { background:#FFFFFF; gridline-color:#CBD5E1; font-family:'Arial'; font-size:9.5pt; }"
        "QHeaderView::section { background:#F8FAFC; color:#0F172A; font-weight:600; border:1px solid #CBD5E1; padding:4px; }");
    vbox->addWidget(grid, 1);

    auto* unitHint = new QLabel(
        i18n::tr(language_,
                 "提示：单击 Limiting? 行可切换限量反应物；未写单位时默认 质量=g、摩尔=mol、体积=mL、密度=g/mL、浓度=M。"
                 "支持带单位输入与自动递进换算（kg–g–mg、mol–mmol、L–mL–μL），修改任意当量、质量、摩尔、%Weight、密度或浓度均全局实时联动。"),
        &dlg);
    unitHint->setWordWrap(true);
    unitHint->setStyleSheet("color:#475569; font-size:8.4pt;");
    vbox->addWidget(unitHint);

    static const char* kLeftRowLabels[kStoichRowCount] = {
        "Formula", "MW", "Limiting?", "Equivalents", "Sample Mass",
        "%Weight", "Molarity", "Density", "Volume", "Reactant Moles", "Reactant Mass"
    };
    static const char* kRightRowLabels[kStoichRowCount] = {
        "Formula", "MW", "Equivalents", "%Completion", "Expected Mass",
        "Expected Moles", "Measured Mass", "Purity", "Product Mass", "Product Moles", "%Yield"
    };

    bool refreshing = false;
    auto updateBanner = [&]() {
        QStringList notes;
        for (size_t i = 0; i < table.reactants.size(); ++i) {
            const auto& r = table.reactants[i];
            if (r.fromAbbreviation || !r.sourceAbbrev.empty()) {
                QString src = QString::fromStdString(r.sourceAbbrev.empty() ? r.label : r.sourceAbbrev);
                QString full = QString::fromStdString(r.resolvedFullName);
                QString fm = QString::fromStdString(r.formula);
                if (!full.isEmpty()) {
                    notes << QString("%1 → %2 (%3)%4")
                        .arg(src, full, fm, r.wasAmbiguous ? i18n::tr(language_, " [已确认歧义]") : QString());
                } else if (!fm.isEmpty()) {
                    notes << QString("%1 → %2").arg(src, fm);
                }
            }
        }
        for (size_t i = 0; i < table.products.size(); ++i) {
            const auto& p = table.products[i];
            if (p.fromAbbreviation || !p.sourceAbbrev.empty()) {
                QString src = QString::fromStdString(p.sourceAbbrev.empty() ? p.label : p.sourceAbbrev);
                QString full = QString::fromStdString(p.resolvedFullName);
                QString fm = QString::fromStdString(p.formula);
                if (!full.isEmpty()) notes << QString("%1 → %2 (%3)").arg(src, full, fm);
                else if (!fm.isEmpty()) notes << QString("%1 → %2").arg(src, fm);
            }
        }
        if (notes.isEmpty()) {
            bannerLabel->setText(
                i18n::tr(language_, "当前共 %1 个反应物/条件（左侧 Reactants），%2 个产物（右侧 Products）；可直接点击单元格编辑当量、质量、纯度、密度或产率。")
                    .arg(int(table.reactants.size())).arg(int(table.products.size())));
        } else {
            bannerLabel->setText(
                i18n::tr(language_, "试剂缩写映射说明：%1").arg(notes.join("  |  ")));
        }
    };

    auto populateGrid = [&]() {
        refreshing = true;
        QSignalBlocker blk(grid);

        const int rCount = std::max(1, int(table.reactants.size()));
        const int pCount = std::max(1, int(table.products.size()));
        const int pLabelCol = 1 + rCount;
        const int totalCols = 1 + rCount + 1 + pCount;
        grid->setColumnCount(totalCols);

        QStringList headers;
        headers << i18n::tr(language_, "Reactants 项");
        for (int i = 0; i < rCount; ++i) {
            if (i < int(table.reactants.size())) {
                const auto& r = table.reactants[size_t(i)];
                QString tag = QString("R%1").arg(i + 1);
                if (!r.label.empty() && r.label != r.formula) {
                    tag += QString(" (%1)").arg(QString::fromStdString(r.label));
                }
                if (r.fromCondition) tag += i18n::tr(language_, " [条件]");
                headers << tag;
            } else {
                headers << "R1";
            }
        }
        headers << i18n::tr(language_, "Products 项");
        for (int i = 0; i < pCount; ++i) {
            if (i < int(table.products.size())) {
                const auto& p = table.products[size_t(i)];
                QString tag = QString("P%1").arg(i + 1);
                if (!p.label.empty() && p.label != p.formula) {
                    tag += QString(" (%1)").arg(QString::fromStdString(p.label));
                }
                headers << tag;
            } else {
                headers << "P1";
            }
        }
        grid->setHorizontalHeaderLabels(headers);

        auto setCell = [&](int row, int col, const QString& txt, bool editable, bool bold = false, bool italic = false,
                           QColor bg = Qt::white, QColor fg = QColor(0x0F, 0x17, 0x2A), const QString& tip = QString()) {
            auto* it = new QTableWidgetItem(txt);
            if (!editable) it->setFlags(it->flags() & ~Qt::ItemIsEditable);
            QFont f = it->font();
            f.setFamily("Arial");
            f.setBold(bold);
            f.setItalic(italic);
            it->setFont(f);
            it->setBackground(bg);
            it->setForeground(fg);
            if (!tip.isEmpty()) it->setToolTip(tip);
            grid->setItem(row, col, it);
        };

        const QColor labelBg(0xF8, 0xFA, 0xFC);
        const QColor calcBg(0xFA, 0xFA, 0xFA);
        const QColor inputBg(0xFF, 0xFF, 0xFF);
        const QColor limBg(0xEC, 0xFD, 0xF5);

        for (int row = 0; row < kStoichRowCount; ++row) {
            setCell(row, 0, QString::fromLatin1(kLeftRowLabels[row]), false, false, false, labelBg, QColor(0x33, 0x41, 0x55));
            setCell(row, pLabelCol, QString::fromLatin1(kRightRowLabels[row]), false, false, false, QColor(0xF1, 0xF5, 0xF9), QColor(0x33, 0x41, 0x55));
        }

        // Reactant columns
        for (int i = 0; i < rCount; ++i) {
            int col = 1 + i;
            if (i >= int(table.reactants.size())) {
                for (int row = 0; row < kStoichRowCount; ++row) setCell(row, col, "", false, false, false, calcBg);
                continue;
            }
            const auto& r = table.reactants[size_t(i)];
            QString fTip;
            if (!r.resolvedFullName.empty()) {
                fTip = QString::fromStdString(r.resolvedFullName);
            }
            setCell(0, col, QString::fromStdString(r.formula), true, true, false, inputBg, QColor(0x0F, 0x17, 0x2A), fTip);
            setCell(1, col, r.mw > 0.0 ? QString::fromStdString(formatMW(r.mw)) : "", true, false, false, inputBg);
            setCell(2, col, r.isLimiting ? "Yes" : "No", false, r.isLimiting, r.isLimiting,
                    r.isLimiting ? limBg : inputBg, r.isLimiting ? QColor(0x04, 0x78, 0x57) : QColor(0x33, 0x41, 0x55),
                    i18n::tr(language_, "单击切换为限量反应物 (Limiting = Yes)"));
            setCell(3, col, QString::fromStdString(formatEquivalents(r.equivalents)), true, false, false, inputBg);
            setCell(4, col, r.sampleMassG ? QString::fromStdString(formatMassSmart(*r.sampleMassG)) : "", true, true, true, inputBg);
            setCell(5, col, r.weightPercent ? QString::fromStdString(formatPercent(*r.weightPercent)) : "", true, false, false, inputBg,
                    QColor(0x0F, 0x17, 0x2A), i18n::tr(language_, "纯度/质量分数 (如 50% 将自动按比例补偿 Sample Mass)"));
            setCell(6, col, r.molarityM ? QString::fromStdString(formatMolarity(*r.molarityM)) : "", true, false, false, inputBg);
            setCell(7, col, r.densityGPerMl ? QString::fromStdString(formatDensity(*r.densityGPerMl)) : "", true, false, false, inputBg,
                    QColor(0x0F, 0x17, 0x2A), i18n::tr(language_, "液体密度 (g/mL)，输入后自动由质量推算 Volume"));
            setCell(8, col, r.volumeMl ? QString::fromStdString(formatVolumeSmart(*r.volumeMl)) : "", true, false, false, inputBg);
            setCell(9, col, r.reactantMoles ? QString::fromStdString(formatMolesSmart(*r.reactantMoles)) : "", true, false, false, inputBg);
            setCell(10, col, r.reactantMassG ? QString::fromStdString(formatMassSmart(*r.reactantMassG)) : "", true, false, false, inputBg);
        }

        // Product columns
        for (int i = 0; i < pCount; ++i) {
            int col = pLabelCol + 1 + i;
            if (i >= int(table.products.size())) {
                for (int row = 0; row < kStoichRowCount; ++row) setCell(row, col, "", false, false, false, calcBg);
                continue;
            }
            const auto& p = table.products[size_t(i)];
            setCell(0, col, QString::fromStdString(p.formula), true, true, false, inputBg);
            setCell(1, col, p.mw > 0.0 ? QString::fromStdString(formatMW(p.mw)) : "", true, false, false, inputBg);
            setCell(2, col, p.showEquivalents ? QString::fromStdString(formatEquivalents(p.equivalents)) : "", true, false, false, inputBg);
            setCell(3, col, p.completionPercent ? QString::fromStdString(formatPercent(*p.completionPercent)) : "", true, false, false, inputBg);
            setCell(4, col, p.expectedMassG ? QString::fromStdString(formatMassSmart(*p.expectedMassG)) : "", false, false, false, calcBg);
            setCell(5, col, p.expectedMoles ? QString::fromStdString(formatMolesSmart(*p.expectedMoles)) : "", false, false, false, calcBg);
            setCell(6, col, p.measuredMassG ? QString::fromStdString(formatMassSmart(*p.measuredMassG)) : "", true, true, true, inputBg);
            setCell(7, col, p.purityPercent ? QString::fromStdString(formatPercent(*p.purityPercent)) : "", true, false, false, inputBg);
            setCell(8, col, p.productMassG ? QString::fromStdString(formatMassSmart(*p.productMassG)) : "", false, false, false, calcBg);
            setCell(9, col, p.productMoles ? QString::fromStdString(formatMolesSmart(*p.productMoles)) : "", false, false, false, calcBg);
            setCell(10, col, p.yieldPercent ? QString::fromStdString(formatPercent(*p.yieldPercent)) : "", true, false, false, inputBg);
        }

        grid->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        grid->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
        grid->horizontalHeader()->setSectionResizeMode(pLabelCol, QHeaderView::ResizeToContents);
        updateBanner();
        refreshing = false;
    };

    populateGrid();

    // Clicking Row 2 (Limiting?) switches limiting reactant immediately
    connect(grid, &QTableWidget::cellClicked, &dlg, [&](int row, int col) {
        if (refreshing || row != 2) return;
        const int rCount = int(table.reactants.size());
        if (col >= 1 && col < 1 + rCount) {
            setStoichiometryLimitingReactant(table, size_t(col - 1));
            populateGrid();
        }
    });

    // Helper for ambiguous abbreviation disambiguation on manual Formula row edits
    auto pickAmbiguousAbbrevCandidate = [&](const std::string& rawTxt,
                                            ReagentCandidate& outPicked,
                                            bool& outCancelled) -> bool {
        outCancelled = false;
        std::string trimmed = QString::fromStdString(rawTxt).trimmed().toStdString();
        if (trimmed.empty()) return false;
        auto cands = lookupReagentAbbreviation(trimmed);
        if (cands.size() <= 1) return false;
        auto fp = parseChemicalFormula(trimmed);
        bool exactKeyHit = false;
        for (const auto& c : cands) {
            if (c.abbrev == trimmed) { exactKeyHit = true; break; }
        }
        if (fp.valid && !exactKeyHit) return false;
        QStringList items;
        for (const auto& c : cands) {
            items << QString("%1  [%2, MW %3]")
                         .arg(QString::fromStdString(c.fullName))
                         .arg(QString::fromStdString(c.hillFormula))
                         .arg(c.mw, 0, 'f', 2);
        }
        bool ok = false;
        QString chosen = QInputDialog::getItem(
            &dlg,
            i18n::tr(language_, "多义试剂缩写确认"),
            i18n::tr(language_, "缩写「%1」对应多个化学试剂，请选择要映射的目标试剂：").arg(QString::fromStdString(trimmed)),
            items, 0, false, &ok);
        if (!ok) {
            outCancelled = true;
            return false;
        }
        int pickIdx = items.indexOf(chosen);
        if (pickIdx >= 0 && pickIdx < int(cands.size())) {
            outPicked = cands[size_t(pickIdx)];
            return true;
        }
        return false;
    };

    // Global reactive cell edits
    connect(grid, &QTableWidget::cellChanged, &dlg, [&](int row, int col) {
        if (refreshing) return;
        QTableWidgetItem* it = grid->item(row, col);
        if (!it) return;
        std::string txt = it->text().trimmed().toStdString();

        const int rCount = std::max(1, int(table.reactants.size()));
        const int pLabelCol = 1 + rCount;

        if (col >= 1 && col < 1 + int(table.reactants.size())) {
            size_t ri = size_t(col - 1);
            switch (row) {
                case 0: {
                    ReagentCandidate picked;
                    bool cancelled = false;
                    if (pickAmbiguousAbbrevCandidate(txt, picked, cancelled)) {
                        editReactantFormula(table, ri, picked.hillFormula);
                        if (ri < table.reactants.size()) {
                            table.reactants[ri].resolvedFullName = picked.fullName;
                            table.reactants[ri].sourceAbbrev = txt;
                            table.reactants[ri].fromAbbreviation = true;
                            table.reactants[ri].wasAmbiguous = true;
                            table.reactants[ri].unresolved = false;
                        }
                    } else if (!cancelled) {
                        editReactantFormula(table, ri, txt);
                    }
                    break;
                }
                case 1:
                    if (auto v = parsePositiveDouble(txt)) editReactantMW(table, ri, *v);
                    break;
                case 3:
                    if (auto v = parsePositiveDouble(txt)) editReactantEquivalents(table, ri, *v);
                    break;
                case 4:
                    if (txt.empty()) editReactantSampleMass(table, ri, std::nullopt);
                    else if (auto v = parseMassToGrams(txt)) editReactantSampleMass(table, ri, v);
                    break;
                case 5:
                    if (txt.empty()) editReactantWeightPercent(table, ri, std::nullopt);
                    else if (auto v = parsePercentValue(txt, false, false)) editReactantWeightPercent(table, ri, v);
                    break;
                case 6:
                    if (txt.empty()) editReactantMolarity(table, ri, std::nullopt);
                    else if (auto v = parseMolarityToM(txt)) editReactantMolarity(table, ri, v);
                    break;
                case 7:
                    if (txt.empty()) editReactantDensity(table, ri, std::nullopt);
                    else if (auto v = parseDensityToGPerMl(txt)) editReactantDensity(table, ri, v);
                    break;
                case 8:
                    if (txt.empty()) editReactantVolume(table, ri, std::nullopt);
                    else if (auto v = parseVolumeToMl(txt)) editReactantVolume(table, ri, v);
                    break;
                case 9:
                    if (txt.empty()) editReactantMoles(table, ri, std::nullopt);
                    else if (auto v = parseMolesToMol(txt)) editReactantMoles(table, ri, v);
                    break;
                case 10:
                    if (txt.empty()) editReactantMass(table, ri, std::nullopt);
                    else if (auto v = parseMassToGrams(txt)) editReactantMass(table, ri, v);
                    break;
                default: break;
            }
            populateGrid();
        } else if (col > pLabelCol && col <= pLabelCol + int(table.products.size())) {
            size_t pi = size_t(col - (pLabelCol + 1));
            switch (row) {
                case 0: {
                    ReagentCandidate picked;
                    bool cancelled = false;
                    if (pickAmbiguousAbbrevCandidate(txt, picked, cancelled)) {
                        editProductFormula(table, pi, picked.hillFormula);
                        if (pi < table.products.size()) {
                            table.products[pi].resolvedFullName = picked.fullName;
                            table.products[pi].sourceAbbrev = txt;
                            table.products[pi].fromAbbreviation = true;
                            table.products[pi].wasAmbiguous = true;
                            table.products[pi].unresolved = false;
                        }
                    } else if (!cancelled) {
                        editProductFormula(table, pi, txt);
                    }
                    break;
                }
                case 1:
                    if (auto v = parsePositiveDouble(txt)) editProductMW(table, pi, *v);
                    break;
                case 2:
                    if (txt.empty()) editProductEquivalents(table, pi, std::nullopt);
                    else if (auto v = parsePositiveDouble(txt)) editProductEquivalents(table, pi, v);
                    break;
                case 3:
                    if (txt.empty()) editProductCompletion(table, pi, std::nullopt);
                    else if (auto v = parsePercentValue(txt, false, false)) editProductCompletion(table, pi, v);
                    break;
                case 6:
                    if (txt.empty()) editProductMeasuredMass(table, pi, std::nullopt);
                    else if (auto v = parseMassToGrams(txt)) editProductMeasuredMass(table, pi, v);
                    break;
                case 7:
                    if (txt.empty()) editProductPurity(table, pi, std::nullopt);
                    else if (auto v = parsePercentValue(txt, false, false)) editProductPurity(table, pi, v);
                    break;
                case 10:
                    if (txt.empty()) editProductYield(table, pi, std::nullopt);
                    else if (auto v = parsePercentValue(txt, true, true)) editProductYield(table, pi, v);
                    break;
                default: break;
            }
            populateGrid();
        }
    });

    connect(btnAddR, &QPushButton::clicked, &dlg, [&]() {
        StoichiometryReactant nr;
        nr.isLimiting = table.reactants.empty();
        nr.equivalents = 1.0;
        nr.showEquivalents = !nr.isLimiting;
        table.reactants.push_back(std::move(nr));
        recalculateStoichiometryTable(table);
        populateGrid();
    });
    connect(btnAddP, &QPushButton::clicked, &dlg, [&]() {
        StoichiometryProduct np;
        np.equivalents = 1.0;
        np.showEquivalents = false;
        table.products.push_back(std::move(np));
        recalculateStoichiometryTable(table);
        populateGrid();
    });
    connect(btnDelCol, &QPushButton::clicked, &dlg, [&]() {
        int col = grid->currentColumn();
        const int rCount = std::max(1, int(table.reactants.size()));
        const int pLabelCol = 1 + rCount;
        if (col >= 1 && col < 1 + int(table.reactants.size())) {
            removeStoichiometryReactant(table, size_t(col - 1));
            populateGrid();
        } else if (col > pLabelCol && col <= pLabelCol + int(table.products.size())) {
            removeStoichiometryProduct(table, size_t(col - (pLabelCol + 1)));
            populateGrid();
        }
    });
    connect(chkAnnotations, &QCheckBox::toggled, &dlg, [&](bool on) {
        table.showAbbrevTags = on;
    });

    auto* btnBar = new QHBoxLayout();
    auto* btnCopyTable = new QPushButton(i18n::tr(language_, "复制投料表 (Word / Excel)"), &dlg);
    auto* btnCopyEln = new QPushButton(i18n::tr(language_, "复制实验记录模板 (ELN)"), &dlg);
    auto* btnApplyCanvas = new QPushButton(
        existingTableId != 0
            ? i18n::tr(language_, "更新画布投料表")
            : i18n::tr(language_, "插入投料表到画布 (GPU 渲染)"),
        &dlg);
    btnApplyCanvas->setDefault(true);
    btnApplyCanvas->setStyleSheet("background:#0284C7; color:#FFFFFF; font-weight:600; padding:6px 16px; border-radius:5px;");
    auto* btnCancel = new QPushButton(i18n::tr(language_, "取消"), &dlg);
    btnBar->addWidget(btnCopyTable);
    btnBar->addWidget(btnCopyEln);
    btnBar->addStretch(1);
    btnBar->addWidget(btnCancel);
    btnBar->addWidget(btnApplyCanvas);
    vbox->addLayout(btnBar);

    connect(btnCopyTable, &QPushButton::clicked, &dlg, [&]() {
        copyStoichiometryTableToClipboard(table, false);
    });
    connect(btnCopyEln, &QPushButton::clicked, &dlg, [&]() {
        copyStoichiometryTableToClipboard(table, true);
    });
    connect(btnCancel, &QPushButton::clicked, &dlg, &QDialog::reject);
    connect(btnApplyCanvas, &QPushButton::clicked, &dlg, [&]() {
        if (table.reactants.empty() && table.products.empty()) {
            QMessageBox::information(
                &dlg,
                i18n::tr(language_, "生成反应投料表"),
                i18n::tr(language_, "投料表至少需要保留一个反应物或产物列，无法应用空表。"));
            return;
        }
        table.showAbbrevTags = chkAnnotations->isChecked();
        recalculateStoichiometryTable(table);
        controller_->undoStack().pushState(controller_->graph());
        uint32_t finalId = existingTableId;
        if (existingTableId != 0) {
            if (StoichiometryTableAnnotation* cur = controller_->graph().findStoichiometryTableMutable(existingTableId)) {
                const Rect2D keepRect = cur->rect;
                const Vec2 keepTopLeft{keepRect.minX, keepRect.minY};
                const uint32_t keepId = cur->id;
                const bool columnCountChanged =
                    (cur->reactants.size() != table.reactants.size()) ||
                    (cur->products.size() != table.products.size());
                *cur = table;
                cur->id = keepId;
                if (columnCountChanged || keepRect.width() <= 1.0f || keepRect.height() <= 1.0f) {
                    autoSizeStoichiometryTableRect(*cur, keepTopLeft, controller_->style().fontFamily);
                } else {
                    cur->rect = keepRect;
                }
                controller_->graph().bumpRevision();
            }
        } else {
            autoSizeStoichiometryTableRect(table, {table.rect.minX, table.rect.minY}, controller_->style().fontFamily);
            finalId = controller_->graph().addStoichiometryTable(table);
        }
        controller_->selectStoichiometryTable(finalId);
        if (hintLabel_) {
            hintLabel_->setText(existingTableId != 0
                ? i18n::tr(language_, "已更新画布投料表（双击表格可再次编辑，右键可复制至 Word / Excel）")
                : i18n::tr(language_, "已在画布下方生成 GPU 加速投料表（可自由拖动位置，双击随时修改投料数据）"));
        }
        dlg.accept();
    });

    dlg.exec();
    restoreCanvasKeyboardFocus();
}

void MainWindow::onGenerateStoichiometryFromRect(Rect2D rectPt) {
    commitActiveInlineEditor();
    ReactionDetectionResult det = analyzeReactionInRect(
        controller_->graph(), rectPt, controller_->style().fixedBondLengthPt);
    if (det.reactants.empty() && det.products.empty()) {
        QMessageBox::information(
            this,
            i18n::tr(language_, "生成反应投料表"),
            i18n::tr(language_, "框选区域内未检测到有效的化学结构、分子式或试剂缩写。请确保选取框覆盖完整反应（反应物、反应箭头与产物）。"));
        restoreCanvasKeyboardFocus();
        return;
    }

    if (det.needsAbbreviationConfirmation()) {
        if (!runAbbreviationConfirmationDialog(det)) {
            restoreCanvasKeyboardFocus();
            return;
        }
    }

    StoichiometryTableAnnotation tbl = buildStoichiometryTableFromDetection(det, controller_->style());
    if (tbl.reactants.empty() && tbl.products.empty()) {
        QMessageBox::information(
            this,
            i18n::tr(language_, "生成反应投料表"),
            i18n::tr(language_, "当前未勾选任何可纳入投料表的反应物或产物。"));
        restoreCanvasKeyboardFocus();
        return;
    }

    recalculateStoichiometryTable(tbl);
    autoSizeStoichiometryTableRect(tbl, {tbl.rect.minX, tbl.rect.minY}, controller_->style().fontFamily);
    openStoichiometryTableEditorDialog(tbl, 0);
}

void MainWindow::onEditStoichiometryTableDialog(uint32_t tableId) {
    commitActiveInlineEditor();
    const StoichiometryTableAnnotation* cur = controller_->graph().findStoichiometryTable(tableId);
    if (!cur) return;
    StoichiometryTableAnnotation workingCopy = *cur;
    openStoichiometryTableEditorDialog(workingCopy, tableId);
}

void MainWindow::onOpenStoichiometryGrid() {
    commitActiveInlineEditor();

    // If a single stoichiometry table is already selected, edit it directly!
    if (controller_->overlay().sel.stoichiometryTables.size() == 1) {
        onEditStoichiometryTableDialog(*controller_->overlay().sel.stoichiometryTables.begin());
        return;
    }

    ReactionDetectionResult det;
    const bool hasExplicitSelection = !controller_->overlay().sel.empty();
    if (hasExplicitSelection) {
        det = analyzeReactionFromSelection(
            controller_->graph(), controller_->overlay().sel, controller_->style().fixedBondLengthPt);
        if (det.reactants.empty() && det.products.empty()) {
            QMessageBox::information(
                this,
                i18n::tr(language_, "反应化学计量表"),
                i18n::tr(language_, "当前选中对象中未检测到可识别的反应结构、分子式或试剂文本。请扩大选区或取消选区后再试。"));
            restoreCanvasKeyboardFocus();
            return;
        }
    } else {
        Rect2D fullBounds = controller_->graph().computeBounds(&controller_->style());
        if (fullBounds.minX <= fullBounds.maxX) {
            det = analyzeReactionInRect(
                controller_->graph(), fullBounds.expanded(12.0f), controller_->style().fixedBondLengthPt);
        }
    }
    if (det.reactants.empty() && det.products.empty()) {
        QMessageBox::information(
            this,
            i18n::tr(language_, "反应化学计量表"),
            i18n::tr(language_, "当前画布没有可识别的反应结构或试剂文本。请先绘制反应式，或使用左侧 TLC 实验板块中的“反应投料表工具”框选反应！"));
        restoreCanvasKeyboardFocus();
        return;
    }

    if (det.needsAbbreviationConfirmation()) {
        if (!runAbbreviationConfirmationDialog(det)) {
            restoreCanvasKeyboardFocus();
            return;
        }
    }

    StoichiometryTableAnnotation tbl = buildStoichiometryTableFromDetection(det, controller_->style());
    recalculateStoichiometryTable(tbl);
    autoSizeStoichiometryTableRect(tbl, {tbl.rect.minX, tbl.rect.minY}, controller_->style().fontFamily);
    openStoichiometryTableEditorDialog(tbl, 0);
}

void MainWindow::onOpenDocument() {
    commitActiveInlineEditor();
    QString path = QFileDialog::getOpenFileName(
        this, i18n::tr(language_, "打开化学文档"), QString(),
        i18n::tr(language_, "全部化学与量化文件 (*.cdxml *.mol *.sdf *.xyz *.gjf *.com *.inp *.out *.log *.fchk *.fch *.chk *.gbw *.molden *.input *.json *.wfn *.wfx *.cube *.cub *.hess *.pdb);;化学绘图文档 (*.cdxml *.mol *.sdf);;3D 结构与量化波函数 (*.xyz *.gjf *.com *.inp *.out *.log *.fchk *.fch *.chk *.gbw *.molden *.wfn *.wfx *.cube *.hess *.pdb)"));
    if (path.isEmpty()) return;
    // One document per window: an untouched blank window is reused, otherwise the file opens in a new window
    openDocumentInBestWindow(path, this);
}

bool MainWindow::openDocumentPath(const QString& path) {
    commitActiveInlineEditor();
    if (path.isEmpty() || !QFileInfo::exists(path)) return false;

    ChemGraph tmpGraph;
    StyleSheet tmpStyle = controller_->style();
    PageGrid tmpPages = controller_->pages();
    bool isCdxml = path.endsWith(".cdxml", Qt::CaseInsensitive);
    bool ok = false;
    if (isCdxml) {
        ok = IoChemBridge::loadCdxml(path.toStdString(), tmpGraph, &tmpStyle, &tmpPages);
    } else {
        ok = IoChemBridge::loadMolfile(tmpGraph, path.toStdString(), {280.0f, 220.0f}, controller_->style().fixedBondLengthPt);
    }
    if (!ok) {
        QMessageBox::warning(this, i18n::tr(language_, "打开失败"), i18n::tr(language_, "无法解析所选化学结构文件（当前画布内容已完好保留）。"));
        restoreCanvasKeyboardFocus();
        return false;
    }

    controller_->bumpDocGeneration();
    controller_->graph() = std::move(tmpGraph);
    controller_->undoStack().clear(); // fresh window history for the newly opened document
    if (isCdxml) {
        controller_->style() = tmpStyle;
        controller_->pages() = tmpPages;
        syncUiFromStyle();
    }
    controller_->clearSelection();
    currentFilePath_ = QFileInfo(path).absoluteFilePath();
    savedDigest_ = documentDigest();
    controller_->fitPageInView(canvasStack_->size());
    updatePageControlsState();
    syncCanvasScrollBars();
    updateWindowTitleFromPath();
    emit controller_->sceneChanged();
    updateUndoRedoButtons();
    restoreCanvasKeyboardFocus();
    return true;
}

bool MainWindow::saveDocumentToPath(const QString& rawPath) {
    if (rawPath.isEmpty()) return false;
    commitActiveInlineEditor();
    if (controller_) {
        controller_->commitPendingSplineCurve();
        controller_->cancelImageCrop();
    }
    QString path = rawPath;
    const bool isSdf = path.endsWith(".sdf", Qt::CaseInsensitive);
    const bool isMolExport = path.endsWith(".mol", Qt::CaseInsensitive) || isSdf;
    bool ok = false;
    if (isMolExport) {
        ok = IoChemBridge::saveMolfile(controller_->graph(), path.toStdString(), controller_->style().fixedBondLengthPt);
    } else {
        if (!path.endsWith(".cdxml", Qt::CaseInsensitive)) path += ".cdxml";
        ok = IoChemBridge::saveCdxml(controller_->graph(), controller_->style(), controller_->pages(), path.toStdString());
    }
    if (ok) {
        if (isMolExport) {
            // MDL V2000 .mol/.sdf is a lossy structure-only export (omits document styles, page layout,
            // annotations, images, and extended bond/atom attributes). Only native .cdxml advances savedDigest_.
            if (hintLabel_) {
                const QString extLabel = isSdf ? QStringLiteral(".sdf") : QStringLiteral(".mol");
                hintLabel_->setText(!controller_->graph().images().empty()
                    ? i18n::tr(language_, "已导出化学结构为 %1（嵌入图片未包含在 %1 中，请保存为 .cdxml）").arg(extLabel)
                    : i18n::tr(language_, "已导出化学结构为 %1（非分子元素未包含在 %1 中，请保存为 .cdxml）").arg(extLabel));
            }
        } else {
            currentFilePath_ = QFileInfo(path).absoluteFilePath();
            savedDigest_ = documentDigest();
            updateWindowTitleFromPath();
            if (hintLabel_) hintLabel_->setText(i18n::tr(language_, "已保存: %1").arg(QFileInfo(path).fileName()));
        }
    }
    return ok;
}

void MainWindow::onSaveCdxmlDocument() {
    commitActiveInlineEditor();
    QString path;
    if (!currentFilePath_.isEmpty() && currentFilePath_.endsWith(".cdxml", Qt::CaseInsensitive)) {
        path = currentFilePath_; // plain Save overwrites the document this window holds
    } else {
        const QString suggested = currentFilePath_.isEmpty()
            ? i18n::tr(language_, "结构.cdxml")
            : QFileInfo(currentFilePath_).dir().filePath(QFileInfo(currentFilePath_).completeBaseName() + ".cdxml");
        path = QFileDialog::getSaveFileName(
            this, i18n::tr(language_, "保存化学绘图文档"), suggested,
            i18n::tr(language_, "CDXML 文档 (*.cdxml);;MDL 结构文件 (*.mol *.sdf)"));
    }
    if (path.isEmpty()) return;

    if (!saveDocumentToPath(path)) {
        QMessageBox::warning(this, i18n::tr(language_, "保存失败"), i18n::tr(language_, "无法写入目标路径。"));
    }
    restoreCanvasKeyboardFocus();
}

void MainWindow::onExportCustomFormat() {
    commitActiveInlineEditor();
    QDialog dlg(this);
    dlg.setWindowTitle(i18n::tr(language_, "导出图像与矢量文档"));
    auto* form = new QFormLayout(&dlg);

    auto* fmtCombo = new QComboBox(&dlg);
    fmtCombo->addItem(i18n::tr(language_, "SVG — 无损透明纯矢量图 (.svg)"), i18n::tr(language_, "SVG 矢量图 (*.svg)"));
    fmtCombo->addItem(i18n::tr(language_, "PDF — 多页出版级矢量文档 (.pdf)"), i18n::tr(language_, "PDF 文档 (*.pdf)"));
    fmtCombo->addItem(i18n::tr(language_, "PNG — 超清可透明背景位图 (.png)"), i18n::tr(language_, "PNG 图像 (*.png)"));
    fmtCombo->addItem(i18n::tr(language_, "JPG — 高品质白底出版位图 (.jpg)"), i18n::tr(language_, "JPEG 图像 (*.jpg)"));
    form->addRow(i18n::tr(language_, "导出格式:"), fmtCombo);

    auto* dpiSpin = new QSpinBox(&dlg);
    dpiSpin->setRange(72, 1600);
    dpiSpin->setValue(1200);
    dpiSpin->setSuffix(" DPI");
    form->addRow(i18n::tr(language_, "位图分辨率 (PNG/JPG):"), dpiSpin);

    auto* transCheck = new QCheckBox(i18n::tr(language_, "PNG 使用全透明背景"), &dlg);
    transCheck->setChecked(true);
    form->addRow("", transCheck);

    auto* cropCheck = new QCheckBox(i18n::tr(language_, "SVG 自动贴合内容边界裁剪"), &dlg);
    cropCheck->setChecked(true);
    form->addRow("", cropCheck);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(buttons);

    if (dlg.exec() != QDialog::Accepted) return;

    const int mode = fmtCombo->currentIndex();
    const char* extensions[] = {".svg", ".pdf", ".png", ".jpg"};
    const QString defaultName = (mode == 1 ? i18n::tr(language_, "反应图") : i18n::tr(language_, "图形")) + extensions[mode];
    QString outPath = QFileDialog::getSaveFileName(this, i18n::tr(language_, "选择导出文件路径"), defaultName,
                                                   fmtCombo->currentData().toString());
    if (outPath.isEmpty()) return;

    bool ok = false;
    bool svgMetadataOmitted = false;
    const bool autoSub = controller_->autoFormulaSubscript();
    if (mode == 0) {
        ok = IoChemBridge::exportSvg(controller_->graph(), controller_->style(), controller_->pages(), outPath.toStdString(),
                                     cropCheck->isChecked(), autoSub, &svgMetadataOmitted);
    } else if (mode == 1) {
        ok = IoChemBridge::exportMultiPagePdf(controller_->graph(), controller_->style(), controller_->pages(), outPath.toStdString(), autoSub);
    } else if (mode == 2) {
        ok = IoChemBridge::exportRasterImage(controller_->graph(), controller_->style(), outPath.toStdString(), "PNG", dpiSpin->value(), transCheck->isChecked(), autoSub, &controller_->pages());
    } else {
        ok = IoChemBridge::exportRasterImage(controller_->graph(), controller_->style(), outPath.toStdString(), "JPG", dpiSpin->value(), false, autoSub);
    }

    if (ok) {
        hintLabel_->setText(svgMetadataOmitted
            ? i18n::tr(language_, "已导出: %1（内嵌可编辑数据超过 8 MiB 上限，已省略）").arg(QFileInfo(outPath).fileName())
            : i18n::tr(language_, "已导出: %1").arg(QFileInfo(outPath).fileName()));
    } else {
        QMessageBox::warning(this, i18n::tr(language_, "导出失败"), i18n::tr(language_, "无法写出导出文件。"));
    }
    restoreCanvasKeyboardFocus();
}

void MainWindow::onImportSmilesPrompt() {
    commitActiveInlineEditor();
    bool ok = false;
    QString rawInput = QInputDialog::getText(
        this, i18n::tr(language_, "由 SMILES 或 IUPAC 英文名生成 2D 结构"),
        i18n::tr(language_, "输入 SMILES 或 IUPAC 英文化学名称 (如 phenylboronic acid, (2R)-butan-2-ol, CC(=O)Oc1ccccc1C(=O)O):"),
        QLineEdit::Normal, "phenylboronic acid", &ok);
    if (!ok || rawInput.trimmed().isEmpty()) return;

    ChemGraph parsed;
    std::string err;
    Vec2 center = controller_->pages().pageRect(0, 0).center();
    if (!IoChemBridge::importSmilesOrIupacName(parsed, rawInput.trimmed().toStdString(), {0.0f, 0.0f}, controller_->style().fixedBondLengthPt, &err)) {
        QMessageBox::warning(this, i18n::tr(language_, "解析失败"), i18n::coreMessage(language_, err));
        restoreCanvasKeyboardFocus();
        return;
    }

    controller_->undoStack().pushState(controller_->graph());
    controller_->clearSelection();
    controller_->graph().mergeSubgraph(parsed, center);
    emit controller_->sceneChanged();
    if (hintLabel_) hintLabel_->setText(i18n::tr(language_, "已生成结构: %1").arg(rawInput.trimmed()));
    restoreCanvasKeyboardFocus();
}

void MainWindow::onGenerateIupacCaptionBelowSelection() {
    commitActiveInlineEditor();
    std::string summary;
    controller_->generateIupacCaptionsBelowSelection(&summary, /*allowFallbackAllMolecules=*/true);
    if (!summary.empty() && hintLabel_) {
        hintLabel_->setText(i18n::tr(language_, "已生成 IUPAC 系统命名: %1").arg(QString::fromStdString(summary)));
    }
    restoreCanvasKeyboardFocus();
}

void MainWindow::onImportChemDoodleCdsStyle() {
    commitActiveInlineEditor();
    auto builtinStyles = IoChemBridge::loadBuiltinJournalStyles();
    QDialog dialog(this);
    dialog.setWindowTitle(i18n::tr(language_, "加载期刊排版预设"));
    auto* form = new QFormLayout(&dialog);
    auto* styles = new QComboBox(&dialog);
    for (const auto& sp : builtinStyles)
        styles->addItem(QString("%1 (%2)").arg(QString::fromStdString(sp.displayName), QString::fromStdString(sp.id)));
    styles->addItem(i18n::tr(language_, "从本地文件浏览 (.cds)..."));
    form->addRow(i18n::tr(language_, "选择内置期刊规范 (共 14 套) 或浏览本地 .cds 文件:"), styles);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted) return;

    StyleSheet parsed = controller_->style();
    const int idx = styles->currentIndex();
    if (idx >= 0 && idx < int(builtinStyles.size())) {
        parsed = builtinStyles[size_t(idx)].style;
    } else {
        QString path = QFileDialog::getOpenFileName(this, i18n::tr(language_, "选择样式文件 (.cds)"), QString(), i18n::tr(language_, "期刊样式 (*.cds)"));
        if (path.isEmpty()) return;
        QFile f(path);
        std::string cdsData;
        if (f.open(QIODevice::ReadOnly)) cdsData = f.readAll().toStdString();
        if (!IoChemBridge::parseChemDoodleCds(cdsData, parsed)) {
            QMessageBox::warning(this, i18n::tr(language_, "加载失败"), i18n::tr(language_, "无法解析所选 .cds 样式预设。"));
            return;
        }
    }
    controller_->undoStack().pushState(controller_->graph());
    controller_->style() = parsed;
    controller_->graph().rescaleBondLengths({}, parsed.fixedBondLengthPt);
    syncUiFromStyle();
    emit controller_->strokeStateChanged();
    emit controller_->sceneChanged();
    if (hintLabel_) hintLabel_->setText(i18n::tr(language_, "已应用期刊排版预设: %1 (键长 %2 pt, 线宽 %3 pt)")
        .arg(QString::fromStdString(parsed.name))
        .arg(parsed.fixedBondLengthPt, 0, 'f', 1)
        .arg(parsed.lineWidthPt, 0, 'f', 2));
    restoreCanvasKeyboardFocus();
}

void MainWindow::onOpenChemDoodleTemplatesDialog() {
    commitActiveInlineEditor();
    auto categories = IoChemBridge::loadBuiltinTemplateCategories(controller_->style().fixedBondLengthPt);

    QDialog dlg(this);
    dlg.setWindowTitle(i18n::tr(language_, "内置二维分子模板库与交互接点接枝 (25 大类 · 372 个标准结构)"));
    dlg.resize(860, 540);
    auto* hbox = new QHBoxLayout(&dlg);

    auto* catList = new QListWidget(&dlg);
    catList->setFixedWidth(235);
    auto* tplList = new QListWidget(&dlg);
    auto* rightCol = new QVBoxLayout();

    uint32_t selAttachAtomId = 0;
    uint32_t selAttachBondId = 0;
    Rect2D curPreviewBounds{};

    class ClickablePreviewLabel : public QLabel {
    public:
        std::function<void(QPointF)> onClicked;
        explicit ClickablePreviewLabel(QWidget* parent = nullptr) : QLabel(parent) {
            setCursor(Qt::PointingHandCursor);
        }
    protected:
        void mousePressEvent(QMouseEvent* ev) override {
            if (ev->button() == Qt::LeftButton && onClicked) onClicked(ev->position());
            QLabel::mousePressEvent(ev);
        }
    };

    auto* previewLbl = new ClickablePreviewLabel(&dlg);
    previewLbl->setFixedSize(280, 280);
    previewLbl->setAlignment(Qt::AlignCenter);
    previewLbl->setStyleSheet("background:#FFFFFF; border:1px solid #E2E8F0; border-radius:8px;");

    auto* attachInfoLbl = new QLabel(i18n::tr(language_, "提示：点击上方预览图中的任意【原子】或【化学键】，即可指定模板接枝点或并环融合键！"), &dlg);
    attachInfoLbl->setWordWrap(true);
    attachInfoLbl->setStyleSheet("color:#1D4ED8; font-size:8.5pt;");

    auto* stampModeBtn = new QPushButton(i18n::tr(language_, "以所选接点进入画布接枝 / 并环盖章模式"), &dlg);
    stampModeBtn->setStyleSheet("background:#059669; color:#FFFFFF; font-weight:600; padding:6px 12px; border-radius:6px;");

    auto* placeBtn = new QPushButton(i18n::tr(language_, "直接插入模板到画布中央 (1 步可撤销)"), &dlg);
    placeBtn->setStyleSheet("background:#1E293B; color:#FFFFFF; font-weight:600; padding:6px 12px; border-radius:6px;");

    auto* browseExtBtn = new QPushButton(i18n::tr(language_, "导入本地自定义 .cdt 模板文件..."), &dlg);
    browseExtBtn->setStyleSheet("background:#F8FAFC; color:#334155; border:1px solid #E2E8F0; padding:5px 10px; border-radius:6px;");

    rightCol->addWidget(previewLbl);
    rightCol->addWidget(attachInfoLbl);
    rightCol->addWidget(stampModeBtn);
    rightCol->addWidget(placeBtn);
    rightCol->addWidget(browseExtBtn);
    rightCol->addStretch(1);

    hbox->addWidget(catList);
    hbox->addWidget(tplList, 1);
    hbox->addLayout(rightCol);

    std::vector<ChemDoodleTemplateEntry> currentTemplates;
    for (const auto& c : categories) {
        catList->addItem(i18n::tr(language_, c.displayName.c_str()));
    }

    auto refreshPreview = [&]() {
        int row = tplList->currentRow();
        if (row < 0 || row >= int(currentTemplates.size())) {
            previewLbl->clear();
            return;
        }
        const ChemGraph& g = currentTemplates[size_t(row)].graph;
        curPreviewBounds = g.computeBounds().expanded(10.0f);
        QPixmap pm(560, 560);
        pm.setDevicePixelRatio(2.0);
        pm.fill(Qt::white);
        {
            QPainter p(&pm);
            p.setRenderHint(QPainter::Antialiasing, true);
            float sc = std::min(264.0f / std::max(12.0f, curPreviewBounds.width()),
                                264.0f / std::max(12.0f, curPreviewBounds.height()));
            Vec2 cPt = curPreviewBounds.center();
            p.save();
            p.translate(140.0, 140.0);
            p.scale(sc, sc);
            p.translate(-cPt.x, -cPt.y);
            IoChemBridge::paintSceneToPainter(p, g, controller_->style(), {0.0f, 0.0f}, true, false, true);
            if (selAttachAtomId != 0) {
                if (const Atom* aa = g.findAtom(selAttachAtomId)) {
                    p.setPen(QPen(QColor(0x05, 0x96, 0x69), 2.2 / sc));
                    p.setBrush(QColor(0x10, 0xB9, 0x81, 80));
                    p.drawEllipse(QPointF(aa->pos.x, aa->pos.y), 4.8 / sc, 4.8 / sc);
                }
            }
            if (selAttachBondId != 0) {
                if (const Bond* ab = g.findBond(selAttachBondId)) {
                    const Atom* a0 = g.findAtom(ab->atomA);
                    const Atom* a1 = g.findAtom(ab->atomB);
                    if (a0 && a1) {
                        p.setPen(QPen(QColor(0x02, 0x84, 0xC7, 190), 5.5 / sc, Qt::SolidLine, Qt::RoundCap));
                        p.drawLine(QPointF(a0->pos.x, a0->pos.y), QPointF(a1->pos.x, a1->pos.y));
                    }
                }
            }
            p.restore();
        }
        previewLbl->setPixmap(pm);
    };

    previewLbl->onClicked = [&](QPointF clickPos) {
        int row = tplList->currentRow();
        if (row < 0 || row >= int(currentTemplates.size())) return;
        const ChemGraph& g = currentTemplates[size_t(row)].graph;
        float sc = std::min(264.0f / std::max(12.0f, curPreviewBounds.width()),
                            264.0f / std::max(12.0f, curPreviewBounds.height()));
        Vec2 cPt = curPreviewBounds.center();
        Vec2 docPt{
            float(clickPos.x() - 140.0) / sc + cPt.x,
            float(clickPos.y() - 140.0) / sc + cPt.y
        };
        SpatialIndex sp;
        sp.syncWithGraph(g);
        HitResult h = sp.hitTest(g, docPt, 8.0f / std::max(0.2f, sc));
        if (h.kind == HitKind::Atom) {
            selAttachAtomId = h.id;
            selAttachBondId = 0;
            attachInfoLbl->setText(i18n::tr(language_, "已选定模板接枝原子 #%1（悬停画布原子可一键取代基接枝！）").arg(h.id));
            refreshPreview();
        } else if (h.kind == HitKind::Bond) {
            selAttachBondId = h.id;
            selAttachAtomId = 0;
            attachInfoLbl->setText(i18n::tr(language_, "已选定模板融合键 #%1（悬停画布化学键可自动朝外侧并环融合！）").arg(h.id));
            refreshPreview();
        }
    };

    connect(catList, &QListWidget::currentRowChanged, &dlg, [&](int catIdx) {
        tplList->clear();
        currentTemplates.clear();
        selAttachAtomId = 0;
        selAttachBondId = 0;
        if (catIdx < 0 || catIdx >= int(categories.size())) return;
        currentTemplates = categories[size_t(catIdx)].templates;
        for (const auto& t : currentTemplates) {
            tplList->addItem(QString::fromStdString(t.displayName));
        }
        if (!currentTemplates.empty()) tplList->setCurrentRow(0);
    });
    connect(browseExtBtn, &QPushButton::clicked, &dlg, [&]() {
        QString cdtPath = QFileDialog::getOpenFileName(&dlg, i18n::tr(language_, "选择自定义二维模板文件 (.cdt)"), QString(), i18n::tr(language_, "模板文件 (*.cdt)"));
        if (cdtPath.isEmpty()) return;
        QFile f(cdtPath);
        if (!f.open(QIODevice::ReadOnly)) return;
        std::string base = QFileInfo(cdtPath).completeBaseName().toStdString();
        auto extTpls = IoChemBridge::parseChemDoodleCdtXml(f.readAll().toStdString(), base, controller_->style().fixedBondLengthPt);
        if (!extTpls.empty()) {
            categories.push_back({base, i18n::tr(language_, "%1 (自定义)").arg(QString::fromStdString(base)).toStdString(), std::move(extTpls)});
            catList->addItem(QString::fromStdString(categories.back().displayName));
            catList->setCurrentRow(catList->count() - 1);
        }
    });
    connect(tplList, &QListWidget::currentRowChanged, &dlg, [&](int row) {
        selAttachAtomId = 0;
        selAttachBondId = 0;
        if (row >= 0 && row < int(currentTemplates.size())) {
            const ChemGraph& g = currentTemplates[size_t(row)].graph;
            if (!g.atoms().empty()) selAttachAtomId = g.atoms().front().id;
            if (!g.bonds().empty()) selAttachBondId = g.bonds().front().id;
        }
        refreshPreview();
    });

    int acceptMode = 1; // 1 = direct center insert, 2 = interactive canvas stamp/fuse tool
    connect(tplList, &QListWidget::itemDoubleClicked, &dlg, [&](QListWidgetItem*) { acceptMode = 1; dlg.accept(); });
    connect(placeBtn, &QPushButton::clicked, &dlg, [&]() { acceptMode = 1; dlg.accept(); });
    connect(stampModeBtn, &QPushButton::clicked, &dlg, [&]() { acceptMode = 2; dlg.accept(); });

    if (catList->count() > 0) catList->setCurrentRow(0);
    if (dlg.exec() == QDialog::Accepted) {
        int row = tplList->currentRow();
        if (row >= 0 && row < int(currentTemplates.size())) {
            const auto& tpl = currentTemplates[size_t(row)];
            if (acceptMode == 2) {
                controller_->activateCustomTemplateTool(
                    tpl.graph, selAttachAtomId, selAttachBondId, QString::fromStdString(tpl.displayName));
            } else {
                controller_->undoStack().pushState(controller_->graph());
                Vec2 targetPt = controller_->pages().pageRect(0, 0).center();
                controller_->graph().mergeSubgraph(tpl.graph, targetPt);
                emit controller_->sceneChanged();
                if (hintLabel_) {
                    hintLabel_->setText(i18n::tr(language_, "已放置模板: %1").arg(QString::fromStdString(tpl.displayName)));
                }
            }
        }
    }
    restoreCanvasKeyboardFocus();
}

void MainWindow::onOpenPeriodicTableDialog() {
    commitActiveInlineEditor();
    QDialog dlg(this);
    dlg.setWindowTitle(i18n::tr(language_, "IUPAC 元素周期表与同位素选择面板 — JChemDraft"));
    dlg.resize(860, 440);
    auto* vbox = new QVBoxLayout(&dlg);

    static const std::tuple<int, int, uint8_t> kPTableLayout[] = {
        {0,0,1}, {0,17,2},
        {1,0,3}, {1,1,4}, {1,12,5}, {1,13,6}, {1,14,7}, {1,15,8}, {1,16,9}, {1,17,10},
        {2,0,11},{2,1,12},{2,12,13},{2,13,14},{2,14,15},{2,15,16},{2,16,17},{2,17,18},
        {3,0,19},{3,1,20},{3,2,21},{3,3,22},{3,4,23},{3,5,24},{3,6,25},{3,7,26},{3,8,27},{3,9,28},{3,10,29},{3,11,30},{3,12,31},{3,13,32},{3,14,33},{3,15,34},{3,16,35},{3,17,36},
        {4,0,37},{4,1,38},{4,2,39},{4,3,40},{4,4,41},{4,5,42},{4,6,43},{4,7,44},{4,8,45},{4,9,46},{4,10,47},{4,11,48},{4,12,49},{4,13,50},{4,14,51},{4,15,52},{4,16,53},{4,17,54},
        {5,0,55},{5,1,56},{5,2,57},{5,3,72},{5,4,73},{5,5,74},{5,6,75},{5,7,76},{5,8,77},{5,9,78},{5,10,79},{5,11,80},{5,12,81},{5,13,82},{5,14,83},{5,15,84},{5,16,85},{5,17,86},
        {6,3,58},{6,4,59},{6,5,60},{6,6,61},{6,7,62},{6,8,63},{6,9,64},{6,10,65},{6,11,66},{6,12,67},{6,13,68},{6,14,69},{6,15,70},{6,16,71},
        {7,3,90},{7,4,91},{7,5,92}
    };

    uint8_t chosenZ = 6;
    uint8_t initialIso = 0;
    if (!controller_->overlay().sel.atoms.empty()) {
        if (const Atom* firstSel = controller_->graph().findAtom(*controller_->overlay().sel.atoms.begin());
            firstSel && firstSel->atomicNumber > 0) {
            chosenZ = firstSel->atomicNumber;
            initialIso = firstSel->isotope;
        }
    }
    auto* grid = new QGridLayout();
    grid->setSpacing(3);
    auto* infoLbl = new QLabel(
        i18n::tr(language_, "已选元素: %1 (Z = %2)")
            .arg(QString::fromUtf8(elementInfo(chosenZ).symbol)).arg(chosenZ),
        &dlg);
    infoLbl->setStyleSheet("font-weight:700; color:#0F172A; padding:4px;");

    auto* isoSpin = new QSpinBox(&dlg);
    isoSpin->setRange(0, 255);
    isoSpin->setValue(initialIso);
    isoSpin->setSpecialValueText(i18n::tr(language_, "天然丰度 (无同位素上标)"));

    auto elemStatsForZ = [](uint8_t z) -> FormulaStats {
        ChemGraph tg;
        uint32_t id = tg.addAtom({0.0f, 0.0f}, z);
        if (Atom* a = tg.findAtomMutable(id)) a->charge = 0;
        // Isolate bare atom weight by bonding to dummy Z=0 so implicit H = 0:
        for (int k = 0; k < elementInfo(z).defaultValence; ++k) {
            uint32_t d = tg.addAtom({float(k + 1) * 5.0f, 0.0f}, 0);
            tg.addBond(id, d, BondOrder::Single);
        }
        return tg.computeFormulaAndWeight({id});
    };

    for (const auto& [r, c, z] : kPTableLayout) {
        const ElementInfo& ei = elementInfo(z);
        FormulaStats efs = elemStatsForZ(z);
        auto* b = new QPushButton(QString::fromUtf8(ei.symbol), &dlg);
        b->setFixedSize(41, 34);
        QString bg = (z == 6 || z == 7 || z == 8 || z == 9 || z == 15 || z == 16 || z == 17 || z == 35 || z == 53)
            ? "#E0F2FE"
            : ((c >= 2 && c <= 11 && r <= 5) ? "#FEF3C7" : "#F1F5F9");
        b->setStyleSheet(QString("background:%1; font-weight:700; border:1px solid #94A3B8; border-radius:4px;").arg(bg));
        b->setToolTip(i18n::tr(language_, "Z = %1 (%2), 原子量 %3").arg(z).arg(ei.symbol).arg(efs.molecularWeight, 0, 'f', 3));
        connect(b, &QPushButton::clicked, &dlg, [&, z, ei, efs]() {
            chosenZ = z;
            infoLbl->setText(i18n::tr(language_, "已选元素: %1 (Z = %2, 标准原子量 %3, 精确同位素质量 %4)")
                .arg(ei.symbol).arg(z).arg(efs.molecularWeight, 0, 'f', 3).arg(efs.exactMass, 0, 'f', 4));
        });
        grid->addWidget(b, r, c);
    }
    vbox->addLayout(grid);

    auto* botRow = new QHBoxLayout();
    botRow->addWidget(infoLbl, 1);
    botRow->addWidget(new QLabel(i18n::tr(language_, "质量数 (如 ¹³C 填 13, ²H/D 填 2):"), &dlg));
    botRow->addWidget(isoSpin);
    auto* applyBtn = new QPushButton(i18n::tr(language_, "应用到选中原子 / 插入到画布"), &dlg);
    applyBtn->setStyleSheet("background:#0284C7; color:#FFFFFF; font-weight:600; padding:6px 14px; border-radius:5px;");
    botRow->addWidget(applyBtn);
    vbox->addLayout(botRow);

    connect(applyBtn, &QPushButton::clicked, &dlg, &QDialog::accept);
    if (dlg.exec() == QDialog::Accepted) {
        controller_->undoStack().pushState(controller_->graph());
        uint8_t iso = static_cast<uint8_t>(isoSpin->value());
        if (!controller_->overlay().sel.atoms.empty()) {
            for (uint32_t aid : controller_->overlay().sel.atoms) {
                if (Atom* a = controller_->graph().findAtomMutable(aid)) {
                    const bool elementChanged = (a->atomicNumber != chosenZ);
                    a->atomicNumber = chosenZ;
                    a->isotope = iso;
                    a->customLabel.clear();
                    if (elementChanged) a->explicitHydrogens.reset();
                }
            }
        } else {
            uint32_t aid = controller_->graph().addAtom(controller_->pages().pageRect(0, 0).center(), chosenZ);
            if (Atom* a = controller_->graph().findAtomMutable(aid)) a->isotope = iso;
        }
        IoChemBridge::refreshAutoCIP(controller_->graph(), controller_->style().fontSizePt);
        emit controller_->sceneChanged();
    }
    restoreCanvasKeyboardFocus();
}

void MainWindow::onOpenPeptideBuilderDialog() {
    commitActiveInlineEditor();
    bool ok = false;
    QString seq = QInputDialog::getText(
        this, i18n::tr(language_, "多肽氨基酸序列构建器 (L/D 立体构型自动生成)"),
        i18n::tr(language_, "输入单字母序列 (如 ACDEFGHIK) 或连字符三字母序列 (如 H-Ala-D-Phe-Pro-Gly-OH):"),
        QLineEdit::Normal, "H-Ala-Phe-Val-Gly-OH", &ok);
    if (!ok || seq.trimmed().isEmpty()) return;

    controller_->undoStack().pushState(controller_->graph());
    Vec2 origin = controller_->pages().pageRect(0, 0).center() - Vec2{90.0f, 0.0f};
    std::string pepErr;
    GraphSelectionSet added = controller_->graph().addPeptideSequence(
        seq.trimmed().toStdString(), origin, controller_->style().fixedBondLengthPt, &pepErr);
    if (added.atoms.empty()) {
        controller_->performUndo();
        QMessageBox::warning(this, i18n::tr(language_, "多肽序列解析失败"),
                             pepErr.empty() ? i18n::tr(language_, "未能识别有效的标准氨基酸缩写，请检查输入格式。") : i18n::coreMessage(language_, pepErr));
    } else {
        IoChemBridge::refreshAutoCIP(controller_->graph(), controller_->style().fontSizePt);
        emit controller_->sceneChanged();
        if (hintLabel_) hintLabel_->setText(i18n::tr(language_, "已生成多肽链: %1（共 %2 个原子，含天然 L/D 楔形手性碳）")
            .arg(seq.trimmed()).arg(added.atoms.size()));
    }
    restoreCanvasKeyboardFocus();
}

void MainWindow::onBalanceReactionEquation() {
    commitActiveInlineEditor();
    controller_->undoStack().pushState(controller_->graph());
    BalancedReactionResult res = IoChemBridge::balanceCanvasReaction(controller_->graph(), true);
    if (res.success) {
        emit controller_->sceneChanged();
        if (hintLabel_) hintLabel_->setText(i18n::tr(language_, "已精确配平方程式: %1").arg(QString::fromStdString(res.formattedEquation)));
    } else {
        controller_->undoStack().undo(controller_->graph());
        QMessageBox::information(this, i18n::tr(language_, "化学方程式自动配平"), res.errorMessage.empty()
            ? i18n::tr(language_, "请先在反应箭头左侧绘制反应物、右侧绘制产物后再执行配平。")
            : i18n::coreMessage(language_, res.errorMessage));
    }
    restoreCanvasKeyboardFocus();
}

void MainWindow::onOpenProtonNmrDialog() {
    commitActiveInlineEditor();
    ChemGraph target = controller_->overlay().sel.atoms.empty()
        ? controller_->graph()
        : controller_->graph().extractSubgraph(controller_->overlay().sel);
    auto multiplets = IoChemBridge::simulateFirstOrderProtonNmr(target, 400.0);
    if (multiplets.empty()) {
        QMessageBox::information(this, i18n::tr(language_, "¹H NMR 模拟预览"), i18n::tr(language_, "当前分子无可观测的质子 (¹H) 信号。"));
        return;
    }

    QDialog dlg(this);
    dlg.setWindowTitle(i18n::tr(language_, "¹H NMR (400 MHz) 一阶多重峰谱图模拟预览 — JChemDraft"));
    dlg.resize(780, 460);
    auto* vbox = new QVBoxLayout(&dlg);

    class NmrPlotWidget : public QWidget {
    public:
        std::vector<NmrMultipletGroup> mults;
        explicit NmrPlotWidget(std::vector<NmrMultipletGroup> m, QWidget* parent = nullptr)
            : QWidget(parent), mults(std::move(m)) {
            setMinimumHeight(230);
        }
    protected:
        void paintEvent(QPaintEvent*) override {
            QPainter p(this);
            p.setRenderHint(QPainter::Antialiasing, true);
            p.fillRect(rect(), Qt::white);
            const double padL = 36.0, padR = 24.0, padT = 22.0, padB = 34.0;
            const double w = std::max(80.0, width() - padL - padR);
            const double h = std::max(60.0, height() - padT - padB);
            const double ppmMax = 11.5, ppmMin = 0.0;
            auto xOfPpm = [&](double ppm) { return padL + ((ppmMax - ppm) / (ppmMax - ppmMin)) * w; };

            const int N = 1600;
            std::vector<double> ys(size_t(N), 0.0);
            double maxY = 1e-6;
            const double gammaPpm = 0.012;
            for (int i = 0; i < N; ++i) {
                double ppm = ppmMax - (double(i) / double(N - 1)) * (ppmMax - ppmMin);
                double val = 0.0;
                for (const auto& m : mults) {
                    if (!m.lines.empty()) {
                        for (const auto& ln : m.lines) {
                            double dx = ppm - ln.ppm;
                            val += ln.intensity * (gammaPpm * gammaPpm) / (dx * dx + gammaPpm * gammaPpm);
                        }
                    } else {
                        double dx = ppm - m.centerPpm;
                        val += double(m.numProtons) * (gammaPpm * gammaPpm) / (dx * dx + gammaPpm * gammaPpm);
                    }
                }
                ys[size_t(i)] = val;
                maxY = std::max(maxY, val);
            }

            p.setPen(QPen(QColor(0x64, 0x74, 0x8B), 1.1));
            p.drawLine(QPointF(padL, padT + h), QPointF(padL + w, padT + h));
            QFont tf("DejaVu Sans", 8);
            p.setFont(tf);
            for (int ppm = 0; ppm <= 11; ++ppm) {
                double x = xOfPpm(ppm);
                p.drawLine(QPointF(x, padT + h), QPointF(x, padT + h + 5.0));
                p.drawText(QRectF(x - 14.0, padT + h + 6.0, 28.0, 18.0), Qt::AlignCenter, QString::number(ppm));
            }
            p.drawText(QRectF(padL + w - 70.0, padT + h + 18.0, 70.0, 16.0), Qt::AlignRight, "δ (ppm)");

            QPainterPath spec;
            for (int i = 0; i < N; ++i) {
                double ppm = ppmMax - (double(i) / double(N - 1)) * (ppmMax - ppmMin);
                double x = xOfPpm(ppm);
                double y = padT + h - (ys[size_t(i)] / maxY) * (h * 0.88);
                if (i == 0) spec.moveTo(x, y);
                else spec.lineTo(x, y);
            }
            p.setPen(QPen(QColor(0x1D, 0x4E, 0xD8), 1.45));
            p.drawPath(spec);
        }
    };

    vbox->addWidget(new NmrPlotWidget(multiplets, &dlg), 1);

    QStringList reportParts;
    auto* table = new QTableWidget(int(multiplets.size()), 5, &dlg);
    table->setHorizontalHeaderLabels({
        i18n::tr(language_, "化学位移 δ (ppm)"), i18n::tr(language_, "裂分峰型"), i18n::tr(language_, "耦合常数 J (Hz)"),
        i18n::tr(language_, "积分质子数"), i18n::tr(language_, "化学环境归属")
    });
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    for (int i = 0; i < int(multiplets.size()); ++i) {
        const auto& m = multiplets[size_t(i)];
        QStringList jList;
        for (double jv : m.jHz) jList << QString::number(jv, 'f', 1);
        QString jStr = jList.isEmpty() ? "—" : jList.join(", ");
        table->setItem(i, 0, new QTableWidgetItem(QString::number(m.centerPpm, 'f', 2)));
        table->setItem(i, 1, new QTableWidgetItem(QString::fromStdString(m.patternCode)));
        table->setItem(i, 2, new QTableWidgetItem(jStr));
        table->setItem(i, 3, new QTableWidgetItem(QString("%1H").arg(m.numProtons)));
        table->setItem(i, 4, new QTableWidgetItem(QString::fromStdString(m.label)));
        if (!jList.isEmpty()) {
            reportParts << QString("%1 (%2, J = %3 Hz, %4H)")
                .arg(m.centerPpm, 0, 'f', 2).arg(QString::fromStdString(m.patternCode))
                .arg(jStr).arg(m.numProtons);
        } else {
            reportParts << QString("%1 (%2, %3H)")
                .arg(m.centerPpm, 0, 'f', 2).arg(QString::fromStdString(m.patternCode)).arg(m.numProtons);
        }
    }
    vbox->addWidget(table);

    QString jacsReport = QString("¹H NMR (400 MHz, CDCl₃) δ %1.").arg(reportParts.join(", "));
    auto* repEdit = new QLineEdit(jacsReport, &dlg);
    repEdit->setReadOnly(true);
    vbox->addWidget(repEdit);

    auto* btns = new QHBoxLayout();
    auto* copyRepBtn = new QPushButton(i18n::tr(language_, "复制期刊格式 ¹H NMR 归属文本"), &dlg);
    auto* closeBtn = new QPushButton(i18n::tr(language_, "关闭"), &dlg);
    btns->addWidget(copyRepBtn);
    btns->addStretch(1);
    btns->addWidget(closeBtn);
    vbox->addLayout(btns);
    connect(copyRepBtn, &QPushButton::clicked, &dlg, [&]() {
        QApplication::clipboard()->setText(jacsReport);
        if (hintLabel_) hintLabel_->setText(i18n::tr(language_, "已复制期刊标准格式 ¹H NMR 数据文本"));
    });
    connect(closeBtn, &QPushButton::clicked, &dlg, &QDialog::accept);
    dlg.exec();
    restoreCanvasKeyboardFocus();
}

} // namespace xdc
