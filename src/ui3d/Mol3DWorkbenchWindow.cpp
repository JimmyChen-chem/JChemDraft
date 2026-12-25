// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "Mol3DWorkbenchWindow.hpp"
#include "AnalysisPlotsDialog.hpp"
#include "Mol3DColorPrefsWidget.hpp"
#include "QmInputDialog.hpp"

#include "../gpu3d/VulkanOffscreen3D.hpp"
#include "../gpu3d/VulkanOrbitalCompute.hpp"
#include "../mol3d/Builder2DTo3D.hpp"
#include "../mol3d/ExtendedHuckel.hpp"
#include "../mol3d/ForceFieldUFF.hpp"
#include "../mol3d/QmIo.hpp"
#include "../mol3d/SpectroscopyAndHessian.hpp"
#include "../mol3d/WavefunctionPlugins.hpp"
#include "../ui/I18n.hpp"
#include "../ui/ModernWidgets.hpp"

#include <QActionGroup>
#include <QApplication>
#include <QButtonGroup>
#include <QClipboard>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QProgressDialog>
#include <QScreen>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStatusBar>
#include <QTabWidget>
#include <QToolBar>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <QWindow>
#include <algorithm>
#include <cmath>
#include <thread>
#include <unordered_set>

namespace xdc::ui3d {

namespace {

inline QString trUi(const char* zh) { return xdc::i18n::tr(zh); }

bool isWavefunctionExtension(const QString& filePath) {
    const QString fn = QFileInfo(filePath).fileName().toLower();
    const QString ext = QFileInfo(filePath).suffix().toLower();
    if (fn == QLatin1String("molden.input") || fn.endsWith(QLatin1String(".molden.input")) ||
        fn.endsWith(QLatin1String(".orca.json"))) {
        return true;
    }
    return ext == QLatin1String("fchk") || ext == QLatin1String("fch") ||
           ext == QLatin1String("chk") || ext == QLatin1String("gbw") ||
           ext == QLatin1String("molden") || ext == QLatin1String("wfn") ||
           ext == QLatin1String("wfx") || ext == QLatin1String("cube") ||
           ext == QLatin1String("cub") || ext == QLatin1String("json");
}

// Standard 18-column periodic table coordinates (row, col) for Z = 1..118
std::pair<int, int> periodicTableCellForZ(int z) {
    if (z == 1) return {0, 0};
    if (z == 2) return {0, 17};
    if (z >= 3 && z <= 4) return {1, z - 3};
    if (z >= 5 && z <= 10) return {1, z + 7};
    if (z >= 11 && z <= 12) return {2, z - 11};
    if (z >= 13 && z <= 18) return {2, z - 1};
    if (z >= 19 && z <= 36) return {3, z - 19};
    if (z >= 37 && z <= 54) return {4, z - 37};
    if (z >= 55 && z <= 56) return {5, z - 55};
    if (z >= 57 && z <= 71) return {8, z - 57 + 2}; // Lanthanoids
    if (z >= 72 && z <= 86) return {5, z - 72 + 3};
    if (z >= 87 && z <= 88) return {6, z - 87};
    if (z >= 89 && z <= 103) return {9, z - 89 + 2}; // Actinoids
    return {6, z - 104 + 3};
}

QIcon makeBuilderGridTileIcon(int tileId) {
    QPixmap pm(56, 56);
    pm.setDevicePixelRatio(2.0);
    pm.fill(Qt::transparent);

    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);

    const QColor cBlue(2, 132, 199);
    const QColor cNavy(15, 23, 42);
    const QColor cTeal(8, 145, 178);
    const QColor cAmber(217, 119, 6);
    const QColor cGreen(5, 150, 105);
    const QColor cRed(220, 38, 38);
    const QColor cPurple(124, 58, 237);

    switch (tileId) {
        case 0: { // View / Inquire: reticle + crosshair
            p.setPen(QPen(cBlue, 2.0));
            p.setBrush(QColor(2, 132, 199, 28));
            p.drawEllipse(QPointF(14, 14), 8.5, 8.5);
            p.drawLine(QPointF(14, 2.5), QPointF(14, 7.5));
            p.drawLine(QPointF(14, 20.5), QPointF(14, 25.5));
            p.drawLine(QPointF(2.5, 14), QPointF(7.5, 14));
            p.drawLine(QPointF(20.5, 14), QPointF(25.5, 14));
            p.setPen(Qt::NoPen);
            p.setBrush(cBlue);
            p.drawEllipse(QPointF(14, 14), 2.3, 2.3);
            break;
        }
        case 1: { // Lasso Select (+)
            QPen dash(cBlue, 2.0, Qt::DashLine, Qt::RoundCap, Qt::RoundJoin);
            dash.setDashPattern({3.0, 2.2});
            p.setPen(dash);
            p.setBrush(QColor(14, 165, 233, 38));
            QPainterPath loop;
            loop.moveTo(5, 14);
            loop.cubicTo(4, 5, 17, 3, 21, 9);
            loop.cubicTo(24, 14, 18, 23, 10, 22);
            loop.cubicTo(5, 21, 5, 17, 5, 14);
            p.drawPath(loop);
            p.setPen(QPen(cGreen, 2.3, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(QPointF(21, 18.5), QPointF(21, 24.5));
            p.drawLine(QPointF(18, 21.5), QPointF(24, 21.5));
            break;
        }
        case 2: { // Lasso Deselect (-)
            QPen dash(cRed, 2.0, Qt::DashLine, Qt::RoundCap, Qt::RoundJoin);
            dash.setDashPattern({3.0, 2.2});
            p.setPen(dash);
            p.setBrush(QColor(239, 68, 68, 34));
            QPainterPath loop;
            loop.moveTo(5, 14);
            loop.cubicTo(4, 5, 17, 3, 21, 9);
            loop.cubicTo(24, 14, 18, 23, 10, 22);
            loop.cubicTo(5, 21, 5, 17, 5, 14);
            p.drawPath(loop);
            p.setPen(QPen(cRed, 2.5, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(QPointF(17.5, 21.5), QPointF(24.5, 21.5));
            break;
        }
        case 3: { // Select All / Clear
            p.setPen(QPen(cBlue, 1.7));
            p.setBrush(QColor(2, 132, 199, 25));
            p.drawRoundedRect(QRectF(3.5, 3.5, 21, 21), 4.5, 4.5);
            p.setPen(Qt::NoPen);
            p.setBrush(cBlue);
            for (double x : {9.5, 18.5}) {
                for (double y : {9.5, 18.5}) {
                    p.drawEllipse(QPointF(x, y), 2.5, 2.5);
                }
            }
            break;
        }
        case 4: { // Element Periodic Table Builder
            p.setPen(QPen(cBlue, 1.6));
            p.setBrush(QColor(224, 242, 254));
            p.drawRoundedRect(QRectF(4, 4, 20, 20), 4.0, 4.0);
            QFont f(QStringLiteral("Helvetica Neue"));
            f.setPixelSize(13);
            f.setBold(true);
            p.setFont(f);
            p.setPen(cNavy);
            p.drawText(QRectF(4, 5, 20, 19), Qt::AlignCenter, QStringLiteral("C"));
            break;
        }
        case 5: { // Rings & R-Groups
            QPolygonF hex;
            for (int k = 0; k < 6; ++k) {
                double a = (60.0 * k - 30.0) * 3.141592653589793 / 180.0;
                hex << QPointF(12.0 + 7.5 * std::cos(a), 15.0 + 7.5 * std::sin(a));
            }
            p.setPen(QPen(cPurple, 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.setBrush(QColor(124, 58, 237, 24));
            p.drawPolygon(hex);
            p.drawLine(hex[0], QPointF(24.0, 6.0));
            p.setPen(Qt::NoPen);
            p.setBrush(cAmber);
            p.drawEllipse(QPointF(24.0, 6.0), 2.5, 2.5);
            break;
        }
        case 6: { // Bond Length / Bond Order
            p.setPen(QPen(cNavy, 2.1, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(QPointF(7, 10.5), QPointF(21, 10.5));
            p.drawLine(QPointF(7, 14.0), QPointF(21, 14.0));
            p.setPen(Qt::NoPen);
            p.setBrush(cBlue);
            p.drawEllipse(QPointF(6.5, 12.2), 3.4, 3.4);
            p.drawEllipse(QPointF(21.5, 12.2), 3.4, 3.4);
            p.setPen(QPen(cAmber, 1.8, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(QPointF(6, 22), QPointF(22, 22));
            p.drawLine(QPointF(6, 22), QPointF(9, 19.8));
            p.drawLine(QPointF(22, 22), QPointF(19, 19.8));
            break;
        }
        case 7: { // Angle / Dihedral
            p.setPen(QPen(cNavy, 2.1, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(QPointF(7, 20), QPointF(14, 7));
            p.drawLine(QPointF(14, 7), QPointF(22, 19));
            p.setPen(QPen(cAmber, 1.9));
            p.drawArc(QRectF(8.5, 5.5, 11, 11), 225 * 16, 85 * 16);
            p.setPen(Qt::NoPen);
            p.setBrush(cBlue);
            p.drawEllipse(QPointF(7, 20), 2.8, 2.8);
            p.drawEllipse(QPointF(14, 7), 3.0, 3.0);
            p.drawEllipse(QPointF(22, 19), 2.8, 2.8);
            break;
        }
        case 8: { // Add H
            p.setPen(QPen(cGreen, 1.8));
            p.setBrush(QColor(236, 253, 245));
            p.drawEllipse(QPointF(11.5, 14), 7.5, 7.5);
            QFont f(QStringLiteral("Helvetica Neue"));
            f.setPixelSize(11);
            f.setBold(true);
            p.setFont(f);
            p.setPen(cGreen);
            p.drawText(QRectF(4, 6.5, 15, 15), Qt::AlignCenter, QStringLiteral("H"));
            p.setPen(QPen(cGreen, 2.3, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(QPointF(22, 8), QPointF(22, 14));
            p.drawLine(QPointF(19, 11), QPointF(25, 11));
            break;
        }
        case 9: { // Strip H
            p.setPen(QPen(cAmber, 1.8, Qt::DashLine));
            p.setBrush(QColor(254, 243, 199));
            p.drawEllipse(QPointF(11.5, 14), 7.5, 7.5);
            QFont f(QStringLiteral("Helvetica Neue"));
            f.setPixelSize(11);
            f.setBold(true);
            p.setFont(f);
            p.setPen(cAmber);
            p.drawText(QRectF(4, 6.5, 15, 15), Qt::AlignCenter, QStringLiteral("H"));
            p.setPen(QPen(cRed, 2.4, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(QPointF(18.8, 11), QPointF(25.2, 11));
            break;
        }
        case 10: { // Ghost Bq
            QPen dash(cTeal, 1.9, Qt::DotLine, Qt::RoundCap);
            p.setPen(dash);
            p.setBrush(QColor(6, 182, 212, 35));
            p.drawEllipse(QPointF(14, 14), 9.5, 9.5);
            QFont f(QStringLiteral("Helvetica Neue"));
            f.setPixelSize(10);
            f.setBold(true);
            p.setFont(f);
            p.setPen(cTeal);
            p.drawText(QRectF(3, 4, 22, 20), Qt::AlignCenter, QStringLiteral("Bq"));
            break;
        }
        case 11: { // Delete Atom / Bond
            p.setPen(QPen(cRed, 1.8));
            p.setBrush(QColor(254, 226, 226));
            p.drawEllipse(QPointF(14, 14), 9.2, 9.2);
            p.setPen(QPen(cRed, 2.4, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(QPointF(10, 10), QPointF(18, 18));
            p.drawLine(QPointF(18, 10), QPointF(10, 18));
            break;
        }
        case 12: { // UFF Force-Field Clean
            QPainterPath well;
            well.moveTo(4, 6);
            well.quadTo(14, 26, 24, 6);
            p.setPen(QPen(cGreen, 2.1, Qt::SolidLine, Qt::RoundCap));
            p.setBrush(Qt::NoBrush);
            p.drawPath(well);
            p.setPen(Qt::NoPen);
            p.setBrush(cAmber);
            p.drawEllipse(QPointF(14, 14.8), 3.1, 3.1);
            break;
        }
        case 13: { // Point-Group Symmetry
            p.setPen(QPen(cPurple, 1.8, Qt::DashLine));
            p.drawLine(QPointF(14, 3), QPointF(14, 25));
            p.setPen(QPen(cNavy, 1.8));
            p.drawLine(QPointF(6.5, 14), QPointF(21.5, 14));
            p.setPen(Qt::NoPen);
            p.setBrush(cPurple);
            p.drawEllipse(QPointF(6.5, 14), 3.2, 3.2);
            p.drawEllipse(QPointF(21.5, 14), 3.2, 3.2);
            break;
        }
        case 14: { // Solvation / Molecular Cluster
            p.setPen(QPen(cTeal, 1.4, Qt::DashLine));
            p.setBrush(Qt::NoBrush);
            p.drawEllipse(QPointF(14, 14), 8.5, 8.5);
            p.setPen(Qt::NoPen);
            p.setBrush(cNavy);
            p.drawEllipse(QPointF(14, 14), 3.5, 3.5);
            p.setBrush(cBlue);
            for (QPointF pt : {QPointF(14, 5.5), QPointF(22.5, 14), QPointF(14, 22.5), QPointF(5.5, 14)}) {
                p.drawEllipse(pt, 2.3, 2.3);
            }
            break;
        }
        default: { // 15: 3D XYZ / Z-Matrix Coordinates
            p.setPen(QPen(cRed, 2.1, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(QPointF(13, 15), QPointF(23.5, 19.5));
            p.setPen(QPen(cGreen, 2.1, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(QPointF(13, 15), QPointF(13, 4.5));
            p.setPen(QPen(cBlue, 2.1, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(QPointF(13, 15), QPointF(5, 21.5));
            p.setPen(Qt::NoPen);
            p.setBrush(cNavy);
            p.drawEllipse(QPointF(13, 15), 2.3, 2.3);
            break;
        }
    }
    p.end();
    return QIcon(pm);
}

QIcon makePinIcon(bool pinned) {
    QPixmap pm(32, 32);
    pm.setDevicePixelRatio(2.0);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    const QColor fg = pinned ? QColor(2, 132, 199) : QColor(100, 116, 139);
    const QColor fill = pinned ? QColor(224, 242, 254) : QColor(241, 245, 249);
    p.translate(8.0, 8.0);
    if (!pinned) p.rotate(38.0);
    p.setPen(QPen(fg, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(fill);
    // Thumbtack head & collar
    p.drawRoundedRect(QRectF(-3.4, -6.2, 6.8, 2.2), 0.9, 0.9);
    p.drawRect(QRectF(-1.7, -4.0, 3.4, 3.8));
    p.drawRoundedRect(QRectF(-4.3, -0.3, 8.6, 2.0), 0.9, 0.9);
    // Needle
    p.drawLine(QPointF(0.0, 1.8), QPointF(0.0, 6.4));
    p.end();
    return QIcon(pm);
}

// 2x HiDPI chemical schematic icons for the Element Coordination Fragment Strip
QIcon makeCoordGeometryIcon(const QString& elemSymbol, mol3d::ElementCoordGeometry geom) {
    QPixmap pm(124, 68);
    pm.setDevicePixelRatio(2.0);
    pm.fill(Qt::transparent);

    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);

    const QColor ink(15, 23, 42);
    const QColor subtle(71, 85, 105);
    const QPointF c(31.0, 17.0);
    const QPen bondPen(ink, 1.55, Qt::SolidLine, Qt::RoundCap);
    const QPen thinPen(subtle, 1.25, Qt::SolidLine, Qt::RoundCap);

    auto drawSolidWedge = [&](QPointF from, QPointF to, double halfW) {
        QPointF d = to - from;
        double len = std::hypot(d.x(), d.y());
        if (len < 1e-4) return;
        QPointF n(-d.y() / len, d.x() / len);
        QPolygonF tri;
        tri << from << (to + n * halfW) << (to - n * halfW);
        p.setPen(Qt::NoPen);
        p.setBrush(ink);
        p.drawPolygon(tri);
    };

    auto drawHashedWedge = [&](QPointF from, QPointF to, double halfW, int steps = 4) {
        QPointF d = to - from;
        double len = std::hypot(d.x(), d.y());
        if (len < 1e-4) return;
        QPointF n(-d.y() / len, d.x() / len);
        p.setPen(QPen(ink, 1.15, Qt::SolidLine, Qt::RoundCap));
        for (int i = 1; i <= steps; ++i) {
            double t = double(i) / double(steps);
            QPointF pt = from + d * t;
            double w = halfW * t;
            p.drawLine(pt - n * w, pt + n * w);
        }
    };

    p.setPen(bondPen);
    switch (geom) {
        case mol3d::ElementCoordGeometry::BareAtom: {
            // Language-independent dashed valence ring representing an unbonded bare atom / ion
            QPen ringPen(subtle, 1.2, Qt::DashLine, Qt::RoundCap);
            ringPen.setDashPattern({2.2, 2.2});
            p.setPen(ringPen);
            p.setBrush(Qt::NoBrush);
            p.drawEllipse(c, 12.0, 12.0);
            break;
        }
        case mol3d::ElementCoordGeometry::Monovalent:
            p.drawLine(QPointF(11.0, c.y()), QPointF(23.5, c.y()));
            break;
        case mol3d::ElementCoordGeometry::Linear:
            // Draw single valence spokes matching actual single-bond connectivity created by makeElementFragment()
            p.drawLine(QPointF(10.0, c.y()), QPointF(23.0, c.y()));
            p.drawLine(QPointF(39.0, c.y()), QPointF(52.0, c.y()));
            break;
        case mol3d::ElementCoordGeometry::Bent:
            p.drawLine(QPointF(25.0, 20.0), QPointF(14.0, 28.0));
            p.drawLine(QPointF(37.0, 20.0), QPointF(48.0, 28.0));
            break;
        case mol3d::ElementCoordGeometry::TrigonalPlanar:
            p.drawLine(QPointF(11.0, c.y()), QPointF(23.0, c.y()));
            p.drawLine(QPointF(37.5, 13.5), QPointF(47.0, 6.0));
            p.drawLine(QPointF(37.5, 20.5), QPointF(47.0, 28.0));
            break;
        case mol3d::ElementCoordGeometry::TrigonalPyramidal:
            p.drawLine(QPointF(24.0, 19.5), QPointF(13.0, 24.5));
            drawSolidWedge(QPointF(36.0, 20.5), QPointF(46.0, 28.5), 2.5);
            drawHashedWedge(QPointF(35.0, 12.5), QPointF(46.5, 7.5), 2.2, 4);
            break;
        case mol3d::ElementCoordGeometry::TShaped:
            p.drawLine(QPointF(11.0, 13.0), QPointF(23.0, 13.0));
            p.drawLine(QPointF(39.0, 13.0), QPointF(51.0, 13.0));
            p.drawLine(QPointF(c.x(), 22.0), QPointF(c.x(), 31.0));
            break;
        case mol3d::ElementCoordGeometry::Tetrahedral:
            p.drawLine(QPointF(c.x(), 4.0), QPointF(c.x(), 10.5));
            p.drawLine(QPointF(24.5, 20.0), QPointF(14.5, 27.5));
            drawSolidWedge(QPointF(35.5, 20.5), QPointF(43.5, 29.5), 2.6);
            drawHashedWedge(QPointF(38.0, 18.0), QPointF(49.5, 22.5), 2.1, 4);
            break;
        case mol3d::ElementCoordGeometry::SquarePlanar:
            p.setPen(thinPen);
            p.drawLine(QPointF(24.0, 13.0), QPointF(14.5, 7.5));
            p.drawLine(QPointF(38.0, 13.0), QPointF(47.5, 7.5));
            drawSolidWedge(QPointF(24.5, 20.5), QPointF(14.0, 27.0), 2.1);
            drawSolidWedge(QPointF(37.5, 20.5), QPointF(48.0, 27.0), 2.1);
            break;
        case mol3d::ElementCoordGeometry::Seesaw:
            p.drawLine(QPointF(c.x(), 3.5), QPointF(c.x(), 10.5));
            p.drawLine(QPointF(c.x(), 23.5), QPointF(c.x(), 30.5));
            drawSolidWedge(QPointF(37.5, 19.0), QPointF(49.5, 25.5), 2.3);
            drawHashedWedge(QPointF(37.5, 14.5), QPointF(49.5, 8.5), 2.1, 4);
            break;
        case mol3d::ElementCoordGeometry::TrigonalBipyramidal:
            p.drawLine(QPointF(c.x(), 3.5), QPointF(c.x(), 10.5));
            p.drawLine(QPointF(c.x(), 23.5), QPointF(c.x(), 30.5));
            p.drawLine(QPointF(11.5, c.y()), QPointF(23.5, c.y()));
            drawSolidWedge(QPointF(37.5, 19.0), QPointF(49.5, 25.0), 2.3);
            drawHashedWedge(QPointF(37.5, 14.5), QPointF(49.5, 9.0), 2.0, 4);
            break;
        case mol3d::ElementCoordGeometry::SquarePyramidal:
            p.drawLine(QPointF(c.x(), 3.5), QPointF(c.x(), 10.5));
            drawHashedWedge(QPointF(24.5, 15.0), QPointF(13.5, 11.0), 1.9, 3);
            drawHashedWedge(QPointF(37.5, 15.0), QPointF(48.5, 11.0), 1.9, 3);
            drawSolidWedge(QPointF(24.5, 20.5), QPointF(13.5, 27.5), 2.2);
            drawSolidWedge(QPointF(37.5, 20.5), QPointF(48.5, 27.5), 2.2);
            break;
        case mol3d::ElementCoordGeometry::Octahedral:
            p.drawLine(QPointF(c.x(), 3.0), QPointF(c.x(), 10.5));
            p.drawLine(QPointF(c.x(), 23.5), QPointF(c.x(), 31.0));
            drawHashedWedge(QPointF(24.5, 14.5), QPointF(13.0, 9.5), 1.9, 3);
            drawHashedWedge(QPointF(37.5, 14.5), QPointF(49.0, 9.5), 1.9, 3);
            drawSolidWedge(QPointF(24.5, 20.0), QPointF(13.0, 26.5), 2.2);
            drawSolidWedge(QPointF(37.5, 20.0), QPointF(49.0, 26.5), 2.2);
            break;
    }

    QFont symF = p.font();
    symF.setPixelSize(elemSymbol.size() > 2 ? 10 : 12);
    symF.setBold(true);
    p.setFont(symF);
    p.setPen(ink);
    p.drawText(QRectF(19.0, 9.0, 24.0, 16.0), Qt::AlignCenter, elemSymbol);
    p.end();
    return QIcon(pm);
}

void populateRepresentationCombo(QComboBox* cb) {
    if (!cb) return;
    cb->clear();
    cb->addItem(trUi("球棍 (Ball & Stick)"), int(gpu3d::Mol3DRepresentation::BallAndStick));
    cb->addItem(trUi("CPK (VMD 经典)"), int(gpu3d::Mol3DRepresentation::Cpk));
    cb->addItem(trUi("甘草棒 (Licorice)"), int(gpu3d::Mol3DRepresentation::Licorice));
    cb->addItem(trUi("空间填充 (VDW)"), int(gpu3d::Mol3DRepresentation::VdwSpacefill));
    cb->addItem(trUi("线框 (Wireframe)"), int(gpu3d::Mol3DRepresentation::Wireframe));
    cb->addItem(trUi("细线 (Lines · VMD)"), int(gpu3d::Mol3DRepresentation::Lines));
    cb->addItem(trUi("管状 (Tube)"), int(gpu3d::Mol3DRepresentation::BackboneTube));
}

void populateSurfaceMaterialCombo(QComboBox* cb) {
    if (!cb) return;
    cb->clear();
    cb->addItem(trUi("材质: 场景默认"), int(gpu3d::Mol3DSurfaceMaterial::ThemeDefault));
    cb->addItem(trUi("AOChalky (哑光环境光遮蔽)"), int(gpu3d::Mol3DSurfaceMaterial::AOChalky));
    cb->addItem(trUi("AOShiny (陶瓷光泽 AO)"), int(gpu3d::Mol3DSurfaceMaterial::AOShiny));
    cb->addItem(trUi("AOEdgy (边缘轮廓 AO)"), int(gpu3d::Mol3DSurfaceMaterial::AOEdgy));
    cb->addItem(trUi("Opaque (VMD 标准实体)"), int(gpu3d::Mol3DSurfaceMaterial::Opaque));
    cb->addItem(trUi("Glossy (高光漆面)"), int(gpu3d::Mol3DSurfaceMaterial::Glossy));
    cb->addItem(trUi("HardPlastic (硬质塑料)"), int(gpu3d::Mol3DSurfaceMaterial::HardPlastic));
    cb->addItem(trUi("BrushedMetal (拉丝金属)"), int(gpu3d::Mol3DSurfaceMaterial::BrushedMetal));
    cb->addItem(trUi("MetallicPastel (金属粉彩)"), int(gpu3d::Mol3DSurfaceMaterial::MetallicPastel));
    cb->addItem(trUi("Edgy (菲涅耳边缘光)"), int(gpu3d::Mol3DSurfaceMaterial::Edgy));
    cb->addItem(trUi("EdgyShiny (光泽边缘光)"), int(gpu3d::Mol3DSurfaceMaterial::EdgyShiny));
    cb->addItem(trUi("Goodsell (分子插画描边)"), int(gpu3d::Mol3DSurfaceMaterial::Goodsell));
    cb->addItem(trUi("Glass (菲涅耳透明玻璃)"), int(gpu3d::Mol3DSurfaceMaterial::Glass));
    cb->addItem(trUi("自定义材质 (Custom)"), int(gpu3d::Mol3DSurfaceMaterial::Custom));
}

void populateColoringMethodCombo(QComboBox* cb) {
    if (!cb) return;
    cb->clear();
    cb->addItem(trUi("配色: 元素默认 (CPK)"), int(gpu3d::Mol3DColoringMethod::ElementCpk));
    cb->addItem(trUi("配色: VMD 经典 (青碳)"), int(gpu3d::Mol3DColoringMethod::ElementVmd));
    cb->addItem(trUi("配色: 原子部分电荷"), int(gpu3d::Mol3DColoringMethod::PartialCharge));
    cb->addItem(trUi("配色: 原子序号渐变"), int(gpu3d::Mol3DColoringMethod::AtomIndex));
    cb->addItem(trUi("配色: 分子片段/簇"), int(gpu3d::Mol3DColoringMethod::Fragment));
}

void populateThemeCombo(QComboBox* cb) {
    if (!cb) return;
    cb->clear();
    cb->addItem(trUi("白底哑光"), int(gpu3d::Mol3DMaterialPreset::StudioMatte));
    cb->addItem(trUi("深邃暗色"), int(gpu3d::Mol3DMaterialPreset::GlossyDark));
    cb->addItem(trUi("石板蓝灰"), int(gpu3d::Mol3DMaterialPreset::ClassicSlate));
}

} // namespace

Mol3DWorkbenchWindow::Mol3DWorkbenchWindow(QVulkanInstance* sharedVkInst,
                                           bool forceSoftwareViewport,
                                           GpuPowerPreference powerPref,
                                           QWidget* parent)
    : QMainWindow(parent),
      vkInst_(sharedVkInst),
      forceSoftware_(forceSoftwareViewport || sharedVkInst == nullptr),
      powerPref_(powerPref) {
    setWindowTitle(trUi("JChemDraft 2.0 — 3D 分子建模、Vulkan 轨道渲染与量子化学工作台"));
    if (QScreen* scr = QGuiApplication::primaryScreen()) {
        const QSize avail = scr->availableGeometry().size();
        setMinimumSize(QSize(560, 420).boundedTo(avail));
        resize(QSize(1380, 860).boundedTo(QSize(int(avail.width() * 0.94), int(avail.height() * 0.92))));
    } else {
        setMinimumSize(560, 420);
        resize(1380, 860);
    }
    setAcceptDrops(true);

    fragmentLibrary_ = mol3d::Builder3DOps::builtinFragmentLibrary();

    // Central workspace: 100% dedicated to the 3D Modeling Viewport + collapsible bottom Trajectory Playback Bar
    auto* centralWrap = new QWidget(this);
    auto* centralLay = new QVBoxLayout(centralWrap);
    centralLay->setContentsMargins(0, 0, 0, 0);
    centralLay->setSpacing(0);

    mainViewportContainer_ = createViewportContainer(true, centralWrap);
    centralLay->addWidget(mainViewportContainer_, 1);
    setCentralWidget(centralWrap);

    trajTimer_ = new QTimer(this);
    trajTimer_->setInterval(83); // ~12 FPS default discrete trajectory playback
    connect(trajTimer_, &QTimer::timeout, this, &Mol3DWorkbenchWindow::onTrajectoryTimerTick);

    modeAnimTimer_ = new QTimer(this);
    modeAnimTimer_->setInterval(16); // ~60 FPS default harmonic normal mode animation
    connect(modeAnimTimer_, &QTimer::timeout, this, &Mol3DWorkbenchWindow::onNormalModeAnimTick);

    buildMenusAndToolbars();
    buildFloatingPalettesAndPlayerBar();
    buildRenderMaterialStudioDialog();
    if (topHeaderScrollWrap_) {
        centralLay->insertWidget(0, topHeaderScrollWrap_, 0);
    } else if (topHeaderBar_) {
        centralLay->insertWidget(0, topHeaderBar_, 0);
    }
    centralLay->addWidget(trajPlayerBar_, 0);

    colorPrefListenerId_ = gpu3d::Mol3DColorPreferences::instance().addChangeListener([this]() {
        refreshPeriodicTableTileColors();
        requestMainViewportUpdate();
        requestFragViewportUpdate();
    });

    // Initialize default tetrahedral Carbon builder fragment
    onSelectElementForBuilder(6, false);
    syncRenderMaterialControlsFromOptions();

    // Seed with a clean Methane molecule when opened standalone
    mol3d::BuilderFragment3D initFrag = mol3d::Builder3DOps::makeElementFragment(6, mol3d::ElementCoordGeometry::Tetrahedral);
    setDocument(initFrag.fragmentDoc, true);
}

Mol3DWorkbenchWindow::~Mol3DWorkbenchWindow() {
    if (colorPrefListenerId_ > 0) {
        gpu3d::Mol3DColorPreferences::instance().removeChangeListener(colorPrefListenerId_);
        colorPrefListenerId_ = 0;
    }
    if (bgWorkerThread_.joinable()) {
        bgWorkerThread_.join();
    }
    // Floating tool windows are top-level peers (`parent == nullptr`) so they naturally sink behind the main window;
    // explicitly destroy any surviving ones here to guarantee zero leaks.
    delete builderFloatingDialog_.data();
    delete renderMaterialDialog_.data();
    delete coordEditorDialog_.data();
    delete orbitalFloatingDialog_.data();
    delete analysisDialog_.data();
}

void Mol3DWorkbenchWindow::closeEvent(QCloseEvent* event) {
    stopAllPlaybackAndAnimation(false);
    hiddenOnMinimizePeers_.clear();
    if (builderFloatingDialog_) builderFloatingDialog_->close();
    if (renderMaterialDialog_) renderMaterialDialog_->close();
    if (coordEditorDialog_) coordEditorDialog_->close();
    if (orbitalFloatingDialog_) orbitalFloatingDialog_->close();
    if (analysisDialog_) analysisDialog_->close();
    QMainWindow::closeEvent(event);
}

void Mol3DWorkbenchWindow::changeEvent(QEvent* event) {
    QMainWindow::changeEvent(event);
    if (event && event->type() == QEvent::WindowStateChange) {
        if (isMinimized()) {
            hiddenOnMinimizePeers_.clear();
            for (QDialog* peer : floatingToolWindows()) {
                if (peer && peer->isVisible()) {
                    hiddenOnMinimizePeers_.push_back(peer);
                    peer->hide();
                }
            }
        } else if (!hiddenOnMinimizePeers_.empty()) {
            auto toRestore = std::move(hiddenOnMinimizePeers_);
            hiddenOnMinimizePeers_.clear();
            for (const QPointer<QDialog>& peer : toRestore) {
                if (peer && !peer->isVisible()) {
                    peer->show();
                }
            }
        }
    }
}

std::vector<QDialog*> Mol3DWorkbenchWindow::floatingToolWindows() const {
    std::vector<QDialog*> out;
    if (builderFloatingDialog_) out.push_back(builderFloatingDialog_.data());
    if (renderMaterialDialog_) out.push_back(renderMaterialDialog_.data());
    if (coordEditorDialog_) out.push_back(coordEditorDialog_.data());
    if (orbitalFloatingDialog_) out.push_back(orbitalFloatingDialog_.data());
    if (analysisDialog_) out.push_back(analysisDialog_.data());
    return out;
}

QWidget* Mol3DWorkbenchWindow::createViewportContainer(bool isMainViewport, QWidget* hostParent) {
    auto buildCb = [this, isMainViewport](QSize physicalPx, float dpr, gpu3d::Mol3DRenderBatch& outBatch) {
        if (isMainViewport) {
            gpu3d::Mol3DBuildOptions frameOpts = viewOpts_;
            frameOpts.dpr = std::max(0.5f, dpr);
            const bool hasTransientPreview =
                previewOverridePositions_.has_value() && previewOverridePositions_->size() == doc_.atoms.size();
            const mol3d::IsosurfaceMesh3D* surfPtr =
                (!hasTransientPreview && frameOpts.surfaceOpacity > 0.01f && !activeSurfaceMesh_.empty())
                    ? &activeSurfaceMesh_
                    : nullptr;
            const std::vector<mol3d::IsosurfaceMesh3D>* extraShells =
                (!hasTransientPreview && !multiShellExtraMeshes_.empty()) ? &multiShellExtraMeshes_ : nullptr;
            if (hasTransientPreview) {
                mol3d::Mol3DDocument previewDoc = doc_;
                previewDoc.applyPositions(*previewOverridePositions_);
                gpu3d::Mol3DSceneBatchBuilder::buildSceneBatch(
                    previewDoc, surfPtr, mainCamera_, physicalPx, frameOpts, false, outBatch, extraShells);
            } else {
                gpu3d::Mol3DSceneBatchBuilder::buildSceneBatch(
                    doc_, surfPtr, mainCamera_, physicalPx, frameOpts, false, outBatch, extraShells);
            }
        } else {
            gpu3d::Mol3DBuildOptions fragOpts;
            fragOpts.representation = gpu3d::Mol3DRepresentation::BallAndStick;
            fragOpts.material = viewOpts_.material;
            fragOpts.surfaceMaterial = gpu3d::Mol3DSurfaceMaterial::AOShiny;
            fragOpts.coloringMethod = (viewOpts_.coloringMethod == gpu3d::Mol3DColoringMethod::ElementVmd)
                ? gpu3d::Mol3DColoringMethod::ElementVmd
                : gpu3d::Mol3DColoringMethod::ElementCpk;
            fragOpts.hotLinkAtomIndex = activeFragment_.linkAtomIndex;
            fragOpts.dpr = std::max(0.5f, dpr);
            gpu3d::Mol3DSceneBatchBuilder::buildSceneBatch(
                activeFragment_.fragmentDoc, nullptr, fragCamera_, physicalPx, fragOpts, false, outBatch);
        }
    };

    QWidget* actualParent = hostParent ? hostParent : this;
    if (!forceSoftware_ && vkInst_ != nullptr) {
        auto* vkWin = new gpu3d::VulkanMol3DWindow(vkInst_, powerPref_);
        vkWin->setFrameBuildCallback(buildCb);
#if defined(Q_OS_MACOS)
        vkWin->setFlag(Qt::WindowDoesNotAcceptFocus, true);
#endif
        QWidget* container = QWidget::createWindowContainer(vkWin, actualParent);
        container->setFocusPolicy(Qt::StrongFocus);
        container->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        if (isMainViewport) {
            mainVkWin_ = vkWin;
            container->setMinimumSize(260, 180);
            connect(vkWin, &gpu3d::VulkanMol3DWindow::viewportMousePressed, this, &Mol3DWorkbenchWindow::onMainMousePressed);
            connect(vkWin, &gpu3d::VulkanMol3DWindow::viewportMouseMoved, this, &Mol3DWorkbenchWindow::onMainMouseMoved);
            connect(vkWin, &gpu3d::VulkanMol3DWindow::viewportMouseReleased, this, &Mol3DWorkbenchWindow::onMainMouseReleased);
            connect(vkWin, &gpu3d::VulkanMol3DWindow::viewportMouseDoubleClicked, this, &Mol3DWorkbenchWindow::onMainMouseDoubleClicked);
            connect(vkWin, &gpu3d::VulkanMol3DWindow::viewportWheelScrolled, this, &Mol3DWorkbenchWindow::onMainWheelScrolled);
            connect(vkWin, &gpu3d::VulkanMol3DWindow::viewportPinchZoomed, this, &Mol3DWorkbenchWindow::onMainPinchZoomed);
            connect(vkWin, &gpu3d::VulkanMol3DWindow::viewportTwoFingerRotated, this, &Mol3DWorkbenchWindow::onMainTwoFingerRotated);
            connect(vkWin, &gpu3d::VulkanMol3DWindow::viewportContextMenuRequested, this, &Mol3DWorkbenchWindow::onMainContextMenu);
            connect(vkWin, &gpu3d::VulkanMol3DWindow::viewportKeyPressed, this, &Mol3DWorkbenchWindow::onMainKeyPressed);
            connect(vkWin, &gpu3d::VulkanMol3DWindow::viewportKeyReleased, this, &Mol3DWorkbenchWindow::onMainKeyReleased);
            connect(vkWin, &gpu3d::VulkanMol3DWindow::viewportFocusLost, this, [this]() { tabKeyHeld_ = false; });
            connect(vkWin, &gpu3d::VulkanMol3DWindow::viewportUrlsDropped, this, &Mol3DWorkbenchWindow::onMainUrlsDropped);
        } else {
            fragVkWin_ = vkWin;
            container->setMinimumSize(180, 96);
            connect(vkWin, &gpu3d::VulkanMol3DWindow::viewportMousePressed, this, &Mol3DWorkbenchWindow::onFragMousePressed);
            connect(vkWin, &gpu3d::VulkanMol3DWindow::viewportMouseMoved, this, &Mol3DWorkbenchWindow::onFragMouseMoved);
            connect(vkWin, &gpu3d::VulkanMol3DWindow::viewportMouseReleased, this, &Mol3DWorkbenchWindow::onFragMouseReleased);
            connect(vkWin, &gpu3d::VulkanMol3DWindow::viewportWheelScrolled, this, &Mol3DWorkbenchWindow::onFragWheelScrolled);
        }
        return container;
    }

    auto* sw = new gpu3d::SoftwareMol3DWidget(buildCb, actualParent);
    sw->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    if (isMainViewport) {
        mainSwWidget_ = sw;
        sw->setMinimumSize(260, 180);
        connect(sw, &gpu3d::SoftwareMol3DWidget::viewportMousePressed, this, &Mol3DWorkbenchWindow::onMainMousePressed);
        connect(sw, &gpu3d::SoftwareMol3DWidget::viewportMouseMoved, this, &Mol3DWorkbenchWindow::onMainMouseMoved);
        connect(sw, &gpu3d::SoftwareMol3DWidget::viewportMouseReleased, this, &Mol3DWorkbenchWindow::onMainMouseReleased);
        connect(sw, &gpu3d::SoftwareMol3DWidget::viewportMouseDoubleClicked, this, &Mol3DWorkbenchWindow::onMainMouseDoubleClicked);
        connect(sw, &gpu3d::SoftwareMol3DWidget::viewportWheelScrolled, this, &Mol3DWorkbenchWindow::onMainWheelScrolled);
        connect(sw, &gpu3d::SoftwareMol3DWidget::viewportContextMenuRequested, this, &Mol3DWorkbenchWindow::onMainContextMenu);
        connect(sw, &gpu3d::SoftwareMol3DWidget::viewportKeyPressed, this, &Mol3DWorkbenchWindow::onMainKeyPressed);
        connect(sw, &gpu3d::SoftwareMol3DWidget::viewportKeyReleased, this, &Mol3DWorkbenchWindow::onMainKeyReleased);
        connect(sw, &gpu3d::SoftwareMol3DWidget::viewportUrlsDropped, this, &Mol3DWorkbenchWindow::onMainUrlsDropped);
    } else {
        fragSwWidget_ = sw;
        sw->setMinimumSize(180, 96);
        connect(sw, &gpu3d::SoftwareMol3DWidget::viewportMousePressed, this, &Mol3DWorkbenchWindow::onFragMousePressed);
        connect(sw, &gpu3d::SoftwareMol3DWidget::viewportMouseMoved, this, &Mol3DWorkbenchWindow::onFragMouseMoved);
        connect(sw, &gpu3d::SoftwareMol3DWidget::viewportMouseReleased, this, &Mol3DWorkbenchWindow::onFragMouseReleased);
        connect(sw, &gpu3d::SoftwareMol3DWidget::viewportWheelScrolled, this, &Mol3DWorkbenchWindow::onFragWheelScrolled);
    }
    return sw;
}

void Mol3DWorkbenchWindow::requestMainViewportUpdate() {
    if (mainVkWin_) mainVkWin_->requestUpdate();
    if (mainSwWidget_) mainSwWidget_->update();
}

void Mol3DWorkbenchWindow::requestFragViewportUpdate() {
    if (fragVkWin_) fragVkWin_->requestUpdate();
    if (fragSwWidget_) fragSwWidget_->update();
}

void Mol3DWorkbenchWindow::buildMenusAndToolbars() {
    // --- Menus ---
    QMenu* fileMenu = menuBar()->addMenu(trUi("文件(&F)"));
    auto* actOpen = fileMenu->addAction(trUi("打开 3D 结构 / 量化输出 / 波函数文件…"), QKeySequence::Open, this, &Mol3DWorkbenchWindow::onOpenFileDialog);
    Q_UNUSED(actOpen);
    fileMenu->addAction(trUi("在当前结构上挂载波函数 / 检查点 (.fchk/.chk/.gbw/.molden)…"),
                        QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_W),
                        this, &Mol3DWorkbenchWindow::onAttachWavefunctionDialog);
    fileMenu->addSeparator();
    fileMenu->addAction(trUi("生成 Gaussian 16 输入文件 (.gjf)…"),
                        QKeySequence(Qt::CTRL | Qt::Key_G),
                        this, &Mol3DWorkbenchWindow::onOpenGaussianInputGenerator);
    fileMenu->addAction(trUi("生成 ORCA 5/6 输入文件 (.inp)…"),
                        QKeySequence(Qt::CTRL | Qt::Key_M),
                        this, &Mol3DWorkbenchWindow::onOpenOrcaInputGenerator);
    fileMenu->addAction(trUi("导出 XYZ 笛卡尔坐标 (.xyz)…"), this, &Mol3DWorkbenchWindow::onSaveXyzDialog);
    fileMenu->addSeparator();
    fileMenu->addAction(trUi("导出超清透明背景 3D 渲染图 (.png)…"), this, &Mol3DWorkbenchWindow::onExportHighResPngDialog);
    fileMenu->addAction(trUi("将当前 3D 轨道/分子渲染图置入 2D 画布"), this, &Mol3DWorkbenchWindow::onInsertRenderInto2DCanvas);
    fileMenu->addAction(trUi("将当前 3D 构型投影回 2D 结构画布"), this, &Mol3DWorkbenchWindow::onProjectBackTo2DCanvas);
    fileMenu->addSeparator();
    fileMenu->addAction(trUi("关闭 3D 工作台"), QKeySequence::Close, this, &QWidget::close);

    QMenu* editMenu = menuBar()->addMenu(trUi("编辑与建模(&E)"));
    editMenu->addAction(trUi("撤销"), QKeySequence::Undo, this, &Mol3DWorkbenchWindow::onUndo);
    editMenu->addAction(trUi("重做"), QKeySequence::Redo, this, &Mol3DWorkbenchWindow::onRedo);
    editMenu->addSeparator();
    editMenu->addAction(trUi("全选所有原子"), QKeySequence::SelectAll, this, &Mol3DWorkbenchWindow::onSelectAllAtoms);
    editMenu->addAction(trUi("反选原子选区"), this, &Mol3DWorkbenchWindow::onInvertAtomSelection);
    editMenu->addAction(trUi("清空原子选区"), QKeySequence(Qt::Key_Escape), this, &Mol3DWorkbenchWindow::onClearAtomSelection);
    editMenu->addAction(trUi("切换至套索大范围框选模式 (L)"), QKeySequence(Qt::Key_L), this, [this]() {
        setActiveToolMode(Mol3DToolMode::LassoSelect);
    });
    editMenu->addAction(trUi("切换至套索大范围减选模式 (Shift+L)"), QKeySequence(Qt::SHIFT | Qt::Key_L), this, [this]() {
        setActiveToolMode(Mol3DToolMode::LassoDeselect);
    });
    editMenu->addAction(trUi("删除选中原子"), QKeySequence::Delete, this, &Mol3DWorkbenchWindow::onDeleteSelection);
    editMenu->addSeparator();

    // Comprehensive Hydrogen Submenu
    QMenu* hMenu = editMenu->addMenu(trUi("加氢与去氢辅助工具 (Hydrogen Tools)"));
    hMenu->addAction(trUi("智能补齐标准价态氢 (选中原子 / 全分子，保持重原子不变)"), this, &Mol3DWorkbenchWindow::onAddHydrogensValenceFill);
    hMenu->addAction(trUi("在选中原子上无限制追加 +1 个氢 (质子化 / 桥氢 / 过渡态)"), this, &Mol3DWorkbenchWindow::onAppendSingleHydrogenUnrestricted);
    hMenu->addAction(trUi("仅优化规整氢原子空间位置 (冻结重原子骨架)"), this, &Mol3DWorkbenchWindow::onCleanHydrogensOnly);
    hMenu->addSeparator();
    hMenu->addAction(trUi("删除选中原子上的氢原子"), this, &Mol3DWorkbenchWindow::onRemoveSelectedHydrogens);
    hMenu->addAction(trUi("删除全分子所有氢原子 (一键去氢)"), this, &Mol3DWorkbenchWindow::onRemoveAllHydrogens);

    // Comprehensive Ghost Atom (`Bq`) & Dummy (`X`) Submenu
    QMenu* ghostMenu = editMenu->addMenu(trUi("鬼原子 Bq 与几何辅助中心 (NICS / BSSE / Dummy X)"));
    ghostMenu->addAction(trUi("切换至鬼原子 Bq 点击放置模式"), this, &Mol3DWorkbenchWindow::onActivateGhostBqBuildMode);
    ghostMenu->addAction(trUi("在选中原子几何中心放置鬼原子 Bq — NICS(0) 环心探针"), this, &Mol3DWorkbenchWindow::onPlaceGhostBqAtCentroid);
    ghostMenu->addAction(trUi("在选中环平面法向 ±1.0 Å 放置双鬼原子 Bq — NICS(1) / NICS(1)_zz"), this, &Mol3DWorkbenchWindow::onPlaceGhostBqNormal1A);
    ghostMenu->addAction(trUi("自定义环平面法向距离放置鬼原子 Bq — NICS(d)…"), this, &Mol3DWorkbenchWindow::onPlaceGhostBqCustomNormal);
    ghostMenu->addSeparator();
    ghostMenu->addAction(trUi("在选中原子几何中心放置几何虚原子 X (如茂金属 η⁵ 环心)"), this, &Mol3DWorkbenchWindow::onPlaceDummyXAtCentroid);
    ghostMenu->addAction(trUi("将选中实原子 ⇄ 切换为带基组鬼原子 (-Bq / ORCA :，用于 BSSE)"), this, &Mol3DWorkbenchWindow::onToggleBasisGhostOnSelection);

    // Coordinate Frame & Cartesian / Z-Matrix Live Editor Submenu
    QMenu* coordMenu = editMenu->addMenu(trUi("三维坐标表与真实坐标系对齐 (XYZ / Z-Matrix)"));
    coordMenu->addAction(trUi("打开笛卡尔 XYZ / 内坐标 Z-Matrix 实时编辑器…"),
                         QKeySequence(Qt::CTRL | Qt::Key_K),
                         this, &Mol3DWorkbenchWindow::onToggleCoordinateEditor);
    coordMenu->addSeparator();
    coordMenu->addAction(trUi("质心移至坐标原点 (0, 0, 0)"), this, &Mol3DWorkbenchWindow::onCenterCoordinatesAtOrigin);
    coordMenu->addAction(trUi("对齐至分子主惯性轴 (平面分子自动落入 XY 平面)"), this, &Mol3DWorkbenchWindow::onAlignCoordinatesToPrincipalAxes);
    coordMenu->addAction(trUi("将当前相机屏幕视角烘焙为真实 XYZ 笛卡尔坐标"), this, &Mol3DWorkbenchWindow::onBakeCameraViewIntoCartesianCoordinates);

    editMenu->addSeparator();
    editMenu->addAction(trUi("UFF-Conj3D 快速三维力场优化 (Clean 3D)"),
                        QKeySequence(Qt::CTRL | Qt::Key_U),
                        this, &Mol3DWorkbenchWindow::onClean3DUff);
    editMenu->addAction(trUi("点群对称性检测与精确对称化 (Symmetrize)"), this, &Mol3DWorkbenchWindow::onSymmetrizeStructure);
    editMenu->addAction(trUi("构建分子簇 / 显式微溶剂化壳层 (Build Cluster)…"), this, &Mol3DWorkbenchWindow::onOpenClusterBuilderDialog);

    QMenu* qmMenu = menuBar()->addMenu(trUi("量化与光谱分析(&Q)"));
    qmMenu->addAction(trUi("打开波函数、分子轨道与静电势渲染浮窗…"), this, &Mol3DWorkbenchWindow::onToggleOrbitalPalette);
    qmMenu->addAction(trUi("内置扩展休克尔前线轨道快速预览 (Instant EHT HOMO/LUMO)"), this, &Mol3DWorkbenchWindow::onComputeBuiltinEhtPreview);
    qmMenu->addAction(trUi("调用外部 GFN2-xTB / GFN-FF 半经验优化与波函数计算…"), this, &Mol3DWorkbenchWindow::onRunExternalXtbDialog);
    qmMenu->addSeparator();
    qmMenu->addAction(trUi("切换底部 Opt / IRC / 扫描 / 振动轨迹播放栏"), this, &Mol3DWorkbenchWindow::onToggleTrajectoryPlayer);
    qmMenu->addAction(trUi("打开 Opt 收敛 / IRC / 振动虚频消除 / 展宽光谱观察窗口…"),
                      QKeySequence(Qt::CTRL | Qt::Key_L),
                      this, [this]() { onOpenAnalysisAndSpectraWindow(-1); });
    qmMenu->addAction(trUi("查看 IR / Raman / UV-Vis / ECD 展宽光谱 (FWHM)…"),
                      this, [this]() { onOpenAnalysisAndSpectraWindow(2); });

    QMenu* viewMenu = menuBar()->addMenu(trUi("视图与浮窗(&V)"));
    viewMenu->addAction(trUi("3D 建模与内坐标统一工具箱 (4×4 图标浮窗)…"),
                        QKeySequence(Qt::Key_B),
                        this, &Mol3DWorkbenchWindow::onShowBuilderPalette);
    viewMenu->addAction(trUi("显示方式、CPK 与 GPU 材质工作室 (VMD 风格)…"),
                        QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_R),
                        this, &Mol3DWorkbenchWindow::onToggleRenderMaterialDialog);
    viewMenu->addAction(trUi("内坐标微调滑块与任意键级面板…"), this, &Mol3DWorkbenchWindow::onToggleSmartSlidePalette);
    viewMenu->addAction(trUi("笛卡尔 XYZ / 内坐标 Z-Matrix 实时编辑器…"), this, &Mol3DWorkbenchWindow::onToggleCoordinateEditor);
    viewMenu->addAction(trUi("波函数、分子轨道与电子云密度浮窗…"), this, &Mol3DWorkbenchWindow::onToggleOrbitalPalette);
    viewMenu->addAction(trUi("轨迹与简正振动播放器"), this, &Mol3DWorkbenchWindow::onToggleTrajectoryPlayer);
    viewMenu->addSeparator();
    actShowAtomElemLabels_ = viewMenu->addAction(trUi("显示所有原子元素标签 (如 C)"));
    actShowAtomElemLabels_->setCheckable(true);
    actShowAtomElemLabels_->setChecked(false);
    connect(actShowAtomElemLabels_, &QAction::toggled, this, &Mol3DWorkbenchWindow::setAtomElementLabelsVisible);

    actShowAtomIndexLabels_ = viewMenu->addAction(trUi("显示实际文件原子序号 (如 (7,C))"));
    actShowAtomIndexLabels_->setCheckable(true);
    actShowAtomIndexLabels_->setChecked(false);
    connect(actShowAtomIndexLabels_, &QAction::toggled, this, &Mol3DWorkbenchWindow::setAtomIndexLabelsVisible);

    viewMenu->addAction(trUi("颜色偏好设置 (标签文字颜色 / 元素配色)…"),
                        QKeySequence::Preferences,
                        this, &Mol3DWorkbenchWindow::onOpenColorPreferencesDialog);
    viewMenu->addSeparator();
    viewMenu->addAction(trUi("重置居中视角 (Fit View，不改变分子坐标)"), QKeySequence(Qt::Key_Space), this, [this]() {
        mainCamera_.fitToDocument(doc_);
        requestMainViewportUpdate();
    });
    auto* orthoAct = viewMenu->addAction(trUi("正交投影相机 (Orthographic)"));
    orthoAct->setCheckable(true);
    connect(orthoAct, &QAction::toggled, this, [this](bool on) {
        mainCamera_.orthographic = on;
        requestMainViewportUpdate();
    });
    auto* hbondAct = viewMenu->addAction(trUi("自动感知并显示分子内/簇间氢键"));
    hbondAct->setCheckable(true);
    hbondAct->setChecked(true);
    actShowHydrogenBonds_ = hbondAct;
    connect(hbondAct, &QAction::toggled, this, [this](bool on) {
        viewOpts_.showHydrogenBonds = on;
        syncRenderMaterialControlsFromOptions();
        requestMainViewportUpdate();
    });
    auto* chgColAct = viewMenu->addAction(trUi("按原子部分电荷着色球棍模型"));
    chgColAct->setCheckable(true);
    actColorByPartialCharge_ = chgColAct;
    connect(chgColAct, &QAction::toggled, this, [this](bool on) {
        viewOpts_.colorByPartialCharge = on;
        if (on) {
            viewOpts_.coloringMethod = gpu3d::Mol3DColoringMethod::PartialCharge;
        } else if (viewOpts_.coloringMethod == gpu3d::Mol3DColoringMethod::PartialCharge) {
            viewOpts_.coloringMethod = gpu3d::Mol3DColoringMethod::ElementCpk;
        }
        syncRenderMaterialControlsFromOptions();
        requestMainViewportUpdate();
    });
    viewMenu->addSeparator();
    auto* dipShowAct = viewMenu->addAction(trUi("偶极矩 μ"));
    dipShowAct->setCheckable(true);
    dipShowAct->setChecked(false);
    dipShowAct->setToolTip(trUi("自主控制是否在 3D 视口中叠加显示总偶极矩方向与强度矢量箭头"));
    actShowDipole_ = dipShowAct;
    connect(dipShowAct, &QAction::toggled, this, [this](bool on) {
        if (on && !doc_.hasDipole) {
            statusBar()->showMessage(trUi("当前结构尚未附带偶极矩数据（载入量化 .out/.fchk/.orca.json 或运行 xTB 后即可显示偶极矩矢量）"), 4000);
        }
        viewOpts_.showDipoleVector = on;
        syncDipoleActionChecks();
        requestMainViewportUpdate();
        updateInquireAndStatusReadout();
    });
    auto* dipChemAct = viewMenu->addAction(trUi("偶极矩采用化学惯例朝向 (+ → -, 带十字尾标；默认物理惯例 - → +)"));
    dipChemAct->setCheckable(true);
    connect(dipChemAct, &QAction::toggled, this, [this](bool on) {
        viewOpts_.dipoleChemicalConvention = on;
        requestMainViewportUpdate();
    });

    // --- Adaptive Wrapping Top Header Bar (FlowLayout + StudioBarScrollArea; Zero QToolBar!) ---
    topHeaderBar_ = new QWidget(this);
    topHeaderBar_->setObjectName(QStringLiteral("mol3dTopHeaderBar"));
    topHeaderBar_->setStyleSheet(QStringLiteral(
        "#mol3dTopHeaderBar { background: #1E293B; border-bottom: 1px solid #334155; }"
        "#mol3dTopHeaderBar QWidget#studioGroup { background: transparent; }"
        "#mol3dTopHeaderBar QComboBox { background: #334155; color: #F8FAFC; border: 1px solid #475569; "
        "border-radius: 6px; padding: 3px 7px; min-height: 22px; }"
        "#mol3dTopHeaderBar QComboBox QAbstractItemView { background: #1E293B; color: #F8FAFC; "
        "selection-background-color: #0284C7; }"
        "#mol3dTopHeaderBar QPushButton { background: #334155; color: #F8FAFC; border: 1px solid #475569; "
        "border-radius: 6px; padding: 4px 9px; font-weight: 600; }"
        "#mol3dTopHeaderBar QPushButton:hover { background: #475569; border-color: #38BDF8; }"
        "#mol3dTopHeaderBar QPushButton:checked { background: #0284C7; color: #FFFFFF; border-color: #38BDF8; }"));

    auto* hbVBox = new QVBoxLayout(topHeaderBar_);
    hbVBox->setContentsMargins(8, 5, 8, 5);
    hbVBox->setSpacing(4);
    auto* hbFlow = new FlowLayout();
    hbFlow->setSpacing(5);
    hbVBox->addLayout(hbFlow);

    // Every item wraps individually in FlowLayout (no oversized unbreakable groups that clip on narrow screens!)
    elemToolbarBtn_ = new QPushButton(trUi("3D 建模工具箱: C · sp³"), topHeaderBar_);
    elemToolbarBtn_->setIcon(makeBuilderGridTileIcon(4));
    elemToolbarBtn_->setToolTip(trUi("打开 4×4 圆角图标 3D 建模与内坐标统一工具箱（元素周期表、可视化构型条、基团库、SmartSlide 滑块、套索框选/减选、加氢与鬼原子 Bq）"));
    elemToolbarBtn_->setStyleSheet(QStringLiteral(
        "QPushButton { background: #0284C7; color: #FFFFFF; font-weight: 700; padding: 4px 11px; "
        "border-radius: 7px; border: 1px solid #38BDF8; }"
        "QPushButton:hover { background: #0369A1; }"));
    connect(elemToolbarBtn_, &QPushButton::clicked, this, &Mol3DWorkbenchWindow::onShowBuilderPalette);
    hbFlow->addWidget(elemToolbarBtn_);

    auto makeQuickModeBtn = [&](const QString& text, const QString& tip, bool checkable, auto slotFn) {
        auto* btn = new QPushButton(text, topHeaderBar_);
        btn->setCheckable(checkable);
        btn->setToolTip(tip);
        connect(btn, &QPushButton::clicked, this, slotFn);
        hbFlow->addWidget(btn);
        return btn;
    };
    headerInquireBtn_ = makeQuickModeBtn(trUi("查看"), trUi("查看/测量模式 (快捷键 I)：旋转视角并点击 1~4 个原子测量几何参数"), true, [this]() {
        setActiveToolMode(Mol3DToolMode::ViewAndInquire);
    });
    headerBuildBtn_ = makeQuickModeBtn(trUi("构建"), trUi("3D 片段拼接构建模式 (快捷键 B)：点击目标原子拼接当前选定的元素或基团"), true, [this]() {
        setActiveToolMode(Mol3DToolMode::BuildSplice);
    });
    headerLassoBtn_ = makeQuickModeBtn(trUi("套索"), trUi("套索大范围框选原子 (快捷键 L)"), true, [this]() {
        setActiveToolMode(Mol3DToolMode::LassoSelect);
    });
    headerDeleteBtn_ = makeQuickModeBtn(trUi("删除"), trUi("删除原子或化学键模式 (快捷键 D)"), true, [this]() {
        setActiveToolMode(Mol3DToolMode::DeleteAtomBond);
    });
    makeQuickModeBtn(trUi("力场优化"), trUi("UFF-Conj3D 快速三维力场几何优化 (快捷键 ⌘U)"), false, &Mol3DWorkbenchWindow::onClean3DUff);

    // VMD-Inspired Representation, GPU Material, Coloring & Backdrop Quick Controls (each individually wrappable!)
    auto configureCompactCombo = [](QComboBox* cb, int minChars, const QString& tip) {
        cb->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        cb->setMinimumContentsLength(minChars);
        cb->setToolTip(tip);
    };

    repCombo_ = new QComboBox(topHeaderBar_);
    populateRepresentationCombo(repCombo_);
    configureCompactCombo(repCombo_, 8, trUi("3D 分子显示方式（球棍 / VMD CPK / 甘草棒 / VDW / 线框 / VMD 细线 / 管状）"));
    hbFlow->addWidget(repCombo_);

    surfaceMatCombo_ = new QComboBox(topHeaderBar_);
    populateSurfaceMaterialCombo(surfaceMatCombo_);
    configureCompactCombo(surfaceMatCombo_, 8, trUi("Vulkan GPU 表面材质预设（含 VMD 经典 AOChalky、AOShiny、Goodsell 描边、BrushedMetal、Glass 菲涅耳玻璃等）"));
    hbFlow->addWidget(surfaceMatCombo_);

    coloringMethodCombo_ = new QComboBox(topHeaderBar_);
    populateColoringMethodCombo(coloringMethodCombo_);
    configureCompactCombo(coloringMethodCombo_, 8, trUi("原子着色方案（CPK 元素默认 / VMD 经典青碳 / 部分电荷 / 原子序号渐变 / 分子片段）"));
    hbFlow->addWidget(coloringMethodCombo_);

    themeCombo_ = new QComboBox(topHeaderBar_);
    populateThemeCombo(themeCombo_);
    configureCompactCombo(themeCombo_, 5, trUi("3D 视口背景与光照氛围"));
    hbFlow->addWidget(themeCombo_);

    auto* renderStudioBtn = new QPushButton(trUi("材质与 CPK…"), topHeaderBar_);
    renderStudioBtn->setToolTip(trUi("打开 VMD 风格渲染与 GPU 材质工作室：实时调节 CPK 球体/键半径、AO 环境光遮蔽、光泽度、菲涅耳玻璃与深度雾化"));
    connect(renderStudioBtn, &QPushButton::clicked, this, &Mol3DWorkbenchWindow::onToggleRenderMaterialDialog);
    hbFlow->addWidget(renderStudioBtn);

    connect(repCombo_, &QComboBox::currentIndexChanged, this, [this]() {
        if (updatingRenderUi_) return;
        setRepresentation(static_cast<gpu3d::Mol3DRepresentation>(repCombo_->currentData().toInt()));
    });
    connect(surfaceMatCombo_, &QComboBox::currentIndexChanged, this, [this]() {
        if (updatingRenderUi_) return;
        setSurfaceMaterial(static_cast<gpu3d::Mol3DSurfaceMaterial>(surfaceMatCombo_->currentData().toInt()));
    });
    connect(coloringMethodCombo_, &QComboBox::currentIndexChanged, this, [this]() {
        if (updatingRenderUi_) return;
        setColoringMethod(static_cast<gpu3d::Mol3DColoringMethod>(coloringMethodCombo_->currentData().toInt()));
    });
    connect(themeCombo_, &QComboBox::currentIndexChanged, this, [this]() {
        if (updatingRenderUi_) return;
        viewOpts_.material = static_cast<gpu3d::Mol3DMaterialPreset>(themeCombo_->currentData().toInt());
        if (viewOpts_.surfaceMaterial != gpu3d::Mol3DSurfaceMaterial::Custom) {
            viewOpts_.customMaterial = gpu3d::Mol3DCustomMaterialParams::forPreset(viewOpts_.surfaceMaterial, viewOpts_.material);
        }
        syncRenderMaterialControlsFromOptions();
        refreshPeriodicTableTileColors();
        requestMainViewportUpdate();
        requestFragViewportUpdate();
    });

    // Dipole, Orbitals/ESP, Analysis/Spectra, QM Inputs, Colors (individually wrappable!)
    dipoleHeaderBtn_ = new QPushButton(trUi("偶极矩 μ"), topHeaderBar_);
    dipoleHeaderBtn_->setCheckable(true);
    dipoleHeaderBtn_->setToolTip(dipShowAct->toolTip());
    connect(dipoleHeaderBtn_, &QPushButton::toggled, dipShowAct, &QAction::setChecked);
    hbFlow->addWidget(dipoleHeaderBtn_);

    auto addHeaderBtn = [&](const QString& text, const QString& tip, auto slotFn) {
        auto* btn = new QPushButton(text, topHeaderBar_);
        if (!tip.isEmpty()) btn->setToolTip(tip);
        connect(btn, &QPushButton::clicked, this, slotFn);
        hbFlow->addWidget(btn);
        return btn;
    };
    addHeaderBtn(trUi("轨道/电子云"), trUi("打开 Vulkan GPU 波函数、分子轨道与静电势渲染浮窗"),
                 &Mol3DWorkbenchWindow::onToggleOrbitalPalette);
    addHeaderBtn(trUi("曲线/振动/光谱"), trUi("打开 Opt 收敛曲线、IRC 反应路径、振动虚频调节与 IR/UV-Vis/ECD 光谱窗口"),
                 [this]() { onOpenAnalysisAndSpectraWindow(-1); });
    addHeaderBtn(QStringLiteral(".gjf"), trUi("生成 Gaussian 输入文件 (.gjf)"),
                 &Mol3DWorkbenchWindow::onOpenGaussianInputGenerator);
    addHeaderBtn(QStringLiteral(".inp"), trUi("生成 ORCA 输入文件 (.inp)"),
                 &Mol3DWorkbenchWindow::onOpenOrcaInputGenerator);
    addHeaderBtn(trUi("颜色…"), trUi("自定义 3D 原子标签文字颜色与各元素渲染配色"),
                 &Mol3DWorkbenchWindow::onOpenColorPreferencesDialog);

    auto* barScroll = new StudioBarScrollArea(topHeaderBar_);
    barScroll->setMaximumHeight(118);
    barScroll->setStyleSheet(QStringLiteral("QScrollArea { background: #1E293B; border: none; }"));
    barScroll->verticalScrollBar()->setStyleSheet(QStringLiteral(
        "QScrollBar:vertical { width: 7px; margin: 0; background: #1E293B; }"
        "QScrollBar::handle:vertical { background: #475569; border-radius: 3px; min-height: 16px; }"
        "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }"));
    topHeaderScrollWrap_ = barScroll;
}

QWidget* Mol3DWorkbenchWindow::makeFloatingWindowPinHeader(QDialog* dlg,
                                                           const QString& subtitle,
                                                           QToolButton** outPinBtn) {
    auto* bar = new QWidget(dlg);
    bar->setObjectName(QStringLiteral("mol3dFloatingPinBar"));
    bar->setStyleSheet(QStringLiteral(
        "#mol3dFloatingPinBar { background: #F8FAFC; border: 1px solid #E2E8F0; border-radius: 7px; }"
        "#mol3dFloatingPinBar QLabel { color: #475569; font-size: 11px; border: none; background: transparent; }"
        "#mol3dFloatingPinBar QToolButton { background: #FFFFFF; color: #334155; border: 1px solid #CBD5E1; "
        "border-radius: 6px; padding: 2px 8px; font-size: 11px; font-weight: 600; }"
        "#mol3dFloatingPinBar QToolButton:hover { border-color: #0284C7; color: #0284C7; }"
        "#mol3dFloatingPinBar QToolButton:checked { background: #E0F2FE; color: #0369A1; border-color: #0284C7; }"));
    auto* lay = new QHBoxLayout(bar);
    lay->setContentsMargins(6, 3, 6, 3);
    lay->setSpacing(6);

    auto* pinBtn = new QToolButton(bar);
    pinBtn->setCheckable(true);
    pinBtn->setChecked(false);
    pinBtn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    pinBtn->setIcon(makePinIcon(false));
    pinBtn->setIconSize(QSize(15, 15));
    pinBtn->setText(trUi("置顶窗口"));
    pinBtn->setToolTip(trUi("切换浮窗是否始终置顶：默认关闭，点击 3D 主窗口时本浮窗将自动智能下沉，不遮挡画布"));
    connect(pinBtn, &QToolButton::toggled, this, [this, dlg, pinBtn](bool pinned) {
        pinBtn->setIcon(makePinIcon(pinned));
        pinBtn->setText(pinned ? trUi("已置顶") : trUi("置顶窗口"));
        setFloatingWindowPinned(dlg, pinned);
    });
    lay->addWidget(pinBtn);

    auto* subLbl = new ElidedLabel(subtitle, bar);
    lay->addWidget(subLbl, 1);

    if (outPinBtn) *outPinBtn = pinBtn;
    return bar;
}

void Mol3DWorkbenchWindow::setFloatingWindowPinned(QDialog* dlg, bool pinned) {
    if (!dlg) return;
    const bool currentlyPinned = dlg->windowFlags().testFlag(Qt::WindowStaysOnTopHint);
    const QRect savedGeo = dlg->geometry();
    const bool wasVisible = dlg->isVisible();
    if (currentlyPinned != pinned) {
        dlg->setWindowFlag(Qt::WindowStaysOnTopHint, pinned);
    }
    // Setting transientParent when pinned makes Pin work on Qt 6.2 Wayland xdg-shell (where WindowStaysOnTopHint alone
    // is ignored by the compositor), while clearing it on unpin ensures true auto-sinking peer stacking everywhere!
    dlg->winId();
    if (QWindow* wh = dlg->windowHandle()) {
        if (pinned) {
            winId();
            wh->setTransientParent(windowHandle());
        } else {
            wh->setTransientParent(nullptr);
        }
    }
    if (wasVisible && currentlyPinned != pinned) {
        dlg->show();
        if (savedGeo.isValid() && savedGeo.width() > 60 && savedGeo.height() > 60) {
            dlg->setGeometry(savedGeo);
        }
        dlg->raise();
    }
}

uint64_t Mol3DWorkbenchWindow::pushPeerModalLock(QWidget* exceptWindow) {
    const uint64_t id = nextPeerModalLockId_++;
    activePeerModalLocks_.push_back({id, QPointer<QWidget>(exceptWindow)});
    syncPeerModalLockStates();
    return id;
}

void Mol3DWorkbenchWindow::popPeerModalLock(uint64_t lockId) {
    activePeerModalLocks_.erase(
        std::remove_if(activePeerModalLocks_.begin(), activePeerModalLocks_.end(),
                       [lockId](const PeerModalLockEntry& e) { return e.id == lockId; }),
        activePeerModalLocks_.end());
    syncPeerModalLockStates();
}

void Mol3DWorkbenchWindow::syncPeerModalLockStates() {
    savedPeerPreLockStates_.erase(
        std::remove_if(savedPeerPreLockStates_.begin(), savedPeerPreLockStates_.end(),
                       [](const auto& kv) { return kv.first.isNull(); }),
        savedPeerPreLockStates_.end());

    for (QDialog* peer : floatingToolWindows()) {
        if (!peer) continue;
        bool shouldLock = false;
        for (const auto& entry : activePeerModalLocks_) {
            if (entry.exceptWindow.data() != peer) {
                shouldLock = true;
                break;
            }
        }
        auto it = std::find_if(savedPeerPreLockStates_.begin(), savedPeerPreLockStates_.end(),
                               [peer](const auto& kv) { return kv.first.data() == peer; });
        if (shouldLock) {
            if (it == savedPeerPreLockStates_.end()) {
                savedPeerPreLockStates_.push_back(
                    {QPointer<QDialog>(peer),
                     PeerSavedVisualState{peer->isEnabled(), peer->windowFlags().testFlag(Qt::WindowStaysOnTopHint)}});
            }
            peer->setEnabled(false);
            if (peer->windowFlags().testFlag(Qt::WindowStaysOnTopHint)) {
                setFloatingWindowPinned(peer, false);
            }
        } else if (it != savedPeerPreLockStates_.end()) {
            const PeerSavedVisualState saved = it->second;
            savedPeerPreLockStates_.erase(it);
            peer->setEnabled(saved.wasEnabled);
            if (saved.wasPinned) {
                setFloatingWindowPinned(peer, true);
            }
        }
    }
}

mol3d::Mol3DDocument Mol3DWorkbenchWindow::displayedDocumentForInteraction() const {
    mol3d::Mol3DDocument shown = doc_;
    if (previewOverridePositions_.has_value() && previewOverridePositions_->size() == shown.atoms.size()) {
        shown.applyPositions(*previewOverridePositions_);
    }
    if (viewOpts_.activeNormalModeIndex >= 0 &&
        size_t(viewOpts_.activeNormalModeIndex) < shown.normalModes.size() &&
        shown.normalModes[size_t(viewOpts_.activeNormalModeIndex)].displacements.size() == shown.atoms.size()) {
        const auto& mode = shown.normalModes[size_t(viewOpts_.activeNormalModeIndex)];
        const double dispFactor = viewOpts_.normalModeAmplitudeAng * std::sin(viewOpts_.normalModePhaseRad);
        if (std::abs(dispFactor) > 1e-12) {
            for (size_t i = 0; i < shown.atoms.size(); ++i) {
                shown.atoms[i].pos += mode.displacements[i] * dispFactor;
            }
        }
    }
    return shown;
}

void Mol3DWorkbenchWindow::advanceMetadataMutationEpoch() {
    ++docMutationEpoch_;
    if (activeWfn_ && activeWfn_->attachment.attached && !activeWfn_->attachment.staleDueToGeometryEdit) {
        activeWfn_->attachment.attachedAtMutationEpoch = docMutationEpoch_;
    }
    if (analysisDialog_) {
        analysisDialog_->notifyDocumentEpochChanged(docMutationEpoch_);
    }
}

void Mol3DWorkbenchWindow::openColorPreferencesForOwner(QWidget* owner) {
    QWidget* actualOwner = owner ? owner : static_cast<QWidget*>(this);
    const uint64_t lockId = pushPeerModalLock(actualOwner);
    Mol3DColorPrefsWidget::execDialog(actualOwner, viewOpts_.material);
    popPeerModalLock(lockId);
    refreshPeriodicTableTileColors();
    requestMainViewportUpdate();
    requestFragViewportUpdate();
}

void Mol3DWorkbenchWindow::positionFloatingWindowSmart(QDialog* dlg, const QPoint& preferredOffset) {
    if (!dlg) return;
    QPoint pos = mapToGlobal(preferredOffset);
    QScreen* scr = screen() ? screen() : QGuiApplication::primaryScreen();
    if (scr) {
        const QRect avail = scr->availableGeometry();
        const QSize sz = dlg->size().boundedTo(QSize(int(avail.width() * 0.94), int(avail.height() * 0.92)));
        if (sz != dlg->size()) dlg->resize(sz);
        const int maxX = std::max(avail.left(), avail.right() - dlg->width() + 1);
        const int maxY = std::max(avail.top(), avail.bottom() - dlg->height() + 1);
        pos.setX(std::clamp(pos.x(), avail.left(), maxX));
        pos.setY(std::clamp(pos.y(), avail.top(), maxY));
    }
    dlg->move(pos);
}

bool Mol3DWorkbenchWindow::isToolboxPinned() const {
    return builderFloatingDialog_ && builderFloatingDialog_->windowFlags().testFlag(Qt::WindowStaysOnTopHint);
}

void Mol3DWorkbenchWindow::setToolboxPinned(bool pinned) {
    if (builderPinBtn_) {
        builderPinBtn_->setChecked(pinned);
    } else if (builderFloatingDialog_) {
        setFloatingWindowPinned(builderFloatingDialog_.data(), pinned);
    }
}

void Mol3DWorkbenchWindow::buildFloatingPalettesAndPlayerBar() {
    // ========================================================================
    // 1. Unified Floating Toolbox: Adaptive Resizable Peer Window (Auto-Sinks unless Pinned!)
    //    4x4 Rounded-Square Icon Grid + Adaptive Periodic Table + GV6 Visual Fragment Strip + Fragments + SmartSlide + H/Bq
    // ========================================================================
    builderFloatingDialog_ = new QDialog(nullptr, Qt::Window);
    builderFloatingDialog_->setWindowTitle(trUi("3D 建模与内坐标统一工具箱 — JChemDraft 2.0"));
    builderFloatingDialog_->setMinimumSize(360, 420);
    if (QScreen* scr = QGuiApplication::primaryScreen()) {
        const QSize avail = scr->availableGeometry().size();
        builderFloatingDialog_->resize(QSize(640, 740).boundedTo(QSize(int(avail.width() * 0.90), int(avail.height() * 0.90))));
    } else {
        builderFloatingDialog_->resize(640, 740);
    }
    auto* bRoot = new QVBoxLayout(builderFloatingDialog_);
    bRoot->setContentsMargins(8, 8, 8, 8);
    bRoot->setSpacing(6);

    bRoot->addWidget(makeFloatingWindowPinHeader(
        builderFloatingDialog_.data(),
        trUi("点击主 3D 视口时自动智能下沉；可自由拖拽四边自适应缩放"),
        &builderPinBtn_));

    auto* bSplitter = new QSplitter(Qt::Vertical, builderFloatingDialog_);
    bSplitter->setChildrenCollapsible(false);

    auto* bScroll = new QScrollArea(bSplitter);
    bScroll->setFrameShape(QFrame::NoFrame);
    bScroll->setWidgetResizable(true);
    bScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);

    auto* bUpper = new QWidget(bScroll);
    auto* bUpperLay = new QVBoxLayout(bUpper);
    bUpperLay->setContentsMargins(0, 0, 2, 0);
    bUpperLay->setSpacing(6);

    // Top 4x4 Rounded-Square Vector-Icon Tool Grid
    struct TileDef {
        int iconId;
        const char* titleZh;
        const char* tipZh;
    };
    const TileDef kTileDefs[16] = {
        {0,  "查看/测量", "观察视角与几何测量 (快捷键 I)：依次点击 1~4 个原子测量坐标/键长/键角/二面角"},
        {1,  "套索框选",  "套索大范围框选原子 (快捷键 L)：在 3D 窗口按住左键画圈即可一次性批量选中圈内所有原子"},
        {2,  "套索减选",  "套索大范围减选原子 (快捷键 Shift+L)：在 3D 窗口画圈即可一次性大范围取消选中圈内原子"},
        {3,  "全选/清空", "一键全选所有可见原子 (⌘A)；若已全选则一键清空选区 (Esc)"},
        {4,  "元素构建",  "元素周期表与常见价态建模 (快捷键 B)：选择任意元素 (Z=1..118/Bq/X) 进行无价态限制拼接"},
        {5,  "环与基团",  "环与常用官能团库：选定金色连接点 (Link Point) 后低位阻拼接至目标原子"},
        {6,  "键长/键级", "内坐标键长与任意键级调节 (SmartSlide)：选中 2 个原子实时滑动微调键长或成键/断键"},
        {7,  "角/二面角", "内坐标键角与二面角微调 (SmartSlide)：选中 3 个或 4 个原子实时滑动调节键角 θ / 二面角 φ"},
        {8,  "智能加氢",  "加氢辅助工具：点击立即补齐标准价态氢（冻结重原子骨架），并在下方展开 +1 无限制追氢与规整氢选项"},
        {9,  "去氢工具",  "去氢辅助工具：点击删除选中范围内的氢原子（未选中时删除全分子所有氢，支持 ⌘Z 撤销）"},
        {10, "鬼原子 Bq", "鬼原子 Bq 与虚原子 X 工具：点击进入 Bq 探针放置模式，并在下方展开 NICS(0)/NICS(1)/BSSE 快捷操作"},
        {11, "删原子/键", "删除原子或化学键模式 (快捷键 D)：点击任意原子或化学键即可删除"},
        {12, "力场优化",  "UFF-Conj3D 快速三维力场几何优化 (快捷键 ⌘U)"},
        {13, "点群对称",  "分子点群对称性自动识别与精确对称化 (Symmetrize)"},
        {14, "构建分子簇","构建显式微溶剂化壳层或多聚体分子簇 (Cluster Builder)…"},
        {15, "三维坐标表","打开笛卡尔 XYZ 与内坐标 Z-Matrix 实时识别与双向编辑器…"}
    };

    auto* iconGridWrap = new QWidget(bUpper);
    auto* iconGrid = new QGridLayout(iconGridWrap);
    iconGrid->setContentsMargins(0, 0, 0, 0);
    iconGrid->setSpacing(5);
    builderGridButtons_.clear();
    builderGridButtons_.reserve(16);
    for (int c = 0; c < 4; ++c) iconGrid->setColumnStretch(c, 1);
    for (int i = 0; i < 16; ++i) {
        auto* btn = new QToolButton(iconGridWrap);
        btn->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
        btn->setIcon(makeBuilderGridTileIcon(kTileDefs[i].iconId));
        btn->setIconSize(QSize(24, 24));
        btn->setText(trUi(kTileDefs[i].titleZh));
        btn->setToolTip(trUi(kTileDefs[i].tipZh));
        btn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        btn->setMinimumSize(62, 50);
        btn->setMaximumHeight(64);
        iconGrid->addWidget(btn, i / 4, i % 4);
        builderGridButtons_.push_back(btn);
    }
    bUpperLay->addWidget(iconGridWrap);

    // Adaptive Wrapping Quick Selection Strip directly beneath the 4x4 grid
    auto* selBar = new QWidget(bUpper);
    selBar->setObjectName(QStringLiteral("mol3dSelBar"));
    selBar->setStyleSheet(QStringLiteral(
        "#mol3dSelBar { background: #F1F5F9; border: 1px solid #CBD5E1; border-radius: 7px; }"
        "#mol3dSelBar QLabel { border: none; color: #0F172A; font-weight: 700; padding: 2px 4px; background: transparent; }"
        "#mol3dSelBar QPushButton { background: #FFFFFF; color: #0F172A; border: 1px solid #94A3B8; "
        "border-radius: 5px; padding: 2px 8px; font-weight: 600; }"
        "#mol3dSelBar QPushButton:hover { background: #E0F2FE; border-color: #0284C7; }"));
    auto* selOuter = new QVBoxLayout(selBar);
    selOuter->setContentsMargins(8, 4, 8, 4);
    selOuter->setSpacing(0);
    auto* selLay = new FlowLayout();
    selLay->setSpacing(5);
    selectionCountBadge_ = new QLabel(trUi("已选 0 个原子"), selBar);
    auto* selAllQuickBtn = new QPushButton(trUi("全选 (⌘A)"), selBar);
    auto* selInvQuickBtn = new QPushButton(trUi("反选"), selBar);
    auto* selClrQuickBtn = new QPushButton(trUi("清空选区 (Esc)"), selBar);
    deleteSelectedBtn_ = new QPushButton(trUi("删除所选"), selBar);
    deleteSelectedBtn_->setEnabled(false);
    selLay->addWidget(selectionCountBadge_);
    selLay->addWidget(selAllQuickBtn);
    selLay->addWidget(selInvQuickBtn);
    selLay->addWidget(selClrQuickBtn);
    selLay->addWidget(deleteSelectedBtn_);
    selOuter->addLayout(selLay);
    bUpperLay->addWidget(selBar);

    connect(selAllQuickBtn, &QPushButton::clicked, this, &Mol3DWorkbenchWindow::onSelectAllAtoms);
    connect(selInvQuickBtn, &QPushButton::clicked, this, &Mol3DWorkbenchWindow::onInvertAtomSelection);
    connect(selClrQuickBtn, &QPushButton::clicked, this, &Mol3DWorkbenchWindow::onClearAtomSelection);
    connect(deleteSelectedBtn_, &QPushButton::clicked, this, &Mol3DWorkbenchWindow::onDeleteSelection);

    // Contextual Lower Deck (`builderDeckStack_`: 0=Periodic Table, 1=Rings/R-Groups, 2=SmartSlide, 3=H & Ghost Bq)
    builderDeckStack_ = new QStackedWidget(bUpper);

    // --- Deck 0: Adaptive 18-Column Periodic Table (Z = 1..118 + Bq + X) + Visual Coordination Fragment Strip ---
    auto* elemTab = new QWidget(builderDeckStack_);
    auto* elemLay = new QVBoxLayout(elemTab);
    elemLay->setContentsMargins(2, 2, 2, 2);
    elemLay->setSpacing(5);

    auto* ptGrid = new QGridLayout();
    ptGrid->setSpacing(2);
    for (int c = 0; c < 18; ++c) ptGrid->setColumnStretch(c, 1);
    periodicTableElemButtons_.clear();
    periodicTableElemButtons_.reserve(118);
    for (int z = 1; z <= 118; ++z) {
        const auto& el = mol3d::elementInfo3D(z);
        auto [r, c] = periodicTableCellForZ(z);
        auto* btn = new QPushButton(QString::fromLatin1(el.symbol), elemTab);
        btn->setMinimumSize(18, 21);
        btn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        btn->setToolTip(QStringLiteral("Z=%1 %2 (%3 u)").arg(z).arg(QLatin1String(el.symbol)).arg(el.atomicMass, 0, 'f', 3));
        connect(btn, &QPushButton::clicked, this, [this, z]() {
            const bool asBasisGhost = builderBasisGhostCheck_ && builderBasisGhostCheck_->isChecked();
            onSelectElementForBuilder(z, asBasisGhost);
            setActiveToolMode(Mol3DToolMode::BuildSplice);
        });
        ptGrid->addWidget(btn, r, c);
        periodicTableElemButtons_.push_back({z, btn});
    }

    periodicBqBtn_ = new QPushButton(trUi("Bq 鬼原子"), elemTab);
    periodicBqBtn_->setMinimumHeight(21);
    periodicBqBtn_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    periodicBqBtn_->setToolTip(trUi("纯鬼原子探针 Bq (Z=0，无核电荷/无基组)：用于 NICS(0)/NICS(1) 芳香性磁屏蔽计算"));
    connect(periodicBqBtn_, &QPushButton::clicked, this, [this]() {
        if (builderBasisGhostCheck_) {
            QSignalBlocker sb(builderBasisGhostCheck_);
            builderBasisGhostCheck_->setChecked(false);
        }
        onSelectElementForBuilder(0, true);
        setActiveToolMode(Mol3DToolMode::BuildSplice);
    });
    ptGrid->addWidget(periodicBqBtn_, 0, 4, 1, 3);

    periodicDummyXBtn_ = new QPushButton(trUi("X 虚原子"), elemTab);
    periodicDummyXBtn_->setMinimumHeight(21);
    periodicDummyXBtn_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    periodicDummyXBtn_->setToolTip(trUi("几何虚原子 X (Z=0)：用于茂金属 η⁵ 环心定位或 Z-Matrix 共线辅助参考点"));
    connect(periodicDummyXBtn_, &QPushButton::clicked, this, [this]() {
        if (builderBasisGhostCheck_) {
            QSignalBlocker sb(builderBasisGhostCheck_);
            builderBasisGhostCheck_->setChecked(false);
        }
        onSelectElementForBuilder(0, false);
        setActiveToolMode(Mol3DToolMode::BuildSplice);
    });
    ptGrid->addWidget(periodicDummyXBtn_, 0, 7, 1, 3);
    refreshPeriodicTableTileColors();

    elemLay->addLayout(ptGrid);

    // Visual Coordination Geometry Fragment Strip directly under the Periodic Table
    elemGeomStripTitleLabel_ = new QLabel(trUi("快捷选择元素配位构型:"), elemTab);
    elemGeomStripTitleLabel_->setStyleSheet(QStringLiteral("font-weight: 700; color: #0F172A; font-size: 11px;"));
    elemLay->addWidget(elemGeomStripTitleLabel_);

    elemGeomStripContainer_ = new QWidget(elemTab);
    auto* stripFlow = new FlowLayout();
    stripFlow->setSpacing(4);
    elemGeomStripContainer_->setLayout(stripFlow);
    elemLay->addWidget(elemGeomStripContainer_);

    auto* selHdrWrap = new QWidget(elemTab);
    auto* selHdrFlow = new FlowLayout();
    selHdrFlow->setSpacing(8);
    elemSelectedTitleLabel_ = new QLabel(selHdrWrap);
    elemSelectedTitleLabel_->setStyleSheet(QStringLiteral("font-weight: 700; color: #0284C7;"));
    elemSelectedTitleLabel_->setWordWrap(true);
    builderBasisGhostCheck_ = new QCheckBox(trUi("作为带基组鬼原子 (-Bq / ORCA :，用于 BSSE)"), selHdrWrap);
    connect(builderBasisGhostCheck_, &QCheckBox::toggled, this, [this](bool on) {
        if (builderAtomicNumber_ > 0) {
            onSelectElementForBuilder(builderAtomicNumber_, on);
            setActiveToolMode(Mol3DToolMode::BuildSplice);
        }
    });
    selHdrFlow->addWidget(elemSelectedTitleLabel_);
    selHdrFlow->addWidget(builderBasisGhostCheck_);
    selHdrWrap->setLayout(selHdrFlow);
    elemLay->addWidget(selHdrWrap);

    elemValenceHintLabel_ = new QLabel(elemTab);
    elemValenceHintLabel_->setWordWrap(true);
    elemValenceHintLabel_->setStyleSheet(QStringLiteral(
        "background: #EFF6FF; color: #0F172A; border: 1px solid #BFDBFE; padding: 5px 6px; border-radius: 5px;"));
    elemLay->addWidget(elemValenceHintLabel_);

    auto* geomForm = new QFormLayout();
    geomForm->setRowWrapPolicy(QFormLayout::WrapLongRows);
    geomForm->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    coordGeomCombo_ = new QComboBox(elemTab);
    coordGeomCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    coordGeomCombo_->setMinimumContentsLength(10);
    builderBondOrderCombo_ = new QComboBox(elemTab);
    builderBondOrderCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    builderBondOrderCombo_->setMinimumContentsLength(10);
    builderBondOrderCombo_->addItem(trUi("单键 (1.0)"), 1.0);
    builderBondOrderCombo_->addItem(trUi("双键 (2.0)"), 2.0);
    builderBondOrderCombo_->addItem(trUi("三键 (3.0)"), 3.0);
    builderBondOrderCombo_->addItem(trUi("芳香共轭键 (1.5)"), 1.5);
    builderBondOrderCombo_->addItem(trUi("过渡态半键 / 配位键 (0.5)"), 0.5);
    builderBondOrderCombo_->addItem(trUi("无键独立放置 (0.0)"), 0.0);

    builderSplicePolicyCombo_ = new QComboBox(elemTab);
    builderSplicePolicyCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    builderSplicePolicyCombo_->setMinimumContentsLength(10);
    builderSplicePolicyCombo_->addItem(trUi("智能拼接：优先替换端基 H，无 H 自动低位阻追加 (不限价态)"), 0);
    builderSplicePolicyCombo_->addItem(trUi("直接追加新配体：保留现有全部 H (高配位 / 过渡态建模)"), 1);
    builderSplicePolicyCombo_->addItem(trUi("原位替换元素：仅更改所点击原子的元素或鬼原子类型"), 2);

    geomForm->addRow(trUi("配位构型:"), coordGeomCombo_);
    geomForm->addRow(trUi("连接键级:"), builderBondOrderCombo_);
    geomForm->addRow(trUi("建模策略:"), builderSplicePolicyCombo_);
    elemLay->addLayout(geomForm);
    builderDeckStack_->addWidget(elemTab); // Deck 0

    // --- Deck 1: Rings & Functional R-Groups ---
    auto* fragTab = new QWidget(builderDeckStack_);
    auto* fragLay = new QVBoxLayout(fragTab);
    fragLay->setContentsMargins(2, 2, 2, 2);
    fragmentListWidget_ = new QListWidget(fragTab);
    for (const auto& bf : fragmentLibrary_) {
        QString label = (xdc::i18n::current() == xdc::i18n::Language::Chinese)
            ? QStringLiteral("%1  (%2)").arg(QString::fromStdString(bf.nameZh), QString::fromStdString(bf.nameEn))
            : QString::fromStdString(bf.nameEn);
        fragmentListWidget_->addItem(label);
    }
    fragLay->addWidget(fragmentListWidget_);
    builderDeckStack_->addWidget(fragTab); // Deck 1

    // --- Deck 2: Merged Internal Coordinate SmartSlide (Bond / Angle / Dihedral + Unrestricted Bond Order) ---
    auto* smDeck = new QGroupBox(trUi("内坐标微调滑块与任意键级设定 (SmartSlide)"), builderDeckStack_);
    auto* smLay = new QVBoxLayout(smDeck);
    smLay->setContentsMargins(8, 8, 8, 8);
    smLay->setSpacing(7);
    smartSlideTitleLabel_ = new QLabel(
        trUi("在主视口依次点击选中 2 个(键长/成键)、3 个(键角) 或 4 个(二面角) 原子以激活微调滑块"), smDeck);
    smartSlideTitleLabel_->setWordWrap(true);
    smartSlideTitleLabel_->setStyleSheet(QStringLiteral(
        "background: #EFF6FF; color: #0F172A; border: 1px solid #BFDBFE; padding: 6px; border-radius: 5px; font-weight: 600;"));
    smLay->addWidget(smartSlideTitleLabel_);

    auto* smRow1 = new QHBoxLayout();
    smartSlider_ = new QSlider(Qt::Horizontal, smDeck);
    smartSpin_ = new QDoubleSpinBox(smDeck);
    smartSpin_->setDecimals(3);
    smRow1->addWidget(smartSlider_, 1);
    smRow1->addWidget(smartSpin_);
    smLay->addLayout(smRow1);

    auto* smForm = new QFormLayout();
    smForm->setRowWrapPolicy(QFormLayout::WrapLongRows);
    smForm->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    policyACombo_ = new QComboBox(smDeck);
    policyBCombo_ = new QComboBox(smDeck);
    for (QComboBox* cb : {policyACombo_, policyBCombo_}) {
        cb->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        cb->setMinimumContentsLength(10);
        cb->addItem(trUi("随基团整体移动 (Move Group)"), int(mol3d::InternalMovePolicy::MoveGroup));
        cb->addItem(trUi("仅移动该原子 (Move Atom)"), int(mol3d::InternalMovePolicy::MoveSingleAtom));
        cb->addItem(trUi("固定不动 (Fixed)"), int(mol3d::InternalMovePolicy::Fixed));
    }
    policyACombo_->setCurrentIndex(2);
    policyBCombo_->setCurrentIndex(0);

    smartBondOrderCombo_ = new QComboBox(smDeck);
    smartBondOrderCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    smartBondOrderCombo_->setMinimumContentsLength(10);
    smartBondOrderCombo_->addItem(trUi("保持当前成键状态"), -1.0);
    smartBondOrderCombo_->addItem(trUi("0.0 断开 / 删除化学键"), 0.0);
    smartBondOrderCombo_->addItem(trUi("0.5 配位键 / 过渡态半键"), 0.5);
    smartBondOrderCombo_->addItem(trUi("1.0 单键 (不限价态)"), 1.0);
    smartBondOrderCombo_->addItem(trUi("1.5 芳香共轭键"), 1.5);
    smartBondOrderCombo_->addItem(trUi("2.0 双键 (不限价态)"), 2.0);
    smartBondOrderCombo_->addItem(trUi("3.0 三键 (不限价态)"), 3.0);

    smForm->addRow(trUi("首端策略:"), policyACombo_);
    smForm->addRow(trUi("末端策略:"), policyBCombo_);
    smForm->addRow(trUi("成键/键级:"), smartBondOrderCombo_);
    smLay->addLayout(smForm);
    smLay->addStretch(1);
    builderDeckStack_->addWidget(smDeck); // Deck 2

    // --- Deck 3: Hydrogen & Ghost `Bq` / NICS / BSSE Auxiliary Modeling Deck ---
    auto* auxDeck = new QGroupBox(trUi("加氢、去氢与鬼原子 Bq / NICS / BSSE 专项工具"), builderDeckStack_);
    auto* auxGrid = new QGridLayout(auxDeck);
    auxGrid->setContentsMargins(8, 8, 8, 8);
    auxGrid->setSpacing(6);
    auxGrid->setColumnStretch(0, 1);
    auxGrid->setColumnStretch(1, 1);
    auto addAuxBtn = [&](int r, int c, const QString& text, auto slotFn) {
        auto* btn = new QPushButton(text, auxDeck);
        btn->setMinimumHeight(30);
        btn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        connect(btn, &QPushButton::clicked, this, slotFn);
        auxGrid->addWidget(btn, r, c);
    };
    addAuxBtn(0, 0, trUi("智能补齐标准价态氢 (冻结重原子)"), &Mol3DWorkbenchWindow::onAddHydrogensValenceFill);
    addAuxBtn(0, 1, trUi("在选中原子无限制追加 +1 个氢"), &Mol3DWorkbenchWindow::onAppendSingleHydrogenUnrestricted);
    addAuxBtn(1, 0, trUi("仅优化规整氢原子空间位置"), &Mol3DWorkbenchWindow::onCleanHydrogensOnly);
    addAuxBtn(1, 1, trUi("删除选中原子上的氢原子"), &Mol3DWorkbenchWindow::onRemoveSelectedHydrogens);
    addAuxBtn(2, 0, trUi("一键删除全分子所有氢原子"), &Mol3DWorkbenchWindow::onRemoveAllHydrogens);
    addAuxBtn(2, 1, trUi("切换至纯鬼原子 Bq 点击放置模式"), &Mol3DWorkbenchWindow::onActivateGhostBqBuildMode);
    addAuxBtn(3, 0, trUi("在几何中心放置 Bq — NICS(0) 环心"), &Mol3DWorkbenchWindow::onPlaceGhostBqAtCentroid);
    addAuxBtn(3, 1, trUi("在环法向 ±1.0 Å 放置双 Bq — NICS(1)"), &Mol3DWorkbenchWindow::onPlaceGhostBqNormal1A);
    addAuxBtn(4, 0, trUi("自定义环法向距离放置 Bq — NICS(d)…"), &Mol3DWorkbenchWindow::onPlaceGhostBqCustomNormal);
    addAuxBtn(4, 1, trUi("在几何中心放置几何虚原子 X (环心)"), &Mol3DWorkbenchWindow::onPlaceDummyXAtCentroid);
    auto* bsseToggleBtn = new QPushButton(trUi("将选中实原子 ⇄ 切换为带基组鬼原子 (-Bq / ORCA :，用于 BSSE)"), auxDeck);
    bsseToggleBtn->setMinimumHeight(30);
    connect(bsseToggleBtn, &QPushButton::clicked, this, &Mol3DWorkbenchWindow::onToggleBasisGhostOnSelection);
    auxGrid->addWidget(bsseToggleBtn, 5, 0, 1, 2);
    auxGrid->setRowStretch(6, 1);
    builderDeckStack_->addWidget(auxDeck); // Deck 3

    bUpperLay->addWidget(builderDeckStack_, 1);
    bScroll->setWidget(bUpper);

    // Fragment 3D Link-Point Preview Small Viewport (kept at a fixed layout parent for macOS Metal/Vulkan safety!)
    auto* previewGroup = new QGroupBox(trUi("片段 3D 连接点预览小窗 (点击任意原子指定金色连接点 Link Point)"), bSplitter);
    previewGroupWidget_ = previewGroup;
    auto* prevLay = new QVBoxLayout(previewGroup);
    prevLay->setContentsMargins(4, 4, 4, 4);
    prevLay->setSpacing(4);
    fragViewportContainer_ = createViewportContainer(false, previewGroup);
    prevLay->addWidget(fragViewportContainer_, 1);
    linkPointBadgeLabel_ = new QLabel(previewGroup);
    linkPointBadgeLabel_->setWordWrap(true);
    linkPointBadgeLabel_->setStyleSheet(QStringLiteral("color: #D97706; font-weight: 600;"));
    prevLay->addWidget(linkPointBadgeLabel_);

    bSplitter->addWidget(bScroll);
    bSplitter->addWidget(previewGroup);
    bSplitter->setStretchFactor(0, 7);
    bSplitter->setStretchFactor(1, 3);
    bSplitter->setSizes({490, 195});
    bRoot->addWidget(bSplitter, 1);

    // Wire 4x4 Grid Tile Actions
    connect(builderGridButtons_[0], &QToolButton::clicked, this, [this]() {
        setActiveToolMode(Mol3DToolMode::ViewAndInquire);
        switchBuilderDeck(2);
    });
    connect(builderGridButtons_[1], &QToolButton::clicked, this, [this]() {
        setActiveToolMode(Mol3DToolMode::LassoSelect);
        statusBar()->showMessage(trUi("套索框选模式：在 3D 视口按住左键画圈即可大范围选中圈内原子（点击空白处清空选区）"), 4000);
    });
    connect(builderGridButtons_[2], &QToolButton::clicked, this, [this]() {
        setActiveToolMode(Mol3DToolMode::LassoDeselect);
        statusBar()->showMessage(trUi("套索减选模式：在 3D 视口按住左键画圈即可大范围取消选中圈内原子"), 4000);
    });
    connect(builderGridButtons_[3], &QToolButton::clicked, this, [this]() {
        std::unordered_set<int> selSet(viewOpts_.selectedAtoms.begin(), viewOpts_.selectedAtoms.end());
        size_t visCount = 0;
        for (size_t i = 0; i < doc_.atoms.size(); ++i) {
            if (gpu3d::Mol3DSceneBatchBuilder::isAtomVisible(doc_.atoms[i], int(i), viewOpts_.showHydrogens, &selSet)) {
                ++visCount;
            }
        }
        if (visCount > 0 && viewOpts_.selectedAtoms.size() >= visCount) {
            onClearAtomSelection();
        } else {
            onSelectAllAtoms();
        }
    });
    connect(builderGridButtons_[4], &QToolButton::clicked, this, [this]() {
        if (builderAtomicNumber_ == 0 && builderIsGhostCenter_) {
            onSelectElementForBuilder(6, false);
        } else if (builderUsingLibraryFragment_) {
            onSelectElementForBuilder(builderAtomicNumber_, builderIsGhostCenter_);
        }
        switchBuilderDeck(0);
        setActiveToolMode(Mol3DToolMode::BuildSplice);
    });
    connect(builderGridButtons_[5], &QToolButton::clicked, this, [this]() {
        switchBuilderDeck(1);
        if (fragmentListWidget_ && fragmentListWidget_->count() > 0) {
            int row = std::max(0, fragmentListWidget_->currentRow());
            fragmentListWidget_->setCurrentRow(row);
            onBuilderLibraryItemClicked(row);
        }
        setActiveToolMode(Mol3DToolMode::BuildSplice);
    });
    connect(builderGridButtons_[6], &QToolButton::clicked, this, [this]() {
        setActiveToolMode(Mol3DToolMode::ViewAndInquire);
        switchBuilderDeck(2);
    });
    connect(builderGridButtons_[7], &QToolButton::clicked, this, [this]() {
        setActiveToolMode(Mol3DToolMode::ViewAndInquire);
        switchBuilderDeck(2);
    });
    connect(builderGridButtons_[8], &QToolButton::clicked, this, [this]() {
        switchBuilderDeck(3);
        onAddHydrogensValenceFill();
    });
    connect(builderGridButtons_[9], &QToolButton::clicked, this, [this]() {
        switchBuilderDeck(3);
        if (!viewOpts_.selectedAtoms.empty()) {
            onRemoveSelectedHydrogens();
        } else {
            onRemoveAllHydrogens();
        }
    });
    connect(builderGridButtons_[10], &QToolButton::clicked, this, [this]() {
        switchBuilderDeck(3);
        onActivateGhostBqBuildMode();
    });
    connect(builderGridButtons_[11], &QToolButton::clicked, this, [this]() {
        setActiveToolMode(Mol3DToolMode::DeleteAtomBond);
        statusBar()->showMessage(trUi("删除模式：点击任意原子或化学键即可删除（也可套索框选后按 Delete 批量删除）"), 4000);
    });
    connect(builderGridButtons_[12], &QToolButton::clicked, this, &Mol3DWorkbenchWindow::onClean3DUff);
    connect(builderGridButtons_[13], &QToolButton::clicked, this, &Mol3DWorkbenchWindow::onSymmetrizeStructure);
    connect(builderGridButtons_[14], &QToolButton::clicked, this, &Mol3DWorkbenchWindow::onOpenClusterBuilderDialog);
    connect(builderGridButtons_[15], &QToolButton::clicked, this, &Mol3DWorkbenchWindow::onToggleCoordinateEditor);

    connect(coordGeomCombo_, &QComboBox::currentIndexChanged, this, &Mol3DWorkbenchWindow::onBuilderCoordGeomChanged);
    connect(builderBondOrderCombo_, &QComboBox::currentIndexChanged, this, [this]() {
        if (builderUsingLibraryFragment_) {
            activeFragment_.attachmentBondOrder = builderBondOrderCombo_->currentData().toDouble();
            updateElementToolbarButtonSummary();
        } else {
            rebuildActiveElementBuilderFragment();
        }
    });
    connect(builderSplicePolicyCombo_, &QComboBox::currentIndexChanged, this, [this]() {
        int pol = builderSplicePolicyCombo_->currentData().toInt();
        activeFragment_.preferReplaceTerminalH = (pol == 0);
        activeFragment_.transmuteTargetElementOnly = (pol == 2);
    });
    connect(fragmentListWidget_, &QListWidget::currentRowChanged, this, &Mol3DWorkbenchWindow::onBuilderLibraryItemClicked);
    connect(smartSlider_, &QSlider::sliderPressed, this, &Mol3DWorkbenchWindow::onSmartSliderPressed);
    connect(smartSlider_, &QSlider::valueChanged, this, &Mol3DWorkbenchWindow::onSmartSliderValueChanged);
    connect(smartSpin_, &QDoubleSpinBox::valueChanged, this, &Mol3DWorkbenchWindow::onSmartSpinValueChanged);
    connect(smartBondOrderCombo_, &QComboBox::currentIndexChanged, this, &Mol3DWorkbenchWindow::onSmartBondOrderChanged);

    switchBuilderDeck(0);
    syncBuilderGridHighlights();

    // ========================================================================
    // 3. Floating Window: Live Cartesian (XYZ) & Internal (Z-Matrix) Coordinate Editor
    // ========================================================================
    coordEditorDialog_ = new QDialog(nullptr, Qt::Window);
    coordEditorDialog_->setWindowTitle(trUi("三维坐标实时识别与编辑器 (笛卡尔 XYZ / 内坐标 Z-Matrix) — JChemDraft 2.0"));
    coordEditorDialog_->setMinimumSize(420, 320);
    coordEditorDialog_->resize(720, 500);
    auto* ceLay = new QVBoxLayout(coordEditorDialog_);
    ceLay->setContentsMargins(8, 8, 8, 8);
    ceLay->setSpacing(6);

    ceLay->addWidget(makeFloatingWindowPinHeader(
        coordEditorDialog_.data(),
        trUi("独立窗口：点击 3D 主视口时自动下沉；表格支持自适应拉伸")));

    auto* ceHint = new QLabel(
        trUi("• 视角 vs 真实坐标：普通鼠标拖拽仅改变相机观察视角（下方坐标不变）；按住 Option/Alt 拖拽或直接编辑下表单元格将真实修改分子三维坐标（支持 ⌘Z 撤销）。"),
        coordEditorDialog_);
    ceHint->setWordWrap(true);
    ceHint->setStyleSheet(QStringLiteral(
        "background: #F0FDF4; color: #14532D; border: 1px solid #BBF7D0; padding: 6px; border-radius: 4px;"));
    ceLay->addWidget(ceHint);

    auto* ceBtnsWrap = new QWidget(coordEditorDialog_);
    auto* ceBtns = new FlowLayout();
    ceBtns->setSpacing(5);
    auto* centerBtn = new QPushButton(trUi("质心移至原点 (0,0,0)"), ceBtnsWrap);
    auto* axesBtn = new QPushButton(trUi("对齐主惯性轴"), ceBtnsWrap);
    auto* bakeViewBtn = new QPushButton(trUi("将当前屏幕视角烘焙为真实 XYZ 坐标"), ceBtnsWrap);
    auto* copyCoordsBtn = new QPushButton(trUi("复制当前页坐标文本"), ceBtnsWrap);
    ceBtns->addWidget(centerBtn);
    ceBtns->addWidget(axesBtn);
    ceBtns->addWidget(bakeViewBtn);
    ceBtns->addWidget(copyCoordsBtn);
    ceBtnsWrap->setLayout(ceBtns);
    ceLay->addWidget(ceBtnsWrap);

    auto* coordTabs = new QTabWidget(coordEditorDialog_);
    cartesianTable_ = new QTableWidget(0, 7, coordTabs);
    cartesianTable_->setHorizontalHeaderLabels(
        {trUi("#"), trUi("原子/鬼原子"), trUi("簇号"), trUi("冻结(-1)"), trUi("X (Å)"), trUi("Y (Å)"), trUi("Z (Å)")});
    cartesianTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    coordTabs->addTab(cartesianTable_, trUi("笛卡尔坐标 (Cartesian XYZ)"));

    zMatrixTable_ = new QTableWidget(0, 8, coordTabs);
    zMatrixTable_->setHorizontalHeaderLabels(
        {trUi("#"), trUi("原子"), trUi("键参考 i1"), trUi("键长 R (Å)"),
         trUi("角参考 i2"), trUi("键角 θ (°)"), trUi("二面角参考 i3"), trUi("二面角 φ (°)")});
    zMatrixTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    coordTabs->addTab(zMatrixTable_, trUi("内坐标矩阵 (Internal Z-Matrix)"));
    ceLay->addWidget(coordTabs, 1);

    connect(centerBtn, &QPushButton::clicked, this, &Mol3DWorkbenchWindow::onCenterCoordinatesAtOrigin);
    connect(axesBtn, &QPushButton::clicked, this, &Mol3DWorkbenchWindow::onAlignCoordinatesToPrincipalAxes);
    connect(bakeViewBtn, &QPushButton::clicked, this, &Mol3DWorkbenchWindow::onBakeCameraViewIntoCartesianCoordinates);
    connect(copyCoordsBtn, &QPushButton::clicked, this, [this, coordTabs]() {
        std::string txt = (coordTabs->currentIndex() == 0)
            ? mol3d::QmIo::writeXyzString(doc_)
            : mol3d::QmIo::formatZMatrixString(doc_, true);
        QApplication::clipboard()->setText(QString::fromStdString(txt));
        statusBar()->showMessage(trUi("已复制坐标文本到剪贴板"), 3000);
    });
    connect(cartesianTable_, &QTableWidget::cellChanged, this, &Mol3DWorkbenchWindow::onCartesianTableCellEdited);
    connect(zMatrixTable_, &QTableWidget::cellChanged, this, &Mol3DWorkbenchWindow::onZMatrixTableCellEdited);

    // ========================================================================
    // 4. Floating Window: Wavefunction, Vulkan GPU Orbitals, Electron Cloud & ESP
    // ========================================================================
    orbitalFloatingDialog_ = new QDialog(nullptr, Qt::Window);
    orbitalFloatingDialog_->setWindowTitle(trUi("波函数、分子轨道与电子云密度 (Vulkan GPU) — JChemDraft 2.0"));
    orbitalFloatingDialog_->setMinimumSize(340, 380);
    orbitalFloatingDialog_->resize(450, 580);
    auto* rightLay = new QVBoxLayout(orbitalFloatingDialog_);
    rightLay->setContentsMargins(8, 8, 8, 8);
    rightLay->setSpacing(6);

    rightLay->addWidget(makeFloatingWindowPinHeader(
        orbitalFloatingDialog_.data(),
        trUi("独立窗口：点击 3D 主视口时自动下沉；支持任意拉伸")));

    auto* qmQuickWrap = new QWidget(orbitalFloatingDialog_);
    auto* qmQuickRow = new FlowLayout();
    qmQuickRow->setSpacing(5);
    auto* ehtBtn = new QPushButton(trUi("⚡ 即时 EHT 轨道预览"), qmQuickWrap);
    auto* xtbBtn = new QPushButton(trUi("xTB 优化/轨道…"), qmQuickWrap);
    auto* attachBtn = new QPushButton(trUi("挂载 .fchk/.chk/.gbw…"), qmQuickWrap);
    qmQuickRow->addWidget(ehtBtn);
    qmQuickRow->addWidget(xtbBtn);
    qmQuickRow->addWidget(attachBtn);
    qmQuickWrap->setLayout(qmQuickRow);
    rightLay->addWidget(qmQuickWrap);

    wfnSummaryLabel_ = new QLabel(trUi("当前未加载波函数。可点击“即时 EHT 轨道预览”或挂载 Gaussian/ORCA 波函数检查点文件。"),
                                  orbitalFloatingDialog_);
    wfnSummaryLabel_->setWordWrap(true);
    // Explicit high-contrast dark text on light card so both macOS Dark Mode and Light Mode render crisply!
    wfnSummaryLabel_->setStyleSheet(QStringLiteral(
        "background: #F1F5F9; color: #0F172A; border: 1px solid #CBD5E1; padding: 6px; border-radius: 4px;"));
    rightLay->addWidget(wfnSummaryLabel_);

    gpuComputeBadgeLabel_ = new QLabel(trUi("正在检测 Vulkan 1.2 GPU 轨道计算引擎…"), orbitalFloatingDialog_);
    gpuComputeBadgeLabel_->setWordWrap(true);
    rightLay->addWidget(gpuComputeBadgeLabel_);
    QTimer::singleShot(0, this, [this]() {
        updateIdleGpuComputeBadge();
    });

    auto* surfGroup = new QGroupBox(trUi("等值面、多层电子云与静电势 (ESP) 渲染控制"), orbitalFloatingDialog_);
    auto* surfForm = new QFormLayout(surfGroup);
    surfForm->setRowWrapPolicy(QFormLayout::WrapLongRows);
    surfForm->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

    surfaceModeCombo_ = new QComboBox(surfGroup);
    surfaceModeCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    surfaceModeCombo_->setMinimumContentsLength(12);
    surfaceModeCombo_->addItem(trUi("隐藏体数据等值面 (None)"), int(VolumetricDisplayMode::None));
    surfaceModeCombo_->addItem(trUi("分子轨道双相位面 (MO ±Phase)"), int(VolumetricDisplayMode::MolecularOrbital));
    surfaceModeCombo_->addItem(trUi("总电子云密度等值面 ρ(r)"), int(VolumetricDisplayMode::TotalElectronDensity));
    surfaceModeCombo_->addItem(trUi("多层嵌套半透明电子云 (0.002 / 0.015 / 0.060 a.u.)"), int(VolumetricDisplayMode::MultiShellElectronCloud));
    surfaceModeCombo_->addItem(trUi("自旋密度差等值面 (Spin Density α-β)"), int(VolumetricDisplayMode::SpinDensity));
    surfaceModeCombo_->addItem(trUi("电子密度 + 真实波函数库仑静电势 (Wavefunction ESP)"), int(VolumetricDisplayMode::WavefunctionCoulombEsp));
    surfaceModeCombo_->addItem(trUi("电子密度 + 外部导入 ESP Cube 着色"), int(VolumetricDisplayMode::ImportedEspCube));
    surfaceModeCombo_->addItem(trUi("分子表面 + 原子部分电荷近似电势 (Approx Charge ESP)"), int(VolumetricDisplayMode::ApproxChargePotential));
    surfForm->addRow(trUi("表面模式:"), surfaceModeCombo_);

    auto* isoRow = new QWidget(surfGroup);
    auto* isoLay = new QHBoxLayout(isoRow);
    isoLay->setContentsMargins(0, 0, 0, 0);
    isovalueSpin_ = new QDoubleSpinBox(isoRow);
    isovalueSpin_->setRange(0.0002, 0.5000);
    isovalueSpin_->setDecimals(4);
    isovalueSpin_->setSingleStep(0.0050);
    isovalueSpin_->setValue(0.0400);
    isovalueSpin_->setSuffix(QStringLiteral(" a.u."));

    gridQualityCombo_ = new QComboBox(isoRow);
    gridQualityCombo_->addItem(trUi("流畅 (64³)"), 64);
    gridQualityCombo_->addItem(trUi("精细 (88³)"), 88);
    gridQualityCombo_->addItem(trUi("出版级超清 (116³)"), 116);
    gridQualityCombo_->setCurrentIndex(1);
    isoLay->addWidget(isovalueSpin_);
    isoLay->addWidget(gridQualityCombo_);
    surfForm->addRow(trUi("等值面 / 网格:"), isoRow);

    opacitySlider_ = new QSlider(Qt::Horizontal, surfGroup);
    opacitySlider_->setRange(15, 100);
    opacitySlider_->setValue(74);
    surfForm->addRow(trUi("云面不透明度:"), opacitySlider_);
    rightLay->addWidget(surfGroup);

    homoLumoLabel_ = new QLabel(trUi("前线轨道能隙 (HOMO-LUMO Gap): —"), orbitalFloatingDialog_);
    homoLumoLabel_->setWordWrap(true);
    homoLumoLabel_->setStyleSheet(QStringLiteral(
        "background: #EFF6FF; color: #1E3A8A; border: 1px solid #BFDBFE; padding: 4px 6px; border-radius: 4px; font-weight: 600;"));
    rightLay->addWidget(homoLumoLabel_);

    orbitalTable_ = new QTableWidget(0, 5, orbitalFloatingDialog_);
    orbitalTable_->setHorizontalHeaderLabels({trUi("序号"), trUi("自旋"), trUi("占据数"), trUi("能量 (eV)"), trUi("前线标记")});
    orbitalTable_->horizontalHeader()->setStretchLastSection(true);
    orbitalTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    orbitalTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    rightLay->addWidget(orbitalTable_, 1);

    connect(ehtBtn, &QPushButton::clicked, this, &Mol3DWorkbenchWindow::onComputeBuiltinEhtPreview);
    connect(xtbBtn, &QPushButton::clicked, this, &Mol3DWorkbenchWindow::onRunExternalXtbDialog);
    connect(attachBtn, &QPushButton::clicked, this, &Mol3DWorkbenchWindow::onAttachWavefunctionDialog);
    connect(surfaceModeCombo_, &QComboBox::currentIndexChanged, this, &Mol3DWorkbenchWindow::onSurfaceModeChanged);
    connect(isovalueSpin_, &QDoubleSpinBox::valueChanged, this, &Mol3DWorkbenchWindow::onRecomputeVolumetricSurface);
    connect(gridQualityCombo_, &QComboBox::currentIndexChanged, this, &Mol3DWorkbenchWindow::onRecomputeVolumetricSurface);
    connect(opacitySlider_, &QSlider::valueChanged, this, [this](int val) {
        viewOpts_.surfaceOpacity = float(val) / 100.0f;
        viewOpts_.surfaceTranslucent = (val < 99);
        requestMainViewportUpdate();
    });
    connect(orbitalTable_, &QTableWidget::currentCellChanged, this, [this](int, int, int, int) {
        onOrbitalTableSelectionChanged();
    });

    // ========================================================================
    // 5. Adaptive Wrapping Bottom Trajectory & Vibration Playback Bar
    // ========================================================================
    trajPlayerBar_ = new QWidget(this);
    auto* tpOuter = new QVBoxLayout(trajPlayerBar_);
    tpOuter->setContentsMargins(8, 4, 8, 4);
    tpOuter->setSpacing(0);
    auto* tpFlow = new FlowLayout();
    tpFlow->setSpacing(6);
    tpOuter->addLayout(tpFlow);

    auto* tpTrackGrp = tpFlow->addGroup();
    trajTrackCombo_ = new QComboBox(trajPlayerBar_);
    trajTrackCombo_->addItem(trUi("优化轨迹 Opt"), int(TrajectoryTrackKind::OptimizationSteps));
    trajTrackCombo_->addItem(trUi("反应路径 IRC/扫描"), int(TrajectoryTrackKind::ReactionPath));
    trajTrackCombo_->addItem(trUi("简正振动 Freq"), int(TrajectoryTrackKind::VibrationalMode));

    trajModeCombo_ = new QComboBox(trajPlayerBar_);
    trajModeCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    trajModeCombo_->setMinimumContentsLength(10);
    trajModeCombo_->setVisible(false);
    tpTrackGrp->addWidget(trajTrackCombo_);
    tpTrackGrp->addWidget(trajModeCombo_);

    auto* tpTransportGrp = tpFlow->addGroup();
    auto* tFirstBtn = new QPushButton(QStringLiteral("⏮"), trajPlayerBar_);
    tFirstBtn->setFixedWidth(28);
    auto* tPrevBtn = new QPushButton(QStringLiteral("⏪"), trajPlayerBar_);
    tPrevBtn->setFixedWidth(30);
    trajPlayBtn_ = new QPushButton(trUi("▶ 播放"), trajPlayerBar_);
    trajPlayBtn_->setCheckable(true);
    auto* tNextBtn = new QPushButton(QStringLiteral("⏩"), trajPlayerBar_);
    tNextBtn->setFixedWidth(30);
    auto* tLastBtn = new QPushButton(QStringLiteral("⏭"), trajPlayerBar_);
    tLastBtn->setFixedWidth(28);
    tpTransportGrp->addWidget(tFirstBtn);
    tpTransportGrp->addWidget(tPrevBtn);
    tpTransportGrp->addWidget(trajPlayBtn_);
    tpTransportGrp->addWidget(tNextBtn);
    tpTransportGrp->addWidget(tLastBtn);

    auto* tpSpeedGrp = tpFlow->addGroup();
    trajDirCombo_ = new QComboBox(trajPlayerBar_);
    trajDirCombo_->addItem(trUi("正放 1→N"), 0);
    trajDirCombo_->addItem(trUi("倒放 N→1"), 1);
    trajDirCombo_->addItem(trUi("往返 1↔N"), 2);

    trajLoopCheck_ = new QCheckBox(trUi("循环"), trajPlayerBar_);
    trajLoopCheck_->setChecked(true);

    trajFpsSpin_ = new QSpinBox(trajPlayerBar_);
    trajFpsSpin_->setRange(1, 120);
    trajFpsSpin_->setValue(12);
    trajFpsSpin_->setSuffix(QStringLiteral(" FPS"));

    trajStrideSpin_ = new QSpinBox(trajPlayerBar_);
    trajStrideSpin_->setRange(1, 50);
    trajStrideSpin_->setValue(1);
    trajStrideSpin_->setPrefix(trUi("隔 "));
    trajStrideSpin_->setSuffix(trUi(" 帧"));
    tpSpeedGrp->addWidget(trajDirCombo_);
    tpSpeedGrp->addWidget(trajLoopCheck_);
    tpSpeedGrp->addWidget(trajFpsSpin_);
    tpSpeedGrp->addWidget(trajStrideSpin_);

    trajScrubber_ = new QSlider(Qt::Horizontal, trajPlayerBar_);
    trajScrubber_->setRange(0, 0);
    trajScrubber_->setMinimumWidth(110);
    trajScrubber_->setMaximumWidth(240);

    trajFrameSpin_ = new QSpinBox(trajPlayerBar_);
    trajFrameSpin_->setRange(1, 1);
    trajFrameSpin_->setPrefix(trUi("帧 "));

    trajInfoLabel_ = new ElidedLabel(trUi("无多帧轨迹"), trajPlayerBar_);
    trajInfoLabel_->setMinimumWidth(72);
    trajInfoLabel_->setMaximumWidth(200);

    trajAdoptBtn_ = new QPushButton(trUi("采纳此帧"), trajPlayerBar_);
    trajAdoptBtn_->setToolTip(trUi("将当前轨迹帧采纳为可编辑的当前工作分子结构（支持 ⌘Z 撤销）"));

    auto* tHideBtn = new QPushButton(QStringLiteral("✕"), trajPlayerBar_);
    tHideBtn->setFixedWidth(26);
    tHideBtn->setToolTip(trUi("收起底部播放栏"));

    tpFlow->addWidget(trajScrubber_);
    tpFlow->addWidget(trajFrameSpin_);
    tpFlow->addWidget(trajInfoLabel_);
    tpFlow->addWidget(trajAdoptBtn_);
    tpFlow->addWidget(tHideBtn);
    trajPlayerBar_->setVisible(false);

    connect(trajTrackCombo_, &QComboBox::currentIndexChanged, this, &Mol3DWorkbenchWindow::onTrajectoryTrackChanged);
    connect(trajModeCombo_, &QComboBox::currentIndexChanged, this, [this](int idx) {
        if (updatingTrajUi_) return;
        if (trajTrackCombo_->currentData().toInt() == int(TrajectoryTrackKind::VibrationalMode) && idx >= 0) {
            viewOpts_.activeNormalModeIndex = idx;
            viewOpts_.showNormalModeVectors = true;
            requestMainViewportUpdate();
        }
    });
    connect(trajPlayBtn_, &QPushButton::toggled, this, &Mol3DWorkbenchWindow::onToggleTrajectoryPlay);
    connect(tFirstBtn, &QPushButton::clicked, this, [this]() { applyTrajectoryFramePreview(0); });
    connect(tLastBtn, &QPushButton::clicked, this, [this]() {
        int n = currentTrajectoryFrameCount();
        if (n > 0) applyTrajectoryFramePreview(n - 1);
    });
    connect(tPrevBtn, &QPushButton::clicked, this, &Mol3DWorkbenchWindow::onTrajectoryStepPrev);
    connect(tNextBtn, &QPushButton::clicked, this, &Mol3DWorkbenchWindow::onTrajectoryStepNext);
    connect(trajFpsSpin_, &QSpinBox::valueChanged, this, [this](int fps) {
        int clampedFps = std::clamp(fps, 1, 120);
        int intervalMs = std::max(8, int(std::lround(1000.0 / double(clampedFps))));
        trajTimer_->setInterval(intervalMs);
        modeAnimFps_ = clampedFps;
        if (trajTrackCombo_->currentData().toInt() == int(TrajectoryTrackKind::VibrationalMode)) {
            modeAnimTimer_->setInterval(intervalMs);
        }
    });
    connect(trajScrubber_, &QSlider::valueChanged, this, &Mol3DWorkbenchWindow::onTrajectorySliderChanged);
    connect(trajFrameSpin_, &QSpinBox::valueChanged, this, [this](int val1Based) {
        if (updatingTrajUi_) return;
        applyTrajectoryFramePreview(val1Based - 1);
    });
    connect(trajAdoptBtn_, &QPushButton::clicked, this, &Mol3DWorkbenchWindow::onAdoptCurrentTrajectoryFrame);
    connect(tHideBtn, &QPushButton::clicked, this, [this]() {
        stopAllPlaybackAndAnimation(true);
        trajPlayerBar_->setVisible(false);
    });

    updateSelectionAndSmartSlidePanel();
}

void Mol3DWorkbenchWindow::buildRenderMaterialStudioDialog() {
    renderMaterialDialog_ = new QDialog(nullptr, Qt::Window);
    renderMaterialDialog_->setWindowTitle(trUi("显示方式、CPK 与 Vulkan GPU 材质工作室 (VMD 风格) — JChemDraft 2.0"));
    renderMaterialDialog_->setMinimumSize(340, 380);
    if (QScreen* scr = QGuiApplication::primaryScreen()) {
        const QSize avail = scr->availableGeometry().size();
        renderMaterialDialog_->resize(QSize(430, 660).boundedTo(QSize(int(avail.width() * 0.88), int(avail.height() * 0.90))));
    } else {
        renderMaterialDialog_->resize(430, 660);
    }

    auto* rootLay = new QVBoxLayout(renderMaterialDialog_);
    rootLay->setContentsMargins(8, 8, 8, 8);
    rootLay->setSpacing(6);

    rootLay->addWidget(makeFloatingWindowPinHeader(
        renderMaterialDialog_.data(),
        trUi("全部实时跑在 Vulkan 1.2 GPU 着色器管线中，拖动滑块即时生效")));

    auto* scroll = new QScrollArea(renderMaterialDialog_);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    auto* body = new QWidget(scroll);
    auto* bodyLay = new QVBoxLayout(body);
    bodyLay->setContentsMargins(0, 0, 4, 0);
    bodyLay->setSpacing(8);

    // --- Section 1: VMD Representation, CPK Scale & Coloring ---
    auto* repGroup = new QGroupBox(trUi("显示方式、CPK 几何比例与着色方案"), body);
    auto* repForm = new QFormLayout(repGroup);
    repForm->setRowWrapPolicy(QFormLayout::WrapLongRows);
    repForm->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

    rmRepCombo_ = new QComboBox(repGroup);
    populateRepresentationCombo(rmRepCombo_);
    rmRepCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    rmRepCombo_->setMinimumContentsLength(10);
    repForm->addRow(trUi("绘制方式:"), rmRepCombo_);

    auto* spRow = new QWidget(repGroup);
    auto* spLay = new QHBoxLayout(spRow);
    spLay->setContentsMargins(0, 0, 0, 0);
    rmSphereScaleSlider_ = new QSlider(Qt::Horizontal, spRow);
    rmSphereScaleSlider_->setRange(15, 180);
    rmSphereScaleSlider_->setValue(100);
    rmSphereScaleSpin_ = new QDoubleSpinBox(spRow);
    rmSphereScaleSpin_->setRange(0.15, 1.80);
    rmSphereScaleSpin_->setDecimals(2);
    rmSphereScaleSpin_->setSingleStep(0.05);
    rmSphereScaleSpin_->setValue(1.00);
    spLay->addWidget(rmSphereScaleSlider_, 1);
    spLay->addWidget(rmSphereScaleSpin_);
    repForm->addRow(trUi("原子球比例 (Sphere Scale):"), spRow);

    auto* brRow = new QWidget(repGroup);
    auto* brLay = new QHBoxLayout(brRow);
    brLay->setContentsMargins(0, 0, 0, 0);
    rmBondRadiusSlider_ = new QSlider(Qt::Horizontal, brRow);
    rmBondRadiusSlider_->setRange(25, 220);
    rmBondRadiusSlider_->setValue(100);
    rmBondRadiusSpin_ = new QDoubleSpinBox(brRow);
    rmBondRadiusSpin_->setRange(0.25, 2.20);
    rmBondRadiusSpin_->setDecimals(2);
    rmBondRadiusSpin_->setSingleStep(0.05);
    rmBondRadiusSpin_->setValue(1.00);
    brLay->addWidget(rmBondRadiusSlider_, 1);
    brLay->addWidget(rmBondRadiusSpin_);
    repForm->addRow(trUi("化学键粗细 (Bond Radius):"), brRow);

    auto* optFlowWrap = new QWidget(repGroup);
    auto* optFlow = new FlowLayout();
    optFlow->setSpacing(8);
    rmMultiBondCheck_ = new QCheckBox(trUi("显示多重键"), optFlowWrap);
    rmMultiBondCheck_->setChecked(true);
    rmShowHCheck_ = new QCheckBox(trUi("显示氢原子"), optFlowWrap);
    rmShowHCheck_->setChecked(true);
    rmShowHBondCheck_ = new QCheckBox(trUi("显示氢键"), optFlowWrap);
    rmShowHBondCheck_->setChecked(true);
    optFlow->addWidget(rmMultiBondCheck_);
    optFlow->addWidget(rmShowHCheck_);
    optFlow->addWidget(rmShowHBondCheck_);
    optFlowWrap->setLayout(optFlow);
    repForm->addRow(optFlowWrap);

    auto* colRow = new QWidget(repGroup);
    auto* colLay = new QHBoxLayout(colRow);
    colLay->setContentsMargins(0, 0, 0, 0);
    rmColorCombo_ = new QComboBox(colRow);
    populateColoringMethodCombo(rmColorCombo_);
    rmColorCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    rmColorCombo_->setMinimumContentsLength(10);
    auto* customColBtn = new QPushButton(trUi("调色…"), colRow);
    connect(customColBtn, &QPushButton::clicked, this, [this]() {
        openColorPreferencesForOwner(renderMaterialDialog_.data());
    });
    colLay->addWidget(rmColorCombo_, 1);
    colLay->addWidget(customColBtn);
    repForm->addRow(trUi("着色方式:"), colRow);
    bodyLay->addWidget(repGroup);

    // --- Section 2: VMD GPU Surface Material Presets & Real-Time Shader Properties ---
    auto* matGroup = new QGroupBox(trUi("Vulkan GPU 材质预设与实时着色器参数 (VMD Material)"), body);
    auto* matForm = new QFormLayout(matGroup);
    matForm->setRowWrapPolicy(QFormLayout::WrapLongRows);
    matForm->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

    rmMaterialCombo_ = new QComboBox(matGroup);
    populateSurfaceMaterialCombo(rmMaterialCombo_);
    rmMaterialCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    rmMaterialCombo_->setMinimumContentsLength(12);
    matForm->addRow(trUi("材质预设:"), rmMaterialCombo_);

    rmShadingModeCombo_ = new QComboBox(matGroup);
    rmShadingModeCombo_->addItem(trUi("Blinn-Phong 物理光照"), 0);
    rmShadingModeCombo_->addItem(trUi("Goodsell 扁平分子插画描边"), 1);
    rmShadingModeCombo_->addItem(trUi("Edgy 菲涅耳边缘轮廓光"), 2);
    matForm->addRow(trUi("着色模型:"), rmShadingModeCombo_);

    auto addPercentSlider = [&](QFormLayout* fl, const QString& label, int minV, int maxV, int initV,
                                QSlider*& outSlider, QLabel*& outVal) {
        auto* w = new QWidget(matGroup);
        auto* h = new QHBoxLayout(w);
        h->setContentsMargins(0, 0, 0, 0);
        outSlider = new QSlider(Qt::Horizontal, w);
        outSlider->setRange(minV, maxV);
        outSlider->setValue(initV);
        outVal = new QLabel(w);
        outVal->setMinimumWidth(42);
        outVal->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        h->addWidget(outSlider, 1);
        h->addWidget(outVal);
        fl->addRow(label, w);
    };

    addPercentSlider(matForm, trUi("环境光 (Ambient):"), 0, 100, 36, rmAmbientSlider_, rmAmbientVal_);
    addPercentSlider(matForm, trUi("漫反射 (Diffuse):"), 0, 120, 78, rmDiffuseSlider_, rmDiffuseVal_);
    addPercentSlider(matForm, trUi("镜面高光 (Specular):"), 0, 120, 32, rmSpecularSlider_, rmSpecularVal_);
    addPercentSlider(matForm, trUi("光泽度 (Shininess):"), 2, 160, 40, rmShininessSlider_, rmShininessVal_);
    addPercentSlider(matForm, trUi("金属感 (Metallic):"), 0, 100, 0, rmMetallicSlider_, rmMetallicVal_);
    addPercentSlider(matForm, trUi("GPU 环境光遮蔽 (AO):"), 0, 100, 0, rmAoSlider_, rmAoVal_);
    addPercentSlider(matForm, trUi("轮廓/边缘光 (Outline):"), 0, 400, 0, rmOutlineSlider_, rmOutlineVal_);
    addPercentSlider(matForm, trUi("轮廓宽度 (Outline Width):"), 5, 100, 90, rmOutlineWidthSlider_, rmOutlineWidthVal_);
    addPercentSlider(matForm, trUi("不透明度 (Opacity):"), 10, 100, 100, rmOpacitySlider_, rmOpacityVal_);

    rmFresnelGlassCheck_ = new QCheckBox(trUi("启用菲涅耳角度折射玻璃透明 (VMD Glass)"), matGroup);
    matForm->addRow(rmFresnelGlassCheck_);
    bodyLay->addWidget(matGroup);

    // --- Section 3: Backdrop, Depth Cueing Fog & Key Light ---
    auto* sceneGroup = new QGroupBox(trUi("背景氛围、深度雾化 (Depth Cueing) 与主光源方向"), body);
    auto* sceneForm = new QFormLayout(sceneGroup);
    sceneForm->setRowWrapPolicy(QFormLayout::WrapLongRows);
    sceneForm->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

    rmThemeCombo_ = new QComboBox(sceneGroup);
    populateThemeCombo(rmThemeCombo_);
    sceneForm->addRow(trUi("视口背景主题:"), rmThemeCombo_);

    addPercentSlider(sceneForm, trUi("深度雾化 (Depth Fog):"), 0, 100, 0, rmFogSlider_, rmFogVal_);
    addPercentSlider(sceneForm, trUi("主光源方位角 (Azimuth):"), -180, 180, 30, rmLightAzimuthSlider_, rmLightAzimuthVal_);
    addPercentSlider(sceneForm, trUi("主光源仰角 (Elevation):"), -60, 85, 34, rmLightElevSlider_, rmLightElevVal_);

    auto* resetMatBtn = new QPushButton(trUi("恢复默认渲染与材质参数"), sceneGroup);
    sceneForm->addRow(resetMatBtn);
    bodyLay->addWidget(sceneGroup);
    bodyLay->addStretch(1);

    scroll->setWidget(body);
    rootLay->addWidget(scroll, 1);

    // --- Wire VMD Studio Controls ---
    connect(rmRepCombo_, &QComboBox::currentIndexChanged, this, [this]() {
        if (updatingRenderUi_) return;
        setRepresentation(static_cast<gpu3d::Mol3DRepresentation>(rmRepCombo_->currentData().toInt()));
    });
    connect(rmColorCombo_, &QComboBox::currentIndexChanged, this, [this]() {
        if (updatingRenderUi_) return;
        setColoringMethod(static_cast<gpu3d::Mol3DColoringMethod>(rmColorCombo_->currentData().toInt()));
    });
    connect(rmMaterialCombo_, &QComboBox::currentIndexChanged, this, [this]() {
        if (updatingRenderUi_) return;
        setSurfaceMaterial(static_cast<gpu3d::Mol3DSurfaceMaterial>(rmMaterialCombo_->currentData().toInt()));
    });
    connect(rmThemeCombo_, &QComboBox::currentIndexChanged, this, [this]() {
        if (updatingRenderUi_) return;
        viewOpts_.material = static_cast<gpu3d::Mol3DMaterialPreset>(rmThemeCombo_->currentData().toInt());
        if (viewOpts_.surfaceMaterial != gpu3d::Mol3DSurfaceMaterial::Custom) {
            viewOpts_.customMaterial = gpu3d::Mol3DCustomMaterialParams::forPreset(viewOpts_.surfaceMaterial, viewOpts_.material);
        }
        syncRenderMaterialControlsFromOptions();
        refreshPeriodicTableTileColors();
        requestMainViewportUpdate();
        requestFragViewportUpdate();
    });

    connect(rmSphereScaleSlider_, &QSlider::valueChanged, this, [this](int v) {
        if (updatingRenderUi_) return;
        setSphereAndBondScale(float(v) / 100.0f, viewOpts_.bondRadiusScale);
    });
    connect(rmSphereScaleSpin_, &QDoubleSpinBox::valueChanged, this, [this](double v) {
        if (updatingRenderUi_) return;
        setSphereAndBondScale(float(v), viewOpts_.bondRadiusScale);
    });
    connect(rmBondRadiusSlider_, &QSlider::valueChanged, this, [this](int v) {
        if (updatingRenderUi_) return;
        setSphereAndBondScale(viewOpts_.sphereScale, float(v) / 100.0f);
    });
    connect(rmBondRadiusSpin_, &QDoubleSpinBox::valueChanged, this, [this](double v) {
        if (updatingRenderUi_) return;
        setSphereAndBondScale(viewOpts_.sphereScale, float(v));
    });
    connect(rmMultiBondCheck_, &QCheckBox::toggled, this, [this](bool on) {
        if (updatingRenderUi_) return;
        viewOpts_.showMultipleBonds = on;
        requestMainViewportUpdate();
    });
    connect(rmShowHCheck_, &QCheckBox::toggled, this, [this](bool on) {
        if (updatingRenderUi_) return;
        viewOpts_.showHydrogens = on;
        requestMainViewportUpdate();
    });
    connect(rmShowHBondCheck_, &QCheckBox::toggled, this, [this](bool on) {
        if (updatingRenderUi_) return;
        viewOpts_.showHydrogenBonds = on;
        if (actShowHydrogenBonds_) {
            QSignalBlocker sb(actShowHydrogenBonds_);
            actShowHydrogenBonds_->setChecked(on);
        }
        requestMainViewportUpdate();
    });

    auto connectCustomSlider = [&](QSlider* s) {
        connect(s, &QSlider::valueChanged, this, [this]() {
            if (updatingRenderUi_) return;
            applyCustomMaterialFromSliders();
        });
    };
    connectCustomSlider(rmAmbientSlider_);
    connectCustomSlider(rmDiffuseSlider_);
    connectCustomSlider(rmSpecularSlider_);
    connectCustomSlider(rmShininessSlider_);
    connectCustomSlider(rmMetallicSlider_);
    connectCustomSlider(rmAoSlider_);
    connectCustomSlider(rmOutlineSlider_);
    connectCustomSlider(rmOutlineWidthSlider_);
    connectCustomSlider(rmOpacitySlider_);
    connect(rmFresnelGlassCheck_, &QCheckBox::toggled, this, [this]() {
        if (updatingRenderUi_) return;
        applyCustomMaterialFromSliders();
    });
    connect(rmShadingModeCombo_, &QComboBox::currentIndexChanged, this, [this]() {
        if (updatingRenderUi_) return;
        applyCustomMaterialFromSliders();
    });

    connect(rmFogSlider_, &QSlider::valueChanged, this, [this](int v) {
        if (updatingRenderUi_) return;
        viewOpts_.depthFogStrength = float(v) / 100.0f;
        if (rmFogVal_) rmFogVal_->setText(QString::number(viewOpts_.depthFogStrength, 'f', 2));
        requestMainViewportUpdate();
    });
    auto updateLight = [this]() {
        if (updatingRenderUi_) return;
        viewOpts_.useCustomLightDir = true;
        viewOpts_.lightAzimuthDeg = float(rmLightAzimuthSlider_->value());
        viewOpts_.lightElevationDeg = float(rmLightElevSlider_->value());
        if (rmLightAzimuthVal_) rmLightAzimuthVal_->setText(QStringLiteral("%1°").arg(rmLightAzimuthSlider_->value()));
        if (rmLightElevVal_) rmLightElevVal_->setText(QStringLiteral("%1°").arg(rmLightElevSlider_->value()));
        requestMainViewportUpdate();
    };
    connect(rmLightAzimuthSlider_, &QSlider::valueChanged, this, updateLight);
    connect(rmLightElevSlider_, &QSlider::valueChanged, this, updateLight);

    connect(resetMatBtn, &QPushButton::clicked, this, [this]() {
        viewOpts_.representation = gpu3d::Mol3DRepresentation::BallAndStick;
        viewOpts_.surfaceMaterial = gpu3d::Mol3DSurfaceMaterial::ThemeDefault;
        viewOpts_.customMaterial = gpu3d::Mol3DCustomMaterialParams::forPreset(
            viewOpts_.surfaceMaterial, viewOpts_.material);
        viewOpts_.coloringMethod = gpu3d::Mol3DColoringMethod::ElementCpk;
        viewOpts_.colorByPartialCharge = false;
        viewOpts_.sphereScale = 1.0f;
        viewOpts_.bondRadiusScale = 1.0f;
        viewOpts_.showMultipleBonds = true;
        viewOpts_.showHydrogens = true;
        viewOpts_.showHydrogenBonds = true;
        viewOpts_.depthFogStrength = 0.0f;
        viewOpts_.useCustomLightDir = false;
        viewOpts_.lightAzimuthDeg = 30.0f;
        viewOpts_.lightElevationDeg = 34.0f;
        syncRenderMaterialControlsFromOptions();
        requestMainViewportUpdate();
        requestFragViewportUpdate();
    });
}

void Mol3DWorkbenchWindow::setRepresentation(gpu3d::Mol3DRepresentation rep) {
    viewOpts_.representation = rep;
    // In VMD CPK / Licorice, default clean appearance while preserving user slider customization
    syncRenderMaterialControlsFromOptions();
    requestMainViewportUpdate();
}

void Mol3DWorkbenchWindow::setSurfaceMaterial(gpu3d::Mol3DSurfaceMaterial mat) {
    viewOpts_.surfaceMaterial = mat;
    if (mat != gpu3d::Mol3DSurfaceMaterial::Custom) {
        viewOpts_.customMaterial = gpu3d::Mol3DCustomMaterialParams::forPreset(mat, viewOpts_.material);
    }
    syncRenderMaterialControlsFromOptions();
    requestMainViewportUpdate();
}

void Mol3DWorkbenchWindow::setColoringMethod(gpu3d::Mol3DColoringMethod method) {
    viewOpts_.coloringMethod = method;
    viewOpts_.colorByPartialCharge = (method == gpu3d::Mol3DColoringMethod::PartialCharge);
    syncRenderMaterialControlsFromOptions();
    requestMainViewportUpdate();
    requestFragViewportUpdate();
}

void Mol3DWorkbenchWindow::setSphereAndBondScale(float sphereScale, float bondRadiusScale) {
    viewOpts_.sphereScale = std::clamp(sphereScale, 0.15f, 1.80f);
    viewOpts_.bondRadiusScale = std::clamp(bondRadiusScale, 0.25f, 2.20f);
    syncRenderMaterialControlsFromOptions();
    requestMainViewportUpdate();
}

void Mol3DWorkbenchWindow::applyCustomMaterialFromSliders() {
    // Copy the active preset's non-slider parameters (e.g. silhouetteStrength, rimStrength) before entering Custom mode
    // so moving a single slider never abruptly changes unrelated shading channels!
    if (viewOpts_.surfaceMaterial != gpu3d::Mol3DSurfaceMaterial::Custom) {
        viewOpts_.customMaterial = gpu3d::Mol3DCustomMaterialParams::forPreset(
            viewOpts_.surfaceMaterial, viewOpts_.material);
        viewOpts_.surfaceMaterial = gpu3d::Mol3DSurfaceMaterial::Custom;
    }
    auto& cm = viewOpts_.customMaterial;
    cm.ambient = float(rmAmbientSlider_->value()) / 100.0f;
    cm.diffuse = float(rmDiffuseSlider_->value()) / 100.0f;
    cm.specular = float(rmSpecularSlider_->value()) / 100.0f;
    cm.shininess = float(rmShininessSlider_->value());
    cm.metallic = float(rmMetallicSlider_->value()) / 100.0f;
    cm.aoStrength = float(rmAoSlider_->value()) / 100.0f;
    cm.outlineStrength = float(rmOutlineSlider_->value()) / 100.0f;
    cm.outlineWidth = float(rmOutlineWidthSlider_->value()) / 100.0f;
    cm.opacity = float(rmOpacitySlider_->value()) / 100.0f;
    cm.fresnelGlass = rmFresnelGlassCheck_->isChecked();
    cm.shadingMode = rmShadingModeCombo_->currentData().toInt();
    syncRenderMaterialControlsFromOptions();
    requestMainViewportUpdate();
}

void Mol3DWorkbenchWindow::syncRenderMaterialControlsFromOptions() {
    updatingRenderUi_ = true;
    auto selectComboByData = [](QComboBox* cb, int val) {
        if (!cb) return;
        int idx = cb->findData(val);
        if (idx >= 0) cb->setCurrentIndex(idx);
    };
    selectComboByData(repCombo_, int(viewOpts_.representation));
    selectComboByData(rmRepCombo_, int(viewOpts_.representation));
    selectComboByData(surfaceMatCombo_, int(viewOpts_.surfaceMaterial));
    selectComboByData(rmMaterialCombo_, int(viewOpts_.surfaceMaterial));
    selectComboByData(coloringMethodCombo_, int(viewOpts_.coloringMethod));
    selectComboByData(rmColorCombo_, int(viewOpts_.coloringMethod));
    selectComboByData(themeCombo_, int(viewOpts_.material));
    selectComboByData(rmThemeCombo_, int(viewOpts_.material));

    if (actColorByPartialCharge_) {
        QSignalBlocker sb(actColorByPartialCharge_);
        actColorByPartialCharge_->setChecked(viewOpts_.colorByPartialCharge);
    }
    if (actShowHydrogenBonds_) {
        QSignalBlocker sb(actShowHydrogenBonds_);
        actShowHydrogenBonds_->setChecked(viewOpts_.showHydrogenBonds);
    }

    if (rmSphereScaleSlider_) rmSphereScaleSlider_->setValue(int(std::lround(viewOpts_.sphereScale * 100.0f)));
    if (rmSphereScaleSpin_) rmSphereScaleSpin_->setValue(double(viewOpts_.sphereScale));
    if (rmBondRadiusSlider_) rmBondRadiusSlider_->setValue(int(std::lround(viewOpts_.bondRadiusScale * 100.0f)));
    if (rmBondRadiusSpin_) rmBondRadiusSpin_->setValue(double(viewOpts_.bondRadiusScale));
    if (rmMultiBondCheck_) rmMultiBondCheck_->setChecked(viewOpts_.showMultipleBonds);
    if (rmShowHCheck_) rmShowHCheck_->setChecked(viewOpts_.showHydrogens);
    if (rmShowHBondCheck_) rmShowHBondCheck_->setChecked(viewOpts_.showHydrogenBonds);

    const gpu3d::Mol3DCustomMaterialParams p = (viewOpts_.surfaceMaterial == gpu3d::Mol3DSurfaceMaterial::Custom)
        ? viewOpts_.customMaterial
        : gpu3d::Mol3DCustomMaterialParams::forPreset(viewOpts_.surfaceMaterial, viewOpts_.material);

    auto setSliderAndLabel = [](QSlider* sl, QLabel* lb, int val, const QString& txt) {
        if (sl) sl->setValue(val);
        if (lb) lb->setText(txt);
    };
    setSliderAndLabel(rmAmbientSlider_, rmAmbientVal_, int(std::lround(p.ambient * 100.0f)), QString::number(p.ambient, 'f', 2));
    setSliderAndLabel(rmDiffuseSlider_, rmDiffuseVal_, int(std::lround(p.diffuse * 100.0f)), QString::number(p.diffuse, 'f', 2));
    setSliderAndLabel(rmSpecularSlider_, rmSpecularVal_, int(std::lround(p.specular * 100.0f)), QString::number(p.specular, 'f', 2));
    setSliderAndLabel(rmShininessSlider_, rmShininessVal_, int(std::lround(p.shininess)), QString::number(int(std::lround(p.shininess))));
    setSliderAndLabel(rmMetallicSlider_, rmMetallicVal_, int(std::lround(p.metallic * 100.0f)), QString::number(p.metallic, 'f', 2));
    setSliderAndLabel(rmAoSlider_, rmAoVal_, int(std::lround(p.aoStrength * 100.0f)), QString::number(p.aoStrength, 'f', 2));
    setSliderAndLabel(rmOutlineSlider_, rmOutlineVal_, int(std::lround(p.outlineStrength * 100.0f)), QString::number(p.outlineStrength, 'f', 2));
    setSliderAndLabel(rmOutlineWidthSlider_, rmOutlineWidthVal_, int(std::lround(p.outlineWidth * 100.0f)), QString::number(p.outlineWidth, 'f', 2));
    setSliderAndLabel(rmOpacitySlider_, rmOpacityVal_, int(std::lround(p.opacity * 100.0f)), QString::number(p.opacity, 'f', 2));
    if (rmFresnelGlassCheck_) rmFresnelGlassCheck_->setChecked(p.fresnelGlass);
    selectComboByData(rmShadingModeCombo_, p.shadingMode);

    setSliderAndLabel(rmFogSlider_, rmFogVal_, int(std::lround(viewOpts_.depthFogStrength * 100.0f)), QString::number(viewOpts_.depthFogStrength, 'f', 2));
    setSliderAndLabel(rmLightAzimuthSlider_, rmLightAzimuthVal_, int(std::lround(viewOpts_.lightAzimuthDeg)),
                      QStringLiteral("%1°").arg(int(std::lround(viewOpts_.lightAzimuthDeg))));
    setSliderAndLabel(rmLightElevSlider_, rmLightElevVal_, int(std::lround(viewOpts_.lightElevationDeg)),
                      QStringLiteral("%1°").arg(int(std::lround(viewOpts_.lightElevationDeg))));
    updatingRenderUi_ = false;
}

void Mol3DWorkbenchWindow::rebuildElementGeometryStrip() {
    if (!elemGeomStripContainer_) return;
    auto* lay = elemGeomStripContainer_->layout();
    if (!lay) return;
    while (QLayoutItem* item = lay->takeAt(0)) {
        if (QWidget* w = item->widget()) {
            w->hide();
            w->deleteLater();
        }
        delete item;
    }
    elemGeomStripButtons_.clear();

    QString sym;
    if (builderAtomicNumber_ <= 0) {
        sym = builderIsGhostCenter_ ? QStringLiteral("Bq") : QStringLiteral("X");
    } else {
        sym = QString::fromLatin1(mol3d::elementInfo3D(builderAtomicNumber_).symbol);
    }
    if (elemGeomStripTitleLabel_) {
        elemGeomStripTitleLabel_->setText(trUi("选择 %1 配位片段:").arg(sym));
    }

    const bool isZh = (xdc::i18n::current() == xdc::i18n::Language::Chinese);
    const auto& allPresets = mol3d::Builder3DOps::allCoordinationGeometries();
    const auto common = mol3d::Builder3DOps::commonGeometriesForElement(builderAtomicNumber_);

    for (const auto& g : common) {
        QString lbl;
        for (const auto& pr : allPresets) {
            if (pr.geometry == g) {
                lbl = isZh ? QString::fromStdString(pr.displayNameZh) : QString::fromStdString(pr.displayNameEn);
                break;
            }
        }
        auto* btn = new QToolButton(elemGeomStripContainer_);
        btn->setToolButtonStyle(Qt::ToolButtonIconOnly);
        btn->setIcon(makeCoordGeometryIcon(sym, g));
        btn->setIconSize(QSize(62, 34));
        btn->setMinimumSize(68, 40);
        btn->setToolTip(lbl);
        connect(btn, &QToolButton::clicked, this, [this, g]() {
            if (coordGeomCombo_) {
                int idx = coordGeomCombo_->findData(int(g));
                if (idx >= 0) {
                    QSignalBlocker sb(coordGeomCombo_);
                    coordGeomCombo_->setCurrentIndex(idx);
                }
            }
            // Always apply the selected geometry and enter BuildSplice even if `g` was already selected (e.g. switching from Delete)!
            onBuilderCoordGeomChanged(0);
        });
        lay->addWidget(btn);
        elemGeomStripButtons_.push_back({g, btn});
    }
    syncElementGeometryStripHighlight();
}

void Mol3DWorkbenchWindow::syncElementGeometryStripHighlight() {
    if (!coordGeomCombo_) return;
    const auto activeGeom = static_cast<mol3d::ElementCoordGeometry>(coordGeomCombo_->currentData().toInt());
    const QString kNormal = QStringLiteral(
        "QToolButton { background: #FFFFFF; border: 1px solid #CBD5E1; border-radius: 6px; padding: 2px; }"
        "QToolButton:hover { background: #F0F9FF; border: 1.5px solid #38BDF8; }");
    const QString kActive = QStringLiteral(
        "QToolButton { background: #E0F2FE; border: 2px solid #0284C7; border-radius: 6px; padding: 2px; }");
    for (const auto& [g, btn] : elemGeomStripButtons_) {
        if (btn) btn->setStyleSheet((!builderUsingLibraryFragment_ && g == activeGeom) ? kActive : kNormal);
    }
}

void Mol3DWorkbenchWindow::clearTransientGeometryPreview(bool updateViewport) {
    if (previewOverridePositions_.has_value()) {
        previewOverridePositions_.reset();
        if (updateViewport) requestMainViewportUpdate();
    }
}

void Mol3DWorkbenchWindow::setActiveToolMode(Mol3DToolMode mode) {
    toolMode_ = mode;
    if (mode != Mol3DToolMode::LassoSelect && mode != Mol3DToolMode::LassoDeselect) {
        if (!viewOpts_.lassoLogicalPoints.empty()) {
            viewOpts_.lassoLogicalPoints.clear();
            requestMainViewportUpdate();
        }
    }
    syncBuilderGridHighlights();
}

void Mol3DWorkbenchWindow::switchBuilderDeck(int deckIndex) {
    if (!builderDeckStack_) return;
    int clamped = std::clamp(deckIndex, 0, builderDeckStack_->count() - 1);
    builderDeckStack_->setCurrentIndex(clamped);
    if (previewGroupWidget_) {
        const bool showPreview = (clamped == 0 || clamped == 1);
        previewGroupWidget_->setVisible(showPreview);
        if (showPreview) requestFragViewportUpdate();
    }
    syncBuilderGridHighlights();
}

void Mol3DWorkbenchWindow::syncBuilderGridHighlights() {
    if (builderGridButtons_.size() < 16) return;
    const int deck = builderDeckStack_ ? builderDeckStack_->currentIndex() : 0;
    const QString kNormalStyle = QStringLiteral(
        "QToolButton { background: #F8FAFC; color: #0F172A; border: 1px solid #CBD5E1; "
        "border-radius: 10px; font-size: 11px; font-weight: 600; padding: 4px 2px; }"
        "QToolButton:hover { background: #EFF6FF; border: 1.5px solid #38BDF8; }");
    const QString kActiveStyle = QStringLiteral(
        "QToolButton { background: #E0F2FE; color: #0369A1; border: 2px solid #0284C7; "
        "border-radius: 10px; font-size: 11px; font-weight: 700; padding: 4px 2px; }");
    const QString kActiveRedStyle = QStringLiteral(
        "QToolButton { background: #FEE2E2; color: #B91C1C; border: 2px solid #DC2626; "
        "border-radius: 10px; font-size: 11px; font-weight: 700; padding: 4px 2px; }");

    for (int i = 0; i < 16; ++i) {
        bool active = false;
        bool redTone = false;
        if (i == 0) active = (toolMode_ == Mol3DToolMode::ViewAndInquire && deck != 2);
        else if (i == 1) active = (toolMode_ == Mol3DToolMode::LassoSelect);
        else if (i == 2) { active = (toolMode_ == Mol3DToolMode::LassoDeselect); redTone = true; }
        else if (i == 4) active = (toolMode_ == Mol3DToolMode::BuildSplice && !builderUsingLibraryFragment_ &&
                                   !(builderAtomicNumber_ == 0 && builderIsGhostCenter_) && deck == 0);
        else if (i == 5) active = (toolMode_ == Mol3DToolMode::BuildSplice && builderUsingLibraryFragment_ && deck == 1);
        else if (i == 6) active = (toolMode_ == Mol3DToolMode::ViewAndInquire && deck == 2 && viewOpts_.selectedAtoms.size() <= 2);
        else if (i == 7) active = (toolMode_ == Mol3DToolMode::ViewAndInquire && deck == 2 && viewOpts_.selectedAtoms.size() >= 3);
        else if (i == 10) active = ((toolMode_ == Mol3DToolMode::BuildSplice && builderAtomicNumber_ == 0 && builderIsGhostCenter_) || deck == 3);
        else if (i == 11) { active = (toolMode_ == Mol3DToolMode::DeleteAtomBond); redTone = true; }

        builderGridButtons_[size_t(i)]->setStyleSheet(active ? (redTone ? kActiveRedStyle : kActiveStyle) : kNormalStyle);
    }

    auto syncHeaderToggle = [](QPushButton* btn, bool checked) {
        if (!btn) return;
        QSignalBlocker sb(btn);
        btn->setChecked(checked);
    };
    syncHeaderToggle(headerInquireBtn_, toolMode_ == Mol3DToolMode::ViewAndInquire);
    syncHeaderToggle(headerBuildBtn_, toolMode_ == Mol3DToolMode::BuildSplice);
    syncHeaderToggle(headerLassoBtn_, toolMode_ == Mol3DToolMode::LassoSelect || toolMode_ == Mol3DToolMode::LassoDeselect);
    syncHeaderToggle(headerDeleteBtn_, toolMode_ == Mol3DToolMode::DeleteAtomBond);
}

void Mol3DWorkbenchWindow::refreshPeriodicTableTileColors() {
    const auto& prefs = gpu3d::Mol3DColorPreferences::instance();
    auto applyTileColor = [&](QPushButton* btn, const ColorRGBA& col, bool isActiveSelection) {
        if (!btn) return;
        const int cr = std::clamp(int(std::lround(col.r * 255.0f)), 0, 255);
        const int cg = std::clamp(int(std::lround(col.g * 255.0f)), 0, 255);
        const int cb = std::clamp(int(std::lround(col.b * 255.0f)), 0, 255);
        const int luma = (cr * 299 + cg * 587 + cb * 114) / 1000;
        const QString fg = (luma < 128) ? QStringLiteral("#FFFFFF") : QStringLiteral("#0F172A");
        const QString border = isActiveSelection ? QStringLiteral("2.5px solid #0284C7") : QStringLiteral("1px solid #94A3B8");
        btn->setStyleSheet(QStringLiteral(
            "QPushButton { background-color: rgb(%1,%2,%3); color: %4; border: %5; "
            "font-size: 10.5px; font-weight: 700; border-radius: 4px; padding: 0px; }"
            "QPushButton:hover { border: 2px solid #0284C7; }")
                               .arg(cr).arg(cg).arg(cb).arg(fg).arg(border));
    };
    for (const auto& [z, btn] : periodicTableElemButtons_) {
        const bool isActive = (!builderUsingLibraryFragment_ && builderAtomicNumber_ == z);
        applyTileColor(btn, prefs.effectiveElementColor(z, false, viewOpts_.material), isActive);
    }
    applyTileColor(periodicBqBtn_, prefs.effectiveElementColor(0, true, viewOpts_.material),
                   !builderUsingLibraryFragment_ && builderAtomicNumber_ == 0 && builderIsGhostCenter_);
    applyTileColor(periodicDummyXBtn_, prefs.effectiveElementColor(0, false, viewOpts_.material),
                   !builderUsingLibraryFragment_ && builderAtomicNumber_ == 0 && !builderIsGhostCenter_);
}

void Mol3DWorkbenchWindow::setAtomElementLabelsVisible(bool on) {
    viewOpts_.showAtomElementLabels = on;
    syncAtomLabelActionChecks();
    requestMainViewportUpdate();
}

void Mol3DWorkbenchWindow::setAtomIndexLabelsVisible(bool on) {
    viewOpts_.showAtomIndexLabels = on;
    syncAtomLabelActionChecks();
    requestMainViewportUpdate();
}

void Mol3DWorkbenchWindow::syncAtomLabelActionChecks() {
    if (actShowAtomElemLabels_) {
        QSignalBlocker b(actShowAtomElemLabels_);
        actShowAtomElemLabels_->setChecked(viewOpts_.showAtomElementLabels);
    }
    if (actShowAtomIndexLabels_) {
        QSignalBlocker b(actShowAtomIndexLabels_);
        actShowAtomIndexLabels_->setChecked(viewOpts_.showAtomIndexLabels);
    }
}

void Mol3DWorkbenchWindow::onOpenColorPreferencesDialog() {
    openColorPreferencesForOwner(this);
}

void Mol3DWorkbenchWindow::onSelectAllAtoms() {
    std::unordered_set<int> selSet(viewOpts_.selectedAtoms.begin(), viewOpts_.selectedAtoms.end());
    std::vector<int> allVis;
    allVis.reserve(doc_.atoms.size());
    for (size_t i = 0; i < doc_.atoms.size(); ++i) {
        if (!gpu3d::Mol3DSceneBatchBuilder::isAtomVisible(doc_.atoms[i], int(i), viewOpts_.showHydrogens, &selSet)) continue;
        allVis.push_back(int(i));
    }
    viewOpts_.selectedAtoms = std::move(allVis);
    updateSelectionAndSmartSlidePanel();
    updateInquireAndStatusReadout();
    requestMainViewportUpdate();
}

void Mol3DWorkbenchWindow::onInvertAtomSelection() {
    std::unordered_set<int> cur(viewOpts_.selectedAtoms.begin(), viewOpts_.selectedAtoms.end());
    std::vector<int> inv;
    inv.reserve(doc_.atoms.size());
    for (size_t i = 0; i < doc_.atoms.size(); ++i) {
        if (!gpu3d::Mol3DSceneBatchBuilder::isAtomVisible(doc_.atoms[i], int(i), viewOpts_.showHydrogens, &cur)) continue;
        if (!cur.count(int(i))) inv.push_back(int(i));
    }
    viewOpts_.selectedAtoms = std::move(inv);
    updateSelectionAndSmartSlidePanel();
    updateInquireAndStatusReadout();
    requestMainViewportUpdate();
}

void Mol3DWorkbenchWindow::onClearAtomSelection() {
    viewOpts_.selectedAtoms.clear();
    viewOpts_.lassoLogicalPoints.clear();
    updateSelectionAndSmartSlidePanel();
    updateInquireAndStatusReadout();
    requestMainViewportUpdate();
}

int Mol3DWorkbenchWindow::applyLassoSelectionPolygon(const QPolygonF& logicalPoly,
                                                     QSize logicalViewport,
                                                     bool deselectMode) {
    if (logicalPoly.size() < 3 || logicalViewport.width() <= 0 || logicalViewport.height() <= 0 || doc_.atoms.empty()) {
        return 0;
    }
    const mol3d::Mol3DDocument shownDoc = displayedDocumentForInteraction();
    const std::unordered_set<int> curSel(viewOpts_.selectedAtoms.begin(), viewOpts_.selectedAtoms.end());

    std::unordered_set<int> hitSet;
    std::vector<int> hitOrdered;
    for (size_t i = 0; i < shownDoc.atoms.size(); ++i) {
        const auto& a = shownDoc.atoms[i];
        if (!gpu3d::Mol3DSceneBatchBuilder::isAtomVisible(a, int(i), viewOpts_.showHydrogens, &curSel)) continue;
        QPointF screenPt;
        if (mainCamera_.worldToLogicalScreen(a.pos, logicalViewport, screenPt) &&
            logicalPoly.containsPoint(screenPt, Qt::OddEvenFill)) {
            hitSet.insert(int(i));
            hitOrdered.push_back(int(i));
        }
    }

    int changedCount = 0;
    if (deselectMode) {
        auto oldSize = viewOpts_.selectedAtoms.size();
        viewOpts_.selectedAtoms.erase(
            std::remove_if(viewOpts_.selectedAtoms.begin(), viewOpts_.selectedAtoms.end(),
                           [&](int idx) { return hitSet.count(idx) > 0; }),
            viewOpts_.selectedAtoms.end());
        changedCount = int(oldSize - viewOpts_.selectedAtoms.size());
    } else {
        std::unordered_set<int> existing(viewOpts_.selectedAtoms.begin(), viewOpts_.selectedAtoms.end());
        for (int idx : hitOrdered) {
            if (!existing.count(idx)) {
                viewOpts_.selectedAtoms.push_back(idx);
                existing.insert(idx);
                ++changedCount;
            }
        }
    }

    updateSelectionAndSmartSlidePanel();
    updateInquireAndStatusReadout();
    requestMainViewportUpdate();
    return changedCount;
}

void Mol3DWorkbenchWindow::stopAllPlaybackAndAnimation(bool restorePreview) {
    if (trajTimer_ && trajTimer_->isActive()) trajTimer_->stop();
    if (modeAnimTimer_ && modeAnimTimer_->isActive()) modeAnimTimer_->stop();
    if (trajPlayBtn_ && trajPlayBtn_->isChecked()) {
        QSignalBlocker b(trajPlayBtn_);
        trajPlayBtn_->setChecked(false);
        trajPlayBtn_->setText(trUi("▶ 播放"));
    }
    viewOpts_.activeNormalModeIndex = -1;
    viewOpts_.showNormalModeVectors = false;
    viewOpts_.normalModePhaseRad = 0.0;
    if (restorePreview) {
        clearTransientGeometryPreview(true);
    }
}

void Mol3DWorkbenchWindow::syncDipoleActionChecks() {
    const QString label = !doc_.hasDipole
        ? trUi("偶极矩 μ")
        : trUi("偶极矩 μ (%1 D)").arg(doc_.dipoleDebye.norm(), 0, 'f', 2);
    if (actShowDipole_) {
        QSignalBlocker b(actShowDipole_);
        actShowDipole_->setText(label);
        actShowDipole_->setChecked(viewOpts_.showDipoleVector);
    }
    if (dipoleHeaderBtn_) {
        QSignalBlocker b(dipoleHeaderBtn_);
        dipoleHeaderBtn_->setText(label);
        dipoleHeaderBtn_->setChecked(viewOpts_.showDipoleVector);
    }
}

void Mol3DWorkbenchWindow::onShowBuilderPalette() {
    if (!builderFloatingDialog_) return;
    if (builderDeckStack_ && builderDeckStack_->currentIndex() == 2) {
        switchBuilderDeck(builderUsingLibraryFragment_ ? 1 : 0);
    }
    if (toolMode_ == Mol3DToolMode::ViewAndInquire) {
        setActiveToolMode(Mol3DToolMode::BuildSplice);
    } else {
        syncBuilderGridHighlights();
    }
    if (!builderFloatingDialog_->isVisible()) {
        positionFloatingWindowSmart(builderFloatingDialog_.data(), QPoint(18, 52));
    }
    if (!isToolboxPinned()) {
        if (QWindow* wh = builderFloatingDialog_->windowHandle()) wh->setTransientParent(nullptr);
    }
    builderFloatingDialog_->show();
    builderFloatingDialog_->raise();
    builderFloatingDialog_->activateWindow();
    requestFragViewportUpdate();
}

void Mol3DWorkbenchWindow::onToggleRenderMaterialDialog() {
    if (!renderMaterialDialog_) return;
    if (renderMaterialDialog_->isVisible()) {
        if (renderMaterialDialog_->isActiveWindow()) {
            renderMaterialDialog_->hide();
        } else {
            // Already open but sunk behind main window -> bring it back to front at its current position!
            syncRenderMaterialControlsFromOptions();
            renderMaterialDialog_->raise();
            renderMaterialDialog_->activateWindow();
        }
    } else {
        syncRenderMaterialControlsFromOptions();
        positionFloatingWindowSmart(renderMaterialDialog_.data(),
                                    QPoint(std::max(24, width() - renderMaterialDialog_->width() - 24), 52));
        if (!renderMaterialDialog_->windowFlags().testFlag(Qt::WindowStaysOnTopHint)) {
            if (QWindow* wh = renderMaterialDialog_->windowHandle()) wh->setTransientParent(nullptr);
        }
        renderMaterialDialog_->show();
        renderMaterialDialog_->raise();
        renderMaterialDialog_->activateWindow();
    }
}

void Mol3DWorkbenchWindow::onToggleSmartSlidePalette() {
    if (!builderFloatingDialog_) return;
    updateSelectionAndSmartSlidePanel();
    setActiveToolMode(Mol3DToolMode::ViewAndInquire);
    switchBuilderDeck(2);
    if (!builderFloatingDialog_->isVisible()) {
        positionFloatingWindowSmart(builderFloatingDialog_.data(), QPoint(18, 52));
    }
    if (!isToolboxPinned()) {
        if (QWindow* wh = builderFloatingDialog_->windowHandle()) wh->setTransientParent(nullptr);
    }
    builderFloatingDialog_->show();
    builderFloatingDialog_->raise();
    builderFloatingDialog_->activateWindow();
}

void Mol3DWorkbenchWindow::onToggleCoordinateEditor() {
    if (!coordEditorDialog_) return;
    if (coordEditorDialog_->isVisible()) {
        if (coordEditorDialog_->isActiveWindow()) {
            coordEditorDialog_->hide();
        } else {
            refreshCoordinateEditorTables();
            coordEditorDialog_->raise();
            coordEditorDialog_->activateWindow();
        }
    } else {
        refreshCoordinateEditorTables();
        positionFloatingWindowSmart(coordEditorDialog_.data(),
                                    QPoint(std::max(30, width() - coordEditorDialog_->width() - 36), 56));
        if (!coordEditorDialog_->windowFlags().testFlag(Qt::WindowStaysOnTopHint)) {
            if (QWindow* wh = coordEditorDialog_->windowHandle()) wh->setTransientParent(nullptr);
        }
        coordEditorDialog_->show();
        coordEditorDialog_->raise();
        coordEditorDialog_->activateWindow();
    }
}

void Mol3DWorkbenchWindow::onToggleOrbitalPalette() {
    if (!orbitalFloatingDialog_) return;
    if (orbitalFloatingDialog_->isVisible()) {
        if (orbitalFloatingDialog_->isActiveWindow()) {
            orbitalFloatingDialog_->hide();
        } else {
            orbitalFloatingDialog_->raise();
            orbitalFloatingDialog_->activateWindow();
        }
    } else {
        positionFloatingWindowSmart(orbitalFloatingDialog_.data(),
                                    QPoint(std::max(30, width() - orbitalFloatingDialog_->width() - 24), 52));
        if (!orbitalFloatingDialog_->windowFlags().testFlag(Qt::WindowStaysOnTopHint)) {
            if (QWindow* wh = orbitalFloatingDialog_->windowHandle()) wh->setTransientParent(nullptr);
        }
        orbitalFloatingDialog_->show();
        orbitalFloatingDialog_->raise();
        orbitalFloatingDialog_->activateWindow();
    }
}

void Mol3DWorkbenchWindow::onToggleTrajectoryPlayer() {
    if (!trajPlayerBar_) return;
    const bool nextVis = !trajPlayerBar_->isVisible();
    if (!nextVis) {
        stopAllPlaybackAndAnimation(true);
    } else {
        refreshTrajectoryPlayerControls(true);
    }
    trajPlayerBar_->setVisible(nextVis);
}

void Mol3DWorkbenchWindow::updateIdleGpuComputeBadge() {
    if (!gpuComputeBadgeLabel_) return;
    auto& gpuSvc = gpu3d::VulkanOrbitalCompute::instance();
    if (gpuSvc.isAvailable()) {
        if (gpuSvc.isPhysicalHardwareGpu()) {
            gpuComputeBadgeLabel_->setText(
                trUi("✓ Vulkan 1.2 物理 GPU 轨道计算加速已就绪: %1").arg(QString::fromStdString(gpuSvc.adapterName())));
            gpuComputeBadgeLabel_->setStyleSheet(QStringLiteral(
                "background: #E0F2FE; color: #0369A1; font-weight: 600; border-radius: 4px; padding: 3px 7px;"));
        } else {
            gpuComputeBadgeLabel_->setText(
                trUi("✓ Vulkan 软件计算后端已就绪: %1").arg(QString::fromStdString(gpuSvc.adapterName())));
            gpuComputeBadgeLabel_->setStyleSheet(QStringLiteral(
                "background: #F1F5F9; color: #334155; font-weight: 600; border-radius: 4px; padding: 3px 7px;"));
        }
    } else {
        gpuComputeBadgeLabel_->setText(trUi("CPU 多线程 SIMD 波函数计算引擎已就绪"));
        gpuComputeBadgeLabel_->setStyleSheet(QStringLiteral(
            "background: #F1F5F9; color: #334155; border-radius: 4px; padding: 3px 7px;"));
    }
}

bool Mol3DWorkbenchWindow::startAsyncBinaryCheckpointLoad(const QString& filePath,
                                                          bool attachToCurrentDoc,
                                                          bool closeWindowOnFailure) {
    if (bgTaskRunning_.load()) {
        QMessageBox::information(this, trUi("后台任务运行中"),
                                 trUi("后台已有量化计算或检查点转换任务正在运行，请稍候。"));
        return false;
    }
    if (bgWorkerThread_.joinable()) {
        bgWorkerThread_.join();
    }

    auto* prog = new QProgressDialog(
        trUi("正在后台调用本机转换工具解析二进制检查点文件 (.chk / .gbw)…"), QString(), 0, 0, this);
    prog->setWindowModality(Qt::WindowModal);
    prog->setMinimumDuration(150);
    const uint64_t jobLock = pushPeerModalLock();
    prog->show();

    clearTransientGeometryPreview(false);
    const std::string stdPath = filePath.toStdString();
    const uint64_t launchEpoch = docMutationEpoch_;
    QPointer<Mol3DWorkbenchWindow> self(this);
    QPointer<QProgressDialog> progPtr(prog);
    bgTaskRunning_.store(true);
    bgWorkerThread_ = std::thread([this, self, progPtr, jobLock, launchEpoch, stdPath, attachToCurrentDoc, closeWindowOnFailure]() {
        mol3d::WavefunctionData loadedWfn;
        std::string loadErr;
        const bool ok = mol3d::WavefunctionPluginRegistry::instance().loadWavefunctionFile(stdPath, loadedWfn, &loadErr);
        bgTaskRunning_.store(false);
        QMetaObject::invokeMethod(
            qApp,
            [self, progPtr, jobLock, launchEpoch, ok, loadedWfn = std::move(loadedWfn), loadErr = std::move(loadErr),
             attachToCurrentDoc, closeWindowOnFailure]() mutable {
                if (progPtr) {
                    progPtr->close();
                    progPtr->deleteLater();
                }
                if (!self) return;
                struct ScopedPeerUnlock {
                    QPointer<Mol3DWorkbenchWindow> owner;
                    uint64_t lockId = 0;
                    ~ScopedPeerUnlock() {
                        if (owner && lockId != 0) owner->popPeerModalLock(lockId);
                    }
                } unlockOnExit{self, jobLock};
                if (self->bgWorkerThread_.joinable()) {
                    self->bgWorkerThread_.join();
                }
                if (!ok) {
                    QMessageBox::warning(
                        self,
                        attachToCurrentDoc ? trUi("挂载波函数文件失败") : trUi("打开波函数 / 检查点文件失败"),
                        xdc::i18n::coreMessage(xdc::i18n::current(), loadErr));
                    if (closeWindowOnFailure && self->docMutationEpoch_ == launchEpoch) {
                        self->close();
                    }
                    return;
                }
                if (self->docMutationEpoch_ != launchEpoch) {
                    auto ans = QMessageBox::question(
                        self,
                        trUi("检测到后台转换期间的分子变更"),
                        trUi("二进制检查点文件转换期间当前窗口中的分子已被修改或切换。是否仍要应用该检查点波函数结果？"),
                        QMessageBox::Yes | QMessageBox::No,
                        QMessageBox::No);
                    if (ans != QMessageBox::Yes) return;
                }
                const bool applied = (attachToCurrentDoc && !self->doc_.atoms.empty())
                    ? self->applyAttachedWavefunctionData(std::move(loadedWfn))
                    : self->applyOpenedWavefunctionData(std::move(loadedWfn));
                if (!applied && closeWindowOnFailure && self->docMutationEpoch_ == launchEpoch) {
                    self->close();
                }
            },
            Qt::QueuedConnection);
    });
    return true;
}

bool Mol3DWorkbenchWindow::stageAlignedExternalEspCubeData(const mol3d::WavefunctionData& espWfn,
                                                           mol3d::VolumetricGrid3D& outCube,
                                                           mol3d::KabschResult3D& outAlignment) {
    if (espWfn.preloadedGrids.empty()) {
        QMessageBox::warning(this, trUi("载入 ESP Cube 失败"), trUi("文件中未包含三维体数据网格。"));
        return false;
    }
    if (espWfn.preloadedGrids.size() > 1) {
        QMessageBox::warning(this, trUi("ESP Cube 通道不唯一"),
                             trUi("所选 Cube 文件包含多个轨道通道，并非单一标量静电势 (ESP) 网格。"));
        return false;
    }
    const auto rep = mol3d::WavefunctionAlignment::analyzeAttachment(doc_, espWfn);
    if (rep.decision == mol3d::AttachmentDecision::IncompatibleStoichiometry) {
        QMessageBox::warning(this, trUi("ESP Cube 与当前分子不匹配"),
                             xdc::i18n::coreMessage(xdc::i18n::current(), rep.message));
        return false;
    }
    if (rep.alignment.rmsd > 0.35) {
        QMessageBox::warning(this, trUi("ESP Cube 几何偏差过大"),
                             trUi("外部 ESP Cube 与当前分子几何 RMSD = %1 Å (> 0.35 Å)，已拒绝错位映射。")
                                 .arg(rep.alignment.rmsd, 0, 'f', 4));
        return false;
    }
    outCube = espWfn.preloadedGrids.front();
    outAlignment = rep.alignment;
    return true;
}

bool Mol3DWorkbenchWindow::tryLoadAndAlignExternalEspCube(const QString& espPath,
                                                          mol3d::VolumetricGrid3D& outCube,
                                                          mol3d::KabschResult3D& outAlignment) {
    mol3d::WavefunctionData espWfn;
    std::string err;
    if (!mol3d::WavefunctionPluginRegistry::instance().loadWavefunctionFile(espPath.toStdString(), espWfn, &err)) {
        QMessageBox::warning(this, trUi("载入 ESP Cube 失败"),
                             err.empty() ? trUi("文件中未包含三维体数据网格。")
                                         : xdc::i18n::coreMessage(xdc::i18n::current(), err));
        return false;
    }
    return stageAlignedExternalEspCubeData(espWfn, outCube, outAlignment);
}

void Mol3DWorkbenchWindow::setDocument(mol3d::Mol3DDocument doc, bool fitCamera) {
    clearTransientGeometryPreview(false);
    doc_ = std::move(doc);
    ++docMutationEpoch_;
    // Preserve explicit multi-fragment Counterpoise / Cluster IDs when already authored (>1 distinct positive IDs)
    int firstFragId = -1;
    bool hasMultipleAuthoredFragments = false;
    for (const auto& a : doc_.atoms) {
        if (a.fragmentId <= 0) continue;
        if (firstFragId < 0) firstFragId = a.fragmentId;
        else if (a.fragmentId != firstFragId) { hasMultipleAuthoredFragments = true; break; }
    }
    if (!hasMultipleAuthoredFragments) {
        mol3d::Builder3DOps::assignFragmentIdsByConnectivity(doc_);
    }
    undoStack_.clear();
    redoStack_.clear();
    activeWfn_.reset();
    importedEspCube_.reset();
    importedEspAlignment_ = {};
    activeSurfaceMesh_ = {};
    multiShellExtraMeshes_.clear();
    viewOpts_.selectedAtoms.clear();
    stopAllPlaybackAndAnimation(false);
    // Keep dipole display strictly under user's autonomous toggle (never force ON automatically on file load!)
    if (!doc_.hasDipole) {
        viewOpts_.showDipoleVector = false;
    }
    syncDipoleActionChecks();
    updateIdleGpuComputeBadge();

    if (fitCamera) {
        mainCamera_.fitToDocument(doc_);
    }
    populateOrbitalTable();
    updateSelectionAndSmartSlidePanel();
    refreshCoordinateEditorTables();
    refreshTrajectoryPlayerControls(true);
    if (trajPlayerBar_) {
        const bool hasMultiFrame = (doc_.trajectory.size() > 1 || doc_.reactionPath.size() > 1);
        trajPlayerBar_->setVisible(hasMultiFrame);
    }
    updateInquireAndStatusReadout();
    requestMainViewportUpdate();

    if (analysisDialog_) {
        analysisDialog_->syncFromDocument(-1, docMutationEpoch_);
    }
}

void Mol3DWorkbenchWindow::pushUndoState(const QString& actionLabel) {
    Q_UNUSED(actionLabel);
    clearTransientGeometryPreview(false);
    if (undoStack_.size() >= 50) undoStack_.pop_front();
    undoStack_.push_back(doc_);
    redoStack_.clear();
}

void Mol3DWorkbenchWindow::checkWavefunctionGeometryStaleness(bool clearDocQuantumProperties) {
    ++docMutationEpoch_;
    doc_.bumpGeometryRevision();
    // Unconditionally clear every geometry-dependent surface (including ApproxChargePotential without activeWfn_!)
    activeSurfaceMesh_ = {};
    multiShellExtraMeshes_.clear();
    importedEspCube_.reset();
    importedEspAlignment_ = {};
    updateIdleGpuComputeBadge();

    if (clearDocQuantumProperties) {
        doc_.hasEnergy = false;
        doc_.energyHartree = 0.0;
        doc_.energyMethodLabel.clear();
        doc_.hasDipole = false;
        doc_.dipoleDebye = {};
        viewOpts_.showDipoleVector = false;
        syncDipoleActionChecks();
        doc_.normalModes.clear();
        doc_.cartesianHessian = {};
        doc_.electronicTransitions.clear();
        doc_.partialChargeScheme.clear();
        for (auto& a : doc_.atoms) {
            a.partialCharge = 0.0;
            a.hasPartialCharge = false;
        }
        viewOpts_.activeNormalModeIndex = -1;
        viewOpts_.showNormalModeVectors = false;
        modeAnimTimer_->stop();
    } else if ((!doc_.normalModes.empty() && doc_.normalModes.front().displacements.size() != doc_.atoms.size()) ||
               (doc_.cartesianHessian.valid && doc_.cartesianHessian.equilibriumCoordsBohr.size() != doc_.atoms.size())) {
        doc_.normalModes.clear();
        doc_.cartesianHessian = {};
    }

    if (activeWfn_ && activeWfn_->attachment.attached &&
        activeWfn_->attachment.attachedAtMutationEpoch != docMutationEpoch_) {
        activeWfn_->attachment.staleDueToGeometryEdit = true;
        wfnSummaryLabel_->setText(trUi("⚠ 分子三维几何已修改，原挂载波函数已自动隐藏以防错位。可重新运行 EHT / xTB 或重新对齐波函数。"));
    }
    refreshCoordinateEditorTables();
    refreshTrajectoryPlayerControls(false);
    if (analysisDialog_) {
        analysisDialog_->notifyDocumentEpochChanged(docMutationEpoch_);
    }
}

// ============================================================================
// Universal File Opening & "Structure First, Attach Wavefunction Later"
// ============================================================================
bool Mol3DWorkbenchWindow::applyOpenedWavefunctionData(mol3d::WavefunctionData&& wfn) {
    mol3d::Mol3DDocument wDoc = mol3d::WavefunctionPluginRegistry::documentFromWavefunction(wfn);
    setDocument(std::move(wDoc), true);

    // Attach immediately with identity alignment stamped to the current monotonic mutation epoch!
    auto rep = mol3d::WavefunctionAlignment::analyzeAttachment(doc_, wfn);
    mol3d::WavefunctionAlignment::commitAttachment(doc_, wfn, rep, false);
    wfn.attachment.attachedAtMutationEpoch = docMutationEpoch_;
    activeWfn_ = std::move(wfn);
    if (!doc_.hasDipole) viewOpts_.showDipoleVector = false;
    syncDipoleActionChecks();
    populateOrbitalTable();

    // Auto-show MO HOMO or preloaded Cube isosurface!
    QSignalBlocker b(surfaceModeCombo_);
    if (!activeWfn_->preloadedGrids.empty() && activeWfn_->orbitals.empty()) {
        surfaceModeCombo_->setCurrentIndex(2); // Density / Cube field
    } else {
        surfaceModeCombo_->setCurrentIndex(1); // Selected MO (HOMO)
    }
    recomputeVolumetricSurface();
    updateInquireAndStatusReadout();
    return true;
}

bool Mol3DWorkbenchWindow::openAny3DOrQuantumFile(const QString& filePath,
                                                  bool preferAttachIfStructureLoaded,
                                                  bool closeWindowOnAsyncFailure) {
    const QFileInfo fi(filePath);
    const QString ext = fi.suffix().toLower();

    if (ext == QLatin1String("hess")) {
        std::string err;
        if (preferAttachIfStructureLoaded && !doc_.atoms.empty()) {
            mol3d::Mol3DDocument txnDoc = doc_;
            if (!mol3d::SpectroscopyAndHessian::loadOrcaHessianFile(filePath.toStdString(), txnDoc, &err)) {
                QMessageBox::warning(this, trUi("载入 ORCA .hess 失败"), xdc::i18n::coreMessage(xdc::i18n::current(), err));
                return false;
            }
            pushUndoState(trUi("挂载 ORCA .hess"));
            doc_ = std::move(txnDoc);
            ++docMutationEpoch_;
        } else {
            // Standalone `.hess` Open: construct fresh document transactionally from `.hess` $atoms + $hessian!
            mol3d::Mol3DDocument hessDoc;
            if (!mol3d::SpectroscopyAndHessian::loadOrcaHessianFile(filePath.toStdString(), hessDoc, &err)) {
                QMessageBox::warning(this, trUi("载入 ORCA .hess 失败"), xdc::i18n::coreMessage(xdc::i18n::current(), err));
                return false;
            }
            setDocument(std::move(hessDoc), true);
        }
        requestMainViewportUpdate();
        onOpenAnalysisAndSpectraWindow(1);
        return true;
    }

    if (isWavefunctionExtension(filePath)) {
        if (preferAttachIfStructureLoaded && !doc_.atoms.empty()) {
            return attachWavefunctionFile(filePath);
        }
        const bool isBinaryChkOrGbw = (ext == QLatin1String("chk") || ext == QLatin1String("gbw"));
        if (isBinaryChkOrGbw && isVisible()) {
            return startAsyncBinaryCheckpointLoad(filePath, /*attachToCurrentDoc=*/false, closeWindowOnAsyncFailure);
        }
        mol3d::WavefunctionData wfn;
        std::string err;
        if (!mol3d::WavefunctionPluginRegistry::instance().loadWavefunctionFile(filePath.toStdString(), wfn, &err)) {
            QMessageBox::warning(this, trUi("打开波函数 / 检查点文件失败"), xdc::i18n::coreMessage(xdc::i18n::current(), err));
            return false;
        }
        return applyOpenedWavefunctionData(std::move(wfn));
    }

    // Structure or Gaussian/ORCA Output file (.gjf, .inp, .out, .log, .xyz, .mol, .sdf, .pdb)
    mol3d::Mol3DDocument loadedDoc;
    std::string err;
    if (!mol3d::QmIo::loadStructureFile(filePath.toStdString(), loadedDoc, &err)) {
        QMessageBox::warning(this, trUi("打开三维结构或输出文件失败"), xdc::i18n::coreMessage(xdc::i18n::current(), err));
        return false;
    }
    setDocument(std::move(loadedDoc), true);

    // If this is an ORCA .out that ALSO contains `%output Print[P_Basis] 2 Print[P_MOs] 1`, auto-extract inline MOs!
    {
        mol3d::WavefunctionData inlineWfn;
        if (mol3d::WavefunctionPluginRegistry::instance().loadWavefunctionFile(filePath.toStdString(), inlineWfn, nullptr) &&
            !inlineWfn.orbitals.empty()) {
            auto rep = mol3d::WavefunctionAlignment::analyzeAttachment(doc_, inlineWfn);
            if (rep.decision != mol3d::AttachmentDecision::IncompatibleStoichiometry) {
                mol3d::WavefunctionAlignment::commitAttachment(doc_, inlineWfn, rep, false);
                inlineWfn.attachment.attachedAtMutationEpoch = docMutationEpoch_;
                activeWfn_ = std::move(inlineWfn);
                populateOrbitalTable();
            }
        }
    }

    // If calculation output contains Opt curve, IRC/Scan, Vibrations, or TD-DFT spectra, surface status hint!
    if (doc_.trajectory.size() > 1 || !doc_.reactionPath.empty() ||
        !doc_.normalModes.empty() || !doc_.electronicTransitions.empty()) {
        onOpenAnalysisAndSpectraWindow(
            !doc_.normalModes.empty() ? 1 : (!doc_.electronicTransitions.empty() ? 2 : 0));
    }
    return true;
}

bool Mol3DWorkbenchWindow::attachWavefunctionFile(const QString& filePath) {
    if (doc_.atoms.empty()) {
        return openAny3DOrQuantumFile(filePath, false);
    }

    const QString ext = QFileInfo(filePath).suffix().toLower();
    const bool isBinaryChkOrGbw = (ext == QLatin1String("chk") || ext == QLatin1String("gbw"));
    if (isBinaryChkOrGbw && isVisible()) {
        return startAsyncBinaryCheckpointLoad(filePath, /*attachToCurrentDoc=*/true, /*closeWindowOnFailure=*/false);
    }

    mol3d::WavefunctionData wfn;
    std::string err;
    if (!mol3d::WavefunctionPluginRegistry::instance().loadWavefunctionFile(filePath.toStdString(), wfn, &err)) {
        QMessageBox::warning(this, trUi("挂载波函数文件失败"), xdc::i18n::coreMessage(xdc::i18n::current(), err));
        return false;
    }
    return applyAttachedWavefunctionData(std::move(wfn));
}

bool Mol3DWorkbenchWindow::applyAttachedWavefunctionData(mol3d::WavefunctionData&& wfn) {
    if (doc_.atoms.empty()) {
        return applyOpenedWavefunctionData(std::move(wfn));
    }

    // If the user loaded an external scalar `.cube` onto an already-attached orbital OR density-cube wavefunction,
    // stage and validate field + alignment + surface mesh transactionally before committing!
    if (wfn.preloadedGrids.size() == 1 && wfn.orbitals.empty() &&
        activeWfn_ && activeWfn_->attachment.attached && !activeWfn_->attachment.staleDueToGeometryEdit &&
        (!activeWfn_->orbitals.empty() || !activeWfn_->preloadedGrids.empty())) {
        bool mountAsEsp = !activeWfn_->orbitals.empty();
        if (!mountAsEsp) {
            QMessageBox askBox(this);
            askBox.setWindowTitle(trUi("选择 Cube 体数据挂载用途"));
            askBox.setText(trUi("当前已挂载电子密度/体数据网格。是否将新选入的 .cube 作为外部静电势 (ESP) 着色网格叠加到当前等值面上？"));
            auto* espBtn = askBox.addButton(trUi("作为 ESP 静电势着色网格"), QMessageBox::AcceptRole);
            auto* repBtn = askBox.addButton(trUi("替换为主体数据等值面"), QMessageBox::ActionRole);
            askBox.addButton(QMessageBox::Cancel);
            askBox.exec();
            if (askBox.clickedButton() == espBtn) mountAsEsp = true;
            else if (askBox.clickedButton() != repBtn) return false;
        }
        if (mountAsEsp) {
            mol3d::VolumetricGrid3D stagedCube;
            mol3d::KabschResult3D stagedAlign;
            if (!stageAlignedExternalEspCubeData(wfn, stagedCube, stagedAlign)) {
                return false;
            }
            const int prevModeIdx = surfaceModeCombo_->currentIndex();
            const double prevIso = isovalueSpin_->value();
            {
                QSignalBlocker b1(surfaceModeCombo_), b2(isovalueSpin_);
                surfaceModeCombo_->setCurrentIndex(6); // ImportedEspCube
                if (activeWfn_->orbitals.empty()) {
                    if (isovalueSpin_->value() > 0.05) isovalueSpin_->setValue(0.0020);
                } else {
                    isovalueSpin_->setValue(0.0020);
                }
            }
            if (!recomputeVolumetricSurface(&stagedCube, &stagedAlign)) {
                QSignalBlocker b1(surfaceModeCombo_), b2(isovalueSpin_);
                surfaceModeCombo_->setCurrentIndex(prevModeIdx);
                isovalueSpin_->setValue(prevIso);
                return false;
            }
            return true;
        }
    }

    const auto rep = mol3d::WavefunctionAlignment::analyzeAttachment(doc_, wfn);
    if (rep.decision == mol3d::AttachmentDecision::IncompatibleStoichiometry) {
        auto ans = QMessageBox::question(
            this,
            trUi("化学计量或元素组成不一致"),
            xdc::i18n::coreMessage(xdc::i18n::current(), rep.message) + QStringLiteral("\n\n") +
                trUi("是否用该波函数文件中的分子结构直接替换当前窗口中的结构？"),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::Yes);
        if (ans == QMessageBox::Yes) {
            return applyOpenedWavefunctionData(std::move(wfn));
        }
        return false;
    }

    bool adoptWfnGeom = false;
    if (rep.decision == mol3d::AttachmentDecision::NeedsGeometryReconciliation) {
        QMessageBox box(this);
        box.setWindowTitle(trUi("波函数与当前结构构象对齐确认 (Kabsch SO(3))"));
        box.setText(xdc::i18n::coreMessage(xdc::i18n::current(), rep.message));
        auto* adoptBtn = box.addButton(trUi("更新为波函数收敛几何 (推荐)"), QMessageBox::AcceptRole);
        auto* rigidBtn = box.addButton(trUi("保持当前几何并刚体旋转叠加轨道"), QMessageBox::ActionRole);
        box.addButton(QMessageBox::Cancel);
        box.exec();
        if (box.clickedButton() == adoptBtn) {
            pushUndoState(trUi("采用波函数几何"));
            adoptWfnGeom = true;
        } else if (box.clickedButton() == rigidBtn) {
            adoptWfnGeom = false;
        } else {
            return false;
        }
    }

    if (!mol3d::WavefunctionAlignment::commitAttachment(doc_, wfn, rep, adoptWfnGeom)) {
        return false;
    }

    ++docMutationEpoch_;
    wfn.attachment.attachedAtMutationEpoch = docMutationEpoch_;
    importedEspCube_.reset();
    importedEspAlignment_ = {};
    activeWfn_ = std::move(wfn);
    if (!doc_.hasDipole) viewOpts_.showDipoleVector = false;
    syncDipoleActionChecks();
    populateOrbitalTable();

    QSignalBlocker b(surfaceModeCombo_);
    if (!activeWfn_->orbitals.empty()) {
        surfaceModeCombo_->setCurrentIndex(1); // Molecular Orbital
        if (isovalueSpin_->value() < 0.01) isovalueSpin_->setValue(0.0400);
    } else if (!activeWfn_->preloadedGrids.empty()) {
        surfaceModeCombo_->setCurrentIndex(2); // Preloaded Cube
    }
    recomputeVolumetricSurface();
    refreshCoordinateEditorTables();
    updateInquireAndStatusReadout();
    if (analysisDialog_) analysisDialog_->syncFromDocument(-1, docMutationEpoch_);
    return true;
}

// ============================================================================
// Wavefunction & Real Vulkan 1.2 GPU Compute Volumetric Surface Pipeline
// ============================================================================
void Mol3DWorkbenchWindow::populateOrbitalTable() {
    QSignalBlocker b(orbitalTable_);
    orbitalTable_->setRowCount(0);

    if (!activeWfn_ || !activeWfn_->attachment.attached) {
        homoLumoLabel_->setText(trUi("前线轨道能隙 (HOMO-LUMO Gap): —"));
        return;
    }

    const auto& wfn = *activeWfn_;
    QString qualityInfo = QStringLiteral("%1 (%2) | Basis=%3 | Tr(PS)=%4 | max|CᵀSC-I|=%5 | RMSD=%6 Å")
                              .arg(QString::fromStdString(wfn.producerProgram))
                              .arg(QString::fromStdString(wfn.formatId))
                              .arg(wfn.totalBasisFunctions)
                              .arg(wfn.quality.electronCountTracePS, 0, 'f', 3)
                              .arg(wfn.quality.maxOrthonormalityError, 0, 'e', 1)
                              .arg(wfn.attachment.alignment.rmsd, 0, 'f', 4);
    if (wfn.isApproximatePreview) {
        qualityInfo = trUi("【定性预览】") + qualityInfo;
    }
    wfnSummaryLabel_->setText(qualityInfo);

    const int homoAlpha = wfn.findHomoIndex(mol3d::SpinChannel::Alpha);
    const int lumoAlpha = wfn.findLumoIndex(mol3d::SpinChannel::Alpha);
    const int homoBeta = wfn.isUnrestricted ? wfn.findHomoIndex(mol3d::SpinChannel::Beta) : -1;
    const int lumoBeta = wfn.isUnrestricted ? wfn.findLumoIndex(mol3d::SpinChannel::Beta) : -1;

    if (auto gap = wfn.homoLumoGapEv(mol3d::SpinChannel::Alpha)) {
        homoLumoLabel_->setText(trUi("前线轨道能隙 (HOMO-LUMO Gap): %1 eV").arg(*gap, 0, 'f', 3));
    } else {
        homoLumoLabel_->setText(trUi("前线轨道能隙 (HOMO-LUMO Gap): 无虚轨道 (如 .wfn/.wfx 仅含占据轨道)"));
    }

    if (wfn.orbitals.empty() && !wfn.preloadedGrids.empty()) {
        homoLumoLabel_->setText(trUi("已载入三维体数据网格通道数: %1").arg(wfn.preloadedGrids.size()));
        orbitalTable_->setRowCount(int(wfn.preloadedGrids.size()));
        for (size_t i = 0; i < wfn.preloadedGrids.size(); ++i) {
            auto mk = [](const QString& s) {
                auto* it = new QTableWidgetItem(s);
                it->setFlags(it->flags() & ~Qt::ItemIsEditable);
                return it;
            };
            const auto& cg = wfn.preloadedGrids[i];
            orbitalTable_->setItem(int(i), 0, mk(QString::number(i + 1)));
            orbitalTable_->setItem(int(i), 1, mk(QStringLiteral("Cube")));
            orbitalTable_->setItem(int(i), 2, mk(QStringLiteral("%1×%2×%3").arg(cg.nx).arg(cg.ny).arg(cg.nz)));
            orbitalTable_->setItem(int(i), 3, mk(QStringLiteral("—")));
            orbitalTable_->setItem(int(i), 4, mk(QString::fromStdString(cg.label.empty() ? "Grid" : cg.label)));
        }
        orbitalTable_->selectRow(0);
        return;
    }

    orbitalTable_->setRowCount(int(wfn.orbitals.size()));
    for (size_t i = 0; i < wfn.orbitals.size(); ++i) {
        const auto& mo = wfn.orbitals[i];
        QString spinStr = wfn.isUnrestricted
            ? ((mo.spin == mol3d::SpinChannel::Alpha) ? QStringLiteral("α") : QStringLiteral("β"))
            : QStringLiteral("αβ");
        QString tag;
        int hRef = (mo.spin == mol3d::SpinChannel::Alpha) ? homoAlpha : homoBeta;
        int lRef = (mo.spin == mol3d::SpinChannel::Alpha) ? lumoAlpha : lumoBeta;
        if (int(i) == hRef) tag = QStringLiteral("HOMO");
        else if (int(i) == hRef - 1 && hRef >= 1 && wfn.orbitals[size_t(hRef - 1)].spin == mo.spin) tag = QStringLiteral("HOMO-1");
        else if (int(i) == hRef - 2 && hRef >= 2 && wfn.orbitals[size_t(hRef - 2)].spin == mo.spin) tag = QStringLiteral("HOMO-2");
        else if (int(i) == lRef) tag = QStringLiteral("LUMO");
        else if (lRef >= 0 && int(i) == lRef + 1 && i < wfn.orbitals.size() && wfn.orbitals[size_t(lRef + 1)].spin == mo.spin) tag = QStringLiteral("LUMO+1");

        const bool isFrontier = (tag == QLatin1String("HOMO") || tag == QLatin1String("LUMO"));
        auto mk = [&](const QString& s) {
            auto* it = new QTableWidgetItem(s);
            it->setFlags(it->flags() & ~Qt::ItemIsEditable);
            if (isFrontier) {
                QFont f = it->font();
                f.setBold(true);
                it->setFont(f);
                it->setForeground(tag == QLatin1String("HOMO") ? QColor(3, 105, 161) : QColor(185, 28, 28));
            }
            return it;
        };
        orbitalTable_->setItem(int(i), 0, mk(QString::number(mo.index1Based)));
        orbitalTable_->setItem(int(i), 1, mk(spinStr));
        orbitalTable_->setItem(int(i), 2, mk(QString::number(mo.occupancy, 'f', 2)));
        orbitalTable_->setItem(int(i), 3, mk(QString::number(mo.energyHartree * mol3d::kHartreeToEv, 'f', 3)));
        orbitalTable_->setItem(int(i), 4, mk(tag.isEmpty() ? QString::fromStdString(mo.symmetry) : tag));
    }

    if (homoAlpha >= 0) {
        orbitalTable_->selectRow(homoAlpha);
    } else if (!wfn.orbitals.empty()) {
        orbitalTable_->selectRow(0);
    }
}

void Mol3DWorkbenchWindow::onOrbitalTableSelectionChanged() {
    if (!activeWfn_ || !activeWfn_->attachment.attached || activeWfn_->attachment.staleDueToGeometryEdit) {
        return;
    }
    auto mode = static_cast<VolumetricDisplayMode>(surfaceModeCombo_->currentData().toInt());
    if (mode == VolumetricDisplayMode::MolecularOrbital ||
        (activeWfn_->orbitals.empty() && activeWfn_->preloadedGrids.size() > 1 && mode != VolumetricDisplayMode::None)) {
        onRecomputeVolumetricSurface();
    } else if (mode == VolumetricDisplayMode::None && !activeWfn_->orbitals.empty()) {
        surfaceModeCombo_->setCurrentIndex(1); // Automatically activate MO surface when clicking an orbital!
    }
}

void Mol3DWorkbenchWindow::onSurfaceModeChanged(int) {
    auto mode = static_cast<VolumetricDisplayMode>(surfaceModeCombo_->currentData().toInt());
    QSignalBlocker b(isovalueSpin_);
    if (mode == VolumetricDisplayMode::MolecularOrbital) {
        if (isovalueSpin_->value() < 0.010) isovalueSpin_->setValue(0.0400);
    } else if (mode == VolumetricDisplayMode::WavefunctionCoulombEsp ||
               mode == VolumetricDisplayMode::ImportedEspCube ||
               mode == VolumetricDisplayMode::ApproxChargePotential) {
        isovalueSpin_->setValue(0.0020);
    } else if (mode == VolumetricDisplayMode::TotalElectronDensity) {
        isovalueSpin_->setValue(0.0200);
    } else if (mode == VolumetricDisplayMode::SpinDensity) {
        isovalueSpin_->setValue(0.0050);
    }
    onRecomputeVolumetricSurface();
}

void Mol3DWorkbenchWindow::onRecomputeVolumetricSurface() {
    recomputeVolumetricSurface();
}

bool Mol3DWorkbenchWindow::recomputeVolumetricSurface(const mol3d::VolumetricGrid3D* stagedEspCube,
                                                      const mol3d::KabschResult3D* stagedEspAlignment) {
    const auto mode = static_cast<VolumetricDisplayMode>(surfaceModeCombo_->currentData().toInt());
    if (mode == VolumetricDisplayMode::None || doc_.atoms.empty()) {
        activeSurfaceMesh_ = {};
        multiShellExtraMeshes_.clear();
        updateIdleGpuComputeBadge();
        requestMainViewportUpdate();
        return true;
    }

    const float iso = static_cast<float>(isovalueSpin_->value());
    const float alpha = static_cast<float>(opacitySlider_->value()) / 100.0f;
    mol3d::GridBuildOptions gOpts;
    gOpts.targetAxisPoints = gridQualityCombo_->currentData().toInt();
    gOpts.paddingBohr = (mode == VolumetricDisplayMode::WavefunctionCoulombEsp ||
                         mode == VolumetricDisplayMode::MultiShellElectronCloud) ? 5.2 : 4.5;

    auto formatBackendBadge = [](bool usedVk, const gpu3d::ComputeTelemetry& t, uint64_t tris) -> QString {
        if (usedVk && t.backend == gpu3d::ComputeBackendKind::PhysicalVulkanGpu) {
            return trUi("✓ 物理 GPU 实时计算完成 (%1): %2 采样点, %3 ms, 网格 %4 三角面")
                .arg(QString::fromStdString(t.adapterName))
                .arg(qulonglong(t.processedVoxels))
                .arg(t.computeMs, 0, 'f', 2)
                .arg(qulonglong(tris));
        }
        if (usedVk && t.backend == gpu3d::ComputeBackendKind::SoftwareVulkanIcd) {
            return trUi("✓ Vulkan 软件后端计算完成 (%1): %2 采样点, %3 ms, 网格 %4 三角面")
                .arg(QString::fromStdString(t.adapterName))
                .arg(qulonglong(t.processedVoxels))
                .arg(t.computeMs, 0, 'f', 2)
                .arg(qulonglong(tris));
        }
        return trUi("✓ CPU 多线程计算完成: 网格 %1 三角面").arg(qulonglong(tris));
    };

    // Approximate Partial-Charge Potential mode works even WITHOUT a loaded wavefunction (using a non-mutating scratch EHT copy)!
    if (mode == VolumetricDisplayMode::ApproxChargePotential &&
        (!activeWfn_ || !activeWfn_->attachment.attached || activeWfn_->attachment.staleDueToGeometryEdit ||
         (activeWfn_->orbitals.empty() && activeWfn_->preloadedGrids.empty()))) {
        mol3d::Mol3DDocument scratchDoc = doc_;
        auto ehtRes = mol3d::ExtendedHuckelSolver::computePreview(scratchDoc);
        if (ehtRes.success) {
            auto rep = mol3d::WavefunctionAlignment::analyzeAttachment(scratchDoc, ehtRes.wavefunction);
            mol3d::WavefunctionAlignment::commitAttachment(scratchDoc, ehtRes.wavefunction, rep, false);
            mol3d::VolumetricGrid3D rhoGrid = mol3d::OrbitalCpuEvaluator::makeAlignedSamplingGrid(ehtRes.wavefunction, gOpts);
            gpu3d::ComputeTelemetry rhoTelem{};
            const bool usedGpu = gpu3d::VulkanOrbitalCompute::instance().evaluateElectronDensityGpu(
                ehtRes.wavefunction, false, rhoGrid, &rhoTelem);
            if (!usedGpu) {
                mol3d::OrbitalCpuEvaluator::evaluateElectronDensity(ehtRes.wavefunction, false, rhoGrid);
            }
            mol3d::IsosurfaceMesh3D nextMesh = mol3d::MarchingCubes3D::extractIsosurface(
                rhoGrid, iso, false, {0.9f, 0.9f, 0.9f, alpha}, {0.9f, 0.9f, 0.9f, alpha}, &ehtRes.wavefunction.attachment);
            if (nextMesh.positiveVertices.empty()) {
                QMessageBox::warning(this, trUi("等值面未提取到有效表面"),
                                     trUi("当前等值面阈值未提取到任何有效表面顶点，无法生成静电势着色表面。请调小等值面数值后重试。"));
                return false;
            }
            const bool docHasCharges = std::any_of(doc_.atoms.begin(), doc_.atoms.end(),
                                                   [](const mol3d::Atom3D& a) { return a.hasPartialCharge; });
            const mol3d::Mol3DDocument& chargeDoc = docHasCharges ? doc_ : scratchDoc;
            auto pots = mol3d::OrbitalCpuEvaluator::evaluateApproxChargePotentialAtVertices(chargeDoc, nextMesh.positiveVertices);
            mol3d::MarchingCubes3D::applyEspPotentialColors(nextMesh.positiveVertices, pots, -0.05f, +0.05f, alpha);
            nextMesh.espSource = mol3d::EspColorSource::ApproxAtomicCharges;
            activeSurfaceMesh_ = std::move(nextMesh);
            multiShellExtraMeshes_.clear();
            if (gpuComputeBadgeLabel_) {
                gpuComputeBadgeLabel_->setText(formatBackendBadge(usedGpu, rhoTelem, activeSurfaceMesh_.triangleCount()));
            }
            requestMainViewportUpdate();
            return true;
        }
        activeSurfaceMesh_ = {};
        multiShellExtraMeshes_.clear();
        updateIdleGpuComputeBadge();
        requestMainViewportUpdate();
        return false;
    }

    if (!activeWfn_ || !activeWfn_->attachment.attached || activeWfn_->attachment.staleDueToGeometryEdit) {
        activeSurfaceMesh_ = {};
        multiShellExtraMeshes_.clear();
        updateIdleGpuComputeBadge();
        requestMainViewportUpdate();
        return false;
    }

    const auto& wfn = *activeWfn_;
    auto& gpuCompute = gpu3d::VulkanOrbitalCompute::instance();
    gpu3d::ComputeTelemetry rhoTelem{};
    bool usedGpuRho = false;
    const bool isPreloadedCubeOnly = (wfn.orbitals.empty() && !wfn.preloadedGrids.empty());
    const int selectedCubeIdx = isPreloadedCubeOnly
        ? std::clamp(orbitalTable_->currentRow(), 0, int(wfn.preloadedGrids.size()) - 1)
        : 0;

    // Stage external ESP cube transactionally BEFORE mutating `importedEspCube_` or `activeSurfaceMesh_`!
    mol3d::VolumetricGrid3D localPromptedEspCube;
    mol3d::KabschResult3D localPromptedEspAlign;
    const mol3d::VolumetricGrid3D* activeEspCubeCandidate = stagedEspCube;
    const mol3d::KabschResult3D* activeEspAlignCandidate = stagedEspAlignment;
    if (mode == VolumetricDisplayMode::ImportedEspCube && !activeEspCubeCandidate) {
        if (importedEspCube_) {
            activeEspCubeCandidate = &(*importedEspCube_);
            activeEspAlignCandidate = &importedEspAlignment_;
        } else {
            QString espPath = QFileDialog::getOpenFileName(this, trUi("选择外部静电势 ESP .cube 文件"), QString(),
                                                           trUi("Gaussian Cube (*.cube *.cub)"));
            if (espPath.isEmpty() || !tryLoadAndAlignExternalEspCube(espPath, localPromptedEspCube, localPromptedEspAlign)) {
                return false;
            }
            activeEspCubeCandidate = &localPromptedEspCube;
            activeEspAlignCandidate = &localPromptedEspAlign;
        }
    }

    mol3d::IsosurfaceMesh3D nextSurface;
    std::vector<mol3d::IsosurfaceMesh3D> nextExtraShells;
    QString badgeText;

    if (mode == VolumetricDisplayMode::MolecularOrbital) {
        if (isPreloadedCubeOnly) {
            const auto& cg = wfn.preloadedGrids[size_t(selectedCubeIdx)];
            nextSurface = mol3d::MarchingCubes3D::extractIsosurface(
                cg, iso, true,
                {0.13f, 0.46f, 0.89f, alpha},
                {0.87f, 0.21f, 0.18f, alpha},
                &wfn.attachment);
            badgeText = trUi("✓ Cube 体数据等值面提取完成: 网格 %1 三角面").arg(qulonglong(nextSurface.triangleCount()));
        } else {
            mol3d::VolumetricGrid3D grid = mol3d::OrbitalCpuEvaluator::makeAlignedSamplingGrid(wfn, gOpts);
            int moIdx = orbitalTable_->currentRow();
            if (moIdx < 0 || size_t(moIdx) >= wfn.orbitals.size()) {
                moIdx = std::max(0, wfn.findHomoIndex());
            }
            usedGpuRho = gpuCompute.evaluateMolecularOrbitalGpu(wfn, moIdx, grid, &rhoTelem);
            if (!usedGpuRho) {
                mol3d::OrbitalCpuEvaluator::evaluateMolecularOrbital(wfn, moIdx, grid);
            }
            nextSurface = mol3d::MarchingCubes3D::extractIsosurface(
                grid, iso, true,
                {0.13f, 0.46f, 0.89f, alpha},
                {0.87f, 0.21f, 0.18f, alpha},
                &wfn.attachment);
            badgeText = formatBackendBadge(usedGpuRho, rhoTelem, nextSurface.triangleCount());
        }
    } else if (mode == VolumetricDisplayMode::TotalElectronDensity ||
               mode == VolumetricDisplayMode::SpinDensity) {
        const bool isSpin = (mode == VolumetricDisplayMode::SpinDensity);
        if (isPreloadedCubeOnly) {
            const auto& cg = wfn.preloadedGrids[size_t(selectedCubeIdx)];
            nextSurface = mol3d::MarchingCubes3D::extractIsosurface(
                cg, iso, isSpin,
                isSpin ? ColorRGBA{0.12f, 0.62f, 0.45f, alpha} : ColorRGBA{0.25f, 0.56f, 0.86f, alpha},
                {0.85f, 0.38f, 0.14f, alpha},
                &wfn.attachment);
            badgeText = trUi("✓ Cube 体数据等值面提取完成: 网格 %1 三角面").arg(qulonglong(nextSurface.triangleCount()));
        } else {
            mol3d::VolumetricGrid3D grid = mol3d::OrbitalCpuEvaluator::makeAlignedSamplingGrid(wfn, gOpts);
            usedGpuRho = gpuCompute.evaluateElectronDensityGpu(wfn, isSpin, grid, &rhoTelem);
            if (!usedGpuRho) {
                mol3d::OrbitalCpuEvaluator::evaluateElectronDensity(wfn, isSpin, grid);
            }
            nextSurface = mol3d::MarchingCubes3D::extractIsosurface(
                grid, iso, isSpin,
                isSpin ? ColorRGBA{0.12f, 0.62f, 0.45f, alpha} : ColorRGBA{0.25f, 0.56f, 0.86f, alpha},
                {0.85f, 0.38f, 0.14f, alpha},
                &wfn.attachment);
            badgeText = formatBackendBadge(usedGpuRho, rhoTelem, nextSurface.triangleCount());
        }
    } else if (mode == VolumetricDisplayMode::MultiShellElectronCloud) {
        mol3d::VolumetricGrid3D localGrid;
        const mol3d::VolumetricGrid3D* gridPtr = nullptr;
        if (isPreloadedCubeOnly) {
            gridPtr = &wfn.preloadedGrids[size_t(selectedCubeIdx)];
        } else {
            localGrid = mol3d::OrbitalCpuEvaluator::makeAlignedSamplingGrid(wfn, gOpts);
            usedGpuRho = gpuCompute.evaluateElectronDensityGpu(wfn, false, localGrid, &rhoTelem);
            if (!usedGpuRho) {
                mol3d::OrbitalCpuEvaluator::evaluateElectronDensity(wfn, false, localGrid);
            }
            gridPtr = &localGrid;
        }
        nextSurface = mol3d::MarchingCubes3D::extractIsosurface(
            *gridPtr, 0.0020f, false, {0.38f, 0.68f, 0.96f, 0.18f}, {0, 0, 0, 0}, &wfn.attachment);
        auto midShell = mol3d::MarchingCubes3D::extractIsosurface(
            *gridPtr, 0.0150f, false, {0.16f, 0.48f, 0.88f, 0.34f}, {0, 0, 0, 0}, &wfn.attachment);
        auto coreShell = mol3d::MarchingCubes3D::extractIsosurface(
            *gridPtr, 0.0600f, false, {0.08f, 0.26f, 0.68f, 0.56f}, {0, 0, 0, 0}, &wfn.attachment);
        uint64_t totalTris = nextSurface.triangleCount() + midShell.triangleCount() + coreShell.triangleCount();
        if (!midShell.empty()) nextExtraShells.push_back(std::move(midShell));
        if (!coreShell.empty()) nextExtraShells.push_back(std::move(coreShell));
        badgeText = isPreloadedCubeOnly
            ? trUi("✓ 多层 Cube 电子云提取完成: 网格 %1 三角面").arg(qulonglong(totalTris))
            : formatBackendBadge(usedGpuRho, rhoTelem, totalTris);
    } else if (mode == VolumetricDisplayMode::WavefunctionCoulombEsp ||
               mode == VolumetricDisplayMode::ImportedEspCube ||
               mode == VolumetricDisplayMode::ApproxChargePotential) {
        if (mode == VolumetricDisplayMode::WavefunctionCoulombEsp && isPreloadedCubeOnly &&
            (!wfn.hasKnownCharge ||
             wfn.preloadedGrids[size_t(selectedCubeIdx)].kind != mol3d::VolumetricFieldKind::TotalElectronDensity)) {
            QMessageBox::warning(
                this,
                trUi("Cube 体数据不支持直接库仑静电势积分"),
                trUi("单独导入的 .cube 文件不包含基组波函数与分子净电荷声明，有限盒截断积分会导致静电势正负反号。请改用“外部导入 ESP Cube 着色”或挂载完整波函数文件 (.fchk / .molden / .orca.json / .wfx)。"));
            return false;
        }
        mol3d::VolumetricGrid3D localGrid;
        const mol3d::VolumetricGrid3D* rhoGridPtr = nullptr;
        if (isPreloadedCubeOnly) {
            rhoGridPtr = &wfn.preloadedGrids[size_t(selectedCubeIdx)];
        } else {
            localGrid = mol3d::OrbitalCpuEvaluator::makeAlignedSamplingGrid(wfn, gOpts);
            usedGpuRho = gpuCompute.evaluateElectronDensityGpu(wfn, false, localGrid, &rhoTelem);
            if (!usedGpuRho) {
                mol3d::OrbitalCpuEvaluator::evaluateElectronDensity(wfn, false, localGrid);
            }
            rhoGridPtr = &localGrid;
        }
        nextSurface = mol3d::MarchingCubes3D::extractIsosurface(
            *rhoGridPtr, iso, false, {0.92f, 0.92f, 0.92f, alpha}, {0, 0, 0, 0}, &wfn.attachment);
        if (nextSurface.positiveVertices.empty()) {
            QMessageBox::warning(
                this,
                trUi("等值面未提取到有效表面"),
                trUi("当前等值面阈值未提取到任何有效表面顶点，无法生成静电势着色表面。请调小等值面数值后重试。"));
            return false;
        }

        std::vector<float> potentials;
        gpu3d::ComputeTelemetry espTelem{};
        bool usedGpuEsp = false;
        if (mode == VolumetricDisplayMode::WavefunctionCoulombEsp) {
            usedGpuEsp = gpuCompute.evaluateWavefunctionCoulombEspGpu(
                wfn, *rhoGridPtr, nextSurface.positiveVertices, potentials, &espTelem);
            if (!usedGpuEsp) {
                potentials = mol3d::OrbitalCpuEvaluator::evaluateWavefunctionCoulombEspAtVertices(
                    wfn, *rhoGridPtr, nextSurface.positiveVertices);
            }
            if (potentials.size() != nextSurface.positiveVertices.size()) {
                QMessageBox::warning(this, trUi("波函数库仑静电势未收敛"),
                                     trUi("当前密度网格电子积分未满足电荷守恒容差，已拒绝显示可能反号的静电势表面。"));
                return false;
            }
            nextSurface.espSource = mol3d::EspColorSource::WavefunctionCoulomb;
            if (usedGpuRho && usedGpuEsp) {
                gpu3d::ComputeTelemetry combined = espTelem;
                combined.processedVoxels = rhoTelem.processedVoxels + espTelem.processedVoxels;
                combined.computeMs = rhoTelem.computeMs + espTelem.computeMs;
                badgeText = formatBackendBadge(true, combined, nextSurface.triangleCount());
            } else if (usedGpuRho || usedGpuEsp) {
                badgeText = trUi("✓ 混合 GPU + CPU 计算完成 (密度/静电势): 网格 %1 三角面")
                                .arg(qulonglong(nextSurface.triangleCount()));
            } else {
                badgeText = formatBackendBadge(false, rhoTelem, nextSurface.triangleCount());
            }
        } else if (mode == VolumetricDisplayMode::ImportedEspCube) {
            if (!activeEspCubeCandidate) return false;
            const mol3d::KabschResult3D align = activeEspAlignCandidate ? *activeEspAlignCandidate : mol3d::KabschResult3D{};
            potentials.resize(nextSurface.positiveVertices.size(), 0.0f);
            size_t outsideCount = 0;
            for (size_t v = 0; v < nextSurface.positiveVertices.size(); ++v) {
                const auto& pv = nextSurface.positiveVertices[v].posAngstrom;
                mol3d::Vec3d dispAng{pv.x, pv.y, pv.z};
                mol3d::Vec3d espBohr = (align.valid
                    ? align.inverseToSource(dispAng)
                    : dispAng) * mol3d::kAngstromToBohr;
                bool inside = false;
                potentials[v] = activeEspCubeCandidate->sampleTrilinearBohr(espBohr, &inside);
                if (!inside) ++outsideCount;
            }
            if (outsideCount > 0) {
                QMessageBox::warning(this, trUi("外部 ESP Cube 网格范围不足"),
                                     trUi("共有 %1 个等值面顶点超出外部 ESP Cube 空间边界，已拒绝越界零电势伪着色。")
                                         .arg(qulonglong(outsideCount)));
                return false;
            }
            nextSurface.espSource = mol3d::EspColorSource::ImportedEspCube;
            badgeText = isPreloadedCubeOnly
                ? trUi("✓ 双 Cube (密度 + 外部 ESP) 精确映射完成: 网格 %1 三角面").arg(qulonglong(nextSurface.triangleCount()))
                : formatBackendBadge(usedGpuRho, rhoTelem, nextSurface.triangleCount());
        } else {
            potentials = mol3d::OrbitalCpuEvaluator::evaluateApproxChargePotentialAtVertices(
                doc_, nextSurface.positiveVertices);
            nextSurface.espSource = mol3d::EspColorSource::ApproxAtomicCharges;
            badgeText = isPreloadedCubeOnly
                ? trUi("✓ Cube 等值面 + 原子电荷近似电势完成: 网格 %1 三角面").arg(qulonglong(nextSurface.triangleCount()))
                : formatBackendBadge(usedGpuRho, rhoTelem, nextSurface.triangleCount());
        }
        mol3d::MarchingCubes3D::applyEspPotentialColors(
            nextSurface.positiveVertices, potentials, -0.045f, +0.045f, alpha);
    }

    // Commit staged ESP cube, alignment, and replacement surface mesh atomically ONLY after all validations succeed!
    if (mode == VolumetricDisplayMode::ImportedEspCube && activeEspCubeCandidate &&
        (!importedEspCube_ || activeEspCubeCandidate != &(*importedEspCube_))) {
        importedEspCube_ = *activeEspCubeCandidate;
        importedEspAlignment_ = activeEspAlignCandidate ? *activeEspAlignCandidate : mol3d::KabschResult3D{};
    }
    activeSurfaceMesh_ = std::move(nextSurface);
    multiShellExtraMeshes_ = std::move(nextExtraShells);
    if (gpuComputeBadgeLabel_ && !badgeText.isEmpty()) {
        gpuComputeBadgeLabel_->setText(badgeText);
    }
    requestMainViewportUpdate();
    return true;
}

// ============================================================================
// Floating Periodic Table, Common Valences & Link-Point Fragment Builder
// ============================================================================
void Mol3DWorkbenchWindow::updateElementToolbarButtonSummary() {
    if (!elemToolbarBtn_) return;
    if (builderUsingLibraryFragment_) {
        QString nm = (xdc::i18n::current() == xdc::i18n::Language::Chinese)
            ? QString::fromStdString(activeFragment_.nameZh)
            : QString::fromStdString(activeFragment_.nameEn);
        int paren = nm.indexOf(QLatin1Char('('));
        if (paren > 1) nm = nm.left(paren).trimmed();
        elemToolbarBtn_->setText(trUi("3D 建模工具箱: %1").arg(nm));
        return;
    }
    QString sym;
    if (builderAtomicNumber_ <= 0) {
        sym = builderIsGhostCenter_ ? QStringLiteral("Bq") : QStringLiteral("X");
    } else {
        sym = QString::fromLatin1(mol3d::elementInfo3D(builderAtomicNumber_).symbol);
        if (builderIsGhostCenter_) sym += QStringLiteral("-Bq");
    }
    QString geomShort = coordGeomCombo_ ? coordGeomCombo_->currentText() : QString();
    int paren = geomShort.indexOf(QLatin1Char('('));
    if (paren > 1) geomShort = geomShort.left(paren).trimmed();
    elemToolbarBtn_->setText(trUi("3D 建模工具箱: %1 · %2").arg(sym, geomShort));
}

void Mol3DWorkbenchWindow::onSelectElementForBuilder(int atomicNumber, bool isGhostCenter) {
    builderUsingLibraryFragment_ = false;
    builderAtomicNumber_ = std::clamp(atomicNumber, 0, 118);
    builderIsGhostCenter_ = isGhostCenter;
    if (fragmentListWidget_) {
        QSignalBlocker bl(fragmentListWidget_);
        fragmentListWidget_->clearSelection();
    }
    if (builderBasisGhostCheck_) {
        QSignalBlocker bg(builderBasisGhostCheck_);
        builderBasisGhostCheck_->setEnabled(builderAtomicNumber_ > 0);
        builderBasisGhostCheck_->setChecked(builderAtomicNumber_ > 0 && builderIsGhostCenter_);
    }

    const bool isZh = (xdc::i18n::current() == xdc::i18n::Language::Chinese);
    if (elemSelectedTitleLabel_) {
        if (builderAtomicNumber_ == 0) {
            elemSelectedTitleLabel_->setText(builderIsGhostCenter_
                ? trUi("当前选定: Bq — 纯鬼原子探针 (Z = 0)")
                : trUi("当前选定: X — 几何辅助虚原子 (Z = 0)"));
        } else {
            const auto& el = mol3d::elementInfo3D(builderAtomicNumber_);
            elemSelectedTitleLabel_->setText(
                trUi("当前选定: %1%2 (Z = %3, 标准原子量 %4 u, 共价半径 %5 Å)")
                    .arg(QLatin1String(el.symbol))
                    .arg(builderIsGhostCenter_ ? QStringLiteral("-Bq") : QString())
                    .arg(builderAtomicNumber_)
                    .arg(el.atomicMass, 0, 'f', 3)
                    .arg(el.covalentRadiusAng, 0, 'f', 2));
        }
    }
    if (elemValenceHintLabel_) {
        elemValenceHintLabel_->setText(QString::fromStdString(
            mol3d::Builder3DOps::commonValenceSummaryForElement(builderAtomicNumber_, builderIsGhostCenter_, isZh)));
    }

    // For pure Ghost `Bq`, default link bond to 0.0 (unbonded spatial probe); for real elements, restore 1.0 if currently 0.0
    if (builderBondOrderCombo_) {
        QSignalBlocker bb(builderBondOrderCombo_);
        if (builderAtomicNumber_ == 0 && builderIsGhostCenter_) {
            int unbondedIdx = builderBondOrderCombo_->findData(0.0);
            if (unbondedIdx >= 0) builderBondOrderCombo_->setCurrentIndex(unbondedIdx);
        } else if (builderBondOrderCombo_->currentData().toDouble() <= 0.05) {
            builderBondOrderCombo_->setCurrentIndex(0); // Single (1.0)
        }
    }

    const auto& allPresets = mol3d::Builder3DOps::allCoordinationGeometries();
    const auto common = mol3d::Builder3DOps::commonGeometriesForElement(builderAtomicNumber_);
    const auto defG = mol3d::Builder3DOps::defaultGeometryForElement(builderAtomicNumber_);

    QSignalBlocker b(coordGeomCombo_);
    coordGeomCombo_->clear();
    int defIdx = 0;
    std::unordered_set<int> addedGeoms;
    for (const auto& g : common) {
        for (const auto& pr : allPresets) {
            if (pr.geometry == g) {
                QString lbl = isZh ? QString::fromStdString(pr.displayNameZh) : QString::fromStdString(pr.displayNameEn);
                if (g == defG) defIdx = coordGeomCombo_->count();
                coordGeomCombo_->addItem(trUi("★ ") + lbl, int(g));
                addedGeoms.insert(int(g));
                break;
            }
        }
    }
    // Expose all remaining coordination geometries too so quantum modeling is never restricted!
    if (builderAtomicNumber_ > 0) {
        for (const auto& pr : allPresets) {
            if (addedGeoms.count(int(pr.geometry))) continue;
            QString lbl = isZh ? QString::fromStdString(pr.displayNameZh) : QString::fromStdString(pr.displayNameEn);
            coordGeomCombo_->addItem(lbl, int(pr.geometry));
        }
    }
    coordGeomCombo_->setCurrentIndex(defIdx);
    refreshPeriodicTableTileColors();
    rebuildElementGeometryStrip();
    rebuildActiveElementBuilderFragment();
}

void Mol3DWorkbenchWindow::onBuilderCoordGeomChanged(int) {
    builderUsingLibraryFragment_ = false;
    rebuildActiveElementBuilderFragment();
    setActiveToolMode(Mol3DToolMode::BuildSplice);
}

void Mol3DWorkbenchWindow::rebuildActiveElementBuilderFragment() {
    if (!coordGeomCombo_ || coordGeomCombo_->count() == 0) return;
    builderUsingLibraryFragment_ = false;
    auto geom = static_cast<mol3d::ElementCoordGeometry>(coordGeomCombo_->currentData().toInt());
    double bo = builderBondOrderCombo_ ? builderBondOrderCombo_->currentData().toDouble() : 1.0;
    activeFragment_ = mol3d::Builder3DOps::makeElementFragment(builderAtomicNumber_, geom, bo, builderIsGhostCenter_);
    int pol = builderSplicePolicyCombo_ ? builderSplicePolicyCombo_->currentData().toInt() : 0;
    activeFragment_.preferReplaceTerminalH = (pol == 0);
    activeFragment_.transmuteTargetElementOnly = (pol == 2);
    fragCamera_.fitToDocument(activeFragment_.fragmentDoc);
    updateFragmentLinkPointLabel();
    updateElementToolbarButtonSummary();
    syncElementGeometryStripHighlight();
    syncBuilderGridHighlights();
    requestFragViewportUpdate();
}

void Mol3DWorkbenchWindow::onBuilderLibraryItemClicked(int row) {
    if (row < 0 || size_t(row) >= fragmentLibrary_.size()) return;
    builderUsingLibraryFragment_ = true;
    activeFragment_ = fragmentLibrary_[size_t(row)];
    if (builderBondOrderCombo_) {
        double bo = builderBondOrderCombo_->currentData().toDouble();
        activeFragment_.attachmentBondOrder = (bo <= 0.05) ? 0.0 : bo;
    }
    int pol = builderSplicePolicyCombo_ ? builderSplicePolicyCombo_->currentData().toInt() : 0;
    activeFragment_.preferReplaceTerminalH = (pol == 0);
    activeFragment_.transmuteTargetElementOnly = false;
    fragCamera_.fitToDocument(activeFragment_.fragmentDoc);
    setActiveToolMode(Mol3DToolMode::BuildSplice);
    refreshPeriodicTableTileColors();
    syncElementGeometryStripHighlight();
    updateFragmentLinkPointLabel();
    updateElementToolbarButtonSummary();
    requestFragViewportUpdate();
}

void Mol3DWorkbenchWindow::updateFragmentLinkPointLabel() {
    if (!linkPointBadgeLabel_) return;
    const auto& fd = activeFragment_.fragmentDoc;
    int li = activeFragment_.linkAtomIndex;
    if (li >= 0 && size_t(li) < fd.atoms.size()) {
        const auto& a = fd.atoms[size_t(li)];
        QString role = (a.atomicNumber == 1 && !a.isGhost && fd.neighborsOf(li, false).size() == 1)
            ? trUi("端基连接氢 (拼接时消除该 H 并沿此键轴低位阻对接)")
            : trUi("骨架原子直接连接点");
        linkPointBadgeLabel_->setText(
            trUi("★ 当前连接点 (Link Point): #%1 %2 — %3")
                .arg(li + 1)
                .arg(QString::fromStdString(a.displaySymbol()))
                .arg(role));
    } else {
        linkPointBadgeLabel_->setText(trUi("★ 点击上方预览小窗任意原子指定连接点"));
    }
}

void Mol3DWorkbenchWindow::onFragMousePressed(QPointF logicalPos, Qt::MouseButton button, Qt::KeyboardModifiers) {
    fragDragStart_ = logicalPos;
    fragLastMouse_ = logicalPos;
    fragIsDragging_ = false;
    Q_UNUSED(button);
}

void Mol3DWorkbenchWindow::onFragMouseMoved(QPointF logicalPos, Qt::MouseButtons buttons, Qt::KeyboardModifiers) {
    QPointF d = logicalPos - fragLastMouse_;
    if (!fragIsDragging_ && (logicalPos - fragDragStart_).manhattanLength() > 4.0) {
        fragIsDragging_ = true;
    }
    fragLastMouse_ = logicalPos;
    if (!fragIsDragging_) return;

    if (buttons & Qt::LeftButton) {
        mol3d::Quatd qYaw = mol3d::Quatd::fromAxisAngle({0.0, 1.0, 0.0}, d.x() * 0.011);
        mol3d::Quatd qPitch = mol3d::Quatd::fromAxisAngle({1.0, 0.0, 0.0}, d.y() * 0.011);
        fragCamera_.orientation = (qYaw * qPitch * fragCamera_.orientation).normalized();
        requestFragViewportUpdate();
    } else if (buttons & Qt::RightButton) {
        fragCamera_.distance = std::clamp(fragCamera_.distance * std::exp(d.y() * 0.01), 1.5, 80.0);
        requestFragViewportUpdate();
    }
}

void Mol3DWorkbenchWindow::onFragMouseReleased(QPointF logicalPos, Qt::MouseButton button, Qt::KeyboardModifiers) {
    if (!fragIsDragging_ && button == Qt::LeftButton && fragViewportContainer_) {
        int hit = gpu3d::Mol3DSceneBatchBuilder::pickAtom(
            activeFragment_.fragmentDoc, fragCamera_, logicalPos,
            fragViewportContainer_->size(), gpu3d::Mol3DRepresentation::BallAndStick, true);
        if (hit >= 0) {
            activeFragment_.linkAtomIndex = hit;
            setActiveToolMode(Mol3DToolMode::BuildSplice);
            updateFragmentLinkPointLabel();
            requestFragViewportUpdate();
        }
    }
    fragIsDragging_ = false;
}

void Mol3DWorkbenchWindow::onFragWheelScrolled(QPointF, QPoint pixelDelta, QPoint angleDelta, Qt::KeyboardModifiers) {
    double dy = !pixelDelta.isNull() ? pixelDelta.y() : (angleDelta.y() / 4.0);
    fragCamera_.distance = std::clamp(fragCamera_.distance * std::exp(-dy * 0.004), 1.5, 80.0);
    requestFragViewportUpdate();
}

// ============================================================================
// 3D 1:1 Main 3D Viewport Gestures & Picking
// ============================================================================
void Mol3DWorkbenchWindow::onMainMousePressed(QPointF logicalPos, Qt::MouseButton button, Qt::KeyboardModifiers mods) {
    // Unconditionally request raise() on viewport click (covers X11 focus-follows-mouse where isActiveWindow() may already be true!),
    // and activateWindow() when unfocused so unpinned floating tool windows cleanly sink behind the main 3D window!
    if (isVisible()) {
        raise();
        if (!isActiveWindow()) {
            activateWindow();
        }
    }
    dragStartPos_ = logicalPos;
    lastMousePos_ = logicalPos;
    activeDragButton_ = button;
    pressModifiers_ = mods;
    isDragging_ = false;
    fragmentEditUndoPushed_ = false;

    const bool altOrTab = (mods & Qt::AltModifier) || tabKeyHeld_;
    if (button == Qt::LeftButton && !altOrTab &&
        (toolMode_ == Mol3DToolMode::LassoSelect || toolMode_ == Mol3DToolMode::LassoDeselect)) {
        viewOpts_.lassoIsDeselect = (toolMode_ == Mol3DToolMode::LassoDeselect);
        viewOpts_.lassoLogicalPoints.clear();
        viewOpts_.lassoLogicalPoints.push_back(logicalPos);
    }

    if (mainViewportContainer_) {
        mainViewportContainer_->setFocus();
        const mol3d::Mol3DDocument shownDoc = displayedDocumentForInteraction();
        pressedAtomIndex_ = gpu3d::Mol3DSceneBatchBuilder::pickAtom(
            shownDoc, mainCamera_, logicalPos, mainViewportContainer_->size(),
            viewOpts_.representation, viewOpts_.showHydrogens, viewOpts_.sphereScale, &viewOpts_.selectedAtoms);
    } else {
        pressedAtomIndex_ = -1;
    }
}

void Mol3DWorkbenchWindow::onMainMouseMoved(QPointF logicalPos, Qt::MouseButtons buttons, Qt::KeyboardModifiers mods) {
    const QPointF delta = logicalPos - lastMousePos_;
    if (!isDragging_ && (logicalPos - dragStartPos_).manhattanLength() > 4.0) {
        isDragging_ = true;
    }
    lastMousePos_ = logicalPos;
    if (!isDragging_ || buttons == Qt::NoButton) return;

    const bool altOrTabFragmentGesture = (mods & Qt::AltModifier) || tabKeyHeld_;

    // Freehand Bulk Lasso Select / Lasso Deselect Sweep!
    if ((buttons & Qt::LeftButton) && !altOrTabFragmentGesture &&
        (toolMode_ == Mol3DToolMode::LassoSelect || toolMode_ == Mol3DToolMode::LassoDeselect)) {
        viewOpts_.lassoIsDeselect = (toolMode_ == Mol3DToolMode::LassoDeselect);
        if (viewOpts_.lassoLogicalPoints.empty() ||
            (logicalPos - viewOpts_.lassoLogicalPoints.back()).manhattanLength() >= 2.5) {
            viewOpts_.lassoLogicalPoints.push_back(logicalPos);
            requestMainViewportUpdate();
        }
        return;
    }
    // `camRot` is world-to-view (`v_view = R * (v_world - pivot)`), so world-space camera basis vectors are `R^T * e_i` (rows of `camRot`)!
    const mol3d::Mat3d camRot = mainCamera_.orientation.toMatrix();
    const mol3d::Vec3d camRight{camRot.m[0][0], camRot.m[0][1], camRot.m[0][2]};
    const mol3d::Vec3d camUp{camRot.m[1][0], camRot.m[1][1], camRot.m[1][2]};
    const mol3d::Vec3d camFwd{camRot.m[2][0], camRot.m[2][1], camRot.m[2][2]};

    // Option (Alt) / Tab + Drag: Genuine 3D Cartesian Coordinate Modification (Fragment or Selected Atom Subset)!
    if (altOrTabFragmentGesture && ((buttons & Qt::LeftButton) || (buttons & Qt::RightButton)) && !doc_.atoms.empty()) {
        int seedAtom = (pressedAtomIndex_ >= 0) ? pressedAtomIndex_
                     : (!viewOpts_.selectedAtoms.empty() ? viewOpts_.selectedAtoms.back() : 0);
        const bool transformSelectionSubset =
            !viewOpts_.selectedAtoms.empty() &&
            (pressedAtomIndex_ < 0 ||
             std::find(viewOpts_.selectedAtoms.begin(), viewOpts_.selectedAtoms.end(), pressedAtomIndex_) !=
                 viewOpts_.selectedAtoms.end());

        if (!fragmentEditUndoPushed_) {
            pushUndoState(trUi("真实三维坐标旋转/平移"));
            fragmentEditUndoPushed_ = true;
        }
        const bool doTranslate = (mods & Qt::ShiftModifier) || (buttons & Qt::RightButton);
        if (doTranslate) {
            // Option/Alt + Shift + Left-Drag (or Option/Alt + Right-Drag): Real 3D World-Plane Coordinate Translation
            double pxScale = mainCamera_.distance * 0.0022;
            mol3d::Vec3d worldDelta = camRight * (delta.x() * pxScale) + camUp * (-delta.y() * pxScale);
            if (transformSelectionSubset) {
                mol3d::Builder3DOps::translateAtomSubset(doc_, viewOpts_.selectedAtoms, worldDelta);
            } else {
                mol3d::Builder3DOps::translateConnectedFragment(doc_, seedAtom, worldDelta);
            }
        } else {
            // Option/Alt / Tab + Left-Drag: Real 3D World Coordinate Rotation around selection/fragment centroid
            mol3d::Quatd q1 = mol3d::Quatd::fromAxisAngle(camUp, delta.x() * 0.010);
            mol3d::Quatd q2 = mol3d::Quatd::fromAxisAngle(camRight, delta.y() * 0.010);
            if (transformSelectionSubset) {
                mol3d::Builder3DOps::rotateAtomSubset(doc_, viewOpts_.selectedAtoms, (q1 * q2).normalized());
            } else {
                mol3d::Builder3DOps::rotateConnectedFragment(doc_, seedAtom, (q1 * q2).normalized());
            }
        }
        checkWavefunctionGeometryStaleness();
        updateSelectionAndSmartSlidePanel();
        requestMainViewportUpdate();
        statusBar()->showMessage(
            doTranslate
                ? trUi("【真实三维坐标编辑 Option/Alt】已平移%1真实笛卡尔坐标 ΔXYZ (按 ⌘Z 可撤销)")
                      .arg(transformSelectionSubset ? trUi("选中原子子集") : trUi("当前连接分子片段"))
                : trUi("【真实三维坐标编辑 Option/Alt】已旋转%1真实笛卡尔坐标 (按 ⌘Z 可撤销)")
                      .arg(transformSelectionSubset ? trUi("选中原子子集") : trUi("当前连接分子片段")),
            3000);
        return;
    }

    // Standard 3D Camera Navigation:
    if ((buttons & Qt::MiddleButton) || ((buttons & Qt::LeftButton) && (mods & Qt::ShiftModifier))) {
        // Shift + Left-Drag or Middle-Drag -> View-plane XY Pan
        double panScale = mainCamera_.distance * 0.0018;
        mainCamera_.panViewOffset.x += delta.x() * panScale;
        mainCamera_.panViewOffset.y -= delta.y() * panScale;
        requestMainViewportUpdate();
    } else if (buttons & Qt::RightButton) {
        // 3D Signature Right-Drag (and macOS Ctrl+Left-Drag):
        // Horizontal dx -> Screen-normal Z-axis Roll; Vertical dy -> Smooth Exponential Zoom!
        if (std::abs(delta.x()) > 0.0) {
            mol3d::Quatd qRoll = mol3d::Quatd::fromAxisAngle({0.0, 0.0, 1.0}, -delta.x() * 0.0085);
            mainCamera_.orientation = (qRoll * mainCamera_.orientation).normalized();
        }
        if (std::abs(delta.y()) > 0.0) {
            mainCamera_.distance = std::clamp(mainCamera_.distance * std::exp(delta.y() * 0.0085), 1.2, 400.0);
        }
        requestMainViewportUpdate();
    } else if (buttons & Qt::LeftButton) {
        // Left-Drag -> Smooth Gimbal-Lock-Free 3D View-Space Trackball X/Y Orbit
        Q_UNUSED(camFwd);
        mol3d::Quatd qYaw = mol3d::Quatd::fromAxisAngle({0.0, 1.0, 0.0}, delta.x() * 0.0095);
        mol3d::Quatd qPitch = mol3d::Quatd::fromAxisAngle({1.0, 0.0, 0.0}, delta.y() * 0.0095);
        mainCamera_.orientation = (qYaw * qPitch * mainCamera_.orientation).normalized();
        requestMainViewportUpdate();
    }
}

void Mol3DWorkbenchWindow::onMainMouseReleased(QPointF logicalPos, Qt::MouseButton button, Qt::KeyboardModifiers mods) {
    if (button == Qt::LeftButton && !viewOpts_.lassoLogicalPoints.empty()) {
        std::vector<QPointF> pts = std::move(viewOpts_.lassoLogicalPoints);
        viewOpts_.lassoLogicalPoints.clear();
        if (isDragging_ && pts.size() >= 3 && mainViewportContainer_) {
            QPolygonF poly;
            poly.reserve(int(pts.size()) + 1);
            for (const QPointF& pt : pts) poly.push_back(pt);
            poly.push_back(logicalPos);
            const bool desel = (toolMode_ == Mol3DToolMode::LassoDeselect);
            const int changed = applyLassoSelectionPolygon(poly, mainViewportContainer_->size(), desel);
            statusBar()->showMessage(
                desel
                    ? trUi("套索大范围减选完成：已取消选中 %1 个原子（当前剩余选中 %2 个）")
                          .arg(changed).arg(viewOpts_.selectedAtoms.size())
                    : trUi("套索大范围框选完成：新增选中 %1 个原子（当前共选中 %2 个）")
                          .arg(changed).arg(viewOpts_.selectedAtoms.size()),
                3500);
            isDragging_ = false;
            activeDragButton_ = Qt::NoButton;
            return;
        }
        requestMainViewportUpdate();
    }

    if (!isDragging_ && button == Qt::LeftButton && mainViewportContainer_) {
        const QSize vpSize = mainViewportContainer_->size();
        const mol3d::Mol3DDocument shownDoc = displayedDocumentForInteraction();

        if (toolMode_ == Mol3DToolMode::DeleteAtomBond) {
            const gpu3d::Mol3DPickHit hit = gpu3d::Mol3DSceneBatchBuilder::pickAtomOrBond(
                shownDoc, mainCamera_, logicalPos, vpSize,
                viewOpts_.representation, viewOpts_.showHydrogens,
                viewOpts_.sphereScale, viewOpts_.bondRadiusScale, viewOpts_.showMultipleBonds,
                &viewOpts_.selectedAtoms);
            if (hit.kind == gpu3d::Mol3DPickHit::Kind::Atom && hit.index >= 0 && size_t(hit.index) < doc_.atoms.size()) {
                pushUndoState(trUi("删除原子"));
                doc_.removeAtomAndRemap(hit.index);
                viewOpts_.selectedAtoms.clear();
                checkWavefunctionGeometryStaleness();
                updateSelectionAndSmartSlidePanel();
                updateInquireAndStatusReadout();
                requestMainViewportUpdate();
            } else if (hit.kind == gpu3d::Mol3DPickHit::Kind::Bond && hit.index >= 0 && size_t(hit.index) < doc_.bonds.size()) {
                pushUndoState(trUi("删除化学键"));
                doc_.bonds.erase(doc_.bonds.begin() + hit.index);
                mol3d::Builder3DOps::assignFragmentIdsByConnectivity(doc_);
                checkWavefunctionGeometryStaleness();
                requestMainViewportUpdate();
            }
        } else {
            const int hitAtom = gpu3d::Mol3DSceneBatchBuilder::pickAtom(
                shownDoc, mainCamera_, logicalPos, vpSize,
                viewOpts_.representation, viewOpts_.showHydrogens, viewOpts_.sphereScale, &viewOpts_.selectedAtoms);

            if (toolMode_ == Mol3DToolMode::ViewAndInquire ||
                toolMode_ == Mol3DToolMode::LassoSelect ||
                toolMode_ == Mol3DToolMode::LassoDeselect) {
                if (hitAtom >= 0) {
                    auto it = std::find(viewOpts_.selectedAtoms.begin(), viewOpts_.selectedAtoms.end(), hitAtom);
                    if (toolMode_ == Mol3DToolMode::LassoDeselect) {
                        if (it != viewOpts_.selectedAtoms.end()) viewOpts_.selectedAtoms.erase(it);
                    } else if (toolMode_ == Mol3DToolMode::LassoSelect) {
                        if (it != viewOpts_.selectedAtoms.end()) viewOpts_.selectedAtoms.erase(it);
                        else viewOpts_.selectedAtoms.push_back(hitAtom);
                    } else if (it != viewOpts_.selectedAtoms.end()) {
                        viewOpts_.selectedAtoms.erase(it);
                    } else {
                        if (!(mods & Qt::ShiftModifier) && viewOpts_.selectedAtoms.size() >= 4) {
                            viewOpts_.selectedAtoms.clear();
                        }
                        viewOpts_.selectedAtoms.push_back(hitAtom);
                    }
                } else {
                    viewOpts_.selectedAtoms.clear();
                }
                updateSelectionAndSmartSlidePanel();
                updateInquireAndStatusReadout();
                requestMainViewportUpdate();
            } else if (toolMode_ == Mol3DToolMode::BuildSplice) {
                if (hitAtom >= 0) {
                    const mol3d::Mol3DDocument beforeSplice = doc_;
                    double chosenDihedral = 0.0;
                    if (mol3d::Builder3DOps::spliceFragmentOntoDocument(doc_, hitAtom, activeFragment_, {0, 0, 0}, &chosenDihedral)) {
                        if (undoStack_.size() >= 50) undoStack_.pop_front();
                        undoStack_.push_back(beforeSplice);
                        redoStack_.clear();
                        mol3d::Builder3DOps::assignFragmentIdsByConnectivity(doc_);
                        viewOpts_.selectedAtoms.clear();
                        checkWavefunctionGeometryStaleness();
                        updateSelectionAndSmartSlidePanel();
                        updateInquireAndStatusReadout();
                        if (activeFragment_.transmuteTargetElementOnly) {
                            statusBar()->showMessage(trUi("已原位替换原子元素/鬼原子类型"), 3500);
                        } else if (activeFragment_.attachmentBondOrder <= 0.05) {
                            statusBar()->showMessage(trUi("已在目标原子旁无键放置探针/独立片段"), 3500);
                        } else {
                            statusBar()->showMessage(
                                trUi("已完成低位阻无价态限制拼接 (最优二面角 = %1°)").arg(chosenDihedral, 0, 'f', 1), 4000);
                        }
                    }
                    requestMainViewportUpdate();
                } else if (doc_.atoms.empty() || (mods & Qt::ShiftModifier) ||
                           (activeFragment_.fragmentDoc.atoms.size() == 1 &&
                            activeFragment_.fragmentDoc.atoms[0].atomicNumber == 0)) {
                    // Place detached fragment at focal plane intersection
                    mol3d::Vec3d rayO, rayD;
                    mainCamera_.logicalScreenToWorldRay(logicalPos, vpSize, rayO, rayD);
                    const mol3d::Mat3d camRot = mainCamera_.orientation.toMatrix();
                    mol3d::Vec3d planeN{camRot.m[2][0], camRot.m[2][1], camRot.m[2][2]};
                    double denom = rayD.dot(planeN);
                    mol3d::Vec3d placePos = mainCamera_.pivot;
                    if (std::abs(denom) > 1e-6) {
                        double t = (mainCamera_.pivot - rayO).dot(planeN) / denom;
                        if (t > 0.1 && t < 500.0) placePos = rayO + rayD * t;
                    }
                    pushUndoState(trUi("放置新三维片段"));
                    mol3d::Builder3DOps::spliceFragmentOntoDocument(doc_, -1, activeFragment_, placePos);
                    mol3d::Builder3DOps::assignFragmentIdsByConnectivity(doc_);
                    viewOpts_.selectedAtoms.clear();
                    if (doc_.atoms.size() == activeFragment_.fragmentDoc.atoms.size()) {
                        mainCamera_.fitToDocument(doc_);
                    }
                    checkWavefunctionGeometryStaleness();
                    updateSelectionAndSmartSlidePanel();
                    updateInquireAndStatusReadout();
                    requestMainViewportUpdate();
                }
            }
        }
    }
    isDragging_ = false;
    activeDragButton_ = Qt::NoButton;
}

void Mol3DWorkbenchWindow::onMainMouseDoubleClicked(QPointF logicalPos, Qt::MouseButton button, Qt::KeyboardModifiers) {
    if (button != Qt::LeftButton || !mainViewportContainer_) return;
    const mol3d::Mol3DDocument shownDoc = displayedDocumentForInteraction();
    int hit = gpu3d::Mol3DSceneBatchBuilder::pickAtom(
        shownDoc, mainCamera_, logicalPos, mainViewportContainer_->size(),
        viewOpts_.representation, viewOpts_.showHydrogens, viewOpts_.sphereScale, &viewOpts_.selectedAtoms);
    if (hit < 0) {
        mainCamera_.fitToDocument(shownDoc);
        requestMainViewportUpdate();
    }
}

void Mol3DWorkbenchWindow::onMainWheelScrolled(QPointF, QPoint pixelDelta, QPoint angleDelta, Qt::KeyboardModifiers mods) {
    double dy = !pixelDelta.isNull() ? pixelDelta.y() : (angleDelta.y() / 4.0);
    if (((mods & Qt::AltModifier) || tabKeyHeld_) && !doc_.atoms.empty()) {
        // Option/Alt + Scroll Wheel: Genuine 3D Depth Translation along camera line-of-sight!
        pushUndoState(trUi("三维深度坐标平移"));
        const mol3d::Mat3d camRot = mainCamera_.orientation.toMatrix();
        const mol3d::Vec3d camFwd{camRot.m[2][0], camRot.m[2][1], camRot.m[2][2]};
        const mol3d::Vec3d dz = camFwd * (-dy * 0.008 * std::max(1.0, mainCamera_.distance * 0.15));
        if (!viewOpts_.selectedAtoms.empty()) {
            mol3d::Builder3DOps::translateAtomSubset(doc_, viewOpts_.selectedAtoms, dz);
        } else {
            mol3d::Builder3DOps::translateConnectedFragment(doc_, 0, dz);
        }
        checkWavefunctionGeometryStaleness();
        updateSelectionAndSmartSlidePanel();
        requestMainViewportUpdate();
        statusBar()->showMessage(trUi("【真实三维坐标编辑 Option/Alt+滚轮】已沿视线深度方向平移真实笛卡尔坐标 (按 ⌘Z 可撤销)"), 3000);
        return;
    }
    mainCamera_.distance = std::clamp(mainCamera_.distance * std::exp(-dy * 0.0038), 1.2, 400.0);
    requestMainViewportUpdate();
}

void Mol3DWorkbenchWindow::onMainPinchZoomed(QPointF, float scaleDelta) {
    // Qt QNativeGestureEvent(Qt::ZoomNativeGesture) reports fractional incremental delta around 0.0 (e.g. +0.03)
    const double factor = std::clamp(1.0 + double(scaleDelta), 0.25, 4.0);
    if (std::abs(factor - 1.0) > 1e-4) {
        mainCamera_.distance = std::clamp(mainCamera_.distance / factor, 1.2, 400.0);
        requestMainViewportUpdate();
    }
}

void Mol3DWorkbenchWindow::onMainTwoFingerRotated(QPointF, float angleDegDelta) {
    mol3d::Quatd qRoll = mol3d::Quatd::fromAxisAngle({0.0, 0.0, 1.0}, angleDegDelta * mol3d::kDegToRadD);
    mainCamera_.orientation = (qRoll * mainCamera_.orientation).normalized();
    requestMainViewportUpdate();
}

void Mol3DWorkbenchWindow::onMainContextMenu(QPointF logicalPos, QPoint globalPos) {
    int hitAtom = -1;
    if (mainViewportContainer_) {
        const mol3d::Mol3DDocument shownDoc = displayedDocumentForInteraction();
        hitAtom = gpu3d::Mol3DSceneBatchBuilder::pickAtom(
            shownDoc, mainCamera_, logicalPos, mainViewportContainer_->size(),
            viewOpts_.representation, viewOpts_.showHydrogens, viewOpts_.sphereScale, &viewOpts_.selectedAtoms);
    }

    QMenu menu(this);

    // 1. Global 3D Viewport Atom Element Labels (`C`) & File Serial Index Labels (`(7,C)`) + Color Preferences
    auto* ctxElemLbl = menu.addAction(trUi("显示所有原子元素标签 (如 C)"));
    ctxElemLbl->setCheckable(true);
    ctxElemLbl->setChecked(viewOpts_.showAtomElementLabels);
    connect(ctxElemLbl, &QAction::toggled, this, &Mol3DWorkbenchWindow::setAtomElementLabelsVisible);

    auto* ctxIdxLbl = menu.addAction(trUi("显示实际文件原子序号 (如 (7,C))"));
    ctxIdxLbl->setCheckable(true);
    ctxIdxLbl->setChecked(viewOpts_.showAtomIndexLabels);
    connect(ctxIdxLbl, &QAction::toggled, this, &Mol3DWorkbenchWindow::setAtomIndexLabelsVisible);

    menu.addAction(trUi("颜色偏好设置 (标签文字颜色 / 元素配色)…"),
                   this, &Mol3DWorkbenchWindow::onOpenColorPreferencesDialog);
    menu.addSeparator();

    // 2. Bulk Selection & Lasso Shortcuts
    menu.addAction(trUi("套索大范围框选原子 (L)"), this, [this]() {
        setActiveToolMode(Mol3DToolMode::LassoSelect);
    });
    menu.addAction(trUi("套索大范围减选原子 (Shift+L)"), this, [this]() {
        setActiveToolMode(Mol3DToolMode::LassoDeselect);
    });
    menu.addAction(trUi("全选所有原子 (⌘A)"), this, &Mol3DWorkbenchWindow::onSelectAllAtoms);
    if (!viewOpts_.selectedAtoms.empty()) {
        menu.addAction(trUi("清空原子选区 (Esc)"), this, &Mol3DWorkbenchWindow::onClearAtomSelection);
    }
    menu.addSeparator();

    if (hitAtom >= 0 && size_t(hitAtom) < doc_.atoms.size()) {
        auto& a = doc_.atoms[size_t(hitAtom)];
        const auto& el = mol3d::elementInfo3D(a.atomicNumber);
        menu.addSection(QStringLiteral("#%1 %2 (Frag %3)")
                            .arg(hitAtom + 1)
                            .arg(QString::fromStdString(a.displaySymbol()))
                            .arg(a.fragmentId));

        menu.addAction(trUi("在此原子上无限制追加 +1 个氢原子"), this, [this, hitAtom]() {
            pushUndoState(trUi("追加单氢"));
            mol3d::Builder3DOps::appendSingleHydrogenUnrestricted(doc_, hitAtom, 1.0);
            checkWavefunctionGeometryStaleness();
            updateSelectionAndSmartSlidePanel();
            updateInquireAndStatusReadout();
            requestMainViewportUpdate();
        });

        menu.addAction(trUi("原位替换为当前选定元素/鬼原子"), this, [this, hitAtom]() {
            pushUndoState(trUi("原位替换元素"));
            mol3d::BuilderFragment3D tf = activeFragment_;
            tf.transmuteTargetElementOnly = true;
            mol3d::Builder3DOps::spliceFragmentOntoDocument(doc_, hitAtom, tf);
            checkWavefunctionGeometryStaleness();
            updateSelectionAndSmartSlidePanel();
            updateInquireAndStatusReadout();
            requestMainViewportUpdate();
        });

        if (a.atomicNumber > 0) {
            auto* bqToggle = menu.addAction(trUi("设为带基组鬼原子 (-Bq / ORCA :，BSSE)"));
            bqToggle->setCheckable(true);
            bqToggle->setChecked(a.isGhost);
            connect(bqToggle, &QAction::toggled, this, [this, hitAtom](bool on) {
                pushUndoState(trUi("切换带基组鬼原子"));
                doc_.atoms[size_t(hitAtom)].isGhost = on;
                checkWavefunctionGeometryStaleness();
                updateInquireAndStatusReadout();
                requestMainViewportUpdate();
            });

            QMenu* isoMenu = menu.addMenu(trUi("指定该原子同位素 (Isotope)"));
            auto* natAct = isoMenu->addAction(trUi("天然丰度 (%1 u)").arg(el.atomicMass, 0, 'f', 3));
            natAct->setCheckable(true);
            natAct->setChecked(a.isotope == 0 && a.customMassAmu <= 0.05);
            connect(natAct, &QAction::triggered, this, [this, hitAtom]() {
                if (size_t(hitAtom) >= doc_.atoms.size()) return;
                auto& atom = doc_.atoms[size_t(hitAtom)];
                if (atom.isotope == 0 && atom.customMassAmu <= 0.05) return;
                pushUndoState(trUi("修改原子同位素/力常数"));
                atom.isotope = 0;
                atom.customMassAmu = 0.0;
                if (doc_.cartesianHessian.valid) mol3d::SpectroscopyAndHessian::recomputeVibrationsFromHessian(doc_);
                advanceMetadataMutationEpoch();
                if (analysisDialog_) analysisDialog_->syncFromDocument(-1, docMutationEpoch_);
                refreshCoordinateEditorTables();
                updateInquireAndStatusReadout();
            });
            for (const auto& opt : mol3d::commonIsotopesForElement3D(a.atomicNumber)) {
                auto* ia = isoMenu->addAction(QStringLiteral("%1 (%2 u)").arg(QLatin1String(opt.label)).arg(opt.exactMassAmu, 0, 'f', 5));
                ia->setCheckable(true);
                ia->setChecked(a.isotope == opt.massNumber);
                connect(ia, &QAction::triggered, this, [this, hitAtom, massN = opt.massNumber]() {
                    if (size_t(hitAtom) >= doc_.atoms.size()) return;
                    auto& atom = doc_.atoms[size_t(hitAtom)];
                    if (atom.isotope == massN && atom.customMassAmu <= 0.05) return;
                    pushUndoState(trUi("修改原子同位素/力常数"));
                    atom.isotope = massN;
                    atom.customMassAmu = 0.0;
                    if (doc_.cartesianHessian.valid) mol3d::SpectroscopyAndHessian::recomputeVibrationsFromHessian(doc_);
                    advanceMetadataMutationEpoch();
                    if (analysisDialog_) analysisDialog_->syncFromDocument(-1, docMutationEpoch_);
                    refreshCoordinateEditorTables();
                    updateInquireAndStatusReadout();
                });
            }
        }

        auto* freezeAct = menu.addAction(trUi("在量化计算中冻结该原子坐标 (Freeze -1)"));
        freezeAct->setCheckable(true);
        freezeAct->setChecked(a.frozen);
        connect(freezeAct, &QAction::toggled, this, [this, hitAtom](bool on) {
            if (size_t(hitAtom) >= doc_.atoms.size() || doc_.atoms[size_t(hitAtom)].frozen == on) return;
            pushUndoState(trUi("修改原子冻结状态"));
            doc_.atoms[size_t(hitAtom)].frozen = on;
            advanceMetadataMutationEpoch();
            refreshCoordinateEditorTables();
        });

        menu.addAction(trUi("删除该原子"), this, [this, hitAtom]() {
            pushUndoState(trUi("删除原子"));
            doc_.removeAtomAndRemap(hitAtom);
            viewOpts_.selectedAtoms.clear();
            checkWavefunctionGeometryStaleness();
            updateSelectionAndSmartSlidePanel();
            requestMainViewportUpdate();
        });
        menu.addSeparator();
    }

    if (!viewOpts_.selectedAtoms.empty()) {
        menu.addAction(trUi("在选中原子中心添加鬼原子 Bq — NICS(0)"), this, &Mol3DWorkbenchWindow::onPlaceGhostBqAtCentroid);
        if (viewOpts_.selectedAtoms.size() >= 3) {
            menu.addAction(trUi("在选中环法向 ±1.0 Å 添加双鬼原子 Bq — NICS(1)"), this, &Mol3DWorkbenchWindow::onPlaceGhostBqNormal1A);
        }
        if (viewOpts_.selectedAtoms.size() >= 2 && viewOpts_.selectedAtoms.size() <= 4) {
            menu.addAction(trUi("打开内坐标微调滑块与成键设定…"), this, &Mol3DWorkbenchWindow::onToggleSmartSlidePalette);
        }
        menu.addSeparator();
    }

    menu.addAction(trUi("打开 3D 建模与内坐标统一工具箱 (4×4 图标浮窗)…"), this, &Mol3DWorkbenchWindow::onShowBuilderPalette);
    menu.addAction(trUi("打开笛卡尔 XYZ / 内坐标 Z-Matrix 编辑器…"), this, &Mol3DWorkbenchWindow::onToggleCoordinateEditor);
    menu.addAction(trUi("UFF-Conj3D 快速三维优化"), this, &Mol3DWorkbenchWindow::onClean3DUff);
    menu.addAction(trUi("即时 EHT 前线轨道预览"), this, [this]() {
        onComputeBuiltinEhtPreview();
        if (orbitalFloatingDialog_ && !orbitalFloatingDialog_->isVisible()) onToggleOrbitalPalette();
    });
    menu.addAction(trUi("在当前结构上挂载波函数 (.fchk/.chk/.gbw)…"), this, &Mol3DWorkbenchWindow::onAttachWavefunctionDialog);
    menu.addSeparator();
    menu.addAction(trUi("生成 Gaussian 输入文件 (.gjf)…"), this, &Mol3DWorkbenchWindow::onOpenGaussianInputGenerator);
    menu.addAction(trUi("生成 ORCA 输入文件 (.inp)…"), this, &Mol3DWorkbenchWindow::onOpenOrcaInputGenerator);
    menu.addAction(trUi("打开曲线 / 振动虚频消除 / 展宽光谱窗口…"), this, [this]() { onOpenAnalysisAndSpectraWindow(-1); });
    menu.exec(globalPos);
}

void Mol3DWorkbenchWindow::onMainKeyPressed(int key, QString, Qt::KeyboardModifiers mods) {
    if (key == Qt::Key_Tab) {
        tabKeyHeld_ = true;
        return;
    }
    if (key == Qt::Key_A && (mods & Qt::ControlModifier)) {
        onSelectAllAtoms();
        return;
    }
    if ((key == Qt::Key_Backspace || key == Qt::Key_Delete) && mods == Qt::NoModifier) {
        onDeleteSelection();
    } else if (key == Qt::Key_Escape) {
        onClearAtomSelection();
    } else if (key == Qt::Key_I && mods == Qt::NoModifier) {
        setActiveToolMode(Mol3DToolMode::ViewAndInquire);
    } else if (key == Qt::Key_B && mods == Qt::NoModifier) {
        setActiveToolMode(Mol3DToolMode::BuildSplice);
    } else if (key == Qt::Key_D && mods == Qt::NoModifier) {
        setActiveToolMode(Mol3DToolMode::DeleteAtomBond);
    } else if (key == Qt::Key_L && mods == Qt::NoModifier) {
        setActiveToolMode(Mol3DToolMode::LassoSelect);
    } else if (key == Qt::Key_L && (mods & Qt::ShiftModifier)) {
        setActiveToolMode(Mol3DToolMode::LassoDeselect);
    } else if (key == Qt::Key_Space && mods == Qt::NoModifier) {
        mainCamera_.fitToDocument(doc_);
        requestMainViewportUpdate();
    }
}

void Mol3DWorkbenchWindow::onMainKeyReleased(int key, Qt::KeyboardModifiers) {
    if (key == Qt::Key_Tab) tabKeyHeld_ = false;
}

void Mol3DWorkbenchWindow::onMainUrlsDropped(const QList<QUrl>& urls) {
    for (const QUrl& u : urls) {
        if (u.isLocalFile()) {
            openAny3DOrQuantumFile(u.toLocalFile(), !doc_.atoms.empty() && isWavefunctionExtension(u.toLocalFile()));
            break;
        }
    }
}

// ============================================================================
// 3D Live Snapshot-Anchored Modify Bond / Angle / Dihedral SmartSlide
// ============================================================================
void Mol3DWorkbenchWindow::updateSelectionAndSmartSlidePanel() {
    updatingSmartUi_ = true;
    viewOpts_.selectedAtoms.erase(
        std::remove_if(viewOpts_.selectedAtoms.begin(), viewOpts_.selectedAtoms.end(),
                       [this](int idx) { return idx < 0 || size_t(idx) >= doc_.atoms.size(); }),
        viewOpts_.selectedAtoms.end());
    const auto& sel = viewOpts_.selectedAtoms;
    if (selectionCountBadge_) {
        selectionCountBadge_->setText(trUi("已选 %1 个原子").arg(sel.size()));
    }
    if (deleteSelectedBtn_) {
        deleteSelectedBtn_->setEnabled(!sel.empty());
    }
    smartSlideAnchorSnapshot_ = doc_.snapshotPositions();
    smartSlideAnchorSelection_ = sel;
    smartSlideAnchorEpoch_ = docMutationEpoch_;
    smartSliderUndoPushed_ = false;

    const bool active = (sel.size() >= 2 && sel.size() <= 4);
    smartSlider_->setEnabled(active);
    smartSpin_->setEnabled(active);
    policyACombo_->setEnabled(active);
    policyBCombo_->setEnabled(active);
    smartBondOrderCombo_->setEnabled(sel.size() == 2);

    if (sel.size() == 2) {
        double d = doc_.bondLength(sel[0], sel[1]);
        smartSlideTitleLabel_->setText(trUi("调节键长: #%1 — #%2 (Å)").arg(sel[0] + 1).arg(sel[1] + 1));
        smartSlider_->setRange(400, 6000);
        smartSlider_->setValue(int(std::round(d * 1000.0)));
        smartSpin_->setRange(0.400, 8.000);
        smartSpin_->setSingleStep(0.020);
        smartSpin_->setSuffix(QStringLiteral(" Å"));
        smartSpin_->setValue(d);

        int bi = doc_.findBondIndex(sel[0], sel[1]);
        if (bi >= 0) {
            double bo = doc_.bonds[size_t(bi)].order;
            int found = 0;
            for (int k = 2; k < smartBondOrderCombo_->count(); ++k) {
                if (std::abs(smartBondOrderCombo_->itemData(k).toDouble() - bo) < 0.15) { found = k; break; }
            }
            smartBondOrderCombo_->setCurrentIndex(found);
        } else {
            smartBondOrderCombo_->setCurrentIndex(0);
        }
    } else if (sel.size() == 3) {
        double ang = doc_.bondAngleDeg(sel[0], sel[1], sel[2]);
        smartSlideTitleLabel_->setText(trUi("调节键角: #%1 — #%2 — #%3 (°)").arg(sel[0] + 1).arg(sel[1] + 1).arg(sel[2] + 1));
        smartSlider_->setRange(50, 1795);
        smartSlider_->setValue(int(std::round(ang * 10.0)));
        smartSpin_->setRange(5.0, 179.5);
        smartSpin_->setSingleStep(1.0);
        smartSpin_->setSuffix(QStringLiteral("°"));
        smartSpin_->setValue(ang);
    } else if (sel.size() == 4) {
        double dih = doc_.dihedralAngleDeg(sel[0], sel[1], sel[2], sel[3]);
        smartSlideTitleLabel_->setText(trUi("调节二面角: #%1 — #%2 — #%3 — #%4 (°)")
                                           .arg(sel[0] + 1).arg(sel[1] + 1).arg(sel[2] + 1).arg(sel[3] + 1));
        smartSlider_->setRange(-1800, 1800);
        smartSlider_->setValue(int(std::round(dih * 10.0)));
        smartSpin_->setRange(-180.0, 180.0);
        smartSpin_->setSingleStep(2.0);
        smartSpin_->setSuffix(QStringLiteral("°"));
        smartSpin_->setValue(dih);
    } else {
        smartSlideTitleLabel_->setText(trUi("在主视口依次点击选中 2 个(键长)、3 个(键角) 或 4 个(二面角) 原子以激活微调滑块"));
    }
    syncBuilderGridHighlights();
    updatingSmartUi_ = false;
}

void Mol3DWorkbenchWindow::onSmartSliderPressed() {
    smartSlideAnchorSnapshot_ = doc_.snapshotPositions();
    smartSlideAnchorSelection_ = viewOpts_.selectedAtoms;
    smartSlideAnchorEpoch_ = docMutationEpoch_;
    smartSliderUndoPushed_ = false;
}

void Mol3DWorkbenchWindow::onSmartSliderValueChanged(int sliderVal) {
    if (updatingSmartUi_) return;
    const auto& sel = viewOpts_.selectedAtoms;
    if (sel.size() < 2 || sel.size() > 4) return;
    double val = (sel.size() == 2) ? (double(sliderVal) / 1000.0) : (double(sliderVal) / 10.0);
    updatingSmartUi_ = true;
    smartSpin_->setValue(val);
    updatingSmartUi_ = false;
    onSmartSpinValueChanged(val);
}

void Mol3DWorkbenchWindow::onSmartSpinValueChanged(double val) {
    if (updatingSmartUi_) return;
    viewOpts_.selectedAtoms.erase(
        std::remove_if(viewOpts_.selectedAtoms.begin(), viewOpts_.selectedAtoms.end(),
                       [this](int idx) { return idx < 0 || size_t(idx) >= doc_.atoms.size(); }),
        viewOpts_.selectedAtoms.end());
    const auto& sel = viewOpts_.selectedAtoms;
    if (sel.size() < 2 || sel.size() > 4) {
        updateSelectionAndSmartSlidePanel();
        return;
    }

    if (smartSlideAnchorSnapshot_.size() != doc_.atoms.size() ||
        smartSlideAnchorSelection_ != sel ||
        smartSlideAnchorEpoch_ != docMutationEpoch_) {
        smartSlideAnchorSnapshot_ = doc_.snapshotPositions();
        smartSlideAnchorSelection_ = sel;
        smartSlideAnchorEpoch_ = docMutationEpoch_;
        smartSliderUndoPushed_ = false;
    }

    const auto polA = static_cast<mol3d::InternalMovePolicy>(policyACombo_->currentData().toInt());
    const auto polB = static_cast<mol3d::InternalMovePolicy>(policyBCombo_->currentData().toInt());
    if (polA == mol3d::InternalMovePolicy::Fixed && polB == mol3d::InternalMovePolicy::Fixed) {
        statusBar()->showMessage(trUi("首端与末端策略同时设为固定不动 (Fixed)，无法改变该内坐标"), 3500);
        return;
    }

    if (!smartSliderUndoPushed_) {
        pushUndoState(trUi("内坐标微调"));
        smartSliderUndoPushed_ = true;
    }

    mol3d::InternalEditResult editRes;
    if (sel.size() == 2) {
        std::optional<double> boOpt;
        double boData = smartBondOrderCombo_->currentData().toDouble();
        if (boData > 0.0) boOpt = boData;
        editRes = mol3d::Builder3DOps::modifyBondLength(doc_, smartSlideAnchorSnapshot_, sel[0], sel[1], val, polA, polB, boOpt);
    } else if (sel.size() == 3) {
        editRes = mol3d::Builder3DOps::modifyBondAngle(doc_, smartSlideAnchorSnapshot_, sel[0], sel[1], sel[2], val, polA, polB);
    } else if (sel.size() == 4) {
        editRes = mol3d::Builder3DOps::modifyDihedralAngle(doc_, smartSlideAnchorSnapshot_, sel[0], sel[1], sel[2], sel[3], val, polA, polB);
    }
    if (!editRes.success) return;

    updatingSmartUi_ = true;
    const double shownVal = editRes.achievedValue;
    if (std::abs(smartSpin_->value() - shownVal) > 1e-3) {
        smartSpin_->setValue(shownVal);
    }
    smartSlider_->setValue(int(std::round(shownVal * (sel.size() == 2 ? 1000.0 : 10.0))));
    updatingSmartUi_ = false;

    checkWavefunctionGeometryStaleness();
    smartSlideAnchorEpoch_ = docMutationEpoch_;
    updateInquireAndStatusReadout();
    requestMainViewportUpdate();
}

void Mol3DWorkbenchWindow::onSmartBondOrderChanged(int) {
    if (updatingSmartUi_ || viewOpts_.selectedAtoms.size() != 2) return;
    double bo = smartBondOrderCombo_->currentData().toDouble();
    if (bo < -0.5) return; // -1.0 = keep current bond state
    int a = viewOpts_.selectedAtoms[0], b = viewOpts_.selectedAtoms[1];
    if (a < 0 || b < 0 || size_t(a) >= doc_.atoms.size() || size_t(b) >= doc_.atoms.size()) return;
    if (bo <= 0.05) {
        int bi = doc_.findBondIndex(a, b);
        if (bi < 0) return;
        pushUndoState(trUi("删除化学键"));
        doc_.bonds.erase(doc_.bonds.begin() + bi);
        mol3d::Builder3DOps::assignFragmentIdsByConnectivity(doc_);
    } else {
        pushUndoState(trUi("创建/修改化学键"));
        bool isCoord = (bo <= 0.6) ||
                       mol3d::isTransitionOrInnerMetal3D(doc_.atoms[size_t(a)].atomicNumber) ||
                       mol3d::isTransitionOrInnerMetal3D(doc_.atoms[size_t(b)].atomicNumber);
        doc_.addBond(a, b, bo, std::abs(bo - 1.5) < 0.1, isCoord);
        mol3d::Builder3DOps::assignFragmentIdsByConnectivity(doc_);
    }
    checkWavefunctionGeometryStaleness();
    smartSlideAnchorSnapshot_ = doc_.snapshotPositions();
    smartSlideAnchorSelection_ = viewOpts_.selectedAtoms;
    smartSlideAnchorEpoch_ = docMutationEpoch_;
    smartSliderUndoPushed_ = false;
    updateInquireAndStatusReadout();
    requestMainViewportUpdate();
}

void Mol3DWorkbenchWindow::updateInquireAndStatusReadout() {
    const auto sym = mol3d::Builder3DOps::detectPointGroup(doc_);
    QString base = trUi("%1 | %2 原子 | 点群 %3")
                       .arg(QString::fromStdString(doc_.molecularFormula()))
                       .arg(doc_.atoms.size())
                       .arg(QString::fromStdString(sym.pointGroup));
    if (doc_.hasEnergy) {
        base += QStringLiteral(" | E = %1 Eh").arg(doc_.energyHartree, 0, 'f', 8);
    }
    if (doc_.hasDipole) {
        base += QStringLiteral(" | μ = %1 D").arg(doc_.dipoleDebye.norm(), 0, 'f', 4);
    }

    const auto& sel = viewOpts_.selectedAtoms;
    if (sel.size() == 1 && size_t(sel[0]) < doc_.atoms.size()) {
        const auto& a = doc_.atoms[size_t(sel[0])];
        base += trUi("  ||  选中 #%1 %2 (%3, %4, %5 Å, 簇=%6%7)")
                    .arg(sel[0] + 1)
                    .arg(QString::fromStdString(a.displaySymbol()))
                    .arg(a.pos.x, 0, 'f', 4)
                    .arg(a.pos.y, 0, 'f', 4)
                    .arg(a.pos.z, 0, 'f', 4)
                    .arg(a.fragmentId)
                    .arg(a.hasPartialCharge ? QStringLiteral(", q=%1").arg(a.partialCharge, 0, 'f', 3) : QString());
    } else if (sel.size() == 2) {
        base += trUi("  ||  键长 R(#%1,#%2) = %3 Å")
                    .arg(sel[0] + 1).arg(sel[1] + 1).arg(doc_.bondLength(sel[0], sel[1]), 0, 'f', 4);
    } else if (sel.size() == 3) {
        base += trUi("  ||  键角 ∠(#%1,#%2,#%3) = %4°")
                    .arg(sel[0] + 1).arg(sel[1] + 1).arg(sel[2] + 1)
                    .arg(doc_.bondAngleDeg(sel[0], sel[1], sel[2]), 0, 'f', 2);
    } else if (sel.size() == 4) {
        base += trUi("  ||  二面角 τ(#%1,#%2,#%3,#%4) = %5°")
                    .arg(sel[0] + 1).arg(sel[1] + 1).arg(sel[2] + 1).arg(sel[3] + 1)
                    .arg(doc_.dihedralAngleDeg(sel[0], sel[1], sel[2], sel[3]), 0, 'f', 2);
    } else if (sel.size() > 4) {
        base += trUi("  ||  已批量选中 %1 个原子 (可按 Delete 删除、Option/Alt+拖拽整体移动/旋转，或加氢/去氢/设鬼原子)")
                    .arg(sel.size());
    }
    statusBar()->showMessage(base);
}

// ============================================================================
// Edit, Force-Field, Symmetry, Cluster, EHT, xTB & File Export Slots
// ============================================================================
namespace {
bool isElectronicStateUnchangedForUndo(const mol3d::Mol3DDocument& a,
                                       const mol3d::Mol3DDocument& b) {
    if (a.atoms.size() != b.atoms.size() ||
        a.netCharge != b.netCharge ||
        a.spinMultiplicity != b.spinMultiplicity) {
        return false;
    }
    for (size_t i = 0; i < a.atoms.size(); ++i) {
        const auto& aa = a.atoms[i];
        const auto& bb = b.atoms[i];
        if (aa.atomicNumber != bb.atomicNumber ||
            aa.isGhost != bb.isGhost ||
            aa.hasPartialCharge != bb.hasPartialCharge ||
            std::abs(aa.partialCharge - bb.partialCharge) > 1e-9 ||
            (aa.pos - bb.pos).norm() > 1e-9) {
            return false;
        }
    }
    return true;
}
} // namespace

void Mol3DWorkbenchWindow::onUndo() {
    if (undoStack_.empty()) return;
    stopAllPlaybackAndAnimation(false);
    clearTransientGeometryPreview(false);
    const bool metadataOnly = isElectronicStateUnchangedForUndo(doc_, undoStack_.back());
    redoStack_.push_back(doc_);
    doc_ = std::move(undoStack_.back());
    undoStack_.pop_back();
    viewOpts_.selectedAtoms.clear();
    if (!doc_.hasDipole) viewOpts_.showDipoleVector = false;
    syncDipoleActionChecks();
    if (metadataOnly) {
        // Metadata-only undo (isotopes, fragment IDs, freeze flags): preserve valid wavefunction, ESP cube, and surface meshes!
        advanceMetadataMutationEpoch();
        refreshCoordinateEditorTables();
        refreshTrajectoryPlayerControls(false);
    } else {
        checkWavefunctionGeometryStaleness(false);
    }
    updateSelectionAndSmartSlidePanel();
    updateInquireAndStatusReadout();
    requestMainViewportUpdate();
    if (analysisDialog_) analysisDialog_->syncFromDocument(-1, docMutationEpoch_);
}

void Mol3DWorkbenchWindow::onRedo() {
    if (redoStack_.empty()) return;
    stopAllPlaybackAndAnimation(false);
    clearTransientGeometryPreview(false);
    const bool metadataOnly = isElectronicStateUnchangedForUndo(doc_, redoStack_.back());
    undoStack_.push_back(doc_);
    doc_ = std::move(redoStack_.back());
    redoStack_.pop_back();
    viewOpts_.selectedAtoms.clear();
    if (!doc_.hasDipole) viewOpts_.showDipoleVector = false;
    syncDipoleActionChecks();
    if (metadataOnly) {
        advanceMetadataMutationEpoch();
        refreshCoordinateEditorTables();
        refreshTrajectoryPlayerControls(false);
    } else {
        checkWavefunctionGeometryStaleness(false);
    }
    updateSelectionAndSmartSlidePanel();
    updateInquireAndStatusReadout();
    requestMainViewportUpdate();
    if (analysisDialog_) analysisDialog_->syncFromDocument(-1, docMutationEpoch_);
}

void Mol3DWorkbenchWindow::onDeleteSelection() {
    if (viewOpts_.selectedAtoms.empty()) return;
    pushUndoState(trUi("删除选中原子"));
    std::vector<int> sorted = viewOpts_.selectedAtoms;
    std::sort(sorted.begin(), sorted.end(), std::greater<int>());
    for (int idx : sorted) {
        doc_.removeAtomAndRemap(idx);
    }
    viewOpts_.selectedAtoms.clear();
    checkWavefunctionGeometryStaleness();
    updateSelectionAndSmartSlidePanel();
    updateInquireAndStatusReadout();
    requestMainViewportUpdate();
}

void Mol3DWorkbenchWindow::onAddHydrogensValenceFill() {
    if (doc_.atoms.empty()) return;
    const mol3d::Mol3DDocument beforeFill = doc_;
    int added = mol3d::Builder3DOps::addHydrogensValenceFill(doc_, viewOpts_.selectedAtoms, true);
    if (added > 0) {
        clearTransientGeometryPreview(false);
        if (undoStack_.size() >= 50) undoStack_.pop_front();
        undoStack_.push_back(beforeFill);
        redoStack_.clear();
        checkWavefunctionGeometryStaleness();
        updateSelectionAndSmartSlidePanel();
        updateInquireAndStatusReadout();
        requestMainViewportUpdate();
        statusBar()->showMessage(
            viewOpts_.selectedAtoms.empty()
                ? trUi("已智能补齐 %1 个标准价态氢原子（重原子骨架坐标严格保持不变）").arg(added)
                : trUi("已在选中原子上补齐 %1 个氢原子（重原子骨架坐标保持不变）").arg(added),
            3500);
    } else {
        statusBar()->showMessage(
            trUi("目标原子常规价态已满；如需构建质子化/高配位/桥氢过渡态，请使用“加氢 ▾ → 无限制追加 +1 个氢”"),
            4200);
    }
}

void Mol3DWorkbenchWindow::onAppendSingleHydrogenUnrestricted() {
    if (doc_.atoms.empty()) return;
    std::vector<int> targets = viewOpts_.selectedAtoms;
    if (targets.empty()) {
        statusBar()->showMessage(trUi("请先点击选中至少 1 个目标原子，再执行无限制追加 +1 个氢"), 3500);
        return;
    }
    pushUndoState(trUi("无限制追加氢原子"));
    int added = 0;
    for (int idx : targets) {
        if (mol3d::Builder3DOps::appendSingleHydrogenUnrestricted(doc_, idx, 1.0) >= 0) ++added;
    }
    if (added > 0) {
        checkWavefunctionGeometryStaleness();
        updateSelectionAndSmartSlidePanel();
        updateInquireAndStatusReadout();
        requestMainViewportUpdate();
        statusBar()->showMessage(trUi("已在选中原子上无价态限制追加 %1 个氢原子").arg(added), 3500);
    }
}

void Mol3DWorkbenchWindow::onCleanHydrogensOnly() {
    if (doc_.atoms.empty()) return;
    pushUndoState(trUi("规整氢原子位置"));
    int hCount = mol3d::Builder3DOps::cleanHydrogensOnly(doc_);
    if (hCount > 0) {
        checkWavefunctionGeometryStaleness();
        updateSelectionAndSmartSlidePanel();
        updateInquireAndStatusReadout();
        requestMainViewportUpdate();
        statusBar()->showMessage(trUi("已规整 %1 个氢原子的键长与取向（重原子骨架坐标保持不变）").arg(hCount), 3800);
    } else {
        undoStack_.pop_back();
        statusBar()->showMessage(trUi("当前结构中没有可规整的氢原子"), 3000);
    }
}

void Mol3DWorkbenchWindow::onRemoveSelectedHydrogens() {
    if (viewOpts_.selectedAtoms.empty()) {
        statusBar()->showMessage(trUi("请先选中氢原子或带氢重原子；如需全部去氢请选择“删除全分子所有氢原子”"), 3500);
        return;
    }
    const mol3d::Mol3DDocument beforeRem = doc_;
    int rem = mol3d::Builder3DOps::removeHydrogens(doc_, viewOpts_.selectedAtoms);
    if (rem > 0) {
        if (undoStack_.size() >= 50) undoStack_.pop_front();
        undoStack_.push_back(beforeRem);
        redoStack_.clear();
        viewOpts_.selectedAtoms.clear();
        checkWavefunctionGeometryStaleness();
        updateSelectionAndSmartSlidePanel();
        updateInquireAndStatusReadout();
        requestMainViewportUpdate();
        statusBar()->showMessage(trUi("已删除选中范围内的 %1 个氢原子").arg(rem), 3500);
    }
}

void Mol3DWorkbenchWindow::onRemoveAllHydrogens() {
    const mol3d::Mol3DDocument beforeRem = doc_;
    int rem = mol3d::Builder3DOps::removeHydrogens(doc_, {});
    if (rem > 0) {
        if (undoStack_.size() >= 50) undoStack_.pop_front();
        undoStack_.push_back(beforeRem);
        redoStack_.clear();
        viewOpts_.selectedAtoms.clear();
        checkWavefunctionGeometryStaleness();
        updateSelectionAndSmartSlidePanel();
        updateInquireAndStatusReadout();
        requestMainViewportUpdate();
        statusBar()->showMessage(trUi("已删除全分子全部 %1 个氢原子").arg(rem), 3500);
    }
}

void Mol3DWorkbenchWindow::onActivateGhostBqBuildMode() {
    if (builderSplicePolicyCombo_ && builderSplicePolicyCombo_->currentData().toInt() == 2) {
        QSignalBlocker b(builderSplicePolicyCombo_);
        builderSplicePolicyCombo_->setCurrentIndex(0);
    }
    onSelectElementForBuilder(0, true);
    activeFragment_.transmuteTargetElementOnly = false;
    setActiveToolMode(Mol3DToolMode::BuildSplice);
    statusBar()->showMessage(trUi("已切换至鬼原子 Bq 放置模式：点击空白处或任意原子即可放置 Bq 探针（也可在菜单一键放置 NICS(0)/NICS(1)）"), 4500);
}

void Mol3DWorkbenchWindow::onPlaceGhostBqAtCentroid() {
    if (doc_.atoms.empty()) return;
    const auto savedRingSelection = viewOpts_.selectedAtoms;
    pushUndoState(trUi("添加 NICS(0) 鬼原子 Bq"));
    int idx = mol3d::Builder3DOps::addCentroidProbeAtom(doc_, savedRingSelection, true);
    checkWavefunctionGeometryStaleness();
    // Preserve multi-atom ring selection so an immediate follow-up NICS(1) / NICS(d) fits the exact same ring!
    viewOpts_.selectedAtoms = (savedRingSelection.size() >= 3) ? savedRingSelection : std::vector<int>{idx};
    updateSelectionAndSmartSlidePanel();
    updateInquireAndStatusReadout();
    requestMainViewportUpdate();
    statusBar()->showMessage(
        trUi("已在几何中心添加鬼原子 #%1 Bq (NICS(0) 探针，导出 Gaussian 为 Bq / ORCA 为 DA)").arg(idx + 1), 4500);
}

void Mol3DWorkbenchWindow::onPlaceGhostBqNormal1A() {
    if (doc_.atoms.empty()) return;
    pushUndoState(trUi("添加 NICS(1) 双鬼原子 Bq"));
    auto added = mol3d::Builder3DOps::addNormalOffsetGhostProbes(doc_, viewOpts_.selectedAtoms, 1.0, true);
    if (!added.empty()) {
        checkWavefunctionGeometryStaleness();
        viewOpts_.selectedAtoms = added;
        updateSelectionAndSmartSlidePanel();
        updateInquireAndStatusReadout();
        requestMainViewportUpdate();
        statusBar()->showMessage(
            trUi("已在拟合环平面法向 ±1.000 Å 处添加 %1 个鬼原子 Bq (NICS(1) / NICS(1)_zz 探针)").arg(added.size()), 4500);
    }
}

void Mol3DWorkbenchWindow::onPlaceGhostBqCustomNormal() {
    if (doc_.atoms.empty()) return;
    bool ok = false;
    double d = QInputDialog::getDouble(
        this, trUi("添加 NICS(d) 环法向鬼原子 Bq"),
        trUi("请输入沿选中环平面法向偏移的距离 d (Å，将自动在 ±d 两侧放置 Bq 探针):"),
        1.00, 0.10, 15.00, 3, &ok);
    if (!ok) return;
    pushUndoState(trUi("添加 NICS(d) 鬼原子 Bq"));
    auto added = mol3d::Builder3DOps::addNormalOffsetGhostProbes(doc_, viewOpts_.selectedAtoms, d, true);
    if (!added.empty()) {
        checkWavefunctionGeometryStaleness();
        viewOpts_.selectedAtoms = added;
        updateSelectionAndSmartSlidePanel();
        updateInquireAndStatusReadout();
        requestMainViewportUpdate();
        statusBar()->showMessage(trUi("已在环平面法向 ±%1 Å 处添加 %2 个鬼原子 Bq").arg(d, 0, 'f', 3).arg(added.size()), 4500);
    }
}

void Mol3DWorkbenchWindow::onPlaceDummyXAtCentroid() {
    if (doc_.atoms.empty()) return;
    pushUndoState(trUi("添加几何虚原子 X"));
    int idx = mol3d::Builder3DOps::addCentroidProbeAtom(doc_, viewOpts_.selectedAtoms, false);
    checkWavefunctionGeometryStaleness();
    viewOpts_.selectedAtoms = {idx};
    updateSelectionAndSmartSlidePanel();
    updateInquireAndStatusReadout();
    requestMainViewportUpdate();
    statusBar()->showMessage(trUi("已在几何中心添加虚原子 #%1 X").arg(idx + 1), 4000);
}

void Mol3DWorkbenchWindow::onToggleBasisGhostOnSelection() {
    if (viewOpts_.selectedAtoms.empty()) {
        statusBar()->showMessage(trUi("请先选中一个或多个实原子，再切换 BSSE 带基组鬼原子 (-Bq / ORCA :) 状态"), 4000);
        return;
    }
    pushUndoState(trUi("切换带基组鬼原子 (-Bq)"));
    int changed = mol3d::Builder3DOps::toggleBasisGhostAtoms(doc_, viewOpts_.selectedAtoms);
    if (changed > 0) {
        checkWavefunctionGeometryStaleness();
        updateInquireAndStatusReadout();
        requestMainViewportUpdate();
        statusBar()->showMessage(trUi("已切换 %1 个原子的带基组鬼原子 (-Bq / ORCA :) 状态").arg(changed), 4000);
    } else {
        undoStack_.pop_back();
    }
}

// ============================================================================
// Live Cartesian (XYZ) & Internal (Z-Matrix) Coordinate Inspector & Editor
// ============================================================================
void Mol3DWorkbenchWindow::refreshCoordinateEditorTables() {
    if (!cartesianTable_ || !zMatrixTable_) return;
    updatingCoordTables_ = true;

    const int n = static_cast<int>(doc_.atoms.size());
    cartesianTable_->setRowCount(n);
    for (int i = 0; i < n; ++i) {
        const auto& a = doc_.atoms[size_t(i)];
        auto* idxIt = new QTableWidgetItem(QString::number(i + 1));
        idxIt->setFlags(idxIt->flags() & ~Qt::ItemIsEditable);
        cartesianTable_->setItem(i, 0, idxIt);
        cartesianTable_->setItem(i, 1, new QTableWidgetItem(QString::fromStdString(a.displaySymbol())));
        cartesianTable_->setItem(i, 2, new QTableWidgetItem(QString::number(a.fragmentId)));
        auto* frzIt = new QTableWidgetItem(a.frozen ? QStringLiteral("-1") : QStringLiteral("0"));
        cartesianTable_->setItem(i, 3, frzIt);
        cartesianTable_->setItem(i, 4, new QTableWidgetItem(QString::number(a.pos.x, 'f', 6)));
        cartesianTable_->setItem(i, 5, new QTableWidgetItem(QString::number(a.pos.y, 'f', 6)));
        cartesianTable_->setItem(i, 6, new QTableWidgetItem(QString::number(a.pos.z, 'f', 6)));
    }

    cachedZMatrixRows_ = mol3d::QmIo::buildZMatrixFromDocument(doc_);
    zMatrixTable_->setRowCount(n);
    auto mkRo = [](const QString& s) {
        auto* it = new QTableWidgetItem(s);
        it->setFlags(it->flags() & ~Qt::ItemIsEditable);
        return it;
    };
    for (int i = 0; i < n; ++i) {
        const auto& zr = cachedZMatrixRows_[size_t(i)];
        zMatrixTable_->setItem(i, 0, mkRo(QString::number(i + 1)));
        zMatrixTable_->setItem(i, 1, mkRo(QString::fromStdString(doc_.atoms[size_t(i)].displaySymbol())));
        if (i >= 1) {
            zMatrixTable_->setItem(i, 2, new QTableWidgetItem(QString::number(zr.bondAtom0Based + 1)));
            zMatrixTable_->setItem(i, 3, new QTableWidgetItem(QString::number(zr.bondLengthAng, 'f', 6)));
        } else {
            zMatrixTable_->setItem(i, 2, mkRo(QStringLiteral("—")));
            zMatrixTable_->setItem(i, 3, mkRo(QStringLiteral("—")));
        }
        if (i >= 2) {
            zMatrixTable_->setItem(i, 4, new QTableWidgetItem(QString::number(zr.angleAtom0Based + 1)));
            zMatrixTable_->setItem(i, 5, new QTableWidgetItem(QString::number(zr.angleDeg, 'f', 4)));
        } else {
            zMatrixTable_->setItem(i, 4, mkRo(QStringLiteral("—")));
            zMatrixTable_->setItem(i, 5, mkRo(QStringLiteral("—")));
        }
        if (i >= 3) {
            zMatrixTable_->setItem(i, 6, new QTableWidgetItem(QString::number(zr.dihedralAtom0Based + 1)));
            zMatrixTable_->setItem(i, 7, new QTableWidgetItem(QString::number(zr.dihedralDeg, 'f', 4)));
        } else {
            zMatrixTable_->setItem(i, 6, mkRo(QStringLiteral("—")));
            zMatrixTable_->setItem(i, 7, mkRo(QStringLiteral("—")));
        }
    }

    updatingCoordTables_ = false;
}

void Mol3DWorkbenchWindow::onCenterCoordinatesAtOrigin() {
    if (doc_.atoms.empty()) return;
    pushUndoState(trUi("质心移至原点"));
    mol3d::Builder3DOps::centerDocumentAtOrigin(doc_, true);
    mainCamera_.fitToDocument(doc_);
    checkWavefunctionGeometryStaleness();
    updateSelectionAndSmartSlidePanel();
    updateInquireAndStatusReadout();
    requestMainViewportUpdate();
    statusBar()->showMessage(trUi("已将分子真实笛卡尔坐标质心平移至原点 (0, 0, 0)"), 3800);
}

void Mol3DWorkbenchWindow::onAlignCoordinatesToPrincipalAxes() {
    if (doc_.atoms.empty()) return;
    pushUndoState(trUi("对齐主惯性轴"));
    mol3d::Builder3DOps::alignDocumentToPrincipalAxes(doc_);
    mainCamera_.orientation = mol3d::Quatd::identity();
    mainCamera_.fitToDocument(doc_);
    checkWavefunctionGeometryStaleness();
    updateSelectionAndSmartSlidePanel();
    updateInquireAndStatusReadout();
    requestMainViewportUpdate();
    statusBar()->showMessage(trUi("已将分子真实笛卡尔坐标对齐至主惯性轴 (X/Y/Z)"), 3800);
}

void Mol3DWorkbenchWindow::onBakeCameraViewIntoCartesianCoordinates() {
    if (doc_.atoms.empty()) return;
    pushUndoState(trUi("视角烘焙为真实坐标"));
    mol3d::Mat3d viewRot = mainCamera_.orientation.toMatrix();
    mol3d::Vec3d piv = doc_.centroid(true);
    doc_.applyRigidRotationToDocument(viewRot, piv);
    mol3d::Builder3DOps::centerDocumentAtOrigin(doc_, true);
    mainCamera_.orientation = mol3d::Quatd::identity();
    mainCamera_.panViewOffset = {};
    mainCamera_.fitToDocument(doc_);
    checkWavefunctionGeometryStaleness();
    updateSelectionAndSmartSlidePanel();
    updateInquireAndStatusReadout();
    requestMainViewportUpdate();
    statusBar()->showMessage(trUi("已将当前屏幕观察朝向烘焙为分子的真实 XYZ 笛卡尔坐标（视觉朝向保持一致）"), 4500);
}

void Mol3DWorkbenchWindow::onCartesianTableCellEdited(int row, int col) {
    if (updatingCoordTables_ || row < 0 || size_t(row) >= doc_.atoms.size()) return;
    auto* item = cartesianTable_->item(row, col);
    if (!item) return;
    const QString txt = item->text().trimmed();

    if (col == 1) {
        std::string s = txt.toStdString();
        std::string sUp = s;
        for (char& c : sUp) c = char(std::toupper(static_cast<unsigned char>(c)));
        int newZ = -1;
        bool newGhost = false;
        if (sUp == "BQ" || sUp == "DA") {
            newZ = 0; newGhost = true;
        } else if (sUp == "X" || sUp == "XX") {
            newZ = 0; newGhost = false;
        } else {
            auto dash = sUp.find("-BQ");
            if (dash != std::string::npos && dash > 0) {
                newGhost = true;
                s = s.substr(0, dash);
            } else if (!s.empty() && s.back() == ':') {
                newGhost = true;
                s.pop_back();
            }
            newZ = mol3d::atomicNumberFromSymbol3D(s);
            if (newZ <= 0) newZ = -1;
        }
        if (newZ < 0) {
            refreshCoordinateEditorTables();
            return;
        }
        pushUndoState(trUi("坐标表修改原子类型"));
        doc_.atoms[size_t(row)].atomicNumber = newZ;
        doc_.atoms[size_t(row)].isGhost = newGhost;
        checkWavefunctionGeometryStaleness();
        updateInquireAndStatusReadout();
        requestMainViewportUpdate();
        return;
    }

    if (col == 2) {
        bool ok = false;
        int fid = txt.toInt(&ok);
        if (!ok || fid < 1) { refreshCoordinateEditorTables(); return; }
        if (doc_.atoms[size_t(row)].fragmentId == fid) { refreshCoordinateEditorTables(); return; }
        pushUndoState(trUi("修改簇编号"));
        doc_.atoms[size_t(row)].fragmentId = fid;
        advanceMetadataMutationEpoch();
        refreshCoordinateEditorTables();
        updateInquireAndStatusReadout();
        requestMainViewportUpdate();
        return;
    }

    if (col == 3) {
        const bool frz = (txt == QLatin1String("-1") || txt.compare(QLatin1String("true"), Qt::CaseInsensitive) == 0);
        if (doc_.atoms[size_t(row)].frozen == frz) { refreshCoordinateEditorTables(); return; }
        pushUndoState(trUi("修改原子冻结状态"));
        doc_.atoms[size_t(row)].frozen = frz;
        advanceMetadataMutationEpoch();
        refreshCoordinateEditorTables();
        updateInquireAndStatusReadout();
        requestMainViewportUpdate();
        return;
    }

    if (col >= 4 && col <= 6) {
        double v = 0.0;
        if (!mol3d::parseDoubleC(txt.toStdString(), v)) {
            refreshCoordinateEditorTables();
            return;
        }
        pushUndoState(trUi("直接编辑笛卡尔坐标"));
        doc_.atoms[size_t(row)].pos[col - 4] = v;
        checkWavefunctionGeometryStaleness();
        updateSelectionAndSmartSlidePanel();
        updateInquireAndStatusReadout();
        requestMainViewportUpdate();
    }
}

void Mol3DWorkbenchWindow::onZMatrixTableCellEdited(int row, int col) {
    if (updatingCoordTables_ || row <= 0 || size_t(row) >= cachedZMatrixRows_.size()) return;
    auto* item = zMatrixTable_->item(row, col);
    if (!item) return;
    const QString txt = item->text().trimmed();

    std::vector<mol3d::ZMatrixRow3D> edited = cachedZMatrixRows_;
    auto& zr = edited[size_t(row)];
    bool ok = false;
    if (col == 2) {
        int r1 = txt.toInt(&ok);
        if (!ok || r1 < 1 || r1 > row) { refreshCoordinateEditorTables(); return; }
        zr.bondAtom0Based = r1 - 1;
    } else if (col == 3) {
        double rv = 0.0;
        if (!mol3d::parseDoubleC(txt.toStdString(), rv) || rv < 0.05 || rv > 500.0) {
            refreshCoordinateEditorTables();
            return;
        }
        zr.bondLengthAng = rv;
    } else if (col == 4 && row >= 2) {
        int r2 = txt.toInt(&ok);
        if (!ok || r2 < 1 || r2 > row || (r2 - 1) == zr.bondAtom0Based) {
            refreshCoordinateEditorTables();
            return;
        }
        zr.angleAtom0Based = r2 - 1;
    } else if (col == 5 && row >= 2) {
        double av = 0.0;
        if (!mol3d::parseDoubleC(txt.toStdString(), av) || av <= 0.1 || av >= 179.95) {
            refreshCoordinateEditorTables();
            return;
        }
        zr.angleDeg = av;
    } else if (col == 6 && row >= 3) {
        int r3 = txt.toInt(&ok);
        if (!ok || r3 < 1 || r3 > row || (r3 - 1) == zr.bondAtom0Based || (r3 - 1) == zr.angleAtom0Based) {
            refreshCoordinateEditorTables();
            return;
        }
        zr.dihedralAtom0Based = r3 - 1;
    } else if (col == 7 && row >= 3) {
        double dv = 0.0;
        if (!mol3d::parseDoubleC(txt.toStdString(), dv) || std::abs(dv) > 720.0) {
            refreshCoordinateEditorTables();
            return;
        }
        zr.dihedralDeg = dv;
    } else {
        return;
    }

    std::vector<mol3d::Vec3d> newPos;
    std::string err;
    if (!mol3d::QmIo::reconstructPositionsFromZMatrix(edited, newPos, &doc_, &err) ||
        newPos.size() != doc_.atoms.size()) {
        statusBar()->showMessage(xdc::i18n::coreMessage(xdc::i18n::current(), err), 3500);
        refreshCoordinateEditorTables();
        return;
    }
    pushUndoState(trUi("直接编辑 Z-Matrix 内坐标"));
    doc_.applyPositions(newPos);
    checkWavefunctionGeometryStaleness();
    updateSelectionAndSmartSlidePanel();
    updateInquireAndStatusReadout();
    requestMainViewportUpdate();
}

// ============================================================================
// Bottom Trajectory (Opt / IRC / Scan) & Vibrational Playback Controller
// ============================================================================
int Mol3DWorkbenchWindow::currentTrajectoryFrameCount() const {
    if (!trajTrackCombo_) return 0;
    auto kind = static_cast<TrajectoryTrackKind>(trajTrackCombo_->currentData().toInt());
    if (kind == TrajectoryTrackKind::OptimizationSteps) {
        return static_cast<int>(doc_.trajectory.size());
    }
    if (kind == TrajectoryTrackKind::ReactionPath) {
        return static_cast<int>(doc_.reactionPath.size());
    }
    return 0;
}

void Mol3DWorkbenchWindow::refreshTrajectoryPlayerControls(bool autoSelectAvailableTrack) {
    if (!trajTrackCombo_) return;
    updatingTrajUi_ = true;

    trajTrackCombo_->setItemText(0, trUi("优化轨迹 Opt (%1)").arg(doc_.trajectory.size()));
    trajTrackCombo_->setItemText(1, trUi("路径 IRC/扫描 (%1)").arg(doc_.reactionPath.size()));
    trajTrackCombo_->setItemText(2, trUi("简正振动 Freq (%1)").arg(doc_.normalModes.size()));

    trajModeCombo_->clear();
    int firstImag = -1;
    for (size_t i = 0; i < doc_.normalModes.size(); ++i) {
        const auto& m = doc_.normalModes[i];
        if (m.frequencyCm1 < 0.0 && firstImag < 0) firstImag = int(i);
        trajModeCombo_->addItem(
            QStringLiteral("#%1: %2 cm⁻¹%3")
                .arg(i + 1)
                .arg(m.frequencyCm1, 0, 'f', 1)
                .arg(m.frequencyCm1 < 0.0 ? trUi(" [虚频]") : QString()),
            int(i));
    }
    if (trajModeCombo_->count() > 0) {
        trajModeCombo_->setCurrentIndex(firstImag >= 0 ? firstImag : 0);
    }

    if (autoSelectAvailableTrack) {
        if (!doc_.reactionPath.empty()) {
            trajTrackCombo_->setCurrentIndex(1);
        } else if (doc_.trajectory.size() > 1) {
            trajTrackCombo_->setCurrentIndex(0);
        } else if (!doc_.normalModes.empty()) {
            trajTrackCombo_->setCurrentIndex(2);
        } else {
            trajTrackCombo_->setCurrentIndex(0);
        }
    }

    const auto kind = static_cast<TrajectoryTrackKind>(trajTrackCombo_->currentData().toInt());
    const bool isFreq = (kind == TrajectoryTrackKind::VibrationalMode);
    trajModeCombo_->setVisible(isFreq);
    trajDirCombo_->setVisible(!isFreq);
    trajLoopCheck_->setVisible(!isFreq);
    trajStrideSpin_->setVisible(!isFreq);
    trajScrubber_->setVisible(!isFreq);
    trajFrameSpin_->setVisible(!isFreq);
    trajAdoptBtn_->setVisible(!isFreq);

    if (isFreq) {
        if (trajFpsSpin_->value() < 24) trajFpsSpin_->setValue(60);
        trajInfoLabel_->setText(doc_.normalModes.empty()
            ? trUi("无振动模式")
            : trUi("简正振动谐振播放"));
    } else {
        if (trajFpsSpin_->value() == 60) trajFpsSpin_->setValue(12);
        const int n = currentTrajectoryFrameCount();
        activeTrajFrame_ = (n > 0) ? std::clamp(activeTrajFrame_, 0, n - 1) : 0;
        trajScrubber_->setRange(0, std::max(0, n - 1));
        trajScrubber_->setValue(activeTrajFrame_);
        trajScrubber_->setEnabled(n > 1);
        trajFrameSpin_->setRange(1, std::max(1, n));
        trajFrameSpin_->setValue(activeTrajFrame_ + 1);
        trajFrameSpin_->setSuffix(QStringLiteral(" / %1").arg(std::max(1, n)));
        trajFrameSpin_->setEnabled(n > 1);
        trajAdoptBtn_->setEnabled(n > 1);
        trajInfoLabel_->setText((n > 1) ? trUi("共 %1 帧就绪").arg(n) : trUi("当前无多帧轨迹"));
    }

    updatingTrajUi_ = false;
}

void Mol3DWorkbenchWindow::onTrajectoryTrackChanged(int) {
    if (updatingTrajUi_) return;
    stopAllPlaybackAndAnimation(true);
    refreshTrajectoryPlayerControls(false);
}

void Mol3DWorkbenchWindow::applyTrajectoryFramePreview(int frameIdx) {
    const auto kind = static_cast<TrajectoryTrackKind>(trajTrackCombo_->currentData().toInt());
    if (kind == TrajectoryTrackKind::VibrationalMode) return;
    const int n = currentTrajectoryFrameCount();
    if (n <= 0) return;

    activeTrajFrame_ = std::clamp(frameIdx, 0, n - 1);
    updatingTrajUi_ = true;
    trajScrubber_->setValue(activeTrajFrame_);
    trajFrameSpin_->setValue(activeTrajFrame_ + 1);
    updatingTrajUi_ = false;

    if (kind == TrajectoryTrackKind::OptimizationSteps && size_t(activeTrajFrame_) < doc_.trajectory.size()) {
        const auto& fr = doc_.trajectory[size_t(activeTrajFrame_)];
        double refE = doc_.trajectory.front().hasEnergy ? doc_.trajectory.front().energyHartree : fr.energyHartree;
        QString info = fr.hasEnergy
            ? trUi("第 %1/%2 步 | ΔE = %3 kcal/mol")
                  .arg(activeTrajFrame_ + 1)
                  .arg(n)
                  .arg((fr.energyHartree - refE) * mol3d::kHartreeToKcalMol, 0, 'f', 2)
            : trUi("第 %1/%2 帧 %3").arg(activeTrajFrame_ + 1).arg(n).arg(QString::fromStdString(fr.comment));
        trajInfoLabel_->setText(info);
        if (fr.positions.size() == doc_.atoms.size()) {
            previewOverridePositions_ = fr.positions;
            requestMainViewportUpdate();
        }
        if (analysisDialog_) analysisDialog_->highlightExternalFrame(false, activeTrajFrame_);
    } else if (kind == TrajectoryTrackKind::ReactionPath && size_t(activeTrajFrame_) < doc_.reactionPath.size()) {
        const auto& rp = doc_.reactionPath[size_t(activeTrajFrame_)];
        double refE = doc_.reactionPath.front().hasEnergy ? doc_.reactionPath.front().energyHartree : rp.energyHartree;
        QString info = trUi("点 %1/%2 | s=%3 | ΔE=%4 kcal/mol%5")
                           .arg(activeTrajFrame_ + 1)
                           .arg(n)
                           .arg(rp.reactionCoord, 0, 'f', 3)
                           .arg((rp.energyHartree - refE) * mol3d::kHartreeToKcalMol, 0, 'f', 2)
                           .arg(rp.isTransitionState ? QStringLiteral(" [TS]") : QString());
        trajInfoLabel_->setText(info);
        if (rp.positions.size() == doc_.atoms.size()) {
            previewOverridePositions_ = rp.positions;
            requestMainViewportUpdate();
        }
        if (analysisDialog_) analysisDialog_->highlightExternalFrame(true, activeTrajFrame_);
    }
}

void Mol3DWorkbenchWindow::onToggleTrajectoryPlay(bool playing) {
    if (!trajPlayBtn_) return;
    const auto kind = static_cast<TrajectoryTrackKind>(trajTrackCombo_->currentData().toInt());

    if (kind == TrajectoryTrackKind::VibrationalMode) {
        if (playing && doc_.normalModes.empty()) {
            QSignalBlocker b(trajPlayBtn_);
            trajPlayBtn_->setChecked(false);
            return;
        }
        trajPlayBtn_->setText(playing ? trUi("⏸ 暂停") : trUi("▶ 播放"));
        if (playing) {
            trajTimer_->stop();
            clearTransientGeometryPreview(false);
            int mIdx = std::clamp(trajModeCombo_->currentIndex(), 0, int(doc_.normalModes.size()) - 1);
            viewOpts_.activeNormalModeIndex = mIdx;
            viewOpts_.showNormalModeVectors = true;
            modeAnimFps_ = std::clamp(trajFpsSpin_->value(), 1, 120);
            modeAnimTimer_->setInterval(std::max(8, int(std::lround(1000.0 / double(modeAnimFps_)))));
            modeAnimTimer_->start();
        } else {
            modeAnimTimer_->stop();
            viewOpts_.normalModePhaseRad = 0.0;
        }
        requestMainViewportUpdate();
        return;
    }

    const int n = currentTrajectoryFrameCount();
    if (playing && n <= 1) {
        QSignalBlocker b(trajPlayBtn_);
        trajPlayBtn_->setChecked(false);
        statusBar()->showMessage(trUi("当前所选轨道无可播放的多帧分子坐标"), 3000);
        return;
    }
    trajPlayBtn_->setText(playing ? trUi("⏸ 暂停") : trUi("▶ 播放"));
    if (playing) {
        modeAnimTimer_->stop();
        viewOpts_.activeNormalModeIndex = -1;
        viewOpts_.showNormalModeVectors = false;
        const int dirMode = trajDirCombo_->currentData().toInt();
        if (dirMode == 0 && activeTrajFrame_ >= n - 1) activeTrajFrame_ = 0;
        else if (dirMode == 1 && activeTrajFrame_ <= 0) activeTrajFrame_ = n - 1;
        trajPingPongSign_ = (dirMode == 1) ? -1 : +1;
        int fps = std::clamp(trajFpsSpin_->value(), 1, 120);
        trajTimer_->setInterval(std::max(8, int(std::lround(1000.0 / double(fps)))));
        applyTrajectoryFramePreview(activeTrajFrame_);
        trajTimer_->start();
    } else {
        trajTimer_->stop();
    }
}

void Mol3DWorkbenchWindow::onTrajectoryStepPrev() {
    int stride = std::max(1, trajStrideSpin_->value());
    applyTrajectoryFramePreview(activeTrajFrame_ - stride);
}

void Mol3DWorkbenchWindow::onTrajectoryStepNext() {
    int stride = std::max(1, trajStrideSpin_->value());
    applyTrajectoryFramePreview(activeTrajFrame_ + stride);
}

void Mol3DWorkbenchWindow::onTrajectorySliderChanged(int frameIdx) {
    if (updatingTrajUi_) return;
    applyTrajectoryFramePreview(frameIdx);
}

void Mol3DWorkbenchWindow::onAdoptCurrentTrajectoryFrame() {
    const auto kind = static_cast<TrajectoryTrackKind>(trajTrackCombo_->currentData().toInt());
    if (kind == TrajectoryTrackKind::VibrationalMode) return;
    const std::vector<mol3d::Vec3d>* posPtr = nullptr;
    const std::vector<mol3d::Bond3D>* explicitBondsPtr = nullptr;
    QString desc;
    if (kind == TrajectoryTrackKind::OptimizationSteps && size_t(activeTrajFrame_) < doc_.trajectory.size()) {
        const auto& fr = doc_.trajectory[size_t(activeTrajFrame_)];
        posPtr = &fr.positions;
        if (fr.hasExplicitBonds) explicitBondsPtr = &fr.bonds;
        desc = trUi("采纳优化轨迹第 %1 帧为当前工作构型").arg(activeTrajFrame_ + 1);
    } else if (kind == TrajectoryTrackKind::ReactionPath && size_t(activeTrajFrame_) < doc_.reactionPath.size()) {
        posPtr = &doc_.reactionPath[size_t(activeTrajFrame_)].positions;
        desc = trUi("采纳反应路径点 #%1 为当前工作构型").arg(activeTrajFrame_ + 1);
    }
    if (!posPtr || posPtr->size() != doc_.atoms.size()) return;
    const std::vector<mol3d::Vec3d> adoptedPos = *posPtr;
    const std::optional<std::vector<mol3d::Bond3D>> adoptedBonds =
        explicitBondsPtr ? std::optional<std::vector<mol3d::Bond3D>>(*explicitBondsPtr) : std::nullopt;
    stopAllPlaybackAndAnimation(false);
    clearTransientGeometryPreview(false);
    pushUndoState(desc);
    doc_.applyPositions(adoptedPos);
    if (adoptedBonds.has_value()) {
        doc_.bonds = *adoptedBonds;
    } else if (kind == TrajectoryTrackKind::ReactionPath) {
        doc_.perceiveBondsFromDistances(1.24);
    }
    checkWavefunctionGeometryStaleness();
    updateSelectionAndSmartSlidePanel();
    updateInquireAndStatusReadout();
    requestMainViewportUpdate();
    statusBar()->showMessage(desc, 4000);
}

void Mol3DWorkbenchWindow::onTrajectoryTimerTick() {
    const int n = currentTrajectoryFrameCount();
    if (n <= 1) {
        onToggleTrajectoryPlay(false);
        return;
    }
    const int dirMode = trajDirCombo_->currentData().toInt();
    const int stride = std::max(1, trajStrideSpin_->value());
    const bool loop = trajLoopCheck_->isChecked();
    int cur = std::clamp(activeTrajFrame_, 0, n - 1);
    int next = cur;

    if (dirMode == 0) { // Forward 1 -> N
        next = cur + stride;
        if (next >= n) {
            if (cur < n - 1) next = n - 1;
            else if (loop) next = 0;
            else {
                QSignalBlocker b(trajPlayBtn_);
                trajPlayBtn_->setChecked(false);
                onToggleTrajectoryPlay(false);
                return;
            }
        }
    } else if (dirMode == 1) { // Reverse N -> 1
        next = cur - stride;
        if (next < 0) {
            if (cur > 0) next = 0;
            else if (loop) next = n - 1;
            else {
                QSignalBlocker b(trajPlayBtn_);
                trajPlayBtn_->setChecked(false);
                onToggleTrajectoryPlay(false);
                return;
            }
        }
    } else { // Ping-Pong 1 <-> N
        next = cur + trajPingPongSign_ * stride;
        if (next >= n) {
            if (cur < n - 1) next = n - 1;
            else {
                trajPingPongSign_ = -1;
                next = std::max(0, n - 1 - stride);
            }
        } else if (next < 0) {
            if (cur > 0) next = 0;
            else if (loop) {
                trajPingPongSign_ = +1;
                next = std::min(n - 1, stride);
            } else {
                QSignalBlocker b(trajPlayBtn_);
                trajPlayBtn_->setChecked(false);
                onToggleTrajectoryPlay(false);
                return;
            }
        }
    }
    applyTrajectoryFramePreview(next);
}

void Mol3DWorkbenchWindow::onClean3DUff() {
    if (doc_.atoms.empty()) return;
    pushUndoState(trUi("UFF-Conj3D 优化"));
    mol3d::UffOptions opts;
    opts.maxSteps = 350;
    mol3d::ForceFieldUFF uff(doc_, opts);
    auto res = uff.optimize(doc_);
    checkWavefunctionGeometryStaleness();
    updateSelectionAndSmartSlidePanel();
    updateInquireAndStatusReadout();
    requestMainViewportUpdate();
    statusBar()->showMessage(
        trUi("UFF-Conj3D 优化完成 (%1 步, E = %2 kcal/mol, RMS 梯度 = %3)")
            .arg(res.stepsTaken)
            .arg(res.finalEnergyKcal, 0, 'f', 2)
            .arg(res.finalRmsGradientKcalAng, 0, 'f', 4),
        4500);
}

void Mol3DWorkbenchWindow::onSymmetrizeStructure() {
    if (doc_.atoms.empty()) return;
    pushUndoState(trUi("点群对称化"));
    auto res = mol3d::Builder3DOps::symmetrizeDocument(doc_, 0.20);
    checkWavefunctionGeometryStaleness();
    updateInquireAndStatusReadout();
    requestMainViewportUpdate();
    statusBar()->showMessage(
        trUi("分子点群识别与精确对称化完成: %1 (残差 %2 Å)").arg(QString::fromStdString(res.pointGroup)).arg(res.symmetryRmsdAng, 0, 'f', 5),
        4500);
}

void Mol3DWorkbenchWindow::onOpenClusterBuilderDialog() {
    QDialog dlg(this);
    dlg.setWindowTitle(trUi("构建分子簇 / 显式微溶剂化壳层 (Cluster Builder)"));
    auto* form = new QFormLayout(&dlg);
    auto* solvCombo = new QComboBox(&dlg);
    solvCombo->addItem(trUi("水分子 H₂O (氢键微溶剂化)"), QStringLiteral("h2o"));
    solvCombo->addItem(trUi("甲醇 CH₃OH"), QStringLiteral("meoh"));
    solvCombo->addItem(trUi("乙腈 CH₃CN"), QStringLiteral("mecn"));
    solvCombo->addItem(trUi("四氢呋喃 THF"), QStringLiteral("thf"));
    solvCombo->addItem(trUi("二氯甲烷 CH₂Cl₂"), QStringLiteral("dcm"));
    solvCombo->addItem(trUi("二甲基亚砜 DMSO"), QStringLiteral("dmso"));
    solvCombo->addItem(trUi("氨分子 NH₃"), QStringLiteral("nh3"));
    solvCombo->addItem(trUi("二氧化碳 CO₂"), QStringLiteral("co2"));
    solvCombo->addItem(trUi("当前溶质分子自身多聚体簇 (Self-Cluster)"), QStringLiteral("self_copy"));

    auto* countSpin = new QSpinBox(&dlg);
    countSpin->setRange(1, 32);
    countSpin->setValue(4);

    auto* clearSpin = new QDoubleSpinBox(&dlg);
    clearSpin->setRange(1.80, 6.00);
    clearSpin->setSingleStep(0.10);
    clearSpin->setValue(2.75);
    clearSpin->setSuffix(QStringLiteral(" Å"));

    auto* relaxCheck = new QCheckBox(trUi("放置后对簇壳层执行 UFF 分子间弛豫"), &dlg);
    relaxCheck->setChecked(true);
    auto* freezeSoluteCheck = new QCheckBox(trUi("弛豫时保持溶质骨架坐标冻结"), &dlg);
    freezeSoluteCheck->setChecked(true);
    auto* highSpinCheck = new QCheckBox(trUi("开壳层自聚簇采用高自旋铁磁耦合 (默认反铁磁低自旋配对)"), &dlg);
    highSpinCheck->setChecked(false);

    form->addRow(trUi("簇配体 / 溶剂分子:"), solvCombo);
    form->addRow(trUi("添加分子数量:"), countSpin);
    form->addRow(trUi("目标氢键/接触间距:"), clearSpin);
    form->addRow(relaxCheck);
    form->addRow(freezeSoluteCheck);
    form->addRow(highSpinCheck);

    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(bb);

    const uint64_t lockId = pushPeerModalLock();
    const int dlgRes = dlg.exec();
    popPeerModalLock(lockId);
    if (dlgRes != QDialog::Accepted) return;

    pushUndoState(trUi("构建分子簇"));
    mol3d::ClusterBuildOptions cOpts;
    cOpts.solventId = solvCombo->currentData().toString().toStdString();
    cOpts.count = countSpin->value();
    cOpts.clearanceAng = clearSpin->value();
    cOpts.relaxSolventWithUff = relaxCheck->isChecked();
    cOpts.freezeSoluteDuringRelax = freezeSoluteCheck->isChecked();
    cOpts.highSpinOpenShellCoupling = highSpinCheck->isChecked();
    int placed = mol3d::Builder3DOps::buildMolecularCluster(doc_, cOpts);
    mainCamera_.fitToDocument(doc_);
    checkWavefunctionGeometryStaleness();
    updateInquireAndStatusReadout();
    requestMainViewportUpdate();
    statusBar()->showMessage(
        trUi("成功构建 %1 个簇分子 (按住 Alt/Option 或 Tab 拖拽可独立旋转/移动任意单个簇分子)").arg(placed),
        5000);
}

void Mol3DWorkbenchWindow::onComputeBuiltinEhtPreview() {
    if (doc_.atoms.empty()) return;
    auto res = mol3d::ExtendedHuckelSolver::computePreview(doc_);
    if (!res.success) {
        QMessageBox::warning(this, trUi("EHT 预览计算失败"), xdc::i18n::coreMessage(xdc::i18n::current(), res.diagnostic));
        return;
    }
    auto rep = mol3d::WavefunctionAlignment::analyzeAttachment(doc_, res.wavefunction);
    mol3d::WavefunctionAlignment::commitAttachment(doc_, res.wavefunction, rep, false);
    res.wavefunction.attachment.attachedAtMutationEpoch = docMutationEpoch_;
    activeWfn_ = std::move(res.wavefunction);
    populateOrbitalTable();

    QSignalBlocker b(surfaceModeCombo_);
    surfaceModeCombo_->setCurrentIndex(1); // Show HOMO immediately!
    onRecomputeVolumetricSurface();
    updateInquireAndStatusReadout();
}

void Mol3DWorkbenchWindow::onRunExternalXtbDialog() {
    if (doc_.atoms.empty()) return;
    if (bgTaskRunning_.load()) {
        QMessageBox::information(this, trUi("后台任务运行中"),
                                 trUi("后台已有量化计算或检查点转换任务正在运行，请稍候。"));
        return;
    }
    if (bgWorkerThread_.joinable()) {
        bgWorkerThread_.join();
    }
    std::string xtbBin = mol3d::XtbProcessRunner::locateXtbExecutable();
    if (xtbBin.empty()) {
        const uint64_t infoLock = pushPeerModalLock();
        QMessageBox::information(
            this,
            trUi("未检测到本机外部 xtb 程序"),
            trUi("未在 PATH 或设置中检测到 `xtb` 可执行程序。\n"
                 "• 您可通过 `conda install -c conda-forge xtb` 安装 GFN2-xTB；\n"
                 "• 或直接使用内置的“UFF-Conj3D 力场优化”与“即时 EHT 轨道预览”。"));
        popPeerModalLock(infoLock);
        return;
    }

    QDialog dlg(this);
    dlg.setWindowTitle(trUi("调用外部 GFN-xTB / GFN-FF 半经验量子计算"));
    auto* form = new QFormLayout(&dlg);
    auto* lvlCombo = new QComboBox(&dlg);
    lvlCombo->addItem(trUi("GFN2-xTB (推荐：几何 + 前线轨道波函数)"), int(mol3d::XtbRunLevel::GFN2_xTB));
    lvlCombo->addItem(QStringLiteral("GFN1-xTB"), int(mol3d::XtbRunLevel::GFN1_xTB));
    lvlCombo->addItem(QStringLiteral("GFN0-xTB"), int(mol3d::XtbRunLevel::GFN0_xTB));
    lvlCombo->addItem(trUi("GFN-FF (超快通用力场，无电子轨道)"), int(mol3d::XtbRunLevel::GFN_FF));

    auto* optCheck = new QCheckBox(trUi("执行几何构型优化 (--opt)"), &dlg);
    optCheck->setChecked(true);
    auto* hessCheck = new QCheckBox(trUi("计算 Hessian 振动频率 (--hess / --ohess)"), &dlg);
    auto* solvCombo = new QComboBox(&dlg);
    solvCombo->addItems({trUi("真空相 (Gas Phase)"), QStringLiteral("water"), QStringLiteral("thf"),
                         QStringLiteral("acetonitrile"), QStringLiteral("ch2cl2"), QStringLiteral("dmso"), QStringLiteral("methanol")});

    form->addRow(trUi("理论级别:"), lvlCombo);
    form->addRow(optCheck);
    form->addRow(hessCheck);
    form->addRow(trUi("ALPB 隐式溶剂:"), solvCombo);

    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(bb);
    const uint64_t jobLock = pushPeerModalLock();
    if (dlg.exec() != QDialog::Accepted) {
        popPeerModalLock(jobLock);
        return;
    }

    mol3d::XtbJobOptions opts;
    opts.level = static_cast<mol3d::XtbRunLevel>(lvlCombo->currentData().toInt());
    opts.optimizeGeometry = optCheck->isChecked();
    opts.computeHessianFrequencies = hessCheck->isChecked();
    if (solvCombo->currentIndex() > 0) opts.alpbSolvent = solvCombo->currentText().toStdString();

    auto* prog = new QProgressDialog(trUi("正在后台隔离运行 xtb 半经验计算…"), QString(), 0, 0, this);
    prog->setWindowModality(Qt::WindowModal);
    prog->show();

    clearTransientGeometryPreview(false);
    const mol3d::Mol3DDocument inputSnap = doc_;
    const uint64_t launchEpoch = docMutationEpoch_;
    QPointer<Mol3DWorkbenchWindow> self(this);
    QPointer<QProgressDialog> progPtr(prog);
    bgTaskRunning_.store(true);
    bgWorkerThread_ = std::thread([this, self, progPtr, jobLock, launchEpoch, inputSnap, opts]() {
        auto res = mol3d::XtbProcessRunner::runXtb(inputSnap, opts);
        bgTaskRunning_.store(false);
        QMetaObject::invokeMethod(
            qApp,
            [self, progPtr, jobLock, launchEpoch, res = std::move(res)]() mutable {
                if (progPtr) {
                    progPtr->close();
                    progPtr->deleteLater();
                }
                if (!self) return;
                struct ScopedPeerUnlock {
                    QPointer<Mol3DWorkbenchWindow> owner;
                    uint64_t lockId = 0;
                    ~ScopedPeerUnlock() {
                        if (owner && lockId != 0) owner->popPeerModalLock(lockId);
                    }
                } unlockOnExit{self, jobLock};
                if (self->bgWorkerThread_.joinable()) {
                    self->bgWorkerThread_.join();
                }
                if (!res.success) {
                    QMessageBox::warning(self, trUi("xtb 计算未成功"),
                                         xdc::i18n::coreMessage(xdc::i18n::current(), res.diagnostic));
                    return;
                }
                if (self->docMutationEpoch_ != launchEpoch) {
                    auto ans = QMessageBox::question(
                        self,
                        trUi("检测到后台计算期间的结构编辑"),
                        trUi("xtb 计算运行期间当前分子已被修改。是否仍用 xtb 计算结果覆盖当前窗口结构？"),
                        QMessageBox::Yes | QMessageBox::No,
                        QMessageBox::Yes);
                    if (ans != QMessageBox::Yes) return;
                }
                self->pushUndoState(trUi("GFN-xTB 优化"));
                self->doc_ = std::move(res.optimizedDoc);
                ++self->docMutationEpoch_;
                self->viewOpts_.selectedAtoms.clear();
                if (!self->doc_.hasDipole) self->viewOpts_.showDipoleVector = false;
                self->syncDipoleActionChecks();
                self->importedEspCube_.reset();
                self->importedEspAlignment_ = {};
                if (res.hasWavefunction) {
                    auto rep = mol3d::WavefunctionAlignment::analyzeAttachment(self->doc_, res.moldenWavefunction);
                    mol3d::WavefunctionAlignment::commitAttachment(self->doc_, res.moldenWavefunction, rep, false);
                    res.moldenWavefunction.attachment.attachedAtMutationEpoch = self->docMutationEpoch_;
                    self->activeWfn_ = std::move(res.moldenWavefunction);
                    self->populateOrbitalTable();
                    QSignalBlocker b(self->surfaceModeCombo_);
                    self->surfaceModeCombo_->setCurrentIndex(1);
                    self->onRecomputeVolumetricSurface();
                } else {
                    self->activeWfn_.reset();
                    self->activeSurfaceMesh_ = {};
                    self->multiShellExtraMeshes_.clear();
                    self->updateIdleGpuComputeBadge();
                    self->populateOrbitalTable();
                }
                self->refreshCoordinateEditorTables();
                self->refreshTrajectoryPlayerControls(true);
                self->updateSelectionAndSmartSlidePanel();
                self->updateInquireAndStatusReadout();
                self->requestMainViewportUpdate();
                if (self->analysisDialog_) self->analysisDialog_->syncFromDocument(-1, self->docMutationEpoch_);
            },
            Qt::QueuedConnection);
    });
}

void Mol3DWorkbenchWindow::onOpenFileDialog() {
    QString filter = trUi(
        "全部支持的 3D 与量化文件 (*.xyz *.gjf *.com *.inp *.out *.log *.fchk *.fch *.chk *.gbw *.molden *.input *.json *.wfn *.wfx *.cube *.cub *.hess *.mol *.sdf *.pdb);;"
        "量化输出与结构 (*.out *.log *.gjf *.com *.inp *.xyz *.mol *.sdf *.pdb);;"
        "波函数与检查点 (*.fchk *.fch *.chk *.gbw *.molden *.input *.json *.wfn *.wfx *.cube *.cub *.hess)");
    QString path = QFileDialog::getOpenFileName(this, trUi("打开 3D 分子结构、量化输出或波函数文件"), QString(), filter);
    if (!path.isEmpty()) {
        openAny3DOrQuantumFile(path, false);
    }
}

void Mol3DWorkbenchWindow::onAttachWavefunctionDialog() {
    QString filter = trUi("波函数与二进制检查点文件 (*.fchk *.fch *.chk *.gbw *.molden *.input *.json *.wfn *.wfx *.cube *.cub);;所有文件 (*)");
    QString path = QFileDialog::getOpenFileName(this, trUi("在当前 3D 结构上挂载波函数 / 检查点文件"), QString(), filter);
    if (!path.isEmpty()) {
        attachWavefunctionFile(path);
    }
}

void Mol3DWorkbenchWindow::onSaveXyzDialog() {
    QString path = QFileDialog::getSaveFileName(this, trUi("保存 XYZ 笛卡尔坐标"), QStringLiteral("molecule.xyz"),
                                                trUi("XYZ 坐标文件 (*.xyz)"));
    if (!path.isEmpty() && !mol3d::QmIo::saveXyzFile(doc_, path.toStdString())) {
        QMessageBox::warning(this, trUi("保存失败"), trUi("无法写入 XYZ 文件: %1").arg(path));
    }
}

QImage Mol3DWorkbenchWindow::renderOffscreenImage(QSize pixelSize, bool transparentBg) {
    gpu3d::Mol3DRenderBatch batch;
    gpu3d::Mol3DBuildOptions exportOpts = viewOpts_;
    exportOpts.lassoLogicalPoints.clear();
    exportOpts.dpr = std::clamp(float(pixelSize.height()) / 750.0f, 1.0f, 4.0f);
    const bool hasTransientPreview =
        previewOverridePositions_.has_value() && previewOverridePositions_->size() == doc_.atoms.size();
    const mol3d::IsosurfaceMesh3D* surfPtr =
        (!hasTransientPreview && exportOpts.surfaceOpacity > 0.01f && !activeSurfaceMesh_.empty())
            ? &activeSurfaceMesh_
            : nullptr;
    const std::vector<mol3d::IsosurfaceMesh3D>* extraShells =
        (!hasTransientPreview && !multiShellExtraMeshes_.empty()) ? &multiShellExtraMeshes_ : nullptr;
    if (hasTransientPreview) {
        mol3d::Mol3DDocument previewDoc = doc_;
        previewDoc.applyPositions(*previewOverridePositions_);
        gpu3d::Mol3DSceneBatchBuilder::buildSceneBatch(
            previewDoc, surfPtr, mainCamera_, pixelSize, exportOpts, transparentBg, batch, extraShells);
    } else {
        gpu3d::Mol3DSceneBatchBuilder::buildSceneBatch(
            doc_, surfPtr, mainCamera_, pixelSize, exportOpts, transparentBg, batch, extraShells);
    }
    if (forceSoftware_) {
        return gpu3d::VulkanOffscreen3D::renderBatchSoftwareFallback(batch, pixelSize);
    }
    return gpu3d::VulkanOffscreen3D::renderBatchToImage(batch, pixelSize);
}

void Mol3DWorkbenchWindow::onExportHighResPngDialog() {
    QString path = QFileDialog::getSaveFileName(this, trUi("导出超清透明背景 3D 渲染图 (.png)"),
                                                QStringLiteral("mol3d_render.png"),
                                                trUi("PNG 图像 (*.png)"));
    if (path.isEmpty()) return;
    QImage img = renderOffscreenImage(QSize(2400, 1800), true);
    if (!img.save(path, "PNG")) {
        QMessageBox::warning(this, trUi("导出失败"), trUi("无法保存 PNG 图像: %1").arg(path));
    }
}

void Mol3DWorkbenchWindow::onInsertRenderInto2DCanvas() {
    QImage img = renderOffscreenImage(QSize(2000, 1500), true);
    if (!img.isNull()) {
        emit insert3DRenderInto2DCanvasRequested(img);
        statusBar()->showMessage(trUi("已将超清透明 3D 渲染图置入 2D 结构画布"), 3500);
    }
}

void Mol3DWorkbenchWindow::onProjectBackTo2DCanvas() {
    if (doc_.atoms.empty()) return;
    mol3d::Mol3DDocument rotDoc = doc_;
    // `mainCamera_.orientation` maps world -> view (`+X` right, `+Y` up, `+Z` towards viewer), matching `projectBackTo2D`!
    mol3d::Mat3d viewRot = mainCamera_.orientation.toMatrix();
    rotDoc.applyRigidRotationToDocument(viewRot, rotDoc.centroid());
    ChemGraph g2;
    if (mol3d::Builder2DTo3D::projectBackTo2D(rotDoc, g2, {280.0f, 220.0f}, 14.4f)) {
        emit projectTo2DCanvasRequested(g2);
        statusBar()->showMessage(trUi("已将当前视角 3D 构型投影回 2D 画布"), 3500);
    }
}

void Mol3DWorkbenchWindow::keyPressEvent(QKeyEvent* event) {
    QWidget* fw = QApplication::focusWidget();
    if (fw && (qobject_cast<QLineEdit*>(fw) || qobject_cast<QAbstractSpinBox*>(fw) || qobject_cast<QComboBox*>(fw))) {
        QMainWindow::keyPressEvent(event);
        return;
    }
    onMainKeyPressed(event->key(), event->text(), event->modifiers());
}

void Mol3DWorkbenchWindow::keyReleaseEvent(QKeyEvent* event) {
    onMainKeyReleased(event->key(), event->modifiers());
    QMainWindow::keyReleaseEvent(event);
}

void Mol3DWorkbenchWindow::focusOutEvent(QFocusEvent* event) {
    tabKeyHeld_ = false;
    QMainWindow::focusOutEvent(event);
}

void Mol3DWorkbenchWindow::onOpenGaussianInputGenerator() {
    const uint64_t lockId = pushPeerModalLock();
    QmInputDialog dlg(doc_, viewOpts_.selectedAtoms, mol3d::QmEngineTarget::Gaussian16, this);
    dlg.exec();
    popPeerModalLock(lockId);
}

void Mol3DWorkbenchWindow::onOpenOrcaInputGenerator() {
    const uint64_t lockId = pushPeerModalLock();
    QmInputDialog dlg(doc_, viewOpts_.selectedAtoms, mol3d::QmEngineTarget::Orca6, this);
    dlg.exec();
    popPeerModalLock(lockId);
}

void Mol3DWorkbenchWindow::onOpenAnalysisAndSpectraWindow(int initialTab) {
    if (!analysisDialog_) {
        analysisDialog_ = new AnalysisPlotsDialog(&doc_, nullptr);
        winId();
        analysisDialog_->setOwnerWindow(windowHandle());
        connect(analysisDialog_, &AnalysisPlotsDialog::activeTrajectorySelectionSynced, this,
                [this](bool isReactionPath, int sourceFrameIdx) {
                    if (!trajTrackCombo_ || sourceFrameIdx < 0) return;
                    const int targetKind = int(isReactionPath ? TrajectoryTrackKind::ReactionPath
                                                              : TrajectoryTrackKind::OptimizationSteps);
                    updatingTrajUi_ = true;
                    for (int i = 0; i < trajTrackCombo_->count(); ++i) {
                        if (trajTrackCombo_->itemData(i).toInt() == targetKind) {
                            trajTrackCombo_->setCurrentIndex(i);
                            break;
                        }
                    }
                    const int n = currentTrajectoryFrameCount();
                    if (n > 0) {
                        activeTrajFrame_ = std::clamp(sourceFrameIdx, 0, n - 1);
                        if (trajScrubber_) {
                            trajScrubber_->setRange(0, n - 1);
                            trajScrubber_->setValue(activeTrajFrame_);
                        }
                        if (trajFrameSpin_) {
                            trajFrameSpin_->setRange(1, n);
                            trajFrameSpin_->setValue(activeTrajFrame_ + 1);
                        }
                    }
                    updatingTrajUi_ = false;
                });
        connect(analysisDialog_, &AnalysisPlotsDialog::previewPositionsRequested, this,
                [this](const std::vector<mol3d::Vec3d>& pos, const QString& desc) {
                    previewOverridePositions_ = pos;
                    requestMainViewportUpdate();
                    statusBar()->showMessage(desc, 4000);
                });
        connect(analysisDialog_, &AnalysisPlotsDialog::previewClearRequested, this,
                [this]() {
                    clearTransientGeometryPreview(true);
                });
        connect(analysisDialog_, &AnalysisPlotsDialog::normalModeVisualizationChanged, this,
                [this](int modeIdx, bool animate, bool showVecs, double amp, int fps, double speedHz) {
                    viewOpts_.activeNormalModeIndex = modeIdx;
                    viewOpts_.showNormalModeVectors = (modeIdx >= 0) && showVecs;
                    viewOpts_.normalModeAmplitudeAng = amp;
                    modeAnimFps_ = std::clamp(fps, 1, 120);
                    modeAnimCyclesHz_ = std::clamp(speedHz, 0.1, 10.0);
                    modeAnimTimer_->setInterval(std::max(8, int(std::lround(1000.0 / double(modeAnimFps_)))));
                    if (animate && modeIdx >= 0 && size_t(modeIdx) < doc_.normalModes.size()) {
                        if (trajTimer_ && trajTimer_->isActive()) trajTimer_->stop();
                        if (!modeAnimTimer_->isActive()) modeAnimTimer_->start();
                    } else {
                        modeAnimTimer_->stop();
                        viewOpts_.normalModePhaseRad = 0.0;
                    }
                    requestMainViewportUpdate();
                });
        connect(analysisDialog_, &AnalysisPlotsDialog::commitDisplacedGeometryRequested, this,
                [this](const std::vector<mol3d::Vec3d>& newPos, uint64_t anchorEpoch, const QString& undoDesc) {
                    if (anchorEpoch != docMutationEpoch_ || newPos.size() != doc_.atoms.size()) {
                        clearTransientGeometryPreview(true);
                        if (analysisDialog_) analysisDialog_->syncFromDocument(-1, docMutationEpoch_);
                        QMessageBox::warning(this, trUi("分子几何已被更新"),
                                             trUi("检测到主窗口中的分子几何在微调期间已被修改，已拒绝覆盖并自动同步至最新构型。"));
                        return;
                    }
                    clearTransientGeometryPreview(false);
                    pushUndoState(undoDesc);
                    doc_.applyPositions(newPos);
                    checkWavefunctionGeometryStaleness();
                    updateSelectionAndSmartSlidePanel();
                    updateInquireAndStatusReadout();
                    requestMainViewportUpdate();
                    if (analysisDialog_) analysisDialog_->syncFromDocument(-1, docMutationEpoch_);
                    statusBar()->showMessage(undoDesc, 4500);
                });
        connect(analysisDialog_, &AnalysisPlotsDialog::aboutToModifyIsotopesInDocument, this, [this]() {
            pushUndoState(trUi("修改原子同位素/力常数"));
        });
        connect(analysisDialog_, &AnalysisPlotsDialog::isotopesModifiedInDocument, this, [this]() {
            advanceMetadataMutationEpoch();
            updateInquireAndStatusReadout();
        });
        syncPeerModalLockStates();
    }
    winId();
    analysisDialog_->setOwnerWindow(windowHandle());
    analysisDialog_->syncFromDocument(initialTab, docMutationEpoch_);
    if (!analysisDialog_->isVisible()) {
        positionFloatingWindowSmart(analysisDialog_.data(), QPoint(40, 44));
    }
    if (!analysisDialog_->windowFlags().testFlag(Qt::WindowStaysOnTopHint)) {
        if (QWindow* wh = analysisDialog_->windowHandle()) wh->setTransientParent(nullptr);
    }
    analysisDialog_->show();
    analysisDialog_->raise();
    analysisDialog_->activateWindow();
}

void Mol3DWorkbenchWindow::onNormalModeAnimTick() {
    if (viewOpts_.activeNormalModeIndex < 0 ||
        size_t(viewOpts_.activeNormalModeIndex) >= doc_.normalModes.size()) {
        modeAnimTimer_->stop();
        return;
    }
    const double dtSec = 1.0 / double(std::max(1, modeAnimFps_));
    viewOpts_.normalModePhaseRad += 2.0 * mol3d::kPiD * modeAnimCyclesHz_ * dtSec;
    if (viewOpts_.normalModePhaseRad > 2.0 * mol3d::kPiD) {
        viewOpts_.normalModePhaseRad = std::fmod(viewOpts_.normalModePhaseRad, 2.0 * mol3d::kPiD);
    }
    requestMainViewportUpdate();
}

} // namespace xdc::ui3d
