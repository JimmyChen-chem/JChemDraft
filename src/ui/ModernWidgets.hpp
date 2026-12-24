// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "I18n.hpp"
#include "../core/ChemTypes.hpp"
#include "../core/IoOpenBabel.hpp"
#include <QColor>
#include <QColorDialog>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFileInfo>
#include <QFrame>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHelpEvent>
#include <QHideEvent>
#include <QIcon>
#include <QImage>
#include <QLabel>
#include <QInputMethod>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QMetaObject>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPushButton>
#include <QRadialGradient>
#include <QScrollArea>
#include <QScrollBar>
#include <QTextBlock>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextEdit>
#include <QTextFragment>
#include <QToolButton>
#include <QToolTip>
#include <QUrl>
#include <QVBoxLayout>
#include <QWidget>
#include <algorithm>
#include <cmath>
#include <functional>
#include <vector>

namespace xdc {

// Each item is a complete field or tool group. The same line-breaking pass measures
// and positions the groups, including when Qt asks for the height before a resize.
class FlowLayout : public QLayout {
public:
    FlowLayout() {
        setContentsMargins(0, 0, 0, 0);
        setSpacing(5);
    }
    ~FlowLayout() override {
        while (auto* item = takeAt(0)) delete item;
    }
    void addItem(QLayoutItem* item) override { items_.append(item); }
    int count() const override { return int(items_.size()); }
    QLayoutItem* itemAt(int i) const override { return items_.value(i); }
    QLayoutItem* takeAt(int i) override { return i >= 0 && i < count() ? items_.takeAt(i) : nullptr; }
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int w) const override { return arrange(QRect(0, 0, w, 0), false); }
    void setGeometry(const QRect& rect) override {
        QLayout::setGeometry(rect);
        arrange(rect, true);
    }
    QSize minimumSize() const override {
        QSize result(0, 0);
        for (auto* item : items_) result = result.expandedTo(item->minimumSize());
        return result;
    }
    QSize sizeHint() const override {
        QSize result(0, 0);
        for (auto* item : items_) {
            const QSize size = item->sizeHint();
            result.rwidth() += size.width();
            result.setHeight(std::max(result.height(), size.height()));
        }
        result.rwidth() += spacing() * std::max(0, count() - 1);
        return result;
    }
    QHBoxLayout* addGroup(Qt::Alignment alignment = {}) {
        auto* group = new QWidget;
        group->setObjectName("studioGroup");
        auto* box = new QHBoxLayout(group);
        box->setContentsMargins(0, 0, 0, 0);
        box->setSpacing(spacing());
        addWidget(group);
        setAlignment(group, alignment);
        return box;
    }
private:
    int arrange(const QRect& rect, bool place) const {
        int y = rect.y();
        for (int first = 0; first < count();) {
            int end = first, used = 0, height = 0;
            while (end < count()) {
                const QSize size = items_[end]->sizeHint();
                const int next = used + (end == first ? 0 : spacing()) + size.width();
                if (end > first && next > rect.width()) break;
                used = next;
                height = std::max(height, size.height());
                ++end;
            }
            if (place) {
                int x = rect.x();
                for (int i = first; i < end; ++i) {
                    auto* item = items_[i];
                    const QSize size = item->sizeHint();
                    if (item->alignment().testFlag(Qt::AlignRight)) x += std::max(0, rect.width() - used);
                    item->setGeometry(QRect(QPoint(x, y + (height - size.height()) / 2), size));
                    x += size.width() + spacing();
                }
            }
            y += height + (end < count() ? spacing() : 0);
            first = end;
        }
        return y - rect.y();
    }
    QList<QLayoutItem*> items_;
};

// Normally both toolbars take their exact wrapped height. In a short tiled window
// the canvas keeps its minimum height and the remaining toolbar lines can scroll.
class StudioBarScrollArea : public QScrollArea {
public:
    explicit StudioBarScrollArea(QWidget* bars) {
        setFrameShape(QFrame::NoFrame);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        verticalScrollBar()->setStyleSheet(
            "QScrollBar:vertical { width: 7px; margin: 0; background: #F8FAFC; }"
            "QScrollBar::handle:vertical { background: #CBD5E1; border-radius: 3px; min-height: 16px; }"
            "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }");
        setWidgetResizable(true);
        auto policy = QSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        policy.setHeightForWidth(true);
        setSizePolicy(policy);
        setWidget(bars);
    }
    int heightForWidth(int width) const override { return widget()->heightForWidth(width); }
    QSize sizeHint() const override { return widget()->sizeHint(); }
    QSize minimumSizeHint() const override { return widget()->minimumSizeHint(); }
};

// Keep the full text available to accessibility and paint only what fits.
class ElidedLabel : public QLabel {
public:
    ElidedLabel(const QString& text, QWidget* parent) : QLabel(text, parent) {
        setTextFormat(Qt::PlainText);
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    }
    QSize minimumSizeHint() const override { return {0, QLabel::minimumSizeHint().height()}; }
protected:
    bool event(QEvent* event) override {
        if (event->type() == QEvent::ToolTip && fontMetrics().horizontalAdvance(text()) > contentsRect().width()) {
            QToolTip::showText(static_cast<QHelpEvent*>(event)->globalPos(), Qt::convertFromPlainText(text()), this);
            return true;
        }
        return QLabel::event(event);
    }
    void paintEvent(QPaintEvent* event) override {
        QFrame::paintEvent(event);
        QPainter painter(this);
        const QRect area = contentsRect();
        painter.setPen(palette().color(foregroundRole()));
        painter.drawText(area, alignment(), fontMetrics().elidedText(text(), Qt::ElideRight, area.width()));
    }
};

// Keep rich HTML analysis cards wrapped inside fixed-width sidebars without inflating layout width
// or letting vertical layout compression clip wrapped lines.
class WrappingCardLabel : public QLabel {
public:
    explicit WrappingCardLabel(const QString& text, QWidget* parent = nullptr) : QLabel(text, parent) {
        setWordWrap(true);
        QSizePolicy sp(QSizePolicy::Ignored, QSizePolicy::Minimum);
        sp.setHeightForWidth(true);
        setSizePolicy(sp);
    }
    QSize minimumSizeHint() const override {
        const int baseH = QLabel::minimumSizeHint().height();
        const int w = width();
        if (w > 20) {
            const int hfw = heightForWidth(w);
            if (hfw > 0) return {0, std::max(baseH, hfw)};
        }
        return {0, baseH};
    }
    QSize sizeHint() const override {
        const int w = width();
        if (w > 20) {
            const int hfw = heightForWidth(w);
            if (hfw > 0) return {w, hfw};
        }
        return {0, QLabel::sizeHint().height()};
    }
protected:
    void resizeEvent(QResizeEvent* event) override {
        QLabel::resizeEvent(event);
        if (event && event->oldSize().width() != event->size().width()) {
            updateGeometry();
        }
    }
};

// Inserts zero-width break opportunities between complete element/count tokens (e.g., C3578 / H4418 / Br27)
// so long multi-molecule formulas wrap cleanly at element boundaries in narrow sidebars without altering clipboard data.
inline QString formatWrappableFormulaHtml(const std::string& hillFormula) {
    QString out;
    const QString src = QString::fromStdString(hillFormula);
    out.reserve(src.size() * 2);
    for (int i = 0; i < src.size(); ++i) {
        const QChar ch = src[i];
        if (i > 0 && ch.isUpper()) {
            out.append(QChar(0x200B));
        }
        if (ch == QLatin1Char('&')) out.append(QStringLiteral("&amp;"));
        else if (ch == QLatin1Char('<')) out.append(QStringLiteral("&lt;"));
        else if (ch == QLatin1Char('>')) out.append(QStringLiteral("&gt;"));
        else if (ch == QLatin1Char('"')) out.append(QStringLiteral("&quot;"));
        else out.append(ch);
    }
    return out;
}

// Fixed-width vertical palette container whose inner content widget is strictly clamped to viewport width,
// preventing wide rich labels or native button size hints from clipping against the right edge.
class FixedWidthScrollArea : public QScrollArea {
public:
    explicit FixedWidthScrollArea(int fixedW, QWidget* parent = nullptr) : QScrollArea(parent) {
        setFrameShape(QFrame::NoFrame);
        setFixedWidth(fixedW);
        setWidgetResizable(true);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setStyleSheet("QScrollArea { background: white; } QScrollBar:vertical { width: 5px; }");
        viewport()->installEventFilter(this);
    }

    void setConstrainedWidget(QWidget* contents) {
        if (contents) {
            contents->setMinimumWidth(0);
        }
        setWidget(contents);
        clampContentWidth();
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (watched == viewport() &&
            (event->type() == QEvent::Resize || event->type() == QEvent::Show || event->type() == QEvent::LayoutRequest)) {
            clampContentWidth();
        }
        return QScrollArea::eventFilter(watched, event);
    }

    void resizeEvent(QResizeEvent* event) override {
        QScrollArea::resizeEvent(event);
        clampContentWidth();
    }

private:
    void clampContentWidth() {
        QWidget* w = widget();
        if (!w || !viewport()) return;
        const int vw = std::max(0, viewport()->width());
        if (vw > 0 && vw != lastClampedWidth_) {
            lastClampedWidth_ = vw;
            w->setMinimumWidth(0);
            w->setMaximumWidth(vw);
            w->updateGeometry();
        }
    }

    int lastClampedWidth_ = -1;
};

// Keep every tool reachable when a short window cannot show an entire palette.
inline QScrollArea* scrollablePalette(QWidget* contents, int width) {
    auto* scroll = new FixedWidthScrollArea(width);
    scroll->setConstrainedWidget(contents);
    return scroll;
}

enum class ToolIconId {
    HandPan,
    SelectLasso,
    SelectMarquee,
    Eraser,
    HighlighterMarker,
    PenFreehand,
    PenSplineNodes,
    AtomText,
    BondSingle,
    BondDouble,
    BondTriple,
    BondDashedTS,
    BondPartialDoubleTS,
    BondSolidWedge,
    BondHashedWedge,
    BondHashedParallel,
    BondHollowWedge,
    BondBold,
    BondWavy,
    AcyclicChain,
    RingBenzene,
    RingCyclohexane,
    RingCyclopentane,
    RingCyclopentadiene,
    RingCyclobutane,
    RingCyclopropane,
    RingCycloheptane,
    RingCyclooctane,
    RingChair1,
    RingChair2,
    RingNewmanStag,
    RingSawhorse,
    RingNorbornane,
    RingIndole,
    RingColorFill,
    ArrowCurved2e,
    ArrowFishhookLeft,
    ArrowFishhookRight,
    ArrowStraight,
    ArrowRetrosyn,
    ArrowEquilibrium,
    ArrowResonance,
    CurveSmooth,
    BracketTS,
    BracketPolymer,
    BracketPlainSquare,
    BracketCurly,
    BracketRound,
    BoxDashed,
    BoxSolid,
    SymPlusCircle,
    SymMinusCircle,
    SymRadicalDot,
    SymLonePair,
    SymDoubleDagger,
    OrbitalPLobe,
    OrbitalSp3,
    OrbitalDClover,
    OrbitalSSphere,
    TlcPlate,
    MassFrag,
    Perspective3D,
    Workbench3D,
    RetrosynCut,
    StoichiometryTable
};

class VectorIconFactory {
public:
    static QIcon makeDrawerChevron(bool expanded) {
        QPixmap pm(32, 32);
        pm.setDevicePixelRatio(2);
        pm.fill(Qt::transparent);
        QPainter painter(&pm);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(QColor(0x47, 0x55, 0x69), 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        const int start = expanded ? 6 : 10;
        const int end = 16 - start;
        painter.drawPolyline(QPolygonF({QPointF(start, 4), QPointF(end, 8), QPointF(start, 12)}));
        return QIcon(pm);
    }
    static QIcon make(ToolIconId id, QColor accent = QColor(0x1E, 0x29, 0x3B)) {
        QPixmap pm(56, 56);
        pm.setDevicePixelRatio(2.0);
        pm.fill(Qt::transparent);

        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing, true);
        QPen pen(accent, 1.9, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        p.setPen(pen);
        p.setBrush(Qt::NoBrush);

        auto drawRegularRing = [&](int n, double radius, bool innerCircle) {
            QPolygonF poly;
            double startAng = (n == 4) ? (-kPi * 0.25) : (-kPi * 0.5);
            for (int i = 0; i < n; ++i) {
                double a = startAng + i * (2.0 * kPi / double(n));
                poly << QPointF(14.0 + radius * std::cos(a), 14.0 + radius * std::sin(a));
            }
            p.drawPolygon(poly);
            if (innerCircle) {
                p.setPen(QPen(accent, 1.4));
                p.drawEllipse(QPointF(14.0, 14.0), radius * 0.54, radius * 0.54);
            }
        };

        switch (id) {
            case ToolIconId::HandPan: {
                // Clean 4-way navigation / pan hand icon
                p.setPen(QPen(QColor(0x02, 0x84, 0xC7), 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                p.drawLine(QPointF(14, 4), QPointF(14, 24));
                p.drawLine(QPointF(4, 14), QPointF(24, 14));
                p.drawLine(QPointF(14, 4), QPointF(11, 7.2));
                p.drawLine(QPointF(14, 4), QPointF(17, 7.2));
                p.drawLine(QPointF(14, 24), QPointF(11, 20.8));
                p.drawLine(QPointF(14, 24), QPointF(17, 20.8));
                p.drawLine(QPointF(4, 14), QPointF(7.2, 11));
                p.drawLine(QPointF(4, 14), QPointF(7.2, 17));
                p.drawLine(QPointF(24, 14), QPointF(20.8, 11));
                p.drawLine(QPointF(24, 14), QPointF(20.8, 17));
                break;
            }
            case ToolIconId::HighlighterMarker: {
                // Luminous yellow fluorescent ribbon + black bond on top!
                p.setPen(QPen(QColor(0xFD, 0xE0, 0x47), 8.2, Qt::SolidLine, Qt::RoundCap));
                p.drawLine(QPointF(6.5, 20.5), QPointF(21.5, 7.5));
                p.setPen(QPen(accent, 1.9, Qt::SolidLine, Qt::RoundCap));
                p.drawLine(QPointF(6.5, 20.5), QPointF(21.5, 7.5));
                break;
            }
            case ToolIconId::AcyclicChain: {
                QPainterPath zz;
                zz.moveTo(3.5, 19.0);
                zz.lineTo(9.0, 12.5);
                zz.lineTo(14.5, 18.5);
                zz.lineTo(20.0, 12.0);
                zz.lineTo(24.5, 16.5);
                p.setPen(QPen(accent, 1.9, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                p.drawPath(zz);
                QFont fc("Arial", 6, QFont::Bold);
                p.setFont(fc);
                p.setPen(QColor(0x02, 0x84, 0xC7));
                p.drawText(QPointF(14.0, 9.0), "Cn");
                break;
            }
            case ToolIconId::SelectLasso: {
                QPainterPath lasso;
                lasso.moveTo(7, 17);
                lasso.cubicTo(4, 8, 13, 4, 20, 8);
                lasso.cubicTo(25, 11, 23, 19, 15, 20);
                lasso.cubicTo(11, 20.5, 9, 19, 7, 17);
                p.setPen(QPen(QColor(0x02, 0x84, 0xC7), 1.75, Qt::DashLine, Qt::RoundCap));
                p.setBrush(QColor(0x38, 0xBD, 0xF8, 38));
                p.drawPath(lasso);
                p.setPen(pen);
                p.setBrush(Qt::NoBrush);
                p.drawLine(QPointF(7, 17), QPointF(5, 23));
                break;
            }
            case ToolIconId::SelectMarquee: {
                p.setPen(QPen(accent, 1.7, Qt::DashLine, Qt::SquareCap));
                p.setBrush(QColor(0x3B, 0x82, 0xF6, 28));
                p.drawRect(QRectF(5.0, 6.0, 18.0, 16.0));
                break;
            }
            case ToolIconId::Eraser: {
                p.save();
                p.translate(14.0, 13.5);
                p.rotate(-38.0);
                p.setPen(QPen(accent, 1.65, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                p.setBrush(QColor(0xFB, 0x71, 0x85));
                p.drawRoundedRect(QRectF(-8.5, -5.0, 10.5, 10.0), 1.8, 1.8);
                p.setBrush(QColor(0xF1, 0xF5, 0xF9));
                p.drawRoundedRect(QRectF(0.5, -5.0, 8.0, 10.0), 1.5, 1.5);
                p.restore();
                p.setPen(QPen(QColor(0x94, 0xA3, 0xB8), 1.5, Qt::SolidLine, Qt::RoundCap));
                p.drawLine(QPointF(6.0, 22.5), QPointF(22.5, 22.5));
                break;
            }
            case ToolIconId::PenFreehand: {
                // Sleek fountain/stylus nib + flowing S-curve!
                QPainterPath curve;
                curve.moveTo(4.5, 22.5);
                curve.cubicTo(6.0, 11.0, 15.0, 24.0, 19.5, 13.5);
                p.setPen(QPen(QColor(0x02, 0x84, 0xC7), 2.1, Qt::SolidLine, Qt::RoundCap));
                p.drawPath(curve);
                QPolygonF nib;
                nib << QPointF(19.5, 13.5) << QPointF(21.5, 6.5) << QPointF(24.8, 9.8);
                p.setPen(QPen(accent, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                p.setBrush(QColor(0xE2, 0xE8, 0xF0));
                p.drawPolygon(nib);
                break;
            }
            case ToolIconId::PenSplineNodes: {
                QPainterPath curve;
                curve.moveTo(4.5, 21.0);
                curve.cubicTo(9.0, 6.5, 18.5, 21.5, 23.5, 7.5);
                p.setPen(QPen(accent, 1.8, Qt::SolidLine, Qt::RoundCap));
                p.drawPath(curve);
                p.setPen(Qt::NoPen);
                p.setBrush(QColor(0x02, 0x84, 0xC7));
                p.drawEllipse(QPointF(4.5, 21.0), 2.2, 2.2);
                p.drawEllipse(QPointF(14.0, 14.0), 2.2, 2.2);
                p.drawEllipse(QPointF(23.5, 7.5), 2.2, 2.2);
                break;
            }
            case ToolIconId::AtomText: {
                QFont f("Arial", 13, QFont::Bold);
                p.setFont(f);
                p.drawText(QRectF(3, 4, 16, 20), Qt::AlignCenter, "A");
                p.setPen(QPen(QColor(0x02, 0x84, 0xC7), 1.5));
                p.drawLine(QPointF(21, 6), QPointF(21, 22));
                p.drawLine(QPointF(18.5, 6), QPointF(23.5, 6));
                p.drawLine(QPointF(18.5, 22), QPointF(23.5, 22));
                break;
            }
            case ToolIconId::BondSingle:
                p.drawLine(QPointF(5.5, 22.5), QPointF(22.5, 5.5));
                break;
            case ToolIconId::BondDouble:
                p.drawLine(QPointF(4.2, 20.8), QPointF(20.8, 4.2));
                p.drawLine(QPointF(7.4, 24.0), QPointF(24.0, 7.4));
                break;
            case ToolIconId::BondTriple:
                p.drawLine(QPointF(5.5, 22.5), QPointF(22.5, 5.5));
                p.drawLine(QPointF(3.0, 20.0), QPointF(20.0, 3.0));
                p.drawLine(QPointF(8.0, 25.0), QPointF(25.0, 8.0));
                break;
            case ToolIconId::BondDashedTS: {
                QPen dashPen(QColor(0x02, 0x84, 0xC7), 2.1, Qt::CustomDashLine, Qt::RoundCap);
                dashPen.setDashPattern({2.2, 2.2});
                p.setPen(dashPen);
                p.drawLine(QPointF(5.5, 22.5), QPointF(22.5, 5.5));
                break;
            }
            case ToolIconId::BondPartialDoubleTS: {
                p.drawLine(QPointF(4.2, 20.8), QPointF(20.8, 4.2));
                QPen dashPen(QColor(0x02, 0x84, 0xC7), 1.85, Qt::CustomDashLine, Qt::RoundCap);
                dashPen.setDashPattern({2.0, 2.2});
                p.setPen(dashPen);
                p.drawLine(QPointF(7.6, 24.2), QPointF(24.2, 7.6));
                break;
            }
            case ToolIconId::BondSolidWedge: {
                QPolygonF poly;
                poly << QPointF(5.5, 22.5) << QPointF(20.2, 4.2) << QPointF(23.8, 7.8);
                p.setPen(Qt::NoPen);
                p.setBrush(accent);
                p.drawPolygon(poly);
                break;
            }
            case ToolIconId::BondHollowWedge: {
                QPolygonF poly;
                poly << QPointF(5.5, 22.5) << QPointF(20.2, 4.2) << QPointF(23.8, 7.8);
                p.setPen(QPen(accent, 1.5));
                p.setBrush(Qt::white);
                p.drawPolygon(poly);
                break;
            }
            case ToolIconId::BondHashedWedge: {
                for (int i = 0; i <= 5; ++i) {
                    double t = double(i) / 5.0;
                    QPointF c = QPointF(5.5, 22.5) * (1.0 - t) + QPointF(22.0, 6.0) * t;
                    double hw = 0.5 + 2.8 * t;
                    p.drawLine(QPointF(c.x() - hw, c.y() - hw), QPointF(c.x() + hw, c.y() + hw));
                }
                break;
            }
            case ToolIconId::BondHashedParallel: {
                for (int i = 0; i <= 5; ++i) {
                    double t = double(i) / 5.0;
                    QPointF c = QPointF(6.0, 22.0) * (1.0 - t) + QPointF(22.0, 6.0) * t;
                    double hw = 2.55;
                    p.drawLine(QPointF(c.x() - hw, c.y() - hw), QPointF(c.x() + hw, c.y() + hw));
                }
                break;
            }
            case ToolIconId::BondBold: {
                p.setPen(QPen(accent, 4.2, Qt::SolidLine, Qt::FlatCap));
                p.drawLine(QPointF(6.0, 22.0), QPointF(22.0, 6.0));
                break;
            }
            case ToolIconId::BondWavy: {
                QPainterPath w;
                w.moveTo(5.0, 23.0);
                for (int i = 0; i < 5; ++i) {
                    double t0 = (i + 0.5) / 5.0;
                    double t1 = (i + 1.0) / 5.0;
                    double s = (i % 2 == 0) ? 3.0 : -3.0;
                    QPointF mid = QPointF(5.0, 23.0) * (1.0 - t0) + QPointF(23.0, 5.0) * t0 + QPointF(-s, s) * 0.65;
                    QPointF end = QPointF(5.0, 23.0) * (1.0 - t1) + QPointF(23.0, 5.0) * t1;
                    w.quadTo(mid, end);
                }
                p.drawPath(w);
                break;
            }
            case ToolIconId::RingBenzene:        drawRegularRing(6, 9.2, true); break;
            case ToolIconId::RingCyclohexane:    drawRegularRing(6, 9.2, false); break;
            case ToolIconId::RingCyclopentane:   drawRegularRing(5, 9.0, false); break;
            case ToolIconId::RingCyclopentadiene:{
                drawRegularRing(5, 9.0, false);
                p.setPen(QPen(accent, 1.3));
                p.drawArc(QRectF(8.5, 9.0, 11.0, 11.0), -20 * 16, 220 * 16);
                break;
            }
            case ToolIconId::RingCyclobutane:    drawRegularRing(4, 8.8, false); break;
            case ToolIconId::RingCyclopropane:   drawRegularRing(3, 9.0, false); break;
            case ToolIconId::RingCycloheptane:   drawRegularRing(7, 9.2, false); break;
            case ToolIconId::RingCyclooctane:    drawRegularRing(8, 9.2, false); break;
            case ToolIconId::RingChair1:
            case ToolIconId::RingChair2: {
                double sx = (id == ToolIconId::RingChair2) ? -1.0 : 1.0;
                QPolygonF ch;
                ch << QPointF(14.0 + sx * (-10.2), 11.5)
                   << QPointF(14.0 + sx * (-3.0),  8.8)
                   << QPointF(14.0 + sx * (+4.2),  12.6)
                   << QPointF(14.0 + sx * (+10.2), 16.5)
                   << QPointF(14.0 + sx * (+3.0),  19.2)
                   << QPointF(14.0 + sx * (-4.2),  15.4);
                p.drawPolygon(ch);
                break;
            }
            case ToolIconId::RingNewmanStag: {
                p.setPen(QPen(QColor(0x02, 0x84, 0xC7), 1.6));
                for (int i = 0; i < 3; ++i) {
                    double a = (-30.0 + i * 120.0) * kDegToRad;
                    p.drawLine(QPointF(14 + 5.2 * std::cos(a), 14 + 5.2 * std::sin(a)),
                               QPointF(14 + 10.2 * std::cos(a), 14 + 10.2 * std::sin(a)));
                }
                p.setBrush(Qt::white);
                p.setPen(QPen(accent, 1.6));
                p.drawEllipse(QPointF(14, 14), 5.2, 5.2);
                for (int i = 0; i < 3; ++i) {
                    double a = (-90.0 + i * 120.0) * kDegToRad;
                    p.drawLine(QPointF(14, 14), QPointF(14 + 10.2 * std::cos(a), 14 + 10.2 * std::sin(a)));
                }
                break;
            }
            case ToolIconId::RingSawhorse: {
                p.drawLine(QPointF(9, 17), QPointF(19, 11));
                p.drawLine(QPointF(9, 17), QPointF(9, 23));
                p.drawLine(QPointF(9, 17), QPointF(4, 13));
                p.drawLine(QPointF(19, 11), QPointF(19, 5));
                p.drawLine(QPointF(19, 11), QPointF(24, 15));
                break;
            }
            case ToolIconId::RingNorbornane: {
                p.drawLine(QPointF(6, 15), QPointF(10, 21));
                p.drawLine(QPointF(10, 21), QPointF(18, 21));
                p.drawLine(QPointF(18, 21), QPointF(22, 15));
                p.drawLine(QPointF(6, 15), QPointF(14, 6));
                p.drawLine(QPointF(22, 15), QPointF(14, 6));
                p.setPen(QPen(QColor(0x02, 0x84, 0xC7), 1.5));
                p.drawLine(QPointF(6, 15), QPointF(10, 11));
                p.drawLine(QPointF(22, 15), QPointF(18, 11));
                break;
            }
            case ToolIconId::RingIndole: {
                drawRegularRing(6, 7.0, true);
                p.setPen(QPen(QColor(0x02, 0x84, 0xC7), 1.6));
                p.drawLine(QPointF(18, 9), QPointF(24, 11));
                p.drawLine(QPointF(24, 11), QPointF(24, 17));
                p.drawLine(QPointF(24, 17), QPointF(18, 19));
                break;
            }
            case ToolIconId::RingColorFill: {
                QPolygonF hex;
                for (int i = 0; i < 6; ++i) {
                    double a = -kPi * 0.5 + i * (2.0 * kPi / 6.0);
                    hex << QPointF(14.0 + 9.2 * std::cos(a), 14.0 + 9.2 * std::sin(a));
                }
                p.setBrush(QColor(0x38, 0xBD, 0xF8, 175));
                p.setPen(QPen(QColor(0x02, 0x84, 0xC7), 1.9));
                p.drawPolygon(hex);
                break;
            }
            case ToolIconId::ArrowCurved2e: {
                QPainterPath path;
                path.moveTo(5.0, 21.0);
                path.cubicTo(6.5, 6.5, 19.5, 6.5, 22.0, 18.0);
                p.drawPath(path);
                QPolygonF head;
                head << QPointF(22.6, 20.8) << QPointF(18.0, 16.5) << QPointF(21.4, 17.5) << QPointF(24.6, 15.0);
                p.setPen(Qt::NoPen);
                p.setBrush(accent);
                p.drawPolygon(head);
                break;
            }
            case ToolIconId::ArrowFishhookLeft:
            case ToolIconId::ArrowFishhookRight: {
                QPainterPath path;
                path.moveTo(5.0, 21.5);
                path.cubicTo(6.5, 7.0, 19.0, 7.0, 22.0, 19.5);
                p.setPen(QPen(QColor(0x0F, 0x17, 0x2A), 2.0, Qt::SolidLine, Qt::RoundCap));
                p.drawPath(path);
                QPolygonF barb;
                if (id == ToolIconId::ArrowFishhookLeft) {
                    barb << QPointF(22.5, 21.5) << QPointF(25.8, 14.2) << QPointF(21.2, 16.8);
                } else {
                    barb << QPointF(22.5, 21.5) << QPointF(16.8, 16.2) << QPointF(21.2, 16.8);
                }
                p.setPen(Qt::NoPen);
                p.setBrush(QColor(0x02, 0x84, 0xC7));
                p.drawPolygon(barb);
                break;
            }
            case ToolIconId::ArrowStraight: {
                p.drawLine(QPointF(4.5, 14.0), QPointF(21.0, 14.0));
                QPolygonF head;
                head << QPointF(24.0, 14.0) << QPointF(18.0, 10.6) << QPointF(19.5, 14.0) << QPointF(18.0, 17.4);
                p.setPen(Qt::NoPen);
                p.setBrush(accent);
                p.drawPolygon(head);
                break;
            }
            case ToolIconId::ArrowRetrosyn: {
                p.drawLine(QPointF(4.5, 11.8), QPointF(19.5, 11.8));
                p.drawLine(QPointF(4.5, 16.2), QPointF(19.5, 16.2));
                p.drawLine(QPointF(17.0, 8.5), QPointF(23.5, 14.0));
                p.drawLine(QPointF(17.0, 19.5), QPointF(23.5, 14.0));
                break;
            }
            case ToolIconId::ArrowEquilibrium: {
                p.drawLine(QPointF(4.5, 11.5), QPointF(23.0, 11.5));
                p.drawLine(QPointF(23.0, 11.5), QPointF(18.2, 8.2));
                p.drawLine(QPointF(5.0, 16.5), QPointF(23.5, 16.5));
                p.drawLine(QPointF(5.0, 16.5), QPointF(9.8, 19.8));
                break;
            }
            case ToolIconId::ArrowResonance: {
                p.drawLine(QPointF(7.0, 14.0), QPointF(21.0, 14.0));
                QPolygonF h1, h2;
                h1 << QPointF(24.0, 14.0) << QPointF(19.0, 11.0) << QPointF(19.0, 17.0);
                h2 << QPointF(4.0, 14.0) << QPointF(9.0, 11.0) << QPointF(9.0, 17.0);
                p.setPen(Qt::NoPen);
                p.setBrush(accent);
                p.drawPolygon(h1);
                p.drawPolygon(h2);
                break;
            }
            case ToolIconId::CurveSmooth: {
                QPainterPath path;
                path.moveTo(4.5, 20.5);
                path.cubicTo(9.0, 5.0, 19.0, 23.0, 23.5, 7.5);
                p.drawPath(path);
                break;
            }
            case ToolIconId::BracketTS:
            case ToolIconId::BracketPolymer:
            case ToolIconId::BracketPlainSquare: {
                double rx = (id == ToolIconId::BracketPlainSquare) ? 21.5 : 19.5;
                double lx = (id == ToolIconId::BracketPlainSquare) ? 6.5 : 5.5;
                p.drawLine(QPointF(lx + 3.0, 6.5), QPointF(lx, 6.5));
                p.drawLine(QPointF(lx, 6.5), QPointF(lx, 21.5));
                p.drawLine(QPointF(lx, 21.5), QPointF(lx + 3.0, 21.5));
                p.drawLine(QPointF(rx - 3.0, 6.5), QPointF(rx, 6.5));
                p.drawLine(QPointF(rx, 6.5), QPointF(rx, 21.5));
                p.drawLine(QPointF(rx, 21.5), QPointF(rx - 3.0, 21.5));
                if (id == ToolIconId::BracketTS) {
                    p.setPen(QPen(QColor(0x25, 0x63, 0xEB), 1.6));
                    p.drawLine(QPointF(23.5, 5.0), QPointF(23.5, 13.0));
                    p.drawLine(QPointF(21.5, 7.2), QPointF(25.5, 7.2));
                    p.drawLine(QPointF(21.5, 10.6), QPointF(25.5, 10.6));
                } else if (id == ToolIconId::BracketPolymer) {
                    p.setPen(QPen(QColor(0x25, 0x63, 0xEB), 1.6));
                    QFont fn("Arial", 8, QFont::Bold);
                    p.setFont(fn);
                    p.drawText(QPointF(21.2, 23.2), "n");
                }
                break;
            }
            case ToolIconId::BracketCurly: {
                QPainterPath bPath;
                // Left curly brace {
                bPath.moveTo(10.2, 6.0);
                bPath.quadTo(7.8, 6.0, 7.8, 8.4);
                bPath.lineTo(7.8, 11.6);
                bPath.quadTo(7.8, 14.0, 5.2, 14.0);
                bPath.quadTo(7.8, 14.0, 7.8, 16.4);
                bPath.lineTo(7.8, 19.6);
                bPath.quadTo(7.8, 22.0, 10.2, 22.0);
                // Right curly brace }
                bPath.moveTo(17.8, 6.0);
                bPath.quadTo(20.2, 6.0, 20.2, 8.4);
                bPath.lineTo(20.2, 11.6);
                bPath.quadTo(20.2, 14.0, 22.8, 14.0);
                bPath.quadTo(20.2, 14.0, 20.2, 16.4);
                bPath.lineTo(20.2, 19.6);
                bPath.quadTo(20.2, 22.0, 17.8, 22.0);
                p.drawPath(bPath);
                break;
            }
            case ToolIconId::BracketRound: {
                QPainterPath rPath;
                rPath.moveTo(10.0, 6.2);
                rPath.quadTo(5.0, 14.0, 10.0, 21.8);
                rPath.moveTo(18.0, 6.2);
                rPath.quadTo(23.0, 14.0, 18.0, 21.8);
                p.drawPath(rPath);
                break;
            }
            case ToolIconId::BoxDashed: {
                p.setPen(QPen(accent, 1.8, Qt::DashLine, Qt::RoundCap, Qt::RoundJoin));
                p.drawRoundedRect(QRectF(5.0, 6.5, 18.0, 15.0), 3.0, 3.0);
                break;
            }
            case ToolIconId::BoxSolid: {
                p.drawRoundedRect(QRectF(5.0, 6.5, 18.0, 15.0), 3.0, 3.0);
                break;
            }
            case ToolIconId::SymPlusCircle: {
                p.drawEllipse(QPointF(14.0, 14.0), 8.2, 8.2);
                p.drawLine(QPointF(10.0, 14.0), QPointF(18.0, 14.0));
                p.drawLine(QPointF(14.0, 10.0), QPointF(14.0, 18.0));
                break;
            }
            case ToolIconId::SymMinusCircle: {
                p.drawEllipse(QPointF(14.0, 14.0), 8.2, 8.2);
                p.drawLine(QPointF(10.0, 14.0), QPointF(18.0, 14.0));
                break;
            }
            case ToolIconId::SymRadicalDot: {
                p.setPen(Qt::NoPen);
                p.setBrush(accent);
                p.drawEllipse(QPointF(14.0, 14.0), 3.6, 3.6);
                break;
            }
            case ToolIconId::SymLonePair: {
                p.setPen(Qt::NoPen);
                p.setBrush(accent);
                p.drawEllipse(QPointF(9.5, 14.0), 2.9, 2.9);
                p.drawEllipse(QPointF(18.5, 14.0), 2.9, 2.9);
                break;
            }
            case ToolIconId::SymDoubleDagger: {
                p.drawLine(QPointF(14.0, 5.0), QPointF(14.0, 23.0));
                p.drawLine(QPointF(9.2, 9.5), QPointF(18.8, 9.5));
                p.drawLine(QPointF(9.2, 18.0), QPointF(18.8, 18.0));
                break;
            }
            case ToolIconId::OrbitalPLobe: {
                p.setPen(QPen(accent, 1.4));
                p.setBrush(QColor(0x3B, 0x82, 0xF6, 190));
                p.drawEllipse(QRectF(9.5, 3.5, 9.0, 10.5));
                p.setBrush(Qt::white);
                p.drawEllipse(QRectF(9.5, 14.0, 9.0, 10.5));
                break;
            }
            case ToolIconId::OrbitalSp3: {
                p.setPen(QPen(accent, 1.4));
                p.setBrush(QColor(0x3B, 0x82, 0xF6, 190));
                p.drawEllipse(QRectF(8.5, 3.5, 11.0, 13.5));
                p.setBrush(Qt::white);
                p.drawEllipse(QRectF(11.2, 17.0, 5.6, 5.8));
                break;
            }
            case ToolIconId::OrbitalDClover: {
                p.setPen(QPen(accent, 1.3));
                p.setBrush(QColor(0x3B, 0x82, 0xF6, 190));
                p.drawEllipse(QRectF(4.5, 4.5, 8.8, 8.8));
                p.drawEllipse(QRectF(14.7, 14.7, 8.8, 8.8));
                p.setBrush(Qt::white);
                p.drawEllipse(QRectF(14.7, 4.5, 8.8, 8.8));
                p.drawEllipse(QRectF(4.5, 14.7, 8.8, 8.8));
                break;
            }
            case ToolIconId::OrbitalSSphere: {
                p.setPen(QPen(accent, 1.5));
                p.setBrush(QColor(0x3B, 0x82, 0xF6, 165));
                p.drawEllipse(QPointF(14.0, 14.0), 8.2, 8.2);
                break;
            }
            case ToolIconId::TlcPlate: {
                p.setPen(QPen(accent, 1.5));
                p.setBrush(Qt::white);
                p.drawRoundedRect(QRectF(6.0, 3.5, 16.0, 21.0), 1.5, 1.5);
                p.setPen(QPen(QColor(0x64, 0x74, 0x8B), 1.1, Qt::DashLine));
                p.drawLine(QPointF(7.0, 20.5), QPointF(21.0, 20.5));
                p.drawLine(QPointF(7.0, 7.0), QPointF(21.0, 7.0));
                p.setPen(Qt::NoPen);
                p.setBrush(QColor(0x02, 0x84, 0xC7));
                p.drawEllipse(QPointF(11.0, 15.5), 2.1, 2.1);
                p.setBrush(QColor(0x05, 0x96, 0x69));
                p.drawEllipse(QPointF(17.0, 10.5), 2.1, 2.1);
                break;
            }
            case ToolIconId::MassFrag: {
                p.setPen(QPen(accent, 1.8));
                p.drawLine(QPointF(4.5, 14.0), QPointF(23.5, 14.0));
                p.setPen(QPen(QColor(0xDC, 0x26, 0x26), 1.7, Qt::DashLine));
                p.drawLine(QPointF(14.0, 5.5), QPointF(14.0, 22.5));
                p.drawLine(QPointF(14.0, 5.5), QPointF(9.5, 5.5));
                p.drawLine(QPointF(14.0, 22.5), QPointF(18.5, 22.5));
                break;
            }
            case ToolIconId::Perspective3D: {
                p.setPen(QPen(QColor(0x02, 0x84, 0xC7), 1.6));
                p.drawEllipse(QPointF(14.0, 14.0), 9.5, 4.4);
                p.drawEllipse(QPointF(14.0, 14.0), 4.4, 9.5);
                p.setPen(QPen(accent, 1.5));
                p.drawEllipse(QPointF(14.0, 14.0), 9.5, 9.5);
                QPolygonF arr;
                arr << QPointF(21.2, 11.2) << QPointF(17.5, 9.8) << QPointF(18.8, 13.4);
                p.setPen(Qt::NoPen);
                p.setBrush(QColor(0x02, 0x84, 0xC7));
                p.drawPolygon(arr);
                break;
            }
            case ToolIconId::Workbench3D: {
                // Isometric 3D wireframe cube + central 3D molecule node & orbital lobe accent
                const QPointF top(14.0, 3.6);
                const QPointF rTop(23.0, 8.6);
                const QPointF rBot(23.0, 19.0);
                const QPointF bot(14.0, 24.2);
                const QPointF lBot(5.0, 19.0);
                const QPointF lTop(5.0, 8.6);
                const QPointF ctr(14.0, 13.8);
                QPolygonF hex;
                hex << top << rTop << rBot << bot << lBot << lTop;
                p.setPen(QPen(accent, 1.65, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                p.setBrush(Qt::NoBrush);
                p.drawPolygon(hex);
                QPen innerPen(accent, 1.25, Qt::SolidLine, Qt::RoundCap);
                p.setPen(innerPen);
                p.drawLine(ctr, top);
                p.drawLine(ctr, rBot);
                p.drawLine(ctr, lBot);
                // Bright atom spheres at center & vertices
                p.setPen(Qt::NoPen);
                p.setBrush(QColor(0x38, 0xBD, 0xF8));
                p.drawEllipse(top, 2.1, 2.1);
                p.drawEllipse(rBot, 2.1, 2.1);
                p.drawEllipse(lBot, 2.1, 2.1);
                p.setBrush(accent);
                p.drawEllipse(ctr, 2.8, 2.8);
                break;
            }
            case ToolIconId::RetrosynCut: {
                p.setPen(QPen(accent, 1.7));
                p.drawLine(QPointF(4.0, 10.5), QPointF(14.5, 10.5));
                p.setPen(QPen(QColor(0xDC, 0x26, 0x26), 1.6));
                p.drawLine(QPointF(8.0, 6.0), QPointF(11.0, 15.0));
                p.setPen(QPen(QColor(0x02, 0x84, 0xC7), 1.6));
                p.drawLine(QPointF(13.0, 18.0), QPointF(21.5, 18.0));
                p.drawLine(QPointF(13.0, 21.0), QPointF(21.5, 21.0));
                p.drawLine(QPointF(19.0, 15.5), QPointF(24.0, 19.5));
                p.drawLine(QPointF(19.0, 23.5), QPointF(24.0, 19.5));
                break;
            }
            case ToolIconId::StoichiometryTable: {
                // Crisp stoichiometry table icon: dashed marquee corner + Reactants|Products grid
                p.setPen(QPen(QColor(0x02, 0x84, 0xC7), 1.35));
                p.drawLine(QPointF(4.5, 5.2), QPointF(11.0, 5.2));
                p.setPen(QPen(QColor(0x05, 0x96, 0x69), 1.35));
                p.drawLine(QPointF(17.2, 5.2), QPointF(23.5, 5.2));
                p.setPen(QPen(accent, 1.45));
                p.setBrush(Qt::white);
                p.drawRect(QRectF(4.2, 7.6, 19.6, 15.6));
                // Vertical column dividers (Label | Reactant | Products)
                p.setPen(QPen(accent, 1.15));
                p.drawLine(QPointF(10.0, 7.6), QPointF(10.0, 23.2));
                p.drawLine(QPointF(16.6, 7.6), QPointF(16.6, 23.2));
                // Subtle text-row marks inside cells
                p.setPen(QPen(QColor(0x47, 0x55, 0x69), 1.1));
                p.drawLine(QPointF(5.8, 11.4), QPointF(8.6, 11.4));
                p.drawLine(QPointF(11.5, 11.4), QPointF(15.0, 11.4));
                p.drawLine(QPointF(18.2, 11.4), QPointF(22.0, 11.4));
                p.setPen(QPen(QColor(0x94, 0xA3, 0xB8), 1.0));
                p.drawLine(QPointF(5.8, 15.4), QPointF(8.6, 15.4));
                p.drawLine(QPointF(11.5, 15.4), QPointF(15.0, 15.4));
                p.drawLine(QPointF(18.2, 15.4), QPointF(22.0, 15.4));
                p.drawLine(QPointF(5.8, 19.4), QPointF(8.6, 19.4));
                p.drawLine(QPointF(11.5, 19.4), QPointF(15.0, 19.4));
                p.drawLine(QPointF(18.2, 19.4), QPointF(22.0, 19.4));
                break;
            }
        }
        return QIcon(pm);
    }

    // Palette 1 (Image 1): 24 Bond Forms (`6x4` Grid)
    static QIcon makeBondPaletteIcon(BondOrder ord, BondStereo st, QColor accent = QColor(0x11, 0x18, 0x27)) {
        QPixmap pm(56, 56);
        pm.setDevicePixelRatio(2.0);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing, true);
        QPen basePen(accent, 1.85, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        p.setPen(basePen);
        p.setBrush(Qt::NoBrush);

        const QPointF p0(5.5, 22.5), p1(22.5, 5.5);
        const QPointF dir = (p1 - p0) / std::hypot(p1.x() - p0.x(), p1.y() - p0.y());
        const QPointF nrm(-dir.y(), dir.x());

        if (ord == BondOrder::Zero && st == BondStereo::Plain) {
            p.setPen(Qt::NoPen);
            p.setBrush(accent);
            for (int i = 0; i < 4; ++i) {
                double t = (i + 0.5) / 4.0;
                p.drawEllipse(p0 * (1.0 - t) + p1 * t, 1.35, 1.35);
            }
        } else if (st == BondStereo::TwoElectronDots) {
            p.setPen(Qt::NoPen);
            p.setBrush(accent);
            p.drawEllipse(p0 * 0.68 + p1 * 0.32, 2.0, 2.0);
            p.drawEllipse(p0 * 0.32 + p1 * 0.68, 2.0, 2.0);
        } else if (st == BondStereo::Dashed) {
            QPen dp(accent, 1.85, Qt::CustomDashLine, Qt::RoundCap);
            dp.setDashPattern({2.2, 2.2});
            p.setPen(dp);
            p.drawLine(p0, p1);
        } else if (st == BondStereo::ZigZag || st == BondStereo::ZigZagWedge) {
            bool wedge = (st == BondStereo::ZigZagWedge);
            QPainterPath path;
            path.moveTo(p0);
            int segs = 7;
            for (int i = 1; i <= segs; ++i) {
                double t = double(i) / double(segs);
                double amp = (i == segs) ? 0.0 : ((wedge ? (0.6 + 3.0 * t) : 2.3) * ((i & 1) ? 1.0 : -1.0));
                path.lineTo(p0 * (1.0 - t) + p1 * t + nrm * amp);
            }
            p.drawPath(path);
        } else if (st == BondStereo::Wavy || st == BondStereo::WavyWedge) {
            bool wedge = (st == BondStereo::WavyWedge);
            QPainterPath path;
            path.moveTo(p0);
            int halfWaves = 5;
            for (int i = 0; i < halfWaves; ++i) {
                double tMid = (i + 0.5) / double(halfWaves);
                double tEnd = (i + 1.0) / double(halfWaves);
                double amp = (wedge ? (0.8 + 3.4 * tMid) : 2.8) * ((i & 1) ? -1.0 : 1.0);
                path.quadTo(p0 * (1.0 - tMid) + p1 * tMid + nrm * amp, p0 * (1.0 - tEnd) + p1 * tEnd);
            }
            p.drawPath(path);
        } else if (st == BondStereo::HashedParallel || st == BondStereo::HashedWedge) {
            bool taper = (st == BondStereo::HashedWedge);
            for (int i = 0; i <= 5; ++i) {
                double t = double(i) / 5.0;
                QPointF c = p0 * (1.0 - t) + p1 * t;
                double hw = taper ? (0.4 + 2.8 * t) : 2.5;
                p.drawLine(c - nrm * hw, c + nrm * hw);
            }
        } else if (st == BondStereo::Bold) {
            p.setPen(QPen(accent, 4.4, Qt::SolidLine, Qt::FlatCap));
            p.drawLine(p0, p1);
        } else if (st == BondStereo::BoldHollow) {
            QPolygonF box;
            double hw = 2.1;
            box << (p0 + nrm * hw) << (p1 + nrm * hw) << (p1 - nrm * hw) << (p0 - nrm * hw);
            p.setPen(QPen(accent, 1.45));
            p.setBrush(Qt::white);
            p.drawPolygon(box);
        } else if (st == BondStereo::PartialDouble) {
            p.drawLine(p0 + nrm * 1.7, p1 + nrm * 1.7);
            QPen dp(accent, 1.75, Qt::CustomDashLine, Qt::RoundCap);
            dp.setDashPattern({2.0, 2.0});
            p.setPen(dp);
            p.drawLine(p0 - nrm * 1.7, p1 - nrm * 1.7);
        } else if (st == BondStereo::SolidWedge || st == BondStereo::HollowWedge) {
            QPolygonF tri;
            tri << p0 << (p1 + nrm * 2.9) << (p1 - nrm * 2.9);
            if (st == BondStereo::SolidWedge) {
                p.setPen(Qt::NoPen);
                p.setBrush(accent);
            } else {
                p.setPen(QPen(accent, 1.45));
                p.setBrush(Qt::white);
            }
            p.drawPolygon(tri);
        } else if (st == BondStereo::DoubleResonance) {
            QPen dp(accent, 1.75, Qt::CustomDashLine, Qt::RoundCap);
            dp.setDashPattern({2.0, 2.0});
            p.setPen(dp);
            p.drawLine(p0 + nrm * 1.75, p1 + nrm * 1.75);
            p.drawLine(p0 - nrm * 1.75, p1 - nrm * 1.75);
        } else if (st == BondStereo::BoldAndThinDouble) {
            p.setPen(QPen(accent, 1.5, Qt::SolidLine, Qt::FlatCap));
            p.drawLine(p0 + nrm * 2.1, p1 + nrm * 2.1);
            p.setPen(QPen(accent, 3.2, Qt::SolidLine, Qt::FlatCap));
            p.drawLine(p0 - nrm * 1.5, p1 - nrm * 1.5);
        } else if (st == BondStereo::CrossedDouble) {
            p.drawLine(p0 + nrm * 2.3, p1 - nrm * 2.3);
            p.drawLine(p0 - nrm * 2.3, p1 + nrm * 2.3);
        } else if (st == BondStereo::Dative) {
            p.drawLine(p0, p1 - dir * 3.0);
            QPolygonF head;
            head << p1 << (p1 - dir * 6.0 + nrm * 2.8) << (p1 - dir * 4.7) << (p1 - dir * 6.0 - nrm * 2.8);
            p.setPen(Qt::NoPen);
            p.setBrush(accent);
            p.drawPolygon(head);
        } else {
            int nLines = 1;
            if (ord == BondOrder::Double) nLines = 2;
            else if (ord == BondOrder::Triple) nLines = 3;
            else if (ord == BondOrder::Quadruple) nLines = 4;
            else if (ord == BondOrder::Quintuple) nLines = 5;
            else if (ord == BondOrder::Sextuple) nLines = 6;
            double step = (nLines <= 3) ? 2.7 : (11.5 / double(nLines - 1));
            p.setPen(QPen(accent, (nLines >= 5) ? 1.35 : 1.75, Qt::SolidLine, Qt::RoundCap));
            for (int i = 0; i < nLines; ++i) {
                double off = (double(i) - 0.5 * double(nLines - 1)) * step;
                p.drawLine(p0 + nrm * off, p1 + nrm * off);
            }
        }
        return QIcon(pm);
    }

    // Palette 2 (Image 2): 14 Charge, Dipole, Radical, Lone-Pair & Auto-Counter Icons (`7x2` Grid)
    static QIcon makeSymbolOrCounterIcon(ChemSymbolKind sym, int counterCode = 0, QColor accent = QColor(0x11, 0x18, 0x27)) {
        QPixmap pm(56, 56);
        pm.setDevicePixelRatio(2.0);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(QPen(accent, 1.75, Qt::SolidLine, Qt::RoundCap));
        p.setBrush(Qt::NoBrush);

        if (counterCode > 0) {
            QString txt = (counterCode == 1) ? "1,2" : ((counterCode == 2) ? "I,II" : ((counterCode == 3) ? "a,b" : "α,β"));
#if defined(__APPLE__)
            QFont f(counterCode == 2 ? "Times New Roman" : "Helvetica Neue");
#elif defined(_WIN32)
            QFont f(counterCode == 2 ? "Times New Roman" : "Segoe UI");
#else
            QFont f(counterCode == 2 ? "DejaVu Serif" : "DejaVu Sans");
#endif
            f.setPointSizeF(10.5);
            f.setWeight(QFont::Medium);
            p.setFont(f);
            p.drawText(QRectF(1, 2, 26, 24), Qt::AlignCenter, txt);
            return QIcon(pm);
        }

        switch (sym) {
            case ChemSymbolKind::PlusCircle:
            case ChemSymbolKind::MinusCircle:
                p.drawEllipse(QPointF(14.0, 14.0), 8.2, 8.2);
                p.drawLine(QPointF(10.0, 14.0), QPointF(18.0, 14.0));
                if (sym == ChemSymbolKind::PlusCircle) p.drawLine(QPointF(14.0, 10.0), QPointF(14.0, 18.0));
                break;
            case ChemSymbolKind::PartialPlus:
            case ChemSymbolKind::PartialMinus: {
#if defined(__APPLE__)
                QFont f("Helvetica Neue");
#elif defined(_WIN32)
                QFont f("Segoe UI");
#else
                QFont f("DejaVu Sans");
#endif
                f.setPointSizeF(11.2);
                f.setWeight(QFont::Medium);
                p.setFont(f);
                p.drawText(QRectF(1, 2, 26, 24), Qt::AlignCenter, (sym == ChemSymbolKind::PartialPlus) ? "δ+" : "δ−");
                break;
            }
            case ChemSymbolKind::LonePairDots:
                p.setPen(Qt::NoPen); p.setBrush(accent);
                p.drawEllipse(QPointF(9.6, 14.0), 2.5, 2.5);
                p.drawEllipse(QPointF(18.4, 14.0), 2.5, 2.5);
                break;
            case ChemSymbolKind::RadicalDot:
                p.setPen(Qt::NoPen); p.setBrush(accent);
                p.drawEllipse(QPointF(14.0, 14.0), 2.6, 2.6);
                break;
            case ChemSymbolKind::RadicalCation:
            case ChemSymbolKind::RadicalAnion:
                p.setPen(Qt::NoPen); p.setBrush(accent);
                p.drawEllipse(QPointF(8.2, 14.0), 2.4, 2.4);
                p.setPen(QPen(accent, 1.7, Qt::SolidLine, Qt::RoundCap));
                p.drawLine(QPointF(14.5, 14.0), QPointF(21.5, 14.0));
                if (sym == ChemSymbolKind::RadicalCation) p.drawLine(QPointF(18.0, 10.5), QPointF(18.0, 17.5));
                break;
            case ChemSymbolKind::LonePairBar:
                p.setPen(QPen(accent, 3.8, Qt::SolidLine, Qt::FlatCap));
                p.drawLine(QPointF(6.0, 14.0), QPointF(22.0, 14.0));
                break;
            case ChemSymbolKind::Asterisk: {
                QFont f("DejaVu Sans", 15.0, QFont::Bold);
                p.setFont(f);
                p.drawText(QRectF(2, 3, 24, 24), Qt::AlignCenter, "*");
                break;
            }
            default: {
                p.drawLine(QPointF(14.0, 5.0), QPointF(14.0, 23.0));
                p.drawLine(QPointF(9.5, 9.5), QPointF(18.5, 9.5));
                p.drawLine(QPointF(9.5, 18.0), QPointF(18.5, 18.0));
                break;
            }
        }
        return QIcon(pm);
    }

    // Palette 3 (Image 3): 34 Atomic / Hybrid / Bonding Orbital Icons with Real 3D Radial-Gradient Shading!
    static QIcon makeOrbitalPaletteIcon(OrbitalKind kind, bool shaded, uint8_t phaseMask, QColor accent = QColor(0x11, 0x18, 0x27)) {
        QPixmap pm(56, 56);
        pm.setDevicePixelRatio(2.0);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing, true);

        auto lobeBrush = [&](QPointF center, double rx, double ry, int bitIdx) -> QBrush {
            bool active = ((phaseMask >> bitIdx) & 1u) != 0u;
            if (!active) return QBrush(Qt::white);
            if (!shaded) return QBrush(accent);
            double rad = std::max(rx, ry) * 1.25;
            QPointF focal(center.x() - rx * 0.35, center.y() - ry * 0.35);
            QRadialGradient grad(center, rad, focal);
            grad.setColorAt(0.0, Qt::white);
            grad.setColorAt(0.50, QColor(0xCB, 0xD5, 0xE1));
            grad.setColorAt(0.88, QColor(0x33, 0x41, 0x55));
            grad.setColorAt(1.0, accent);
            return QBrush(grad);
        };

        auto drawTeardrop = [&](QPointF node, double dirDeg, double len, double halfW, int bitIdx) {
            p.save();
            p.translate(node);
            p.rotate(dirDeg);
            QPainterPath td;
            td.moveTo(0.0, 0.0);
            td.cubicTo(len * 0.36, -halfW * 1.18, len * 0.96, -halfW * 1.04, len, 0.0);
            td.cubicTo(len * 0.96, +halfW * 1.04, len * 0.36, +halfW * 1.18, 0.0, 0.0);
            td.closeSubpath();
            p.setPen(QPen(accent, 1.35));
            p.setBrush(lobeBrush(QPointF(len * 0.56, 0.0), len * 0.5, halfW, bitIdx));
            p.drawPath(td);
            p.restore();
        };

        switch (kind) {
            case OrbitalKind::SOrbitalSphere:
                p.setPen(QPen(accent, 1.45));
                p.setBrush(lobeBrush(QPointF(14.0, 14.0), 8.6, 8.6, 0));
                p.drawEllipse(QPointF(14.0, 14.0), 8.6, 8.6);
                break;
            case OrbitalKind::PLobeDumbbell:
                drawTeardrop(QPointF(14.0, 14.0), -90.0, 10.6, 4.1, 0);
                drawTeardrop(QPointF(14.0, 14.0), +90.0, 10.6, 4.1, 1);
                break;
            case OrbitalKind::DOrbitalClover:
                drawTeardrop(QPointF(14.0, 14.0), -45.0, 10.2, 3.6, 0);
                drawTeardrop(QPointF(14.0, 14.0), +45.0, 10.2, 3.6, 1);
                drawTeardrop(QPointF(14.0, 14.0), +135.0, 10.2, 3.6, 2);
                drawTeardrop(QPointF(14.0, 14.0), -135.0, 10.2, 3.6, 3);
                break;
            case OrbitalKind::DZ2Collar:
                drawTeardrop(QPointF(14.0, 14.0), -90.0, 10.6, 3.7, 0);
                drawTeardrop(QPointF(14.0, 14.0), +90.0, 10.6, 3.7, 2);
                p.setPen(QPen(accent, 1.3));
                p.setBrush(lobeBrush(QPointF(14.0, 14.0), 6.2, 2.2, 1));
                p.drawEllipse(QPointF(14.0, 14.0), 6.2, 2.2);
                break;
            case OrbitalKind::FRosette6:
                for (int i = 0; i < 6; ++i) {
                    drawTeardrop(QPointF(14.0, 14.0), -90.0 + i * 60.0, 9.8, 2.9, i);
                }
                break;
            case OrbitalKind::FZ3DoubleCollar:
                drawTeardrop(QPointF(14.0, 14.0), -90.0, 10.8, 3.6, 0);
                drawTeardrop(QPointF(14.0, 14.0), +90.0, 10.8, 3.6, 3);
                p.setPen(QPen(accent, 1.25));
                p.setBrush(lobeBrush(QPointF(14.0, 12.1), 5.8, 1.7, 1));
                p.drawEllipse(QPointF(14.0, 12.1), 5.8, 1.7);
                p.setBrush(lobeBrush(QPointF(14.0, 15.9), 5.8, 1.7, 2));
                p.drawEllipse(QPointF(14.0, 15.9), 5.8, 1.7);
                break;
            case OrbitalKind::HybridSp3Lobe:
                drawTeardrop(QPointF(14.0, 16.5), -90.0, 12.5, 4.6, 0);
                drawTeardrop(QPointF(14.0, 16.5), +90.0, 6.2, 2.4, 1);
                break;
            case OrbitalKind::HybridSpSingle:
                drawTeardrop(QPointF(14.0, 21.0), -90.0, 14.0, 4.8, 0);
                break;
            case OrbitalKind::BondingOvalSingle:
                p.setPen(QPen(accent, 1.4));
                p.setBrush(lobeBrush(QPointF(14.0, 14.0), 9.6, 3.6, 0));
                p.drawEllipse(QPointF(14.0, 14.0), 9.6, 3.6);
                break;
            case OrbitalKind::BondingOvalDouble:
                p.setPen(QPen(accent, 1.35));
                p.setBrush(lobeBrush(QPointF(14.0, 9.6), 9.4, 3.1, 0));
                p.drawEllipse(QPointF(14.0, 9.6), 9.4, 3.1);
                p.setBrush(lobeBrush(QPointF(14.0, 18.4), 9.4, 3.1, 1));
                p.drawEllipse(QPointF(14.0, 18.4), 9.4, 3.1);
                break;
        }
        return QIcon(pm);
    }

    // Palette 4: 18 Arrow / Pusher / Atom-Mapping Icons (`3x6` Grid)
    // variant: 0=AtomMap, 1=Arc270CCW, 2=Arc180CCW, 3=Arc120CCW, 4=Arc90CCW, 5=Straight,
    //          6=Retrosyn, 7=HollowBlock, 8=Equilibrium, 9=Pusher1eCW, 10=Pusher2eCW, 11=BondFormingPusher,
    //          12=Arc270CW, 13=Arc180CW, 14=Arc120CW, 15=Arc90CW, 16=Pusher1eCCW, 17=Pusher2eCCW
    static QIcon makeArrowPaletteIcon(int variant, QColor accent = QColor(0x11, 0x18, 0x27)) {
        QPixmap pm(56, 56);
        pm.setDevicePixelRatio(2.0);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(QPen(accent, 1.7, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);

        auto drawSmallSq = [&](QPointF c) {
            p.save();
            p.setPen(QPen(accent, 1.2));
            p.setBrush(Qt::white);
            p.drawRect(QRectF(c.x() - 1.5, c.y() - 1.5, 3.0, 3.0));
            p.restore();
        };
        auto drawArrowHeadAt = [&](QPointF tip, QPointF dir) {
            double len = std::hypot(dir.x(), dir.y());
            if (len < 1e-4) return;
            dir /= len;
            QPointF n(-dir.y(), dir.x());
            QPolygonF h;
            h << tip << (tip - dir * 5.6 + n * 2.8) << (tip - dir * 4.3) << (tip - dir * 5.6 - n * 2.8);
            p.save();
            p.setPen(Qt::NoPen);
            p.setBrush(accent);
            p.drawPolygon(h);
            p.restore();
        };

        if (variant == 0) {
            p.setPen(QPen(accent, 1.3));
            p.drawRoundedRect(QRectF(3.5, 4.0, 8.5, 10.5), 1.5, 1.5);
            p.drawRoundedRect(QRectF(15.5, 4.0, 8.5, 10.5), 1.5, 1.5);
            QFont f("Arial");
            f.setPointSizeF(7.2);
            f.setBold(true);
            p.setFont(f);
            p.drawText(QRectF(3.5, 4.0, 8.5, 10.5), Qt::AlignCenter, "1");
            p.drawText(QRectF(15.5, 4.0, 8.5, 10.5), Qt::AlignCenter, "1");
            p.setPen(QPen(accent, 1.6));
            p.drawLine(QPointF(4.0, 19.5), QPointF(21.0, 19.5));
            drawArrowHeadAt(QPointF(24.0, 19.5), QPointF(1.0, 0.0));
        } else if ((variant >= 1 && variant <= 4) || (variant >= 12 && variant <= 15)) {
            const bool isCw = (variant >= 12);
            const int idx = isCw ? (variant - 12) : (variant - 1);
            const float sweeps[4] = {1.5f * kPi, kPi, (2.0f * kPi) / 3.0f, 0.5f * kPi};
            Vec2 a = (idx == 0) ? Vec2{6.8f, 14.8f}
                   : ((idx == 1) ? Vec2{6.8f, 17.6f} : Vec2{6.2f, 20.5f});
            Vec2 b = (idx == 0) ? Vec2{14.2f, 6.8f}
                   : ((idx == 1) ? Vec2{19.6f, 7.8f} : Vec2{21.2f, 8.2f});
            if (isCw) {
                a.x = 28.0f - a.x;
                b.x = 28.0f - b.x;
            }
            CircularArcGeom cg = computeChordCircularArc(a, b, sweeps[idx], /*flipSide=*/!isCw);
            if (cg.valid) {
                // Place arrowhead neck (`4.3 px` behind tip `b`) directly on the circle so shaft meets V-notch with 0 kink!
                float neckArcRad = std::min(std::abs(cg.signedSweepRad) * 0.42f, 4.3f / std::max(3.0f, cg.radius));
                float strokeSweep = cg.signedSweepRad - ((cg.signedSweepRad >= 0.0f) ? neckArcRad : -neckArcRad);
                float neckAng = cg.startAngleRad + strokeSweep;
                QPointF neckPt(cg.center.x + cg.radius * std::cos(neckAng),
                               cg.center.y + cg.radius * std::sin(neckAng));
                QPainterPath path;
                path.moveTo(a.x, a.y);
                for (int s = 1; s <= 24; ++s) {
                    float ang = cg.startAngleRad + strokeSweep * (float(s) / 24.0f);
                    path.lineTo(cg.center.x + cg.radius * std::cos(ang), cg.center.y + cg.radius * std::sin(ang));
                }
                p.drawPath(path);
                drawArrowHeadAt(QPointF(b.x, b.y), QPointF(b.x, b.y) - neckPt);
                drawSmallSq(QPointF(a.x, a.y));
            }
        } else if (variant == 5) {
            p.drawLine(QPointF(5.0, 14.0), QPointF(21.0, 14.0));
            drawArrowHeadAt(QPointF(24.2, 14.0), QPointF(1.0, 0.0));
            drawSmallSq(QPointF(5.0, 14.0));
        } else if (variant == 6) {
            p.drawLine(QPointF(4.0, 11.5), QPointF(19.5, 11.5));
            p.drawLine(QPointF(4.0, 16.5), QPointF(19.5, 16.5));
            p.drawLine(QPointF(16.8, 8.0), QPointF(23.8, 14.0));
            p.drawLine(QPointF(16.8, 20.0), QPointF(23.8, 14.0));
        } else if (variant == 7) {
            QPolygonF blk;
            blk << QPointF(4.0, 11.2) << QPointF(16.5, 11.2) << QPointF(16.5, 7.8)
                << QPointF(24.0, 14.0) << QPointF(16.5, 20.2) << QPointF(16.5, 16.8) << QPointF(4.0, 16.8);
            p.setPen(QPen(accent, 1.55));
            p.setBrush(Qt::white);
            p.drawPolygon(blk);
        } else if (variant == 8) {
            p.drawLine(QPointF(4.0, 11.6), QPointF(23.2, 11.6));
            p.drawLine(QPointF(23.2, 11.6), QPointF(18.2, 8.4));
            p.drawLine(QPointF(4.8, 16.4), QPointF(24.0, 16.4));
            p.drawLine(QPointF(4.8, 16.4), QPointF(9.8, 19.6));
        } else if (variant == 9 || variant == 10 || variant == 16 || variant == 17) {
            const bool isCcw = (variant == 16 || variant == 17);
            const bool isSingleE = (variant == 9 || variant == 16);
            auto mx = [&](double x) { return isCcw ? (28.0 - x) : x; };
            QPainterPath path;
            path.moveTo(mx(6.5), 19.5);
            path.cubicTo(mx(7.5), 4.5, mx(19.5), 4.5, mx(21.5), 18.5);
            p.drawPath(path);
            p.setPen(Qt::NoPen);
            p.setBrush(accent);
            if (isSingleE) {
                QPolygonF barb;
                barb << QPointF(mx(21.8), 20.8) << QPointF(mx(24.8), 14.5) << QPointF(mx(20.8), 16.5);
                p.drawPolygon(barb);
                p.drawEllipse(QPointF(mx(6.5), 23.0), 1.4, 1.4);
            } else {
                drawArrowHeadAt(QPointF(mx(22.0), 20.8), QPointF(isCcw ? -0.22 : 0.22, 0.97));
                p.drawEllipse(QPointF(mx(4.8), 23.0), 1.35, 1.35);
                p.drawEllipse(QPointF(mx(8.4), 23.0), 1.35, 1.35);
            }
        } else if (variant == 11) {
            QPainterPath pL, pR;
            pL.moveTo(5.0, 13.0);
            pL.cubicTo(5.5, 3.5, 11.5, 3.5, 12.2, 17.5);
            pR.moveTo(23.0, 13.0);
            pR.cubicTo(22.5, 3.5, 16.5, 3.5, 15.8, 17.5);
            p.drawPath(pL);
            p.drawPath(pR);
            p.setPen(QPen(accent, 2.2));
            p.drawLine(QPointF(4.5, 22.8), QPointF(23.5, 22.8));
            p.setPen(Qt::NoPen);
            p.setBrush(accent);
            QPolygonF b1, b2;
            b1 << QPointF(12.3, 19.5) << QPointF(9.4, 14.2) << QPointF(12.4, 15.8);
            b2 << QPointF(15.7, 19.5) << QPointF(18.6, 14.2) << QPointF(15.6, 15.8);
            p.drawPolygon(b1);
            p.drawPolygon(b2);
            p.drawEllipse(QPointF(5.0, 15.8), 1.3, 1.3);
            p.drawEllipse(QPointF(23.0, 15.8), 1.3, 1.3);
        }
        return QIcon(pm);
    }

    // Palette 5 (Image 5): 20 Graphic Lines, Fixed-Angle Arcs (`90°/120°/180°/270°`) & 4-Style Borders (`5x4` Grid)
    // kindCode: 0 = Straight Line (`param`: 0=Solid, 1=Dashed, 2=Wavy, 3=ZigZag), 1 = CircularArc (`param` = sweepRad), 2 = Box/Oval
    static QIcon makeShapeOrArcIcon(int kindCode, float param, BoxShapeKind bShape, BoxVisualStyle bVis, QColor accent = QColor(0x11, 0x18, 0x27)) {
        QPixmap pm(56, 56);
        pm.setDevicePixelRatio(2.0);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing, true);

        auto drawSmallSq = [&](QPointF c) {
            p.save();
            p.setPen(QPen(accent, 1.2));
            p.setBrush(Qt::white);
            p.drawRect(QRectF(c.x() - 1.5, c.y() - 1.5, 3.0, 3.0));
            p.restore();
        };

        if (kindCode == 0) {
            QPointF a(5.0, 14.0), b(23.0, 14.0);
            p.setPen(QPen(accent, 1.65, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            if (int(param) == 0) {
                p.drawLine(a, b);
            } else if (int(param) == 1) {
                QPen dp(accent, 1.65, Qt::CustomDashLine, Qt::RoundCap);
                dp.setDashPattern({1.8, 2.2});
                p.setPen(dp);
                p.drawLine(a, b);
            } else if (int(param) == 2) {
                QPainterPath w;
                w.moveTo(a);
                w.cubicTo(9.5, 7.0, 12.5, 21.0, 16.5, 14.0);
                w.quadTo(19.5, 9.0, 23.0, 14.0);
                p.drawPath(w);
            } else {
                QPainterPath z;
                z.moveTo(a);
                z.lineTo(9.5, 10.0);
                z.lineTo(14.5, 18.0);
                z.lineTo(19.5, 10.0);
                z.lineTo(b);
                p.drawPath(z);
            }
            drawSmallSq(a);
            drawSmallSq(b);
            return QIcon(pm);
        }

        if (kindCode == 1) {
            p.setPen(QPen(accent, 1.65, Qt::SolidLine, Qt::RoundCap));
            Vec2 a = (param > 4.0f) ? Vec2{6.8f, 14.8f}
                   : ((param > 2.8f) ? Vec2{6.8f, 17.6f} : Vec2{6.5f, 20.8f});
            Vec2 b = (param > 4.0f) ? Vec2{14.8f, 6.8f}
                   : ((param > 2.8f) ? Vec2{19.6f, 7.8f} : Vec2{21.0f, 7.6f});
            CircularArcGeom cg = computeChordCircularArc(a, b, param, /*flipSide=*/true);
            if (cg.valid) {
                QPainterPath path;
                path.moveTo(a.x, a.y);
                for (int s = 1; s <= 24; ++s) {
                    float ang = cg.startAngleRad + cg.signedSweepRad * (float(s) / 24.0f);
                    path.lineTo(cg.center.x + cg.radius * std::cos(ang), cg.center.y + cg.radius * std::sin(ang));
                }
                p.drawPath(path);
                drawSmallSq(QPointF(a.x, a.y));
                drawSmallSq(QPointF(b.x, b.y));
            }
            return QIcon(pm);
        }

        QRectF r(5.5, 7.5, 16.5, 12.5);
        auto paintShape = [&](QRectF rc) {
            if (bShape == BoxShapeKind::Oval) p.drawEllipse(rc);
            else if (bShape == BoxShapeKind::Rectangle) p.drawRect(rc);
            else p.drawRoundedRect(rc, 3.2, 3.2);
        };

        if (bVis == BoxVisualStyle::Shadowed) {
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(0x94, 0xA3, 0xB8, 175));
            paintShape(r.translated(2.6, 2.6));
        }

        if (bVis == BoxVisualStyle::Shaded) {
            QRadialGradient grad(r.center(), r.width() * 0.72, QPointF(r.left() + r.width() * 0.32, r.top() + r.height() * 0.30));
            grad.setColorAt(0.0, Qt::white);
            grad.setColorAt(0.55, QColor(0xCB, 0xD5, 0xE1));
            grad.setColorAt(1.0, QColor(0x33, 0x41, 0x55));
            p.setBrush(grad);
        } else {
            p.setBrush(Qt::white);
        }

        if (bVis == BoxVisualStyle::Dashed) {
            QPen dp(accent, 1.65, Qt::CustomDashLine, Qt::RoundCap);
            dp.setDashPattern({1.6, 2.2});
            p.setPen(dp);
        } else {
            p.setPen(QPen(accent, 1.6));
        }
        paintShape(r);
        drawSmallSq(QPointF(4.8, 7.2));
        drawSmallSq(QPointF(22.8, 20.5));
        return QIcon(pm);
    }

    static QIcon makeColorDotIcon(QColor fillCol, bool softRing = false) {
        QPixmap pm(28, 28);
        pm.setDevicePixelRatio(2.0);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing, true);
        if (softRing) {
            QColor ring = fillCol;
            ring.setAlpha(90);
            p.setPen(Qt::NoPen);
            p.setBrush(ring);
            p.drawEllipse(QPointF(7.0, 7.0), 6.2, 6.2);
        }
        p.setPen(QPen(QColor(15, 23, 42, 48), 1.0));
        p.setBrush(fillCol);
        p.drawEllipse(QPointF(7.0, 7.0), softRing ? 4.4 : 5.0, softRing ? 4.4 : 5.0);
        return QIcon(pm);
    }

    static QIcon makeCopyActionIcon(QColor stroke = QColor(0x33, 0x41, 0x55)) {
        QPixmap pm(28, 28);
        pm.setDevicePixelRatio(2.0);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(QPen(stroke, 1.35, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(QRectF(5.0, 4.5, 7.2, 8.2), 1.6, 1.6);
        p.setBrush(QColor(0xF8, 0xFA, 0xFC));
        p.drawRoundedRect(QRectF(2.2, 1.8, 7.2, 8.2), 1.6, 1.6);
        return QIcon(pm);
    }

    // Curved "history" arrow for the top-right Undo (left) / Redo (right) buttons
    static QIcon makeHistoryArrowIcon(bool redo, QColor stroke = QColor(0x33, 0x41, 0x55)) {
        auto paintOne = [&](QColor col) {
            QPixmap pm(32, 32);
            pm.setDevicePixelRatio(2.0);
            pm.fill(Qt::transparent);
            QPainter p(&pm);
            p.setRenderHint(QPainter::Antialiasing, true);
            if (redo) {
                p.translate(16.0, 0.0);
                p.scale(-1.0, 1.0);
            }
            p.setPen(QPen(col, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.setBrush(Qt::NoBrush);
            QPainterPath arc;
            arc.moveTo(3.6, 6.2);
            arc.lineTo(9.6, 6.2);
            arc.cubicTo(12.6, 6.2, 13.6, 8.3, 13.6, 9.8);
            arc.cubicTo(13.6, 11.6, 12.2, 13.2, 9.6, 13.2);
            arc.lineTo(6.6, 13.2);
            p.drawPath(arc);
            p.drawLine(QPointF(3.4, 6.2), QPointF(6.2, 3.4));
            p.drawLine(QPointF(3.4, 6.2), QPointF(6.2, 9.0));
            return pm;
        };
        QIcon ic;
        ic.addPixmap(paintOne(stroke), QIcon::Normal);
        ic.addPixmap(paintOne(QColor(0xCB, 0xD5, 0xE1)), QIcon::Disabled);
        return ic;
    }

    // Vector "X with small 2" glyph for subscript / superscript buttons (no reliance on Unicode ₂ / ² glyphs)
    static QIcon makeScriptToggleIcon(bool superscript, QColor ink = QColor(0x1E, 0x29, 0x3B)) {
        QPixmap pm(36, 32);
        pm.setDevicePixelRatio(2.0);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::TextAntialiasing, true);
        QFont fx(QStringLiteral("Arial"));
        fx.setPixelSize(11);
        fx.setBold(true);
        p.setFont(fx);
        p.setPen(ink);
        p.drawText(QRectF(1.0, 2.0, 10.0, 12.0), Qt::AlignCenter, QStringLiteral("X"));
        QFont fs(QStringLiteral("Arial"));
        fs.setPixelSize(7);
        fs.setBold(true);
        p.setFont(fs);
        p.setPen(QColor(0x02, 0x84, 0xC7));
        p.drawText(QRectF(10.2, superscript ? 0.5 : 7.5, 6.5, 8.0), Qt::AlignCenter, QStringLiteral("2"));
        return QIcon(pm);
    }

    static QIcon makeExportActionIcon(QColor stroke = QColor(0xFF, 0xFF, 0xFF)) {
        QPixmap pm(28, 28);
        pm.setDevicePixelRatio(2.0);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(QPen(stroke, 1.45, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        p.drawLine(QPointF(7.0, 9.2), QPointF(7.0, 2.2));
        p.drawLine(QPointF(4.3, 4.8), QPointF(7.0, 2.1));
        p.drawLine(QPointF(9.7, 4.8), QPointF(7.0, 2.1));
        QPainterPath tray;
        tray.moveTo(2.5, 8.5);
        tray.lineTo(2.5, 11.6);
        tray.quadTo(2.5, 12.4, 3.3, 12.4);
        tray.lineTo(10.7, 12.4);
        tray.quadTo(11.5, 12.4, 11.5, 11.6);
        tray.lineTo(11.5, 8.5);
        p.drawPath(tray);
        return QIcon(pm);
    }
};

class IconGridPopup : public QFrame {
public:
    explicit IconGridPopup(int columns = 3, QWidget* parent = nullptr)
        : QFrame(parent, Qt::Popup | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint),
          cols_(columns) {
        setStyleSheet(R"(
            QFrame {
                background-color: #FFFFFF;
                border: 1px solid #CBD5E1;
                border-radius: 9px;
            }
            QToolButton {
                background-color: #FFFFFF;
                border: 1px solid transparent;
                border-radius: 6px;
                padding: 2px;
            }
            QToolButton:hover {
                background-color: #EFF6FF;
                border: 1px solid #BFDBFE;
            }
        )");
        outerVBox_ = new QVBoxLayout(this);
        outerVBox_->setContentsMargins(6, 6, 6, 6);
        outerVBox_->setSpacing(5);
        grid_ = new QGridLayout();
        grid_->setContentsMargins(0, 0, 0, 0);
        grid_->setSpacing(3);
        outerVBox_->addLayout(grid_);
    }

    void setHeaderWidget(QWidget* header) {
        if (!header) return;
        header->setParent(this);
        outerVBox_->insertWidget(0, header);
    }

    void addTile(ToolIconId iconId, const QString& tip, std::function<void()> cb) {
        addCustomTile(VectorIconFactory::make(iconId), tip, std::move(cb));
    }

    void addCustomTile(const QIcon& icon, const QString& tip, std::function<void()> cb, int tileSize = 36) {
        int idx = count_++;
        addCustomTileAt(idx / cols_, idx % cols_, icon, tip, std::move(cb), tileSize);
    }

    void addCustomTileAt(int row, int col, const QIcon& icon, const QString& tip, std::function<void()> cb, int tileSize = 36) {
        auto* btn = new QToolButton(this);
        btn->setIcon(icon);
        btn->setIconSize(QSize(28, 28));
        btn->setFixedSize(tileSize, tileSize);
        btn->setToolTip(tip);
        grid_->addWidget(btn, row, col);
        connect(btn, &QToolButton::clicked, this, [this, cb]() {
            hide();
            if (cb) cb();
        });
    }

private:
    int cols_ = 3;
    int count_ = 0;
    QVBoxLayout* outerVBox_ = nullptr;
    QGridLayout* grid_ = nullptr;
};

class ExpandableToolButton : public QToolButton {
public:
    explicit ExpandableToolButton(QWidget* parent = nullptr) : QToolButton(parent) {
        setFixedSize(40, 30);
        setIconSize(QSize(23, 23));
        setCheckable(true);
    }

    void setGridPopup(IconGridPopup* popup) { popup_ = popup; }
    void showGridPopupNow() {
        if (!popup_) return;
        popup_->adjustSize();
        QPoint globalPos = mapToGlobal(QPoint(width() + 4, 0));
        popup_->move(globalPos);
        popup_->show();
        popup_->raise();
    }

protected:
    void mousePressEvent(QMouseEvent* e) override {
        if (popup_) {
            bool hitCornerArrow = (e->position().x() >= width() - 15 && e->position().y() >= height() - 15);
            if (e->button() == Qt::RightButton || hitCornerArrow || (e->button() == Qt::LeftButton && isChecked())) {
                if (!isChecked()) click();
                showGridPopupNow();
                e->accept();
                return;
            }
        }
        QToolButton::mousePressEvent(e);
    }

    void paintEvent(QPaintEvent* ev) override {
        QToolButton::paintEvent(ev);
        if (!popup_) return;
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        QPolygonF tri;
        double x1 = width() - 3.2, y1 = height() - 3.2;
        tri << QPointF(x1, y1) << QPointF(x1 - 5.2, y1) << QPointF(x1, y1 - 5.2);
        p.setPen(Qt::NoPen);
        p.setBrush(isChecked() ? QColor(0x25, 0x63, 0xEB) : QColor(0x94, 0xA3, 0xB8));
        p.drawPolygon(tri);
    }

private:
    IconGridPopup* popup_ = nullptr;
};

class CanvasRulerWidget : public QWidget {
public:
    explicit CanvasRulerWidget(Qt::Orientation orient, QWidget* parent = nullptr)
        : QWidget(parent), orient_(orient) {
        if (orient_ == Qt::Horizontal) setFixedHeight(20);
        else setFixedWidth(20);
    }

    void updateTransform(float originPt, float pixelsPerPt, float cursorPx) {
        originPt_ = originPt;
        pixelsPerPt_ = std::max(0.05f, pixelsPerPt);
        cursorPx_ = cursorPx;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.fillRect(rect(), QColor(0xF8, 0xFA, 0xFC));

        p.setPen(QColor(0xCB, 0xD5, 0xE1));
        if (orient_ == Qt::Horizontal) p.drawLine(0, height() - 1, width(), height() - 1);
        else p.drawLine(width() - 1, 0, width() - 1, height());

        constexpr float kPtPerCm = 28.3464567f;
        float pxPerCm = kPtPerCm * pixelsPerPt_;
        float majorCmStep = 1.0f;
        if (pxPerCm < 28.0f) majorCmStep = 5.0f;
        else if (pxPerCm < 55.0f) majorCmStep = 2.0f;

        float spanPx = float((orient_ == Qt::Horizontal) ? width() : height());
        float startCm = std::floor((originPt_ / kPtPerCm) / majorCmStep) * majorCmStep;
        float endCm = ((originPt_ + spanPx / pixelsPerPt_) / kPtPerCm) + majorCmStep;

        QFont tf("Arial", 7);
        p.setFont(tf);

        float minorStepCm = majorCmStep / 5.0f;
        for (float cm = startCm; cm <= endCm; cm += minorStepCm) {
            float docPt = cm * kPtPerCm;
            float px = (docPt - originPt_) * pixelsPerPt_;
            if (px < -2.0f || px > spanPx + 2.0f) continue;

            bool isMajor = std::abs(std::round(cm / majorCmStep) * majorCmStep - cm) < 1e-3f;
            p.setPen(QColor(isMajor ? 0x64748B : 0x94A3B8));
            if (orient_ == Qt::Horizontal) {
                int tickH = isMajor ? 8 : 4;
                p.drawLine(QPointF(px, height() - tickH), QPointF(px, height() - 1));
                if (isMajor) {
                    p.setPen(QColor(0x47, 0x55, 0x69));
                    p.drawText(QPointF(px + 2.5f, 9.5f), QString::number(int(std::round(cm))));
                }
            } else {
                int tickW = isMajor ? 8 : 4;
                p.drawLine(QPointF(width() - tickW, px), QPointF(width() - 1, px));
                if (isMajor) {
                    p.save();
                    p.translate(9.5f, px + 2.0f);
                    p.rotate(-90.0);
                    p.setPen(QColor(0x47, 0x55, 0x69));
                    p.drawText(QPointF(-10.0f, 0.0f), QString::number(int(std::round(cm))));
                    p.restore();
                }
            }
        }

        if (cursorPx_ >= 0.0f && cursorPx_ <= spanPx) {
            p.setPen(QPen(QColor(0x02, 0x84, 0xC7), 1.2));
            if (orient_ == Qt::Horizontal) p.drawLine(QPointF(cursorPx_, 0), QPointF(cursorPx_, height()));
            else p.drawLine(QPointF(0, cursorPx_), QPointF(width(), cursorPx_));
        }
    }

private:
    Qt::Orientation orient_;
    float originPt_ = 0.0f;
    float pixelsPerPt_ = 1.65f;
    float cursorPx_ = -1.0f;
};

// ============================================================================
// Wayland-Safe Same-Surface Canvas Backdrop + In-Place Rich Text & Atom Editor!
// Empirically verified across Qt 6.11 Wayland (Fcitx5 + IBus + native zwp_text_input_v3):
// Switching the QStackedWidget from QVulkanWindow's wl_subsurface to this crisp live-vector
// backdrop during active text entry eliminates Wayland subsurface occlusion AND ghost double-text,
// while keeping MainWindow's Top-Bar Font/Size/B/I/Sub/Sup/Color controls 100% interactive!
// ============================================================================
struct InlineRichEditResult {
    QString markupText;
    QString fontFamily;
    float fontSizePt = 0.0f;
    ColorRGBA color = ColorRGBA::fromHex(0x111111);
    bool fontChanged = false;
    bool sizeChanged = false;
    bool colorChanged = false;
    float wrapWidthPt = 0.0f;
    float boxHeightPt = 0.0f;
    bool layoutChanged = false;
};

class CanvasEditBackdropWidget : public QWidget {
public:
    using ScenePaintFn = std::function<void(QPainter&, const VectorSceneSkipFilter&)>;
    using UrlsDropFn = std::function<void(const QList<QUrl>&, QPointF)>;
    using ImageDropFn = std::function<void(const QByteArray&, const QImage&, QPointF)>;

    explicit CanvasEditBackdropWidget(ScenePaintFn paintFn,
                                      std::function<void(QPointF)> onOutsideClick,
                                      QWidget* parent = nullptr,
                                      UrlsDropFn onUrlsDrop = {},
                                      ImageDropFn onImageDrop = {})
        : QWidget(parent),
          paintFn_(std::move(paintFn)),
          onOutsideClick_(std::move(onOutsideClick)),
          onUrlsDrop_(std::move(onUrlsDrop)),
          onImageDrop_(std::move(onImageDrop)) {
        setAttribute(Qt::WA_OpaquePaintEvent, true);
        setFocusPolicy(Qt::NoFocus);
        setAcceptDrops(true);
    }

    void setSkipFilter(const VectorSceneSkipFilter& f) {
        skipFilter_ = f;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::TextAntialiasing, true);
        if (paintFn_) paintFn_(p, skipFilter_);
    }

    void mousePressEvent(QMouseEvent* ev) override {
        if (ev->button() == Qt::LeftButton && onOutsideClick_) {
            onOutsideClick_(ev->position());
            ev->accept();
            return;
        }
        QWidget::mousePressEvent(ev);
    }

    void dragEnterEvent(QDragEnterEvent* ev) override {
        if (acceptsDropMime(ev->mimeData())) {
            ev->setDropAction(Qt::CopyAction);
            ev->accept();
            return;
        }
        ev->ignore();
    }

    void dragMoveEvent(QDragMoveEvent* ev) override {
        if (acceptsDropMime(ev->mimeData())) {
            ev->setDropAction(Qt::CopyAction);
            ev->accept();
            return;
        }
        ev->ignore();
    }

    void dropEvent(QDropEvent* ev) override {
        const QMimeData* md = ev->mimeData();
        if (!acceptsDropMime(md)) { ev->ignore(); return; }
        const QPointF posPx = ev->position();
        if (md->hasUrls() && onUrlsDrop_) {
            QList<QUrl> locals;
            for (const QUrl& u : md->urls()) {
                if (u.isLocalFile()) locals.push_back(u);
            }
            if (!locals.isEmpty()) {
                ev->setDropAction(Qt::CopyAction);
                ev->accept();
                onUrlsDrop_(locals, posPx);
                return;
            }
        }
        if (onImageDrop_) {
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
                ev->setDropAction(Qt::CopyAction);
                ev->accept();
                onImageDrop_(raw, img, posPx);
                return;
            }
        }
        ev->ignore();
    }

private:
    static bool acceptsDropMime(const QMimeData* md) {
        if (!md) return false;
        if (md->hasImage() ||
            md->hasFormat(QStringLiteral("image/png")) || md->hasFormat(QStringLiteral("image/jpeg")) ||
            md->hasFormat(QStringLiteral("image/webp")) || md->hasFormat(QStringLiteral("image/bmp")) ||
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
                    ext == QLatin1String("svg")) {
                    return true;
                }
            }
        }
        return false;
    }

    ScenePaintFn paintFn_;
    std::function<void(QPointF)> onOutsideClick_;
    UrlsDropFn onUrlsDrop_;
    ImageDropFn onImageDrop_;
    VectorSceneSkipFilter skipFilter_{};
};

class InlineCanvasTextEditor : public QFrame {
public:
    explicit InlineCanvasTextEditor(QWidget* parent = nullptr)
        : QFrame(parent) {
        hide();
        setAttribute(Qt::WA_StyledBackground, true);
        setStyleSheet(R"(
            QFrame#inlineEditorFrame {
                background-color: rgba(255, 255, 255, 252);
                border: 1.5px solid #0284C7;
                border-radius: 6px;
            }
            QTextEdit {
                background: #FFFFFF;
                border: 1px dashed #BAE6FD;
                border-radius: 4px;
                color: #0F172A;
                padding: 2px 4px;
                selection-background-color: #BAE6FD;
            }
            QToolButton {
                background: #F8FAFC;
                border: 1px solid #CBD5E1;
                border-radius: 4px;
                padding: 1px 4px;
                font-size: 8.5pt;
            }
            QToolButton:hover { background: #E0F2FE; border-color: #38BDF8; }
        )");
        setObjectName("inlineEditorFrame");

        auto* lay = new QVBoxLayout(this);
        lay->setContentsMargins(4, 3, 4, 4);
        lay->setSpacing(3);

        // In-place formatting bar, two tidy rows right above the text box:
        //   row 1: B  I  X₂  X²  | font size |            ✓  ✕
        //   row 2: 颜色  ■ ■ ■ ■  自选…
        auto* bar = new QHBoxLayout();
        bar->setContentsMargins(0, 0, 0, 0);
        bar->setSpacing(3);
        auto* colorBar = new QHBoxLayout();
        colorBar->setContentsMargins(1, 0, 0, 0);
        colorBar->setSpacing(4);

        auto makeFmtBtn = [&](QHBoxLayout* row, const QString& txt, const QString& tip, auto slotFn) {
            auto* b = new QToolButton(this);
            b->setText(txt);
            b->setToolTip(tip);
            b->setFocusPolicy(Qt::NoFocus);
            b->setFixedHeight(22);
            b->setMinimumWidth(26);
            connect(b, &QToolButton::clicked, this, slotFn);
            row->addWidget(b);
            return b;
        };

        auto* bBold = makeFmtBtn(bar, "B", i18n::tr(language_, "加粗 (Ctrl+B)"), [this]() { toggleBoldFormat(); });
        bBold->setStyleSheet("font-weight:700;");
        auto* bIt = makeFmtBtn(bar, "I", i18n::tr(language_, "斜体 (Ctrl+I)"), [this]() { toggleItalicFormat(); });
        bIt->setStyleSheet("font-style:italic; font-family:serif; font-weight:600;");
        auto* bSub = makeFmtBtn(bar, QString(), i18n::tr(language_, "下标 (F9 / Ctrl+=)"), [this]() { toggleScriptFormat(false); });
        bSub->setIcon(VectorIconFactory::makeScriptToggleIcon(false));
        bSub->setIconSize(QSize(18, 16));
        bSub->setToolButtonStyle(Qt::ToolButtonIconOnly);
        bSub->setFixedWidth(30);
        auto* bSup = makeFmtBtn(bar, QString(), i18n::tr(language_, "上标 (F10 / Ctrl+Shift+=)"), [this]() { toggleScriptFormat(true); });
        bSup->setIcon(VectorIconFactory::makeScriptToggleIcon(true));
        bSup->setIconSize(QSize(18, 16));
        bSup->setToolButtonStyle(Qt::ToolButtonIconOnly);
        bSup->setFixedWidth(30);

        bar->addSpacing(4);
        sizeSpin_ = new QDoubleSpinBox(this);
        sizeSpin_->setRange(4.0, 48.0);
        sizeSpin_->setSingleStep(0.5);
        sizeSpin_->setDecimals(1);
        sizeSpin_->setSuffix(" pt");
        sizeSpin_->setFixedWidth(70);
        sizeSpin_->setFixedHeight(22);
        sizeSpin_->setFocusPolicy(Qt::ClickFocus);
        sizeSpin_->setToolTip(i18n::tr(language_, "字号 (pt)"));
        connect(sizeSpin_, &QDoubleSpinBox::valueChanged, this, [this](double v) {
            if (loadingState_) return;
            res_.fontSizePt = float(v);
            res_.sizeChanged = true;
            updatePreviewFontPx();
        });
        bar->addWidget(sizeSpin_);

        bar->addStretch(1);
        auto* btnOk = makeFmtBtn(bar, "✓", i18n::tr(language_, "确认 (Enter)"), [this]() { commitAndClose(); });
        btnOk->setStyleSheet("background:#0284C7; color:#FFFFFF; font-weight:700; border:none; border-radius:4px; padding:1px 6px;");
        makeFmtBtn(bar, "✕", i18n::tr(language_, "取消 (Esc)"), [this]() { cancelAndClose(); });
        lay->addLayout(bar);

        auto* colorLbl = new QLabel(i18n::tr(language_, "颜色"), this);
        colorLbl->setStyleSheet("color:#64748B; font-size:8pt; background:transparent;");
        colorBar->addWidget(colorLbl);
        const uint32_t quickCols[4] = {0x111111, 0x0369A1, 0xDC2626, 0x059669};
        const QString quickNames[4] = {i18n::tr(language_, "黑色"), i18n::tr(language_, "蓝色"), i18n::tr(language_, "红色"), i18n::tr(language_, "绿色")};
        for (int ci = 0; ci < 4; ++ci) {
            const uint32_t hx = quickCols[ci];
            auto* sw = new QPushButton(this);
            sw->setFixedSize(18, 18);
            sw->setFocusPolicy(Qt::NoFocus);
            sw->setToolTip(i18n::tr(language_, "文字颜色：%1").arg(quickNames[ci]));
            sw->setStyleSheet(QString("QPushButton { background-color:%1; border:1px solid #CBD5E1; border-radius:9px; padding:0; }"
                                      "QPushButton:hover { border:2px solid #38BDF8; }")
                .arg(QColor(hx).name()));
            connect(sw, &QPushButton::clicked, this, [this, hx]() {
                applyInkColor(ColorRGBA::fromHex(hx, 1.0f));
            });
            colorBar->addWidget(sw);
        }
        auto* bCustom = makeFmtBtn(colorBar, i18n::tr(language_, "自选…"), i18n::tr(language_, "自选文字颜色"), [this]() {
            QColor init = QColor::fromRgbF(res_.color.r, res_.color.g, res_.color.b);
            QColor chosen = QColorDialog::getColor(init, window(), i18n::tr(language_, "选择文字颜色"));
            if (chosen.isValid()) {
                applyInkColor({float(chosen.redF()), float(chosen.greenF()), float(chosen.blueF()), 1.0f});
            }
            edit_->setFocus();
        });
        bCustom->setFixedHeight(20);
        bCustom->setMinimumWidth(46);
        colorBar->addStretch(1);
        lay->addLayout(colorBar);

        edit_ = new QTextEdit(this);
        edit_->setAcceptRichText(true);
        edit_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        edit_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        edit_->setLineWrapMode(QTextEdit::NoWrap);
        edit_->document()->setDocumentMargin(2.0);
        edit_->installEventFilter(this);

        // Live resize grips on right edge, bottom edge, and bottom-right corner (multi-line caption mode)
        auto makeGrip = [&](Qt::CursorShape cursor, const QString& tip, int w, int h, const QString& css) {
            auto* g = new QWidget(this);
            g->setCursor(cursor);
            g->setToolTip(tip);
            g->setFocusPolicy(Qt::NoFocus);
            if (w > 0) g->setFixedWidth(w);
            if (h > 0) g->setFixedHeight(h);
            g->setStyleSheet(css);
            g->installEventFilter(this);
            return g;
        };
        rightGrip_ = makeGrip(Qt::SizeHorCursor,
            i18n::tr(language_, "拖拽右边界调整换行宽度"), 7, 0,
            "background: #E0F2FE; border: 1px solid #38BDF8; border-radius: 3px;");
        bottomGrip_ = makeGrip(Qt::SizeVerCursor,
            i18n::tr(language_, "拖拽下边界调整文本框高度"), 0, 7,
            "background: #E0F2FE; border: 1px solid #38BDF8; border-radius: 3px;");
        cornerGrip_ = makeGrip(Qt::SizeFDiagCursor,
            i18n::tr(language_, "拖拽右下角同时调整换行宽度与高度"), 9, 9,
            "background: #0284C7; border: 1px solid #FFFFFF; border-radius: 3px;");

        auto* editGrid = new QGridLayout();
        editGrid->setContentsMargins(0, 0, 0, 0);
        editGrid->setSpacing(2);
        editGrid->addWidget(edit_, 0, 0);
        editGrid->addWidget(rightGrip_, 0, 1);
        editGrid->addWidget(bottomGrip_, 1, 0);
        editGrid->addWidget(cornerGrip_, 1, 1);

        auto* editRow = new QHBoxLayout();
        editRow->setContentsMargins(0, 0, 0, 0);
        editRow->setSpacing(0);
        editRow->addLayout(editGrid);
        editRow->addStretch(1);
        lay->addLayout(editRow);

        connect(edit_, &QTextEdit::textChanged, this, [this]() {
            if (!loadingState_) autoResizeToContent();
        });
    }

    bool isEditing() const { return isVisible() && !committed_ && !cancelled_; }
    Vec2 docAnchorPt() const { return docAnchorPt_; }

    void openAtParentPos(QPoint parentPos,
                         Vec2 docAnchorPt,
                         const QString& fontFamily,
                         float fontSizePt,
                         float pixelsPerPt,
                         ColorRGBA initialColor,
                         const QString& initialMarkup,
                         const QString& placeholder,
                         bool singleLineAtomMode,
                         std::function<void(const InlineRichEditResult&)> onCommit,
                         std::function<void()> onCloseRestore,
                         float initialWrapWidthPt = 0.0f,
                         float initialBoxHeightPt = 0.0f) {
        if (isEditing()) commitAndClose();
        loadingState_ = true;
        cancelled_ = false;
        committed_ = false;
        hasActivePreedit_ = false;
        pendingOutsideClose_ = false;
        pendingHandoffCb_ = nullptr;
        activeGripMode_ = 0;
        singleLine_ = singleLineAtomMode;
        docAnchorPt_ = docAnchorPt;
        pixelsPerPt_ = std::max(0.5f, pixelsPerPt);
        wrapWidthPt_ = (!singleLine_ && initialWrapWidthPt > 0.5f) ? initialWrapWidthPt : 0.0f;
        boxHeightPt_ = (!singleLine_ && initialBoxHeightPt > 0.5f) ? initialBoxHeightPt : 0.0f;
        commitCb_ = std::move(onCommit);
        closeRestoreCb_ = std::move(onCloseRestore);

        res_ = InlineRichEditResult{};
        res_.fontFamily = fontFamily;
        res_.fontSizePt = fontSizePt;
        res_.color = initialColor;
        res_.wrapWidthPt = wrapWidthPt_;
        res_.boxHeightPt = boxHeightPt_;
        res_.layoutChanged = false;

        rightGrip_->setVisible(!singleLine_);
        bottomGrip_->setVisible(!singleLine_);
        cornerGrip_->setVisible(!singleLine_);

        sizeSpin_->setValue(fontSizePt);
        QFont f(fontFamily);
        f.setPixelSize(previewFontPx());
        edit_->setFont(f);
        edit_->setPlaceholderText(placeholder);
        updateTextEditPaletteColor(initialColor);
        applyWrapModeToEdit();

        loadFromChemMarkup(initialMarkup, f);
        if (singleLineAtomMode && !initialMarkup.isEmpty()) {
            edit_->selectAll();
        } else {
            QTextCursor c = edit_->textCursor();
            c.movePosition(QTextCursor::End);
            edit_->setTextCursor(c);
        }
        loadingState_ = false;
        autoResizeToContent();
        placeWidgetClamped(parentPos);
        show();
        raise();
        edit_->setFocus(Qt::MouseFocusReason);
    }

    void repositionFromDocAnchor(QPoint parentPos, float pixelsPerPt) {
        if (!isEditing()) return;
        float clampedPpp = std::max(0.5f, pixelsPerPt);
        if (std::abs(clampedPpp - pixelsPerPt_) > 0.02f) {
            pixelsPerPt_ = clampedPpp;
            updatePreviewFontPx();
        }
        placeWidgetClamped(parentPos);
    }

    void requestCloseFromOutsideClick(QPointF clickPx, std::function<void(QPointF)> afterCommitHandoff) {
        if (!isEditing()) return;
        if (hasActivePreedit_ && !pendingOutsideClose_) {
            // Keep Fcitx5/IBus candidate popup alive while preedit is active; auto-commit once candidate settles!
            pendingOutsideClose_ = true;
            pendingOutsideClickPx_ = clickPx;
            pendingHandoffCb_ = std::move(afterCommitHandoff);
            edit_->setFocus();
            return;
        }
        pendingOutsideClose_ = false;
        pendingHandoffCb_ = nullptr;
        commitAndClose();
        if (afterCommitHandoff) afterCommitHandoff(clickPx);
    }

    void commitAndClose() {
        if (!committed_ && !cancelled_) {
            committed_ = true;
            // Settle any pending IME preedit cleanly before serializing
            if (auto* im = QGuiApplication::inputMethod()) im->commit();
            res_.markupText = serializeToChemMarkup();
            hide();
            auto cb = commitCb_;
            auto rest = closeRestoreCb_;
            if (cb) cb(res_);
            if (rest) rest();
            return;
        }
        hide();
        if (closeRestoreCb_) closeRestoreCb_();
    }

    void cancelAndClose() {
        if (!cancelled_ && !committed_) {
            cancelled_ = true;
            if (auto* im = QGuiApplication::inputMethod()) im->reset();
            hide();
            if (closeRestoreCb_) closeRestoreCb_();
            return;
        }
        hide();
    }

    void applyFontFamily(const QString& family) {
        if (family.isEmpty()) return;
        res_.fontFamily = family;
        res_.fontChanged = true;
        QFont f = edit_->font();
        f.setFamily(family);
        edit_->setFont(f);
        QTextCursor c = edit_->textCursor();
        QTextCursor target = c;
        if (!target.hasSelection()) target.select(QTextCursor::Document);
        QTextCharFormat fmt;
        fmt.setFontFamilies({family});
        target.mergeCharFormat(fmt);
        edit_->mergeCurrentCharFormat(fmt);
        autoResizeToContent();
        edit_->setFocus();
    }

    void applyFontSizePt(float pt) {
        pt = std::clamp(pt, 4.0f, 48.0f);
        res_.fontSizePt = pt;
        res_.sizeChanged = true;
        loadingState_ = true;
        sizeSpin_->setValue(pt);
        loadingState_ = false;
        updatePreviewFontPx();
        edit_->setFocus();
    }

    void applyInkColor(ColorRGBA c) {
        res_.color = c;
        res_.colorChanged = true;
        updateTextEditPaletteColor(c);
        edit_->setFocus();
    }

    void toggleBoldFormat() {
        QTextCursor c = edit_->textCursor();
        if (c.hasSelection()) {
            bool makeBold = (c.charFormat().fontWeight() < QFont::Bold);
            QTextCharFormat fmt;
            fmt.setFontWeight(makeBold ? QFont::Bold : QFont::Normal);
            c.mergeCharFormat(fmt);
        } else {
            QTextCursor all = c;
            all.select(QTextCursor::Document);
            if (!edit_->toPlainText().isEmpty()) {
                bool makeBold = (all.charFormat().fontWeight() < QFont::Bold);
                QTextCharFormat fmt;
                fmt.setFontWeight(makeBold ? QFont::Bold : QFont::Normal);
                all.mergeCharFormat(fmt);
                edit_->mergeCurrentCharFormat(fmt);
            } else {
                QTextCharFormat fmt = edit_->currentCharFormat();
                fmt.setFontWeight(fmt.fontWeight() < QFont::Bold ? QFont::Bold : QFont::Normal);
                edit_->setCurrentCharFormat(fmt);
            }
        }
        edit_->setFocus();
    }

    void toggleItalicFormat() {
        QTextCursor c = edit_->textCursor();
        if (c.hasSelection()) {
            bool makeIt = !c.charFormat().fontItalic();
            QTextCharFormat fmt;
            fmt.setFontItalic(makeIt);
            c.mergeCharFormat(fmt);
        } else {
            QTextCursor all = c;
            all.select(QTextCursor::Document);
            if (!edit_->toPlainText().isEmpty()) {
                bool makeIt = !all.charFormat().fontItalic();
                QTextCharFormat fmt;
                fmt.setFontItalic(makeIt);
                all.mergeCharFormat(fmt);
                edit_->mergeCurrentCharFormat(fmt);
            } else {
                QTextCharFormat fmt = edit_->currentCharFormat();
                fmt.setFontItalic(!fmt.fontItalic());
                edit_->setCurrentCharFormat(fmt);
            }
        }
        edit_->setFocus();
    }

    void toggleScriptFormat(bool superscript) {
        QTextCursor c = edit_->textCursor();
        auto wantAlign = superscript ? QTextCharFormat::AlignSuperScript : QTextCharFormat::AlignSubScript;
        if (c.hasSelection()) {
            bool already = (c.charFormat().verticalAlignment() == wantAlign);
            QTextCharFormat fmt;
            fmt.setVerticalAlignment(already ? QTextCharFormat::AlignNormal : wantAlign);
            c.mergeCharFormat(fmt);
        } else {
            QTextCharFormat fmt = edit_->currentCharFormat();
            bool already = (fmt.verticalAlignment() == wantAlign);
            fmt.setVerticalAlignment(already ? QTextCharFormat::AlignNormal : wantAlign);
            edit_->setCurrentCharFormat(fmt);
        }
        edit_->setFocus();
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (!singleLine_ && (watched == rightGrip_ || watched == bottomGrip_ || watched == cornerGrip_)) {
            const int gripKind = (watched == rightGrip_) ? 1 : ((watched == bottomGrip_) ? 2 : 3);
            if (event->type() == QEvent::MouseButtonPress) {
                auto* me = static_cast<QMouseEvent*>(event);
                if (me->button() == Qt::LeftButton) {
                    activeGripMode_ = gripKind;
                    gripPressGlobal_ = me->globalPosition();
                    gripStartEditW_ = edit_->width();
                    gripStartEditH_ = edit_->height();
                    const float effPpp = effectivePixelsPerPt();
                    gripStartWrapWidthPt_ = (wrapWidthPt_ > 0.5f)
                        ? wrapWidthPt_
                        : (float(std::max(10, gripStartEditW_ - horizChromePx())) / effPpp + 4.0f);
                    gripStartBoxHeightPt_ = (boxHeightPt_ > 0.5f)
                        ? boxHeightPt_
                        : (float(std::max(10, gripStartEditH_ - vertChromePx())) / effPpp);
                    return true;
                }
            } else if (event->type() == QEvent::MouseMove && activeGripMode_ == gripKind) {
                auto* me = static_cast<QMouseEvent*>(event);
                const QPointF delta = me->globalPosition() - gripPressGlobal_;
                const float effPpp = effectivePixelsPerPt();
                const float minWrapPt = std::max(res_.fontSizePt * 1.2f + 4.0f, 20.0f);
                const float minBoxHPt = std::max(res_.fontSizePt * 1.32f, 12.0f);
                if (gripKind == 1 || gripKind == 3) {
                    wrapWidthPt_ = std::clamp(gripStartWrapWidthPt_ + float(delta.x()) / effPpp, minWrapPt, 2000.0f);
                    res_.wrapWidthPt = wrapWidthPt_;
                    res_.layoutChanged = true;
                    applyWrapModeToEdit();
                }
                if (gripKind == 2 || gripKind == 3) {
                    boxHeightPt_ = std::clamp(gripStartBoxHeightPt_ + float(delta.y()) / effPpp, minBoxHPt, 2000.0f);
                    res_.boxHeightPt = boxHeightPt_;
                    res_.layoutChanged = true;
                }
                autoResizeToContent();
                return true;
            } else if (event->type() == QEvent::MouseButtonRelease && activeGripMode_ == gripKind) {
                activeGripMode_ = 0;
                edit_->setFocus();
                return true;
            }
        }
        if (watched == edit_) {
            if (event->type() == QEvent::InputMethod) {
                auto* ime = static_cast<QInputMethodEvent*>(event);
                hasActivePreedit_ = !ime->preeditString().isEmpty();
                if (!hasActivePreedit_ && pendingOutsideClose_ && !ime->commitString().isEmpty()) {
                    QPointF pt = pendingOutsideClickPx_;
                    auto handoff = std::move(pendingHandoffCb_);
                    pendingOutsideClose_ = false;
                    pendingHandoffCb_ = nullptr;
                    QMetaObject::invokeMethod(this, [this, pt, handoff = std::move(handoff)]() {
                        if (!isEditing()) return;
                        commitAndClose();
                        if (handoff) handoff(pt);
                    }, Qt::QueuedConnection);
                }
                return false;
            }
            if (event->type() == QEvent::KeyPress) {
                auto* ke = static_cast<QKeyEvent*>(event);
                // While user is composing Chinese Pinyin (active preedit), let Fcitx5/IBus/Wayland-v3 handle Enter/Space/Esc!
                if (hasActivePreedit_) {
                    return false;
                }
                if (ke->key() == Qt::Key_Escape) {
                    cancelAndClose();
                    return true;
                }
                if (ke->key() == Qt::Key_F9) {
                    toggleScriptFormat(false);
                    return true;
                }
                if (ke->key() == Qt::Key_F10) {
                    toggleScriptFormat(true);
                    return true;
                }
                if ((ke->modifiers() & Qt::ControlModifier) && ke->key() == Qt::Key_B) {
                    toggleBoldFormat();
                    return true;
                }
                if ((ke->modifiers() & Qt::ControlModifier) && ke->key() == Qt::Key_I) {
                    toggleItalicFormat();
                    return true;
                }
                if ((ke->modifiers() & Qt::ControlModifier) && (ke->key() == Qt::Key_Equal || ke->key() == Qt::Key_Plus)) {
                    toggleScriptFormat((ke->modifiers() & Qt::ShiftModifier) != 0);
                    return true;
                }
                if (ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter) {
                    if (!singleLine_ && (ke->modifiers() & Qt::ShiftModifier)) {
                        return false; // Shift+Enter inserts newline in multi-line caption mode!
                    }
                    commitAndClose();
                    return true;
                }
            }
        }
        return QFrame::eventFilter(watched, event);
    }

private:
    const i18n::Language language_ = i18n::current();
    static constexpr int kToolbarRowsH = 3 + 22 + 3 + 20 + 3; // margins + row 1 + spacing + row 2 + spacing
    static constexpr int kMinToolbarW = 300;

    int previewFontPx() const {
        return std::clamp(int(std::round(res_.fontSizePt * pixelsPerPt_)), 13, 48);
    }

    float effectivePixelsPerPt() const {
        return float(previewFontPx()) / std::max(1.0f, res_.fontSizePt);
    }

    int horizChromePx() const {
        // border (2px) + CSS padding (8px) + documentMargin (2*2=4px)
        return 14;
    }

    int vertChromePx() const {
        // border (2px) + CSS padding (4px) + documentMargin (4px) + slight bottom descender room
        return 12;
    }

    void applyWrapModeToEdit() {
        if (!singleLine_ && wrapWidthPt_ > 0.5f) {
            edit_->setLineWrapMode(QTextEdit::WidgetWidth);
            edit_->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        } else {
            edit_->setLineWrapMode(QTextEdit::NoWrap);
        }
    }

    void placeWidgetClamped(QPoint parentPos) {
        int x = std::max(4, parentPos.x() - 6);
        int y = std::max(4, parentPos.y() - (singleLine_ ? (height() - 12) : (kToolbarRowsH + 4)));
        if (parentWidget()) {
            x = std::min(x, std::max(4, parentWidget()->width() - width() - 6));
            y = std::min(y, std::max(4, parentWidget()->height() - height() - 6));
        }
        move(x, y);
    }

    void updatePreviewFontPx() {
        int px = previewFontPx();
        QFont f = edit_->font();
        f.setFamily(res_.fontFamily);
        f.setPixelSize(px);
        edit_->setFont(f);
        QTextCursor all(edit_->document());
        all.select(QTextCursor::Document);
        QTextCharFormat fmt;
        fmt.setFontFamilies({res_.fontFamily});
        fmt.clearProperty(QTextFormat::FontPointSize);
        // Preserve per-fragment bold/italic/script while updating rendered pixel size!
        fmt.setProperty(QTextFormat::FontPixelSize, px);
        all.mergeCharFormat(fmt);
        edit_->mergeCurrentCharFormat(fmt);
        autoResizeToContent();
    }

    void updateTextEditPaletteColor(ColorRGBA c) {
        QColor qc = QColor::fromRgbF(std::clamp(c.r, 0.0f, 1.0f), std::clamp(c.g, 0.0f, 1.0f), std::clamp(c.b, 0.0f, 1.0f));
        edit_->setStyleSheet(QString(
            "QTextEdit { background: #FFFFFF; border: 1px dashed #BAE6FD; border-radius: 4px; color: %1; padding: 2px 4px; selection-background-color: #BAE6FD; }")
            .arg(qc.name()));
    }

    void loadFromChemMarkup(const QString& markup, const QFont& baseFont) {
        edit_->clear();
        QTextCursor cur(edit_->document());
        QTextCharFormat baseFmt;
        baseFmt.setFont(baseFont);
        edit_->setCurrentCharFormat(baseFmt);

        bool bold = false, italic = false, noSub = false;
        auto align = QTextCharFormat::AlignNormal;

        int i = 0;
        while (i < markup.size()) {
            if (markup[i] == QChar('<')) {
                int close = markup.indexOf(QChar('>'), i + 1);
                if (close > i && close - i <= 9) {
                    QString tag = markup.mid(i, close - i + 1);
                    bool matched = true;
                    if (tag == "<b>") bold = true;
                    else if (tag == "</b>") bold = false;
                    else if (tag == "<i>") italic = true;
                    else if (tag == "</i>") italic = false;
                    else if (tag == "<sub>") align = QTextCharFormat::AlignSubScript;
                    else if (tag == "</sub>") align = QTextCharFormat::AlignNormal;
                    else if (tag == "<sup>") align = QTextCharFormat::AlignSuperScript;
                    else if (tag == "</sup>") align = QTextCharFormat::AlignNormal;
                    else if (tag == "<nosub>") noSub = true;
                    else if (tag == "</nosub>") noSub = false;
                    else matched = false;
                    if (matched) {
                        i = close + 1;
                        continue;
                    }
                }
            }
            QTextCharFormat fmt = baseFmt;
            fmt.setFontWeight(bold ? QFont::Bold : QFont::Normal);
            fmt.setFontItalic(italic);
            fmt.setVerticalAlignment(align);
            if (noSub) fmt.setProperty(QTextFormat::UserProperty + 1, true);
            int step = (markup[i].isHighSurrogate() && i + 1 < markup.size() && markup[i + 1].isLowSurrogate()) ? 2 : 1;
            cur.insertText(markup.mid(i, step), fmt);
            i += step;
        }
    }

    QString serializeToChemMarkup() const {
        QString out;
        QTextDocument* doc = edit_->document();
        for (QTextBlock blk = doc->begin(); blk.isValid(); blk = blk.next()) {
            if (blk != doc->begin()) out += '\n';
            for (auto it = blk.begin(); !it.atEnd(); ++it) {
                QTextFragment frag = it.fragment();
                if (!frag.isValid()) continue;
                QString txt = frag.text();
                txt.replace(QChar(0x2028), QChar('\n'));
                txt.replace(QChar(0x2029), QChar('\n'));
                QTextCharFormat fmt = frag.charFormat();
                bool b = fmt.fontWeight() >= QFont::Bold;
                bool itl = fmt.fontItalic();
                bool ns = fmt.boolProperty(QTextFormat::UserProperty + 1);
                auto va = fmt.verticalAlignment();
                if (ns) out += "<nosub>";
                if (b) out += "<b>";
                if (itl) out += "<i>";
                if (va == QTextCharFormat::AlignSubScript) out += "<sub>";
                else if (va == QTextCharFormat::AlignSuperScript) out += "<sup>";
                out += txt;
                if (va == QTextCharFormat::AlignSuperScript) out += "</sup>";
                else if (va == QTextCharFormat::AlignSubScript) out += "</sub>";
                if (itl) out += "</i>";
                if (b) out += "</b>";
                if (ns) out += "</nosub>";
            }
        }
        return out;
    }

    void autoResizeToContent() {
        const QFontMetrics fm(edit_->font());
        const float effPpp = effectivePixelsPerPt();
        const int hChrome = horizChromePx();
        const int vChrome = vertChromePx();
        const int gripW = singleLine_ ? 0 : 11;
        const int gripH = singleLine_ ? 0 : 11;

        int editW = 280;
        int editH = 30;
        const int minBoxHPx = (!singleLine_ && boxHeightPt_ > 0.5f)
            ? int(std::round(boxHeightPt_ * effPpp)) + vChrome
            : 0;

        if (!singleLine_ && wrapWidthPt_ > 0.5f) {
            const float innerWrapPt = std::max(res_.fontSizePt * 0.85f, wrapWidthPt_ - 4.0f);
            const int targetTextW = std::max(18, int(std::round(innerWrapPt * effPpp)));
            editW = std::clamp(targetTextW + hChrome, 36, 760);
            edit_->document()->setTextWidth(double(std::max(12, editW - hChrome)));
            const int docH = int(std::ceil(edit_->document()->size().height())) + vChrome;
            editH = std::clamp(std::max({docH, fm.lineSpacing() + vChrome + 4, minBoxHPx}), 28, 460);
            edit_->setFixedSize(editW, editH);
        } else {
            edit_->document()->setTextWidth(-1);
            QString txt = edit_->toPlainText();
            txt.replace(QChar(0x2028), QChar('\n'));
            txt.replace(QChar(0x2029), QChar('\n'));
            if (txt.isEmpty()) txt = edit_->placeholderText();
            QStringList lines = txt.split('\n');
            int maxW = singleLine_ ? 286 : 180;
            for (const QString& ln : lines) {
                maxW = std::max(maxW, fm.horizontalAdvance(ln) + 28);
            }
            editW = std::clamp(maxW, singleLine_ ? 286 : 120, 640);
            const int contentH = std::max(1, int(lines.size())) * (fm.lineSpacing() + 5) + 12;
            editH = std::clamp(std::max(contentH, minBoxHPx), 28, 460);
            edit_->setFixedSize(editW, editH);
        }

        const int outerW = std::clamp(std::max(kMinToolbarW, editW + gripW + 10), kMinToolbarW, 790);
        const int outerH = std::clamp(editH + gripH + kToolbarRowsH + 8, 88, 530);
        setFixedSize(outerW, outerH);
    }

    QTextEdit* edit_ = nullptr;
    QWidget* rightGrip_ = nullptr;
    QWidget* bottomGrip_ = nullptr;
    QWidget* cornerGrip_ = nullptr;
    QDoubleSpinBox* sizeSpin_ = nullptr;
    InlineRichEditResult res_{};
    std::function<void(const InlineRichEditResult&)> commitCb_;
    std::function<void()> closeRestoreCb_;
    Vec2 docAnchorPt_{0.0f, 0.0f};
    QPointF pendingOutsideClickPx_{};
    std::function<void(QPointF)> pendingHandoffCb_;
    QPointF gripPressGlobal_{};
    int gripStartEditW_ = 0;
    int gripStartEditH_ = 0;
    float gripStartWrapWidthPt_ = 0.0f;
    float gripStartBoxHeightPt_ = 0.0f;
    int activeGripMode_ = 0; // 0=none, 1=right, 2=bottom, 3=corner
    float wrapWidthPt_ = 0.0f;
    float boxHeightPt_ = 0.0f;
    float pixelsPerPt_ = 1.65f;
    bool singleLine_ = false;
    bool loadingState_ = false;
    bool hasActivePreedit_ = false;
    bool pendingOutsideClose_ = false;
    bool cancelled_ = false;
    bool committed_ = false;
};

} // namespace xdc
